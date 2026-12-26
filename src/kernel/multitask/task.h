#ifndef TASK_H
#define TASK_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include "kernel/mm/vmm/vmm.h"
#include "arch/x86_64/idt/idt.h"
#include "kernel/fd/fd.h"

#define TASK_MAX 256
#define TASK_STACK_PAGES 4
#define TASK_QUANTUM_TICKS 20
#define TASK_FRAME_GUARD 512
#define TASK_RFLAGS_IF 0x202
#define TASK_USER_STACK_PAGES 1
#define TASK_USER_STACK_VIRT 0x0000000040000000ULL
#define TASK_VFORK_STACK_LO  0x0000000020000000ULL
#define TASK_VFORK_STACK_HI  0x0000000040000000ULL
#define TASK_USER_CODE_VIRT  0x0000000000400000ULL

#define TASK_FXSAVE_BYTES 512
#define TASK_CPU_ANY 0xFFFFFFFFu

struct task {
    struct isr_frame *frame;
    struct isr_frame *syscall_frame;
    vaddr_t stack_base;
    vaddr_t stack_top;
    paddr_t user_stack_phys;
    vaddr_t user_stack_base;
    vaddr_t user_stack_top;
    paddr_t user_code_phys;
    vaddr_t user_code_base;
    size_t user_code_pages;
    struct page_table *pml4;
    struct vmspace *vs;
    struct mount_ns *mnt_ns;
    uint64_t exit_code;
    uint64_t fs_base;
    uint64_t brk_base;
    uint64_t brk_cur;
    bool in_use;
    bool zombie;
    bool blocked;
    bool stopped;
    uint8_t stop_signal;
    bool stop_reported;
    bool expect_fault;
    bool debug_log;
    bool copy_active;
    uint8_t fxsave[TASK_FXSAVE_BYTES] __attribute__((aligned(16)));
    uint32_t pid;
    uint32_t parent_pid;
    uint32_t tgid;
    bool is_thread;
    uint32_t pgid;
    uint32_t sid;
    uint32_t uid;
    uint32_t euid;
    uint32_t suid;
    uint32_t gid;
    uint32_t egid;
    uint32_t sgid;
    uint32_t groups[16];
    uint32_t ngroups;
    uint32_t umask;
    uint32_t pg_idx;
    uint32_t pg_next;
    uint32_t vfork_child;
    void *child_chan;
    void *vfork_chan;
    void *wait_chan;
    uint64_t wake_tick;
    volatile uint64_t wake_gen;
    uint64_t it_deadline;
    uint64_t it_interval;
    bool it_active;
    const char *name;
    char comm[16];
    struct fd_table fds;
    char cwd[FD_PATH_MAX];
    char rootdir[256];
    char *exe_path;
    uint32_t cpu;
    volatile bool running;
    uint64_t sig_pending;
    uint64_t sig_blocked;
    uint64_t sig_saved_blocked;
    uint64_t sig_act_handler[65];
    uint64_t sig_act_mask[65];
    uint32_t sig_act_flags[65];
    vaddr_t sig_frame_user;
    bool sig_in_handler;
    bool sig_terminate;
    uint8_t term_signal;
};

void task_init_creds(struct task *t);
void task_fpu_init_state(struct task *t);
void task_resume_asm(struct isr_frame *frame);
void task_init(void);
void task_register_idle(uint32_t cpu, struct task *t);
void task_adopt_idle(uint32_t cpu);
bool task_is_idle_current(uint32_t cpu);
void task_init_cpu(void);
struct task *task_spawn(const char *name, void (*entry)(void));
struct task *task_spawn_ring3(const char *name, paddr_t code_phys, size_t code_pages, vaddr_t code_virt, vaddr_t entry_rip, paddr_t shared_phys, vaddr_t shared_virt);
struct vmspace;
struct mount_ns;
struct task *task_spawn_thread(struct task *parent, const char *name, vaddr_t entry_rip, vaddr_t user_rsp, uint64_t fs_base);
struct task *task_spawn_fork(struct task *parent, const char *name, struct isr_frame *src, uint64_t fs_base, bool share_vm, bool clone_fds, uint32_t *tid_out, uint64_t stack_override);
struct task *task_spawn_vmspace(const char *name, struct vmspace *vs, vaddr_t entry_rip, vaddr_t user_rsp);
struct task *task_spawn_ring3_lent(const char *name, paddr_t code_phys, size_t code_pages, vaddr_t code_virt, vaddr_t entry_rip, paddr_t shared_phys, vaddr_t shared_virt);
void task_schedule(struct isr_frame *frame);
void task_yield(struct isr_frame *frame);
void task_sig_check(struct task *t, struct isr_frame *frame);
void smp_resched_handler(struct isr_frame *frame);
void task_set_init_pid(uint32_t pid);
void task_force_next_pid(uint32_t pid);
void task_exit(void);
void task_exit_code(uint64_t code);
void task_release_vfork_stack(struct task *t);
void task_block_current(uint64_t seen_seq);
uint64_t task_wake_seq(void);
void task_unblock_all(void);
bool task_wait(void *chan, uint64_t deadline);
uint64_t task_wait_gen(void);
uint64_t task_chan_epoch(void);
bool task_wait_epoch(void *chan, uint64_t deadline, uint64_t epoch);
bool task_wait_vfork_child(uint32_t child);
int task_wait_child(struct task *parent, int32_t want, int32_t *status_out, int32_t options);
int task_futex_wait(void *chan, uintptr_t uaddr, uint32_t expected, uint64_t deadline);
void task_wake_chan(void *chan);
unsigned task_wake_chan_n(void *chan, unsigned count);
void task_tick(uint64_t now);
void task_itimer_check(uint64_t now);
bool task_current_blocked(void);
bool task_sig_pending(void);
void task_reap_now(void);

struct task *task_current(void);
struct task *task_find_pid(uint32_t pid);
struct task *task_at(size_t i);
void task_set_exe_path(struct task *t, const char *path);
void task_set_comm(struct task *t, const char *name);
size_t task_stack_pages_used(void);
size_t task_count_live(void);
size_t task_user_frames(void);
void task_kill_pgrp(uint32_t pgid, int sig);
void task_signal_wake(struct task *t);
void task_signal_post(struct task *t, int sig);
bool task_in_pgrp(uint32_t pgid);
bool task_is_leader(uint32_t pid);
int task_set_pgid(uint32_t pid, uint32_t pgid);
bool task_pgrp_exists(uint32_t pgid);
bool task_pgrp_orphaned(uint32_t pgid);
void task_pgrp_join(struct task *t, uint32_t pgid, uint32_t sid);
struct task *task_find_zombie(uint32_t pid);
struct page_table *task_current_pml4(void);
void task_aspace_update(void);
uint64_t task_switch_count(void);

#endif
