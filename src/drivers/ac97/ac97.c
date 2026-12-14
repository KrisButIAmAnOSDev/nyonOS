#include "drivers/ac97/ac97.h"
#include "drivers/pci/pci.h"
#include "kernel/kprintf/kprintf.h"
#include "arch/x86_64/pit/pit.h"
#include "kernel/mm/pmm/pmm.h"
#include "kernel/mm/vmm/vmm.h"
#include "kernel/mm/vmm/vmspace.h"
#include "kernel/lib/string.h"
#include "arch/x86_64/idt/idt.h"
#include "kernel/fd/fd.h"
#include "kernel/multitask/task.h"
#include "kernel/uaccess/uaccess.h"

#define NAM_RESET     0x00
#define NAM_MASTER_VOL 0x02
#define NAM_PCM_VOL   0x18
#define NAM_EXT_CAP   0x28
#define NAM_EXT_CTRL  0x2A
#define NAM_PCM_RATE  0x2C

#define NABM_GLOBAL_CTRL 0x2C
#define NABM_BDL_BASE 0x00
#define NABM_LVI     0x05
#define NABM_STATUS  0x06
#define NABM_CONTROL 0x0B
#define NABM_BOX     0x10

#define AUDIO_BUFSZ 98304

static uint16_t nam_base, nabm_base;
static bool detected = false;
static paddr_t audio_phys, bdl_phys, status_phys;
static uint32_t hw_pos;
static uint32_t cur_rate = 44100;
static bool playing = false;

struct audio_status {
    volatile uint32_t hw_ptr;
    volatile uint32_t appl_ptr;
};

static inline void outb(uint16_t p, uint8_t v) { __asm__ volatile("outb %0,%1" : : "a"(v), "Nd"(p)); }
static inline void outw(uint16_t p, uint16_t v) { __asm__ volatile("outw %0,%1" : : "a"(v), "Nd"(p)); }
static inline void outl(uint16_t p, uint32_t v) { __asm__ volatile("outl %0,%1" : : "a"(v), "Nd"(p)); }
static inline uint8_t inb(uint16_t p) { uint8_t v; __asm__ volatile("inb %1,%0" : "=a"(v) : "Nd"(p)); return v; }
static inline uint16_t inw(uint16_t p) { uint16_t v; __asm__ volatile("inw %1,%0" : "=a"(v) : "Nd"(p)); return v; }

static void alloc_dma(void) {
    if (audio_phys) return;
    if (!pmm_dma_alloc(&audio_phys, AUDIO_BUFSZ / PAGE_SIZE)) {
        kprintf(PRINT_SERIAL, "AC97: audio buffer alloc failed\n");
        return;
    }
    if (!pmm_dma_alloc(&bdl_phys, 1)) {
        kprintf(PRINT_SERIAL, "AC97: BDL alloc failed\n");
        pmm_free(audio_phys, AUDIO_BUFSZ / PAGE_SIZE);
        audio_phys = 0;
        return;
    }
    if (!pmm_dma_alloc(&status_phys, 1)) {
        kprintf(PRINT_SERIAL, "AC97: status alloc failed\n");
        pmm_free(bdl_phys, 1);
        bdl_phys = 0;
        pmm_free(audio_phys, AUDIO_BUFSZ / PAGE_SIZE);
        audio_phys = 0;
        return;
    }
    uint32_t *bdl = (uint32_t *)(vmm_hhdm_offset + bdl_phys);
    memset(bdl, 0, PAGE_SIZE);
    bdl[0] = (uint32_t)audio_phys;
    bdl[1] = (AUDIO_BUFSZ / 2) | 0xC0000000u;
    struct audio_status *st = (struct audio_status *)(vmm_hhdm_offset + status_phys);
    st->hw_ptr = 0;
    st->appl_ptr = 0;
}

bool ac97_init(void) {
    pci_device_t *dev = (pci_device_t *)pci_find_class(0x04, 0x01);
    if (!dev) dev = (pci_device_t *)pci_find(0x8086, 0x2415);
    if (!dev) return false;

    pci_enable_busmaster(dev);
    nam_base = (uint16_t)(dev->bar_addr[0] & 0xFFF0);
    nabm_base = (uint16_t)(dev->bar_addr[1] & 0xFFF0);
    kprintf(PRINT_SERIAL, "AC97: PCI %02x:%02x NAM=%x NABM=%x irq=%u\n",
            dev->bus, dev->slot, nam_base, nabm_base, dev->interrupt_line);

    outl(nabm_base + NABM_GLOBAL_CTRL, 3);
    pit_sleep(1);
    outw(nam_base + NAM_RESET, 1);
    pit_sleep(1);
    outw(nam_base + NAM_MASTER_VOL, 0);
    outw(nam_base + NAM_PCM_VOL, 0);
    if (inw(nam_base + NAM_EXT_CAP) & 1) {
        outw(nam_base + NAM_EXT_CTRL, 1);
        outw(nam_base + NAM_PCM_RATE, (uint16_t)cur_rate);
    }
    alloc_dma();
    detected = audio_phys && bdl_phys && status_phys;
    void *ops = 0, *obj = 0;
    ac97_get_ops(&ops, &obj);
    kobject_init((struct kobject *)obj, KOBJ_TYPE_ANY,
                 FD_RIGHT_READ | FD_RIGHT_WRITE, (const struct kobject_ops *)ops);
    return true;
}

