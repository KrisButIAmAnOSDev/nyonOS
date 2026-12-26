#include "kernel/lib/string.h"
#include "kernel/fd/fd.h"
#include "kernel/fd/pidfd.h"
#include "kernel/mm/heap/heap.h"
#include "kernel/sync/sync.h"
#include "kernel/multitask/task.h"
#include "abi/abi.h"

#define PIDFD_MAX 128

struct pidfd {
    struct kobject obj;
    uint32_t pid;
    bool exited;
};

static struct pidfd *pidfd_table[PIDFD_MAX];
static spinlock_t pidfd_lock = SPINLOCK_INIT;

static int pidfd_close(struct kobject *o) {
    struct pidfd *pf = (struct pidfd *)o;
    uint64_t flags;
    spin_lock_irqsave(&pidfd_lock, &flags);
    for (uint32_t i = 0; i < PIDFD_MAX; i++) {
        if (pidfd_table[i] == pf) {
            pidfd_table[i] = NULL;
            break;
        }
    }
    spin_unlock_irqrestore(&pidfd_lock, flags);
    return 0;
}

static bool pidfd_poll_ready(struct kobject *o, uint16_t events,
                             uint16_t *revents) {
    (void)events;
    struct pidfd *pf = (struct pidfd *)o;
    if (!pf->exited) return false;
    *revents |= ABI_POLLIN | ABI_POLLHUP;
    return true;
}

static const struct kobject_ops pidfd_ops = {
    .close = pidfd_close,
    .poll_ready = pidfd_poll_ready,
};

int pidfd_open(int pid, uint32_t flags) {
    if (pid <= 0) return FD_EINVAL;
    if (flags & ~ABI_O_NONBLOCK) return FD_EINVAL;
    struct task *self = task_current();
    if (!self) return FD_EINVAL;
    struct task *target = task_find_pid((uint32_t)pid);
    if (!target) return FD_ESRCH;

    struct pidfd *pf = (struct pidfd *)kmalloc(sizeof(struct pidfd));
    if (!pf) return FD_ENOMEM;
    memset(pf, 0, sizeof *pf);
    pf->pid = (uint32_t)pid;
    kobject_init(&pf->obj, KOBJ_PIDFD,
                 FD_RIGHT_READ | FD_RIGHT_WRITE | FD_RIGHT_DUP, &pidfd_ops);

    uint64_t irq;
    spin_lock_irqsave(&pidfd_lock, &irq);
    int slot = -1;
    for (uint32_t i = 0; i < PIDFD_MAX; i++) {
        if (!pidfd_table[i]) {
            pidfd_table[i] = pf;
            slot = (int)i;
            break;
        }
    }
    spin_unlock_irqrestore(&pidfd_lock, irq);
    if (slot < 0) {
        kobject_put(&pf->obj);
        return FD_ENOSPC;
    }

    uint16_t fflags = (flags & ABI_O_NONBLOCK) ? FD_FLAG_NONBLOCK : 0;
    int fd = fd_alloc(self, &pf->obj,
                      FD_RIGHT_READ | FD_RIGHT_WRITE | FD_RIGHT_DUP, fflags);
    kobject_put(&pf->obj);
    return fd;
}

int pidfd_send_signal(int fd, int sig, uint32_t flags) {
    if (flags) return FD_EINVAL;
    if (sig < 0 || sig >= 65) return FD_EINVAL;
    struct task *self = task_current();
    if (!self) return FD_EINVAL;
    struct kobject *o = fd_get_checked(self, fd, KOBJ_PIDFD, FD_RIGHT_WRITE);
    if (!o) return FD_EBADF;
    struct pidfd *pf = (struct pidfd *)o;

    uint64_t irq;
    spin_lock_irqsave(&pidfd_lock, &irq);
    if (pf->exited) {
        spin_unlock_irqrestore(&pidfd_lock, irq);
        kobject_put(o);
        return FD_ESRCH;
    }
    struct task *t = task_find_pid(pf->pid);
    if (!t) {
        pf->exited = true;
        spin_unlock_irqrestore(&pidfd_lock, irq);
        poll_notify();
        kobject_put(o);
        return FD_ESRCH;
    }
    bool allowed = self->euid == 0 || self->euid == t->uid ||
                   self->euid == t->euid || self->uid == t->uid ||
                   self->uid == t->euid;
    if (!allowed) {
        spin_unlock_irqrestore(&pidfd_lock, irq);
        kobject_put(o);
        return FD_EPERM;
    }
    if (sig) task_signal_post(t, sig);
    spin_unlock_irqrestore(&pidfd_lock, irq);
    kobject_put(o);
    return 0;
}

void pidfd_notify_exit(uint32_t pid) {
    bool any = false;
    uint64_t irq;
    spin_lock_irqsave(&pidfd_lock, &irq);
    for (uint32_t i = 0; i < PIDFD_MAX; i++) {
        struct pidfd *pf = pidfd_table[i];
        if (!pf || pf->pid != pid || pf->exited) continue;
        pf->exited = true;
        any = true;
    }
    spin_unlock_irqrestore(&pidfd_lock, irq);
    if (any) poll_notify();
}
