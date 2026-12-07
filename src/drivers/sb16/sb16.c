#include "drivers/sb16/sb16.h"
#include "kernel/kprintf/kprintf.h"
#include "arch/x86_64/pit/pit.h"
#include "arch/x86_64/idt/idt.h"
#include "kernel/mm/pmm/pmm.h"
#include "kernel/mm/vmm/vmm.h"
#include "kernel/lib/string.h"
#include <stdbool.h>

#define DSP_RESET   0x226
#define DSP_READ    0x22A
#define DSP_WRITE   0x22C
#define DSP_STATUS  0x22E
#define DSP_ACK16   0x22F
#define MIXER_PORT  0x224
#define MIXER_DATA  0x225

#define DMA1_MASK   0x0A
#define DMA1_FLIP   0x0C
#define DMA1_MODE   0x0B
#define DMA1_ADDR   0x02
#define DMA1_COUNT  0x03
#define DMA1_PAGE   0x83

static inline void outb(uint16_t port, uint8_t val) {
    __asm__ volatile("outb %0, %1" : : "a"(val), "Nd"(port));
}
static inline uint8_t inb(uint16_t port) {
    uint8_t v;
    __asm__ volatile("inb %1, %0" : "=a"(v) : "Nd"(port));
    return v;
}

static bool dsp_ready_write(void) {
    return (inb(DSP_STATUS) & 0x80) == 0;
}

static void dsp_write(uint8_t v) {
    for (int i = 0; i < 100000 && !dsp_ready_write(); i++) { }
    outb(DSP_WRITE, v);
}

static bool detected = false;

bool sb16_init(void) {
    outb(DSP_RESET, 1);
    pit_sleep(3);
    outb(DSP_RESET, 0);

    for (int i = 0; i < 100000; i++) {
        uint8_t v = inb(DSP_READ);
        if (v == 0xAA) { detected = true; break; }
    }
    if (!detected) {
        kprintf(PRINT_SERIAL, "SB16: DSP not detected\n");
        return false;
    }

    dsp_write(0xE1);
    uint8_t maj = inb(DSP_READ);
    uint8_t min = inb(DSP_READ);
    kprintf(PRINT_SERIAL, "SB16: DSP v%u.%u detected\n", maj, min);

    outb(MIXER_PORT, 0x22);
    outb(MIXER_DATA, 0xCC);

    dsp_write(0xD1);
    return true;
}

void sb16_stop(void) {
    if (!detected) return;
    dsp_write(0xD0);
}

void sb16_play(const void *data, uint32_t len, uint32_t rate) {
    if (!detected || !data || len == 0 || len > 4096) return;

    paddr_t phys;
    if (!pmm_dma_alloc(&phys, 1)) {
        kprintf(PRINT_SERIAL, "SB16: DMA pool alloc failed\n");
        return;
    }
    uint8_t *dst = (uint8_t *)(vmm_hhdm_offset + phys);
    memcpy(dst, data, len);

    outb(DMA1_MASK, 0x05);
    outb(DMA1_FLIP, 0xFF);
    outb(DMA1_MODE, 0x58);
    uint32_t addr = (uint32_t)phys;
    uint32_t count = len - 1;
    outb(DMA1_PAGE, (uint8_t)(addr >> 16));
    outb(DMA1_ADDR, (uint8_t)(addr & 0xFF));
    outb(DMA1_ADDR, (uint8_t)((addr >> 8) & 0xFF));
    outb(DMA1_COUNT, (uint8_t)(count & 0xFF));
    outb(DMA1_COUNT, (uint8_t)((count >> 8) & 0xFF));
    outb(DMA1_MASK, 0x01);

    uint32_t tc = 65536 - (256000000 / rate);
    dsp_write(0x40);
    dsp_write((uint8_t)(tc >> 8));
    dsp_write((uint8_t)(tc & 0xFF));

    dsp_write(0xC0);
    dsp_write(0x00);
    dsp_write((uint8_t)(count & 0xFF));
    dsp_write((uint8_t)((count >> 8) & 0xFF));


}

void sb16_startup(void) {
    if (!sb16_init()) return;

    static uint8_t buf[4096];
    for (uint32_t i = 0; i < sizeof buf; i++) {
        buf[i] = ((i / 40) & 1) ? 200 : 56;
    }
    sb16_play(buf, sizeof buf, 8000);
}

void sb16_irq(struct isr_frame *frame) {
    (void)frame;
    inb(DSP_ACK16);
}
