#include "kernel/pipe/pipe.h"
#include "kernel/fd/fd.h"
#include "kernel/lib/string.h"
#include "kernel/mm/heap/heap.h"
#include "kernel/mm/slab/slab.h"
#include "kernel/sync/preempt.h"
#include "kernel/sync/sync.h"
#include "kernel/multitask/task.h"
#include "kernel/uaccess/uaccess.h"
#include "arch/x86_64/pit/pit.h"

static spinlock_t pipe_lock = SPINLOCK_INIT;

struct sp_fdmsg {
    struct kobject *objs[16];
    uint16_t rights[16];
    uint16_t flags[16];
    int nfds;
    size_t databytes;
    size_t consumed;
};

struct pipe_pair {
    uint8_t *ring;
    uint32_t cap;
    uint32_t count;
    uint32_t head;
    uint32_t read_ends;
    uint32_t write_ends;
    uint32_t refs;
    uint64_t fifo_rd_opens;
    uint64_t fifo_wr_opens;
    char chan;
    struct sp_fdmsg *fdq;
    uint32_t fdq_head;
    uint32_t fdq_count;
    uint32_t fdq_cap;
};

struct pipe_end {
    struct kobject obj;
    struct pipe_pair *pair;
    bool is_read;
};

static struct kmem_cache *pipe_end_cache;

void pipe_cache_init(void) {
    pipe_end_cache = kmem_cache_create("pipe_end", sizeof(struct pipe_end), 16);
}

static int64_t pipe_read_at(struct kobject *o, void *ubuf, uint32_t len, uint64_t off) {
    (void)off;
    if (!ubuf || !len) return 0;

    struct pipe_end *pe = (struct pipe_end *)o;
    struct pipe_pair *p = pe->pair;

    uint32_t n, head, first;
    char *dst = (char *)ubuf;

    lock_acquire(LOCK_PIPE, &pipe_lock);

    if (p->count == 0) {
        bool eof = (p->write_ends == 0);
        lock_release(LOCK_PIPE, &pipe_lock);
        return eof ? 0 : FD_EAGAIN;
    }

    n = len < p->count ? len : p->count;
    if (user_valid_range(dst, n) != n) {
        lock_release(LOCK_PIPE, &pipe_lock);
        return FD_EFAULT;
    }
    head = p->head;
    first = p->cap - head;
    if (first > n) first = n;

    if (!copyout(dst, p->ring + head, first)) {
        lock_release(LOCK_PIPE, &pipe_lock);
        return FD_EFAULT;
    }
    if (n > first) {
        if (!copyout(dst + first, p->ring, n - first)) {
            lock_release(LOCK_PIPE, &pipe_lock);
            return FD_EFAULT;
        }
    }

    p->head = (head + n) % p->cap;
    p->count -= n;

    lock_release(LOCK_PIPE, &pipe_lock);

    task_wake_chan(&p->chan);
    poll_notify();

    return (int64_t)n;
}

static int64_t pipe_write_at(struct kobject *o, const void *ubuf, uint32_t len, uint64_t off) {
    (void)off;
    if (!ubuf || !len) return 0;

    struct pipe_end *pe = (struct pipe_end *)o;
    struct pipe_pair *p = pe->pair;

    uint32_t n, tail, first;
    const char *src = (const char *)ubuf;

    lock_acquire(LOCK_PIPE, &pipe_lock);

    if (p->read_ends == 0) {
        lock_release(LOCK_PIPE, &pipe_lock);
        struct task *t = task_current();
        if (t) task_signal_post(t, ABI_SIGPIPE);
        return FD_EPIPE;
    }

    uint32_t space = p->cap - p->count;
    if (space == 0) {
        lock_release(LOCK_PIPE, &pipe_lock);
        return FD_EAGAIN;
    }

    if (len <= ABI_PIPE_BUF && space < len) {
        lock_release(LOCK_PIPE, &pipe_lock);
        return FD_EAGAIN;
    }

    n = len < space ? len : space;
    if (user_valid_range(src, n) != n) {
        lock_release(LOCK_PIPE, &pipe_lock);
        return FD_EFAULT;
    }
    tail = (p->head + p->count) % p->cap;
    first = p->cap - tail;
    if (first > n) first = n;

    if (!copyin((void *)(p->ring + tail), src, first)) {
        lock_release(LOCK_PIPE, &pipe_lock);
        return FD_EFAULT;
    }
    if (n > first) {
        if (!copyin((void *)p->ring, src + first, n - first)) {
            lock_release(LOCK_PIPE, &pipe_lock);
            return FD_EFAULT;
        }
    }

    p->count += n;

    lock_release(LOCK_PIPE, &pipe_lock);

    task_wake_chan(&p->chan);
    poll_notify();

    return (int64_t)n;
}

