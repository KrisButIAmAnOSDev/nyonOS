#include "kernel/vfs/vfs.h"
#include "kernel/lib/string.h"
#include "kernel/mm/heap/heap.h"
#include "kernel/multitask/task.h"
#include "kernel/sync/sync.h"
#include "arch/x86_64/rtc/rtc.h"
#include "abi/abi.h"

#define TMPFS_MAX_INODES 1024
#define TMPFS_MAX_DENTS 2048
#define TMPFS_INSTANCES 3
#define TMPFS_TMP_LIMIT (64u * 1024 * 1024)
#define TMPFS_SHM_LIMIT (32u * 1024 * 1024)
#define TMPFS_RUN_LIMIT (8u * 1024 * 1024)
#define TMPFS_FIFO_KEY 0x544d0000u

struct tmpfs_inode {
    bool used;
    uint32_t id;
    uint8_t inst;
    bool is_dir;
    uint32_t attr;
    uint32_t mode;
    uint32_t uid;
    uint32_t gid;
    int64_t atime;
    int64_t mtime;
    int64_t ctime;
    uint8_t *data;
    uint32_t size;
    uint32_t cap;
    uint32_t nlink;
    uint32_t refs;
    bool unlinked;
};

struct tmpfs_dent {
    bool used;
    uint32_t parent;
    uint32_t inode;
    char name[FS_MAX_NAME];
};

struct tmpfs_inst {
    uint32_t root_id;
    uint64_t used_bytes;
    uint64_t limit;
    const struct fs_ops *ops;
};

static struct tmpfs_inode tmpfs_inodes[TMPFS_MAX_INODES];
static struct tmpfs_dent tmpfs_dents[TMPFS_MAX_DENTS];
static struct tmpfs_inst tmpfs_inst[TMPFS_INSTANCES];
static spinlock_t tmpfs_lock = SPINLOCK_INIT;
static uint32_t tmpfs_next_id = 1;
static uint64_t tmpfs_used_bytes;

static struct tmpfs_inode *ino_by_id(uint32_t id) {
    for (uint32_t i = 0; i < TMPFS_MAX_INODES; i++) {
        if (tmpfs_inodes[i].used && tmpfs_inodes[i].id == id)
            return &tmpfs_inodes[i];
    }
    return NULL;
}

static struct tmpfs_dent *dent_find(uint32_t parent, const char *name) {
    for (uint32_t i = 0; i < TMPFS_MAX_DENTS; i++) {
        if (tmpfs_dents[i].used && tmpfs_dents[i].parent == parent &&
            !strcmp(tmpfs_dents[i].name, name))
            return &tmpfs_dents[i];
    }
    return NULL;
}

/*
 * An inode survives unlink while links or open fds remain,
 * so an unlinked-but-open file stays readable/writable.
 */
static void ino_maybe_free(struct tmpfs_inode *ino) {
    if (!ino || !ino->used) return;
    if (!ino->unlinked || ino->nlink || ino->refs) return;
    if (ino->data) {
        if (ino->inst < TMPFS_INSTANCES)
            tmpfs_inst[ino->inst].used_bytes -= ino->cap;
        tmpfs_used_bytes -= ino->cap;
        kfree(ino->data);
    }
    memset(ino, 0, sizeof *ino);
}

static struct tmpfs_inode *ino_alloc(uint8_t inst) {
    for (uint32_t i = 0; i < TMPFS_MAX_INODES; i++) {
        if (!tmpfs_inodes[i].used) {
            struct tmpfs_inode *ino = &tmpfs_inodes[i];
            memset(ino, 0, sizeof *ino);
            ino->used = true;
            ino->inst = inst;
            ino->id = tmpfs_next_id++;
            if (tmpfs_next_id == 0) tmpfs_next_id = 1;
            return ino;
        }
    }
    return NULL;
}

static struct tmpfs_dent *dent_alloc(uint32_t parent, uint32_t inode,
                                     const char *name) {
    for (uint32_t i = 0; i < TMPFS_MAX_DENTS; i++) {
        if (!tmpfs_dents[i].used) {
            struct tmpfs_dent *d = &tmpfs_dents[i];
            memset(d, 0, sizeof *d);
            d->used = true;
            d->parent = parent;
            d->inode = inode;
            size_t n = 0;
            while (name[n] && n < FS_MAX_NAME - 1) {
                d->name[n] = name[n];
                n++;
            }
            d->name[n] = 0;
            return d;
        }
    }
    return NULL;
}

static void fill_node(struct tmpfs_inst *ti, fs_node_t *out,
                      struct tmpfs_inode *ino, const char *name,
                      uint32_t parent) {
    memset(out, 0, sizeof *out);
    size_t n = 0;
    if (name) {
        while (name[n] && n < FS_MAX_NAME - 1) {
            out->name[n] = name[n];
            n++;
        }
    }
    out->name[n] = 0;
    out->attr = ino->attr;
    out->cluster = ino->id;
    out->size = ino->size;
    out->is_dir = ino->is_dir;
    out->is_root = ino->id == ti->root_id;
    out->dir_cluster = parent;
    out->dir_index = 0;
    out->ops = ti->ops;
    out->dev_id = (uint32_t)(ti - tmpfs_inst) + 1;
    out->mode = ino->mode;
    out->uid = ino->uid;
    out->gid = ino->gid;
    out->mode_valid = true;
    /*
     * Every inode needs a cache key: pcache mmap rejects keyless
     * files, and FIFO open keys the pipe rendezvous by it.
     * no -max striner or whoever i dont remeber
     */
    out->cache_key = TMPFS_FIFO_KEY | ino->id;
    out->atime = ino->atime;
    out->mtime = ino->mtime;
    out->ctime = ino->ctime;
}

struct twalk_res {
    struct tmpfs_inode *ino;
    uint32_t parent;
    char name[FS_MAX_NAME];
};

