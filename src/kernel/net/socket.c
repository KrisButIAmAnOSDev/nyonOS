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

#define NS_EAFNOSUPPORT    (-97)
#define NS_EPROTONOSUPPORT (-93)
#define NS_EDESTADDRREQ    (-89)

#define NS_AF_INET   2
#define NS_SOCK_DGRAM 2
#define NS_SOCK_RAW  3
#define NS_IPPROTO_ICMP 1

#define NS_MAX 16
#define NS_BUF 1600

#define NS_TYPE_UDP  1
#define NS_TYPE_ICMP 2

struct nsock {
    struct kobject obj;
    int sock_type;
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
};

static struct nsock *socks[NS_MAX];
static spinlock_t socks_lock = SPINLOCK_INIT;
static uint16_t ephemeral = 0xC000;

static struct nsock *ns_of(struct kobject *o) { return (struct nsock *)o; }

static void ns_register(struct nsock *ns) {
    uint64_t flags;
    spin_lock_irqsave(&socks_lock, &flags);
    for (int i = 0; i < NS_MAX; i++)
        if (!socks[i]) { socks[i] = ns; break; }
    spin_unlock_irqrestore(&socks_lock, flags);
}

static void ns_unregister(struct nsock *ns) {
    uint64_t flags;
    spin_lock_irqsave(&socks_lock, &flags);
    for (int i = 0; i < NS_MAX; i++)
        if (socks[i] == ns) { socks[i] = NULL; break; }
    spin_unlock_irqrestore(&socks_lock, flags);
}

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

void net_socket_input_udp(uint16_t dport, uint32_t src_ip, uint16_t src_port,
                          const void *data, uint32_t len) {
    uint64_t flags;
    spin_lock_irqsave(&socks_lock, &flags);
    for (int i = 0; i < NS_MAX; i++) {
        struct nsock *ns = socks[i];
        if (ns && ns->sock_type == NS_TYPE_UDP && ns->bound && ns->local_port == dport)
            ns_deliver(ns, src_ip, src_port, data, len);
    }
    spin_unlock_irqrestore(&socks_lock, flags);
}

void net_socket_input_icmp(uint32_t src_ip, const void *icmp, uint32_t len) {
    uint64_t flags;
    spin_lock_irqsave(&socks_lock, &flags);
    for (int i = 0; i < NS_MAX; i++) {
        struct nsock *ns = socks[i];
        if (ns && ns->sock_type == NS_TYPE_ICMP)
            ns_deliver(ns, src_ip, 0, icmp, len);
    }
    spin_unlock_irqrestore(&socks_lock, flags);
}

static int64_t ns_read(struct kobject *o, void *ubuf, uint32_t len, uint64_t off) {
    (void)off;
    struct nsock *ns = ns_of(o);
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
    struct task *t = task_current();
    uint8_t kbuf[NS_BUF];
    if (len > sizeof kbuf) return FD_EINVAL;
    if (!copyin(kbuf, ubuf, len)) return FD_EFAULT;
    if (t) { (void)t; }
    return net_socket_sendto(o, kbuf, len, ns->peer_ip, ns->peer_port);
}

static int ns_wait_readable(struct kobject *o) {
    struct nsock *ns = ns_of(o);
    while (!__atomic_load_n(&ns->have, __ATOMIC_ACQUIRE)) {
        if (task_sig_pending()) return FD_EINTR;
        task_wait(&ns->chan, 0);
    }
    return 0;
}

static bool ns_poll(struct kobject *o, uint16_t events, uint16_t *revents) {
    struct nsock *ns = ns_of(o);
    if ((events & ABI_POLLIN) && __atomic_load_n(&ns->have, __ATOMIC_ACQUIRE))
        *revents |= ABI_POLLIN;
    if (events & ABI_POLLOUT) *revents |= ABI_POLLOUT;
    return *revents != 0;
}

static int ns_close(struct kobject *o) {
    ns_unregister(ns_of(o));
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
    if (type == NS_SOCK_DGRAM) st = NS_TYPE_UDP;
    else if (type == NS_SOCK_RAW && protocol == NS_IPPROTO_ICMP) st = NS_TYPE_ICMP;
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

    ns_register(ns);
    int fd = fd_alloc(t, &ns->obj, FD_RIGHT_READ | FD_RIGHT_WRITE | FD_RIGHT_DUP, 0);
    kobject_put(&ns->obj);
    return fd;
}

int net_socket_bind(struct kobject *o, uint32_t ip, uint16_t port) {
    (void)ip;
    struct nsock *ns = ns_of(o);
    if (ns->sock_type == NS_TYPE_UDP) {
        if (port == 0) {
            uint64_t flags;
            spin_lock_irqsave(&socks_lock, &flags);
            port = ephemeral++;
            spin_unlock_irqrestore(&socks_lock, flags);
        }
        ns->local_port = port;
        ns->bound = true;
    } else {
        ns->bound = true;
    }
    return 0;
}

int net_socket_connect(struct kobject *o, uint32_t ip, uint16_t port) {
    struct nsock *ns = ns_of(o);
    ns->peer_ip = ip;
    ns->peer_port = port;
    ns->connected = true;
    if (ns->sock_type == NS_TYPE_UDP && !ns->bound) {
        uint64_t flags;
        spin_lock_irqsave(&socks_lock, &flags);
        ns->local_port = ephemeral++;
        spin_unlock_irqrestore(&socks_lock, flags);
        ns->bound = true;
    }
    return 0;
}

int net_socket_sendto(struct kobject *o, const void *data, uint32_t len,
                      uint32_t ip, uint16_t port) {
    struct nsock *ns = ns_of(o);
    if (ns->sock_type == NS_TYPE_ICMP)
        return net_send_icmp(ip, data, len);
    if (ip == 0) { ip = ns->peer_ip; }
    if (port == 0) { port = ns->peer_port; }
    if (ip == 0 || port == 0) return NS_EDESTADDRREQ;
    if (!ns->bound) {
        uint64_t flags;
        spin_lock_irqsave(&socks_lock, &flags);
        ns->local_port = ephemeral++;
        spin_unlock_irqrestore(&socks_lock, flags);
        ns->bound = true;
    }
    return net_send_udp(ip, port, ns->local_port, data, len);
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
