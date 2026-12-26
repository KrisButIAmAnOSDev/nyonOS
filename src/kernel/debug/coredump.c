#include "kernel/debug/coredump.h"
#include "kernel/exec/elf.h"
#include "kernel/vfs/vfs.h"
#include "kernel/fs/fs.h"
#include "kernel/multitask/task.h"
#include "kernel/mm/vmm/vmm.h"
#include "kernel/mm/vmm/vmspace.h"
#include "arch/x86_64/idt/idt.h"
#include "kernel/kprintf/kprintf.h"
#include "kernel/lib/string.h"
#include "kernel/mm/heap/heap.h"
#include "abi/abi.h"

#define ELF_ET_CORE 4
#define ELF_PT_NOTE 4

typedef struct {
    uint32_t namesz;
    uint32_t descsz;
    uint32_t type;
} elf_note_hdr;

typedef struct {
    int32_t si_signo;
    int32_t si_code;
    int32_t si_errno;
    uint16_t pr_cursig;
    uint64_t pr_sigpend;
    uint64_t pr_sighold;
    int32_t pr_pid;
    int32_t pr_ppid;
    int32_t pr_pgrp;
    int32_t pr_sid;
    uint64_t pr_utime[2];
    uint64_t pr_stime[2];
    uint64_t pr_cutime[2];
    uint64_t pr_cstime[2];
    uint64_t pr_reg[27];
    int32_t pr_fpvalid;
} elf_prstatus;

#define NT_PRSTATUS 1
#define CORE_MAX_REGIONS 32

typedef struct {
    vaddr_t start;
    vaddr_t end;
    uint8_t prot;
} core_region;

static void put_reg(elf_prstatus *p, struct isr_frame *f) {
    p->pr_reg[0] = f->r15;
    p->pr_reg[1] = f->r14;
    p->pr_reg[2] = f->r13;
    p->pr_reg[3] = f->r12;
    p->pr_reg[4] = f->rbp;
    p->pr_reg[5] = f->rbx;
    p->pr_reg[6] = f->r11;
    p->pr_reg[7] = f->r10;
    p->pr_reg[8] = f->r9;
    p->pr_reg[9] = f->r8;
    p->pr_reg[10] = f->rax;
    p->pr_reg[11] = f->rcx;
    p->pr_reg[12] = f->rdx;
    p->pr_reg[13] = f->rsi;
    p->pr_reg[14] = f->rdi;
    p->pr_reg[15] = 0;
    p->pr_reg[16] = f->rip;
    p->pr_reg[17] = f->cs;
    p->pr_reg[18] = f->rflags;
    p->pr_reg[19] = f->rsp;
    p->pr_reg[20] = f->ss;
    p->pr_reg[21] = 0;
    p->pr_reg[22] = 0;
    p->pr_reg[23] = 0;
    p->pr_reg[24] = 0;
    p->pr_reg[25] = 0;
    p->pr_reg[26] = 0;
}