static int pipe_wait_readable(struct kobject *o) {
    struct pipe_end *pe = (struct pipe_end *)o;
    struct pipe_pair *p = pe->pair;

    uint64_t rflags;
    __asm__ volatile("pushfq; pop %0; cli" : "=r"(rflags) :: "memory");

    for (;;) {
        uint64_t seen = task_chan_epoch();
        if (task_sig_pending()) {
            if (rflags & 0x200) __asm__ volatile("sti" ::: "memory");
            return FD_EINTR;
        }
        lock_acquire(LOCK_PIPE, &pipe_lock);
        bool ready = p->count > 0 || p->write_ends == 0;
        lock_release(LOCK_PIPE, &pipe_lock);
        if (ready) break;
        task_wait_epoch(&p->chan, pit_get_ticks() + 50, seen);
    }

    if (rflags & 0x200) __asm__ volatile("sti" ::: "memory");
    return 0;
}

static int pipe_wait_writable(struct kobject *o) {
    struct pipe_end *pe = (struct pipe_end *)o;
    struct pipe_pair *p = pe->pair;

    uint64_t rflags;
    __asm__ volatile("pushfq; pop %0; cli" : "=r"(rflags) :: "memory");

    for (;;) {
        uint64_t seen = task_chan_epoch();
        if (task_sig_pending()) {
            if (rflags & 0x200) __asm__ volatile("sti" ::: "memory");
            return FD_EINTR;
        }
        lock_acquire(LOCK_PIPE, &pipe_lock);
        bool ready = (p->cap - p->count) > 0 || p->read_ends == 0;
        lock_release(LOCK_PIPE, &pipe_lock);
        if (ready) break;
        task_wait_epoch(&p->chan, pit_get_ticks() + 50, seen);
    }

    if (rflags & 0x200) __asm__ volatile("sti" ::: "memory");
    return 0;
}

static bool pipe_poll_read(struct kobject *o, uint16_t events, uint16_t *revents) {
    struct pipe_end *pe = (struct pipe_end *)o;
    struct pipe_pair *p = pe->pair;

    lock_acquire(LOCK_PIPE, &pipe_lock);
    bool can_read = p->count > 0 || p->write_ends == 0;
    lock_release(LOCK_PIPE, &pipe_lock);

    if ((events & ABI_POLLIN) && can_read) *revents |= ABI_POLLIN;
    return *revents != 0;
}

static bool pipe_poll_write(struct kobject *o, uint16_t events, uint16_t *revents) {
    struct pipe_end *pe = (struct pipe_end *)o;
    struct pipe_pair *p = pe->pair;

    lock_acquire(LOCK_PIPE, &pipe_lock);
    bool can_write = (p->cap - p->count) > 0;
    bool broken = p->read_ends == 0;
    lock_release(LOCK_PIPE, &pipe_lock);

    if ((events & ABI_POLLOUT) && can_write) *revents |= ABI_POLLOUT;
    if (broken) *revents |= ABI_POLLERR;
    return *revents != 0;
}

static void sp_fdq_clear(struct pipe_pair *p) {
    if (!p->fdq) return;
    for (uint32_t i = 0; i < p->fdq_count; i++) {
        struct sp_fdmsg *e = &p->fdq[(p->fdq_head + i) % p->fdq_cap];
        for (int j = 0; j < e->nfds; j++) kobject_put(e->objs[j]);
    }
    kfree(p->fdq);
    p->fdq = NULL;
    p->fdq_head = 0;
    p->fdq_count = 0;
    p->fdq_cap = 0;
}

