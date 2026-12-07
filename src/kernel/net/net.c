#include "kernel/net/net.h"
#include "kernel/kprintf/kprintf.h"
#include "kernel/lib/string.h"
#include "drivers/net/rtl8139.h"
#include "abi/abi.h"
#include "arch/x86_64/pit/pit.h"
#include "kernel/multitask/task.h"

#define ETH_TYPE_ARP  0x0806
#define ETH_TYPE_IPV4 0x0800

#define ARP_OP_REQUEST 1
#define ARP_OP_REPLY   2

#define IP_PROTO_ICMP  1
#define IP_PROTO_UDP   17

#define ICMP_ECHO_REQUEST 8
#define ICMP_ECHO_REPLY   0

#define DHCP_SERVER_PORT 67
#define DHCP_CLIENT_PORT 68

#define DHCP_DISCOVER 1
#define DHCP_OFFER    2
#define DHCP_REQUEST  3
#define DHCP_ACK      5

#define DHCP_STATE_IDLE     0
#define DHCP_STATE_DISCOVER 1
#define DHCP_STATE_REQUEST  2
#define DHCP_STATE_BOUND    3

static uint8_t ip_addr[4] = { NET_IP_ADDR };
static uint8_t gw_addr[4] = { NET_GW_ADDR };
static uint8_t dns_addr[4];
static uint8_t net_mask[4] = { NET_MASK };
static const uint8_t bc_mac[6] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };
static const uint8_t any_ip[4] = { 0, 0, 0, 0 };
static const uint8_t bc_ip[4] = { 255, 255, 255, 255 };

static uint8_t gw_mac[6];
static bool gw_mac_valid;
static uint32_t ping_ok;
static uint32_t ping_sent;
static uint8_t ping_target[4];

static int dhcp_state = DHCP_STATE_IDLE;
static uint32_t dhcp_xid;
static uint8_t dhcp_offered[4];
static uint8_t dhcp_server[4];
static uint64_t dhcp_last_tick;
static bool dhcp_pending;

static uint16_t dns_id = 0x4e59;
static bool dns_query_sent;
static bool dns_done;
static bool dns_failed;
static uint8_t dns_ip[4];
static uint64_t dns_last;
static char dns_name[64] = "example.com";
static char dns_chan;

static void send_icmp_request(const uint8_t *dst_mac, uint32_t target);
static void udp_send(const uint8_t *src, const uint8_t *dst, const uint8_t *dst_mac,
                     uint16_t sport, uint16_t dport, const void *payload, uint32_t plen);
static void dhcp_send(uint8_t msgtype);
static void dhcp_start(void);

static uint32_t ip_word(const uint8_t *a) {
    return ((uint32_t)a[0] << 24) | ((uint32_t)a[1] << 16) |
           ((uint32_t)a[2] << 8) | a[3];
}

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

static void send_ethernet(const uint8_t *dst, uint16_t type, const void *payload, uint32_t plen) {
    uint8_t frame[1600];
    if (plen > sizeof frame - 14) return;
    memcpy(frame, dst, 6);
    memcpy(frame + 6, rtl8139_mac(), 6);
    frame[12] = (uint8_t)(type >> 8);
    frame[13] = (uint8_t)type;
    memcpy(frame + 14, payload, plen);
    rtl8139_send(frame, 14 + plen);
}

