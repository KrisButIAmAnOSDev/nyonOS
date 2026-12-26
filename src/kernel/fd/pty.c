#include "kernel/fd/pty.h"
#include "kernel/fd/fd.h"
#include "kernel/lib/string.h"
#include "kernel/mm/heap/heap.h"
#include "kernel/sync/sync.h"
#include "kernel/sync/preempt.h"
#include "kernel/multitask/task.h"
#include "kernel/uaccess/uaccess.h"
#include "abi/abi.h"

#define PTY_MAX_PAIRS 64
#define PTY_BUF_SIZE 16384
#define PTY_LINE_MAX 4096
#define PTY_MAX_LINES 64

#define PTY_VINTR 0
#define PTY_VQUIT 1
#define PTY_VERASE 2
#define PTY_VKILL 3
#define PTY_VEOF 4
#define PTY_VMIN 6
#define PTY_VSTART 8
#define PTY_VSTOP 9
#define PTY_VSUSP 10
#define PTY_VWERASE 14

#define PTY_ISIG 0000001
#define PTY_ICANON 0000002
#define PTY_ECHO 0000010
#define PTY_ECHOE 0000020
#define PTY_ECHOK 0000040
#define PTY_IEXTEN 0100000

#define PTY_IGNCR 0000200
#define PTY_ICRNL 0000400
#define PTY_INLCR 0000100

#define PTY_OPOST 0000001
#define PTY_ONLCR 0000004

#define PTY_TCGETS 0x5401
#define PTY_TCSETS 0x5402
#define PTY_TCSETSW 0x5403
#define PTY_TCSETSF 0x5404
#define PTY_TIOCGPGRP 0x540F
#define PTY_TIOCSPGRP 0x5410
#define PTY_TIOCGWINSZ 0x5413
#define PTY_TIOCSWINSZ 0x5414
#define PTY_TIOCSCTTY 0x540E
#define PTY_FIONREAD 0x541B
#define PTY_TIOCGPTN 0x80045430
#define PTY_TIOCSPTLCK 0x40045431
#define PTY_TIOCGPTLCK 0x80045431
#define PTY_TIOCPKT 0x540F
#define PTY_IXON 0002000

#define TIOCPKT_DATA 1
#define TIOCPKT_FLUSHREAD 2
#define TIOCPKT_FLUSHWRITE 4
#define TIOCPKT_STOP 8
#define TIOCPKT_START 16
#define TIOCPKT_OUTSTOP 32
#define TIOCPKT_OUTSTART 64
#define TIOCPKT_DOSTOP 128

struct pty_pair {
    uint32_t index;
    uint8_t *m2s;
    uint32_t m2s_head;
    uint32_t m2s_count;
    uint8_t *s2m;
    uint32_t s2m_head;
    uint32_t s2m_count;
    uint8_t *outpend;
    uint32_t outpend_head;
    uint32_t outpend_count;
    bool output_stopped;
    bool packet_mode;
    uint8_t pkt_events;
    char canon[PTY_LINE_MAX];
    uint32_t canon_len;
    uint16_t line_lens[PTY_MAX_LINES];
    uint32_t line_head;
    uint32_t line_count;
    uint32_t line_used;
    struct sys_termios termios;
    struct sys_winsize winsize;
    uint32_t fg_pgrp;
    uint32_t ctty_sid;
    bool master_open;
    uint32_t slave_refs;
    char chan;
};

struct pty_obj {
    struct kobject obj;
    struct pty_pair *pair;
    bool is_master;
};

static struct pty_pair *pty_pairs[PTY_MAX_PAIRS];
static spinlock_t pty_lock = SPINLOCK_INIT;

static uint32_t ring_push(uint8_t *buf, uint32_t head, uint32_t count,
                          const uint8_t *data, uint32_t len) {
    uint32_t space = PTY_BUF_SIZE - count;
    if (len > space) len = space;
    uint32_t tail = (head + count) % PTY_BUF_SIZE;
    uint32_t first = PTY_BUF_SIZE - tail;
    if (first > len) first = len;
    memcpy(buf + tail, data, first);
    if (len > first) memcpy(buf, data + first, len - first);
    return len;
}

