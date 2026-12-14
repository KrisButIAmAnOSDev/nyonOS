#include "serial.h"
#include "kernel/sync/preempt.h"
#include "kernel/sync/sync.h"

static spinlock_t serial_lock = SPINLOCK_INIT;

static inline void outb(uint16_t port, uint8_t val) {
    __asm__ volatile("outb %0, %1" : : "a"(val), "Nd"(port));
}

static inline uint8_t inb(uint16_t port) {
    uint8_t val;
    __asm__ volatile("inb %1, %0" : "=a"(val) : "Nd"(port));
    return val;
}

void serial_init(void) {
    outb(0x3F8 + 1, 0x00);
    outb(0x3F8 + 3, 0x80);
    outb(0x3F8 + 0, 0x03);
    outb(0x3F8 + 1, 0x00);
    outb(0x3F8 + 3, 0x03);
    outb(0x3F8 + 2, 0xC7);
    outb(0x3F8 + 4, 0x0B);
}

static int serial_wait_tx(void) {
    for (uint32_t spins = 0; spins < 100000u; spins++) {
        if (inb(0x3FD) & 0x20) return 1;
        __asm__ volatile("pause" ::: "memory");
    }
    return 0;
}

void serial_putchar(char c) {
    uint64_t flags;
    spin_lock_irqsave(&serial_lock, &flags);

    if (c == '\n') {
        if (!serial_wait_tx()) {
            spin_unlock_irqrestore(&serial_lock, flags);
            return;
        }
        outb(0x3F8, '\r');
    }

    if (!serial_wait_tx()) {
        spin_unlock_irqrestore(&serial_lock, flags);
        return;
    }
    outb(0x3F8, (uint8_t)c);

    spin_unlock_irqrestore(&serial_lock, flags);
}
