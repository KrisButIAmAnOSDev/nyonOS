#include "arch/x86_64/pit/pit.h"
#include "kernel/kprintf/kprintf.h"
#include "arch/x86_64/idt/idt.h"
#include "kernel/multitask/task.h"
#include "kernel/sync/preempt.h"
#include "kernel/fd/timerfd.h"
#include "arch/x86_64/pic/pic.h"
#include "drivers/serial/serial.h"

static volatile uint64_t pit_ticks = 0;
static uint32_t pit_frequency_hz = 0;

static inline void outb(uint16_t port, uint8_t val) {
    __asm__ volatile("outb %0, %1" : : "a"(val), "Nd"(port));
}

static inline uint8_t inb(uint16_t port) {
    uint8_t val;
    __asm__ volatile("inb %1, %0" : "=a"(val) : "Nd"(port));
    return val;
}

void pit_handler(struct isr_frame *frame) {
    pit_ticks++;
    {
        extern void rtl8139_poll(void);
        extern void net_poll(uint64_t ticks);
        extern void serial_rx_poll(void);
        rtl8139_poll();
        net_poll(pit_ticks);
        serial_rx_poll();
    }
    task_tick(pit_ticks);
    timerfd_tick(pit_ticks);

    task_itimer_check(pit_ticks);

    if (preempt_count() != 0) return;

    if (pit_ticks % TASK_QUANTUM_TICKS != 0 && !task_current_blocked()) return;

    task_schedule(frame);
}

void pit_init(uint32_t frequency_hz) {
    if (frequency_hz == 0) {
        kprintf(PRINT_SERIAL, "PIT: frequency 0 rejected\n");
        return;
    }

    uint32_t divisor = PIT_FREQUENCY / frequency_hz;

    if (divisor == 0 || divisor > 0xFFFF) {
        kprintf(PRINT_SERIAL, "PIT: %u Hz needs divisor %u, outside 1..65535, rejected\n", frequency_hz, divisor);
        return;
    }

    pit_frequency_hz = PIT_FREQUENCY / divisor;

    outb(PIT_COMMAND, 0x36);
    outb(PIT_CHANNEL0, divisor & 0xFF);
    outb(PIT_CHANNEL0, (divisor >> 8) & 0xFF);

    pic_clear_mask(0);

    kprintf(PRINT_SERIAL, "PIT initialized at %u Hz\n", pit_frequency_hz);
}

void pit_set_frequency(uint32_t frequency_hz) {
    if (frequency_hz) pit_frequency_hz = frequency_hz;
}

void pit_sleep(uint64_t ms) {
    uint64_t target = pit_ticks + (ms * pit_frequency_hz) / 1000;
    if (target <= pit_ticks) return;
    task_wait(NULL, target);
}

uint64_t pit_ms_to_ticks(uint64_t ms) {
    if (!pit_frequency_hz) return 0;
    return (ms * pit_frequency_hz + 999) / 1000;
}

uint64_t pit_ticks_to_ms(uint64_t ticks) {
    if (!pit_frequency_hz) return 0;
    return (ticks * 1000) / pit_frequency_hz;
}

uint64_t pit_get_ticks(void) {
    return pit_ticks;
}

uint32_t pit_frequency(void) {
    return pit_frequency_hz;
}
