#include "kernel/lib/string.h"
#include "kernel/mm/pagecache/pcache.h"
#include "vmspace.h"
#include "kernel/kprintf/kprintf.h"
#include "kernel/mm/pmm/pmm.h"
#include "kernel/sync/preempt.h"
#include "kernel/uaccess/uaccess.h"
#include "kernel/mm/heap/heap.h"
#include "kernel/mm/slab/slab.h"

static struct kmem_cache *vmspace_cache;

void vm_cache_init(void) {
    vmspace_cache = kmem_cache_create("vmspace", sizeof(struct vmspace), 16);
}

struct vmspace *vmspace_alloc(void) {
    if (!vmspace_cache) return NULL;
    struct vmspace *vs = (struct vmspace *)kmem_cache_alloc(vmspace_cache);
    if (vs) memset(vs, 0, sizeof(struct vmspace));
    return vs;
}

void vmspace_free(struct vmspace *vs) {
    if (vs) kmem_cache_free(vmspace_cache, vs);
}

bool vm_protect(struct vmspace *vs, vaddr_t addr, size_t pages, uint8_t prot) {
    if (!vs || pages == 0) return false;
    if (prot & ~(VM_PROT_READ | VM_PROT_WRITE | VM_PROT_EXEC)) return false;
    if ((prot & VM_PROT_WRITE) && !(prot & VM_PROT_READ)) return false;
    if ((prot & VM_PROT_WRITE) && (prot & VM_PROT_EXEC)) return false;
    vaddr_t end = addr + pages * PAGE_SIZE;
    if (end < addr) return false;
    bool any = false;
    preempt_disable();
    for (size_t i = 0; i < vs->region_count; i++) {
        struct vm_region *r = &vs->regions[i];
        if (end <= r->start || addr >= r->end) continue;
        if (prot & ~r->maxprot) { preempt_enable(); return false; }
    }
    for (size_t i = 0; i < vs->region_count; i++) {
        struct vm_region *r = &vs->regions[i];
        if (end <= r->start || addr >= r->end) continue;
        r->prot = prot;
        any = true;
    }
    preempt_enable();
    bool ok = vmm_protect(vs->pml4, addr, pages, prot);
    return ok || any;
}

uint64_t vm_flags_for(uint8_t prot) {
    uint64_t f = VMM_USER_EXEC_FLAGS;
    if (!(prot & VM_PROT_WRITE)) f &= ~PAGE_WRITE;
    return f;
}

static struct vm_region *region_slot(struct vmspace *vs) {
    if (vs->region_count >= VM_MAX_REGIONS) return NULL;
    return &vs->regions[vs->region_count++];
}

struct vmspace *vm_create(void) {
    struct vmspace *vs = vmspace_alloc();
    if (!vs) return NULL;

    vs->pml4 = vmm_create_address_space();
    if (!vs->pml4) { vmspace_free(vs); return NULL; }

    vs->refcount = 1;
    vs->region_count = 0;
    vs->stack_base = 0;
    vs->stack_bottom = 0;
    vs->stack_top = 0;
    vs->has_stack = false;
    return vs;
}

struct vmspace *vm_ref(struct vmspace *vs) {
    if (!vs) return NULL;
    __atomic_add_fetch(&vs->refcount, 1, __ATOMIC_ACQ_REL);
    return vs;
}

void vm_free_range(struct vmspace *vs, vaddr_t start, vaddr_t end) {
    if (!vs || !vs->pml4) return;
    if (start >= end) return;

    vaddr_t a = start & ~(PAGE_SIZE - 1);
    vaddr_t b = end & ~(PAGE_SIZE - 1);
    if (b <= a) return;

    size_t pages = (size_t)((b - a) / PAGE_SIZE);

    paddr_t frames[128];
    uint64_t flags[128];
    for (size_t off = 0; off < pages;) {
        size_t chunk = pages - off < 128 ? pages - off : 128;
        for (size_t i = 0; i < chunk; i++) {
            uint64_t entry = vmm_query_in(vs->pml4, a + (off + i) * PAGE_SIZE);
            frames[i] = (entry & PAGE_PRESENT) ? (entry & VMM_PT_ADDR_MASK) : 0;
            flags[i] = entry & (PAGE_SHAREDREF | PAGE_OWNED);
        }
        vmm_unmap_keep(vs->pml4, a + off * PAGE_SIZE, chunk);
        for (size_t i = 0; i < chunk; i++) {
            if (!frames[i]) continue;
            if (flags[i] & PAGE_SHAREDREF) {
                if (pmm_unshare_ref(frames[i])) pmm_free(frames[i], 1);
            } else if (flags[i] & PAGE_OWNED) {
                pmm_free(frames[i], 1);
            }
        }
        off += chunk;
    }
}