/*
 * Resolve a stripped path within one instance. Symlinks restart
 * the walk with the target spliced in; the final component is
 * only followed when follow_final is set (lstat passes false).
 */

static int twalk(struct tmpfs_inst *ti, const char *path, bool follow_final,
                 struct twalk_res *res) {
    char work[FS_PATH_MAX];
    size_t wn = 0;
    if (!path) path = "";
    while (path[wn] && wn < FS_PATH_MAX - 1) {
        work[wn] = path[wn];
        wn++;
    }
    if (path[wn]) return ABI_ENAMETOOLONG;
    work[wn] = 0;

    int depth = 0;
    for (;;) {
        uint32_t stack[64];
        uint32_t sp = 1;
        stack[0] = ti->root_id;
        char curpath[FS_PATH_MAX];
        curpath[0] = '/';
        curpath[1] = 0;
        bool restarted = false;
        bool last_dotdot = false;

        const char *p = work;
        res->ino = ino_by_id(ti->root_id);
        res->parent = 0;
        res->name[0] = 0;

        while (*p) {
            while (*p == '/') p++;
            if (!*p) break;

            char comp[FS_MAX_NAME];
            uint32_t n = 0;
            while (*p && *p != '/' && n < FS_MAX_NAME - 1) comp[n++] = *p++;
            if (*p && *p != '/') return ABI_ENAMETOOLONG;
            comp[n] = 0;
            const char *rest = p;
            while (*rest == '/') rest++;
            bool more = *rest != 0;

            if (!n) break;
            if (comp[0] == '.' && comp[1] == 0) {
                last_dotdot = false;
                continue;
            }
            if (comp[0] == '.' && comp[1] == '.' && comp[2] == 0) {
                if (sp > 1) {
                    sp--;
                    uint32_t cn = 0;
                    while (curpath[cn] && cn < FS_PATH_MAX - 1) cn++;
                    while (cn > 1 && curpath[cn - 1] != '/') cn--;
                    if (cn > 1) cn--;
                    curpath[cn] = 0;
                }
                last_dotdot = true;
                continue;
            }
            last_dotdot = false;

            uint32_t parent = stack[sp - 1];
            struct tmpfs_dent *d = dent_find(parent, comp);
            if (!d) return ABI_ENOENT;
            struct tmpfs_inode *ino = ino_by_id(d->inode);
            if (!ino) return ABI_ENOENT;

            if ((ino->attr & FS_ATTR_SYMLINK) && (more || follow_final)) {
                if (++depth > 8) return ABI_ELOOP;
                char target[FS_PATH_MAX];
                uint32_t tn = ino->size;
                if (tn >= sizeof target) tn = sizeof target - 1;
                if (ino->data && tn) memcpy(target, ino->data, tn);
                target[tn] = 0;

                char next[FS_PATH_MAX];
                uint32_t nn = 0;
                if (target[0] == '/') {
                    while (target[nn] && nn < FS_PATH_MAX - 1) {
                        next[nn] = target[nn];
                        nn++;
                    }
                } else {
                    uint32_t dn = 0;
                    while (curpath[dn] && nn < FS_PATH_MAX - 1) {
                        next[nn++] = curpath[dn++];
                    }
                    if (nn && next[nn - 1] != '/') next[nn++] = '/';
                    for (uint32_t i = 0; target[i] && nn < FS_PATH_MAX - 1; i++)
                        next[nn++] = target[i];
                }
                if (more) {
                    if (nn && next[nn - 1] != '/') next[nn++] = '/';
                    while (*rest && nn < FS_PATH_MAX - 1) next[nn++] = *rest++;
                }
                next[nn] = 0;
                memcpy(work, next, sizeof work);
                restarted = true;
                break;
            }

            if (more && !ino->is_dir) return ABI_ENOTDIR;

            res->ino = ino;
            res->parent = parent;
            memset(res->name, 0, sizeof res->name);
            memcpy(res->name, comp, n);

            if (ino->is_dir) {
                if (sp < 64) stack[sp++] = ino->id;
                uint32_t cn = 0;
                while (curpath[cn] && cn < FS_PATH_MAX - 1) cn++;
                if (cn && curpath[cn - 1] != '/') curpath[cn++] = '/';
                for (uint32_t i = 0; comp[i] && cn < FS_PATH_MAX - 1; i++)
                    curpath[cn++] = comp[i];
                curpath[cn] = 0;
            }
        }

        if (restarted) continue;

        if (last_dotdot) {
            res->ino = ino_by_id(stack[sp - 1]);
            res->parent = sp > 1 ? stack[sp - 2] : 0;
            res->name[0] = 0;
            if (sp > 1) {
                const char *base = curpath;
                const char *slash = 0;
                for (uint32_t i = 0; curpath[i]; i++)
                    if (curpath[i] == '/') slash = curpath + i;
                if (slash) base = slash + 1;
                uint32_t n = 0;
                while (base[n] && n < FS_MAX_NAME - 1) {
                    res->name[n] = base[n];
                    n++;
                }
                res->name[n] = 0;
            }
        }
        return res->ino ? 0 : ABI_ENOENT;
    }
}

static int tsplit(const char *path, char *parent_path, char *base) {
    size_t len = 0;
    while (path[len]) len++;
    while (len > 1 && path[len - 1] == '/') len--;
    if (!len) return ABI_EINVAL;

    size_t slash = len;
    bool found = false;
    for (size_t i = 0; i < len; i++) {
        if (path[i] == '/') {
            slash = i;
            found = true;
        }
    }
    size_t bn = 0;
    if (found) {
        size_t start = slash + 1;
        if (start >= len) return ABI_EINVAL;
        for (size_t i = start; i < len && bn < FS_MAX_NAME - 1; i++)
            base[bn++] = path[i];
        if (bn == 0 || (bn == 1 && base[0] == '.') ||
            (bn == 2 && base[0] == '.' && base[1] == '.'))
            return ABI_EINVAL;
        size_t pn = slash == 0 ? 1 : slash;
        if (pn >= FS_PATH_MAX) return ABI_ENAMETOOLONG;
        memcpy(parent_path, path, pn);
        parent_path[pn] = 0;
    } else {
        for (size_t i = 0; i < len && bn < FS_MAX_NAME - 1; i++)
            base[bn++] = path[i];
        if (!bn) return ABI_EINVAL;
        parent_path[0] = '/';
        parent_path[1] = 0;
    }
    base[bn] = 0;
    return 0;
}

