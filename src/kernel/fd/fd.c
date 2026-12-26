#include "kernel/fd/fd.h"
#include "kernel/fd/pty.h"
#include "kernel/lib/string.h"
#include "kernel/kprintf/kprintf.h"
#include "kernel/panic/panic.h"
#include "kernel/mm/heap/heap.h"
#include "kernel/mm/slab/slab.h"
#include "kernel/crypto/random.h"
#include "kernel/fd/memfd.h"
#include "kernel/fd/epoll.h"
#include "kernel/fd/inotify.h"
#include "kernel/fs/fs.h"
#include "kernel/pipe/pipe.h"
#include "kernel/sync/sync.h"
#include "kernel/sync/preempt.h"
#include "kernel/multitask/task.h"
#include "kernel/uaccess/uaccess.h"
#include "drivers/keyboard/keyboard.h"
#include "kernel/tty/tty.h"
#include "graphics/video/video.h"
#include "kernel/mm/vmm/vmm.h"
#include "kernel/mm/vmm/vmspace.h"
#include "kernel/vfs/vfs.h"

static int fd_may_create_in(struct task *t, const char *path) {
    if (!t || t->euid == 0) return 0;
    char parent[64];
    size_t n = 0;
    while (path[n]) n++;
    while (n > 1 && path[n - 1] == '/') n--;
    size_t slash = n;
    while (slash > 0 && path[slash - 1] != '/') slash--;
    if (slash <= 1) {
        parent[0] = '/';
        parent[1] = 0;
    } else {
        size_t plen = slash - 1;
        if (plen >= sizeof parent) return FD_ENAMETOOLONG;
        memcpy(parent, path, plen);
        parent[plen] = 0;
    }
    fs_node_t dir;
    if (!fs_lookup(parent, &dir)) return FD_ENOENT;
    return vfs_permission(&dir, 3, t);
}

static struct console the_ttyin;
static struct console the_ttyout;
static struct console the_ttyerr;

void kobject_init(struct kobject *o, uint32_t type, uint32_t max_rights,
                  const struct kobject_ops *ops) {
    o->magic = KOBJ_MAGIC;
    o->type = type;
    o->refcount = 1;
    o->max_rights = max_rights;
    o->user_bufs = false;
    o->cache = NULL;
    o->ops = ops;
}

void kobject_release_mem(struct kobject *o) {
    if (!o) return;
    if (o->cache) kmem_cache_free(o->cache, o);
    else kfree(o);
}

void kobject_free(struct kobject *o) {
    if (!o) return;
    kobject_release_mem(o);
}

bool kobject_valid(const struct kobject *o) {
    return o && o->magic == KOBJ_MAGIC;
}

void kobject_get(struct kobject *o) {
    if (!kobject_valid(o)) return;
    uint32_t old = __atomic_fetch_add(&o->refcount, 1, __ATOMIC_RELAXED);
    if (old >= KOBJ_REF_SATURATE) {
        __atomic_fetch_sub(&o->refcount, 1, __ATOMIC_RELAXED);
    }
}

void kobject_put(struct kobject *o) {
    if (!kobject_valid(o)) return;

    uint32_t old = __atomic_fetch_sub(&o->refcount, 1, __ATOMIC_ACQ_REL);
    if (old == 0) {
        __atomic_fetch_add(&o->refcount, 1, __ATOMIC_RELAXED);
        panic_assert("kobject_put refcount underflow");
    }
    if (old >= KOBJ_REF_SATURATE) {
        __atomic_fetch_add(&o->refcount, 1, __ATOMIC_RELAXED);
        return;
    }
    if (old != 1) return;

    if (o->ops && o->ops->close) o->ops->close(o);

    if (o == &the_ttyin.obj || o == &the_ttyout.obj || o == &the_ttyerr.obj) return;

    o->magic = KOBJ_MAGIC_FREE;
    o->type = 0;
    kobject_release_mem(o);
}

static struct fd_entry *slot(struct fd_table *ft, uint32_t i) {
    return i < FD_INLINE ? &ft->inl[i] : &ft->heap[i - FD_INLINE];
}

static void mark_free(struct fd_table *ft, uint32_t i) {
    ft->freebits[i / 64] |= (1ULL << (i % 64));
}

static void mark_used(struct fd_table *ft, uint32_t i) {
    ft->freebits[i / 64] &= ~(1ULL << (i % 64));
}

void fd_table_clone(struct task *dst, struct task *src) {
    struct fd_table *s = &src->fds;
    struct fd_table *d = &dst->fds;

    uint32_t cap = s->capacity;
    if (cap < FD_INLINE) cap = FD_INLINE;

    for (uint32_t w = 0; w < 4; w++) d->freebits[w] = s->freebits[w];
    d->capacity = cap;
    d->grown = s->grown;
    d->heap = NULL;

    for (uint32_t i = 0; i < cap; i++) {
        struct fd_entry *se = (i < FD_INLINE) ? &s->inl[i] : &s->heap[i - FD_INLINE];
        struct fd_entry tmp = { .obj = NULL, .rights = 0, .flags = 0 };
        if (se->obj) {
            tmp.obj = se->obj;
            tmp.rights = se->rights;
            tmp.flags = se->flags;
            kobject_get(se->obj);
        }
        if (i < FD_INLINE) {
            d->inl[i] = tmp;
        } else {
            if (!d->heap) {
                d->heap = kmalloc((size_t)(cap - FD_INLINE) * sizeof(struct fd_entry));
                if (!d->heap) {
                    for (uint32_t k = 0; k < i; k++) {
                        if (d->inl[k].obj) kobject_put(d->inl[k].obj);
                    }
                    for (uint32_t k = FD_INLINE; k < cap; k++) mark_free(d, k);
                    d->capacity = FD_INLINE;
                    d->grown = false;
                    return;
                }
            }
            d->heap[i - FD_INLINE] = tmp;
        }
    }
}

void fd_table_init(struct task *t) {
    struct fd_table *ft = &t->fds;

    for (uint32_t i = 0; i < FD_INLINE; i++) {
        ft->inl[i].obj = NULL;
        ft->inl[i].rights = 0;
        ft->inl[i].flags = 0;
    }
    for (uint32_t w = 0; w < 4; w++) ft->freebits[w] = 0;
    ft->freebits[0] = (1ULL << FD_INLINE) - 1;

    ft->heap = NULL;
    ft->capacity = FD_INLINE;
    ft->grown = false;
}

void fd_table_clear(struct task *t) {
    struct fd_table *ft = &t->fds;
    struct kobject *batch[32];

    for (uint32_t base = 0; base < FD_MAX_TOTAL; base += 32) {
        uint32_t n = 0;

        preempt_disable();
        for (uint32_t fd = base; fd < ft->capacity && n < 32; fd++) {
            struct fd_entry *e = slot(ft, fd);
            struct kobject *o = e->obj;
            if (!o) continue;
            e->obj = NULL;
            e->rights = 0;
            e->flags = 0;
            mark_free(ft, fd);
            batch[n++] = o;
        }
        preempt_enable();

        for (uint32_t i = 0; i < n; i++) kobject_put(batch[i]);
    }

    if (ft->heap) {
        kfree(ft->heap);
        ft->heap = NULL;
    }
    ft->capacity = FD_INLINE;
    ft->grown = false;
    for (uint32_t w = 0; w < 4; w++) ft->freebits[w] = 0;
    ft->freebits[0] = (1ULL << FD_INLINE) - 1;
}

