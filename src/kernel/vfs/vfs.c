#include "kernel/vfs/vfs.h"
#include "kernel/kprintf/kprintf.h"
#include "kernel/sync/sync.h"
#include "abi/abi.h"
#include "kernel/mm/pagecache/pcache.h"
#include "kernel/multitask/task.h"
#include "kernel/mm/heap/heap.h"
#include "kernel/fd/inotify.h"

#include "kernel/lib/string.h"
#include "kernel/lib/string.h"

static mount_ns_t kernel_ns;

static struct mount_ns *current_ns(void) {
    struct task *t = task_current();
    if (t && t->mnt_ns) return t->mnt_ns;
    return &kernel_ns;
}

struct mount_ns *mount_ns_kernel(void) { return &kernel_ns; }

struct mount_ns *mount_ns_clone(struct mount_ns *ns) {
    if (!ns) ns = &kernel_ns;
    struct mount_ns *copy = kmalloc(sizeof(struct mount_ns));
    if (!copy) return NULL;
    *copy = *ns;
    copy->refcount = 1;
    return copy;
}

void mount_ns_unref(struct mount_ns *ns) {
    if (!ns || ns == &kernel_ns) return;
    if (__atomic_sub_fetch(&ns->refcount, 1, __ATOMIC_RELAXED) == 0)
        kfree(ns);
}

#define mounts (current_ns()->mounts)
#define mount_count (current_ns()->mount_count)
#define vfs_default_ops (current_ns()->default_ops)

static bool path_dirs_searchable(const char *path, struct task *t);

static int vfs_path_searchable(const char *path) {
    struct task *t = task_current();
    if (t && t->euid != 0 && path && path[0] == '/' && !path_dirs_searchable(path, t))
        return ABI_EACCES;
    return 0;
}

#define VFS_PATH_CACHE_SIZE 64

typedef struct {
    bool used;
    char path[FS_PATH_MAX];
    fs_node_t node;
    struct mount_ns *ns;
} vfs_path_entry_t;

static vfs_path_entry_t vfs_path_cache[VFS_PATH_CACHE_SIZE];
static spinlock_t vfs_path_lock = SPINLOCK_INIT;
static spinlock_t vfs_mount_lock = SPINLOCK_INIT;
static uint32_t vfs_path_victim;

void vfs_path_flush(void) {
    spin_lock(&vfs_path_lock);
    for (uint32_t i = 0; i < VFS_PATH_CACHE_SIZE; i++) vfs_path_cache[i].used = false;
    spin_unlock(&vfs_path_lock);
}

static bool vfs_path_get(const char *path, fs_node_t *out) {
    if (!path || !out) return false;
    struct mount_ns *ns = current_ns();
    spin_lock(&vfs_path_lock);
    for (uint32_t i = 0; i < VFS_PATH_CACHE_SIZE; i++) {
        vfs_path_entry_t *e = &vfs_path_cache[i];
        if (e->used && e->ns == ns && !strcmp(e->path, path)) {
            *out = e->node;
            spin_unlock(&vfs_path_lock);
            return true;
        }
    }
    spin_unlock(&vfs_path_lock);
    return false;
}

static void vfs_path_put(const char *path, const fs_node_t *node) {
    if (!path || !node) return;
    size_t n = strlen(path);
    if (n >= FS_PATH_MAX) return;
    struct mount_ns *ns = current_ns();
    spin_lock(&vfs_path_lock);
    for (uint32_t i = 0; i < VFS_PATH_CACHE_SIZE; i++) {
        vfs_path_entry_t *e = &vfs_path_cache[i];
        if (e->used && e->ns == ns && !strcmp(e->path, path)) {
            e->node = *node;
            spin_unlock(&vfs_path_lock);
            return;
        }
    }
    for (uint32_t i = 0; i < VFS_PATH_CACHE_SIZE; i++) {
        vfs_path_entry_t *e = &vfs_path_cache[i];
        if (!e->used) {
            memcpy(e->path, path, n + 1);
            e->node = *node;
            e->ns = ns;
            e->used = true;
            spin_unlock(&vfs_path_lock);
            return;
        }
    }
    vfs_path_entry_t *e = &vfs_path_cache[vfs_path_victim++ % VFS_PATH_CACHE_SIZE];
    memcpy(e->path, path, n + 1);
    e->node = *node;
    e->ns = ns;
    e->used = true;
    spin_unlock(&vfs_path_lock);
}