static int split_parent_walk(struct tmpfs_inst *ti, const char *path,
                             char *parent_path, char *base,
                             struct twalk_res *pres) {
    int r = tsplit(path, parent_path, base);
    if (r) return r;
    r = twalk(ti, parent_path, true, pres);
    if (r) return r;
    if (!pres->ino->is_dir) return ABI_ENOTDIR;
    return 0;
}

static int ino_ensure_cap(struct tmpfs_inode *ino, uint32_t need) {
    if (need <= ino->cap) return 0;
    if (ino->inst >= TMPFS_INSTANCES) return ABI_ENOSPC;
    struct tmpfs_inst *ti = &tmpfs_inst[ino->inst];
    uint32_t ncap = ino->cap ? ino->cap : 4096;
    while (ncap < need) {
        if (ncap > (1u << 30)) return ABI_ENOSPC;
        ncap *= 2;
    }
    if (ino->cap > ti->used_bytes) return ABI_ENOSPC;
    if (ti->used_bytes - ino->cap + ncap > ti->limit)
        return ABI_ENOSPC;
    uint8_t *nd = kmalloc(ncap);
    if (!nd) return ABI_ENOMEM;
    memset(nd, 0, ncap);
    if (ino->data && ino->size) memcpy(nd, ino->data, ino->size);
    if (ino->data) kfree(ino->data);
    ti->used_bytes = ti->used_bytes - ino->cap + ncap;
    tmpfs_used_bytes = tmpfs_used_bytes - ino->cap + ncap;
    ino->data = nd;
    ino->cap = ncap;
    return 0;
}

static void unlink_dent(struct tmpfs_dent *d) {
    struct tmpfs_inode *ino = ino_by_id(d->inode);
    memset(d, 0, sizeof *d);
    if (!ino) return;
    if (ino->nlink) ino->nlink--;
    if (!ino->nlink) ino->unlinked = true;
    ino_maybe_free(ino);
}

static bool tmpfs_lookup(struct tmpfs_inst *ti, const char *path,
                         fs_node_t *out) {
    if (!path || !out) return false;
    uint64_t flags;
    spin_lock_irqsave(&tmpfs_lock, &flags);
    struct twalk_res res;
    int r = twalk(ti, path, true, &res);
    if (!r) fill_node(ti, out, res.ino, res.name, res.parent);
    spin_unlock_irqrestore(&tmpfs_lock, flags);
    return !r;
}

static bool tmpfs_lstat(struct tmpfs_inst *ti, const char *path,
                        fs_node_t *out) {
    if (!path || !out) return false;
    uint64_t flags;
    spin_lock_irqsave(&tmpfs_lock, &flags);
    struct twalk_res res;
    int r = twalk(ti, path, false, &res);
    if (!r) fill_node(ti, out, res.ino, res.name, res.parent);
    spin_unlock_irqrestore(&tmpfs_lock, flags);
    return !r;
}

static bool tmpfs_iterate(struct tmpfs_inst *ti, const fs_node_t *dir,
                          uint32_t index, fs_node_t *out) {
    if (!dir || !out || !dir->is_dir) return false;
    uint64_t flags;
    spin_lock_irqsave(&tmpfs_lock, &flags);
    uint32_t seen = 0;
    bool ok = false;
    for (uint32_t i = 0; i < TMPFS_MAX_DENTS; i++) {
        struct tmpfs_dent *d = &tmpfs_dents[i];
        if (!d->used || d->parent != dir->cluster) continue;
        if (seen == index) {
            struct tmpfs_inode *ino = ino_by_id(d->inode);
            if (ino && ino->inst == (uint8_t)(ti - tmpfs_inst)) {
                fill_node(ti, out, ino, d->name, d->parent);
                ok = true;
            }
            break;
        }
        seen++;
    }
    spin_unlock_irqrestore(&tmpfs_lock, flags);
    return ok;
}

static bool tmpfs_read(struct tmpfs_inst *ti, const fs_node_t *node,
                       uint32_t offset, void *buf, uint32_t len) {
    (void)ti;
    if (!node || !buf) return false;
    uint64_t flags;
    spin_lock_irqsave(&tmpfs_lock, &flags);
    struct tmpfs_inode *ino = ino_by_id(node->cluster);
    bool ok = false;
    if (ino && !ino->is_dir) {
        if (offset < ino->size) {
            uint32_t n = ino->size - offset;
            if (n > len) n = len;
            if (ino->data && n) memcpy(buf, ino->data + offset, n);
        }
        ok = true;
    }
    spin_unlock_irqrestore(&tmpfs_lock, flags);
    return ok;
}

static int tmpfs_write(struct tmpfs_inst *ti, fs_node_t *node,
                       uint32_t offset, const void *buf, uint32_t len) {
    (void)ti;
    if (!node || !buf) return ABI_EINVAL;
    if (!len) return 0;
    if (offset > UINT32_MAX - len) return ABI_EINVAL;
    uint64_t flags;
    spin_lock_irqsave(&tmpfs_lock, &flags);
    struct tmpfs_inode *ino = ino_by_id(node->cluster);
    int r = 0;
    if (!ino) {
        r = ABI_ENOENT;
    } else if (ino->is_dir) {
        r = ABI_EISDIR;
    } else if (ino->attr & FS_ATTR_SYMLINK) {
        r = ABI_EINVAL;
    } else {
        r = ino_ensure_cap(ino, offset + len);
        if (!r) {
            if (offset > ino->size)
                memset(ino->data + ino->size, 0, offset - ino->size);
            memcpy(ino->data + offset, buf, len);
            if (offset + len > ino->size) ino->size = offset + len;
            ino->mtime = ino->ctime = rtc_unix_time();
            node->size = ino->size;
        }
    }
    spin_unlock_irqrestore(&tmpfs_lock, flags);
    return r ? r : (int)len;
}

