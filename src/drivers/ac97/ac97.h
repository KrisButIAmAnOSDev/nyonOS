#ifndef AC97_H
#define AC97_H

#include <stdint.h>
#include <stdbool.h>
#include "arch/x86_64/idt/idt.h"

#define AUDIO_SETPARAMS 1
#define AUDIO_START     2
#define AUDIO_STOP      3
#define AUDIO_GETPOS    4
#define AUDIO_GETCAPS   5

struct audio_params {
    uint32_t rate;
    uint16_t channels;
    uint16_t format;
};

bool ac97_init(void);
void ac97_startup(void);
void ac97_irq(struct isr_frame *frame);
bool ac97_device_ready(void);
void ac97_get_ops(void **ops_out, void **obj_out);

#endif
