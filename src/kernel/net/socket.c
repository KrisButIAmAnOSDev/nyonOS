#include "kernel/net/socket.h"
#include "kernel/net/net.h"
#include "kernel/kprintf/kprintf.h"
#include "kernel/fd/fd.h"
#include "kernel/mm/heap/heap.h"
#include "kernel/lib/string.h"
#include "kernel/multitask/task.h"
#include "kernel/sync/preempt.h"
#include "kernel/sync/sync.h"
#include "kernel/uaccess/uaccess.h"
#include "abi/abi.h"

#include "lwip/udp.h"
#include "lwip/raw.h"
#include "lwip/tcp.h"
#include "lwip/pbuf.h"
#include "lwip/ip4_addr.h"
#include "arch/x86_64/pit/pit.h"

#define NS_EAFNOSUPPORT    (-97)
#define NS_EPROTONOSUPPORT (-93)
#define NS_EDESTADDRREQ    (-89)

#define NS_AF_INET   2
#define NS_SOCK_STREAM 1
#define NS_SOCK_DGRAM 2
#define NS_SOCK_RAW  3
#define NS_IPPROTO_ICMP 1

#define NS_BUF 1600
#define NS_TCP_RXBUF (64 * 1024)
#define NS_EONNREFUSED (-111)
#define NS_ETIMEDOUT_NS (-110)

#define NS_TYPE_UDP  1
#define NS_TYPE_ICMP 2
#define NS_TYPE_TCP  3

struct nsock {
    struct kobject obj;
    int sock_type;
    void *pcb;
    bool bound;
    uint16_t local_port;
    bool connected;
    uint32_t peer_ip;
    uint16_t peer_port;
    bool have;
    uint32_t src_ip;
    uint16_t src_port;
    uint32_t buflen;
    uint8_t buf[NS_BUF];
    char chan;
    uint8_t *rxbuf;
    uint32_t rx_head;
    uint32_t rx_count;
    struct pbuf *rx_pending;
    bool tcp_listen;
    bool tcp_connect_done;
    bool tcp_closed;
    int tcp_err;
    struct nsock *next;
    struct nsock *accept_head;
    struct nsock *accept_tail;
};

static spinlock_t socks_lock = SPINLOCK_INIT;
static uint16_t ephemeral = 0xC000;

static struct nsock *ns_of(struct kobject *o) { return (struct nsock *)o; }

static const struct kobject_ops ns_ops;

static void ns_deliver(struct nsock *ns, uint32_t src_ip, uint16_t src_port,
                       const void *data, uint32_t len) {
    if (ns->have) return;
    if (len > NS_BUF) len = NS_BUF;
    memcpy(ns->buf, data, len);
    ns->buflen = len;
    ns->src_ip = src_ip;
    ns->src_port = src_port;
    __atomic_store_n(&ns->have, true, __ATOMIC_RELEASE);
    task_wake_chan(&ns->chan);
    poll_notify();
}

static void ns_ip_from_word(ip4_addr_t *a, uint32_t w) {
    IP4_ADDR(a, (uint8_t)(w >> 24), (uint8_t)(w >> 16), (uint8_t)(w >> 8), (uint8_t)w);
}

static uint32_t ns_word_from_ip(const ip4_addr_t *a) {
    return __builtin_bswap32(ip4_addr_get_u32(a));
}

static void udp_recv_cb(void *arg, struct udp_pcb *pcb, struct pbuf *p,
                        const ip_addr_t *addr, uint16_t port) {
    (void)pcb;
    struct nsock *ns = (struct nsock *)arg;
    if (!ns || !p) return;
    uint8_t tmp[NS_BUF];
    uint32_t n = p->tot_len < sizeof tmp ? p->tot_len : sizeof tmp;
    pbuf_copy_partial(p, tmp, n, 0);
    uint64_t flags;
    spin_lock_irqsave(&socks_lock, &flags);
    ns_deliver(ns, ns_word_from_ip(ip_2_ip4(addr)), port, tmp, n);
    spin_unlock_irqrestore(&socks_lock, flags);
    pbuf_free(p);
}