void vm_destroy(struct vmspace *vs) {
    if (!vs) return;
    if (__atomic_sub_fetch(&vs->refcount, 1, __ATOMIC_ACQ_REL) > 0) return;

    for (size_t i = 0; i < vs->region_count; i++) {
        struct vm_region *r = &vs->regions[i];
        if (r->backing == VM_BACKING_FILE && !r->demand)
            pcache_map_remove(r->start, (size_t)((r->end - r->start) / PAGE_SIZE));
    }

    if (vs->pml4) {
        vmm_destroy_address_space(vs->pml4);
        vs->pml4 = NULL;
    }

    vmspace_free(vs);
}

int vm_region_add(struct vmspace *vs, vaddr_t start, vaddr_t end, uint8_t prot, uint8_t backing) {
    if (!vs || start >= end) return -1;
    if ((start & (PAGE_SIZE - 1)) || (end & (PAGE_SIZE - 1))) return -1;
    if (prot & ~(VM_PROT_READ | VM_PROT_WRITE | VM_PROT_EXEC)) return -1;
    if ((prot & VM_PROT_WRITE) && (prot & VM_PROT_EXEC)) return -1;
    if ((prot & VM_PROT_WRITE) && !(prot & VM_PROT_READ)) return -1;

    for (size_t i = 0; i < vs->region_count; i++) {
        struct vm_region *r = &vs->regions[i];
        if (start < r->end && r->start < end) return -1;
    }

    spin_lock(&vs->lock);
    struct vm_region *slot = region_slot(vs);
    if (!slot) { spin_unlock(&vs->lock); return -1; }

    slot->start = start;
    slot->end = end;
    slot->prot = prot;
    slot->maxprot = 0xFF;
    slot->backing = backing;
    slot->mapped = true;
    slot->demand = false;
    spin_unlock(&vs->lock);
    return 0;
}

bool vm_region_remove(struct vmspace *vs, vaddr_t start, vaddr_t end) {
    if (!vs) return false;
    spin_lock(&vs->lock);
    for (size_t i = 0; i < vs->region_count; i++) {
        struct vm_region *r = &vs->regions[i];
        if (r->start == start && r->end == end) {
            vs->regions[i] = vs->regions[--vs->region_count];
            spin_unlock(&vs->lock);
            return true;
        }
    }
    spin_unlock(&vs->lock);
    return false;
}

int vm_region_remove_range(struct vmspace *vs, vaddr_t start, vaddr_t end) {
    if (!vs || start >= end) return -1;
    spin_lock(&vs->lock);
    for (size_t i = 0; i < vs->region_count;) {
        struct vm_region *r = &vs->regions[i];
        if (end <= r->start || start >= r->end) { i++; continue; }
        if (start <= r->start && end >= r->end) {
            *r = vs->regions[--vs->region_count];
            continue;
        }
        if (start > r->start && end < r->end) {
            if (vs->region_count >= VM_MAX_REGIONS) { spin_unlock(&vs->lock); return -1; }
            struct vm_region tail = *r;
            tail.start = end;
            r->end = start;
            vs->regions[vs->region_count++] = tail;
            i++;
            continue;
        }
        if (start > r->start) { r->end = start; i++; }
        else { r->start = end; i++; }
    }
    spin_unlock(&vs->lock);
    return 0;
}