static void ac97_start_hw(void) {
    outb(nabm_base + NABM_BOX + NABM_CONTROL, 0x02);
    for (int i = 0; i < 100000 && (inb(nabm_base + NABM_BOX + NABM_CONTROL) & 2); i++) { }
    outl(nabm_base + NABM_BOX + NABM_BDL_BASE, (uint32_t)bdl_phys & 0xFFFFFFF8u);
    outb(nabm_base + NABM_BOX + NABM_LVI, 0);
    outw(nabm_base + NABM_BOX + NABM_STATUS, 0x1C);
    outb(nabm_base + NABM_BOX + NABM_CONTROL, 0x0D);
    playing = true;
}

static void ac97_stop_hw(void) {
    outb(nabm_base + NABM_BOX + NABM_CONTROL, 0);
    playing = false;
}

void ac97_irq(struct isr_frame *frame) {
    (void)frame;
    if (!detected || !nabm_base || !status_phys) return;
    outw(nabm_base + NABM_BOX + NABM_STATUS, 0x1C);
    struct audio_status *st = (struct audio_status *)(vmm_hhdm_offset + status_phys);
    st->hw_ptr = (st->hw_ptr + AUDIO_BUFSZ / 2) % AUDIO_BUFSZ;
    hw_pos = st->hw_ptr;
}

static int ac97_ioctl(struct kobject *o, unsigned req, uint64_t arg, struct task *t) {
    (void)o; (void)t;
    if (!detected || !audio_phys) return -22;
    switch (req) {
        case AUDIO_SETPARAMS: {
            struct audio_params p;
            if (!copyin(&p, (const void *)arg, sizeof(p))) return -14;
            if (p.rate == 0 || p.rate > 48000 || p.channels != 2 || p.format != 16) return -22;
            cur_rate = p.rate;
            if (inw(nam_base + NAM_EXT_CAP) & 1)
                outw(nam_base + NAM_PCM_RATE, (uint16_t)cur_rate);
            return 0;
        }
        case AUDIO_START:
            if (!playing) ac97_start_hw();
            return 0;
        case AUDIO_STOP:
            ac97_stop_hw();
            return 0;
        case AUDIO_GETPOS:
            if (!copyout((void *)arg, &hw_pos, sizeof(hw_pos))) return -14;
            return 0;
        case AUDIO_GETCAPS: {
            uint32_t caps = 48000;
            if (!copyout((void *)arg, &caps, sizeof(caps))) return -14;
            return 0;
        }
        default: return -22;
    }
}

static int ac97_mmap(struct kobject *o, uint64_t hint, uint64_t len, uint8_t prot, uint64_t *out) {
    (void)o;
    if (!detected || !audio_phys) return -22;
    if (len == 0 || len > AUDIO_BUFSZ) return -22;
    struct task *t = task_current();
    if (!t || !t->vs) return -22;
    vaddr_t base = 0;
    if (!vm_find_free(t->vs, 0x10000000, 0x40000000, len, &base)) return -12;
    size_t pages = (size_t)((len + PAGE_SIZE - 1) / PAGE_SIZE);
    uint64_t flags = VMM_USER_FLAGS;
    if (!(prot & VM_PROT_WRITE)) flags &= ~PAGE_WRITE;
    if (!vmm_map_frames(t->vs->pml4, base, audio_phys, pages, flags,
                        !!(prot & VM_PROT_EXEC), false))
        return -12;
    if (vm_region_add(t->vs, base, base + pages * PAGE_SIZE, prot, VM_BACKING_PHYS) != 0) {
        vmm_unmap_from(t->vs->pml4, base, pages);
        return -12;
    }
    *out = base;
    return 0;
}

static const struct kobject_ops ac97_ops = {
    .ioctl = ac97_ioctl,
    .mmap = ac97_mmap,
};

static struct kobject ac97_kobj;

bool ac97_device_ready(void) { return detected && audio_phys != 0; }

void ac97_get_ops(void **ops_out, void **obj_out) {
    *ops_out = (void *)&ac97_ops;
    *obj_out = (void *)&ac97_kobj;
}

void ac97_startup(void) {
    ac97_init();
}