static int tmpfs_resize_common(struct tmpfs_inode *ino, uint32_t size) {
    if (ino->is_dir) return ABI_EISDIR;
    int r = ino_ensure_cap(ino, size);
    if (r) return r;
    if (size > ino->size && ino->data)
        memset(ino->data + ino->size, 0, size - ino->size);
    ino->size = size;
    ino->mtime = ino->ctime = rtc_unix_time();
    return 0;
}

static int tmpfs_truncate(struct tmpfs_inst *ti, fs_node_t *node) {
    (void)ti;
    if (!node) return ABI_EINVAL;
    uint64_t flags;
    spin_lock_irqsave(&tmpfs_lock, &flags);
    struct tmpfs_inode *ino = ino_by_id(node->cluster);
    int r = ino ? tmpfs_resize_common(ino, 0) : ABI_ENOENT;
    if (!r) node->size = 0;
    spin_unlock_irqrestore(&tmpfs_lock, flags);
    return r;
}

static int tmpfs_resize(struct tmpfs_inst *ti, fs_node_t *node, uint32_t size) {
    (void)ti;
    if (!node) return ABI_EINVAL;
    uint64_t flags;
    spin_lock_irqsave(&tmpfs_lock, &flags);
    struct tmpfs_inode *ino = ino_by_id(node->cluster);
    int r = ino ? tmpfs_resize_common(ino, size) : ABI_ENOENT;
    if (!r) node->size = size;
    spin_unlock_irqrestore(&tmpfs_lock, flags);
    return r;
}

static int tmpfs_create(struct tmpfs_inst *ti, const char *path,
                        fs_node_t *out, uint32_t mode, uint32_t uid,
                        uint32_t gid) {
    if (!path) return ABI_EINVAL;
    fs_node_t dummy;
    if (!out) out = &dummy;
    uint64_t flags;
    spin_lock_irqsave(&tmpfs_lock, &flags);

    char parent_path[FS_PATH_MAX];
    char base[FS_MAX_NAME];
    struct twalk_res pres;
    int r = split_parent_walk(ti, path, parent_path, base, &pres);
    if (r) {
        spin_unlock_irqrestore(&tmpfs_lock, flags);
        return r;
    }

    struct tmpfs_dent *exists = dent_find(pres.ino->id, base);
    if (exists) {
        struct tmpfs_inode *ei = ino_by_id(exists->inode);
        if (ei && ei->is_dir) {
            spin_unlock_irqrestore(&tmpfs_lock, flags);
            return ABI_EISDIR;
        }
        if (ei) fill_node(ti, out, ei, base, pres.ino->id);
        spin_unlock_irqrestore(&tmpfs_lock, flags);
        return ei ? 0 : ABI_ENOENT;
    }

    struct tmpfs_inode *ino = ino_alloc((uint8_t)(ti - tmpfs_inst));
    if (!ino) {
        spin_unlock_irqrestore(&tmpfs_lock, flags);
        return ABI_ENOSPC;
    }
    int64_t now = rtc_unix_time();
    ino->mode = mode & 07777u;
    ino->uid = uid;
    ino->gid = gid;
    ino->atime = ino->mtime = ino->ctime = now;
    if ((mode & 0xF000u) == 0x1000u) ino->attr = FS_ATTR_FIFO;
    ino->nlink = 1;

    struct tmpfs_dent *d = dent_alloc(pres.ino->id, ino->id, base);
    if (!d) {
        ino->used = false;
        spin_unlock_irqrestore(&tmpfs_lock, flags);
        return ABI_ENOSPC;
    }
    pres.ino->mtime = pres.ino->ctime = now;
    fill_node(ti, out, ino, base, pres.ino->id);
    spin_unlock_irqrestore(&tmpfs_lock, flags);
    return 0;
}

static int tmpfs_mkdir(struct tmpfs_inst *ti, const char *path,
                       fs_node_t *out) {
    if (!path) return ABI_EINVAL;
    fs_node_t dummy;
    if (!out) out = &dummy;
    uint64_t flags;
    spin_lock_irqsave(&tmpfs_lock, &flags);

    char parent_path[FS_PATH_MAX];
    char base[FS_MAX_NAME];
    struct twalk_res pres;
    int r = split_parent_walk(ti, path, parent_path, base, &pres);
    if (r) {
        spin_unlock_irqrestore(&tmpfs_lock, flags);
        return r;
    }
    if (dent_find(pres.ino->id, base)) {
        spin_unlock_irqrestore(&tmpfs_lock, flags);
        return ABI_EEXIST;
    }

    struct tmpfs_inode *ino = ino_alloc((uint8_t)(ti - tmpfs_inst));
    if (!ino) {
        spin_unlock_irqrestore(&tmpfs_lock, flags);
        return ABI_ENOSPC;
    }
    struct task *t = task_current();
    int64_t now = rtc_unix_time();
    ino->is_dir = true;
    ino->attr = 0x10;
    ino->mode = 0755;
    ino->uid = t ? t->uid : 0;
    ino->gid = t ? t->gid : 0;
    ino->atime = ino->mtime = ino->ctime = now;
    ino->nlink = 1;

    struct tmpfs_dent *d = dent_alloc(pres.ino->id, ino->id, base);
    if (!d) {
        ino->used = false;
        spin_unlock_irqrestore(&tmpfs_lock, flags);
        return ABI_ENOSPC;
    }
    pres.ino->mtime = pres.ino->ctime = now;
    fill_node(ti, out, ino, base, pres.ino->id);
    spin_unlock_irqrestore(&tmpfs_lock, flags);
    return 0;
}