static bool fd_grow(struct fd_table *ft) {
    if (ft->grown) return true;

    uint32_t n = FD_MAX_TOTAL - FD_INLINE;
    struct fd_entry *big = kmalloc(n * sizeof(struct fd_entry));
    if (!big) return false;

    for (uint32_t i = 0; i < n; i++) {
        big[i].obj = NULL;
        big[i].rights = 0;
        big[i].flags = 0;
    }

    ft->heap = big;
    ft->capacity = FD_MAX_TOTAL;
    ft->grown = true;

    for (uint32_t w = 0; w < 4; w++) ft->freebits[w] = 0;
    ft->freebits[0] = ~((1ULL << FD_INLINE) - 1);
    for (uint32_t i = 0; i < FD_INLINE; i++) {
        if (!ft->inl[i].obj) ft->freebits[0] |= 1ULL << i;
    }
    return true;
}

int fd_alloc(struct task *t, struct kobject *obj, uint32_t rights, uint32_t flags) {
    if (!kobject_valid(obj)) return FD_EBADTYPE;

    preempt_disable();

    struct fd_table *ft = &t->fds;
    uint32_t eff = rights & obj->max_rights;
    int ret = FD_EMFILE;

    for (uint32_t w = 0; w * 64 < ft->capacity; w++) {
        uint64_t word = ft->freebits[w];
        if (!word) continue;

        uint32_t bit = (uint32_t)__builtin_ctzll(word);
        uint32_t idx = w * 64 + bit;
        if (idx >= ft->capacity) break;

        if (idx >= FD_INLINE && !ft->grown) {
            if (!fd_grow(ft)) break;
            w = (uint32_t)-1;
            continue;
        }

        mark_used(ft, idx);
        struct fd_entry *e = slot(ft, idx);
        e->obj = obj;
        e->rights = (uint16_t)eff;
        e->flags = (uint16_t)flags;
        kobject_get(obj);
        ret = (int)idx;
        break;
    }

    bool needs_grow = (ret == FD_EMFILE) && !ft->grown;

    preempt_enable();

    if (needs_grow) {
        preempt_disable();
        bool ok = fd_grow(ft);
        preempt_enable();
        if (ok) return fd_alloc(t, obj, rights, flags);
    }

    return ret;
}

int fd_close(struct task *t, int fd) {
    preempt_disable();

    struct fd_table *ft = &t->fds;
    uint32_t idx = (uint32_t)fd & FD_INDEX_MASK;

    struct kobject *o = NULL;

    if (fd >= 0 && idx < ft->capacity) {
        struct fd_entry *e = slot(ft, idx);
        if (e->obj) {
            o = e->obj;
            e->obj = NULL;
            e->rights = 0;
            e->flags = 0;
            mark_free(ft, idx);
        }
    }

    preempt_enable();

    if (!o) return FD_EBADF;
    if (o->type != KOBJ_EPOLL) epoll_remove_fd(t, fd);
    kobject_put(o);
    return 0;
}

int fd_dup(struct task *t, int fd, uint32_t rights, uint16_t flags) {
    preempt_disable();

    struct fd_table *ft = &t->fds;
    uint32_t idx = (uint32_t)fd & FD_INDEX_MASK;

    struct kobject *o = NULL;
    uint16_t keep = 0;
    uint16_t fl = 0;
    bool no_dup = false;

    if (fd >= 0 && idx < ft->capacity) {
        struct fd_entry *e = slot(ft, idx);
        if (e->obj) {
            if (!(e->rights & FD_RIGHT_DUP)) {
                no_dup = true;
            } else {
                o = e->obj;
                keep = (uint16_t)(e->rights & rights);
                fl = e->flags;
            }
        }
    }

    preempt_enable();

    if (no_dup) return FD_EACCES;
    if (!o) return FD_EBADF;
    return fd_alloc(t, o, keep, (uint16_t)((fl & ~(uint16_t)FD_FLAG_CLOEXEC) | flags));
}

void fd_close_cloexec(struct task *t) {
    struct fd_table *ft = &t->fds;
    for (uint32_t i = 0; i < ft->capacity; i++) {
        struct fd_entry *e = slot(ft, i);
        if (e->obj && (e->flags & FD_FLAG_CLOEXEC)) fd_close(t, (int)i);
    }
}

int fd_truncate(struct task *t, int fd, uint64_t len) {
    struct kobject *o = fd_get_checked(t, fd, KOBJ_TYPE_ANY, FD_RIGHT_WRITE);
    if (!o) return FD_EBADF;
    int r;
    if (o->type == KOBJ_FILE) {
        struct file *f = (struct file *)o;
        r = len > 0xFFFFFFFFULL ? ABI_EFBIG : fs_node_resize(f->node, (uint32_t)len);
        if (r == 0) inotify_event_path(f->path, IN_MODIFY, 0);
    } else if (o->type == KOBJ_MEMFD) {
        r = memfd_truncate(o, len);
    } else {
        r = FD_EINVAL;
    }
    kobject_put(o);
    return r;
}

int fd_sync(struct task *t, int fd) {
    struct kobject *o = fd_get_checked(t, fd, KOBJ_FILE, 0);
    if (!o) return FD_EBADF;
    kobject_put(o);
    return fs_sync() ? 0 : ABI_EIO;
}

int fd_utimens(struct task *t, int fd, int64_t atime, int64_t mtime) {
    struct kobject *o = fd_get_checked(t, fd, KOBJ_FILE, 0);
    if (!o) return FD_EBADF;
    struct file *f = (struct file *)o;
    int r = fs_node_utimens(f->node, atime, mtime);
    if (r == 0) inotify_event_path(f->path, IN_ATTRIB, 0);
    kobject_put(o);
    return r;
}

int fd_chmod(struct task *t, int fd, unsigned mode) {
    struct kobject *o = fd_get_checked(t, fd, KOBJ_FILE, 0);
    if (!o) return FD_EBADF;
    struct file *f = (struct file *)o;
    if (!t || (t->euid != 0 && t->euid != f->node->uid)) {
        kobject_put(o);
        return FD_EPERM;
    }
    int r = fs_node_chattr(f->node, mode);
    if (r == 0) inotify_event_path(f->path, IN_ATTRIB, 0);
    kobject_put(o);
    return r;
}

int fd_mmap(struct task *t, int fd, uint64_t hint, uint64_t len, uint8_t prot, uint64_t *out) {
    struct kobject *o = fd_get_checked(t, fd, KOBJ_TYPE_ANY, 0);
    if (!o) return FD_EBADF;
    if (!o->ops || !o->ops->mmap) {
        kobject_put(o);
        return FD_EINVAL;
    }
    int r = o->ops->mmap(o, hint, len, prot, out);
    kobject_put(o);
    return r;
}

int fd_get_rights(struct task *t, int fd, uint16_t *rights) {
    preempt_disable();
    struct fd_table *ft = &t->fds;
    uint32_t idx = (uint32_t)fd & FD_INDEX_MASK;
    int r = FD_EBADF;
    if (fd >= 0 && idx < ft->capacity) {
        struct fd_entry *e = slot(ft, idx);
        if (e->obj) { *rights = e->rights; r = 0; }
    }
    preempt_enable();
    return r;
}