static uint32_t ring_pop(uint8_t *buf, uint32_t *head_io, uint32_t *count_io,
                         uint8_t *out, uint32_t len) {
    uint32_t avail = *count_io;
    if (len > avail) len = avail;
    uint32_t head = *head_io;
    uint32_t first = PTY_BUF_SIZE - head;
    if (first > len) first = len;
    memcpy(out, buf + head, first);
    if (len > first) memcpy(out + first, buf, len - first);
    *head_io = (head + len) % PTY_BUF_SIZE;
    *count_io -= len;
    return len;
}

static void pty_default_termios(struct sys_termios *t) {
    t->c_iflag = PTY_ICRNL;
    t->c_oflag = PTY_OPOST | PTY_ONLCR;
    t->c_cflag = 0;
    t->c_lflag = PTY_ISIG | PTY_ICANON | PTY_ECHO | PTY_ECHOE | PTY_ECHOK;
    t->c_line = 0;
    memset(t->c_cc, 0, sizeof t->c_cc);
    t->c_cc[PTY_VINTR] = 3;
    t->c_cc[PTY_VQUIT] = 28;
    t->c_cc[PTY_VERASE] = 127;
    t->c_cc[PTY_VKILL] = 21;
    t->c_cc[PTY_VEOF] = 4;
    t->c_cc[PTY_VSUSP] = 26;
    t->c_cc[PTY_VSTART] = 17;
    t->c_cc[PTY_VSTOP] = 19;
    t->c_cc[PTY_VMIN] = 1;
    t->c_cc[PTY_VWERASE] = 23;
    t->c_ibaud = 0;
    t->c_obaud = 0;
}

static uint32_t pty_out_push_locked(struct pty_pair *p, const uint8_t *data, uint32_t len) {
    if (p->output_stopped) {
        uint32_t n = ring_push(p->outpend, p->outpend_head, p->outpend_count, data, len);
        p->outpend_count += n;
        return n;
    }
    uint32_t n = ring_push(p->s2m, p->s2m_head, p->s2m_count, data, len);
    p->s2m_count += n;
    return n;
}

static void pty_flush_pending_locked(struct pty_pair *p) {
    uint8_t tmp[256];
    while (p->outpend_count && p->s2m_count < PTY_BUF_SIZE) {
        uint32_t want = p->outpend_count < sizeof tmp ? p->outpend_count : (uint32_t)sizeof tmp;
        uint32_t space = PTY_BUF_SIZE - p->s2m_count;
        if (want > space) want = space;
        uint32_t first = PTY_BUF_SIZE - p->outpend_head;
        if (first > want) first = want;
        memcpy(tmp, p->outpend + p->outpend_head, first);
        if (want > first) memcpy(tmp + first, p->outpend, want - first);
        uint32_t m = ring_push(p->s2m, p->s2m_head, p->s2m_count, tmp, want);
        p->s2m_count += m;
        p->outpend_head = (p->outpend_head + m) % PTY_BUF_SIZE;
        p->outpend_count -= m;
        if (m < want) break;
    }
}

static void pty_echo_locked(struct pty_pair *p, const uint8_t *data, uint32_t len) {
    pty_out_push_locked(p, data, len);
}

static void pty_complete_line_locked(struct pty_pair *p) {
    if (p->line_count >= PTY_MAX_LINES) return;
    uint32_t n = ring_push(p->m2s, p->m2s_head, p->m2s_count,
                           (const uint8_t *)p->canon, p->canon_len);
    if (n < p->canon_len) return;
    p->m2s_count += n;
    p->line_lens[(p->line_head + p->line_count) % PTY_MAX_LINES] = (uint16_t)p->canon_len;
    p->line_count++;
    if (p->line_count == 1 && p->line_used == 0) p->line_used = p->canon_len;
    p->canon_len = 0;
}

