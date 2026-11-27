#include "ioapic.h"
#include "arch/x86_64/cpu/cpu.h"
#include "kernel/kprintf/kprintf.h"
#include "kernel/mm/vmm/vmm.h"
#include "kernel/sync/sync.h"

#define IOAPIC_REG_ID      0x00
#define IOAPIC_REG_VER     0x01
#define IOAPIC_REG_RTE     0x10

#define IOAPIC_DELIVERY_FIXED  0x0000
#define IOAPIC_DEST_PHYSICAL   0x0000
#define IOAPIC_POLARITY_LOW    0x2000
#define IOAPIC_TRIGGER_LEVEL   0x8000
#define IOAPIC_MASKED          0x10000

#define ISA_IRQS 16
#define IDT_FIRST_IRQ 32
#define MAX_IOAPICS 8
#define MAX_PINS 256

struct ioapic {
    volatile uint32_t *mem;
    uint32_t gsi_base;
    uint32_t gsi_max;
    uint8_t id;
    bool present;
};

struct pin_state {
    uint32_t low;
    uint32_t high;
    bool configured;
    bool level;
};

static struct ioapic ioapics[MAX_IOAPICS];
static uint32_t ioapic_count;
static struct acpi_override_info *saved_overrides;
static struct pin_state pins[MAX_PINS];
static bool irq_level[ISA_IRQS];
static spinlock_t ioapic_lock = SPINLOCK_INIT;

static inline void outb(uint16_t port, uint8_t val) {
    __asm__ volatile("outb %0, %1" : : "a"(val), "Nd"(port));
}

static void imcr_apic_mode(void) {
    outb(0x70, 0x01);
    outb(0x71, 0x01);
}

static inline uint32_t ioapic_read(struct ioapic *io, uint32_t reg) {
    io->mem[0] = reg;
    return io->mem[4];
}

static inline void ioapic_write(struct ioapic *io, uint32_t reg, uint32_t value) {
    io->mem[0] = reg;
    io->mem[4] = value;
}

static uint32_t override_gsi(uint8_t source) {
    if (!saved_overrides) return source;
    for (uint32_t i = 0; i < saved_overrides->count; i++) {
        if (saved_overrides->entries[i].source == source)
            return saved_overrides->entries[i].gsi;
    }
    return source;
}

static uint16_t override_flags(uint8_t source) {
    if (!saved_overrides) return 0;
    for (uint32_t i = 0; i < saved_overrides->count; i++) {
        if (saved_overrides->entries[i].source == source)
            return saved_overrides->entries[i].flags;
    }
    return 0;
}

static struct ioapic *ioapic_for_gsi(uint32_t gsi) {
    for (uint32_t i = 0; i < ioapic_count; i++) {
        struct ioapic *io = &ioapics[i];
        if (io->present && gsi >= io->gsi_base && gsi <= io->gsi_base + io->gsi_max)
            return io;
    }
    return 0;
}

bool ioapic_available(void) {
    return ioapic_count > 0;
}

static void pin_commit(uint32_t gsi) {
    struct ioapic *io = ioapic_for_gsi(gsi);
    if (!io || gsi >= MAX_PINS || !pins[gsi].configured) return;
    uint32_t idx = gsi - io->gsi_base;
    ioapic_write(io, IOAPIC_REG_RTE + idx * 2 + 1, pins[gsi].high);
    ioapic_write(io, IOAPIC_REG_RTE + idx * 2, pins[gsi].low);
    ioapic_read(io, IOAPIC_REG_RTE + idx * 2);
}

void ioapic_set_mask(uint8_t irq, bool masked, struct acpi_override_info *overrides) {
    (void)overrides;
    uint32_t gsi = override_gsi(irq);
    if (gsi >= MAX_PINS || !pins[gsi].configured) return;
    uint64_t flags;
    spin_lock_irqsave(&ioapic_lock, &flags);
    if (masked) pins[gsi].low |= IOAPIC_MASKED;
    else pins[gsi].low &= ~IOAPIC_MASKED;
    pin_commit(gsi);
    spin_unlock_irqrestore(&ioapic_lock, flags);
}

bool ioapic_irq_is_level(uint8_t irq) {
    return irq < ISA_IRQS && irq_level[irq];
}

void ioapic_route_irq(uint8_t irq, uint8_t apic_id, struct acpi_override_info *overrides) {
    (void)overrides;
    uint32_t gsi = override_gsi(irq);
    if (gsi >= MAX_PINS || !pins[gsi].configured) return;
    uint64_t flags;
    spin_lock_irqsave(&ioapic_lock, &flags);
    pins[gsi].high = ((uint32_t)apic_id & 0xF) << 24;
    pin_commit(gsi);
    spin_unlock_irqrestore(&ioapic_lock, flags);
}

