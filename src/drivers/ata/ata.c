#include "kernel/lib/string.h"
#include "ata.h"
#include "kernel/kprintf/kprintf.h"
#include "arch/x86_64/pic/pic.h"
#include "arch/x86_64/pit/pit.h"
#include "kernel/sync/sync.h"
#include "drivers/pci/pci.h"
#include "kernel/mm/vmm/vmm.h"
#include "arch/x86_64/idt/idt.h"
#include "arch/x86_64/ioapic/ioapic.h"
#include "kernel/multitask/task.h"

#define ATA_IO_PRIMARY   0x1F0
#define ATA_IO_SECONDARY 0x170

#define REG_DATA       0
#define REG_ERR        1
#define REG_SECTOR_CNT 2
#define REG_LBA_LOW    3
#define REG_LBA_MID    4
#define REG_LBA_HIGH   5
#define REG_DRIVE_HEAD 6
#define REG_STATUS     7

#define DEVCTL(base) ((base) + 0x206)
#define DEVCTL_LBA   0x40

#define ST_BSY  0x80
#define ST_DRDY 0x40
#define ST_DF   0x20
#define ST_DRQ  0x08
#define ST_ERR  0x01

#define ATA_APPEAR_MS     100ULL
#define ATA_SPIN_LIMIT    20000000ULL
#define ATA_RESET_SPINS   2000000ULL

#define ERR_AMNF  0x01
#define ERR_TK0NF 0x02
#define ERR_ABRT  0x04
#define ERR_MCR   0x08
#define ERR_IDNF  0x10
#define ERR_MC    0x20
#define ERR_UNC   0x40
#define ERR_BBK   0x80

#define CMD_READ     0x20
#define CMD_WRITE    0x30
#define CMD_IDENTIFY 0xEC
#define CMD_NATIVE_MAX 0xF8
#define CMD_FLUSH    0xE7

#define READY_TIMEOUT_MS 5000
#define DRQ_TIMEOUT_MS   500
#define SPINUP_TIMEOUT_MS 30000

static inline void outb(uint16_t port, uint8_t val) {
    __asm__ volatile("outb %0, %1" : : "a"(val), "Nd"(port) : "memory");
}

static inline uint8_t inb(uint16_t port) {
    uint8_t val;
    __asm__ volatile("inb %1, %0" : "=a"(val) : "Nd"(port));
    return val;
}

static inline void outw(uint16_t port, uint16_t val) {
    __asm__ volatile("outw %0, %1" : : "a"(val), "Nd"(port) : "memory");
}

static inline uint16_t inw(uint16_t port) {
    uint16_t val;
    __asm__ volatile("inw %1, %0" : "=a"(val) : "Nd"(port));
    return val;
}

static inline void outl(uint16_t port, uint32_t val) {
    __asm__ volatile("outl %0, %1" : : "a"(val), "Nd"(port));
}

static inline uint32_t inl(uint16_t port) {
    uint32_t val;
    __asm__ volatile("inl %1, %0" : "=a"(val) : "Nd"(port));
    return val;
}

static inline void poll_backoff(uint64_t spins) {
    (void)spins;
    __asm__ volatile("pause" ::: "memory");
}

/*
 * Port reads trap out of the VM under KVM; halt for the next
 * interrupt instead of spinning on them.
 */
static inline void poll_hlt(void) {
    uint64_t flags;
    __asm__ volatile("pushfq; pop %0" : "=r"(flags) :: "memory");
    if (flags & 0x200)
        __asm__ volatile("sti; hlt" ::: "memory");
}

static inline void io_wait(void) {
    outb(0x80, 0);
}

static spinlock_t ata_lock = SPINLOCK_INIT;

static ata_drive_t drives[ATA_MAX_DRIVES];
static int drive_count = 0;

struct ata_prd {
    uint32_t addr;
    uint16_t count;
    uint16_t eot;
};