static bool sp_fdq_append(struct pipe_pair *p, struct kobject **objs,
                          uint16_t *rights, uint16_t *flags, int nfds,
                          size_t databytes) {
    lock_acquire(LOCK_PIPE, &pipe_lock);
    if (p->fdq_count == p->fdq_cap) {
        uint32_t ncap = p->fdq_cap ? p->fdq_cap * 2 : 8;
        struct sp_fdmsg *nq = (struct sp_fdmsg *)kmalloc(sizeof(struct sp_fdmsg) * ncap);
        if (!nq) {
            lock_release(LOCK_PIPE, &pipe_lock);
            return false;
        }
        for (uint32_t i = 0; i < p->fdq_count; i++)
            nq[i] = p->fdq[(p->fdq_head + i) % p->fdq_cap];
        if (p->fdq) kfree(p->fdq);
        p->fdq = nq;
        p->fdq_cap = ncap;
        p->fdq_head = 0;
    }
    struct sp_fdmsg *e = &p->fdq[(p->fdq_head + p->fdq_count) % p->fdq_cap];
    memset(e, 0, sizeof *e);
    e->nfds = nfds;
    e->databytes = databytes;
    for (int j = 0; j < nfds; j++) {
        e->objs[j] = objs[j];
        e->rights[j] = rights[j];
        e->flags[j] = flags[j];
    }
    p->fdq_count++;
    lock_release(LOCK_PIPE, &pipe_lock);
    return true;
}

static bool sp_fdq_peek(struct pipe_pair *p, size_t *remaining) {
    lock_acquire(LOCK_PIPE, &pipe_lock);
    if (!p->fdq_count) {
        lock_release(LOCK_PIPE, &pipe_lock);
        return false;
    }
    struct sp_fdmsg *e = &p->fdq[p->fdq_head];
    *remaining = e->databytes - e->consumed;
    lock_release(LOCK_PIPE, &pipe_lock);
    return true;
}

static void sp_fdq_consume(struct pipe_pair *p, size_t n) {
    lock_acquire(LOCK_PIPE, &pipe_lock);
    if (p->fdq_count > 0) p->fdq[p->fdq_head].consumed += n;
    lock_release(LOCK_PIPE, &pipe_lock);
}

static bool sp_fdq_pop(struct pipe_pair *p, struct sp_fdmsg *out) {
    lock_acquire(LOCK_PIPE, &pipe_lock);
    if (!p->fdq_count) {
        lock_release(LOCK_PIPE, &pipe_lock);
        return false;
    }
    *out = p->fdq[p->fdq_head];
    memset(&p->fdq[p->fdq_head], 0, sizeof(struct sp_fdmsg));
    p->fdq_head = (p->fdq_head + 1) % p->fdq_cap;
    p->fdq_count--;
    lock_release(LOCK_PIPE, &pipe_lock);
    return true;
}

static int sp_deliver(struct task *t, struct sp_fdmsg *e, int *fd_out,
                      int maxfds, bool *ctrunc) {
    int installed = 0;
    for (int j = 0; j < e->nfds; j++) {
        int fd = fd_alloc(t, e->objs[j], e->rights[j], e->flags[j]);
        if (fd < 0) {
            *ctrunc = true;
            continue;
        }
        if (installed < maxfds) {
            fd_out[installed++] = fd;
        } else {
            *ctrunc = true;
            fd_close(t, fd);
        }
    }
    for (int j = 0; j < e->nfds; j++) kobject_put(e->objs[j]);
    return installed;
}