static void udp_send(const uint8_t *src, const uint8_t *dst, const uint8_t *dst_mac,
                     uint16_t sport, uint16_t dport, const void *payload, uint32_t plen) {
    uint8_t buf[20 + 8 + 640];
    if (plen > sizeof buf - 28) return;
    uint8_t *ip = buf;
    uint8_t *udp = buf + 20;

    memset(ip, 0, 20);
    ip[0] = 0x45;
    uint16_t tot = (uint16_t)(20 + 8 + plen);
    ip[2] = (uint8_t)(tot >> 8); ip[3] = (uint8_t)tot;
    static uint16_t ipid;
    ip[4] = (uint8_t)(ipid >> 8); ip[5] = (uint8_t)(ipid++);
    ip[8] = 64;
    ip[9] = IP_PROTO_UDP;
    memcpy(ip + 12, src, 4);
    memcpy(ip + 16, dst, 4);
    uint16_t c = net_checksum(ip, 20);
    ip[10] = (uint8_t)(c >> 8); ip[11] = (uint8_t)c;

    udp[0] = (uint8_t)(sport >> 8); udp[1] = (uint8_t)sport;
    udp[2] = (uint8_t)(dport >> 8); udp[3] = (uint8_t)dport;
    uint16_t ulen = (uint16_t)(8 + plen);
    udp[4] = (uint8_t)(ulen >> 8); udp[5] = (uint8_t)ulen;
    udp[6] = 0; udp[7] = 0;
    memcpy(udp + 8, payload, plen);
    uint16_t uc = net_checksum_pseudo(ip_word(src), ip_word(dst), IP_PROTO_UDP, udp, ulen);
    if (uc == 0) uc = 0xFFFF;
    udp[6] = (uint8_t)(uc >> 8); udp[7] = (uint8_t)uc;

    send_ethernet(dst_mac, ETH_TYPE_IPV4, buf, tot);
}

void net_arp_request(uint32_t target) {
    uint8_t pkt[28];
    memset(pkt, 0, sizeof pkt);
    pkt[0] = 0x00; pkt[1] = 0x01;
    pkt[2] = 0x08; pkt[3] = 0x00;
    pkt[4] = 6; pkt[5] = 4;
    pkt[6] = 0x00; pkt[7] = ARP_OP_REQUEST;
    memcpy(pkt + 8, rtl8139_mac(), 6);
    memcpy(pkt + 14, ip_addr, 4);
    pkt[24] = (uint8_t)(target >> 24); pkt[25] = (uint8_t)(target >> 16);
    pkt[26] = (uint8_t)(target >> 8); pkt[27] = (uint8_t)target;
    send_ethernet(bc_mac, ETH_TYPE_ARP, pkt, sizeof pkt);
}

static void handle_arp(const uint8_t *pkt, uint32_t len) {
    if (len < 28) return;
    uint16_t op = (uint16_t)((pkt[6] << 8) | pkt[7]);
    if (op == ARP_OP_REQUEST && memcmp(pkt + 24, ip_addr, 4) == 0) {
        uint8_t reply[28];
        memset(reply, 0, sizeof reply);
        reply[0] = 0x00; reply[1] = 0x01;
        reply[2] = 0x08; reply[3] = 0x00;
        reply[4] = 6; reply[5] = 4;
        reply[6] = 0x00; reply[7] = ARP_OP_REPLY;
        memcpy(reply + 8, rtl8139_mac(), 6);
        memcpy(reply + 14, ip_addr, 4);
        memcpy(reply + 18, pkt + 8, 6);
        memcpy(reply + 24, pkt + 14, 4);
        send_ethernet(pkt + 8, ETH_TYPE_ARP, reply, sizeof reply);
    } else if (op == ARP_OP_REPLY && memcmp(pkt + 14, gw_addr, 4) == 0) {
        memcpy(gw_mac, pkt + 8, 6);
        gw_mac_valid = true;
    }
}

static uint32_t dhcp_build(uint8_t *out, uint8_t msgtype) {
    memset(out, 0, 300);
    out[0] = 1;
    out[1] = 1;
    out[2] = 6;
    out[3] = 0;
    out[4] = (uint8_t)(dhcp_xid >> 24); out[5] = (uint8_t)(dhcp_xid >> 16);
    out[6] = (uint8_t)(dhcp_xid >> 8); out[7] = (uint8_t)dhcp_xid;
    out[10] = 0x80; out[11] = 0x00;
    memcpy(out + 28, rtl8139_mac(), 6);
    out[236] = 0x63; out[237] = 0x82; out[238] = 0x53; out[239] = 0x63;

    uint32_t o = 240;
    out[o++] = 53; out[o++] = 1; out[o++] = msgtype;
    out[o++] = 61; out[o++] = 7; out[o++] = 1;
    memcpy(out + o, rtl8139_mac(), 6); o += 6;
    if (msgtype == DHCP_REQUEST) {
        out[o++] = 50; out[o++] = 4; memcpy(out + o, dhcp_offered, 4); o += 4;
        out[o++] = 54; out[o++] = 4; memcpy(out + o, dhcp_server, 4); o += 4;
    }
    out[o++] = 55; out[o++] = 4;
    out[o++] = 1; out[o++] = 3; out[o++] = 6; out[o++] = 15;
    out[o++] = 255;
    return o;
}