static struct ata_prd dma_prd[64] __attribute__((aligned(8)));
static uint16_t bm_base;
static char ata_dma_chan;
static volatile bool ata_dma_done;

static void ata_irq_handler(struct isr_frame *frame) {
    (void)frame;
    if (bm_base) {
        if (inb(bm_base + 2) & 4u) {
            outb(bm_base + 2, 4);
            (void)inb(ATA_IO_PRIMARY + REG_STATUS);
            ata_dma_done = true;
        }
        if (inb(bm_base + 10) & 4u) {
            outb(bm_base + 10, 4);
            (void)inb(ATA_IO_SECONDARY + REG_STATUS);
            ata_dma_done = true;
        }
    }
    task_wake_chan(&ata_dma_chan);
}

static ata_error_t last_error = ATA_OK;
static char last_detail[48];

static bool fail(ata_error_t err) {
    last_error = err;
    return false;
}

static void detail(const char *s) {
    size_t n = strnlen(s, sizeof(last_detail) - 1);
    memcpy(last_detail, s, n);
    last_detail[n] = 0;
}

static void decode_err(uint8_t reg) {
    static const struct {
        uint8_t bit;
        const char *msg;
    } errs[] = {
        { ERR_UNC, "uncorrectable data" },
        { ERR_BBK, "bad block" },
        { ERR_IDNF, "id not found" },
        { ERR_MC, "media changed" },
        { ERR_MCR, "media change requested" },
        { ERR_ABRT, "command aborted" },
        { ERR_TK0NF, "track 0 not found" },
        { ERR_AMNF, "address mark not found" },
    };

    const char *s = NULL;
    for (size_t i = 0; i < sizeof(errs) / sizeof(errs[0]); i++) {
        if (reg & errs[i].bit) { s = errs[i].msg; break; }
    }
    if (!s) s = reg ? "unknown" : "none";

    char buf[48];
    snprintf(buf, sizeof buf, "%s (%02X)", s, (unsigned)reg);
    detail(buf);
}

static uint16_t port_for(int index) {
    return (index < 2) ? ATA_IO_PRIMARY : ATA_IO_SECONDARY;
}

static uint8_t head_for(int index) {
    return (index & 1) ? 0xF0 : 0xE0;
}

static uint8_t status_of(uint16_t base) {
    return inb(base + REG_STATUS);
}

static bool wait_status(uint16_t base, uint8_t want, uint64_t timeout_ms) {
    uint64_t deadline = pit_get_ticks() + timeout_ms;
    uint64_t spins = 0;
    for (;;) {
        uint8_t status = status_of(base);

        if (!(status & ST_BSY)) {
            if (status & (ST_ERR | ST_DF)) {
                decode_err(inb(base + REG_ERR));
                return fail(ATA_EIO);
            }
            if (status & want) return true;
        }

        if (pit_get_ticks() >= deadline || ++spins > ATA_SPIN_LIMIT) {
            detail("status timeout");
            return fail(ATA_ETIMEOUT);
        }
        if ((spins & 0x1FFF) == 0)
            poll_hlt();
        else
            poll_backoff(spins);
    }
}

static void select_drive(uint16_t base, uint8_t sel) {
    outb(base + REG_DRIVE_HEAD, sel);
    io_wait();
    (void)status_of(base);
}

static void zero_task_file(uint16_t base) {
    for (int i = 0; i < 5; i++) outb(base + REG_SECTOR_CNT + i, 0);
    io_wait();
}

static void reset_channel(uint16_t base) {
    outb(DEVCTL(base), 0x04);
    for (int i = 0; i < 8; i++) io_wait();
    outb(DEVCTL(base), 0x00);
    for (int i = 0; i < 8; i++) io_wait();

    for (uint64_t i = 0; i < ATA_RESET_SPINS; i++) {
        uint8_t s = status_of(base);
        if (s == 0xFF) break;
        if (!(s & ST_BSY)) break;
        io_wait();
    }
}