static int pipe_close(struct kobject *o) {
    struct pipe_end *pe = (struct pipe_end *)o;
    struct pipe_pair *p = pe->pair;

    lock_acquire(LOCK_PIPE, &pipe_lock);
    if (pe->is_read) p->read_ends--;
    else p->write_ends--;
    uint32_t refs = --p->refs;
    lock_release(LOCK_PIPE, &pipe_lock);

    if (refs == 0) {
        sp_fdq_clear(p);
        kfree(p->ring);
        kfree(p);
        return 0;
    }

    task_wake_chan(&p->chan);
    poll_notify();
    return 0;
}

static const struct kobject_ops pipe_read_ops = {
    .read_at = pipe_read_at,
    .write_at = NULL,
    .lseek = NULL,
    .close = pipe_close,
    .wait_readable = pipe_wait_readable,
    .wait_writable = NULL,
    .poll_ready = pipe_poll_read,
};

static const struct kobject_ops pipe_write_ops = {
    .read_at = NULL,
    .write_at = pipe_write_at,
    .lseek = NULL,
    .close = pipe_close,
    .wait_readable = NULL,
    .wait_writable = pipe_wait_writable,
    .poll_ready = pipe_poll_write,
};

static struct pipe_pair *pipe_pair_alloc(void) {
    struct pipe_pair *p = (struct pipe_pair *)kmalloc(sizeof(struct pipe_pair));
    if (!p) return NULL;

    memset(p, 0, sizeof *p);
    p->ring = kmalloc(PIPE_CAPACITY);
    if (!p->ring) {
        kfree(p);
        return NULL;
    }
    p->cap = PIPE_CAPACITY;
    return p;
}

static struct pipe_end *pipe_end_new(struct pipe_pair *p, bool is_read) {
    struct pipe_end *pe = (struct pipe_end *)kmem_cache_alloc(pipe_end_cache);
    if (!pe) return NULL;

    pe->pair = p;
    pe->is_read = is_read;

    kobject_init(&pe->obj, KOBJ_PIPE,
                 (is_read ? FD_RIGHT_READ : FD_RIGHT_WRITE) | FD_RIGHT_DUP,
                 is_read ? &pipe_read_ops : &pipe_write_ops);
    pe->obj.cache = pipe_end_cache;
    pe->obj.user_bufs = true;
    return pe;
}

static bool pipe_pair_new(struct pipe_end **r_out, struct pipe_end **w_out) {
    struct pipe_pair *p = pipe_pair_alloc();
    if (!p) return false;

    p->read_ends = 1;
    p->write_ends = 1;
    p->refs = 2;

    struct pipe_end *r = pipe_end_new(p, true);
    struct pipe_end *w = r ? pipe_end_new(p, false) : NULL;
    if (!r || !w) {
        if (r) kmem_cache_free(pipe_end_cache, r);
        kfree(p->ring);
        kfree(p);
        return false;
    }

    *r_out = r;
    *w_out = w;
    return true;
}

int pipe_create(struct task *t, int fds[2]) {
    if (!t) return -1;

    struct pipe_end *r = NULL, *w = NULL;
    if (!pipe_pair_new(&r, &w)) return -1;

    int rfd = fd_alloc(t, &r->obj, FD_RIGHT_READ | FD_RIGHT_DUP, 0);
    int wfd = -1;
    if (rfd >= 0) wfd = fd_alloc(t, &w->obj, FD_RIGHT_WRITE | FD_RIGHT_DUP, 0);

    kobject_put(&r->obj);
    kobject_put(&w->obj);

    if (rfd < 0 || wfd < 0) {
        if (rfd >= 0) fd_close(t, rfd);
        return -1;
    }

    fds[0] = rfd;
    fds[1] = wfd;
    return 0;
}

struct sockpair_end {
    struct kobject obj;
    struct pipe_end *rd;
    struct pipe_end *wr;
};

static struct sockpair_end *sp_of(struct kobject *o) { return (struct sockpair_end *)o; }

static int64_t sp_read_at(struct kobject *o, void *ubuf, uint32_t len, uint64_t off) {
    struct sockpair_end *pe = sp_of(o);
    return pe->rd->obj.ops->read_at(&pe->rd->obj, ubuf, len, off);
}

