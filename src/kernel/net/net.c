#include "kernel/net/net.h"
#include "kernel/kprintf/kprintf.h"
#include "kernel/lib/string.h"
#include "drivers/net/rtl8139.h"
#include "abi/abi.h"
#include "arch/x86_64/pit/pit.h"
#include "kernel/multitask/task.h"
#include "kernel/crypto/crypto.h"
#include "kernel/sync/sync.h"

#include "lwip/init.h"
#include "lwip/netif.h"
#include "netif/ethernet.h"
#include "lwip/etharp.h"
#include "lwip/dhcp.h"
#include "lwip/dns.h"
#include "lwip/udp.h"
#include "lwip/raw.h"
#include "lwip/ip4_addr.h"
#include "lwip/ip4.h"
#include "lwip/pbuf.h"
#include "lwip/sys.h"
#include "lwip/timeouts.h"

static struct netif nyon_netif;
static bool lwip_started;
static char dns_chan;
static struct raw_pcb *icmp_pcb;
static spinlock_t lwip_lock = SPINLOCK_INIT;
static spinlock_t rxq_lock = SPINLOCK_INIT;

#define NET_RXQ_SLOTS 16
#define NET_RXQ_SIZE 1600
static uint8_t rxq[NET_RXQ_SLOTS][NET_RXQ_SIZE];
static uint16_t rxq_len[NET_RXQ_SLOTS];
static uint32_t rxq_head;
static uint32_t rxq_tail;
static uint32_t rxq_count;

void net_lock_enter(void) { spin_lock(&lwip_lock); }
void net_lock_leave(void) { spin_unlock(&lwip_lock); }

uint64_t lwip_port_rand64(void) { return crypto_random_u64(); }

uint32_t sys_now(void) { return (uint32_t)pit_ticks_to_ms(pit_get_ticks()); }