int fd_set_cloexec(struct task *t, int fd, bool on) {
    preempt_disable();
    struct fd_table *ft = &t->fds;
    uint32_t idx = (uint32_t)fd & FD_INDEX_MASK;
    int r = FD_EBADF;
    if (fd >= 0 && idx < ft->capacity) {
        struct fd_entry *e = slot(ft, idx);
        if (e->obj) {
            e->flags = on ? (e->flags | FD_FLAG_CLOEXEC) : (e->flags & ~FD_FLAG_CLOEXEC);
            r = 0;
        }
    }
    preempt_enable();
    return r;
}

int fd_get_cloexec(struct task *t, int fd, bool *on) {
    uint16_t f = 0;
    if (fd_get_status(t, fd, &f)) return FD_EBADF;
    *on = (f & FD_FLAG_CLOEXEC) != 0;
    return 0;
}

int fd_get_status(struct task *t, int fd, uint16_t *flags) {
    preempt_disable();
    struct fd_table *ft = &t->fds;
    uint32_t idx = (uint32_t)fd & FD_INDEX_MASK;
    int r = FD_EBADF;
    if (fd >= 0 && idx < ft->capacity) {
        struct fd_entry *e = slot(ft, idx);
        if (e->obj) { *flags = e->flags; r = 0; }
    }
    preempt_enable();
    return r;
}

int fd_set_status(struct task *t, int fd, uint16_t flags) {
    preempt_disable();
    struct fd_table *ft = &t->fds;
    uint32_t idx = (uint32_t)fd & FD_INDEX_MASK;
    int r = FD_EBADF;
    if (fd >= 0 && idx < ft->capacity) {
        struct fd_entry *e = slot(ft, idx);
        if (e->obj) {
            e->flags = (uint16_t)((e->flags & ~FD_FLAG_NONBLOCK) | (flags & FD_FLAG_NONBLOCK));
            r = 0;
        }
    }
    preempt_enable();
    return r;
}

int fd_slot_in_use(struct task *t, int idx) {
    struct fd_table *ft = &t->fds;
    if (idx < 0 || (uint32_t)idx >= ft->capacity) return 0;
    return slot(ft, (uint32_t)idx)->obj != NULL;
}

int fd_dup2(struct task *t, int oldfd, int newfd, uint32_t flags) {
    preempt_disable();

    struct fd_table *ft = &t->fds;
    uint32_t oidx = (uint32_t)oldfd & FD_INDEX_MASK;
    uint32_t nidx = (uint32_t)newfd & FD_INDEX_MASK;

    struct kobject *o = NULL;
    uint16_t old_rights = 0;
    bool found = false;

    if (oldfd >= 0 && oidx < ft->capacity) {
        struct fd_entry *e = slot(ft, oidx);
        if (e->obj) {
            o = e->obj;
            old_rights = e->rights;
            found = true;
        }
    }

    if (!found || newfd < 0 || newfd >= FD_MAX_TOTAL) {
        preempt_enable();
        return FD_EBADF;
    }

    if (oldfd == newfd) {
        preempt_enable();
        return newfd;
    }

    if (newfd >= (int)ft->capacity && !fd_grow(ft)) {
        preempt_enable();
        return FD_EMFILE;
    }

    struct fd_entry *target = slot(ft, nidx);
    bool replaced = false;
    if (target->obj) {
        struct kobject *old = target->obj;
        target->obj = NULL;
        target->rights = 0;
        target->flags = 0;
        mark_free(ft, nidx);
        if (old->type != KOBJ_EPOLL) replaced = true;
        kobject_put(old);
    }

    mark_used(ft, nidx);
    kobject_get(o);
    target->obj = o;
    target->rights = old_rights;
    target->flags = (uint16_t)flags;

    preempt_enable();
    if (replaced) epoll_remove_fd(t, (int)nidx);
    return (int)nidx;
}

int fd_dup_min(struct task *t, int oldfd, uint32_t min) {
    uint16_t keep = FD_RIGHTS_ALL;
    if (fd_get_rights(t, oldfd, &keep)) return FD_EBADF;
    if (min >= FD_MAX_TOTAL) return FD_EINVAL;

    for (uint32_t i = min; i < FD_MAX_TOTAL; i++) {
        if (fd_slot_in_use(t, (int)i)) continue;
        return fd_dup2(t, oldfd, (int)i, 0);
    }
    return FD_EMFILE;
}

struct kobject *fd_get_checked(struct task *t, int fd, uint32_t type, uint32_t needed) {
    preempt_disable();

    struct fd_table *ft = &t->fds;
    uint32_t idx = (uint32_t)fd & FD_INDEX_MASK;

    struct kobject *o = NULL;

    if (fd >= 0 && idx < ft->capacity) {
        struct fd_entry *e = slot(ft, idx);
        if (e->obj &&
            kobject_valid(e->obj) &&
            (type == KOBJ_TYPE_ANY || e->obj->type == type) &&
            (e->rights & needed) == needed) {
            kobject_get(e->obj);
            o = e->obj;
        }
    }

    preempt_enable();
    return o;
}

void fd_put(struct kobject *o) {
    kobject_put(o);
}

int64_t fd_copy_file_range(struct task *t, int fd_in, int64_t *off_in,
                           int fd_out, int64_t *off_out, uint32_t len) {
    if (!t || !len) return 0;

    struct kobject *in = fd_get_checked(t, fd_in, KOBJ_TYPE_ANY, FD_RIGHT_READ);
    if (!in) return FD_EBADF;
    struct kobject *out = fd_get_checked(t, fd_out, KOBJ_TYPE_ANY, FD_RIGHT_WRITE);
    if (!out) {
        kobject_put(in);
        return FD_EBADF;
    }
    if (!in->ops || !in->ops->read_at || !out->ops || !out->ops->write_at) {
        kobject_put(in);
        kobject_put(out);
        return FD_EINVAL;
    }

    uint64_t ipos = 0, opos = 0;
    struct file *fin = in->type == KOBJ_FILE ? (struct file *)in : NULL;
    struct file *fout = out->type == KOBJ_FILE ? (struct file *)out : NULL;
    if (fin) ipos = off_in ? (uint64_t)*off_in : fin->pos;
    if (fout) {
        if (fout->append) fout->pos = fout->node->size;
        opos = off_out ? (uint64_t)*off_out : fout->pos;
    }

    uint64_t total = 0;
    uint8_t *buf = kmalloc(65536);
    if (!buf) {
        kobject_put(in);
        kobject_put(out);
        return FD_ENOMEM;
    }

    while (total < len) {
        uint32_t want = len - (uint32_t)total;
        if (want > 65536) want = 65536;
        int64_t r = in->ops->read_at(in, buf, want, ipos + total);
        if (r < 0) {
            if (!total) total = (uint64_t)r;
            break;
        }
        if (!r) break;
        int64_t w = out->ops->write_at(out, buf, (uint32_t)r, opos + total);
        if (w < 0) {
            if (!total) total = (uint64_t)w;
            break;
        }
        if (!w) break;
        total += (uint64_t)w;
        if ((uint64_t)w < (uint64_t)r) break;
    }

    kfree(buf);
    if (fin && !off_in && total > 0)
        __atomic_fetch_add(&fin->pos, total, __ATOMIC_RELAXED);
    if (fout && !off_out && total > 0)
        __atomic_fetch_add(&fout->pos, total, __ATOMIC_RELAXED);
    if (fin && off_in) *off_in = (int64_t)(ipos + total);
    if (fout && off_out) *off_out = (int64_t)(opos + total);

    kobject_put(in);
    kobject_put(out);
    return (int64_t)total;
}

