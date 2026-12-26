#include "kernel/lib/string.h"
#include "kernel/fd/fd.h"
#include "kernel/fd/inotify.h"
#include "kernel/vfs/vfs.h"
#include "kernel/mm/heap/heap.h"
#include "kernel/sync/sync.h"
#include "kernel/multitask/task.h"
#include "kernel/uaccess/uaccess.h"
#include "abi/abi.h"

#define INOTIFY_MAX_WATCHES 128
#define INOTIFY_QUEUE 32
#define INOTIFY_NAME 256

struct iq_event {
    int32_t wd;
    uint32_t mask;
    uint32_t cookie;
    uint16_t namelen;
    char name[INOTIFY_NAME];
};

struct inotify_fd {
    struct kobject obj;
    struct iq_event *queue;
    uint32_t head;
    uint32_t count;
    bool overflow;
    int32_t next_wd;
};

struct inotify_watch {
    bool used;
    struct inotify_fd *owner;
    int32_t wd;
    uint32_t mask;
    bool is_dir;
    char path[FS_PATH_MAX];
};

static struct inotify_watch ino_watches[INOTIFY_MAX_WATCHES];
static spinlock_t ino_lock = SPINLOCK_INIT;
static char ino_chan;
static uint32_t ino_cookie;

static void inotify_wake(void) {
    task_wake_chan(&ino_chan);
    poll_notify();
}

static void split_parent(const char *path, char *parent, char *name) {
    size_t len = strlen(path);
    while (len > 1 && path[len - 1] == '/') len--;
    size_t slash = 0;
    bool found = false;
    for (size_t i = 0; i < len; i++) {
        if (path[i] == '/') {
            slash = i;
            found = true;
        }
    }
    size_t nn = 0;
    if (found) {
        for (size_t i = slash + 1; i < len && nn < INOTIFY_NAME - 1; i++)
            name[nn++] = path[i];
        size_t pn = slash == 0 ? 1 : slash;
        memcpy(parent, path, pn);
        parent[pn] = 0;
    } else {
        for (size_t i = 0; i < len && nn < INOTIFY_NAME - 1; i++)
            name[nn++] = path[i];
        parent[0] = '/';
        parent[1] = 0;
    }
    name[nn] = 0;
}

static void queue_event(struct inotify_fd *ifd, int32_t wd, uint32_t mask,
                        uint32_t cookie, const char *name) {
    if (!ifd || !ifd->queue) return;
    if (ifd->count >= INOTIFY_QUEUE) {
        /* Queue full: coalesce into one overflow event, delivered
         * once the queue drains.
         * time zone overflow [insert whatever that flowers emoji is] */
        ifd->overflow = true;
        return;
    }
    uint32_t idx = (ifd->head + ifd->count) % INOTIFY_QUEUE;
    struct iq_event *e = &ifd->queue[idx];
    memset(e, 0, sizeof *e);
    e->wd = wd;
    e->mask = mask;
    e->cookie = cookie;
    if (name && *name) {
        size_t n = 0;
        while (name[n] && n < INOTIFY_NAME - 1) {
            e->name[n] = name[n];
            n++;
        }
        e->namelen = (uint16_t)n;
    }
    ifd->count++;
}

static void remove_watch_locked(struct inotify_watch *w, bool ignored) {
    if (!w->used) return;
    if (ignored) queue_event(w->owner, w->wd, IN_IGNORED, 0, NULL);
    w->used = false;
    w->owner = NULL;
}

