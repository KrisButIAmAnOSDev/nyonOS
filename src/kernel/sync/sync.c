#include "sync.h"
#include "kernel/kprintf/kprintf.h"
#include "kernel/panic/panic.h"
#include "drivers/serial/serial.h"
#include "arch/x86_64/cpu/cpu.h"

static const char *lock_names[LOCK_COUNT] = {
    "none", "fs_lock", "ata_lock", "sched_lock", "fd_lock", "pipe_lock",
    "heap_lock", "vmm_lock", "pmm_lock", "crypto_lock", "pcache_lock"
};

#define LOCK_SLEEPS_MASK ((1u << LOCK_FS) | (1u << LOCK_ATA) | \
                          (1u << LOCK_FD) | (1u << LOCK_PIPE) | (1u << LOCK_PCACHE) | \
                          (1u << LOCK_HEAP))

const char *lock_name(lock_id_t id) {
    if (id <= LOCK_NONE || id >= LOCK_COUNT) return "invalid";
    return lock_names[id];
}

void sync_init(void) {
    cpu_self()->held_mask = 0;
    cpu_self()->lock_depth = 0;
    preempt_init();
}

uint32_t sync_lock_depth(void) {
    return cpu_self()->lock_depth;
}

void vmm_shootdown_ack(void);

void spin_lock(spinlock_t *l) {
    preempt_disable();
    while (atomic_flag_test_and_set_explicit(&l->f, memory_order_acquire)) {
        vmm_shootdown_ack();
        preempt_enable();
        __builtin_ia32_pause();
        preempt_disable();
    }
}

void spin_unlock(spinlock_t *l) {
    atomic_flag_clear_explicit(&l->f, memory_order_release);
    preempt_enable();
}

void spin_lock_irqsave(spinlock_t *l, uint64_t *flags) {
    uint64_t f;
    __asm__ volatile("pushfq; pop %0; cli" : "=r"(f) :: "memory");
    if (flags) *flags = f;
    spin_lock(l);
}

void spin_unlock_irqrestore(spinlock_t *l, uint64_t flags) {
    spin_unlock(l);
    if (flags & 0x200) __asm__ volatile("sti" ::: "memory");
}

static void lock_panic(const char *what, lock_id_t a, lock_id_t b) {
    kprintf(PRINT_SERIAL, "lock ");
    kprintf(PRINT_SERIAL, "%s", lock_name(a));
    if (b != LOCK_NONE) {
        kprintf(PRINT_SERIAL, " vs ");
        kprintf(PRINT_SERIAL, "%s", lock_name(b));
    }
    kprintf(PRINT_SERIAL, ": ");
    kprintf(PRINT_SERIAL, "%s", what);
    kprintf(PRINT_SERIAL, "\n");
    panic_assert("lock invariant violated");
}

void lock_acquire(lock_id_t id, spinlock_t *l) {
    uint32_t bit = 1u << id;
    uint64_t flags = 0;
    bool irq_off = !(LOCK_SLEEPS_MASK & bit);

    if (irq_off) __asm__ volatile("pushfq; pop %0; cli" : "=r"(flags) :: "memory");

    struct percpu *s = cpu_self();

    if (s->held_mask & bit) {
        lock_panic("recursive acquire, already held by this task", id, LOCK_NONE);
    }

    for (int j = id + 1; j < LOCK_COUNT; j++) {
        if (s->held_mask & (1u << j)) {
            lock_panic("acquired an outer lock while holding an inner one", id, (lock_id_t)j);
        }
    }

    if (s->lock_depth >= LOCK_MAX_DEPTH) {
        lock_panic("nested deeper than LOCK_MAX_DEPTH", id, LOCK_NONE);
    }

    spin_lock(l);
    s->lock_flags[s->lock_depth] = flags;
    s->held_mask |= bit;
    s->lock_depth++;
}

void lock_release(lock_id_t id, spinlock_t *l) {
    uint32_t bit = 1u << id;
    struct percpu *s = cpu_self();

    if (!(s->held_mask & bit)) {
        lock_panic("release of a lock this task does not hold", id, LOCK_NONE);
    }

    s->held_mask &= ~bit;
    s->lock_depth--;
    uint64_t flags = s->lock_flags[s->lock_depth];

    spin_unlock(l);
    if (!(LOCK_SLEEPS_MASK & bit) && (flags & 0x200)) __asm__ volatile("sti" ::: "memory");
}