static void dhcp_send(uint8_t msgtype) {
    uint8_t buf[300];
    dhcp_build(buf, msgtype);
    udp_send(any_ip, bc_ip, bc_mac, DHCP_CLIENT_PORT, DHCP_SERVER_PORT, buf, sizeof buf);
}

static void dhcp_start(void) {
    dhcp_xid = (uint32_t)(rtl8139_mac()[2] << 24) ^ (uint32_t)(rtl8139_mac()[5] << 16) ^ 0x9e3779b9u;
    dhcp_state = DHCP_STATE_DISCOVER;
    dhcp_send(DHCP_DISCOVER);
}

static void dhcp_handle(const uint8_t *p, uint32_t len) {
    if (len < 240) return;
    if (p[0] != 2) return;
    if (p[4] != (uint8_t)(dhcp_xid >> 24) || p[5] != (uint8_t)(dhcp_xid >> 16) ||
        p[6] != (uint8_t)(dhcp_xid >> 8) || p[7] != (uint8_t)dhcp_xid) return;
    if (p[236] != 0x63 || p[237] != 0x82 || p[238] != 0x53 || p[239] != 0x63) return;

    const uint8_t *yi = p + 16;
    const uint8_t *srv = NULL;
    const uint8_t *router = NULL;
    const uint8_t *dns = NULL;
    const uint8_t *mask = NULL;
    int type = -1;

    uint32_t o = 240;
    while (o < len) {
        uint8_t opt = p[o++];
        if (opt == 255) break;
        if (opt == 0) continue;
        if (o >= len) break;
        uint8_t l = p[o++];
        if (o + l > len) break;
        const uint8_t *v = p + o;
        switch (opt) {
            case 53: if (l >= 1) type = v[0]; break;
            case 54: if (l >= 4) srv = v; break;
            case 1:  if (l >= 4) mask = v; break;
            case 3:  if (l >= 4) router = v; break;
            case 6:  if (l >= 4) dns = v; break;
            default: break;
        }
        o += l;
    }

    if (type == DHCP_OFFER && srv && dhcp_state == DHCP_STATE_DISCOVER) {
        memcpy(dhcp_offered, yi, 4);
        memcpy(dhcp_server, srv, 4);
        dhcp_state = DHCP_STATE_REQUEST;
        dhcp_pending = true;
        kprintf(PRINT_SERIAL, "DHCP: offer %u.%u.%u.%u from %u.%u.%u.%u\n",
                dhcp_offered[0], dhcp_offered[1], dhcp_offered[2], dhcp_offered[3],
                dhcp_server[0], dhcp_server[1], dhcp_server[2], dhcp_server[3]);
    } else if (type == DHCP_ACK) {
        if (dhcp_state == DHCP_STATE_BOUND) return;
        memcpy(ip_addr, yi, 4);
        if (mask) memcpy(net_mask, mask, 4);
        if (router) memcpy(gw_addr, router, 4);
        if (dns) memcpy(dns_addr, dns, 4);
        gw_mac_valid = false;
        dhcp_state = DHCP_STATE_BOUND;
        kprintf(PRINT_SERIAL, "DHCP: bound ip=%u.%u.%u.%u mask=%u.%u.%u.%u gw=%u.%u.%u.%u dns=%u.%u.%u.%u\n",
                ip_addr[0], ip_addr[1], ip_addr[2], ip_addr[3],
                net_mask[0], net_mask[1], net_mask[2], net_mask[3],
                gw_addr[0], gw_addr[1], gw_addr[2], gw_addr[3],
                dns_addr[0], dns_addr[1], dns_addr[2], dns_addr[3]);
    }
}