bool vm_find_free(struct vmspace *vs, vaddr_t lo, vaddr_t hi, size_t bytes, vaddr_t *out) {
    if (!vs || !out || bytes == 0 || lo >= hi) return false;
    vaddr_t cur = lo;
    for (;;) {
        if (cur + bytes > hi || cur + bytes < cur) return false;
        bool clash = false;
        for (size_t i = 0; i < vs->region_count; i++) {
            struct vm_region *r = &vs->regions[i];
            if (cur < r->end && r->start < cur + bytes) {
                cur = r->end;
                clash = true;
                break;
            }
        }
        if (!clash) { *out = cur; return true; }
    }
}

struct vm_region *vm_region_find(struct vmspace *vs, vaddr_t addr) {
    if (!vs) return NULL;
    for (size_t i = 0; i < vs->region_count; i++) {
        struct vm_region *r = &vs->regions[i];
        if (addr >= r->start && addr < r->end) return r;
    }
    return NULL;
}

bool vm_commit_cow(struct vmspace *vs, vaddr_t vaddr, paddr_t phys, size_t pages, uint8_t prot) {
    if (!vs || !vs->pml4 || pages == 0) return false;
    if (vaddr & (PAGE_SIZE - 1) || phys & (PAGE_SIZE - 1)) return false;
    uint64_t flags = vm_flags_for(prot);
    flags &= ~PAGE_WRITE;
    flags |= PAGE_COW;
    return vmm_map_frames(vs->pml4, vaddr, phys, pages, flags,
                          (prot & VM_PROT_EXEC) != 0, false);
}

bool vm_commit(struct vmspace *vs, vaddr_t vaddr, paddr_t phys, size_t pages, uint8_t prot, bool owned) {
    if (!vs || !vs->pml4 || pages == 0) return false;
    if (vaddr & (PAGE_SIZE - 1) || phys & (PAGE_SIZE - 1)) return false;
    return vmm_map_frames(vs->pml4, vaddr, phys, pages, vm_flags_for(prot),
                          (prot & VM_PROT_EXEC) != 0, owned);
}

bool vm_map_anon(struct vmspace *vs, vaddr_t vaddr, size_t pages, uint8_t prot) {
    return vm_map_anon_zeroed(vs, vaddr, pages, prot, false);
}

bool vm_map_phys(struct vmspace *vs, vaddr_t vaddr, paddr_t phys, size_t pages, uint8_t prot) {
    if (!vs || !vs->pml4 || pages == 0) return false;
    if (vaddr & (PAGE_SIZE - 1) || phys & (PAGE_SIZE - 1)) return false;
    return vm_commit(vs, vaddr, phys, pages, prot, false);
}

bool vm_map_anon_zeroed(struct vmspace *vs, vaddr_t vaddr, size_t pages, uint8_t prot, bool zero) {
    if (!vs || !vs->pml4 || pages == 0) return false;

    for (size_t i = 0; i < pages; i++) {
        paddr_t phys;
        pmm_set_tag(PMM_TAG_USER);
        bool got = pmm_alloc(&phys, 1);
        pmm_set_tag(PMM_TAG_NONE);
        if (!got) return false;

        if (zero)
            memset((void *)(vmm_hhdm_offset + phys), 0, PAGE_SIZE);

        if (!vm_commit(vs, vaddr + i * PAGE_SIZE, phys, 1, prot, true)) {
            pmm_free(phys, 1);
            return false;
        }
    }

    struct vm_region *r = vm_region_find(vs, vaddr);
    if (r) r->mapped = true;
    return true;
}

bool vm_map_anon_demand(struct vmspace *vs, vaddr_t vaddr, size_t pages, uint8_t prot) {
    if (!vs || !vs->pml4 || pages == 0) return false;
    if (vaddr & (PAGE_SIZE - 1)) return false;
    struct vm_region *reg = vm_region_find(vs, vaddr);
    if (!reg) return false;
    reg->mapped = false;
    reg->demand = true;
    return true;
}