static void pty_input_byte_locked(struct pty_pair *p, uint8_t c) {
    struct sys_termios *t = &p->termios;
    if (t->c_iflag & PTY_IXON) {
        if (c == t->c_cc[PTY_VSTOP]) {
            if (!p->output_stopped) {
                p->output_stopped = true;
                if (p->packet_mode) p->pkt_events |= TIOCPKT_OUTSTOP;
            }
            return;
        }
        if (c == t->c_cc[PTY_VSTART]) {
            if (p->output_stopped) {
                p->output_stopped = false;
                if (p->packet_mode) p->pkt_events |= TIOCPKT_OUTSTART;
                pty_flush_pending_locked(p);
            }
            return;
        }
    }
    if (t->c_iflag & PTY_IGNCR) {
        if (c == '\r') return;
    } else if (t->c_iflag & PTY_ICRNL) {
        if (c == '\r') c = '\n';
    } else if (t->c_iflag & PTY_INLCR) {
        if (c == '\n') c = '\r';
    }

    if (t->c_lflag & PTY_ISIG) {
        int sig = 0;
        if (c == t->c_cc[PTY_VINTR]) sig = ABI_SIGINT;
        else if (c == t->c_cc[PTY_VQUIT]) sig = ABI_SIGQUIT;
        else if (c == t->c_cc[PTY_VSUSP]) sig = ABI_SIGTSTP;
        if (sig) {
            p->canon_len = 0;
            if (p->fg_pgrp) task_kill_pgrp(p->fg_pgrp, sig);
            if (t->c_lflag & PTY_ECHO) {
                const char *mark = (sig == ABI_SIGINT) ? "^C" :
                                   (sig == ABI_SIGQUIT) ? "^\\" : "^Z";
                pty_echo_locked(p, (const uint8_t *)mark, 2);
                if (t->c_lflag & PTY_ICANON)
                    pty_echo_locked(p, (const uint8_t *)"\n", 1);
            }
            return;
        }
    }

    if (!(t->c_lflag & PTY_ICANON)) {
        uint32_t before = p->m2s_count;
        p->m2s_count += ring_push(p->m2s, p->m2s_head, p->m2s_count, &c, 1);
        (void)before;
        if (t->c_lflag & PTY_ECHO) pty_echo_locked(p, &c, 1);
        return;
    }

    if (c == t->c_cc[PTY_VEOF]) {
        pty_complete_line_locked(p);
        return;
    }
    if (c == '\n' || c == '\r') {
        if (p->canon_len < PTY_LINE_MAX) p->canon[p->canon_len++] = c;
        if (t->c_lflag & PTY_ECHO) pty_echo_locked(p, &c, 1);
        pty_complete_line_locked(p);
        return;
    }
    if (c == t->c_cc[PTY_VERASE] || c == 8) {
        if (p->canon_len) {
            p->canon_len--;
            if ((t->c_lflag & PTY_ECHO) && (t->c_lflag & PTY_ECHOE)) {
                const uint8_t bs[3] = {8, ' ', 8};
                pty_echo_locked(p, bs, 3);
            }
        }
        return;
    }
    if (c == t->c_cc[PTY_VKILL]) {
        uint32_t saved = p->canon_len;
        p->canon_len = 0;
        if ((t->c_lflag & PTY_ECHO) && (t->c_lflag & PTY_ECHOK) && saved) {
            pty_echo_locked(p, (const uint8_t *)"^U\n", 3);
        }
        return;
    }
    if (p->canon_len < PTY_LINE_MAX) {
        p->canon[p->canon_len++] = c;
        if (t->c_lflag & PTY_ECHO) pty_echo_locked(p, &c, 1);
    }
}

static bool pty_pair_dead_locked(struct pty_pair *p) {
    return !p->master_open && p->slave_refs == 0;
}

static void pty_maybe_free_locked(struct pty_pair *p) {
    if (!pty_pair_dead_locked(p)) return;
    pty_pairs[p->index] = NULL;
    uint8_t *m2s = p->m2s;
    uint8_t *s2m = p->s2m;
    uint8_t *outpend = p->outpend;
    kfree(p);
    kfree(m2s);
    kfree(s2m);
    kfree(outpend);
}