int64_t fd_read(struct task *t, int fd, void *ubuf, uint32_t len) {
    struct kobject *o = fd_get_checked(t, fd, KOBJ_TYPE_ANY, FD_RIGHT_READ);
    if (!o) return FD_EBADF;
    if (!o->ops || !o->ops->read_at) { kobject_put(o); return FD_EBADF; }

    if (o->type != KOBJ_FILE) {
        uint16_t fl = 0;
        fd_get_status(t, fd, &fl);
        int64_t r;
        for (;;) {
            r = o->ops->read_at(o, ubuf, len, 0);
            if (r != FD_EAGAIN || (fl & FD_FLAG_NONBLOCK) || !o->ops->wait_readable) break;
            int w = o->ops->wait_readable(o);
            if (w < 0) { r = w; break; }
        }
        kobject_put(o);
        return r;
    }

    struct file *f = (struct file *)o;
    int64_t r = o->ops->read_at(o, ubuf, len, f->pos);
    if (r > 0) __atomic_fetch_add(&f->pos, (uint64_t)r, __ATOMIC_RELAXED);

    kobject_put(o);
    return r;
}

int64_t fd_write(struct task *t, int fd, const void *ubuf, uint32_t len) {
    struct kobject *o = fd_get_checked(t, fd, KOBJ_TYPE_ANY, FD_RIGHT_WRITE);
    if (!o) return FD_EBADF;
    if (!o->ops || !o->ops->write_at) { kobject_put(o); return FD_EBADF; }

    uint16_t fl = 0;
    fd_get_status(t, fd, &fl);

    struct file *f = NULL;
    uint64_t pos = 0;
    if (o->type == KOBJ_FILE) {
        f = (struct file *)o;
        if (f->append) f->pos = f->node->size;
        pos = f->pos;
    }

    int64_t total = 0;
    for (;;) {
        if ((uint64_t)total >= len) break;
        uint32_t chunk = len - (uint32_t)total;
        if (chunk > 65536) chunk = 65536;
        int64_t r = o->ops->write_at(o, (const char *)ubuf + total, chunk, pos + total);
        if (r < 0) {
            if (r == FD_EAGAIN && !(fl & FD_FLAG_NONBLOCK) && o->ops->wait_writable) {
                int w = o->ops->wait_writable(o);
                if (w < 0) { if (!total) total = w; break; }
                continue;
            }
            if (!total) total = r;
            break;
        }
        total += r;
        if (!r) break;
    }

    if (f) __atomic_fetch_add(&f->pos, (uint64_t)total, __ATOMIC_RELAXED);

    kobject_put(o);
    return total;
}

static char poll_wait_chan;

void poll_notify(void) {
    task_wake_chan(&poll_wait_chan);
}

void *poll_chan(void) {
    return &poll_wait_chan;
}

bool fd_uses_user_bufs(struct task *t, int fd) {
    struct kobject *o = fd_get_checked(t, fd, KOBJ_TYPE_ANY, 0);
    if (!o) return false;
    bool r = o->user_bufs;
    kobject_put(o);
    return r;
}

bool fd_poll_ready(struct task *t, int fd, uint16_t events, uint16_t *revents) {
    *revents = 0;
    struct kobject *o = fd_get_checked(t, fd, KOBJ_TYPE_ANY, 0);
    if (!o) return false;
    bool r = false;
    if (o->ops && o->ops->poll_ready) r = o->ops->poll_ready(o, events, revents);
    kobject_put(o);
    return r;
}

int64_t fd_lseek(struct task *t, int fd, int64_t off, int whence) {
    struct kobject *o = fd_get_checked(t, fd, KOBJ_TYPE_ANY, 0);
    if (!o) return FD_EBADF;

    if (!o->ops || !o->ops->lseek) {
        kobject_put(o);
        return FD_ESPIPE;
    }

    int64_t r = o->ops->lseek(o, off, whence);
    if (r >= 0 && o->type == KOBJ_FILE) {
        struct file *f = (struct file *)o;
        f->pos = (uint64_t)r;
    }

    kobject_put(o);
    return r;
}

static int64_t file_read_at(struct kobject *o, void *ubuf, uint32_t len, uint64_t off) {
    struct file *f = (struct file *)o;
    if (off >= f->node->size) return 0;

    uint64_t want = f->node->size - off;
    if (want > len) want = len;

    if (!fs_node_read(f->node, (uint32_t)off, ubuf, (uint32_t)want)) return FD_EIO;
    return (int64_t)want;
}

static int64_t file_write_at(struct kobject *o, const void *ubuf, uint32_t len, uint64_t off) {
    struct file *f = (struct file *)o;
    if (!f->writable) return FD_EACCES;
    int r = fs_node_write(f->node, (uint32_t)off, ubuf, len);
    if (r < 0) return r;
    if (r > 0) inotify_event_path(f->path, IN_MODIFY, 0);
    return r;
}

static int64_t file_lseek(struct kobject *o, int64_t off, int whence) {
    struct file *f = (struct file *)o;
    int64_t base;

    if (whence == FD_SEEK_SET) base = 0;
    else if (whence == FD_SEEK_CUR) base = (int64_t)f->pos;
    else if (whence == FD_SEEK_END) base = (int64_t)f->node->size;
    else return FD_EINVAL;

    int64_t np = base + off;
    if (np < 0) return FD_EINVAL;
    return np;
}

static int file_close(struct kobject *o) {
    struct file *f = (struct file *)o;
    if (f->node) {
        inotify_event_path(f->path,
                           f->writable ? IN_CLOSE_WRITE : IN_CLOSE_NOWRITE, 0);
        struct task *t = task_current();
        fs_lock_release(t ? t->pid : 0, fs_node_lock_key(f->node));
        fs_node_released(f->node);
    }
    fs_node_unref(f->node);
    return 0;
}

static int64_t console_write_at(struct kobject *o, const void *ubuf, uint32_t len, uint64_t off) {
    (void)off;
    const struct console *c = (const struct console *)o;
    if (c->dest == PRINT_NONE) return (int64_t)len;
    const char *s = (const char *)ubuf;
    uint32_t oflag = tty_oflag();
    bool opost = (oflag & 1u) != 0;
    bool onlcr = (oflag & 4u) != 0;
    kprintf_output_lock();
    for (uint32_t i = 0; i < len; i++) {
        if (opost && onlcr && s[i] == '\n') kprintchar('\r', c->dest);
        kprintchar(s[i], c->dest);
    }
    {
        extern void serial_flush(void);
        extern void kprintf_flush_locked(void);
        if (c->dest != PRINT_SCREEN) serial_flush();
        kprintf_flush_locked();
    }
    kprintf_output_unlock();
    return (int64_t)len;
}