static int64_t sp_write_at(struct kobject *o, const void *ubuf, uint32_t len, uint64_t off) {
    struct sockpair_end *pe = sp_of(o);
    return pe->wr->obj.ops->write_at(&pe->wr->obj, ubuf, len, off);
}

static int sp_wait_readable(struct kobject *o) {
    struct sockpair_end *pe = sp_of(o);
    return pe->rd->obj.ops->wait_readable(&pe->rd->obj);
}

static int sp_wait_writable(struct kobject *o) {
    struct sockpair_end *pe = sp_of(o);
    return pe->wr->obj.ops->wait_writable(&pe->wr->obj);
}

static bool sp_poll(struct kobject *o, uint16_t events, uint16_t *revents) {
    struct sockpair_end *pe = sp_of(o);
    uint16_t rev = 0;
    pe->rd->obj.ops->poll_ready(&pe->rd->obj, events, &rev);
    pe->wr->obj.ops->poll_ready(&pe->wr->obj, events, &rev);
    *revents |= rev;
    return *revents != 0;
}

static int sp_close(struct kobject *o) {
    struct sockpair_end *pe = sp_of(o);
    kobject_put(&pe->rd->obj);
    kobject_put(&pe->wr->obj);
    return 0;
}

static const struct kobject_ops sockpair_ops = {
    .read_at = sp_read_at,
    .write_at = sp_write_at,
    .lseek = NULL,
    .close = sp_close,
    .wait_readable = sp_wait_readable,
    .wait_writable = sp_wait_writable,
    .poll_ready = sp_poll,
};

/*
 * A socketpair is two pipe pairs wired crosswise; each wrapper
 * owns the initial references of its two pipe ends.
 */
int socketpair_create(struct task *t, int fds[2], uint16_t flags) {
    if (!t || !fds) return -1;

    struct pipe_end *r1 = NULL, *w1 = NULL, *r2 = NULL, *w2 = NULL;
    if (!pipe_pair_new(&r1, &w1)) return -1;
    if (!pipe_pair_new(&r2, &w2)) {
        kobject_put(&r1->obj);
        kobject_put(&w1->obj);
        return -1;
    }

    struct sockpair_end *a = (struct sockpair_end *)kmalloc(sizeof(struct sockpair_end));
    struct sockpair_end *b = (struct sockpair_end *)kmalloc(sizeof(struct sockpair_end));
    if (!a || !b) {
        if (a) kfree(a);
        if (b) kfree(b);
        kobject_put(&r1->obj);
        kobject_put(&w1->obj);
        kobject_put(&r2->obj);
        kobject_put(&w2->obj);
        return -1;
    }
    memset(a, 0, sizeof *a);
    memset(b, 0, sizeof *b);
    a->rd = r1;
    a->wr = w2;
    b->rd = r2;
    b->wr = w1;

    kobject_init(&a->obj, KOBJ_SOCKETPAIR,
                 FD_RIGHT_READ | FD_RIGHT_WRITE | FD_RIGHT_DUP, &sockpair_ops);
    a->obj.user_bufs = true;
    kobject_init(&b->obj, KOBJ_SOCKETPAIR,
                 FD_RIGHT_READ | FD_RIGHT_WRITE | FD_RIGHT_DUP, &sockpair_ops);
    b->obj.user_bufs = true;

    int afd = fd_alloc(t, &a->obj, FD_RIGHT_READ | FD_RIGHT_WRITE | FD_RIGHT_DUP, flags);
    int bfd = -1;
    if (afd >= 0)
        bfd = fd_alloc(t, &b->obj, FD_RIGHT_READ | FD_RIGHT_WRITE | FD_RIGHT_DUP, flags);

    kobject_put(&a->obj);
    kobject_put(&b->obj);

    if (afd < 0 || bfd < 0) {
        if (afd >= 0) fd_close(t, afd);
        if (bfd >= 0) fd_close(t, bfd);
        return -1;
    }

    fds[0] = afd;
    fds[1] = bfd;
    return 0;
}