static bool path_has_prefix(const char *path, const char *prefix, size_t plen) {
    if (!path || !prefix) return false;
    if (strncasecmp(path, prefix, plen) != 0) return false;
    char p = path[plen];
    return p == 0 || p == '/';
}

bool vfs_set_default(const struct fs_ops *ops) {
    if (!ops) return false;
    vfs_default_ops = ops;
    return true;
}

bool vfs_mount(const char *prefix, const struct fs_ops *ops) {
    if (!prefix || !ops) return false;
    size_t n = strlen(prefix);
    while (n > 1 && prefix[n - 1] == '/') n--;
    if (n == 0 || (n == 1 && prefix[0] == '/')) return false;
    if (n >= FS_MAX_NAME) return false;
    uint64_t flags;
    spin_lock_irqsave(&vfs_mount_lock, &flags);
    if (mount_count >= VFS_MAX_MOUNTS) {
        spin_unlock_irqrestore(&vfs_mount_lock, flags);
        return false;
    }
    memcpy(mounts[mount_count].prefix, prefix, n);
    mounts[mount_count].prefix[n] = 0;
    mounts[mount_count].plen = n;
    mounts[mount_count].ops = ops;
    mount_count++;
    spin_unlock_irqrestore(&vfs_mount_lock, flags);
    vfs_path_flush();
    return true;
}

bool vfs_lookup(const char *path, fs_node_t *out) {
    if (!path || !out) return false;

    if (vfs_path_get(path, out)) return true;

    size_t best = 0;
    int best_i = -1;
    const struct fs_ops *mops = NULL;
    uint64_t mflags;
    spin_lock_irqsave(&vfs_mount_lock, &mflags);
    for (uint32_t i = 0; i < mount_count; i++) {
        size_t L = mounts[i].plen;
        if (path_has_prefix(path, mounts[i].prefix, L)) {
            if (L > best) {
                best = L;
                best_i = (int)i;
            }
        }
    }
    if (best_i >= 0) mops = mounts[best_i].ops;
    spin_unlock_irqrestore(&vfs_mount_lock, mflags);

    bool ok;
    if (best_i >= 0 && mops) {
        ok = mops->lookup(path + best, out);
    } else if (vfs_default_ops && vfs_default_ops->lookup) {
        ok = vfs_default_ops->lookup(path, out);
    } else {
        return false;
    }

    if (ok && best_i < 0) vfs_path_put(path, out);
    return ok;
}

static uint32_t default_entry_count(const fs_node_t *dir) {
    fs_node_t tmp;
    uint32_t n = 0;
    while (vfs_default_ops && vfs_default_ops->iterate &&
           vfs_default_ops->iterate(dir, n, &tmp))
        n++;
    return n;
}


bool vfs_iterate(const fs_node_t *dir, uint32_t index, fs_node_t *out) {
    if (!dir || !out || !dir->ops) return false;

    if (dir->ops->iterate && dir->ops->iterate(dir, index, out)) return true;

    if (dir->is_root && dir->ops == vfs_default_ops) {
        uint32_t base = default_entry_count(dir);
        if (index < base) return false;
        uint32_t m = index - base;
        if (m >= mount_count) return false;
        const char *p = mounts[m].prefix;
        while (*p == '/') p++;
        uint32_t n = (uint32_t)strnlen(p, FS_MAX_NAME - 1);
        if (vfs_default_ops && vfs_default_ops->lookup) {
            char bare[FS_MAX_NAME];
            memcpy(bare, p, n);
            bare[n] = 0;
            fs_node_t probe;
            if (vfs_default_ops->lookup(bare, &probe)) return false;
        }
        memset(out->name, 0, FS_MAX_NAME);
        memcpy(out->name, p, n);
        out->attr = 0x10;
        out->cluster = 0;
        out->size = 0;
        out->is_dir = true;
        out->is_root = false;
        out->dir_cluster = 0;
        out->dir_index = 0;
        out->ops = mounts[m].ops;
        out->dev_id = 0;
        out->mode = 0755;
        out->uid = 0;
        out->gid = 0;
        out->mode_valid = true;
        out->cache_key = 0;
        return true;
    }

    return false;
}