static bool recover(uint16_t base) {
    reset_channel(base);
    return true;
}

static void trim_trailing(char *s, int last) {
    for (int i = last; i >= 0 && s[i] == ' '; i--) s[i] = 0;
}

static void swap_words(char *dst, const uint16_t *src, int words) {
    for (int i = 0; i < words; i++) {
        dst[i * 2]     = (char)(src[i] >> 8);
        dst[i * 2 + 1] = (char)(src[i] & 0xFF);
    }
}



static bool ata_read_identify_block(uint16_t base, uint16_t *data) {
    if (!wait_status(base, ST_DRQ, DRQ_TIMEOUT_MS)) return false;

    for (int i = 0; i < 256; i++) data[i] = inw(base + REG_DATA);
    io_wait();

    return wait_status(base, ST_DRDY, READY_TIMEOUT_MS);
}

static bool ata_native_max(uint16_t base, uint64_t *out_max) {
    uint16_t data[256];

    uint8_t devctl = inb(DEVCTL(base));
    outb(DEVCTL(base), devctl | DEVCTL_LBA);
    io_wait();

    zero_task_file(base);
    outb(base + REG_STATUS, CMD_NATIVE_MAX);
    io_wait();

    bool ok = ata_read_identify_block(base, data);

    outb(DEVCTL(base), devctl & (uint8_t)~DEVCTL_LBA);
    io_wait();

    if (!ok) return false;

    *out_max = ((uint64_t)data[100]) | ((uint64_t)data[101] << 16) |
               ((uint64_t)data[102] << 32) | ((uint64_t)data[103] << 48);

    return true;
}

static bool ata_identify(int index) {
    uint16_t base = port_for(index);

    reset_channel(base);
    select_drive(base, head_for(index));

    uint8_t st = status_of(base);
    {
        uint64_t deadline = pit_get_ticks() + ATA_APPEAR_MS;
        while (st == 0x00 && pit_get_ticks() < deadline) {
            io_wait();
            st = status_of(base);
        }
    }
    if (st == 0xFF || st == 0x00) return fail(ATA_ENODEV);

    if (st & ST_BSY) {
        if (!wait_status(base, ST_DRDY, SPINUP_TIMEOUT_MS)) {
            reset_channel(base);
            if (!wait_status(base, ST_DRDY, READY_TIMEOUT_MS)) return fail(ATA_ETIMEOUT);
        }
    }

    zero_task_file(base);
    outb(base + REG_STATUS, CMD_IDENTIFY);
    io_wait();

    uint8_t mid = inb(base + REG_LBA_MID);
    uint8_t hi  = inb(base + REG_LBA_HIGH);

    if ((mid == 0x14 && hi == 0xEB) || (mid == 0x69 && hi == 0x96) ||
        (mid == 0x3C && hi == 0xC3)) {
        drives[index].present = true;
        drives[index].atapi = true;
        return false;
    }

    uint16_t data[256];
    if (!ata_read_identify_block(base, data)) return false;

    ata_drive_t *d = &drives[index];
    d->present = true;
    d->atapi = false;

    swap_words(d->serial, &data[10], 10);
    swap_words(d->model, &data[27], 20);
    d->serial[20] = 0;
    d->model[40] = 0;
    trim_trailing(d->serial, 19);
    trim_trailing(d->model, 39);

    d->lba48 = (data[83] & (1u << 10)) != 0;

    {
        uint16_t wdma = data[63];
        uint16_t udma = data[88];
        uint8_t mode = 0;
        bool have = false;
        if (wdma & 0x04u) { mode = 0x02; have = true; }
        else if (wdma & 0x02u) { mode = 0x01; have = true; }
        else if (wdma & 0x01u) { mode = 0x00; have = true; }
        else if (udma & 0x04u) { mode = 0x22; have = true; }
        else if (udma & 0x02u) { mode = 0x21; have = true; }
        else if (udma & 0x01u) { mode = 0x20; have = true; }
        if (have) {
            d->dma_candidate = true;
            d->dma_mode = mode;
        }
    }

    uint64_t cap28 = (uint64_t)data[60] | ((uint64_t)data[61] << 16);
    uint64_t cap48 = ((uint64_t)data[100]) | ((uint64_t)data[101] << 16) |
                     ((uint64_t)data[102] << 32) | ((uint64_t)data[103] << 48);

    d->sectors = (d->lba48 && cap48) ? cap48 : cap28;
    d->lba48_sectors = d->sectors;

    if (d->lba48) {
        uint64_t native = 0;
        if (ata_native_max(base, &native) && native && native < ATA_MAX_LBA28) {
            d->sectors = native;
            d->lba48_sectors = native;
        }
    }

    return true;
}