bool vm_fault_demand(struct vmspace *vs, vaddr_t addr) {
    if (!vs || !vs->pml4) return false;
    vaddr_t page = addr & ~(vaddr_t)(PAGE_SIZE - 1);
    struct vm_region *reg = vm_region_find(vs, page);
    if (!reg || !reg->demand) return false;
    if (!reg->prot) return false;

    uint64_t existing = vmm_query_in(vs->pml4, page);
    if (existing & PAGE_PRESENT) return false;

    paddr_t phys;
    pmm_set_tag(PMM_TAG_USER);
    bool got = pmm_alloc(&phys, 1);
    pmm_set_tag(PMM_TAG_NONE);
    if (!got) return false;
    memset((void *)(vmm_hhdm_offset + phys), 0, PAGE_SIZE);
    if (!vm_commit(vs, page, phys, 1, reg->prot, true)) {
        pmm_free(phys, 1);
        return (vmm_query_in(vs->pml4, page) & PAGE_PRESENT) != 0;
    }
    return true;
}

int vm_dontneed(struct vmspace *vs, vaddr_t addr, size_t pages) {
    if (!vs || !vs->pml4) return -1;
    size_t freed = 0;
    paddr_t frames[128];
    uint64_t flags[128];
    for (size_t off = 0; off < pages;) {
        size_t chunk = pages - off < 128 ? pages - off : 128;
        for (size_t i = 0; i < chunk; i++) {
            uint64_t e = vmm_query_in(vs->pml4, addr + (off + i) * PAGE_SIZE);
            frames[i] = (e & PAGE_PRESENT) ? (e & VMM_PT_ADDR_MASK) : 0;
            flags[i] = e & (PAGE_SHAREDREF | PAGE_OWNED);
        }
        vmm_unmap_keep(vs->pml4, addr + off * PAGE_SIZE, chunk);
        for (size_t i = 0; i < chunk; i++) {
            if (!frames[i]) continue;
            if (flags[i] & PAGE_SHAREDREF) {
                if (pmm_unshare_ref(frames[i])) pmm_free(frames[i], 1);
            } else if (flags[i] & PAGE_OWNED) {
                pmm_free(frames[i], 1);
            }
            freed++;
        }
        off += chunk;
    }
    struct vm_region *r = vm_region_find(vs, addr);
    if (r) r->demand = true;
    return (int)freed;
}

bool vm_grow_stack(struct vmspace *vs, vaddr_t addr) {
    if (!vs || !vs->has_stack) return false;
    if (addr >= vs->stack_base || addr < vs->stack_bottom) return false;

    vaddr_t page = addr & ~(vaddr_t)(PAGE_SIZE - 1);
    uint64_t entry = vmm_query_in(vs->pml4, page);
    if (entry & PAGE_PRESENT) return true;

    vaddr_t need = page;
    while (need > vs->stack_bottom) {
        vaddr_t prev = need - PAGE_SIZE;
        uint64_t e = vmm_query_in(vs->pml4, prev);
        if (e & PAGE_PRESENT) break;
        need = prev;
    }
    size_t pages = (size_t)((vs->stack_base - need) / PAGE_SIZE);
    if (pages == 0) return false;

    return vm_map_anon_zeroed(vs, need, pages, VM_PROT_READ | VM_PROT_WRITE, true);
}

bool vm_setup_stack(struct vmspace *vs) {
    if (!vs) return false;

    vs->stack_top = VM_STACK_TOP_VIRT;
    vs->stack_base = vs->stack_top - (size_t)VM_STACK_PAGES * PAGE_SIZE;
    vs->stack_bottom = vs->stack_base - (vaddr_t)VM_STACK_GUARD_PAGES * PAGE_SIZE;

    if (vm_region_add(vs, vs->stack_bottom, vs->stack_top, VM_PROT_READ | VM_PROT_WRITE, VM_BACKING_ANON) != 0)
        return false;

    if (!vm_map_anon_zeroed(vs, vs->stack_base, VM_STACK_PAGES, VM_PROT_READ | VM_PROT_WRITE, true))
        return false;

    vs->has_stack = true;
    return true;
}