uint16_t net_checksum(const void *data, uint32_t len) {
    const uint8_t *p = (const uint8_t *)data;
    uint32_t sum = 0;
    while (len >= 2) {
        sum += (uint32_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
        p += 2; len -= 2;
    }
    if (len) sum += (uint16_t)((uint16_t)p[0] << 8);
    while (sum >> 16) sum = (sum & 0xFFFF) + (sum >> 16);
    return (uint16_t)~sum;
}

uint16_t net_checksum_pseudo(uint32_t src, uint32_t dst, uint8_t proto,
                             const void *data, uint32_t len) {
    uint8_t pseudo[12];
    pseudo[0] = (uint8_t)(src >> 24); pseudo[1] = (uint8_t)(src >> 16);
    pseudo[2] = (uint8_t)(src >> 8); pseudo[3] = (uint8_t)src;
    pseudo[4] = (uint8_t)(dst >> 24); pseudo[5] = (uint8_t)(dst >> 16);
    pseudo[6] = (uint8_t)(dst >> 8); pseudo[7] = (uint8_t)dst;
    pseudo[8] = 0;
    pseudo[9] = proto;
    pseudo[10] = (uint8_t)(len >> 8);
    pseudo[11] = (uint8_t)len;

    const uint8_t *p = (const uint8_t *)data;
    uint32_t sum = 0;
    for (int i = 0; i < 12; i += 2)
        sum += (uint32_t)(((uint16_t)pseudo[i] << 8) | (uint16_t)pseudo[i + 1]);
    while (len >= 2) {
        sum += (uint32_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
        p += 2; len -= 2;
    }
    if (len) sum += (uint16_t)((uint16_t)p[0] << 8);
    while (sum >> 16) sum = (sum & 0xFFFF) + (sum >> 16);
    return (uint16_t)~sum;
}

static void ip_from_word(ip4_addr_t *a, uint32_t w) {
    IP4_ADDR(a, (uint8_t)(w >> 24), (uint8_t)(w >> 16), (uint8_t)(w >> 8), (uint8_t)w);
}

static err_t nyon_linkoutput(struct netif *netif, struct pbuf *p) {
    (void)netif;
    if (!p || p->tot_len > 1600) return ERR_BUF;
    uint8_t frame[1600];
    pbuf_copy_partial(p, frame, p->tot_len, 0);
    return rtl8139_send(frame, p->tot_len) ? ERR_OK : ERR_IF;
}

static void nyon_status_cb(struct netif *netif) {
    if (!netif_is_up(netif)) return;
    const ip4_addr_t *ip = netif_ip4_addr(netif);
    if (ip4_addr_isany(ip)) return;
    static uint32_t last = 0;
    uint32_t cur = ip4_addr_get_u32(ip);
    if (cur == last) return;
    last = cur;
    const struct dhcp *d = netif_dhcp_data(netif);
    const ip4_addr_t *dns = dns_getserver(0);
    if (d && d->server_ip_addr.addr) {
        kprintf(PRINT_SERIAL, "DHCP: bound ip=%u.%u.%u.%u mask=%u.%u.%u.%u gw=%u.%u.%u.%u dns=%u.%u.%u.%u\n",
                ip4_addr1(ip), ip4_addr2(ip), ip4_addr3(ip), ip4_addr4(ip),
                ip4_addr1(netif_ip4_netmask(netif)), ip4_addr2(netif_ip4_netmask(netif)),
                ip4_addr3(netif_ip4_netmask(netif)), ip4_addr4(netif_ip4_netmask(netif)),
                ip4_addr1(netif_ip4_gw(netif)), ip4_addr2(netif_ip4_gw(netif)),
                ip4_addr3(netif_ip4_gw(netif)), ip4_addr4(netif_ip4_gw(netif)),
                ip4_addr1(dns), ip4_addr2(dns),
                ip4_addr3(dns), ip4_addr4(dns));
    } else {
        kprintf(PRINT_SERIAL, "NET: ip=%u.%u.%u.%u\n",
                ip4_addr1(ip), ip4_addr2(ip), ip4_addr3(ip), ip4_addr4(ip));
    }
}

static err_t nyon_init(struct netif *netif) {
    netif->name[0] = 'n';
    netif->name[1] = 'y';
    netif->hwaddr_len = 6;
    memcpy(netif->hwaddr, rtl8139_mac(), 6);
    netif->mtu = 1500;
    netif->flags = NETIF_FLAG_BROADCAST | NETIF_FLAG_ETHARP | NETIF_FLAG_LINK_UP;
    netif->output = etharp_output;
    netif->linkoutput = nyon_linkoutput;
    netif->status_callback = nyon_status_cb;
    return ERR_OK;
}

void net_init(void) {
    if (lwip_started) return;
    lwip_started = true;
    lwip_init();
    ip4_addr_t zero, zero2, zero3;
    IP4_ADDR(&zero, 0, 0, 0, 0);
    IP4_ADDR(&zero2, 0, 0, 0, 0);
    IP4_ADDR(&zero3, 0, 0, 0, 0);
    if (!rtl8139_ready()) {
        kprintf(PRINT_SERIAL, "NET: no NIC, loopback only\n");
        return;
    }
    netif_add(&nyon_netif, &zero, &zero2, &zero3, NULL, nyon_init, ethernet_input);
    netif_set_default(&nyon_netif);
    netif_set_up(&nyon_netif);
    kprintf(PRINT_SERIAL, "NET: DHCP starting\n");
    net_lock_enter();
    dhcp_start(&nyon_netif);
    net_lock_leave();
}

void net_rx(const void *data, uint32_t len) {
    if (!data || len < 14 || len > NET_RXQ_SIZE || !lwip_started) return;
    const uint8_t *frame = (const uint8_t *)data;
    static const uint8_t bc_mac[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
    if (memcmp(frame, bc_mac, 6) && memcmp(frame, rtl8139_mac(), 6)) return;
    uint64_t flags;
    spin_lock_irqsave(&rxq_lock, &flags);
    if (rxq_count < NET_RXQ_SLOTS) {
        memcpy(rxq[rxq_tail], frame, len);
        rxq_len[rxq_tail] = (uint16_t)len;
        rxq_tail = (rxq_tail + 1) % NET_RXQ_SLOTS;
        rxq_count++;
    }
    spin_unlock_irqrestore(&rxq_lock, flags);
}

void net_process(void) {
    if (!lwip_started) return;
    spin_lock(&lwip_lock);
    for (;;) {
        uint8_t frame[NET_RXQ_SIZE];
        uint32_t len = 0;
        uint64_t flags;
        spin_lock_irqsave(&rxq_lock, &flags);
        if (rxq_count) {
            len = rxq_len[rxq_head];
            memcpy(frame, rxq[rxq_head], len);
            rxq_head = (rxq_head + 1) % NET_RXQ_SLOTS;
            rxq_count--;
        }
        spin_unlock_irqrestore(&rxq_lock, flags);
        if (!len) break;
        struct pbuf *p = pbuf_alloc(PBUF_RAW, (uint16_t)len, PBUF_RAM);
        if (!p) break;
        if (pbuf_take(p, frame, (uint16_t)len) != ERR_OK) { pbuf_free(p); break; }
        ethernet_input(p, &nyon_netif);
    }
    struct netif *nif;
    NETIF_FOREACH(nif) netif_poll(nif);
    sys_check_timeouts();
    spin_unlock(&lwip_lock);
}

void net_poll(uint64_t ticks) {
    (void)ticks;
}

bool net_route_ready(void) {
    if (!lwip_started) return false;
    return netif_is_up(&nyon_netif) && !ip4_addr_isany(netif_ip4_addr(&nyon_netif));
}

void net_arp_request(uint32_t ip) {
    if (!lwip_started) return;
    ip4_addr_t a;
    ip_from_word(&a, ip);
    net_lock_enter();
    etharp_request(&nyon_netif, &a);
    net_lock_leave();
}

int net_send_udp(uint32_t dst_ip, uint16_t dst_port, uint16_t src_port,
                 const void *payload, uint32_t len) {
    if (!lwip_started || !net_route_ready()) return ABI_EAGAIN;
    net_lock_enter();
    struct udp_pcb *pcb = udp_new();
    if (!pcb) { net_lock_leave(); return ABI_ENOMEM; }
    if (src_port && udp_bind(pcb, IP_ANY_TYPE, src_port) != ERR_OK) {
        udp_remove(pcb);
        net_lock_leave();
        return ABI_EINVAL;
    }
    struct pbuf *p = pbuf_alloc(PBUF_TRANSPORT, (uint16_t)len, PBUF_RAM);
    if (!p) { udp_remove(pcb); net_lock_leave(); return ABI_ENOMEM; }
    if (pbuf_take(p, payload, (uint16_t)len) != ERR_OK) {
        pbuf_free(p);
        udp_remove(pcb);
        net_lock_leave();
        return ABI_ENOMEM;
    }
    ip4_addr_t dst;
    ip_from_word(&dst, dst_ip);
    err_t e = udp_sendto(pcb, p, &dst, dst_port);
    pbuf_free(p);
    udp_remove(pcb);
    net_lock_leave();
    if (e != ERR_OK) return ABI_EAGAIN;
    return (int)len;
}

static struct raw_pcb *icmp_pcb_get(void) {
    if (!lwip_started) return NULL;
    if (!icmp_pcb) icmp_pcb = raw_new(IP_PROTO_ICMP);
    return icmp_pcb;
}

int net_send_icmp(uint32_t dst_ip, const void *icmp, uint32_t len) {
    net_lock_enter();
    struct raw_pcb *pcb = icmp_pcb_get();
    if (!pcb || !net_route_ready()) { net_lock_leave(); return ABI_EAGAIN; }
    struct pbuf *p = pbuf_alloc(PBUF_IP, (uint16_t)len, PBUF_RAM);
    if (!p) { net_lock_leave(); return ABI_ENOMEM; }
    if (pbuf_take(p, icmp, (uint16_t)len) != ERR_OK) { pbuf_free(p); net_lock_leave(); return ABI_ENOMEM; }
    ip4_addr_t dst;
    ip_from_word(&dst, dst_ip);
    err_t e = raw_sendto(pcb, p, &dst);
    pbuf_free(p);
    net_lock_leave();
    return e == ERR_OK ? (int)len : ABI_EAGAIN;
}

void net_ping_gateway(void) {
    if (!lwip_started) return;
    const ip4_addr_t *gw = netif_ip4_gw(&nyon_netif);
    if (ip4_addr_isany(gw)) { net_arp_request(ip4_addr_get_u32(netif_ip4_addr(&nyon_netif))); return; }
    uint8_t icmp[16];
    memset(icmp, 0, sizeof icmp);
    icmp[0] = 8;
    icmp[4] = 0x12; icmp[5] = 0x34;
    icmp[8] = 'n'; icmp[9] = 'y'; icmp[10] = 'o'; icmp[11] = 'n';
    uint16_t c = net_checksum(icmp, sizeof icmp);
    icmp[2] = (uint8_t)(c >> 8);
    icmp[3] = (uint8_t)c;
    net_send_icmp(ip4_addr_get_u32(gw), icmp, sizeof icmp);
}

#define DNS_SLOTS 16

struct dns_result {
    ip_addr_t addr;
    bool used;
    bool done;
    bool failed;
    bool abandoned;
};

static struct dns_result dns_slots[DNS_SLOTS];
static spinlock_t dns_lock = SPINLOCK_INIT;

static void net_dns_cb(const char *name, const ip_addr_t *ipaddr, void *arg) {
    (void)name;
    struct dns_result *r = (struct dns_result *)arg;
    uint64_t flags;
    spin_lock_irqsave(&dns_lock, &flags);
    if (r->abandoned) {
        r->used = false;
    } else {
        if (ipaddr) r->addr = *ipaddr;
        r->failed = ipaddr == NULL;
        r->done = true;
    }
    spin_unlock_irqrestore(&dns_lock, flags);
    task_wake_chan(&dns_chan);
}

static struct dns_result *dns_slot_alloc(void) {
    uint64_t flags;
    spin_lock_irqsave(&dns_lock, &flags);
    struct dns_result *slot = NULL;
    for (uint32_t i = 0; i < DNS_SLOTS; i++) {
        if (!dns_slots[i].used) {
            slot = &dns_slots[i];
            memset(slot, 0, sizeof *slot);
            slot->used = true;
            break;
        }
    }
    spin_unlock_irqrestore(&dns_lock, flags);
    return slot;
}

static void dns_slot_finish(struct dns_result *r, bool *ok, ip_addr_t *addr) {
    uint64_t flags;
    spin_lock_irqsave(&dns_lock, &flags);
    if (r->done && !r->failed) {
        *ok = true;
        *addr = r->addr;
        r->used = false;
    } else if (!r->done) {
        r->abandoned = true;
        *ok = false;
    } else {
        r->used = false;
        *ok = false;
    }
    spin_unlock_irqrestore(&dns_lock, flags);
}

int net_resolve(const char *name, uint8_t out[4], uint32_t timeout_ms) {
    if (!name || !out) return ABI_EINVAL;
    if (!lwip_started || !net_route_ready()) return ABI_EAGAIN;

    struct dns_result *r = dns_slot_alloc();
    if (!r) return ABI_EAGAIN;

    net_lock_enter();
    err_t e = dns_gethostbyname(name, &r->addr, net_dns_cb, r);
    net_lock_leave();

    if (e == ERR_OK) {
        uint64_t flags;
        spin_lock_irqsave(&dns_lock, &flags);
        ip_addr_t addr = r->addr;
        r->used = false;
        spin_unlock_irqrestore(&dns_lock, flags);
        out[0] = (uint8_t)ip4_addr_get_byte(ip_2_ip4(&addr), 0);
        out[1] = (uint8_t)ip4_addr_get_byte(ip_2_ip4(&addr), 1);
        out[2] = (uint8_t)ip4_addr_get_byte(ip_2_ip4(&addr), 2);
        out[3] = (uint8_t)ip4_addr_get_byte(ip_2_ip4(&addr), 3);
        return 0;
    }
    if (e != ERR_INPROGRESS) {
        uint64_t flags;
        spin_lock_irqsave(&dns_lock, &flags);
        r->used = false;
        spin_unlock_irqrestore(&dns_lock, flags);
        return ABI_EAGAIN;
    }

    uint64_t deadline = pit_get_ticks() + pit_ms_to_ticks(timeout_ms);
    while (!__atomic_load_n(&r->done, __ATOMIC_ACQUIRE)) {
        if (pit_get_ticks() >= deadline) break;
        task_wait(&dns_chan, deadline);
    }

    bool ok = false;
    ip_addr_t addr;
    dns_slot_finish(r, &ok, &addr);
    if (ok) {
        out[0] = (uint8_t)ip4_addr_get_byte(ip_2_ip4(&addr), 0);
        out[1] = (uint8_t)ip4_addr_get_byte(ip_2_ip4(&addr), 1);
        out[2] = (uint8_t)ip4_addr_get_byte(ip_2_ip4(&addr), 2);
        out[3] = (uint8_t)ip4_addr_get_byte(ip_2_ip4(&addr), 3);
        return 0;
    }
    return ABI_EAGAIN;
}
