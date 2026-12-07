#include "drivers/pcspeaker/pcspeaker.h"
#include "arch/x86_64/pit/pit.h"

#define PIT_CH2 0x42
#define PIT_CMD 0x43
#define PCSPK_PORT 0x61

static inline void outb(uint16_t port, uint8_t val) {
    __asm__ volatile("outb %0, %1" : : "a"(val), "Nd"(port));
}

static inline uint8_t inb(uint16_t port) {
    uint8_t val;
    __asm__ volatile("inb %1, %0" : "=a"(val) : "Nd"(port));
    return val;
}

void pcspeaker_init(void) {
    pcspeaker_off();
}

void pcspeaker_tone(uint32_t frequency) {
    if (frequency == 0) { pcspeaker_off(); return; }
    uint32_t div = PIT_FREQUENCY / (frequency * 2);
    if (div > 0xFFFF) div = 0xFFFF;
    if (div == 0) div = 1;
    outb(PIT_CMD, 0xB6);
    outb(PIT_CH2, (uint8_t)(div & 0xFF));
    outb(PIT_CH2, (uint8_t)(div >> 8));
    uint8_t v = inb(PCSPK_PORT);
    outb(PCSPK_PORT, (uint8_t)(v | 3));
}

void pcspeaker_off(void) {
    uint8_t v = inb(PCSPK_PORT);
    outb(PCSPK_PORT, (uint8_t)(v & 0xFC));
}

void pcspeaker_beep(uint32_t frequency, uint64_t ms) {
    pcspeaker_tone(frequency);
    pit_sleep(ms);
    pcspeaker_off();
}