static u8_t raw_recv_cb(void *arg, struct raw_pcb *pcb, struct pbuf *p,
                        const ip_addr_t *addr) {
    (void)pcb;
    struct nsock *ns = (struct nsock *)arg;
    if (!ns || !p) return 0;
    uint8_t tmp[NS_BUF];
    uint32_t n = p->tot_len < sizeof tmp ? p->tot_len : sizeof tmp;
    pbuf_copy_partial(p, tmp, n, 0);
    uint64_t flags;
    spin_lock_irqsave(&socks_lock, &flags);
    ns_deliver(ns, ns_word_from_ip(ip_2_ip4(addr)), 0, tmp, n);
    spin_unlock_irqrestore(&socks_lock, flags);
    pbuf_free(p);
    return 0;
}

static uint32_t ns_rx_push_locked(struct nsock *ns, const uint8_t *data, uint32_t len) {
    if (!ns->rxbuf) return 0;
    uint32_t space = NS_TCP_RXBUF - ns->rx_count;
    if (len > space) len = space;
    uint32_t tail = (ns->rx_head + ns->rx_count) % NS_TCP_RXBUF;
    uint32_t first = NS_TCP_RXBUF - tail;
    if (first > len) first = len;
    memcpy(ns->rxbuf + tail, data, first);
    if (len > first) memcpy(ns->rxbuf, data + first, len - first);
    ns->rx_count += len;
    return len;
}

static err_t tcp_connected_cb(void *arg, struct tcp_pcb *pcb, err_t err) {
    (void)pcb;
    struct nsock *ns = (struct nsock *)arg;
    if (!ns) return ERR_OK;
    uint64_t flags;
    spin_lock_irqsave(&socks_lock, &flags);
    ns->tcp_err = err;
    ns->tcp_connect_done = true;
    ns->connected = (err == ERR_OK);
    if (err != ERR_OK) ns->tcp_closed = true;
    spin_unlock_irqrestore(&socks_lock, flags);
    task_wake_chan(&ns->chan);
    poll_notify();
    return ERR_OK;
}

static err_t tcp_recv_cb(void *arg, struct tcp_pcb *pcb, struct pbuf *p, err_t err) {
    struct nsock *ns = (struct nsock *)arg;
    if (!ns) { if (p) pbuf_free(p); return ERR_OK; }
    uint64_t flags;
    spin_lock_irqsave(&socks_lock, &flags);
    if (!p) {
        ns->tcp_closed = true;
        spin_unlock_irqrestore(&socks_lock, flags);
        task_wake_chan(&ns->chan);
        poll_notify();
        return ERR_OK;
    }
    if (err != ERR_OK) {
        spin_unlock_irqrestore(&socks_lock, flags);
        pbuf_free(p);
        return err;
    }
    if (ns->rx_pending) {
        /* Held bytes precede anything new: queue in order, ack 0.
         * The drain in ns_read acks these once copied to the ring. */
        pbuf_cat(ns->rx_pending, p);
        spin_unlock_irqrestore(&socks_lock, flags);
        task_wake_chan(&ns->chan);
        poll_notify();
        return ERR_OK;
    }
    uint32_t total = 0;
    struct pbuf *q = p;
    while (q) {
        uint32_t pushed = ns_rx_push_locked(ns, (const uint8_t *)q->payload, q->len);
        total += pushed;
        if (pushed == q->len) {
            struct pbuf *next = q->next;
            q->next = NULL;
            pbuf_free(q);
            q = next;
            continue;
        }
        if (pushed) {
            /* Partial node: consume the copied prefix in place,
             * keep the remainder for the next drain. */
            q->payload = (uint8_t *)q->payload + pushed;
            q->len -= (u16_t)pushed;
            q->tot_len -= (u16_t)pushed;
            ns->rx_pending = q;
        } else {
            ns->rx_pending = q;
        }
        break;
    }
    spin_unlock_irqrestore(&socks_lock, flags);
    if (total) tcp_recved(pcb, (u16_t)total);
    task_wake_chan(&ns->chan);
    poll_notify();
    return ERR_OK;
}