static int64_t inotify_read_at(struct kobject *o, void *ubuf, uint32_t len,
                               uint64_t off) {
    (void)off;
    struct inotify_fd *ifd = (struct inotify_fd *)o;
    uint64_t flags;
    spin_lock_irqsave(&ino_lock, &flags);

    bool have_overflow = ifd->count == 0 && ifd->overflow;
    if (ifd->count == 0 && !have_overflow) {
        spin_unlock_irqrestore(&ino_lock, flags);
        return FD_EAGAIN;
    }

    struct iq_event ev;
    if (have_overflow) {
        memset(&ev, 0, sizeof ev);
        ev.wd = -1;
        ev.mask = IN_Q_OVERFLOW;
    } else {
        ev = ifd->queue[ifd->head];
    }

    uint32_t name_len = ev.namelen ? (uint32_t)ev.namelen + 1u : 0u;
    uint32_t padded = (name_len + 3u) & ~3u;
    uint32_t total = (uint32_t)sizeof(struct sys_inotify_event) + padded;
    if (len < total) {
        /* One event must fit whole' partial reads are not allowed. */
        spin_unlock_irqrestore(&ino_lock, flags);
        return FD_EINVAL;
    }

    if (have_overflow) {
        ifd->overflow = false;
    } else {
        ifd->head = (ifd->head + 1) % INOTIFY_QUEUE;
        ifd->count--;
    }
    spin_unlock_irqrestore(&ino_lock, flags);

    uint8_t out[sizeof(struct sys_inotify_event) + INOTIFY_NAME + 4];
    memset(out, 0, sizeof out);
    struct sys_inotify_event hdr;
    hdr.wd = ev.wd;
    hdr.mask = ev.mask;
    hdr.cookie = ev.cookie;
    hdr.len = padded;
    memcpy(out, &hdr, sizeof hdr);
    if (ev.namelen)
        memcpy(out + sizeof hdr, ev.name, (size_t)ev.namelen + 1u);

    if (!copyout(ubuf, out, total)) return FD_EFAULT;
    return (int64_t)total;
}

static int inotify_wait_readable(struct kobject *o) {
    struct inotify_fd *ifd = (struct inotify_fd *)o;
    for (;;) {
        if (ifd->count || ifd->overflow) return 0;
        if (task_sig_pending()) return FD_EINTR;
        task_wait(&ino_chan, 0);
    }
}

static bool inotify_poll_ready(struct kobject *o, uint16_t events,
                               uint16_t *revents) {
    struct inotify_fd *ifd = (struct inotify_fd *)o;
    if ((events & ABI_POLLIN) && (ifd->count || ifd->overflow))
        *revents |= ABI_POLLIN;
    if (events & ABI_POLLOUT) *revents |= ABI_POLLOUT;
    return *revents != 0;
}

static int inotify_close(struct kobject *o) {
    struct inotify_fd *ifd = (struct inotify_fd *)o;
    uint64_t flags;
    spin_lock_irqsave(&ino_lock, &flags);
    for (uint32_t i = 0; i < INOTIFY_MAX_WATCHES; i++) {
        if (ino_watches[i].used && ino_watches[i].owner == ifd)
            ino_watches[i].used = false;
    }
    kfree(ifd->queue);
    ifd->queue = NULL;
    spin_unlock_irqrestore(&ino_lock, flags);
    return 0;
}

static const struct kobject_ops inotify_ops = {
    .read_at = inotify_read_at,
    .wait_readable = inotify_wait_readable,
    .poll_ready = inotify_poll_ready,
    .close = inotify_close,
};

int inotify_create(uint32_t flags) {
    struct task *t = task_current();
    if (!t) return FD_EINVAL;

    struct inotify_fd *ifd = kmalloc(sizeof(struct inotify_fd));
    if (!ifd) return FD_ENOMEM;
    memset(ifd, 0, sizeof *ifd);
    ifd->queue = kmalloc(sizeof(struct iq_event) * INOTIFY_QUEUE);
    if (!ifd->queue) {
        kfree(ifd);
        return FD_ENOMEM;
    }
    memset(ifd->queue, 0, sizeof(struct iq_event) * INOTIFY_QUEUE);
    ifd->next_wd = 1;

    kobject_init(&ifd->obj, KOBJ_INOTIFY,
                 FD_RIGHT_READ | FD_RIGHT_DUP, &inotify_ops);
    ifd->obj.user_bufs = true;

    uint16_t fflags = 0;
    if (flags & ABI_O_NONBLOCK) fflags |= FD_FLAG_NONBLOCK;
    if (flags & ABI_O_CLOEXEC) fflags |= FD_FLAG_CLOEXEC;

    int fd = fd_alloc(t, &ifd->obj, FD_RIGHT_READ | FD_RIGHT_DUP, fflags);
    kobject_put(&ifd->obj);
    return fd;
}