static uint32_t dns_encode_name(uint8_t *out, const char *name) {
    uint32_t o = 0;
    while (*name) {
        const char *dot = name;
        while (*dot && *dot != '.') dot++;
        uint32_t len = (uint32_t)(dot - name);
        if (len == 0 || len > 63) return 0;
        out[o++] = (uint8_t)len;
        memcpy(out + o, name, len);
        o += len;
        name = (*dot == '.') ? dot + 1 : dot;
    }
    out[o++] = 0;
    return o;
}

static void dns_send_query(void) {
    uint8_t q[256];
    memset(q, 0, sizeof q);
    q[0] = (uint8_t)(dns_id >> 8); q[1] = (uint8_t)dns_id;
    q[2] = 0x01; q[3] = 0x00;
    q[4] = 0; q[5] = 1;
    uint32_t o = 12;
    uint32_t n = dns_encode_name(q + o, dns_name);
    if (!n) return;
    o += n;
    q[o++] = 0; q[o++] = 1;
    q[o++] = 0; q[o++] = 1;
    udp_send(ip_addr, dns_addr, gw_mac, 0x3039, 53, q, o);
}

static void dns_handle(const uint8_t *p, uint32_t len) {
    if (len < 12) return;
    if (p[0] != (uint8_t)(dns_id >> 8) || p[1] != (uint8_t)dns_id) return;
    uint16_t an = (uint16_t)((p[6] << 8) | p[7]);
    uint32_t o = 12;
    while (o < len && p[o]) {
        if ((p[o] & 0xC0) == 0xC0) { o += 2; break; }
        o += (uint32_t)p[o] + 1;
    }
    if (o < len && p[o] == 0) o++;
    o += 4;

    for (uint16_t i = 0; i < an && o < len; i++) {
        if ((p[o] & 0xC0) == 0xC0) {
            o += 2;
        } else {
            while (o < len && p[o]) { if ((p[o] & 0xC0) == 0xC0) { o += 2; goto name_done; } o += (uint32_t)p[o] + 1; }
            if (o < len) o++;
        }
name_done:
        if (o + 10 > len) break;
        uint16_t type = (uint16_t)((p[o] << 8) | p[o + 1]);
        uint16_t rdlen = (uint16_t)((p[o + 8] << 8) | p[o + 9]);
        o += 10;
        if (o + rdlen > len) break;
        if (type == 1 && rdlen == 4) {
            memcpy(dns_ip, p + o, 4);
            dns_done = true;
            kprintf(PRINT_SERIAL, "DNS: %s -> %u.%u.%u.%u\n", dns_name,
                    dns_ip[0], dns_ip[1], dns_ip[2], dns_ip[3]);
            task_wake_chan(&dns_chan);
            return;
        }
        o += rdlen;
    }
    dns_failed = true;
    task_wake_chan(&dns_chan);
    kprintf(PRINT_SERIAL, "DNS: %s did not resolve\n", dns_name);
}

static void send_icmp_reply(const uint8_t *src_ip, const uint8_t *frame, uint32_t len) {
    if (len < 34) return;
    const uint8_t *iph = frame + 14;
    const uint8_t *icmp = iph + 20;
    uint32_t payload = len - 14 - 20;
    if (payload < 8) return;

    uint8_t rep[128];
    uint32_t rlen = payload < sizeof rep - 20 - 14 ? payload : sizeof rep - 20 - 14;
    memset(rep, 0, sizeof rep);
    memcpy(rep, icmp, rlen);
    rep[0] = ICMP_ECHO_REPLY;
    rep[2] = 0; rep[3] = 0;
    uint16_t csum = net_checksum(rep, rlen);
    rep[2] = (uint8_t)(csum >> 8);
    rep[3] = (uint8_t)csum;

    uint8_t ip[20];
    memset(ip, 0, sizeof ip);
    ip[0] = 0x45;
    ip[2] = (uint8_t)((20 + rlen) >> 8);
    ip[3] = (uint8_t)(20 + rlen);
    ip[8] = 64;
    ip[9] = IP_PROTO_ICMP;
    memcpy(ip + 12, ip_addr, 4);
    memcpy(ip + 16, src_ip, 4);
    csum = net_checksum(ip, 20);
    ip[10] = (uint8_t)(csum >> 8);
    ip[11] = (uint8_t)csum;
    uint8_t full[sizeof ip + sizeof rep];
    memcpy(full, ip, 20);
    memcpy(full + 20, rep, rlen);
    send_ethernet(frame + 6, ETH_TYPE_IPV4, full, 20 + rlen);
}