static int pty_alloc_pair(struct pty_pair **out) {
    spin_lock(&pty_lock);
    struct pty_pair *p = NULL;
    for (uint32_t i = 0; i < PTY_MAX_PAIRS; i++) {
        if (!pty_pairs[i]) {
            p = (struct pty_pair *)kmalloc(sizeof(struct pty_pair));
            if (p) {
                memset(p, 0, sizeof *p);
                p->index = i;
                pty_pairs[i] = p;
            }
            break;
        }
    }
    spin_unlock(&pty_lock);
    if (!p) return FD_ENOSPC;
    p->m2s = (uint8_t *)kmalloc(PTY_BUF_SIZE);
    p->s2m = (uint8_t *)kmalloc(PTY_BUF_SIZE);
    p->outpend = (uint8_t *)kmalloc(PTY_BUF_SIZE);
    if (!p->m2s || !p->s2m || !p->outpend) {
        if (p->m2s) kfree(p->m2s);
        if (p->s2m) kfree(p->s2m);
        if (p->outpend) kfree(p->outpend);
        spin_lock(&pty_lock);
        pty_pairs[p->index] = NULL;
        spin_unlock(&pty_lock);
        kfree(p);
        return FD_ENOMEM;
    }
    pty_default_termios(&p->termios);
    p->winsize.ws_row = 24;
    p->winsize.ws_col = 80;
    p->master_open = true;
    *out = p;
    return 0;
}

static int pty_make_obj(struct task *t, struct pty_pair *p, bool is_master, int *fd_out) {
    struct pty_obj *po = (struct pty_obj *)kmalloc(sizeof(struct pty_obj));
    if (!po) return FD_ENOMEM;
    memset(po, 0, sizeof *po);
    po->pair = p;
    po->is_master = is_master;
    extern const struct kobject_ops pty_master_ops;
    extern const struct kobject_ops pty_slave_ops;
    kobject_init(&po->obj, is_master ? KOBJ_PTY_MASTER : KOBJ_PTY_SLAVE,
                 FD_RIGHT_READ | FD_RIGHT_WRITE | FD_RIGHT_DUP,
                 is_master ? &pty_master_ops : &pty_slave_ops);
    po->obj.user_bufs = true;
    int fd = fd_alloc(t, &po->obj, FD_RIGHT_READ | FD_RIGHT_WRITE | FD_RIGHT_DUP, 0);
    kobject_put(&po->obj);
    return fd;
}

int pty_open_master(struct task *t, int *fd_out) {
    struct pty_pair *p = NULL;
    int r = pty_alloc_pair(&p);
    if (r) return r;
    int fd = pty_make_obj(t, p, true, fd_out);
    if (fd < 0) {
        spin_lock(&pty_lock);
        p->master_open = false;
        pty_maybe_free_locked(p);
        spin_unlock(&pty_lock);
        return fd;
    }
    *fd_out = fd;
    return 0;
}

int pty_open_slave(struct task *t, uint32_t index, int *fd_out) {
    if (index >= PTY_MAX_PAIRS) return FD_ENODEV;
    spin_lock(&pty_lock);
    struct pty_pair *p = pty_pairs[index];
    if (p) p->slave_refs++;
    spin_unlock(&pty_lock);
    if (!p) return FD_ENODEV;
    int fd = pty_make_obj(t, p, false, fd_out);
    if (fd < 0) {
        spin_lock(&pty_lock);
        p->slave_refs--;
        pty_maybe_free_locked(p);
        spin_unlock(&pty_lock);
        return fd;
    }
    *fd_out = fd;
    return 0;
}

bool pty_index_used(uint32_t index) {
    if (index >= PTY_MAX_PAIRS) return false;
    spin_lock(&pty_lock);
    bool used = pty_pairs[index] != NULL;
    spin_unlock(&pty_lock);
    return used;
}

