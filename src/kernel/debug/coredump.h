#ifndef COREDUMP_H
#define COREDUMP_H

#include <stdint.h>

struct isr_frame;
struct task;

void core_dump(struct task *t, struct isr_frame *frame, int signal);

#endif