int inotify_add_watch(int fd, const char *path, uint32_t mask) {
    struct task *t = task_current();
    if (!t || !path) return FD_EINVAL;
    if (!mask) return FD_EINVAL;

    struct kobject *o = fd_get_checked(t, fd, KOBJ_INOTIFY, FD_RIGHT_READ);
    if (!o) return FD_EBADF;

    fs_node_t node;
    if (!fs_lookup(path, &node)) {
        kobject_put(o);
        return FD_ENOENT;
    }
    if ((mask & IN_ONLYDIR) && !node.is_dir) {
        kobject_put(o);
        return FD_ENOTDIR;
    }

    struct inotify_fd *ifd = (struct inotify_fd *)o;
    uint64_t flags;
    spin_lock_irqsave(&ino_lock, &flags);

    for (uint32_t i = 0; i < INOTIFY_MAX_WATCHES; i++) {
        struct inotify_watch *w = &ino_watches[i];
        if (!w->used || w->owner != ifd || strcmp(w->path, path)) continue;
        if (mask & IN_MASK_ADD) w->mask |= mask;
        else w->mask = mask;
        w->is_dir = node.is_dir;
        int32_t wd = w->wd;
        spin_unlock_irqrestore(&ino_lock, flags);
        kobject_put(o);
        return wd;
    }

    for (uint32_t i = 0; i < INOTIFY_MAX_WATCHES; i++) {
        struct inotify_watch *w = &ino_watches[i];
        if (w->used) continue;
        memset(w, 0, sizeof *w);
        w->used = true;
        w->owner = ifd;
        w->wd = ifd->next_wd++;
        if (ifd->next_wd <= 0) ifd->next_wd = 1;
        w->mask = mask;
        w->is_dir = node.is_dir;
        size_t n = strlen(path);
        if (n >= sizeof w->path) n = sizeof w->path - 1;
        memcpy(w->path, path, n);
        w->path[n] = 0;
        int32_t wd = w->wd;
        spin_unlock_irqrestore(&ino_lock, flags);
        kobject_put(o);
        return wd;
    }

    spin_unlock_irqrestore(&ino_lock, flags);
    kobject_put(o);
    return FD_ENOSPC;
}

int inotify_rm_watch(int fd, int wd) {
    struct task *t = task_current();
    if (!t) return FD_EINVAL;
    struct kobject *o = fd_get_checked(t, fd, KOBJ_INOTIFY, FD_RIGHT_READ);
    if (!o) return FD_EBADF;
    struct inotify_fd *ifd = (struct inotify_fd *)o;

    int r = FD_EINVAL;
    uint64_t flags;
    spin_lock_irqsave(&ino_lock, &flags);
    for (uint32_t i = 0; i < INOTIFY_MAX_WATCHES; i++) {
        struct inotify_watch *w = &ino_watches[i];
        if (!w->used || w->owner != ifd || w->wd != wd) continue;
        remove_watch_locked(w, true);
        r = 0;
        break;
    }
    spin_unlock_irqrestore(&ino_lock, flags);
    kobject_put(o);
    if (r == 0) inotify_wake();
    return r;
}

uint32_t inotify_next_cookie(void) {
    return __atomic_add_fetch(&ino_cookie, 1, __ATOMIC_RELAXED);
}

void inotify_event_path(const char *path, uint32_t mask, uint32_t cookie) {
    if (!path || !mask) return;
    char parent[FS_PATH_MAX];
    char name[INOTIFY_NAME];
    split_parent(path, parent, name);

    uint64_t flags;
    spin_lock_irqsave(&ino_lock, &flags);
    for (uint32_t i = 0; i < INOTIFY_MAX_WATCHES; i++) {
        struct inotify_watch *w = &ino_watches[i];
        if (!w->used) continue;

        bool self = !strcmp(w->path, path);
        bool child = w->is_dir && !strcmp(w->path, parent);
        if (!self && !child) continue;

        uint32_t evmask = mask & w->mask;
        if (!self && (mask & (IN_DELETE_SELF | IN_MOVE_SELF)))
            evmask &= ~(IN_DELETE_SELF | IN_MOVE_SELF);
        /* IN_ISDIR describes the subject, not the watch mask,
         * so child events inherit it from the event itself. */
        if (!self && (mask & IN_ISDIR))
            evmask |= IN_ISDIR;
        if (evmask)
            queue_event(w->owner, w->wd, evmask, cookie, self ? NULL : name);

        if (self && (mask & (IN_DELETE_SELF | IN_MOVE_SELF))) {
            remove_watch_locked(w, true);
        } else if (evmask && (w->mask & IN_ONESHOT)) {
            remove_watch_locked(w, true);
        }
    }
    spin_unlock_irqrestore(&ino_lock, flags);
    inotify_wake();
}