static err_t tcp_sent_cb(void *arg, struct tcp_pcb *pcb, uint16_t len) {
    struct nsock *ns = (struct nsock *)arg;
    (void)pcb; (void)len;
    if (ns) { task_wake_chan(&ns->chan); poll_notify(); }
    return ERR_OK;
}

static void tcp_err_cb(void *arg, err_t err) {
    struct nsock *ns = (struct nsock *)arg;
    if (!ns) return;
    uint64_t flags;
    spin_lock_irqsave(&socks_lock, &flags);
    ns->tcp_err = err;
    ns->tcp_closed = true;
    ns->connected = false;
    ns->tcp_connect_done = true;
    ns->pcb = NULL;
    spin_unlock_irqrestore(&socks_lock, flags);
    task_wake_chan(&ns->chan);
    poll_notify();
}

static err_t tcp_accept_cb(void *arg, struct tcp_pcb *newpcb, err_t err) {
    struct nsock *listener = (struct nsock *)arg;
    if (!listener || err != ERR_OK) return err;
    struct nsock *ns = (struct nsock *)kmalloc(sizeof(struct nsock));
    if (!ns) return ERR_MEM;
    memset(ns, 0, sizeof(struct nsock));
    kobject_init(&ns->obj, KOBJ_SOCKET,
                 FD_RIGHT_READ | FD_RIGHT_WRITE | FD_RIGHT_DUP, &ns_ops);
    ns->obj.user_bufs = true;
    ns->sock_type = NS_TYPE_TCP;
    ns->pcb = newpcb;
    ns->connected = true;
    ns->tcp_connect_done = true;
    ns->bound = true;
    ns->peer_ip = ns_word_from_ip(&newpcb->remote_ip);
    ns->peer_port = newpcb->remote_port;
    ns->local_port = newpcb->local_port;
    ns->rxbuf = (uint8_t *)kmalloc(NS_TCP_RXBUF);
    tcp_arg(newpcb, ns);
    tcp_recv(newpcb, tcp_recv_cb);
    tcp_sent(newpcb, tcp_sent_cb);
    tcp_err(newpcb, tcp_err_cb);
    uint64_t flags;
    spin_lock_irqsave(&socks_lock, &flags);
    ns->next = NULL;
    if (listener->accept_tail) listener->accept_tail->next = ns;
    else listener->accept_head = ns;
    listener->accept_tail = ns;
    spin_unlock_irqrestore(&socks_lock, flags);
    task_wake_chan(&listener->chan);
    poll_notify();
    return ERR_OK;
}

static int ns_ensure_udp_bound(struct nsock *ns) {
    if (ns->bound && ns->pcb) return 0;
    net_lock_enter();
    struct udp_pcb *pcb = udp_new();
    if (!pcb) { net_lock_leave(); return ABI_ENOMEM; }
    if (!ns->local_port) {
        uint64_t flags;
        spin_lock_irqsave(&socks_lock, &flags);
        ns->local_port = ephemeral++;
        spin_unlock_irqrestore(&socks_lock, flags);
    }
    if (udp_bind(pcb, IP_ANY_TYPE, ns->local_port) != ERR_OK) {
        udp_remove(pcb);
        net_lock_leave();
        return ABI_EINVAL;
    }
    udp_recv(pcb, udp_recv_cb, ns);
    ns->pcb = pcb;
    ns->bound = true;
    net_lock_leave();
    return 0;
}