int64_t sockpair_sendmsg(struct task *t, struct kobject *o,
                         const struct pipe_iovec *iov, int iovcnt,
                         struct kobject **objs, uint16_t *rights,
                         uint16_t *flags, int nfds, bool nonblock) {
    (void)t;
    struct sockpair_end *pe = sp_of(o);
    struct pipe_end *wr = pe->wr;
    size_t total = 0;
    int64_t err = 0;

    for (int i = 0; i < iovcnt && !err; i++) {
        size_t off = 0;
        while (off < iov[i].len) {
            int64_t r = wr->obj.ops->write_at(&wr->obj,
                                              (const uint8_t *)iov[i].base + off,
                                              (uint32_t)(iov[i].len - off), 0);
            if (r == FD_EAGAIN) {
                if (nonblock) { err = FD_EAGAIN; break; }
                int w = wr->obj.ops->wait_writable(&wr->obj);
                if (w < 0) { err = w; break; }
                continue;
            }
            if (r < 0) { err = r; break; }
            if (r == 0) break;
            off += (size_t)r;
            total += (size_t)r;
        }
    }

    if (err && total == 0) {
        for (int j = 0; j < nfds; j++) kobject_put(objs[j]);
        return err;
    }
    if (!sp_fdq_append(wr->pair, objs, rights, flags, nfds, total)) {
        for (int j = 0; j < nfds; j++) kobject_put(objs[j]);
        return total ? (int64_t)total : FD_ENOMEM;
    }
    return (int64_t)total;
}

int64_t sockpair_recvmsg(struct task *t, struct kobject *o,
                         struct pipe_iovec *iov, int iovcnt,
                         int *fd_out, int maxfds, int *nfds_out,
                         bool *ctrunc, bool nonblock) {
    struct sockpair_end *pe = sp_of(o);
    struct pipe_end *rd = pe->rd;
    *nfds_out = 0;
    *ctrunc = false;
    size_t total = 0;

    for (int i = 0; i < iovcnt; i++) {
        size_t off = 0;
        while (off < iov[i].len) {
            size_t remain = 0;
            bool has = sp_fdq_peek(rd->pair, &remain);
            if (has && remain == 0) {
                struct sp_fdmsg e;
                if (sp_fdq_pop(rd->pair, &e))
                    *nfds_out = sp_deliver(t, &e, fd_out, maxfds, ctrunc);
                return (int64_t)total;
            }
            uint32_t want = (uint32_t)(iov[i].len - off);
            if (has && want > remain) want = (uint32_t)remain;
            int64_t r = rd->obj.ops->read_at(&rd->obj,
                                             (uint8_t *)iov[i].base + off, want, 0);
            if (r == FD_EAGAIN) {
                if (total > 0) return (int64_t)total;
                if (nonblock) return FD_EAGAIN;
                int w = rd->obj.ops->wait_readable(&rd->obj);
                if (w < 0) return w;
                continue;
            }
            if (r < 0) return total ? (int64_t)total : r;
            if (r == 0) return (int64_t)total;
            off += (size_t)r;
            total += (size_t)r;
            if (has) {
                sp_fdq_consume(rd->pair, (size_t)r);
                size_t rem2 = 0;
                if (sp_fdq_peek(rd->pair, &rem2) && rem2 == 0) {
                    struct sp_fdmsg e;
                    if (sp_fdq_pop(rd->pair, &e))
                        *nfds_out = sp_deliver(t, &e, fd_out, maxfds, ctrunc);
                    return (int64_t)total;
                }
            }
        }
    }
    return (int64_t)total;
}

/*
 * Named pipes: one pipe pair per FIFO inode, registered at
 * mkfifo time and dropped at unlink; opens rendezvous on it.
 */
struct fifo_entry {
    uint64_t key;
    struct pipe_pair *pair;
    uint32_t refs;
    bool linked;
    bool pair_dead;
    struct fifo_entry *next;
};

static struct fifo_entry *fifo_list;

uint64_t fifo_node_key(uint32_t dev_id, uint64_t cache_key) {
    if (!cache_key) return 0;
    return ((uint64_t)dev_id << 32) | (uint32_t)cache_key;
}

