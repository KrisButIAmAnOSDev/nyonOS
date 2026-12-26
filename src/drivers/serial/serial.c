#include "serial.h"
#include "drivers/keyboard/keyboard.h"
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

static char tx_buf[64];
static int tx_len;

static void serial_flush_locked(void) {
    int i = 0;
    while (i < tx_len) {
        if (!serial_wait_tx()) break;
        int budget = 14;
        while (i < tx_len && budget > 0) {
            char c = tx_buf[i++];
            if (c == '\n') {
                outb(0x3F8, '\r');
                budget--;
            }
            outb(0x3F8, (uint8_t)c);
            budget--;
        }
    }
    tx_len = 0;
}

void serial_flush(void) {
    uint64_t flags;
    spin_lock_irqsave(&serial_lock, &flags);
    serial_flush_locked();
    spin_unlock_irqrestore(&serial_lock, flags);
}

/*
 * Host serial input feeds the console tty input queue only, the
 * same path as PS/2 keys. It never reaches PTY slaves or any
 * other terminal. CR is delivered as NL and a following LF is
 * swallowed so pasted CRLF text does not create empty lines.
 */
void serial_rx_poll(void) {
    static bool prev_cr;

    for (int i = 0; i < 32; i++) {
        if (!(inb(0x3FD) & 1)) return;
        uint8_t c = inb(0x3F8);

        if (c == '\r') {
            keyboard_inject_char('\n');
            prev_cr = true;
            continue;
        }
        if (c == '\n' && prev_cr) {
            prev_cr = false;
            continue;
        }
        prev_cr = false;
        keyboard_inject_char((char)c);
    }
}

void serial_putchar(char c) {
    uint64_t flags;
    spin_lock_irqsave(&serial_lock, &flags);

    tx_buf[tx_len++] = c;
    if (tx_len >= (int)sizeof tx_buf)
        serial_flush_locked();

    spin_unlock_irqrestore(&serial_lock, flags);
}