bool vfs_read(const fs_node_t *node, uint32_t offset, void *buf, uint32_t len) {
    if (!node || !node->ops || !node->ops->read) return false;
    return node->ops->read(node, offset, buf, len);
}

int vfs_write(fs_node_t *node, uint32_t offset, const void *buf, uint32_t len) {
    if (!node || !node->ops || !node->ops->write) return -1;
    vfs_path_flush();
    pcache_write_through(node, offset, buf, len);
    return node->ops->write(node, offset, buf, len);
}

int vfs_truncate(fs_node_t *node) {
    if (!node || !node->ops || !node->ops->truncate) return -1;
    int r = node->ops->truncate(node);
    if (r == 0) vfs_path_flush();
    return r;
}

int vfs_resize(fs_node_t *node, uint32_t size) {
    if (!node || !node->ops || !node->ops->resize) return -1;
    int r = node->ops->resize(node, size);
    if (r == 0) vfs_path_flush();
    return r;
}

static int vfs_mount_for(const char *path, const struct fs_ops **ops_out) {
    size_t best = 0;
    int best_i = -1;
    uint64_t flags;
    spin_lock_irqsave(&vfs_mount_lock, &flags);
    for (uint32_t i = 0; i < mount_count; i++) {
        size_t L = mounts[i].plen;
        if (path_has_prefix(path, mounts[i].prefix, L)) {
            if (L > best) {
                best = L;
                best_i = (int)i;
            }
        }
    }
    if (best_i >= 0) *ops_out = mounts[best_i].ops;
    spin_unlock_irqrestore(&vfs_mount_lock, flags);

    if (best_i >= 0) return (int)best;
    if (vfs_default_ops) {
        *ops_out = vfs_default_ops;
        return 0;
    }
    return -1;
}

bool vfs_lstat(const char *path, fs_node_t *out) {
    if (!path || !out) return false;
    if (vfs_path_searchable(path)) return false;
    const struct fs_ops *ops = NULL;
    int strip = vfs_mount_for(path, &ops);
    if (strip < 0 || !ops) return false;
    if (ops->lstat) return ops->lstat(path + strip, out);
    return vfs_lookup(path, out);
}

int vfs_create(const char *path, fs_node_t *out, uint32_t mode, uint32_t uid, uint32_t gid) {
    int pr = vfs_path_searchable(path);
    if (pr) return pr;
    const struct fs_ops *ops = NULL;
    int strip = vfs_mount_for(path, &ops);
    if (strip < 0 || !ops || !ops->create) return ABI_ENOENT;
    int r = ops->create(path + strip, out, mode, uid, gid);
    if (r == 0) {
        vfs_path_flush();
        inotify_event_path(path, IN_CREATE, 0);
    }
    return r;
}

int vfs_mkdir(const char *path, fs_node_t *out) {
    int pr = vfs_path_searchable(path);
    if (pr) return pr;
    const struct fs_ops *ops = NULL;
    int strip = vfs_mount_for(path, &ops);
    if (strip < 0 || !ops || !ops->mkdir) return ABI_ENOENT;
    int r = ops->mkdir(path + strip, out);
    if (r == 0) {
        vfs_path_flush();
        inotify_event_path(path, IN_CREATE | IN_ISDIR, 0);
    }
    return r;
}