static void ata_probe_size(int index, ata_drive_t *d) {
    static uint8_t buf[512];
    uint64_t reported = d->sectors;

    if (!d->present || d->atapi || !reported) return;

    uint64_t good = 0;
    uint64_t bad = ATA_MAX_LBA28;

    for (uint64_t step = reported; step < ATA_MAX_LBA28;) {
        uint64_t prev = d->sectors;
        d->sectors = step;
        bool ok = ata_read_sectors(index, (uint32_t)(step - 1), 1, buf);
        d->sectors = prev;
        if (!ok) {
            bad = step;
            break;
        }
        good = step;
        step = step < 4096 ? step * 2 : step + (step / 2);
    }

    if (bad == ATA_MAX_LBA28 && good == 0) {
        d->sectors = reported;
        return;
    }

    if (bad == ATA_MAX_LBA28) bad = good + 1;

    while (good + 1 < bad) {
        uint64_t mid = good + (bad - good) / 2;
        uint64_t prev = d->sectors;
        d->sectors = mid;
        bool ok = ata_read_sectors(index, (uint32_t)(mid - 1), 1, buf);
        d->sectors = prev;
        if (ok) good = mid;
        else bad = mid;
    }

    if (good == 0) return;

    d->sectors = good;
    d->lba48_sectors = good;

    if (good != reported) {
        kprintf(PRINT_SERIAL, "ATA: drive %d identify said %llu, probe says %llu sectors\n",
                index, (unsigned long long)reported, (unsigned long long)good);
    }
}

bool ata_init(void) {
    lock_acquire(LOCK_ATA, &ata_lock);

    drive_count = 0;
    last_error = ATA_OK;
    detail("");

    irq_install(14, ata_irq_handler);
    irq_install(15, ata_irq_handler);
    if (ioapic_available()) {
        ioapic_set_mask(14, false, NULL);
        ioapic_set_mask(15, false, NULL);
    } else {
        pic_clear_mask(14);
        pic_clear_mask(15);
    }

    for (int i = 0; i < ATA_MAX_DRIVES; i++) {
        bool ok = ata_identify(i);
        if (ok) drive_count++;
    }

    lock_release(LOCK_ATA, &ata_lock);

    for (int i = 0; i < ATA_MAX_DRIVES; i++) ata_probe_size(i, &drives[i]);

    return drive_count > 0;
}

ata_drive_t *ata_get_drive(int index) {
    if (index < 0 || index >= ATA_MAX_DRIVES) return NULL;
    return &drives[index];
}

int ata_drive_count(void) {
    return drive_count;
}

