#include "drivers/net/rtl8139.h"
#include "drivers/pci/pci.h"
#include "kernel/kprintf/kprintf.h"
#include "kernel/mm/pmm/pmm.h"
#include "kernel/mm/vmm/vmm.h"
#include "kernel/lib/string.h"
#include "arch/x86_64/idt/idt.h"
#include "arch/x86_64/acpi/acpi.h"
#include "kernel/sync/sync.h"

#define RTL_VENDOR 0x10EC
#define RTL_DEVICE 0x8139

#define RTL_MAC0    0x00
#define RTL_TSD0    0x10
#define RTL_TSAD0   0x20
#define RTL_RBSTART 0x30
#define RTL_CMD     0x37
#define RTL_CAPR    0x38
#define RTL_IMR     0x3C
#define RTL_ISR     0x3E
#define RTL_RCR     0x44
#define RTL_CONFIG1 0x52

#define CMD_RESET  0x10
#define CMD_RE     0x08
#define CMD_TE     0x04
#define CMD_BUFE   0x01
#define TSD_OWN    (1u << 13)
#define IMR_ROK    0x01
#define IMR_TOK    0x04
#define IMR_RER    0x02
#define IMR_TER    0x08
#define IMR_RXOVF  0x10
#define IMR_RXFIFO 0x20
#define IMR_LINK   0x40
#define ISR_ROK    0x01
#define ISR_TOK    0x04
#define RCR_WRAP   (1u << 7)

#define RX_BUF_SIZE 8192
#define RX_BUF_PAGES ((RX_BUF_SIZE + 16 + 4095) / 4096)
#define TX_BUF_SIZE 1792
#define TX_SLOTS 4

static inline void outb(uint16_t p, uint8_t v) { __asm__ volatile("outb %0,%1" : : "a"(v), "Nd"(p)); }
static inline void outw(uint16_t p, uint16_t v) { __asm__ volatile("outw %0,%1" : : "a"(v), "Nd"(p)); }
static inline void outl(uint16_t p, uint32_t v) { __asm__ volatile("outl %0,%1" : : "a"(v), "Nd"(p)); }
static inline uint8_t inb(uint16_t p) { uint8_t v; __asm__ volatile("inb %1,%0" : "=a"(v) : "Nd"(p)); return v; }
static inline uint16_t inw(uint16_t p) { uint16_t v; __asm__ volatile("inw %1,%0" : "=a"(v) : "Nd"(p)); return v; }
static inline uint32_t inl(uint16_t p) { uint32_t v; __asm__ volatile("inl %1,%0" : "=a"(v) : "Nd"(p)); return v; }

static uint16_t io_base;
static uint8_t irq_line;
static uint8_t mac[6];
static uint64_t rx_phys;
static volatile uint8_t *rx_buf;
static uint16_t rx_ptr;
static uint64_t tx_phys[TX_SLOTS];
static volatile uint8_t *tx_buf[TX_SLOTS];
static uint8_t tx_slot;
static bool ready;
static spinlock_t rtl_lock = SPINLOCK_INIT;

static void rtl_reset(void) {
    outb(io_base + RTL_CONFIG1, 0);
    outb(io_base + RTL_CMD, CMD_RESET);
    for (int i = 0; i < 100000 && (inb(io_base + RTL_CMD) & CMD_RESET); i++) { }
}

