#ifndef NYON_PTY_H
#define NYON_PTY_H

#include <stdint.h>
#include <stdbool.h>

struct task;
struct kobject;

int pty_open_master(struct task *t, int *fd_out);
int pty_open_slave(struct task *t, uint32_t index, int *fd_out);
bool pty_index_used(uint32_t index);
bool pty_index_at(uint32_t ordinal, uint32_t *index_out);
int pty_fd_index(struct kobject *o);

#endif