static bool ata_pio(uint16_t base, uint8_t sel, uint8_t cmd, uint32_t lba, uint16_t count, void *buf, bool writing) {
    if (((uint64_t)buf & 1) != 0) return fail(ATA_EALIGN);

    select_drive(base, sel);

    uint8_t regs[5];
    regs[0] = (uint8_t)count;
    regs[1] = (uint8_t)(lba & 0xFF);
    regs[2] = (uint8_t)((lba >> 8) & 0xFF);
    regs[3] = (uint8_t)((lba >> 16) & 0xFF);
    regs[4] = sel;
    for (int i = 0; i < 5; i++) outb(base + REG_SECTOR_CNT + i, regs[i]);
    io_wait();
    outb(base + REG_STATUS, cmd);
    io_wait();

    uint16_t *data = (uint16_t *)buf;

    for (uint16_t s = 0; s < count; s++) {
        if (!wait_status(base, ST_DRQ, DRQ_TIMEOUT_MS)) {
            recover(base);
            return false;
        }

        uint16_t *word = data + s * (ATA_SECTOR_SIZE / 2);
        uint16_t nwords = ATA_SECTOR_SIZE / 2;
        if (writing) {
            __asm__ volatile("rep outsw" :: "S"(word), "c"(nwords), "d"(base + REG_DATA)
                             : "memory");
        } else {
            __asm__ volatile("rep insw" : "+D"(word), "+c"(nwords) : "d"(base + REG_DATA)
                             : "memory");
        }
        io_wait();
    }

    if (!wait_status(base, ST_DRDY, READY_TIMEOUT_MS)) {
        recover(base);
        return false;
    }

    return true;
}

static bool bm_tried;

/*
 * ata_init runs before pci_init, so the busmaster base is only
 * discoverable on first use after enumeration.
 */
static bool bm_lazy_init(void) {
    if (bm_base) return true;
    if (bm_tried) return false;
    if (pci_device_count() == 0) return false;
    bm_tried = true;
    const pci_device_t *ide = pci_find_class(0x01, 0x01);
    if (!ide || !ide->bar_present[4] || !ide->bar_is_io[4]) return false;
    bm_base = (uint16_t)(ide->bar_addr[4] & ~3u);
    pci_enable_busmaster((pci_device_t *)ide);
    return bm_base != 0;
}

static bool dma_enable_drive(int drive) {
    ata_drive_t *d = &drives[drive];
    if (!d->dma_candidate || d->dma_ok) return d->dma_ok;
    uint16_t base = port_for(drive);
    select_drive(base, head_for(drive));
    if (!wait_status(base, ST_DRDY, READY_TIMEOUT_MS)) return false;
    outb(base + REG_ERR, 0x03);
    outb(base + REG_SECTOR_CNT, d->dma_mode);
    io_wait();
    outb(base + REG_STATUS, 0xEF);
    io_wait();
    if (!wait_status(base, ST_DRDY, READY_TIMEOUT_MS)) return false;
    d->dma_ok = true;
    kprintf(PRINT_SERIAL, "ATA: drive %d DMA mode 0x%02x enabled (bm=0x%x)\n",
            drive, d->dma_mode, bm_base);
    return true;
}

/*
 * Physical address of a kernel mapping. The HHDM offset does not
 * apply to kernel-image addresses, and those may be huge pages.
 */
static paddr_t ata_virt_phys(uint64_t va) {
    struct page_table *t = kernel_pml4;
    int top = vmm_5level ? 5 : 4;
    for (int level = top; level >= 1; level--) {
        int shift = (level - 1) * 9 + 12;
        uint64_t e = t->entries[(va >> shift) & 511];
        if (!(e & PAGE_PRESENT)) return 0;
        if (level == 1) return (paddr_t)((e & VMM_PT_ADDR_MASK) | (va & 0xFFFULL));
        if (e & (1ULL << 7)) {
            if (level == 3) return (paddr_t)((e & 0x000FFFFFC0000000ULL) | (va & 0x3FFFFFFFULL));
            if (level == 2) return (paddr_t)((e & 0x000FFFFFFFE00000ULL) | (va & 0x1FFFFFULL));
            return 0;
        }
        t = (struct page_table *)(vmm_hhdm_offset + (e & VMM_PT_ADDR_MASK));
    }
    return 0;
}