int vfs_unlink(const char *path) {
    int pr = vfs_path_searchable(path);
    if (pr) return pr;
    const struct fs_ops *ops = NULL;
    int strip = vfs_mount_for(path, &ops);
    if (strip < 0 || !ops || !ops->unlink) return ABI_ENOENT;
    int r = ops->unlink(path + strip);
    if (r == 0) {
        vfs_path_flush();
        inotify_event_path(path, IN_DELETE | IN_DELETE_SELF, 0);
    }
    return r;
}

int vfs_rmdir(const char *path) {
    int pr = vfs_path_searchable(path);
    if (pr) return pr;
    const struct fs_ops *ops = NULL;
    int strip = vfs_mount_for(path, &ops);
    if (strip < 0 || !ops || !ops->rmdir) return ABI_ENOENT;
    int r = ops->rmdir(path + strip);
    if (r == 0) {
        vfs_path_flush();
        inotify_event_path(path, IN_DELETE | IN_DELETE_SELF | IN_ISDIR, 0);
    }
    return r;
}

int vfs_utimens(const char *path, int64_t atime, int64_t mtime) {
    int pr = vfs_path_searchable(path);
    if (pr) return pr;
    const struct fs_ops *ops = NULL;
    int strip = vfs_mount_for(path, &ops);
    if (strip < 0 || !ops || !ops->utimens) return ABI_EROFS;
    int r = ops->utimens(path + strip, atime, mtime);
    if (r == 0) {
        vfs_path_flush();
        inotify_event_path(path, IN_ATTRIB, 0);
    }
    return r;
}

int vfs_node_utimens(fs_node_t *node, int64_t atime, int64_t mtime) {
    if (!node || !node->ops || !node->ops->node_utimens) return ABI_EROFS;
    int r = node->ops->node_utimens(node, atime, mtime);
    if (r == 0) vfs_path_flush();
    return r;
}

int vfs_link(const char *oldpath, const char *newpath) {
    int pr = vfs_path_searchable(oldpath);
    if (pr) return pr;
    pr = vfs_path_searchable(newpath);
    if (pr) return pr;
    const struct fs_ops *ops = NULL;
    int strip = vfs_mount_for(newpath, &ops);
    if (strip < 0 || !ops || !ops->link) return ABI_EXDEV;
    int r = ops->link(oldpath, newpath + strip);
    if (r == 0) {
        vfs_path_flush();
        inotify_event_path(newpath, IN_CREATE, 0);
    }
    return r;
}

int vfs_rename(const char *oldpath, const char *newpath) {
    int pr = vfs_path_searchable(oldpath);
    if (pr) return pr;
    pr = vfs_path_searchable(newpath);
    if (pr) return pr;
    const struct fs_ops *ops = NULL;
    const struct fs_ops *nops = NULL;
    int ostrip = vfs_mount_for(oldpath, &ops);
    int nstrip = vfs_mount_for(newpath, &nops);
    if (ostrip < 0 || nstrip < 0 || !ops || !ops->rename) return ABI_EXDEV;
    if (ops != nops) return ABI_EXDEV;
    bool is_dir = false;
    fs_node_t onode;
    if (fs_lookup(oldpath, &onode)) is_dir = onode.is_dir;
    uint32_t cookie = inotify_next_cookie();
    int r = ops->rename(oldpath + ostrip, newpath + nstrip);
    if (r == 0) {
        vfs_path_flush();
        inotify_event_path(oldpath,
                           IN_MOVED_FROM | IN_MOVE_SELF |
                           (is_dir ? IN_ISDIR : 0), cookie);
        inotify_event_path(newpath,
                           IN_MOVED_TO | (is_dir ? IN_ISDIR : 0), cookie);
    }
    return r;
}

int vfs_chown(const char *path, int uid, int gid) {
    int pr = vfs_path_searchable(path);
    if (pr) return pr;
    const struct fs_ops *ops = NULL;
    int strip = vfs_mount_for(path, &ops);
    if (strip < 0 || !ops || !ops->chown) return ABI_EROFS;
    fs_node_t node;
    if (!ops->lookup(path + strip, &node)) return ABI_ENOENT;
    int r = ops->chown(&node, uid, gid);
    if (r == 0) {
        vfs_path_flush();
        inotify_event_path(path, IN_ATTRIB, 0);
    }
    return r;
}