static int tmpfs_unlink(struct tmpfs_inst *ti, const char *path) {
    if (!path) return ABI_EINVAL;
    uint64_t flags;
    spin_lock_irqsave(&tmpfs_lock, &flags);
    struct twalk_res res;
    int r = twalk(ti, path, false, &res);
    if (r) {
        spin_unlock_irqrestore(&tmpfs_lock, flags);
        return r;
    }
    if (res.ino->is_dir) {
        spin_unlock_irqrestore(&tmpfs_lock, flags);
        return ABI_EISDIR;
    }
    struct tmpfs_dent *d = dent_find(res.parent, res.name);
    if (!d) {
        spin_unlock_irqrestore(&tmpfs_lock, flags);
        return ABI_ENOENT;
    }
    unlink_dent(d);
    struct tmpfs_inode *parent = ino_by_id(res.parent);
    if (parent) parent->mtime = parent->ctime = rtc_unix_time();
    spin_unlock_irqrestore(&tmpfs_lock, flags);
    return 0;
}

static int tmpfs_rmdir(struct tmpfs_inst *ti, const char *path) {
    if (!path) return ABI_EINVAL;
    uint64_t flags;
    spin_lock_irqsave(&tmpfs_lock, &flags);
    struct twalk_res res;
    int r = twalk(ti, path, false, &res);
    if (r) {
        spin_unlock_irqrestore(&tmpfs_lock, flags);
        return r;
    }
    if (!res.ino->is_dir) {
        spin_unlock_irqrestore(&tmpfs_lock, flags);
        return ABI_ENOTDIR;
    }
    if (res.ino->id == ti->root_id) {
        spin_unlock_irqrestore(&tmpfs_lock, flags);
        return ABI_EINVAL;
    }
    for (uint32_t i = 0; i < TMPFS_MAX_DENTS; i++) {
        if (tmpfs_dents[i].used && tmpfs_dents[i].parent == res.ino->id) {
            spin_unlock_irqrestore(&tmpfs_lock, flags);
            return ABI_ENOTEMPTY;
        }
    }
    struct tmpfs_dent *d = dent_find(res.parent, res.name);
    if (!d) {
        spin_unlock_irqrestore(&tmpfs_lock, flags);
        return ABI_ENOENT;
    }
    unlink_dent(d);
    struct tmpfs_inode *parent = ino_by_id(res.parent);
    if (parent) parent->mtime = parent->ctime = rtc_unix_time();
    spin_unlock_irqrestore(&tmpfs_lock, flags);
    return 0;
}

static int tmpfs_utimens_common(struct tmpfs_inode *ino, int64_t atime,
                                int64_t mtime) {
    if (atime >= 0) ino->atime = atime;
    if (mtime >= 0) ino->mtime = mtime;
    ino->ctime = rtc_unix_time();
    return 0;
}

static int tmpfs_utimens(struct tmpfs_inst *ti, const char *path,
                         int64_t atime, int64_t mtime) {
    if (!path) return ABI_EINVAL;
    uint64_t flags;
    spin_lock_irqsave(&tmpfs_lock, &flags);
    struct twalk_res res;
    int r = twalk(ti, path, true, &res);
    if (!r) r = tmpfs_utimens_common(res.ino, atime, mtime);
    spin_unlock_irqrestore(&tmpfs_lock, flags);
    return r;
}

static int tmpfs_node_utimens(struct tmpfs_inst *ti, fs_node_t *node,
                              int64_t atime, int64_t mtime) {
    (void)ti;
    if (!node) return ABI_EINVAL;
    uint64_t flags;
    spin_lock_irqsave(&tmpfs_lock, &flags);
    struct tmpfs_inode *ino = ino_by_id(node->cluster);
    int r = ino ? tmpfs_utimens_common(ino, atime, mtime) : ABI_ENOENT;
    spin_unlock_irqrestore(&tmpfs_lock, flags);
    return r;
}

static bool tmpfs_sync(void) {
    return true;
}

static bool tmpfs_readlink(struct tmpfs_inst *ti, const char *path,
                           char *buf, uint32_t size) {
    if (!path || !buf || !size) return false;
    uint64_t flags;
    spin_lock_irqsave(&tmpfs_lock, &flags);
    struct twalk_res res;
    int r = twalk(ti, path, false, &res);
    bool ok = false;
    if (!r && (res.ino->attr & FS_ATTR_SYMLINK)) {
        uint32_t n = res.ino->size;
        if (n > size) n = size;
        if (res.ino->data && n) memcpy(buf, res.ino->data, n);
        if (n < size) buf[n] = 0;
        ok = true;
    }
    spin_unlock_irqrestore(&tmpfs_lock, flags);
    return ok;
}

static int tmpfs_chmod(struct tmpfs_inst *ti, fs_node_t *node, uint32_t mode) {
    (void)ti;
    if (!node) return ABI_EINVAL;
    uint64_t flags;
    spin_lock_irqsave(&tmpfs_lock, &flags);
    struct tmpfs_inode *ino = ino_by_id(node->cluster);
    int r = ABI_ENOENT;
    if (ino) {
        ino->mode = mode & 07777u;
        ino->ctime = rtc_unix_time();
        node->mode = ino->mode;
        r = 0;
    }
    spin_unlock_irqrestore(&tmpfs_lock, flags);
    return r;
}