static bool stack_copy_in(struct vmspace *vs, uint64_t dst_va, const void *src, size_t n) {
    const uint8_t *s = (const uint8_t *)src;
    while (n) {
        uint64_t pg = dst_va & ~(uint64_t)(PAGE_SIZE - 1);
        uint64_t e = vmm_query_in(vs->pml4, pg);
        if (!(e & PAGE_PRESENT)) return false;
        uint8_t *k = (uint8_t *)(vmm_hhdm_offset + (e & VMM_PT_ADDR_MASK));
        size_t off = (size_t)(dst_va - pg);
        size_t chunk = PAGE_SIZE - off;
        if (chunk > n) chunk = n;
        memcpy(k + off, s, chunk);
        s += chunk;
        dst_va += chunk;
        n -= chunk;
    }
    return true;
}

bool vm_stack_push_strings(struct vmspace *vs, const char **strs, size_t count,
                           const char **envp, size_t envc, const struct vm_auxv *aux, size_t auxc,
                           uint64_t *argc_out, uint64_t *stack_out, uint64_t *argv_out, uint64_t *auxv_out) {
    if (!vs || !vs->pml4 || !vs->has_stack) return false;
    if (count > VM_MAX_ARGV || envc > VM_MAX_ENVP || auxc > VM_MAX_AUXV) return false;

    uint64_t top_va = vs->stack_top;
    uint64_t floor_va = vs->stack_base;
    if (top_va - floor_va < 1024) return false;

    size_t words = 1 + count + 1 + envc + 1 + auxc * 2 + 2;
    if (words & 1) words++;
    uint64_t *argv_ptr = kmalloc(sizeof(uint64_t) * (count ? count : 1));
    uint64_t *envp_ptr = kmalloc(sizeof(uint64_t) * (envc ? envc : 1));
    uint64_t *stack = kmalloc(sizeof(uint64_t) * words);
    if (!argv_ptr || !envp_ptr || !stack) {
        if (argv_ptr) kfree(argv_ptr);
        if (envp_ptr) kfree(envp_ptr);
        if (stack) kfree(stack);
        return false;
    }
    memset(stack, 0, sizeof(uint64_t) * words);

    for (size_t i = 0; i < count; i++) {
        size_t sl = strlen(strs[i]);
        if (top_va - floor_va < sl + 16) goto fail;
        uint64_t dst = top_va - sl - 1;
        if (!stack_copy_in(vs, dst, strs[i], sl + 1)) goto fail;
        argv_ptr[i] = dst;
        top_va = dst & ~0x7ULL;
    }

    for (size_t i = 0; i < envc; i++) {
        size_t sl = strlen(envp[i]);
        if (top_va - floor_va < sl + 16) goto fail;
        uint64_t dst = top_va - sl - 1;
        if (!stack_copy_in(vs, dst, envp[i], sl + 1)) goto fail;
        envp_ptr[i] = dst;
        top_va = dst & ~0x7ULL;
    }

    top_va &= ~0xFULL;

    if (top_va - floor_va < words * 8 + 16) goto fail;

    uint64_t sp_va = top_va - words * 8;
    size_t w = 0;
    stack[w++] = count;
    memcpy(&stack[w], argv_ptr, count * sizeof(uint64_t));
    w += count;
    stack[w++] = 0;
    memcpy(&stack[w], envp_ptr, envc * sizeof(uint64_t));
    w += envc;
    stack[w++] = 0;
    for (size_t i = 0; i < auxc; i++) {
        stack[w++] = aux[i].type;
        stack[w++] = aux[i].value;
    }
    stack[w++] = 0;
    stack[w++] = 0;
    bool ok = stack_copy_in(vs, sp_va, stack, words * 8);
    if (ok) {
        if (argc_out) *argc_out = count;
        if (stack_out) *stack_out = sp_va;
        if (argv_out) *argv_out = sp_va + 8;
        if (auxv_out) *auxv_out = sp_va + (uint64_t)(1 + count + 1 + envc + 1) * 8;
    }
    kfree(argv_ptr);
    kfree(envp_ptr);
    kfree(stack);
    return ok;

fail:
    kfree(argv_ptr);
    kfree(envp_ptr);
    kfree(stack);
    return false;
}