bool pty_index_at(uint32_t ordinal, uint32_t *index_out) {
    spin_lock(&pty_lock);
    uint32_t seen = 0;
    for (uint32_t i = 0; i < PTY_MAX_PAIRS; i++) {
        if (!pty_pairs[i]) continue;
        if (seen == ordinal) {
            *index_out = i;
            spin_unlock(&pty_lock);
            return true;
        }
        seen++;
    }
    spin_unlock(&pty_lock);
    return false;
}

int pty_fd_index(struct kobject *o) {
    if (!o || (o->type != KOBJ_PTY_MASTER && o->type != KOBJ_PTY_SLAVE)) return -1;
    struct pty_obj *po = (struct pty_obj *)o;
    return (int)po->pair->index;
}

static int64_t pty_master_read(struct kobject *o, void *ubuf, uint32_t len, uint64_t off) {
    (void)off;
    struct pty_obj *po = (struct pty_obj *)o;
    struct pty_pair *p = po->pair;
    uint8_t tmp[2048];
    spin_lock(&pty_lock);
    if (p->packet_mode) {
        uint32_t events = p->pkt_events;
        bool slave_gone0 = p->slave_refs == 0;
        if (!p->s2m_count && !events) {
            spin_unlock(&pty_lock);
            return slave_gone0 ? 0 : FD_EAGAIN;
        }
        uint32_t chunk = len < sizeof tmp ? len : (uint32_t)sizeof tmp;
        uint32_t n = 0;
        tmp[0] = (uint8_t)((p->s2m_count ? TIOCPKT_DATA : 0) | events);
        if (chunk > 1)
            n = ring_pop(p->s2m, &p->s2m_head, &p->s2m_count, tmp + 1, chunk - 1);
        p->pkt_events = 0;
        spin_unlock(&pty_lock);
        uint32_t total = 1 + n;
        if (!copyout(ubuf, tmp, total)) return FD_EFAULT;
        return (int64_t)total;
    }
    uint32_t chunk = len < sizeof tmp ? len : (uint32_t)sizeof tmp;
    uint32_t n = ring_pop(p->s2m, &p->s2m_head, &p->s2m_count, tmp, chunk);
    bool slave_gone = p->slave_refs == 0;
    spin_unlock(&pty_lock);
    if (n) {
        if (!copyout(ubuf, tmp, n)) return FD_EFAULT;
        return (int64_t)n;
    }
    return slave_gone ? 0 : FD_EAGAIN;
}

static int64_t pty_master_write(struct kobject *o, const void *ubuf, uint32_t len, uint64_t off) {
    (void)off;
    struct pty_obj *po = (struct pty_obj *)o;
    struct pty_pair *p = po->pair;
    spin_lock(&pty_lock);
    bool slave_open = p->slave_refs > 0;
    spin_unlock(&pty_lock);
    if (!slave_open) return FD_EIO;
    uint32_t done = 0;
    while (done < len) {
        uint8_t chunkbuf[1024];
        uint32_t chunk = len - done < sizeof chunkbuf ? len - done : (uint32_t)sizeof chunkbuf;
        if (!copyin(chunkbuf, (const uint8_t *)ubuf + done, chunk))
            return done ? (int64_t)done : FD_EFAULT;
        spin_lock(&pty_lock);
        for (uint32_t i = 0; i < chunk; i++) pty_input_byte_locked(p, chunkbuf[i]);
        spin_unlock(&pty_lock);
        done += chunk;
        spin_lock(&pty_lock);
        bool full = p->m2s_count >= PTY_BUF_SIZE;
        spin_unlock(&pty_lock);
        if (full) break;
    }
    task_wake_chan(&p->chan);
    poll_notify();
    return (int64_t)done;
}