static int64_t ns_read(struct kobject *o, void *ubuf, uint32_t len, uint64_t off) {
    (void)off;
    struct nsock *ns = ns_of(o);
    if (ns->sock_type == NS_TYPE_TCP) {
        if (!len) return 0;
        uint8_t tmp[NS_BUF];
        for (;;) {
            uint64_t flags;
            spin_lock_irqsave(&socks_lock, &flags);
            uint32_t avail = ns->rx_count;
            bool closed = ns->tcp_closed;
            uint32_t n = avail < len ? avail : len;
            if (n > sizeof tmp) n = sizeof tmp;
            if (n) {
                uint32_t first = NS_TCP_RXBUF - ns->rx_head;
                if (first > n) first = n;
                memcpy(tmp, ns->rxbuf + ns->rx_head, first);
                if (n > first) memcpy(tmp + first, ns->rxbuf, n - first);
                ns->rx_head = (ns->rx_head + n) % NS_TCP_RXBUF;
                ns->rx_count -= n;
            }
            uint32_t acked = 0;
            struct pbuf *pend = ns->rx_pending;
            if (pend) {
                struct pbuf *q = pend;
                while (q) {
                    uint32_t pushed = ns_rx_push_locked(ns,
                        (const uint8_t *)q->payload, q->len);
                    acked += pushed;
                    if (pushed == q->len) {
                        struct pbuf *next = q->next;
                        q->next = NULL;
                        pbuf_free(q);
                        q = next;
                        continue;
                    }
                    if (pushed) {
                        q->payload = (uint8_t *)q->payload + pushed;
                        q->len -= (u16_t)pushed;
                        q->tot_len -= (u16_t)pushed;
                    }
                    ns->rx_pending = q;
                    break;
                }
                if (!q) ns->rx_pending = NULL;
            }
            bool have_data = ns->rx_count > 0;
            spin_unlock_irqrestore(&socks_lock, flags);
            if (acked && ns->pcb) {
                net_lock_enter();
                tcp_recved((struct tcp_pcb *)ns->pcb, (u16_t)acked);
                net_lock_leave();
            }
            if (n) {
                if (!copyout(ubuf, tmp, n)) return FD_EFAULT;
                return (int64_t)n;
            }
            if (closed) return 0;
            if (have_data) continue;
            if (task_sig_pending()) return FD_EINTR;
            task_wait(&ns->chan, 0);
        }
    }
    if (!__atomic_load_n(&ns->have, __ATOMIC_ACQUIRE)) return FD_EAGAIN;
    uint32_t n = ns->buflen;
    if (n > len) n = len;
    if (!copyout(ubuf, ns->buf, n)) return FD_EFAULT;
    __atomic_store_n(&ns->have, false, __ATOMIC_RELEASE);
    return (int64_t)n;
}

static int64_t ns_write(struct kobject *o, const void *ubuf, uint32_t len, uint64_t off) {
    (void)off;
    struct nsock *ns = ns_of(o);
    if (!ns->connected) return NS_EDESTADDRREQ;
    if (ns->sock_type == NS_TYPE_TCP) {
        uint32_t sent = 0;
        while (sent < len) {
            uint32_t chunk = len - sent;
            if (chunk > 4096) chunk = 4096;
            uint8_t kbuf[4096];
            if (!copyin(kbuf, (const uint8_t *)ubuf + sent, chunk)) return sent ? (int64_t)sent : FD_EFAULT;
            net_lock_enter();
            struct tcp_pcb *pcb = (struct tcp_pcb *)ns->pcb;
            if (!pcb || ns->tcp_closed) {
                net_lock_leave();
                return sent ? (int64_t)sent : ABI_EPIPE;
            }
            err_t e = tcp_write(pcb, kbuf, (uint16_t)chunk, TCP_WRITE_FLAG_COPY);
            if (e == ERR_OK) tcp_output(pcb);
            net_lock_leave();
            if (e == ERR_MEM) {
                if (task_sig_pending()) return sent ? (int64_t)sent : FD_EINTR;
                task_wait(&ns->chan, pit_get_ticks() + 50);
                continue;
            }
            if (e != ERR_OK) return sent ? (int64_t)sent : ABI_EPIPE;
            sent += chunk;
        }
        return (int64_t)sent;
    }
    uint8_t kbuf[NS_BUF];
    if (len > sizeof kbuf) return FD_EINVAL;
    if (!copyin(kbuf, ubuf, len)) return FD_EFAULT;
    return net_socket_sendto(o, kbuf, len, ns->peer_ip, ns->peer_port);
}

static int ns_wait_readable(struct kobject *o) {
    struct nsock *ns = ns_of(o);
    if (ns->sock_type == NS_TYPE_TCP) {
        while (!ns->rx_count && !ns->tcp_closed) {
            if (task_sig_pending()) return FD_EINTR;
            task_wait(&ns->chan, 0);
        }
        return 0;
    }
    if (ns->tcp_listen) {
        while (!ns->accept_head) {
            if (task_sig_pending()) return FD_EINTR;
            task_wait(&ns->chan, 0);
        }
        return 0;
    }
    while (!__atomic_load_n(&ns->have, __ATOMIC_ACQUIRE)) {
        if (task_sig_pending()) return FD_EINTR;
        task_wait(&ns->chan, 0);
    }
    return 0;
}