static int tmpfs_symlink(struct tmpfs_inst *ti, const char *target,
                         const char *path, fs_node_t *out) {
    if (!target || !path) return ABI_EINVAL;
    fs_node_t dummy;
    if (!out) out = &dummy;
    uint64_t flags;
    spin_lock_irqsave(&tmpfs_lock, &flags);

    char parent_path[FS_PATH_MAX];
    char base[FS_MAX_NAME];
    struct twalk_res pres;
    int r = split_parent_walk(ti, path, parent_path, base, &pres);
    if (r) {
        spin_unlock_irqrestore(&tmpfs_lock, flags);
        return r;
    }
    if (dent_find(pres.ino->id, base)) {
        spin_unlock_irqrestore(&tmpfs_lock, flags);
        return ABI_EEXIST;
    }

    struct tmpfs_inode *ino = ino_alloc((uint8_t)(ti - tmpfs_inst));
    if (!ino) {
        spin_unlock_irqrestore(&tmpfs_lock, flags);
        return ABI_ENOSPC;
    }
    uint32_t tlen = 0;
    while (target[tlen]) tlen++;
    r = ino_ensure_cap(ino, tlen + 1);
    if (r) {
        ino->used = false;
        spin_unlock_irqrestore(&tmpfs_lock, flags);
        return r;
    }
    memcpy(ino->data, target, tlen + 1);
    ino->size = tlen;
    struct task *t = task_current();
    int64_t now = rtc_unix_time();
    ino->attr = FS_ATTR_SYMLINK;
    ino->mode = 0777;
    ino->uid = t ? t->uid : 0;
    ino->gid = t ? t->gid : 0;
    ino->atime = ino->mtime = ino->ctime = now;
    ino->nlink = 1;

    struct tmpfs_dent *d = dent_alloc(pres.ino->id, ino->id, base);
    if (!d) {
        ino->used = false;
        if (ino->data) {
            tmpfs_inst[ino->inst].used_bytes -= ino->cap;
            tmpfs_used_bytes -= ino->cap;
            kfree(ino->data);
            ino->data = NULL;
            ino->cap = 0;
        }
        spin_unlock_irqrestore(&tmpfs_lock, flags);
        return ABI_ENOSPC;
    }
    pres.ino->mtime = pres.ino->ctime = now;
    fill_node(ti, out, ino, base, pres.ino->id);
    spin_unlock_irqrestore(&tmpfs_lock, flags);
    return 0;
}

static int tmpfs_link(struct tmpfs_inst *ti, const char *oldpath,
                      const char *newpath) {
    if (!oldpath || !newpath) return ABI_EINVAL;
    /*
     * vfs_link passes the old path unstripped, unlike every other
     * op; accept both forms so hardlinks work from either caller.
     * what an human slop hack..
     */
    const char *old = oldpath;
    if (!strncasecmp(old, "/tmp/", 5)) old += 4;
    else if (!strcasecmp(old, "/tmp")) old += 4;
    else if (!strncasecmp(old, "/dev/shm/", 9)) old += 8;
    else if (!strcasecmp(old, "/dev/shm")) old += 8;

    uint64_t flags;
    spin_lock_irqsave(&tmpfs_lock, &flags);

    struct twalk_res ores;
    int r = twalk(ti, old, false, &ores);
    if (r) {
        spin_unlock_irqrestore(&tmpfs_lock, flags);
        return r;
    }
    if (ores.ino->is_dir) {
        spin_unlock_irqrestore(&tmpfs_lock, flags);
        return ABI_EPERM;
    }

    char parent_path[FS_PATH_MAX];
    char base[FS_MAX_NAME];
    struct twalk_res pres;
    r = split_parent_walk(ti, newpath, parent_path, base, &pres);
    if (r) {
        spin_unlock_irqrestore(&tmpfs_lock, flags);
        return r;
    }
    if (dent_find(pres.ino->id, base)) {
        spin_unlock_irqrestore(&tmpfs_lock, flags);
        return ABI_EEXIST;
    }
    if (ores.ino->inst != (uint8_t)(ti - tmpfs_inst)) {
        spin_unlock_irqrestore(&tmpfs_lock, flags);
        return ABI_EXDEV;
    }
    struct tmpfs_dent *d = dent_alloc(pres.ino->id, ores.ino->id, base);
    if (!d) {
        spin_unlock_irqrestore(&tmpfs_lock, flags);
        return ABI_ENOSPC;
    }
    ores.ino->nlink++;
    ores.ino->unlinked = false;
    pres.ino->mtime = pres.ino->ctime = rtc_unix_time();
    spin_unlock_irqrestore(&tmpfs_lock, flags);
    return 0;
}

static int tmpfs_rename(struct tmpfs_inst *ti, const char *oldpath,
                        const char *newpath) {
    if (!oldpath || !newpath) return ABI_EINVAL;
    uint64_t flags;
    spin_lock_irqsave(&tmpfs_lock, &flags);

    struct twalk_res ores;
    int r = twalk(ti, oldpath, false, &ores);
    if (r) {
        spin_unlock_irqrestore(&tmpfs_lock, flags);
        return r;
    }
    struct tmpfs_dent *od = dent_find(ores.parent, ores.name);
    if (!od) {
        spin_unlock_irqrestore(&tmpfs_lock, flags);
        return ABI_ENOENT;
    }

    char parent_path[FS_PATH_MAX];
    char base[FS_MAX_NAME];
    struct twalk_res pres;
    r = split_parent_walk(ti, newpath, parent_path, base, &pres);
    if (r) {
        spin_unlock_irqrestore(&tmpfs_lock, flags);
        return r;
    }

    if (ores.ino->is_dir) {
        uint32_t up = pres.ino->id;
        for (uint32_t i = 0; i < 64 && up; i++) {
            if (up == ores.ino->id) {
                spin_unlock_irqrestore(&tmpfs_lock, flags);
                return ABI_EINVAL;
            }
            struct tmpfs_dent *pd = NULL;
            for (uint32_t j = 0; j < TMPFS_MAX_DENTS; j++) {
                if (tmpfs_dents[j].used && tmpfs_dents[j].inode == up) {
                    pd = &tmpfs_dents[j];
                    break;
                }
            }
            if (!pd || pd->parent == up) break;
            up = pd->parent;
        }
    }

    struct tmpfs_dent *td = dent_find(pres.ino->id, base);
    if (td && td != od) {
        struct tmpfs_inode *tino = ino_by_id(td->inode);
        if (tino && tino->is_dir != ores.ino->is_dir) {
            spin_unlock_irqrestore(&tmpfs_lock, flags);
            return ores.ino->is_dir ? ABI_ENOTDIR : ABI_EISDIR;
        }
        if (tino && tino->is_dir) {
            bool empty = true;
            for (uint32_t i = 0; i < TMPFS_MAX_DENTS; i++) {
                if (tmpfs_dents[i].used &&
                    tmpfs_dents[i].parent == tino->id) {
                    empty = false;
                    break;
                }
            }
            if (!empty) {
                spin_unlock_irqrestore(&tmpfs_lock, flags);
                return ABI_ENOTEMPTY;
            }
        }
        unlink_dent(td);
    }

    int64_t now = rtc_unix_time();
    od->parent = pres.ino->id;
    memset(od->name, 0, sizeof od->name);
    size_t n = 0;
    while (base[n] && n < FS_MAX_NAME - 1) {
        od->name[n] = base[n];
        n++;
    }
    od->name[n] = 0;
    struct tmpfs_inode *op = ino_by_id(ores.parent);
    if (op) op->mtime = op->ctime = now;
    pres.ino->mtime = pres.ino->ctime = now;
    spin_unlock_irqrestore(&tmpfs_lock, flags);
    return 0;
}