static int64_t pty_slave_read(struct kobject *o, void *ubuf, uint32_t len, uint64_t off) {
    (void)off;
    struct pty_obj *po = (struct pty_obj *)o;
    struct pty_pair *p = po->pair;
    spin_lock(&pty_lock);
    bool canon = (p->termios.c_lflag & PTY_ICANON) != 0;
    if (canon) {
        if (!p->line_count) {
            bool gone = !p->master_open;
            spin_unlock(&pty_lock);
            return gone ? 0 : FD_EAGAIN;
        }
        uint32_t avail = p->line_used;
        if (avail == 0) {
            p->line_head = (p->line_head + 1) % PTY_MAX_LINES;
            p->line_count--;
            if (p->line_count) p->line_used = p->line_lens[p->line_head];
            spin_unlock(&pty_lock);
            return 0;
        }
        uint8_t tmp[2048];
        uint32_t want = avail < len ? avail : len;
        if (want > sizeof tmp) want = sizeof tmp;
        uint32_t n = ring_pop(p->m2s, &p->m2s_head, &p->m2s_count, tmp, want);
        p->line_used -= n;
        if (p->line_used == 0) {
            p->line_head = (p->line_head + 1) % PTY_MAX_LINES;
            p->line_count--;
            if (p->line_count) p->line_used = p->line_lens[p->line_head];
        }
        spin_unlock(&pty_lock);
        if (n && !copyout(ubuf, tmp, n)) return FD_EFAULT;
        return (int64_t)n;
    }
    uint8_t tmp[2048];
    uint32_t chunk = len < sizeof tmp ? len : (uint32_t)sizeof tmp;
    uint32_t n = ring_pop(p->m2s, &p->m2s_head, &p->m2s_count, tmp, chunk);
    bool gone = !p->master_open;
    spin_unlock(&pty_lock);
    if (n) {
        if (!copyout(ubuf, tmp, n)) return FD_EFAULT;
        return (int64_t)n;
    }
    return gone ? 0 : FD_EAGAIN;
}

static int64_t pty_slave_write(struct kobject *o, const void *ubuf, uint32_t len, uint64_t off) {
    (void)off;
    struct pty_obj *po = (struct pty_obj *)o;
    struct pty_pair *p = po->pair;
    spin_lock(&pty_lock);
    bool master_open = p->master_open;
    bool onlcr = (p->termios.c_oflag & PTY_OPOST) && (p->termios.c_oflag & PTY_ONLCR);
    spin_unlock(&pty_lock);
    if (!master_open) return FD_EIO;
    uint32_t done = 0;
    while (done < len) {
        uint8_t chunkbuf[1024];
        uint32_t chunk = len - done < sizeof chunkbuf ? len - done : (uint32_t)sizeof chunkbuf;
        if (!copyin(chunkbuf, (const uint8_t *)ubuf + done, chunk))
            return done ? (int64_t)done : FD_EFAULT;
        spin_lock(&pty_lock);
        bool full = false;
        for (uint32_t i = 0; i < chunk; i++) {
            uint8_t c = chunkbuf[i];
            if (onlcr && c == '\n') {
                if (!pty_out_push_locked(p, (const uint8_t *)"\r", 1)) { full = true; break; }
            }
            if (!pty_out_push_locked(p, &c, 1)) { full = true; break; }
            done++;
        }
        spin_unlock(&pty_lock);
        if (full) break;
    }
    task_wake_chan(&p->chan);
    poll_notify();
    return (int64_t)done;
}

static int pty_wait_master(struct kobject *o) {
    struct pty_obj *po = (struct pty_obj *)o;
    struct pty_pair *p = po->pair;
    for (;;) {
        spin_lock(&pty_lock);
        bool ready = p->s2m_count > 0 || p->slave_refs == 0 || (p->packet_mode && p->pkt_events);
        spin_unlock(&pty_lock);
        if (ready) return 0;
        if (task_sig_pending()) return FD_EINTR;
        task_wait(&p->chan, 0);
    }
}

static int pty_wait_slave(struct kobject *o) {
    struct pty_obj *po = (struct pty_obj *)o;
    struct pty_pair *p = po->pair;
    for (;;) {
        spin_lock(&pty_lock);
        bool canon = (p->termios.c_lflag & PTY_ICANON) != 0;
        bool ready;
        if (canon) ready = p->line_count > 0 || !p->master_open;
        else ready = p->m2s_count > 0 || !p->master_open;
        spin_unlock(&pty_lock);
        if (ready) return 0;
        if (task_sig_pending()) return FD_EINTR;
        task_wait(&p->chan, 0);
    }
}