static bool ata_dma(uint16_t base, uint8_t sel_head, int channel, bool writing,
                    uint32_t lba, uint16_t count, void *buf) {
    if (!bm_base) return fail(ATA_ENODEV);
    uint16_t bm = (uint16_t)(bm_base + channel * 8);
    uint8_t *p = (uint8_t *)buf;
    uint32_t done = 0;

    while (done < count) {
        uint16_t chunk = (uint16_t)(count - done);
        if (chunk > 64) chunk = 64;

        uint8_t *cur = p + (uint32_t)done * ATA_SECTOR_SIZE;
        uint32_t remain = (uint32_t)chunk * ATA_SECTOR_SIZE;
        int nprd = 0;
        while (remain) {
            uint32_t page_left = 4096u - (uint32_t)((uint64_t)cur & 4095u);
            uint32_t n = remain < page_left ? remain : page_left;
            dma_prd[nprd].addr = (uint32_t)ata_virt_phys((uint64_t)cur);
            dma_prd[nprd].count = (uint16_t)n;
            dma_prd[nprd].eot = 0;
            nprd++;
            cur += n;
            remain -= n;
        }
        dma_prd[nprd - 1].eot = (uint16_t)(1u << 15);

        outb(bm, (uint8_t)(inb(bm) & ~1u));
        outb((uint16_t)(bm + 2), 0x06);
        ata_dma_done = false;
        outl((uint16_t)(bm + 4), (uint32_t)ata_virt_phys((uint64_t)dma_prd));
        outb(bm, writing ? 0 : 8);

        uint8_t sel = (uint8_t)((sel_head & 0xF0) | (((lba + done) >> 24) & 0x0F));
        select_drive(base, sel);
        uint32_t l = lba + done;
        uint8_t regs[5];
        regs[0] = (uint8_t)chunk;
        regs[1] = (uint8_t)(l & 0xFF);
        regs[2] = (uint8_t)((l >> 8) & 0xFF);
        regs[3] = (uint8_t)((l >> 16) & 0xFF);
        regs[4] = sel;
        for (int i = 0; i < 5; i++) outb(base + REG_SECTOR_CNT + i, regs[i]);
        io_wait();
        outb(base + REG_STATUS, writing ? 0xCA : 0xC8);
        io_wait();

        outb(bm, (uint8_t)(inb(bm) | 1u));

        uint64_t deadline = pit_get_ticks() + 2000;
        uint64_t spins = 0;
        bool dma_err = false;
        uint8_t fail_st = 0;
        int fail_why = 0;
        for (;;) {
            uint64_t seen = task_chan_epoch();
            uint8_t st = inb((uint16_t)(bm + 2));
            if (st & 2u) { dma_err = true; fail_st = st; fail_why = 1; break; }
            /*
             * piix3 keeps the active bit set until the start bit
             * is cleared; completion is signalled by the
             * interrupt bit instead.
             */
            if (ata_dma_done || (st & 4u) || !(st & 1u)) break;
            if (pit_get_ticks() >= deadline) {
                detail("dma timeout");
                dma_err = true;
                fail_st = st;
                fail_why = 2;
                break;
            }
            spins++;
            if (spins <= 5000)
                poll_backoff(spins);
            else
                task_wait_epoch(&ata_dma_chan, deadline, seen);
        }
        outb(bm, (uint8_t)(inb(bm) & ~1u));
        if (dma_err) {
            static bool dma_fail_reported;
            if (!dma_fail_reported) {
                dma_fail_reported = true;
                kprintf(PRINT_SERIAL, "ATA: DMA fail why=%d bmstat=0x%x now=0x%x atastat=0x%x err=0x%x spins=%llu\n",
                        fail_why, fail_st, inb((uint16_t)(bm + 2)), status_of(base),
                        inb(base + REG_ERR), (unsigned long long)spins);
            }
            detail("dma error");
            recover(base);
            return fail(ATA_EIO);
        }
        if (!wait_status(base, ST_DRDY, READY_TIMEOUT_MS)) return false;

        done += chunk;
    }
    return true;
}