int vfs_node_chown(fs_node_t *node, int uid, int gid) {
    if (!node || !node->ops || !node->ops->chown) return ABI_EROFS;
    int r = node->ops->chown(node, uid, gid);
    if (r == 0) vfs_path_flush();
    return r;
}

int vfs_statfs(fs_statfs_t *out) {
    if (!out) return ABI_EINVAL;
    memset(out, 0, sizeof(*out));
    if (vfs_default_ops && vfs_default_ops->statfs) return vfs_default_ops->statfs(out);
    return ABI_ENOSYS;
}

int vfs_statfs_at(const char *path, fs_statfs_t *out) {
    if (!out) return ABI_EINVAL;
    memset(out, 0, sizeof(*out));
    if (path) {
        const struct fs_ops *ops = NULL;
        int strip = vfs_mount_for(path, &ops);
        if (strip > 0 && ops && ops->statfs) return ops->statfs(out);
        if (strip < 0) return ABI_ENOENT;
    }
    if (vfs_default_ops && vfs_default_ops->statfs) return vfs_default_ops->statfs(out);
    return ABI_ENOSYS;
}

int fs_node_opened(const fs_node_t *node) {
    if (!node || !node->ops || !node->ops->open) return 0;
    return node->ops->open(node);
}

void fs_node_released(const fs_node_t *node) {
    if (!node || !node->ops || !node->ops->release) return;
    node->ops->release(node);
}

bool vfs_sync(void) {
    pcache_sync_all();
    if (vfs_default_ops && vfs_default_ops->sync)
        return vfs_default_ops->sync();
    return false;
}

uint64_t fs_node_lock_key(const fs_node_t *node) {
    if (!node) return 0;
    if (node->cache_key) return node->cache_key;
    return ((uint64_t)(uintptr_t)node->ops << 32) ^ (uint64_t)node->cluster;
}

uint32_t fs_node_read_all(const fs_node_t *node, void *buf, uint32_t max) {
    if (!node || !buf) return 0;
    uint32_t want = node->size;
    if (want > max) want = max;
    if (want == 0) return 0;
    if (!vfs_read(node, 0, buf, want)) return 0;
    return want;
}

static bool path_dirs_searchable(const char *path, struct task *t) {
    char prefix[FS_PATH_MAX];
    prefix[0] = '/';
    size_t n = 1;
    const char *p = path;
    while (*p) {
        while (*p == '/') p++;
        if (!*p) break;
        const char *st = p;
        while (*p && *p != '/') p++;
        size_t len = (size_t)(p - st);
        if (!len) continue;
        bool last = (*p == 0);
        if (last) break;
        if (n + len + 2 >= sizeof prefix) return false;
        if (n > 1) prefix[n++] = '/';
        memcpy(prefix + n, st, len);
        n += len;
        prefix[n] = 0;
        fs_node_t node;
        if (!vfs_lookup(prefix, &node)) return false;
        if (!node.is_dir) return false;
        if (vfs_permission(&node, 1, t)) return false;
    }
    return true;
}

bool fs_lookup(const char *path, fs_node_t *out) {
    struct task *t = task_current();
    if (t && t->euid != 0 && path && path[0] == '/' && !path_dirs_searchable(path, t))
        return false;
    return vfs_lookup(path, out);
}

bool fs_iterate(const fs_node_t *dir, uint32_t index, fs_node_t *out) {
    return vfs_iterate(dir, index, out);
}

bool fs_node_read(const fs_node_t *node, uint32_t offset, void *buf, uint32_t len) {
    return vfs_read(node, offset, buf, len);
}

int fs_node_write(fs_node_t *node, uint32_t offset, const void *buf, uint32_t len) {
    return vfs_write(node, offset, buf, len);
}

int fs_node_truncate(fs_node_t *node) {
    return vfs_truncate(node);
}