static bool pty_poll_master(struct kobject *o, uint16_t events, uint16_t *revents) {
    struct pty_obj *po = (struct pty_obj *)o;
    struct pty_pair *p = po->pair;
    spin_lock(&pty_lock);
    if ((events & ABI_POLLIN) && (p->s2m_count || !p->slave_refs || (p->packet_mode && p->pkt_events))) *revents |= ABI_POLLIN;
    if ((events & ABI_POLLOUT) && p->slave_refs) *revents |= ABI_POLLOUT;
    spin_unlock(&pty_lock);
    return *revents != 0;
}

static bool pty_poll_slave(struct kobject *o, uint16_t events, uint16_t *revents) {
    struct pty_obj *po = (struct pty_obj *)o;
    struct pty_pair *p = po->pair;
    spin_lock(&pty_lock);
    bool canon = (p->termios.c_lflag & PTY_ICANON) != 0;
    bool readable = canon ? (p->line_count > 0) : (p->m2s_count > 0);
    if ((events & ABI_POLLIN) && (readable || !p->master_open)) *revents |= ABI_POLLIN;
    if ((events & ABI_POLLOUT) && p->master_open) *revents |= ABI_POLLOUT;
    spin_unlock(&pty_lock);
    return *revents != 0;
}

static int pty_master_ioctl(struct kobject *o, unsigned req, uint64_t arg, struct task *t) {
    (void)t;
    struct pty_obj *po = (struct pty_obj *)o;
    struct pty_pair *p = po->pair;
    switch (req) {
        case PTY_TIOCPKT: {
            int mode = 0;
            if (arg && !copyin(&mode, (void *)(uintptr_t)arg, sizeof mode)) return FD_EFAULT;
            spin_lock(&pty_lock);
            p->packet_mode = mode != 0;
            if (!mode) p->pkt_events = 0;
            spin_unlock(&pty_lock);
            if (arg && !copyout((void *)(uintptr_t)arg, &mode, sizeof mode)) return FD_EFAULT;
            return 0;
        }
        case PTY_TIOCGPTN: {
            if (!arg) return FD_EFAULT;
            unsigned int idx = p->index;
            return copyout((void *)(uintptr_t)arg, &idx, sizeof idx) ? 0 : FD_EFAULT;
        }
        case PTY_TIOCSPTLCK:
            return 0;
        case PTY_TIOCGPTLCK: {
            if (!arg) return FD_EFAULT;
            int locked = 0;
            return copyout((void *)(uintptr_t)arg, &locked, sizeof locked) ? 0 : FD_EFAULT;
        }
        case PTY_TIOCSWINSZ: {
            struct sys_winsize ws;
            if (!copyin(&ws, (void *)(uintptr_t)arg, sizeof ws)) return FD_EFAULT;
            spin_lock(&pty_lock);
            p->winsize = ws;
            uint32_t fg = p->fg_pgrp;
            spin_unlock(&pty_lock);
            if (fg) task_kill_pgrp(fg, ABI_SIGWINCH);
            return 0;
        }
        case PTY_TIOCGWINSZ: {
            spin_lock(&pty_lock);
            struct sys_winsize ws = p->winsize;
            spin_unlock(&pty_lock);
            return copyout((void *)(uintptr_t)arg, &ws, sizeof ws) ? 0 : FD_EFAULT;
        }
        case PTY_TCGETS: {
            spin_lock(&pty_lock);
            struct sys_termios ts = p->termios;
            spin_unlock(&pty_lock);
            return copyout((void *)(uintptr_t)arg, &ts, sizeof ts) ? 0 : FD_EFAULT;
        }
        case PTY_TCSETS:
        case PTY_TCSETSW:
        case PTY_TCSETSF: {
            struct sys_termios ts;
            if (!copyin(&ts, (void *)(uintptr_t)arg, sizeof ts)) return FD_EFAULT;
            spin_lock(&pty_lock);
            p->termios = ts;
            if (req == PTY_TCSETSF) {
                p->canon_len = 0;
                p->m2s_head = 0;
                p->m2s_count = 0;
                p->line_head = 0;
                p->line_count = 0;
                p->line_used = 0;
                if (p->packet_mode) p->pkt_events |= TIOCPKT_FLUSHREAD | TIOCPKT_FLUSHWRITE;
            }
            spin_unlock(&pty_lock);
            if (req == PTY_TCSETSF) {
                task_wake_chan(&p->chan);
                poll_notify();
            }
            return 0;
        }
        case PTY_FIONREAD: {
            spin_lock(&pty_lock);
            int n = (int)p->s2m_count;
            spin_unlock(&pty_lock);
            return copyout((void *)(uintptr_t)arg, &n, sizeof n) ? 0 : FD_EFAULT;
        }
        default:
            return FD_EINVAL;
    }
}

