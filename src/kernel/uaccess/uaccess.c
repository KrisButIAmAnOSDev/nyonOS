#include "kernel/lib/string.h"
#include "uaccess.h"
#include "kernel/kprintf/kprintf.h"
#include "kernel/mm/vmm/vmm.h"
#include "kernel/mm/vmm/vmspace.h"
#include "kernel/multitask/task.h"
#include "arch/x86_64/idt/idt.h"
#include "arch/x86_64/cpu/cpu.h"
#include "kernel/sync/preempt.h"


extern void user_copy_bytes(void *dst, const void *src, size_t len);
extern void user_copy_str(char *dst, const char *src, size_t max);

extern char user_copy_bytes_lo[];
extern char user_copy_bytes_hi[];
extern char user_copy_str_lo[];
extern char user_copy_str_hi[];

static bool rip_in_copy_helper(uint64_t rip) {
    if (rip >= (uint64_t)(uintptr_t)user_copy_bytes_lo &&
        rip < (uint64_t)(uintptr_t)user_copy_bytes_hi) return true;
    if (rip >= (uint64_t)(uintptr_t)user_copy_str_lo &&
        rip < (uint64_t)(uintptr_t)user_copy_str_hi) return true;
    return false;
}

bool usermode_recover_copy(struct isr_frame *frame) {
    if (!*percpu_copy_active()) return false;
    if (!rip_in_copy_helper(frame->rip)) return false;

    percpu_copy_abort_set();

    frame->rip += 1;
    return true;
}

static inline void stac_if_needed(void) {
    if (cpu_smap_enabled()) __asm__ volatile("stac" ::: "memory");
}

static inline void clac_if_needed(void) {
    if (cpu_smap_enabled()) __asm__ volatile("clac" ::: "memory");
}

static struct task *ring3_task(void) {
    struct task *t = task_current();
    if (!t || !t->pml4) return NULL;
    return t;
}

/*
 * Kernel copies must not fail just because a demand page has not
 * been touched by user code yet; fault those pages in first.
 */
static void fault_in_range(struct task *t, uint64_t addr, size_t len) {
    if (!t || !t->vs || !t->pml4 || !len) return;

    vaddr_t first = (vaddr_t)addr & ~(vaddr_t)(PAGE_SIZE - 1);
    vaddr_t last = (vaddr_t)(addr + len - 1) & ~(vaddr_t)(PAGE_SIZE - 1);
    for (vaddr_t v = first;; v += PAGE_SIZE) {
        struct vm_region *r = vm_region_find(t->vs, v);
        if (r && r->demand && !(vmm_query_in(t->pml4, v) & PAGE_PRESENT))
            vm_fault_demand(t->vs, v);
        if (v == last) break;
    }
}

static bool do_copy(void *dst, const void *src, size_t len, bool src_is_user) {
    if (len == 0) return true;
    if (!dst || !src) return false;

    struct task *t = ring3_task();

    if (!t) {
        percpu_copy_begin();
        user_copy_bytes(dst, src, len);
        bool ok = percpu_copy_abort_get() == 0;
        percpu_copy_end();
        return ok;
    }

    uint64_t from = (uint64_t)(uintptr_t)src;
    uint64_t to = (uint64_t)(uintptr_t)dst;

    if (src_is_user) {
        if (!user_range_ok(from, len)) return false;
    } else if (from < USER_MAX && !user_range_ok(from, len)) {
        return false;
    }

    if (src_is_user) {
        if (to < USER_MAX && !user_range_ok(to, len)) return false;
    } else if (!user_range_ok(to, len)) {
        return false;
    }

    fault_in_range(t, src_is_user ? from : to, len);
    uint64_t user_addr = src_is_user ? from : to;
    if (user_addr < USER_MAX && !vmm_range_present_in(t->pml4, user_addr, len))
        return false;

    uint64_t rflags;
    __asm__ volatile("pushfq; pop %0" : "=r"(rflags) :: "memory");
    preempt_disable();
    stac_if_needed();
    __asm__ volatile("sti" ::: "memory");

    percpu_copy_begin();
    user_copy_bytes(dst, src, len);
    bool ok = percpu_copy_abort_get() == 0;
    percpu_copy_end();

    __asm__ volatile("cli" ::: "memory");
    clac_if_needed();
    if (rflags & 0x200) __asm__ volatile("sti" ::: "memory");
    preempt_enable();

    return ok;
}

bool copyin(void *dst, const void *src, size_t len) {
    return do_copy(dst, src, len, true);
}

bool copyout(void *dst, const void *src, size_t len) {
    return do_copy(dst, src, len, false);
}

bool copyinstr(char *dst, const char *src, size_t max) {
    if (!dst || !src || max == 0) return false;

    struct task *t = ring3_task();

    if (!t) {
        size_t i = strnlen(src, max);
        if (i >= max) return false;
        memcpy(dst, src, i);
        dst[i] = 0;
        return true;
    }

    if (!user_range_ok((uint64_t)(uintptr_t)src, 1)) return false;

    fault_in_range(t, (uint64_t)(uintptr_t)src, max);
    size_t first = PAGE_SIZE - ((uint64_t)(uintptr_t)src & (PAGE_SIZE - 1));
    if (first > max) first = max;
    if (!vmm_range_present_in(t->pml4, (vaddr_t)(uintptr_t)src, first))
        return false;

    uint64_t rflags;
    __asm__ volatile("pushfq; pop %0" : "=r"(rflags) :: "memory");
    preempt_disable();
    stac_if_needed();
    __asm__ volatile("sti" ::: "memory");

    percpu_copy_begin();
    user_copy_str(dst, src, max);
    bool aborted = percpu_copy_abort_get() != 0;
    percpu_copy_end();

    __asm__ volatile("cli" ::: "memory");
    clac_if_needed();
    if (rflags & 0x200) __asm__ volatile("sti" ::: "memory");
    preempt_enable();

    return !aborted;
}

size_t user_valid_range(const void *p, size_t len) {
    struct task *t = task_current();
    if (!t || !t->pml4) return 0;
    if (!user_range_ok((uint64_t)(uintptr_t)p, len)) return 0;
    fault_in_range(t, (uint64_t)(uintptr_t)p, len);
    if (!vmm_range_present_in(t->pml4, (vaddr_t)(uintptr_t)p, len)) return 0;
    return len;
}