static bool ata_flush(uint16_t base, uint8_t sel) {
    select_drive(base, sel);
    (void)wait_status(base, ST_DRDY, READY_TIMEOUT_MS);
    zero_task_file(base);
    outb(base + REG_STATUS, CMD_FLUSH);
    io_wait();
    return wait_status(base, ST_DRDY, READY_TIMEOUT_MS);
}

bool ata_flush_sectors(int drive) {
    if (drive < 0 || drive >= ATA_MAX_DRIVES || !drives[drive].present) return fail(ATA_ENODEV);
    if (drives[drive].atapi) return fail(ATA_EATAPI);

    lock_acquire(LOCK_ATA, &ata_lock);
    bool ok = ata_flush(port_for(drive), head_for(drive));
    lock_release(LOCK_ATA, &ata_lock);
    return ok;
}

static bool transfer(int drive, uint32_t lba, uint16_t count, void *buf, bool writing) {
    if (drive < 0 || drive >= ATA_MAX_DRIVES) return fail(ATA_EINVAL);
    if (!drives[drive].present) return fail(ATA_ENODEV);
    if (drives[drive].atapi) return fail(ATA_EATAPI);
    if (count == 0 || buf == NULL) return fail(ATA_EINVAL);
    if ((uint64_t)lba + count > ATA_MAX_LBA28) return fail(ATA_ERANGE);
    if ((uint64_t)lba + count > drives[drive].sectors) return fail(ATA_ERANGE);
    if (writing && lba + (uint64_t)count > drives[drive].sectors) return fail(ATA_ERANGE);

    uint16_t base = port_for(drive);
    uint8_t *p = (uint8_t *)buf;
    uint32_t done = 0;
    bool ok = true;

    lock_acquire(LOCK_ATA, &ata_lock);

    while (done < count) {
        uint16_t n = count - done;
        if (n > ATA_MAX_CHUNK) n = ATA_MAX_CHUNK;

        uint8_t sel = head_for(drive) | (uint8_t)(((lba + done) >> 24) & 0x0F);
        void *dst = p + (uint32_t)done * ATA_SECTOR_SIZE;

        if (drives[drive].dma_candidate && !drives[drive].dma_ok) {
            if (bm_lazy_init()) dma_enable_drive(drive);
        }
        if (drives[drive].dma_ok && bm_base) {
            ok = ata_dma(base, head_for(drive), drive >= 2 ? 1 : 0, writing, lba + done, n, dst);
            if (!ok) {
                drives[drive].dma_ok = false;
                recover(base);
                ok = ata_pio(base, sel, writing ? CMD_WRITE : CMD_READ, lba + done, n, dst, writing);
            }
        } else {
            ok = ata_pio(base, sel, writing ? CMD_WRITE : CMD_READ, lba + done, n, dst, writing);
        }
        if (!ok) break;
        done += n;
    }

    lock_release(LOCK_ATA, &ata_lock);
    return ok;
}

bool ata_read_sectors(int drive, uint32_t lba, uint16_t count, void *buf) {
    return transfer(drive, lba, count, buf, false);
}

bool ata_write_sectors(int drive, uint32_t lba, uint16_t count, const void *buf) {
    return transfer(drive, lba, count, (void *)(uintptr_t)buf, true);
}

ata_error_t ata_last_error(void) {
    return last_error;
}

const char *ata_error_name(ata_error_t err) {
    switch (err) {
        case ATA_OK: return "ok";
        case ATA_EINVAL: return "invalid argument";
        case ATA_ENODEV: return "no such device";
        case ATA_EATAPI: return "not a disk";
        case ATA_ERANGE: return "out of range";
        case ATA_ETIMEOUT: return "timeout";
        case ATA_EIO: return "io error";
        case ATA_EALIGN: return "misaligned buffer";
    }
    return "unknown";
}

const char *ata_error_detail(void) {
    return last_detail;
}
