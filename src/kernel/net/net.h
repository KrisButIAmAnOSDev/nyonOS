#ifndef NYON_NET_H
#define NYON_NET_H

#include <stdint.h>
#include <stdbool.h>

#define NET_IP_ADDR     10, 0, 2, 15
#define NET_GW_ADDR     10, 0, 2, 2
#define NET_MASK        255, 255, 255, 0

static inline uint16_t net_htons(uint16_t x) { return (uint16_t)((x >> 8) | (x << 8)); }
static inline uint32_t net_htonl(uint32_t x) {
    return ((x & 0xFF) << 24) | ((x & 0xFF00) << 8) | ((x >> 8) & 0xFF00) | ((x >> 24) & 0xFF);
}
#define net_ntohs net_htons
#define net_ntohl net_htonl

uint16_t net_checksum(const void *data, uint32_t len);
uint16_t net_checksum_pseudo(uint32_t src, uint32_t dst, uint8_t proto,
                             const void *data, uint32_t len);

void net_init(void);
void net_rx(const void *frame, uint32_t len);
void net_process(void);
void net_lock_enter(void);
void net_lock_leave(void);
void net_arp_request(uint32_t ip);
void net_ping_gateway(void);
void net_poll(uint64_t ticks);

int net_send_udp(uint32_t dst_ip, uint16_t dst_port, uint16_t src_port,
                 const void *payload, uint32_t len);
int net_send_icmp(uint32_t dst_ip, const void *icmp, uint32_t len);
bool net_route_ready(void);

void net_socket_input_udp(uint16_t dport, uint32_t src_ip, uint16_t src_port,
                          const void *data, uint32_t len);
void net_socket_input_icmp(uint32_t src_ip, const void *icmp, uint32_t len);

int net_resolve(const char *name, uint8_t out[4], uint32_t timeout_ms);

#endif