static struct fifo_entry *fifo_find_locked(uint64_t key) {
    for (struct fifo_entry *e = fifo_list; e; e = e->next)
        if (e->key == key) return e;
    return NULL;
}

static void fifo_free_pair(struct pipe_pair *p) {
    sp_fdq_clear(p);
    kfree(p->ring);
    kfree(p);
}

int fifo_register(uint64_t key) {
    if (!key) return -1;

    struct pipe_pair *p = pipe_pair_alloc();
    if (!p) return -1;
    p->refs = 1;

    struct fifo_entry *e = (struct fifo_entry *)kmalloc(sizeof(struct fifo_entry));
    if (!e) {
        kfree(p->ring);
        kfree(p);
        return -1;
    }
    memset(e, 0, sizeof *e);
    e->key = key;
    e->pair = p;
    e->refs = 1;
    e->linked = true;

    lock_acquire(LOCK_PIPE, &pipe_lock);
    if (fifo_find_locked(key)) {
        lock_release(LOCK_PIPE, &pipe_lock);
        kfree(e);
        kfree(p->ring);
        kfree(p);
        return 0;
    }
    e->next = fifo_list;
    fifo_list = e;
    lock_release(LOCK_PIPE, &pipe_lock);
    return 0;
}

static void fifo_put(struct fifo_entry *e) {
    struct pipe_pair *pair = NULL;
    lock_acquire(LOCK_PIPE, &pipe_lock);
    if (--e->refs == 0 && !e->linked) {
        pair = e->pair_dead ? e->pair : NULL;
        lock_release(LOCK_PIPE, &pipe_lock);
        kfree(e);
        if (pair) fifo_free_pair(pair);
        return;
    }
    lock_release(LOCK_PIPE, &pipe_lock);
}

static struct fifo_entry *fifo_get(uint64_t key) {
    lock_acquire(LOCK_PIPE, &pipe_lock);
    struct fifo_entry *e = fifo_find_locked(key);
    if (e) e->refs++;
    lock_release(LOCK_PIPE, &pipe_lock);
    if (e) return e;
    if (fifo_register(key)) return NULL;
    lock_acquire(LOCK_PIPE, &pipe_lock);
    e = fifo_find_locked(key);
    if (e) e->refs++;
    lock_release(LOCK_PIPE, &pipe_lock);
    return e;
}

void fifo_unlink_key(uint64_t key) {
    struct fifo_entry *e = NULL;
    struct pipe_pair *pair = NULL;

    lock_acquire(LOCK_PIPE, &pipe_lock);
    struct fifo_entry **pp = &fifo_list;
    while (*pp && *pp != fifo_find_locked(key)) pp = &(*pp)->next;
    e = *pp;
    if (!e) {
        lock_release(LOCK_PIPE, &pipe_lock);
        return;
    }
    *pp = e->next;
    e->linked = false;
    e->pair->refs--;
    e->pair_dead = e->pair->refs == 0;
    if (--e->refs == 0) {
        pair = e->pair_dead ? e->pair : NULL;
        lock_release(LOCK_PIPE, &pipe_lock);
        kfree(e);
        if (pair) fifo_free_pair(pair);
        return;
    }
    lock_release(LOCK_PIPE, &pipe_lock);
}