static bool file_poll_ready(struct kobject *o, uint16_t events, uint16_t *revents) {
    (void)o;
    if (events & ABI_POLLIN) *revents |= ABI_POLLIN;
    if (events & ABI_POLLOUT) *revents |= ABI_POLLOUT;
    return *revents != 0;
}

static const struct kobject_ops file_ops = {
    .read_at = file_read_at,
    .write_at = file_write_at,
    .lseek = file_lseek,
    .close = file_close,
    .poll_ready = file_poll_ready,
};

int fd_console_dest(int fd, struct task *t, uint32_t *dest) {
    struct kobject *o = fd_get_checked(t, fd, KOBJ_CONSOLE, FD_RIGHT_WRITE);
    if (!o) return FD_EBADF;
    *dest = ((struct console *)o)->dest;
    kobject_put(o);
    return 0;
}

int fd_console_set_dest(int fd, struct task *t, uint32_t dest) {
    if (dest > PRINT_NONE) return FD_EINVAL;
    struct kobject *o = fd_get_checked(t, fd, KOBJ_CONSOLE, FD_RIGHT_WRITE);
    if (!o) return FD_EBADF;
    ((struct console *)o)->dest = dest;
    kobject_put(o);
    return 0;
}

int fd_tty_get_fg(int fd, struct task *t, uint32_t *pid) {
    struct kobject *o = fd_get_checked(t, fd, KOBJ_CONSOLE, 0);
    if (!o) return FD_EBADF;
    kobject_put(o);
    *pid = keyboard_owner();
    return 0;
}

int fd_tty_set_fg(int fd, struct task *t, uint32_t pid) {
    struct kobject *o = fd_get_checked(t, fd, KOBJ_CONSOLE, 0);
    if (!o) return FD_EBADF;
    kobject_put(o);

    int r = 0;
    preempt_disable();
    uint32_t owner = keyboard_owner();
    if (owner != 0 && owner != t->pid) r = FD_EPERM;
    else if (pid != 0 && !task_find_pid(pid)) r = FD_ESRCH;
    else keyboard_set_owner(pid);
    preempt_enable();
    task_wake_chan(keyboard_wait_chan());
    return r;
}

static void tty_serial_reset(void) {
    static const char seq[] =
        "\x1b[0m"
        "\x1b[?7h"
        "\x1b[?25h"
        "\x1b[r"
        "\x1b[?1049l";
    for (size_t i = 0; i < sizeof seq - 1; i++) kprintchar(seq[i], PRINT_SERIAL);
    {
        extern void serial_flush(void);
        serial_flush();
    }
}

void fd_tty_task_gone(uint32_t pid) {
    {
        extern void gfx_release(uint32_t pid);
        screen_release(pid);
        gfx_release(pid);
    }
    preempt_disable();
    bool was_owner = (pid != 0 && keyboard_owner() == pid);
    if (was_owner) keyboard_set_owner(0);
    if (pid != 0 && tty_fg() == pid) tty_set_fg(0);
    {
        struct task *dead = pid ? task_find_pid(pid) : NULL;
        if (dead && dead->pid == dead->sid) tty_release_ctty(dead->sid);
    }
    preempt_enable();
    if (was_owner) tty_serial_reset();
    task_wake_chan(keyboard_wait_chan());
}

static int64_t console_read_at(struct kobject *o, void *ubuf, uint32_t len, uint64_t off) {
    (void)o; (void)off;
    {
        extern uint32_t screen_active_id(void);
        if (screen_active_id() != 0) return FD_EAGAIN;
    }
    if (!ubuf || !len) return 0;

    struct task *t = task_current();
    uint32_t me = t ? t->pid : 0;

    preempt_disable();
    uint32_t owner = keyboard_owner();
    if (owner == 0 && me != 0) {
        keyboard_set_owner(me);
        owner = me;
    }
    preempt_enable();
    if (owner != me && !(owner && task_in_pgrp(owner))) {
        return FD_EIO;
    }

    char *s = (char *)ubuf;
    uint32_t i = 0;

    if (!tty_canonical()) {
        preempt_disable();
        while (i < len) {
            char c;
            if (!keyboard_try_pop(&c)) break;
            if (c == '\n') c = '\r';
            s[i++] = c;
        }
        preempt_enable();
        if (i == 0) return FD_EAGAIN;
        return (int64_t)i;
    }

    return (int64_t)tty_canon_read(ubuf, len);
}

static int console_wait_readable(struct kobject *o) {
    (void)o;
    struct task *t = task_current();
    uint32_t me = t ? t->pid : 0;

    uint64_t rflags;
    __asm__ volatile("pushfq; pop %0; cli" : "=r"(rflags) :: "memory");

    int r;
    for (;;) {
        uint64_t epoch = task_chan_epoch();
        if (task_sig_pending()) {
            if (rflags & 0x200) __asm__ volatile("sti" ::: "memory");
            return FD_EINTR;
        }
        uint32_t owner = keyboard_owner();
        if (owner == 0 && me != 0) {
            keyboard_set_owner(me);
            owner = me;
        }
        if (owner != me && !(owner && task_in_pgrp(owner))) { r = FD_EIO; break; }
        if (tty_input_ready()) { r = 0; break; }
        task_wait_epoch(keyboard_wait_chan(), 0, epoch);
    }

    if (rflags & 0x200) __asm__ volatile("sti" ::: "memory");
    return r;
}

static bool console_poll_read(struct kobject *o, uint16_t events, uint16_t *revents) {
    (void)o;
    if ((events & ABI_POLLIN) && tty_input_ready()) *revents |= ABI_POLLIN;
    if (events & ABI_POLLOUT) *revents |= ABI_POLLOUT;
    return *revents != 0;
}

static bool console_poll_write(struct kobject *o, uint16_t events, uint16_t *revents) {
    (void)o;
    if (events & ABI_POLLOUT) *revents |= ABI_POLLOUT;
    return *revents != 0;
}

void fd_tty_force_fg(uint32_t pgid) {
    preempt_disable();
    keyboard_set_owner(pgid);
    tty_set_fg(pgid);
    task_wake_chan(keyboard_wait_chan());
    preempt_enable();
}

static int console_ioctl(struct kobject *o, unsigned req, uint64_t arg, struct task *t);

static const struct kobject_ops tty_in_ops = {
    .wait_readable = console_wait_readable,
    .read_at = console_read_at,
    .write_at = NULL,
    .lseek = NULL,
    .close = NULL,
    .poll_ready = console_poll_read,
    .ioctl = console_ioctl,
};

static const struct kobject_ops tty_out_ops = {
    .read_at = NULL,
    .write_at = console_write_at,
    .lseek = NULL,
    .close = NULL,
    .poll_ready = console_poll_write,
    .ioctl = console_ioctl,
};

static const struct kobject_ops tty_err_ops = {
    .read_at = NULL,
    .write_at = console_write_at,
    .lseek = NULL,
    .close = NULL,
    .poll_ready = console_poll_write,
    .ioctl = console_ioctl,
};