void core_dump(struct task *t, struct isr_frame *frame, int signal) {
    if (!t || !t->vs || !frame) return;

    char path[32];
    snprintf(path, sizeof path, "/test/core.%u", t->pid);

    fs_node_t node;
    int r = fs_create(path, &node, 0600, 0, 0);
    if (r == ABI_EEXIST) {
        if (!fs_lookup(path, &node)) return;
        fs_node_truncate(&node);
    } else if (r) {
        return;
    }

    core_region regions[CORE_MAX_REGIONS];
    uint32_t nregions = 0;
    for (size_t i = 0; i < t->vs->region_count && nregions < CORE_MAX_REGIONS; i++) {
        struct vm_region *reg = &t->vs->regions[i];
        if (reg->backing == VM_BACKING_NONE) continue;
        if (!reg->demand) {
            regions[nregions].start = reg->start;
            regions[nregions].end = reg->end;
            regions[nregions].prot = reg->prot;
            nregions++;
            continue;
        }
        /*
         * Demand reservations can be hundreds of megabytes of
         * untouched holes; dump only the pages that are present.
         */
        vaddr_t run_start = 0;
        bool in_run = false;
        for (vaddr_t va = reg->start; va < reg->end && nregions < CORE_MAX_REGIONS; va += PAGE_SIZE) {
            uint64_t e = vmm_query_in(t->vs->pml4, va);
            bool present = (e & PAGE_PRESENT) != 0;
            if (present && !in_run) {
                run_start = va;
                in_run = true;
            } else if (!present && in_run) {
                regions[nregions].start = run_start;
                regions[nregions].end = va;
                regions[nregions].prot = reg->prot;
                nregions++;
                in_run = false;
            }
        }
        if (in_run && nregions < CORE_MAX_REGIONS) {
            regions[nregions].start = run_start;
            regions[nregions].end = reg->end;
            regions[nregions].prot = reg->prot;
            nregions++;
        }
    }

    elf_note_hdr nh = { .namesz = 5, .descsz = sizeof(elf_prstatus), .type = NT_PRSTATUS };
    const char cname[4] = { 'C', 'O', 'R', 'E' };
    elf_prstatus ps;
    memset(&ps, 0, sizeof ps);
    ps.si_signo = signal;
    ps.pr_cursig = (uint16_t)signal;
    ps.pr_pid = (int32_t)t->pid;
    ps.pr_ppid = (int32_t)t->parent_pid;
    ps.pr_pgrp = (int32_t)t->pgid;
    ps.pr_sid = (int32_t)t->sid;
    put_reg(&ps, frame);

    size_t notesz = 12 + 5 + sizeof(elf_prstatus);
    notesz = (notesz + 3) & ~(size_t)3;
    size_t phoff = sizeof(elf64_header);
    size_t noteoff = phoff + (1 + nregions) * sizeof(elf64_phdr);
    size_t dataoff = noteoff + notesz;
    uint64_t off = dataoff;

    elf64_phdr phdrs[CORE_MAX_REGIONS + 1];
    uint32_t nph = 0;
    phdrs[nph].type = ELF_PT_NOTE;
    phdrs[nph].flags = 0;
    phdrs[nph].offset = noteoff;
    phdrs[nph].vaddr = 0;
    phdrs[nph].paddr = 0;
    phdrs[nph].filesz = notesz;
    phdrs[nph].memsz = notesz;
    phdrs[nph].align = 4;
    nph++;

    uint32_t pd[CORE_MAX_REGIONS];
    uint32_t pdi = 0;
    for (uint32_t i = 0; i < nregions; i++) {
        uint64_t sz = regions[i].end - regions[i].start;
        uint32_t flags = 0;
        if (regions[i].prot & VM_PROT_READ) flags |= ELF_PF_R;
        if (regions[i].prot & VM_PROT_WRITE) flags |= ELF_PF_W;
        if (regions[i].prot & VM_PROT_EXEC) flags |= ELF_PF_X;
        phdrs[nph].type = ELF_PT_LOAD;
        phdrs[nph].flags = flags;
        phdrs[nph].offset = off;
        phdrs[nph].vaddr = regions[i].start;
        phdrs[nph].paddr = 0;
        phdrs[nph].filesz = sz;
        phdrs[nph].memsz = sz;
        phdrs[nph].align = PAGE_SIZE;
        pd[pdi++] = (uint32_t)off;
        off += sz;
        nph++;
    }

    elf64_header eh;
    memset(&eh, 0, sizeof eh);
    eh.ident[0] = 0x7f; eh.ident[1] = 'E'; eh.ident[2] = 'L'; eh.ident[3] = 'F';
    eh.ident[4] = 2; eh.ident[5] = 1; eh.ident[6] = 1;
    eh.type = ELF_ET_CORE;
    eh.machine = 62;
    eh.version = 1;
    eh.phoff = phoff;
    eh.ehsize = sizeof(elf64_header);
    eh.phentsize = sizeof(elf64_phdr);
    eh.phnum = (uint16_t)nph;
    eh.shentsize = sizeof(elf64_phdr);

    uint32_t pos = 0;
    fs_node_write(&node, pos, &eh, sizeof eh); pos += sizeof eh;
    fs_node_write(&node, pos, phdrs, nph * sizeof(elf64_phdr)); pos += nph * sizeof(elf64_phdr);
    fs_node_write(&node, pos, &nh, sizeof nh); pos += sizeof nh;
    fs_node_write(&node, pos, cname, 5); pos += 5;
    while (pos & 3) { uint8_t z = 0; fs_node_write(&node, pos, &z, 1); pos++; }
    fs_node_write(&node, pos, &ps, sizeof ps); pos += sizeof ps;
    while (pos & 3) { uint8_t z = 0; fs_node_write(&node, pos, &z, 1); pos++; }

    uint8_t zeropage[PAGE_SIZE];
    memset(zeropage, 0, sizeof zeropage);
    uint8_t *cbuf = (uint8_t *)kmalloc(64 * 1024);
    uint32_t cfill = 0;
    uint32_t cdst = 0;
    for (uint32_t i = 0; i < nregions; i++) {
        uint64_t sz = regions[i].end - regions[i].start;
        uint64_t remain = sz;
        vaddr_t va = regions[i].start;
        uint32_t dst = pd[i];
        while (remain) {
            uint64_t e = vmm_query_in(t->vs->pml4, va);
            uint32_t chunk = remain < PAGE_SIZE ? (uint32_t)remain : PAGE_SIZE;
            const uint8_t *src = zeropage;
            if (e & PAGE_PRESENT) {
                paddr_t phys = e & VMM_PT_ADDR_MASK;
                src = (const uint8_t *)(vmm_hhdm_offset + phys);
            }
            if (cbuf) {
                if (!cfill) cdst = dst;
                memcpy(cbuf + cfill, src, chunk);
                cfill += chunk;
                if (cfill == 64 * 1024) {
                    fs_node_write(&node, cdst, cbuf, cfill);
                    cfill = 0;
                }
            } else {
                fs_node_write(&node, dst, (void *)src, chunk);
            }
            dst += chunk;
            va += chunk;
            remain -= chunk;
        }
    }
    if (cbuf) {
        if (cfill) fs_node_write(&node, cdst, cbuf, cfill);
        kfree(cbuf);
    }

    fs_sync();
    kprintf(PRINT_SERIAL, "COREDUMP: wrote %s (%u bytes, %u regions)\n", path, pos, nregions);
}