static int tmpfs_chown(struct tmpfs_inst *ti, fs_node_t *node,
                       int uid, int gid) {
    (void)ti;
    if (!node) return ABI_EINVAL;
    uint64_t flags;
    spin_lock_irqsave(&tmpfs_lock, &flags);
    struct tmpfs_inode *ino = ino_by_id(node->cluster);
    int r = ABI_ENOENT;
    if (ino) {
        if (uid >= 0) ino->uid = (uint32_t)uid;
        if (gid >= 0) ino->gid = (uint32_t)gid;
        ino->ctime = rtc_unix_time();
        node->uid = ino->uid;
        node->gid = ino->gid;
        r = 0;
    }
    spin_unlock_irqrestore(&tmpfs_lock, flags);
    return r;
}

static int tmpfs_statfs(struct tmpfs_inst *ti, fs_statfs_t *out) {
    if (!out) return ABI_EINVAL;
    uint64_t flags;
    spin_lock_irqsave(&tmpfs_lock, &flags);
    uint32_t used_blocks = (uint32_t)((ti->used_bytes + 4095) / 4096);
    uint32_t total_blocks = (uint32_t)(ti->limit / 4096);
    uint32_t free_inodes = 0;
    for (uint32_t i = 0; i < TMPFS_MAX_INODES; i++)
        if (!tmpfs_inodes[i].used) free_inodes++;
    memset(out, 0, sizeof *out);
    out->total_blocks = total_blocks;
    out->free_blocks = total_blocks > used_blocks
        ? total_blocks - used_blocks : 0;
    out->total_inodes = TMPFS_MAX_INODES;
    out->free_inodes = free_inodes;
    out->block_size = 4096;
    out->name_max = FS_MAX_NAME - 1;
    spin_unlock_irqrestore(&tmpfs_lock, flags);
    return 0;
}

static int tmpfs_open(struct tmpfs_inst *ti, const fs_node_t *node) {
    (void)ti;
    if (!node) return ABI_EINVAL;
    uint64_t flags;
    spin_lock_irqsave(&tmpfs_lock, &flags);
    struct tmpfs_inode *ino = ino_by_id(node->cluster);
    int r = ino ? 0 : ABI_ENOENT;
    if (ino) ino->refs++;
    spin_unlock_irqrestore(&tmpfs_lock, flags);
    return r;
}

static void tmpfs_release(struct tmpfs_inst *ti, const fs_node_t *node) {
    (void)ti;
    if (!node) return;
    uint64_t flags;
    spin_lock_irqsave(&tmpfs_lock, &flags);
    struct tmpfs_inode *ino = ino_by_id(node->cluster);
    if (ino) {
        if (ino->refs) ino->refs--;
        ino_maybe_free(ino);
    }
    spin_unlock_irqrestore(&tmpfs_lock, flags);
}

/*
 * One ops table per instance: the wrappers bind the instance
 * index so /tmp and /dev/shm keep separate roots and quotas
 * behind the same implementation.
 * im too lazy to witre some new code iykyk
 */