static int console_ioctl(struct kobject *o, unsigned req, uint64_t arg, struct task *t) {
    struct console *c = (struct console *)o;
    switch (req) {
        case 0x5401: {
            return (int)c->dest;
        }
        case 0x5402: {
            if (!(o->max_rights & FD_RIGHT_WRITE)) return FD_EBADF;
            if (arg > PRINT_NONE) return FD_EINVAL;
            c->dest = (uint32_t)arg;
            return 0;
        }
        case 0x540F: {
            uint32_t pid = tty_fg();
            if (!pid) pid = keyboard_owner();
            if (!copyout((void *)arg, &pid, sizeof(pid))) return FD_EFAULT;
            return 0;
        }
        case 0x5410: {
            uint32_t pid = 0;
            if (!copyin(&pid, (const void *)arg, sizeof(pid))) return FD_EFAULT;
            if (tty_ctty_session() && tty_ctty_session() != t->sid) return FD_ENOTTY;
            int r = 0;
            preempt_disable();
            uint32_t owner = keyboard_owner();
            uint32_t curfg = tty_fg();
            bool child_claim = pid != 0 && pid == t->pgid && owner != 0 && owner == t->parent_pid;
            if (owner != 0 && owner != t->pid && !child_claim) r = FD_EPERM;
            else if (pid != 0 && !task_find_pid(pid) && !task_pgrp_exists(pid)) r = FD_ESRCH;
            else {
                bool is_fg = (curfg != 0 && curfg == t->pid) || (curfg == 0 && owner == t->pid);
                bool ttou_ignored = (t->sig_act_handler[22] == ABI_SIG_IGN);
                bool ttou_blocked = (t->sig_blocked & (1ULL << 21)) != 0;
                if (pid != 0 && !is_fg && !child_claim && !ttou_ignored && !ttou_blocked && t->pgid != 0) {
                    if (task_pgrp_orphaned(t->pgid)) r = FD_EIO;
                } else {
                    keyboard_set_owner(pid);
                    tty_set_fg(pid);
                }
            }
            preempt_enable();
            task_wake_chan(keyboard_wait_chan());
            if (r) return r;
            return 0;
        }
        case 0x540E: {
            if (t->pid != t->sid) return FD_EPERM;
            if (!tty_acquire_ctty(t->sid)) return FD_EPERM;
            keyboard_set_owner(t->pid);
            tty_set_fg(t->pid);
            return 0;
        }
        case 0x5422: {
            tty_release_ctty(t->sid);
            keyboard_set_owner(0);
            tty_set_fg(0);
            task_wake_chan(keyboard_wait_chan());
            return 0;
        }
        case 0x5413: {
            struct sys_winsize ws;
            tty_winsize_get(0, &ws);
            if (!copyout((void *)arg, &ws, sizeof ws)) return FD_EFAULT;
            return 0;
        }
        case 0x5414: {
            struct sys_winsize ws;
            if (!copyin(&ws, (const void *)arg, sizeof ws)) return FD_EFAULT;
            tty_winsize_set(0, &ws);
            return 0;
        }
        case 0x4B3A: {
            extern bool gfx_claim(uint32_t pid);
            extern void gfx_release(uint32_t pid);
            uint32_t mode = (uint32_t)arg;
            if (mode == 0) { gfx_release(t->pid); return 0; }
            if (mode == 1) return gfx_claim(t->pid) ? 0 : -16;
            return FD_EINVAL;
        }
        case 0x4B3B: {
            extern void gfx_get_mode(uint32_t *mode);
            uint32_t mode = 0;
            gfx_get_mode(&mode);
            if (!copyout((void *)arg, &mode, sizeof mode)) return FD_EFAULT;
            return 0;
        }
        default:
            return FD_EINVAL;
    }
}

static int fb_ioctl(struct kobject *o, unsigned req, uint64_t arg, struct task *t) {
    (void)o;
    if (req == 0x4680) {
        if (!t) return FD_EINVAL;
        struct fb_screen_create k;
        memset(&k, 0, sizeof k);
        if (!copyin(&k, (void *)(uintptr_t)arg, 8)) return FD_EFAULT;
        int r = screen_create(t->pid, k.w, k.h, &k);
        if (r) return r;
        if (!copyout((void *)(uintptr_t)arg, &k, sizeof k)) return FD_EFAULT;
        return 0;
    }
    if (req == 0x4681) {
        if (!t) return FD_EINVAL;
        struct { uint32_t id; struct fb_rect rect; } k;
        if (!copyin(&k, (void *)(uintptr_t)arg, sizeof k)) return FD_EFAULT;
        return screen_present(t->pid, k.id, &k.rect);
    }
    if (req == 0x4682) {
        if (!t) return FD_EINVAL;
        uint32_t id = 0;
        if (!copyin(&id, (void *)(uintptr_t)arg, sizeof id)) return FD_EFAULT;
        return screen_switch(t->pid, id);
    }
    if (req == 0x4683) {
        if (!t) return FD_EINVAL;
        uint32_t id = 0;
        if (!copyin(&id, (void *)(uintptr_t)arg, sizeof id)) return FD_EFAULT;
        return screen_release_id(t->pid, id);
    }
    if (req != 0x4600) return FD_EINVAL;
    struct sys_fb info;
    if (!video_query(&info)) return FD_ENODEV;
    struct fb_var_screeninfo_nyo {
        uint32_t xres, yres, xres_virtual, yres_virtual;
        uint32_t xoffset, yoffset, bits_per_pixel, grayscale;
    } vinfo;
    vinfo.xres = info.width;
    vinfo.yres = info.height;
    vinfo.xres_virtual = info.width;
    vinfo.yres_virtual = info.height;
    vinfo.xoffset = 0;
    vinfo.yoffset = 0;
    vinfo.bits_per_pixel = 32;
    vinfo.grayscale = 0;
    if (!copyout((void *)arg, &vinfo, sizeof vinfo)) return FD_EFAULT;
    if (!copyout((void *)((uintptr_t)arg + sizeof vinfo), &info.red_size, 8)) return FD_EFAULT;
    return 0;
}

static int64_t input_read_at(struct kobject *o, void *ubuf, uint32_t len, uint64_t off) {
    (void)off;
    if (!ubuf || len < sizeof(struct sys_input_event)) return 0;
    struct input_file *in = (struct input_file *)o;
    struct sys_input_event ev;
    for (;;) {
        if (!keyboard_event_pop_at(&ev, &in->seq)) return ABI_EAGAIN;
        if (ev.sec == 0) continue;
        break;
    }
    if (!copyout(ubuf, &ev, sizeof ev)) return FD_EFAULT;
    return (int64_t)sizeof ev;
}

static int input_wait_readable(struct kobject *o) {
    struct input_file *in = (struct input_file *)o;
    if (keyboard_event_available_at(in->seq)) return 0;
    task_wait(keyboard_input_wait_chan(), 0);
    return 0;
}

static bool input_poll_read(struct kobject *o, uint16_t events, uint16_t *revents) {
    struct input_file *in = (struct input_file *)o;
    if ((events & ABI_POLLIN) && keyboard_event_available_at(in->seq)) *revents |= ABI_POLLIN;
    if (events & ABI_POLLOUT) *revents |= ABI_POLLOUT;
    return *revents != 0;
}

static const struct kobject_ops input_ops = {
    .wait_readable = input_wait_readable,
    .read_at = input_read_at,
    .write_at = NULL,
    .lseek = NULL,
    .close = NULL,
    .poll_ready = input_poll_read,
};

