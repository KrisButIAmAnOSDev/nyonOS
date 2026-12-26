#ifndef PIDFD_H
#define PIDFD_H

#include <stdint.h>

int pidfd_open(int pid, uint32_t flags);
int pidfd_send_signal(int fd, int sig, uint32_t flags);
void pidfd_notify_exit(uint32_t pid);

#endif