int fifo_open_fd(struct task *t, uint64_t key, uint32_t oflags) {
    struct fifo_entry *e = fifo_get(key);
    if (!e) return FD_ENOMEM;
    struct pipe_pair *pair = e->pair;

    uint32_t accmode = oflags & FD_OPEN_MODE;
    bool rdwr = accmode == ABI_O_RDWR;
    bool reader = accmode == FD_OPEN_READ || rdwr;
    bool writer = accmode == FD_OPEN_WRITE || rdwr;
    bool nonblock = (oflags & FD_OPEN_NONBLOCK) != 0;

    if (accmode == FD_OPEN_WRITE && nonblock) {
        lock_acquire(LOCK_PIPE, &pipe_lock);
        bool has_reader = pair->read_ends > 0;
        lock_release(LOCK_PIPE, &pipe_lock);
        if (!has_reader) {
            fifo_put(e);
            return FD_ENXIO;
        }
    }

    uint16_t fflags = 0;
    if (oflags & FD_OPEN_CLOEXEC) fflags |= FD_FLAG_CLOEXEC;
    if (oflags & FD_OPEN_NONBLOCK) fflags |= FD_FLAG_NONBLOCK;

    struct pipe_end *rd = NULL, *wr = NULL;
    if (reader) rd = pipe_end_new(pair, true);
    if (writer) wr = pipe_end_new(pair, false);
    if ((reader && !rd) || (writer && !wr)) {
        if (rd) kobject_release_mem(&rd->obj);
        if (wr) kobject_release_mem(&wr->obj);
        fifo_put(e);
        return FD_ENOMEM;
    }

    struct sockpair_end *wrap = NULL;
    if (reader && writer) {
        wrap = (struct sockpair_end *)kmalloc(sizeof(struct sockpair_end));
        if (!wrap) {
            kobject_release_mem(&rd->obj);
            kobject_release_mem(&wr->obj);
            fifo_put(e);
            return FD_ENOMEM;
        }
        memset(wrap, 0, sizeof *wrap);
        wrap->rd = rd;
        wrap->wr = wr;
        kobject_init(&wrap->obj, KOBJ_SOCKETPAIR,
                     FD_RIGHT_READ | FD_RIGHT_WRITE | FD_RIGHT_DUP, &sockpair_ops);
        wrap->obj.user_bufs = true;
    }

    lock_acquire(LOCK_PIPE, &pipe_lock);
    pair->refs += (reader ? 1 : 0) + (writer ? 1 : 0);
    if (reader) { pair->read_ends++; pair->fifo_rd_opens++; }
    if (writer) { pair->write_ends++; pair->fifo_wr_opens++; }
    lock_release(LOCK_PIPE, &pipe_lock);
    task_wake_chan(&pair->chan);

    if (!nonblock && !rdwr) {
        uint64_t rflags;
        __asm__ volatile("pushfq; pop %0; cli" : "=r"(rflags) :: "memory");
        int werr = 0;
        bool snap_taken = false;
        uint64_t opp_snap = 0;
        for (;;) {
            uint64_t seen = task_chan_epoch();
            if (task_sig_pending()) { werr = FD_EINTR; break; }
            lock_acquire(LOCK_PIPE, &pipe_lock);
            uint64_t opp_opens = reader ? pair->fifo_wr_opens : pair->fifo_rd_opens;
            uint32_t opp_ends = reader ? pair->write_ends : pair->read_ends;
            if (!snap_taken) {
                opp_snap = opp_opens;
                snap_taken = true;
            }
            bool ready = opp_ends > 0 || opp_opens > opp_snap;
            lock_release(LOCK_PIPE, &pipe_lock);
            if (ready) break;
            task_wake_chan(&pair->chan);
            task_wait_epoch(&pair->chan, pit_get_ticks() + 50, seen);
        }
        if (rflags & 0x200) __asm__ volatile("sti" ::: "memory");
        if (werr) {
            if (wrap) kobject_put(&wrap->obj);
            else if (rd) kobject_put(&rd->obj);
            else kobject_put(&wr->obj);
            fifo_put(e);
            return werr;
        }
    }

    int fd;
    if (wrap) {
        fd = fd_alloc(t, &wrap->obj, FD_RIGHT_READ | FD_RIGHT_WRITE | FD_RIGHT_DUP, fflags);
        kobject_put(&wrap->obj);
    } else if (rd) {
        fd = fd_alloc(t, &rd->obj, FD_RIGHT_READ | FD_RIGHT_DUP, fflags);
        kobject_put(&rd->obj);
    } else {
        fd = fd_alloc(t, &wr->obj, FD_RIGHT_WRITE | FD_RIGHT_DUP, fflags);
        kobject_put(&wr->obj);
    }

    fifo_put(e);
    return fd;
}