static int64_t fb_read_at(struct kobject *o, void *ubuf, uint32_t len, uint64_t off) {
    (void)o;
    struct sys_fb info;
    if (!video_query(&info)) return FD_EIO;
    uint64_t total = (uint64_t)info.pitch * info.height;
    if (off >= total) return 0;
    if ((uint64_t)len > total - off) len = (uint32_t)(total - off);
    const uint8_t *src = (const uint8_t *)(vmm_hhdm_offset + info.phys);
    if (!copyout(ubuf, src + off, len)) return FD_EFAULT;
    return (int64_t)len;
}

static int64_t fb_write_at(struct kobject *o, const void *ubuf, uint32_t len, uint64_t off) {
    (void)o;
    struct task *t = task_current();
    if (t) {
        extern bool gfx_claim(uint32_t pid);
        if (!gfx_claim(t->pid)) return -16;
    }
    struct sys_fb info;
    if (!video_query(&info)) return FD_EIO;
    uint64_t total = (uint64_t)info.pitch * info.height;
    if (off >= total) return FD_ENOSPC;
    if ((uint64_t)len > total - off) len = (uint32_t)(total - off);
    uint8_t *dst = (uint8_t *)(vmm_hhdm_offset + info.phys);
    if (!copyin(dst + off, ubuf, len)) return FD_EFAULT;
    return (int64_t)len;
}

static const struct kobject_ops tty_duplex_ops = {
    .wait_readable = console_wait_readable,
    .read_at = console_read_at,
    .write_at = console_write_at,
    .lseek = NULL,
    .close = NULL,
    .poll_ready = console_poll_read,
    .ioctl = console_ioctl,
};

static int fb_mmap(struct kobject *o, uint64_t hint, uint64_t len, uint8_t prot, uint64_t *out) {
    (void)o; (void)hint;
    struct sys_fb info;
    if (!video_query(&info)) return FD_ENODEV;
    uint64_t total = (uint64_t)info.pitch * info.height;
    if (len == 0 || len > total) return FD_EINVAL;
    struct task *t = task_current();
    if (!t || !t->vs) return FD_EINVAL;
    if (!gfx_claim(t->pid)) return -16;

    vaddr_t base = 0;
    if (!vm_find_free(t->vs, 0x10000000, 0x40000000, total, &base)) return FD_ENOMEM;
    uint64_t flags = (prot & VM_PROT_WRITE) ? VMM_USER_FLAGS : (VMM_USER_FLAGS & ~PAGE_WRITE);
    if (!vmm_map_frames(t->vs->pml4, base, info.phys & ~(uint64_t)(PAGE_SIZE - 1),
                        (total + PAGE_SIZE - 1) / PAGE_SIZE, flags, false, false))
        return FD_ENOMEM;
    if (vm_region_add(t->vs, base, base + ((total + PAGE_SIZE - 1) / PAGE_SIZE) * PAGE_SIZE,
                      prot, VM_BACKING_PHYS) != 0)
        return FD_ENOMEM;
    *out = base;
    return 0;
}

static int fb_close(struct kobject *o) {
    (void)o;
    struct task *t = task_current();
    if (t) {
        extern void screen_release(uint32_t pid);
        screen_release(t->pid);
    }
    return 0;
}

static const struct kobject_ops fb_ops = {
    .read_at = fb_read_at,
    .write_at = fb_write_at,
    .ioctl = fb_ioctl,
    .mmap = fb_mmap,
    .close = fb_close,
};

static int64_t zero_read_at(struct kobject *o, void *ubuf, uint32_t len, uint64_t off) {
    (void)o; (void)off;
    uint8_t *b = (uint8_t *)ubuf;
    memset(b, 0, len);
    return (int64_t)len;
}

static int64_t zero_write_at(struct kobject *o, const void *ubuf, uint32_t len, uint64_t off) {
    (void)o; (void)ubuf; (void)off;
    return (int64_t)len;
}

static int64_t null_read_at(struct kobject *o, void *ubuf, uint32_t len, uint64_t off) {
    (void)o; (void)ubuf; (void)len; (void)off;
    return 0;
}

static int64_t null_write_at(struct kobject *o, const void *ubuf, uint32_t len, uint64_t off) {
    (void)o; (void)ubuf; (void)off;
    return (int64_t)len;
}

static const struct kobject_ops zero_ops = {
    .read_at = zero_read_at,
    .write_at = zero_write_at,
};

static const struct kobject_ops null_ops = {
    .read_at = null_read_at,
    .write_at = null_write_at,
};

int fd_open_dev(struct task *t, uint32_t dev_id, uint32_t oflags, fs_node_t *node) {
    (void)node;
    switch (dev_id) {
        case DEVFS_DEV_EVENT0: {
            if ((oflags & FD_OPEN_MODE) != FD_OPEN_READ) return FD_EINVAL;
            struct input_file *in = (struct input_file *)kmalloc(sizeof(struct input_file));
            if (!in) return FD_ENOSPC;
            kobject_init(&in->obj, KOBJ_INPUT, FD_RIGHT_READ | FD_RIGHT_DUP, &input_ops);
            in->obj.user_bufs = true;
            in->seq = keyboard_event_seq();
            uint16_t fflags = 0;
            if (oflags & FD_OPEN_NONBLOCK) fflags |= FD_FLAG_NONBLOCK;
            int fd = fd_alloc(t, &in->obj, FD_RIGHT_READ, fflags);
            kobject_put(&in->obj);
            return fd;
        }
        case DEVFS_DEV_FB0: {
            struct kobject *fb = kmalloc(sizeof(struct kobject));
            if (!fb) return FD_ENOSPC;
            kobject_init(fb, KOBJ_FB, FD_RIGHT_READ | FD_RIGHT_WRITE, &fb_ops);
            fb->user_bufs = true;
            int fd = fd_alloc(t, fb, FD_RIGHT_READ | FD_RIGHT_WRITE, 0);
            kobject_put(fb);
            return fd;
        }
        case DEVFS_DEV_CONSOLE:
        case DEVFS_DEV_TTY0:
        case DEVFS_DEV_TTY: {
            if (dev_id == DEVFS_DEV_TTY) {
                if (!tty_ctty_session() || tty_ctty_session() != t->sid) return FD_ENXIO;
            } else if (!(oflags & ABI_O_NOCTTY) && t->pid == t->sid) {
                tty_acquire_ctty(t->sid);
            }
            struct console *c = kmalloc(sizeof(struct console));
            if (!c) return FD_ENOSPC;
            kobject_init(&c->obj, KOBJ_CONSOLE,
                         FD_RIGHT_READ | FD_RIGHT_WRITE | FD_RIGHT_DUP,
                         &tty_duplex_ops);
            c->dest = PRINT_BOTH;
            int fd = fd_alloc(t, &c->obj, FD_RIGHT_READ | FD_RIGHT_WRITE | FD_RIGHT_DUP, 0);
            kobject_put(&c->obj);
            return fd;
        }
        case DEVFS_DEV_PCM0: {
            extern void ac97_get_ops(void **ops_out, void **obj_out);
            extern bool ac97_device_ready(void);
            if (!ac97_device_ready()) return FD_ENODEV;
            void *ops = 0, *obj = 0;
            ac97_get_ops(&ops, &obj);
            kobject_get((struct kobject *)obj);
            int fd = fd_alloc(t, (struct kobject *)obj, FD_RIGHT_READ | FD_RIGHT_WRITE, 0);
            kobject_put((struct kobject *)obj);
            return fd;
        }
        case DEVFS_DEV_PTMX: {
            int pfd = -1;
            int r = pty_open_master(t, &pfd);
            return r ? r : pfd;
        }
        case DEVFS_DEV_PTS_SLAVE: {
            int pfd = -1;
            int r = pty_open_slave(t, node ? node->cluster : 0, &pfd);
            return r ? r : pfd;
        }
        case DEVFS_DEV_RANDOM:
        case DEVFS_DEV_URANDOM: {
            uint16_t fflags = 0;
            int r = random_create(&fflags);
            if (r < 0) return r;
            return r;
        }
        case DEVFS_DEV_ZERO:
        case DEVFS_DEV_NULL: {
            struct kobject *zv = kmalloc(sizeof(struct kobject));
            if (!zv) return FD_ENOSPC;
            kobject_init(zv, dev_id == DEVFS_DEV_ZERO ? KOBJ_ZERO : KOBJ_NULL,
                         FD_RIGHT_READ | FD_RIGHT_WRITE | FD_RIGHT_DUP,
                         dev_id == DEVFS_DEV_ZERO ? &zero_ops : &null_ops);
            int fd = fd_alloc(t, zv, FD_RIGHT_READ | FD_RIGHT_WRITE | FD_RIGHT_DUP, 0);
            kobject_put(zv);
            return fd;
        }
        default:
            return FD_EINVAL;
    }
}

