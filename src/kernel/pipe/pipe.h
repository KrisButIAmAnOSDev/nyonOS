#ifndef PIPE_H
#define PIPE_H

#include <stdint.h>
#include <stdbool.h>

#include "abi/abi.h"

#define PIPE_CAPACITY ABI_PIPE_CAPACITY

struct task;

int pipe_create(struct task *t, int fds[2]);
int socketpair_create(struct task *t, int fds[2], uint16_t flags);
uint64_t fifo_node_key(uint32_t dev_id, uint64_t cache_key);
int fifo_register(uint64_t key);
void fifo_unlink_key(uint64_t key);
int fifo_open_fd(struct task *t, uint64_t key, uint32_t oflags);

struct kobject;

struct pipe_iovec {
    void *base;
    uint32_t len;
};

int64_t sockpair_sendmsg(struct task *t, struct kobject *o,
                         const struct pipe_iovec *iov, int iovcnt,
                         struct kobject **objs, uint16_t *rights,
                         uint16_t *flags, int nfds, bool nonblock);
int64_t sockpair_recvmsg(struct task *t, struct kobject *o,
                         struct pipe_iovec *iov, int iovcnt,
                         int *fd_out, int maxfds, int *nfds_out,
                         bool *ctrunc, bool nonblock);
void pipe_cache_init(void);

#endif