void ioapic_balance_irqs(void) {
    if (!ioapic_available()) return;
    uint32_t ncpu = cpu_count();
    if (ncpu < 2) return;

    uint64_t iflags;
    spin_lock_irqsave(&ioapic_lock, &iflags);
    uint32_t next = 0;
    for (uint8_t irq = 0; irq < ISA_IRQS; irq++) {
        if (irq == 0 || irq == 2) continue;
        uint32_t gsi = override_gsi(irq);
        if (gsi >= MAX_PINS || !pins[gsi].configured) continue;
        if (pins[gsi].low & IOAPIC_MASKED) continue;

        uint8_t apic_id = (uint8_t)cpu_lapic_id(next % ncpu);
        pins[gsi].high = ((uint32_t)apic_id & 0xF) << 24;
        pin_commit(gsi);
        kprintf(PRINT_SERIAL, "IOAPIC: irq %u (gsi %u) -> cpu%u apic%u\n",
                irq, gsi, next % ncpu, apic_id);
        next++;
    }
    spin_unlock_irqrestore(&ioapic_lock, iflags);
}

void ioapic_init(uint64_t hhdm, struct acpi_ioapic_info *acpi_ioapics,
                 struct acpi_override_info *overrides, uint32_t bsp_apic_id) {
    if (!acpi_ioapics || acpi_ioapics->count == 0) return;
    saved_overrides = overrides;

    uint32_t n = acpi_ioapics->count;
    if (n > MAX_IOAPICS) n = MAX_IOAPICS;

    for (uint32_t i = 0; i < n; i++) {
        uint64_t phys = acpi_ioapics->addresses[i];
        vaddr_t virt = hhdm + phys;
        if (!vmm_map(virt, phys, 1, PAGE_PRESENT | PAGE_WRITE | PAGE_PCD)) {
            kprintf(PRINT_SERIAL, "IOAPIC%u: failed to map %llx\n", i, (unsigned long long)phys);
            continue;
        }

        struct ioapic *io = &ioapics[ioapic_count];
        io->mem = (volatile uint32_t *)virt;
        io->gsi_base = acpi_ioapics->gsi_bases[i];
        io->id = (uint8_t)(ioapic_read(io, IOAPIC_REG_ID) >> 24);
        uint32_t ver = ioapic_read(io, IOAPIC_REG_VER);
        io->gsi_max = (ver >> 16) & 0xFF;
        io->present = true;
        ioapic_count++;

        kprintf(PRINT_SERIAL, "IOAPIC%u: id=%u ver=%u gsi %u..%u at %llx\n",
                i, io->id, ver & 0xFF, io->gsi_base, io->gsi_base + io->gsi_max,
                (unsigned long long)phys);

        uint32_t entries = io->gsi_max + 1;
        if (entries > 256) entries = 256;
        for (uint32_t e = 0; e < entries; e++) {
            uint32_t gsi = io->gsi_base + e;
            ioapic_write(io, IOAPIC_REG_RTE + e * 2 + 1, 0x00000000);
            ioapic_write(io, IOAPIC_REG_RTE + e * 2, IOAPIC_MASKED);
            if (gsi < MAX_PINS) {
                pins[gsi].low = IOAPIC_MASKED;
                pins[gsi].high = 0;
                pins[gsi].level = false;
                pins[gsi].configured = true;
            }
        }
    }

    if (ioapic_count == 0) return;
    imcr_apic_mode();

    uint32_t timer_gsi = override_gsi(0);

    for (uint8_t irq = 0; irq < ISA_IRQS; irq++) {
        if (irq == 2) continue;
        uint32_t gsi = override_gsi(irq);
        struct ioapic *io = ioapic_for_gsi(gsi);
        if (!io || gsi >= MAX_PINS) continue;

        uint16_t flags = override_flags(irq);
        uint32_t low = (uint32_t)(IDT_FIRST_IRQ + irq);
        low |= IOAPIC_DELIVERY_FIXED | IOAPIC_DEST_PHYSICAL;
        if ((flags & 0x3) == 0x3) low |= IOAPIC_POLARITY_LOW;
        if ((flags & 0xC) == 0xC) low |= IOAPIC_TRIGGER_LEVEL;
        if (gsi != timer_gsi) low |= IOAPIC_MASKED;

        pins[gsi].low = low;
        pins[gsi].high = ((uint32_t)bsp_apic_id & 0xF) << 24;
        pins[gsi].level = (flags & 0xC) == 0xC;
        irq_level[irq] = pins[gsi].level;
        pins[gsi].configured = true;
        pin_commit(gsi);

        if (gsi != irq)
            kprintf(PRINT_SERIAL, "IOAPIC: ISA irq %u -> gsi %u vec %u%s\n",
                    irq, gsi, low & 0xFF, (low & IOAPIC_MASKED) ? " masked" : "");
    }
}
