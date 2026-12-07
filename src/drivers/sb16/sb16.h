#ifndef SB16_H
#define SB16_H

#include <stdint.h>
#include <stdbool.h>

bool sb16_init(void);
void sb16_play(const void *data, uint32_t len, uint32_t rate);
void sb16_stop(void);
void sb16_startup(void);
struct isr_frame;
void sb16_irq(struct isr_frame *frame);

#endif