static int pty_slave_ioctl(struct kobject *o, unsigned req, uint64_t arg, struct task *t) {
    struct pty_obj *po = (struct pty_obj *)o;
    struct pty_pair *p = po->pair;
    switch (req) {
        case PTY_TCGETS:
        case PTY_TCSETS:
        case PTY_TCSETSW:
        case PTY_TCSETSF:
            return pty_master_ioctl(o, req, arg, t);
        case PTY_TIOCGWINSZ:
        case PTY_TIOCSWINSZ:
            return pty_master_ioctl(o, req, arg, t);
        case PTY_TIOCSCTTY: {
            spin_lock(&pty_lock);
            p->ctty_sid = t ? t->sid : 0;
            if (t) p->fg_pgrp = t->pgid;
            spin_unlock(&pty_lock);
            return 0;
        }
        case PTY_TIOCSPGRP: {
            int pgid = 0;
            if (arg && !copyin(&pgid, (void *)(uintptr_t)arg, sizeof pgid)) return FD_EFAULT;
            spin_lock(&pty_lock);
            p->fg_pgrp = (uint32_t)pgid;
            spin_unlock(&pty_lock);
            return 0;
        }
        case PTY_TIOCGPGRP: {
            spin_lock(&pty_lock);
            int pgid = (int)p->fg_pgrp;
            spin_unlock(&pty_lock);
            return copyout((void *)(uintptr_t)arg, &pgid, sizeof pgid) ? 0 : FD_EFAULT;
        }
        case PTY_FIONREAD: {
            spin_lock(&pty_lock);
            int n;
            if (p->termios.c_lflag & PTY_ICANON) n = (int)p->line_used;
            else n = (int)p->m2s_count;
            spin_unlock(&pty_lock);
            return copyout((void *)(uintptr_t)arg, &n, sizeof n) ? 0 : FD_EFAULT;
        }
        default:
            return FD_EINVAL;
    }
}

static int pty_close_common(struct kobject *o, bool is_master) {
    struct pty_obj *po = (struct pty_obj *)o;
    struct pty_pair *p = po->pair;
    spin_lock(&pty_lock);
    if (is_master) p->master_open = false;
    else if (p->slave_refs) p->slave_refs--;
    bool dead = pty_pair_dead_locked(p);
    spin_unlock(&pty_lock);
    task_wake_chan(&p->chan);
    poll_notify();
    if (dead) {
        spin_lock(&pty_lock);
        pty_maybe_free_locked(p);
        spin_unlock(&pty_lock);
    }
    return 0;
}

static int pty_master_close(struct kobject *o) { return pty_close_common(o, true); }
static int pty_slave_close(struct kobject *o) { return pty_close_common(o, false); }

const struct kobject_ops pty_master_ops = {
    .read_at = pty_master_read,
    .write_at = pty_master_write,
    .wait_readable = pty_wait_master,
    .poll_ready = pty_poll_master,
    .ioctl = pty_master_ioctl,
    .close = pty_master_close,
};

const struct kobject_ops pty_slave_ops = {
    .read_at = pty_slave_read,
    .write_at = pty_slave_write,
    .wait_readable = pty_wait_slave,
    .poll_ready = pty_poll_slave,
    .ioctl = pty_slave_ioctl,
    .close = pty_slave_close,
};