int fs_node_resize(fs_node_t *node, uint32_t size) {
    return vfs_resize(node, size);
}

int fs_create(const char *path, fs_node_t *out, uint32_t mode, uint32_t uid, uint32_t gid) {
    return vfs_create(path, out, mode, uid, gid);
}

int fs_mkfifo(const char *path, fs_node_t *out, uint32_t mode, uint32_t uid, uint32_t gid) {
    return vfs_create(path, out, (mode & 07777) | 0x1000u, uid, gid);
}

int fs_mkdir(const char *path, fs_node_t *out) {
    return vfs_mkdir(path, out);
}

int fs_unlink(const char *path) {
    return vfs_unlink(path);
}

int fs_rmdir(const char *path) {
    return vfs_rmdir(path);
}

int fs_utimens(const char *path, int64_t atime, int64_t mtime) {
    return vfs_utimens(path, atime, mtime);
}

int fs_node_utimens(fs_node_t *node, int64_t atime, int64_t mtime) {
    return vfs_node_utimens(node, atime, mtime);
}

int fs_link(const char *oldpath, const char *newpath) {
    if (!oldpath || !newpath) return ABI_EINVAL;
    return vfs_link(oldpath, newpath);
}

int fs_rename(const char *oldpath, const char *newpath) {
    if (!oldpath || !newpath) return ABI_EINVAL;
    return vfs_rename(oldpath, newpath);
}

int fs_chown(const char *path, int uid, int gid) {
    if (!path) return ABI_EINVAL;
    return vfs_chown(path, uid, gid);
}

int fs_node_chown(fs_node_t *node, int uid, int gid) {
    return vfs_node_chown(node, uid, gid);
}

int fs_statfs(fs_statfs_t *out) {
    return vfs_statfs(out);
}

int vfs_permission(const fs_node_t *node, int want, struct task *t) {
    if (!node) return ABI_EINVAL;
    if (!t) return 0;
    if (t->euid == 0) return 0;

    uint32_t mode = node->mode_valid ? node->mode : (node->is_dir ? 0755 : 0644);
    int bits;
    if (t->euid == node->uid)
        bits = (mode >> 6) & 7;
    else {
        bool group = (t->egid == node->gid);
        if (!group)
            for (uint32_t i = 0; i < t->ngroups; i++)
                if (t->groups[i] == node->gid) { group = true; break; }
        bits = group ? (mode >> 3) & 7 : mode & 7;
    }

    if (want & 4 && !(bits & 4)) return ABI_EACCES;
    if (want & 2 && !(bits & 2)) return ABI_EACCES;
    if (want & 1 && !(bits & 1)) return ABI_EACCES;
    return 0;
}

bool fs_sync(void) {
    return vfs_sync();
}


bool vfs_readlink(const char *path, char *buf, uint32_t size) {
    if (!path || !buf || !size) return false;
    if (vfs_path_searchable(path)) return false;

    const struct fs_ops *ops = NULL;
    int strip = vfs_mount_for(path, &ops);
    if (strip < 0 || !ops || !ops->readlink) return false;

    return ops->readlink(path + strip, buf, size);
}

int vfs_symlink(const char *target, const char *path) {
    int pr = vfs_path_searchable(path);
    if (pr) return pr;
    const struct fs_ops *ops = NULL;
    int strip = vfs_mount_for(path, &ops);
    if (strip < 0 || !ops || !ops->symlink) return ABI_EOPNOTSUPP;
    int r = ops->symlink(target, path + strip, NULL);
    if (r == 0) inotify_event_path(path, IN_CREATE, 0);
    return r;
}

int fs_symlink(const char *target, const char *path) {
    if (!target || !path) return ABI_EINVAL;
    return vfs_symlink(target, path);
}

int fs_readlink(const char *path, char *buf, uint32_t size) {
    if (!path || !buf || !size) return ABI_EINVAL;
    if (!vfs_readlink(path, buf, size)) return ABI_EINVAL;
    return (int)strnlen(buf, size);
}