static bool ns_poll(struct kobject *o, uint16_t events, uint16_t *revents) {
    struct nsock *ns = ns_of(o);
    if (ns->sock_type == NS_TYPE_TCP) {
        if (events & ABI_POLLIN) {
            if (ns->rx_count || ns->tcp_closed) *revents |= ABI_POLLIN;
            if (ns->tcp_listen && ns->accept_head) *revents |= ABI_POLLIN;
        }
        if ((events & ABI_POLLOUT) && ns->connected && ns->pcb) {
            net_lock_enter();
            bool writable = tcp_sndbuf((struct tcp_pcb *)ns->pcb) > 0;
            net_lock_leave();
            if (writable) *revents |= ABI_POLLOUT;
        }
        return *revents != 0;
    }
    if ((events & ABI_POLLIN) && __atomic_load_n(&ns->have, __ATOMIC_ACQUIRE))
        *revents |= ABI_POLLIN;
    if (events & ABI_POLLOUT) *revents |= ABI_POLLOUT;
    return *revents != 0;
}

static int ns_close(struct kobject *o) {
    struct nsock *ns = ns_of(o);
    net_lock_enter();
    if (ns->sock_type == NS_TYPE_UDP && ns->pcb) udp_remove((struct udp_pcb *)ns->pcb);
    if (ns->sock_type == NS_TYPE_ICMP && ns->pcb) raw_remove((struct raw_pcb *)ns->pcb);
    if (ns->sock_type == NS_TYPE_TCP && ns->pcb) {
        struct tcp_pcb *pcb = (struct tcp_pcb *)ns->pcb;
        tcp_arg(pcb, NULL);
        tcp_recv(pcb, NULL);
        tcp_sent(pcb, NULL);
        tcp_err(pcb, NULL);
        if (tcp_close(pcb) != ERR_OK) tcp_abort(pcb);
        if (ns->rx_pending) { pbuf_free(ns->rx_pending); ns->rx_pending = NULL; }
        struct nsock *child = ns->accept_head;
        while (child) {
            struct nsock *nx = child->next;
            if (child->pcb) {
                struct tcp_pcb *cp = (struct tcp_pcb *)child->pcb;
                tcp_arg(cp, NULL);
                tcp_recv(cp, NULL);
                tcp_sent(cp, NULL);
                tcp_err(cp, NULL);
                if (tcp_close(cp) != ERR_OK) tcp_abort(cp);
            }
            if (child->rxbuf) kfree(child->rxbuf);
            kfree(child);
            child = nx;
        }
    }
    if (ns->rxbuf) { kfree(ns->rxbuf); ns->rxbuf = NULL; }
    ns->pcb = NULL;
    net_lock_leave();
    return 0;
}

static const struct kobject_ops ns_ops = {
    .read_at = ns_read,
    .write_at = ns_write,
    .wait_readable = ns_wait_readable,
    .poll_ready = ns_poll,
    .close = ns_close,
};