bool rtl8139_init(void) {
    pci_device_t *dev = (pci_device_t *)pci_find(RTL_VENDOR, RTL_DEVICE);
    if (!dev || !dev->bar_present[0]) return false;

    io_base = (uint16_t)(dev->bar_addr[0] & 0xFFF0);
    irq_line = dev->interrupt_line;

    uint16_t cmd = pci_config_read16(dev, PCI_HDR_COMMAND);
    pci_config_write16(dev, PCI_HDR_COMMAND, cmd | PCI_CMD_IO | PCI_CMD_MEMORY | PCI_CMD_MASTER);

    rtl_reset();

    for (int i = 0; i < 6; i++) mac[i] = inb(io_base + RTL_MAC0 + i);

    if (!pmm_alloc(&rx_phys, RX_BUF_PAGES)) return false;
    if (rx_phys >= 0x100000000ULL) { pmm_free(rx_phys, RX_BUF_PAGES); return false; }
    rx_buf = (volatile uint8_t *)(vmm_hhdm_offset + rx_phys);
    memset((void *)rx_buf, 0, RX_BUF_PAGES * PAGE_SIZE);
    rx_ptr = 0;
    outl(io_base + RTL_RBSTART, (uint32_t)rx_phys);
    outw(io_base + RTL_CAPR, 0xFFF0);

    for (int i = 0; i < TX_SLOTS; i++) {
        if (!pmm_alloc(&tx_phys[i], 1)) {
            for (int j = 0; j < i; j++) pmm_free(tx_phys[j], 1);
            pmm_free(rx_phys, RX_BUF_PAGES);
            return false;
        }
        if (tx_phys[i] >= 0x100000000ULL) {
            pmm_free(tx_phys[i], 1);
            for (int j = 0; j < i; j++) pmm_free(tx_phys[j], 1);
            pmm_free(rx_phys, RX_BUF_PAGES);
            return false;
        }
        tx_buf[i] = (volatile uint8_t *)(vmm_hhdm_offset + tx_phys[i]);
        outl(io_base + RTL_TSD0 + i * 4, TSD_OWN);
    }

    outw(io_base + RTL_ISR, 0xFFFF);
    outw(io_base + RTL_IMR, IMR_TOK | IMR_ROK | IMR_RER | IMR_TER |
                            IMR_RXOVF | IMR_RXFIFO | IMR_LINK);
    outb(io_base + RTL_CMD, CMD_RE | CMD_TE);
    outl(io_base + RTL_RCR, 0x7 | RCR_WRAP);
    outw(io_base + RTL_ISR, 0xFFFF);

    ready = true;
    kprintf(PRINT_SERIAL, "RTL8139: io=%x irq=%u mac=%02x:%02x:%02x:%02x:%02x:%02x\n",
            io_base, irq_line, mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    return true;
}

bool rtl8139_send(const void *data, uint32_t len) {
    if (!ready || !data || !len || len > TX_BUF_SIZE) return false;
    uint64_t flags;
    spin_lock_irqsave(&rtl_lock, &flags);
    for (uint32_t i = 0; i < TX_SLOTS; i++) {
        uint32_t slot = (tx_slot + i) % TX_SLOTS;
        uint32_t st = RTL_TSD0 + slot * 4;
        if (!(inl(io_base + st) & TSD_OWN)) continue;
        memcpy((void *)tx_buf[slot], data, len);
        outl(io_base + RTL_TSAD0 + slot * 4, (uint32_t)tx_phys[slot]);
        outl(io_base + st, len);
        tx_slot = (uint8_t)(slot + 1);
        spin_unlock_irqrestore(&rtl_lock, flags);
        return true;
    }
    spin_unlock_irqrestore(&rtl_lock, flags);
    return false;
}

extern void net_rx(const void *data, uint32_t len);

static bool rtl8139_rx_one(void) {
    uint8_t frame[1522];
    uint32_t len = 0;
    uint64_t flags;
    spin_lock_irqsave(&rtl_lock, &flags);
    if (!ready || (inb(io_base + RTL_CMD) & CMD_BUFE)) {
        spin_unlock_irqrestore(&rtl_lock, flags);
        return false;
    }
    uint16_t p = rx_ptr;
    uint16_t st = *(volatile uint16_t *)(rx_buf + p);
    uint16_t rawlen = *(volatile uint16_t *)(rx_buf + p + 2);
    if (!(st & 1) || rawlen < 18 || rawlen > 1522) {
        p = (uint16_t)((p + 4) & (RX_BUF_SIZE - 1));
        outw(io_base + RTL_CAPR, (uint16_t)(p - 16));
        rx_ptr = p;
        spin_unlock_irqrestore(&rtl_lock, flags);
        return true;
    }
    len = rawlen - 4;
    memcpy(frame, (const void *)(rx_buf + p + 4), len);
    p = (uint16_t)((p + 4 + ((rawlen + 3) & ~3u)) & (RX_BUF_SIZE - 1));
    outw(io_base + RTL_CAPR, (uint16_t)(p - 16));
    rx_ptr = p;
    spin_unlock_irqrestore(&rtl_lock, flags);
    net_rx(frame, len);
    return true;
}

void rtl8139_irq(struct isr_frame *frame) {
    (void)frame;
    if (!ready) return;
    for (int guard = 0; guard < 64; guard++) {
        uint16_t status;
        uint64_t flags;
        spin_lock_irqsave(&rtl_lock, &flags);
        status = inw(io_base + RTL_ISR);
        outw(io_base + RTL_ISR, status);
        spin_unlock_irqrestore(&rtl_lock, flags);
        if (!status) break;
        if (status & ISR_ROK) {
            for (int n = 0; n < 64; n++)
                if (!rtl8139_rx_one()) break;
        }
    }
}

void rtl8139_poll(void) {
    if (!ready) return;
    for (int n = 0; n < 64; n++)
        if (!rtl8139_rx_one()) break;
}

const uint8_t *rtl8139_mac(void) { return mac; }
bool rtl8139_ready(void) { return ready; }
uint8_t rtl8139_irq_line(void) { return irq_line; }
uint32_t rtl8139_rx_count(void) { return 0; }
uint32_t rtl8139_tx_count(void) { return tx_slot; }
