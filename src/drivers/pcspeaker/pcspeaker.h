#ifndef PCSPEAKER_H
#define PCSPEAKER_H

#include <stdint.h>

void pcspeaker_init(void);
void pcspeaker_tone(uint32_t frequency);
void pcspeaker_off(void);
void pcspeaker_beep(uint32_t frequency, uint64_t ms);

#endif