int net_socket_create(int domain, int type, int protocol) {
    if (domain != NS_AF_INET) return NS_EAFNOSUPPORT;
    int st;
    int base_type = type & 0xF;
    if (base_type == NS_SOCK_DGRAM) st = NS_TYPE_UDP;
    else if (base_type == NS_SOCK_STREAM) st = NS_TYPE_TCP;
    else if (base_type == NS_SOCK_RAW && protocol == NS_IPPROTO_ICMP) st = NS_TYPE_ICMP;
    else return NS_EPROTONOSUPPORT;

    struct task *t = task_current();
    if (!t) return ABI_EINVAL;

    struct nsock *ns = (struct nsock *)kmalloc(sizeof(struct nsock));
    if (!ns) return ABI_ENOMEM;
    memset(ns, 0, sizeof(struct nsock));
    kobject_init(&ns->obj, KOBJ_SOCKET,
                 FD_RIGHT_READ | FD_RIGHT_WRITE | FD_RIGHT_DUP, &ns_ops);
    ns->obj.user_bufs = true;
    ns->sock_type = st;

    if (st == NS_TYPE_ICMP) {
        net_lock_enter();
        struct raw_pcb *pcb = raw_new(IP_PROTO_ICMP);
        if (!pcb) { net_lock_leave(); kfree(ns); return ABI_ENOMEM; }
        raw_recv(pcb, raw_recv_cb, ns);
        ns->pcb = pcb;
        ns->bound = true;
        net_lock_leave();
    }
    if (st == NS_TYPE_TCP) {
        ns->rxbuf = (uint8_t *)kmalloc(NS_TCP_RXBUF);
        if (!ns->rxbuf) { kfree(ns); return ABI_ENOMEM; }
    }

    int fd = fd_alloc(t, &ns->obj, FD_RIGHT_READ | FD_RIGHT_WRITE | FD_RIGHT_DUP, 0);
    kobject_put(&ns->obj);
    return fd;
}

int net_socket_bind(struct kobject *o, uint32_t ip, uint16_t port) {
    (void)ip;
    struct nsock *ns = ns_of(o);
    if (ns->sock_type == NS_TYPE_UDP) {
        ns->local_port = port;
        return ns_ensure_udp_bound(ns);
    }
    if (ns->sock_type == NS_TYPE_TCP) {
        if (ns->pcb) return 0;
        net_lock_enter();
        struct tcp_pcb *pcb = tcp_new();
        if (!pcb) { net_lock_leave(); return ABI_ENOMEM; }
        if (tcp_bind(pcb, IP_ANY_TYPE, port) != ERR_OK) {
            tcp_close(pcb);
            net_lock_leave();
            return ABI_EINVAL;
        }
        ns->pcb = pcb;
        ns->local_port = port;
        ns->bound = true;
        net_lock_leave();
        return 0;
    }
    ns->bound = true;
    return 0;
}

int net_socket_connect(struct kobject *o, uint32_t ip, uint16_t port) {
    struct nsock *ns = ns_of(o);
    ns->peer_ip = ip;
    ns->peer_port = port;
    if (ns->sock_type == NS_TYPE_TCP) {
        int br = net_socket_bind(o, 0, ns->local_port);
        if (br) return br;
        struct tcp_pcb *pcb = (struct tcp_pcb *)ns->pcb;
        ip4_addr_t a;
        ns_ip_from_word(&a, ip);
        ns->tcp_connect_done = false;
        ns->tcp_closed = false;
        ns->tcp_err = ERR_OK;
        net_lock_enter();
        tcp_arg(pcb, ns);
        tcp_recv(pcb, tcp_recv_cb);
        tcp_sent(pcb, tcp_sent_cb);
        tcp_err(pcb, tcp_err_cb);
        err_t e = tcp_connect(pcb, (const ip_addr_t *)&a, port, tcp_connected_cb);
        net_lock_leave();
        if (e != ERR_OK) return ABI_EAGAIN;
        uint64_t deadline = pit_get_ticks() + pit_ms_to_ticks(30000);
        while (!ns->tcp_connect_done) {
            if (task_sig_pending()) return FD_EINTR;
            if (pit_get_ticks() >= deadline) {
                net_lock_enter();
                tcp_abort(pcb);
                net_lock_leave();
                ns->pcb = NULL;
                return ABI_ETIMEDOUT;
            }
            task_wait(&ns->chan, deadline);
        }
        if (ns->tcp_err != ERR_OK) return NS_EONNREFUSED;
        ns->connected = true;
        return 0;
    }
    ns->connected = true;
    if (ns->sock_type == NS_TYPE_UDP && !ns->bound) return ns_ensure_udp_bound(ns);
    if (ns->sock_type == NS_TYPE_UDP && ns->pcb) {
        ip4_addr_t a;
        ns_ip_from_word(&a, ip);
        net_lock_enter();
        struct udp_pcb *pcb = (struct udp_pcb *)ns->pcb;
        udp_connect(pcb, (const ip_addr_t *)&a, port);
        if (ip_addr_isany_val(pcb->local_ip)) {
            struct netif *nif = ip_route(&pcb->local_ip, &a);
            const ip4_addr_t *lip = nif ? ip4_netif_get_local_ip(nif) : NULL;
            if (lip) ip4_addr_copy(pcb->local_ip, *lip);
        }
        net_lock_leave();
    }
    return 0;
}