int fd_install_stdio(struct task *t) {
    static bool console_ready = false;

    if (!console_ready) {
        kobject_init(&the_ttyin.obj, KOBJ_CONSOLE, FD_RIGHT_READ | FD_RIGHT_DUP, &tty_in_ops);
        the_ttyin.dest = PRINT_BOTH;

        kobject_init(&the_ttyout.obj, KOBJ_CONSOLE, FD_RIGHT_WRITE | FD_RIGHT_DUP, &tty_out_ops);
        the_ttyout.dest = PRINT_BOTH;

        kobject_init(&the_ttyerr.obj, KOBJ_CONSOLE, FD_RIGHT_WRITE | FD_RIGHT_DUP, &tty_err_ops);
        the_ttyerr.dest = PRINT_BOTH;

        console_ready = true;
    }

    int in = fd_alloc(t, &the_ttyin.obj, FD_RIGHT_READ | FD_RIGHT_DUP, 0);
    int out = fd_alloc(t, &the_ttyout.obj, FD_RIGHT_WRITE | FD_RIGHT_DUP, 0);
    int err = fd_alloc(t, &the_ttyerr.obj, FD_RIGHT_WRITE | FD_RIGHT_DUP, 0);

    if (in < 0 || out < 0 || err < 0) {
        if (in >= 0) fd_close(t, in);
        if (out >= 0) fd_close(t, out);
        if (err >= 0) fd_close(t, err);
        return FD_EMFILE;
    }

    return 0;
}

int fd_open(struct task *t, const char *path, uint32_t oflags, uint32_t mode) {
    uint32_t pl = 0;
    while (path[pl]) pl++;
    if (pl > FD_PATH_MAX) return FD_ENAMETOOLONG;

    uint32_t create_mode = (mode & 07777) & ~t->umask;
    uint32_t create_uid = t->euid;
    uint32_t create_gid = t->egid;

    fs_node_t node;
    if (!fs_lookup(path, &node)) {
        if (!(oflags & FD_OPEN_CREATE)) return FD_ENOENT;
        int pr = fd_may_create_in(t, path);
        if (pr) return pr;
        int r = fs_create(path, &node, create_mode, create_uid, create_gid);
        if (r == ABI_EEXIST) {
            if (oflags & FD_OPEN_EXCL) return FD_EEXIST;
            if (!fs_lookup(path, &node)) return FD_ENOENT;
        } else if (r) return r;
    } else if (oflags & FD_OPEN_CREATE) {
        if (oflags & FD_OPEN_EXCL) return FD_EEXIST;
    }

    uint32_t omode = oflags & FD_OPEN_MODE;
    int want = 0;
    if (omode != FD_OPEN_WRITE) want |= 4;
    if (omode != FD_OPEN_READ) want |= 2;
    if (want) {
        int pr = vfs_permission(&node, want, t);
        if (pr) return pr;
    }
    if ((oflags & FD_OPEN_TRUNC) && !node.is_dir) {
        int pr = vfs_permission(&node, 2, t);
        if (pr) return pr;
    }

    if ((node.attr & FS_ATTR_FIFO) && !(oflags & FD_OPEN_CREATE)) {
        uint64_t key = fifo_node_key(node.dev_id, node.cache_key);
        if (key) return fifo_open_fd(t, key, oflags);
    }
    if (!node.is_dir && node.ops == devfs_ops()) {
        int r = fd_open_dev(t, node.dev_id, oflags, &node);
        if (r) return r;
        return 0;
    }
    if (!node.is_dir && (oflags & FD_OPEN_DIR)) return FD_ENOTDIR;
    if (node.is_dir && (oflags & FD_OPEN_MODE) != FD_OPEN_READ) return FD_EISDIR;

    uint32_t rights = 0;
    if (node.is_dir) {
        rights |= FD_RIGHT_GETDENT;
    } else {
        if (omode != FD_OPEN_WRITE) rights |= FD_RIGHT_READ;
        if (omode != FD_OPEN_READ) rights |= FD_RIGHT_WRITE;
    }
    rights |= FD_RIGHT_DUP;

    struct file *f = kmalloc(sizeof(struct file));
    if (!f) return FD_ENOSPC;

    if (oflags & FD_OPEN_TRUNC) {
        if (!node.is_dir) {
            int r = fs_node_truncate(&node);
            if (r) { kfree(f); return r; }
        }
    }

    kobject_init(&f->obj, KOBJ_FILE, FD_RIGHTS_ALL, &file_ops);
    f->node = fs_node_ref(&node);
    if (!f->node) { kobject_release_mem(&f->obj); return FD_ENOSPC; }
    fs_node_opened(f->node);
    f->pos = 0;
    f->writable = (oflags & FD_OPEN_MODE) != FD_OPEN_READ;
    f->append = (oflags & FD_OPEN_APPEND) != 0;
    size_t path_len = strlen(path);
    if (path_len >= sizeof f->path) path_len = sizeof f->path - 1;
    memcpy(f->path, path, path_len);
    f->path[path_len] = 0;
    if (f->append) f->pos = f->node->size;

    uint16_t fflags = 0;
    if (oflags & FD_OPEN_CLOEXEC) fflags |= FD_FLAG_CLOEXEC;
    if (oflags & FD_OPEN_NONBLOCK) fflags |= FD_FLAG_NONBLOCK;

    int fd = fd_alloc(t, &f->obj, rights, fflags);

    kobject_put(&f->obj);

    if (fd < 0) return fd;
    inotify_event_path(path, IN_OPEN, 0);
    return fd;
}