static void handle_ipv4(const uint8_t *frame, uint32_t len) {
    if (len < 34) return;
    const uint8_t *ip = frame + 14;
    if ((ip[0] >> 4) != 4) return;
    uint32_t ihl = (uint32_t)(ip[0] & 0xF) * 4;
    if (ihl < 20) return;

    uint16_t tot = (uint16_t)((ip[2] << 8) | ip[3]);
    if (tot > len - 14) tot = (uint16_t)(len - 14);

    if (ip[9] == IP_PROTO_UDP) {
        const uint8_t *udp = ip + ihl;
        if (tot < ihl + 8) return;
        uint16_t sport = (uint16_t)((udp[0] << 8) | udp[1]);
        uint16_t dport = (uint16_t)((udp[2] << 8) | udp[3]);
        if (dport == DHCP_CLIENT_PORT)
            dhcp_handle(udp + 8, tot - ihl - 8);
        else if (sport == 53)
            dns_handle(udp + 8, tot - ihl - 8);
        net_socket_input_udp(dport, ip_word(ip + 12), sport, udp + 8, tot - ihl - 8);
        return;
    }

    if (memcmp(ip + 16, ip_addr, 4) != 0) return;
    if (ip[9] != IP_PROTO_ICMP) return;

    const uint8_t *icmp = ip + ihl;
    if (icmp[0] == ICMP_ECHO_REQUEST) {
        send_icmp_reply(ip + 12, frame, len);
    } else if (icmp[0] == ICMP_ECHO_REPLY) {
        ping_ok++;
        net_socket_input_icmp(ip_word(ip + 12), icmp, tot - ihl);
    }
}

void net_rx(const void *data, uint32_t len) {
    if (!data || len < 14) return;
    const uint8_t *frame = (const uint8_t *)data;
    uint16_t type = (uint16_t)((frame[12] << 8) | frame[13]);
    if (type == ETH_TYPE_ARP) handle_arp(frame + 14, len - 14);
    else if (type == ETH_TYPE_IPV4) handle_ipv4(frame, len);
}

static void send_icmp_request(const uint8_t *dst_mac, uint32_t target) {
    uint8_t icmp[16];
    memset(icmp, 0, sizeof icmp);
    icmp[0] = ICMP_ECHO_REQUEST;
    icmp[4] = 0x12; icmp[5] = 0x34;
    icmp[6] = (uint8_t)(ping_sent >> 8); icmp[7] = (uint8_t)ping_sent;
    icmp[8] = 'n'; icmp[9] = 'y'; icmp[10] = 'o'; icmp[11] = 'n';
    uint16_t csum = net_checksum(icmp, sizeof icmp);
    icmp[2] = (uint8_t)(csum >> 8);
    icmp[3] = (uint8_t)csum;

    uint8_t ip[20 + sizeof icmp];
    memset(ip, 0, sizeof ip);
    ip[0] = 0x45;
    ip[2] = (uint8_t)(sizeof ip >> 8);
    ip[3] = (uint8_t)sizeof ip;
    ip[4] = (uint8_t)(ping_sent >> 8);
    ip[5] = (uint8_t)ping_sent;
    ip[8] = 64;
    ip[9] = IP_PROTO_ICMP;
    memcpy(ip + 12, ip_addr, 4);
    ip[16] = (uint8_t)(target >> 24); ip[17] = (uint8_t)(target >> 16);
    ip[18] = (uint8_t)(target >> 8); ip[19] = (uint8_t)target;
    memcpy(ip + 20, icmp, sizeof icmp);
    csum = net_checksum(ip, 20);
    ip[10] = (uint8_t)(csum >> 8);
    ip[11] = (uint8_t)csum;

    ping_sent++;
    ping_target[0] = (uint8_t)(target >> 24); ping_target[1] = (uint8_t)(target >> 16);
    ping_target[2] = (uint8_t)(target >> 8); ping_target[3] = (uint8_t)target;
    send_ethernet(dst_mac, ETH_TYPE_IPV4, ip, sizeof ip);
}