int net_socket_listen(struct kobject *o, int backlog) {
    struct nsock *ns = ns_of(o);
    if (ns->sock_type != NS_TYPE_TCP) return NS_EPROTONOSUPPORT;
    int br = net_socket_bind(o, 0, ns->local_port);
    if (br) return br;
    struct tcp_pcb *pcb = (struct tcp_pcb *)ns->pcb;
    net_lock_enter();
    tcp_arg(pcb, ns);
    struct tcp_pcb *l = tcp_listen_with_backlog(pcb, (uint8_t)(backlog > 0 ? backlog : 1));
    if (l) tcp_accept(l, tcp_accept_cb);
    net_lock_leave();
    if (!l) return ABI_ENOMEM;
    ns->pcb = l;
    ns->tcp_listen = true;
    return 0;
}

int net_socket_accept(struct kobject *o, uint32_t *src_ip, uint16_t *src_port,
                      bool *has_addr, int flags) {
    struct nsock *ns = ns_of(o);
    if (ns->sock_type != NS_TYPE_TCP || !ns->tcp_listen) return ABI_EINVAL;
    for (;;) {
        uint64_t fl;
        spin_lock_irqsave(&socks_lock, &fl);
        struct nsock *child = ns->accept_head;
        if (child) {
            ns->accept_head = child->next;
            if (!ns->accept_head) ns->accept_tail = NULL;
            child->next = NULL;
        }
        spin_unlock_irqrestore(&socks_lock, fl);
        if (child) {
            if (has_addr && *has_addr) {
                if (src_ip) *src_ip = child->peer_ip;
                if (src_port) *src_port = child->peer_port;
            }
            struct task *t = task_current();
            if (!t) return ABI_EINVAL;
            int fd = fd_alloc(t, &child->obj, FD_RIGHT_READ | FD_RIGHT_WRITE | FD_RIGHT_DUP, 0);
            kobject_put(&child->obj);
            return fd;
        }
        if (flags & 0x800) return FD_EAGAIN;
        if (task_sig_pending()) return FD_EINTR;
        task_wait(&ns->chan, 0);
    }
}

int net_socket_sendto(struct kobject *o, const void *data, uint32_t len,
                      uint32_t ip, uint16_t port) {
    struct nsock *ns = ns_of(o);
    if (ns->sock_type == NS_TYPE_TCP) {
        if (!ns->connected || !ns->pcb || ns->tcp_closed) return ABI_EPIPE;
        uint32_t sent = 0;
        while (sent < len) {
            uint32_t chunk = len - sent;
            if (chunk > 4096) chunk = 4096;
            net_lock_enter();
            struct tcp_pcb *pcb = (struct tcp_pcb *)ns->pcb;
            if (!pcb || ns->tcp_closed) {
                net_lock_leave();
                return sent ? (int)sent : ABI_EPIPE;
            }
            err_t e = tcp_write(pcb, (const uint8_t *)data + sent, (uint16_t)chunk, TCP_WRITE_FLAG_COPY);
            if (e == ERR_OK) tcp_output(pcb);
            net_lock_leave();
            if (e == ERR_MEM) {
                if (task_sig_pending()) return sent ? (int)sent : FD_EINTR;
                task_wait(&ns->chan, pit_get_ticks() + 50);
                continue;
            }
            if (e != ERR_OK) return sent ? (int)sent : ABI_EPIPE;
            sent += chunk;
        }
        return (int)sent;
    }
    if (len > NS_BUF) return FD_EINVAL;
    if (!net_route_ready()) return ABI_EAGAIN;

    if (ns->sock_type == NS_TYPE_UDP) {
        int br = ns_ensure_udp_bound(ns);
        if (br) return br;
        if (ip == 0) ip = ns->peer_ip;
        if (port == 0) port = ns->peer_port;
        if (ip == 0 || port == 0) return NS_EDESTADDRREQ;
    }
    net_lock_enter();
    struct pbuf *p = pbuf_alloc(PBUF_TRANSPORT, (uint16_t)len, PBUF_RAM);
    if (!p) { net_lock_leave(); return ABI_ENOMEM; }
    if (pbuf_take(p, data, (uint16_t)len) != ERR_OK) { pbuf_free(p); net_lock_leave(); return ABI_ENOMEM; }

    err_t e;
    if (ns->sock_type == NS_TYPE_ICMP) {
        if (!ns->pcb) { pbuf_free(p); net_lock_leave(); return ABI_EINVAL; }
        ip4_addr_t dst;
        ns_ip_from_word(&dst, ip);
        e = raw_sendto((struct raw_pcb *)ns->pcb, p, (const ip_addr_t *)&dst);
    } else {
        ip4_addr_t dst;
        ns_ip_from_word(&dst, ip);
        e = udp_sendto((struct udp_pcb *)ns->pcb, p, (const ip_addr_t *)&dst, port);
    }
    pbuf_free(p);
    net_lock_leave();
    if (e != ERR_OK) return ABI_EAGAIN;
    return (int)len;
}