#define TMPFS_DEFINE_OPS(tag, idx)                                                \
    static bool tag##_iterate(const fs_node_t *d, uint32_t i, fs_node_t *o) {     \
        return tmpfs_iterate(&tmpfs_inst[idx], d, i, o);                          \
    }                                                                             \
    static bool tag##_lookup(const char *p, fs_node_t *o) {                       \
        return tmpfs_lookup(&tmpfs_inst[idx], p, o);                              \
    }                                                                             \
    static bool tag##_lstat(const char *p, fs_node_t *o) {                        \
        return tmpfs_lstat(&tmpfs_inst[idx], p, o);                               \
    }                                                                             \
    static bool tag##_read(const fs_node_t *n, uint32_t off, void *b, uint32_t l) {\
        return tmpfs_read(&tmpfs_inst[idx], n, off, b, l);                        \
    }                                                                             \
    static int tag##_write(fs_node_t *n, uint32_t off, const void *b, uint32_t l) {\
        return tmpfs_write(&tmpfs_inst[idx], n, off, b, l);                       \
    }                                                                             \
    static int tag##_truncate(fs_node_t *n) {                                     \
        return tmpfs_truncate(&tmpfs_inst[idx], n);                               \
    }                                                                             \
    static int tag##_resize(fs_node_t *n, uint32_t s) {                           \
        return tmpfs_resize(&tmpfs_inst[idx], n, s);                              \
    }                                                                             \
    static int tag##_create(const char *p, fs_node_t *o, uint32_t m,              \
                            uint32_t u, uint32_t g) {                             \
        return tmpfs_create(&tmpfs_inst[idx], p, o, m, u, g);                     \
    }                                                                             \
    static int tag##_mkdir(const char *p, fs_node_t *o) {                         \
        return tmpfs_mkdir(&tmpfs_inst[idx], p, o);                               \
    }                                                                             \
    static int tag##_unlink(const char *p) {                                      \
        return tmpfs_unlink(&tmpfs_inst[idx], p);                                 \
    }                                                                             \
    static int tag##_rmdir(const char *p) {                                       \
        return tmpfs_rmdir(&tmpfs_inst[idx], p);                                  \
    }                                                                             \
    static int tag##_utimens(const char *p, int64_t a, int64_t m) {               \
        return tmpfs_utimens(&tmpfs_inst[idx], p, a, m);                          \
    }                                                                             \
    static int tag##_node_utimens(fs_node_t *n, int64_t a, int64_t m) {           \
        return tmpfs_node_utimens(&tmpfs_inst[idx], n, a, m);                     \
    }                                                                             \
    static bool tag##_readlink(const char *p, char *b, uint32_t s) {              \
        return tmpfs_readlink(&tmpfs_inst[idx], p, b, s);                         \
    }                                                                             \
    static int tag##_chmod(fs_node_t *n, uint32_t m) {                            \
        return tmpfs_chmod(&tmpfs_inst[idx], n, m);                               \
    }                                                                             \
    static int tag##_symlink(const char *t, const char *p, fs_node_t *o) {        \
        return tmpfs_symlink(&tmpfs_inst[idx], t, p, o);                          \
    }                                                                             \
    static int tag##_link(const char *o, const char *n) {                         \
        return tmpfs_link(&tmpfs_inst[idx], o, n);                                \
    }                                                                             \
    static int tag##_rename(const char *o, const char *n) {                       \
        return tmpfs_rename(&tmpfs_inst[idx], o, n);                              \
    }                                                                             \
    static int tag##_chown(fs_node_t *n, int u, int g) {                          \
        return tmpfs_chown(&tmpfs_inst[idx], n, u, g);                            \
    }                                                                             \
    static int tag##_statfs(fs_statfs_t *o) {                                     \
        return tmpfs_statfs(&tmpfs_inst[idx], o);                                 \
    }                                                                             \
    static int tag##_open(const fs_node_t *n) {                                   \
        return tmpfs_open(&tmpfs_inst[idx], n);                                   \
    }                                                                             \
    static void tag##_release(const fs_node_t *n) {                               \
        tmpfs_release(&tmpfs_inst[idx], n);                                       \
    }                                                                             \
    static const struct fs_ops tag##_ops = {                                      \
        .iterate = tag##_iterate,                                                 \
        .lookup = tag##_lookup,                                                   \
        .lstat = tag##_lstat,                                                     \
        .read = tag##_read,                                                       \
        .write = tag##_write,                                                     \
        .truncate = tag##_truncate,                                               \
        .resize = tag##_resize,                                                   \
        .create = tag##_create,                                                   \
        .mkdir = tag##_mkdir,                                                     \
        .unlink = tag##_unlink,                                                   \
        .rmdir = tag##_rmdir,                                                     \
        .utimens = tag##_utimens,                                                 \
        .node_utimens = tag##_node_utimens,                                       \
        .sync = tmpfs_sync,                                                       \
        .readlink = tag##_readlink,                                               \
        .chmod = tag##_chmod,                                                     \
        .symlink = tag##_symlink,                                                 \
        .link = tag##_link,                                                       \
        .rename = tag##_rename,                                                   \
        .chown = tag##_chown,                                                     \
        .statfs = tag##_statfs,                                                   \
        .open = tag##_open,                                                       \
        .release = tag##_release,                                                 \
    };

TMPFS_DEFINE_OPS(tmpfs_tmp, 0)
TMPFS_DEFINE_OPS(tmpfs_shm, 1)
TMPFS_DEFINE_OPS(tmpfs_run, 2)

static bool tmpfs_make_root(struct tmpfs_inst *ti, uint8_t inst, uint64_t limit,
                            const struct fs_ops *ops) {
    struct tmpfs_inode *root = ino_alloc(inst);
    if (!root) return false;
    int64_t now = rtc_unix_time();
    root->is_dir = true;
    root->attr = 0x10;
    root->mode = 0777;
    root->atime = root->mtime = root->ctime = now;
    root->nlink = 2;
    ti->root_id = root->id;
    ti->used_bytes = 0;
    ti->limit = limit;
    ti->ops = ops;
    return true;
}

bool tmpfs_init(void) {
    memset(tmpfs_inodes, 0, sizeof tmpfs_inodes);
    memset(tmpfs_dents, 0, sizeof tmpfs_dents);
    memset(tmpfs_inst, 0, sizeof tmpfs_inst);
    tmpfs_next_id = 1;
    tmpfs_used_bytes = 0;

    if (!tmpfs_make_root(&tmpfs_inst[0], 0, TMPFS_TMP_LIMIT, &tmpfs_tmp_ops))
        return false;
    if (!tmpfs_make_root(&tmpfs_inst[1], 1, TMPFS_SHM_LIMIT, &tmpfs_shm_ops))
        return false;
    if (!tmpfs_make_root(&tmpfs_inst[2], 2, TMPFS_RUN_LIMIT, &tmpfs_run_ops))
        return false;

    if (!vfs_mount("/tmp", &tmpfs_tmp_ops)) return false;
    if (!vfs_mount("/dev/shm", &tmpfs_shm_ops)) return false;
    if (!vfs_mount("/run", &tmpfs_run_ops)) return false;
    /*
     * Intermediate directory symlinks are not followed by the VFS path
     * resolver, so mount the same instance at /var/run as well.
     */
    if (!vfs_mount("/var/run", &tmpfs_run_ops)) return false;
    return true;
}