void net_ping_gateway(void) {
    if (!gw_mac_valid) {
        net_arp_request(ip_word(gw_addr));
        return;
    }
    send_icmp_request(gw_mac, ip_word(gw_addr));
}

void net_poll(uint64_t ticks) {
    if (dhcp_state != DHCP_STATE_BOUND) {
        if (dhcp_pending || ticks - dhcp_last_tick >= 2000) {
            dhcp_pending = false;
            dhcp_last_tick = ticks;
            if (dhcp_state == DHCP_STATE_REQUEST) dhcp_send(DHCP_REQUEST);
            else dhcp_send(DHCP_DISCOVER);
        }
        return;
    }

    if (!gw_mac_valid && (ticks % 500) == 0)
        net_arp_request(ip_word(gw_addr));
}

int net_send_udp(uint32_t dst_ip, uint16_t dst_port, uint16_t src_port,
                 const void *payload, uint32_t len) {
    if (!gw_mac_valid) return ABI_EAGAIN;
    uint8_t dst[4] = { (uint8_t)(dst_ip >> 24), (uint8_t)(dst_ip >> 16),
                       (uint8_t)(dst_ip >> 8), (uint8_t)dst_ip };
    udp_send(ip_addr, dst, gw_mac, src_port, dst_port, payload, len);
    return (int)len;
}

int net_send_icmp(uint32_t dst_ip, const void *icmp, uint32_t len) {
    if (!gw_mac_valid) return ABI_EAGAIN;
    if (len > 1400) return ABI_EINVAL;
    uint8_t buf[20 + 1400];
    uint8_t *ip = buf;
    memset(ip, 0, 20);
    ip[0] = 0x45;
    uint16_t tot = (uint16_t)(20 + len);
    ip[2] = (uint8_t)(tot >> 8); ip[3] = (uint8_t)tot;
    static uint16_t icmp_id;
    ip[4] = (uint8_t)(icmp_id >> 8); ip[5] = (uint8_t)(icmp_id++);
    ip[8] = 64;
    ip[9] = IP_PROTO_ICMP;
    memcpy(ip + 12, ip_addr, 4);
    memcpy(ip + 16, &(uint8_t[4]){ (uint8_t)(dst_ip >> 24), (uint8_t)(dst_ip >> 16),
                                   (uint8_t)(dst_ip >> 8), (uint8_t)dst_ip }, 4);
    uint16_t c = net_checksum(ip, 20);
    ip[10] = (uint8_t)(c >> 8); ip[11] = (uint8_t)c;
    memcpy(ip + 20, icmp, len);
    send_ethernet(gw_mac, ETH_TYPE_IPV4, buf, tot);
    return (int)len;
}

bool net_route_ready(void) { return gw_mac_valid; }

int net_resolve(const char *name, uint8_t out[4], uint32_t timeout_ms) {
    if (!name || !out) return ABI_EINVAL;
    if (!gw_mac_valid) return ABI_EAGAIN;
    size_t n = strlen(name);
    if (n == 0 || n >= sizeof dns_name) return ABI_EINVAL;
    memcpy(dns_name, name, n + 1);
    dns_done = false;
    dns_failed = false;
    dns_query_sent = true;
    dns_send_query();
    uint64_t deadline = pit_get_ticks() + pit_ms_to_ticks(timeout_ms);
    while (!dns_done && !dns_failed) {
        if (pit_get_ticks() >= deadline) break;
        task_wait(&dns_chan, deadline);
    }
    if (dns_done) {
        memcpy(out, dns_ip, 4);
        return 0;
    }
    return ABI_EAGAIN;
}

void net_init(void) {
    kprintf(PRINT_SERIAL, "NET: DHCP starting\n");
    dhcp_start();
}