int net_socket_sockname(struct kobject *o, uint32_t *ip, uint16_t *port, bool peer) {
    struct nsock *ns = ns_of(o);
    if (peer) {
        if (ns->sock_type == NS_TYPE_TCP && ns->pcb) {
            struct tcp_pcb *pcb = (struct tcp_pcb *)ns->pcb;
            net_lock_enter();
            *ip = ns_word_from_ip(&pcb->remote_ip);
            *port = pcb->remote_port;
            net_lock_leave();
            return 0;
        }
        if (!ns->connected) return -107;
        *ip = ns->peer_ip;
        *port = ns->peer_port;
        return 0;
    }
    if (ns->sock_type == NS_TYPE_TCP && ns->pcb) {
        struct tcp_pcb *pcb = (struct tcp_pcb *)ns->pcb;
        net_lock_enter();
        *ip = ns_word_from_ip(&pcb->local_ip);
        *port = pcb->local_port;
        net_lock_leave();
        return 0;
    }
    if (ns->sock_type == NS_TYPE_UDP && ns->pcb) {
        struct udp_pcb *pcb = (struct udp_pcb *)ns->pcb;
        net_lock_enter();
        *ip = ns_word_from_ip(&pcb->local_ip);
        *port = pcb->local_port;
        net_lock_leave();
        return 0;
    }
    *ip = 0;
    *port = ns->local_port;
    return 0;
}

int net_socket_so_error(struct kobject *o) {
    struct nsock *ns = ns_of(o);
    if (ns->sock_type == NS_TYPE_TCP && ns->tcp_closed && ns->tcp_err != ERR_OK) {
        if (ns->tcp_err == ERR_RST) return 111;
        if (ns->tcp_err == ERR_ABRT) return 103;
        if (ns->tcp_err == ERR_TIMEOUT) return 110;
        return 111;
    }
    return 0;
}

int net_socket_type(struct kobject *o) {
    struct nsock *ns = ns_of(o);
    if (ns->sock_type == NS_TYPE_TCP) return NS_SOCK_STREAM;
    if (ns->sock_type == NS_TYPE_UDP) return NS_SOCK_DGRAM;
    return NS_SOCK_RAW;
}

int net_socket_recvfrom(struct kobject *o, void *buf, uint32_t len,
                        uint32_t *src_ip, uint16_t *src_port, bool *has_addr, int flags) {
    struct nsock *ns = ns_of(o);
    if (!__atomic_load_n(&ns->have, __ATOMIC_ACQUIRE)) {
        if (flags & 0x40) return FD_EAGAIN;
        int r = ns_wait_readable(o);
        if (r) return r;
    }
    uint32_t n = ns->buflen;
    if (n > len) n = len;
    memcpy(buf, ns->buf, n);
    if (has_addr && *has_addr) {
        if (src_ip) *src_ip = ns->src_ip;
        if (src_port) *src_port = ns->src_port;
    }
    __atomic_store_n(&ns->have, false, __ATOMIC_RELEASE);
    return (int)n;
}
