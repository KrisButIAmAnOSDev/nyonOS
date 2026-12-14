#ifndef NYON_SOCKET_H
#define NYON_SOCKET_H

#include <stdint.h>
#include <stdbool.h>

struct kobject;

int net_socket_create(int domain, int type, int protocol);
int net_socket_bind(struct kobject *o, uint32_t ip, uint16_t port);
int net_socket_connect(struct kobject *o, uint32_t ip, uint16_t port);
int net_socket_sendto(struct kobject *o, const void *data, uint32_t len,
                      uint32_t ip, uint16_t port);
int net_socket_recvfrom(struct kobject *o, void *buf, uint32_t len,
                        uint32_t *src_ip, uint16_t *src_port, bool *has_addr, int flags);
int net_socket_listen(struct kobject *o, int backlog);
int net_socket_accept(struct kobject *o, uint32_t *src_ip, uint16_t *src_port,
                      bool *has_addr, int flags);
int net_socket_sockname(struct kobject *o, uint32_t *ip, uint16_t *port, bool peer);
int net_socket_so_error(struct kobject *o);
int net_socket_type(struct kobject *o);

#endif
