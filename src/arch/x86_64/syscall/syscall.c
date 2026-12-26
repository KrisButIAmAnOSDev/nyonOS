#include "kernel/mm/heap/heap.h"
#include "kernel/lib/string.h"
#include "arch/x86_64/cpu/cpu.h"
#include "arch/x86_64/hpet/hpet.h"
#include "kernel/mm/vmm/vmm.h"
#include "kernel/mm/pagecache/pcache.h"
#include "kernel/tty/tty.h"
#include "kernel/exec/elf.h"
#include "syscall.h"
#include "kernel/kprintf/kprintf.h"
#include "kernel/panic/panic.h"
#include "kernel/uaccess/uaccess.h"
#include "kernel/multitask/task.h"
#include "kernel/sync/preempt.h"
#include "kernel/fd/fd.h"
#include "kernel/fd/eventfd.h"
#include "kernel/fd/memfd.h"
#include "kernel/fd/timerfd.h"
#include "kernel/fd/signalfd.h"
#include "kernel/fd/inotify.h"
#include "kernel/fd/pidfd.h"
#include "kernel/fd/epoll.h"
#include "kernel/pipe/pipe.h"
#include "kernel/fs/fs.h"
#include "kernel/vfs/vfs.h"
#include "kernel/mm/vmm/vmspace.h"
#include "kernel/mm/pmm/pmm.h"
#include "graphics/video/video.h"
#include "arch/x86_64/pit/pit.h"
#include "arch/x86_64/rtc/rtc.h"
#include "arch/x86_64/syscall/syscall_msr.h"
#include "kernel/net/socket.h"
#include "kernel/net/net.h"
#include "arch/x86_64/acpi/acpi.h"

extern void isr_stub_syscall(void);


typedef uint64_t (*syscall_handler_t)(struct isr_frame *f);

#define current_frame (*percpu_syscall_frame())

static bool in_user(void) {
    struct task *t = task_current();
    return t && t->pml4 != NULL;
}

static bool path_append(char *out, size_t *n_io, size_t max, size_t floor, const char *p) {
    size_t n = *n_io;
    while (*p) {
        while (*p == '/') p++;
        const char *st = p;
        while (*p && *p != '/') p++;
        size_t l = (size_t)(p - st);
        if (!l) break;
        if (l == 1 && st[0] == '.') continue;
        if (l == 2 && st[0] == '.' && st[1] == '.') {
            while (n > floor && out[n - 1] != '/') n--;
            if (n > floor) n--;
            continue;
        }
        if (n + l + 2 >= max) return false;
        if (n > 1) out[n++] = '/';
        for (size_t k = 0; k < l; k++) out[n++] = st[k];
    }
    *n_io = n;
    return true;
}

static size_t path_join(struct task *t, const char *in, char *out, size_t max) {
    if (!t || !in || !out || max < 2) return 0;

    size_t n = 0;
    out[n++] = '/';

    size_t floor = 1;
    if (t->rootdir[0] && !(t->rootdir[0] == '/' && !t->rootdir[1])) {
        if (!path_append(out, &n, max, 1, t->rootdir)) return 0;
        floor = n;
    }
    if (in[0] != '/' && !path_append(out, &n, max, floor, t->cwd)) return 0;
    if (!path_append(out, &n, max, floor, in)) return 0;

    out[n] = 0;
    return n;
}

static int may_modify_parent(struct task *t, const char *path, int want) {
    if (!t) return SYS_ENOSYS;
    if (t->euid == 0) return 0;
    char parent[256];
    size_t n = 0;
    while (path[n]) n++;
    while (n > 1 && path[n - 1] == '/') n--;
    size_t slash = n;
    while (slash > 0 && path[slash - 1] != '/') slash--;
    if (slash <= 1) {
        parent[0] = '/';
        parent[1] = 0;
    } else {
        size_t plen = slash - 1;
        if (plen >= sizeof parent) return SYS_ENAMETOOLONG;
        memcpy(parent, path, plen);
        parent[plen] = 0;
    }
    fs_node_t dir;
    if (!fs_lookup(parent, &dir)) return SYS_ENOENT;
    return vfs_permission(&dir, want, t);
}

static bool sticky_denied(struct task *t, const char *path) {
    if (!t || t->euid == 0) return false;
    char parent[256];
    size_t n = strlen(path);
    while (n > 1 && path[n - 1] == '/') n--;
    size_t slash = n;
    while (slash > 0 && path[slash - 1] != '/') slash--;
    if (slash <= 1) {
        parent[0] = '/';
        parent[1] = 0;
    } else {
        size_t plen = slash - 1;
        if (plen >= sizeof parent) return true;
        memcpy(parent, path, plen);
        parent[plen] = 0;
    }
    fs_node_t dir, target;
    if (!fs_lookup(parent, &dir)) return true;
    if (!(dir.mode & 01000)) return false;
    if (!fs_lookup(path, &target)) return true;
    return t->euid != dir.uid && t->euid != target.uid;
}

static int may_write_node(struct task *t, const char *path) {
    if (!t) return SYS_ENOSYS;
    if (t->euid == 0) return 0;
    fs_node_t node;
    if (!fs_lookup(path, &node)) return SYS_ENOENT;
    return vfs_permission(&node, 2, t);
}

static int64_t sys_console_write(unsigned dest, unsigned attr, uintptr_t buf, unsigned len) {
    (void)attr;

    if (dest > PRINT_NONE) return SYS_EINVAL;
    if (!buf || len == 0) return SYS_EINVAL;
    if (len > SYS_MAX_IO) len = SYS_MAX_IO;

    uint8_t *iobuf = (uint8_t *)kmalloc(SYS_MAX_IO);
    if (!iobuf) return SYS_ENOMEM;
    const uint8_t *src = (const uint8_t *)buf;

    if (in_user()) {
        if (!copyin(iobuf, (const void *)buf, len)) { kfree(iobuf); return SYS_EFAULT; }
        src = iobuf;
    }

    kprintf_output_lock();
    for (uint64_t i = 0; i < len; i++) {
        kprintchar(src[i], dest);
    }
    {
        extern void serial_flush(void);
        if (dest != PRINT_SCREEN) serial_flush();
    }
    if (dest != PRINT_SERIAL) kprintf_flush_locked();
    kprintf_output_unlock();

    kfree(iobuf);
    return len;
}

static int64_t fork_common(bool share_vm, bool block_parent, uintptr_t tid_out) {
    struct task *t = task_current();
    if (!t || !in_user()) return SYS_EINVAL;

    if (!t->vs) return SYS_EINVAL;
    if (!user_valid_range((void *)tid_out, sizeof(uint32_t))) return SYS_EFAULT;

    uint32_t child_pid = 0;

    struct task *child = task_spawn_fork(t, "fork", current_frame, t->fs_base,
                                          share_vm, true, &child_pid, 0);
    if (!child) return SYS_ENOMEM;

    uint32_t out = child_pid;
    if (!copyout((void *)tid_out, &out, sizeof(out))) return SYS_EFAULT;

    if (block_parent) {
        uint32_t saved = preempt_open_for_block();
        task_wait_vfork_child(child_pid);
        preempt_close_after_block(saved);
    }

    return (int64_t)child_pid;
}

static int64_t sys_fork(uintptr_t tid_out) {
    return fork_common(false, false, tid_out);
}

static int64_t sys_vfork(uintptr_t tid_out) {
    return fork_common(true, true, tid_out);
}

static int64_t sys_clone(uint64_t flags, uint64_t stack, uintptr_t tid_out, uint64_t tcb) {
    struct task *t = task_current();
    if (!t || !in_user()) return SYS_EINVAL;
    if (!t->vs) return SYS_EINVAL;
    if (!user_valid_range((void *)tid_out, sizeof(uint32_t))) return SYS_EFAULT;

    if (flags & ABI_CLONE_THREAD) {
        if (!stack || stack >= USER_MAX || (stack & 7)) return SYS_EINVAL;
        uint32_t child_pid = 0;
        struct task *child = task_spawn_fork(t, "clone", current_frame,
                                              (flags & ABI_CLONE_SETTLS) ? tcb : t->fs_base,
                                              true, true, &child_pid, stack);
        if (!child) return SYS_ENOMEM;
        uint32_t out = child_pid;
        if (!copyout((void *)tid_out, &out, sizeof(out))) return SYS_EFAULT;
        return 0;
    }

    bool share = (flags & ABI_CLONE_VM) != 0;
    return fork_common(share, share, tid_out);
}

static int64_t sys_newthread(uintptr_t pid_out, uint64_t entry, uint64_t stack) {
    struct task *t = task_current();
    if (!t || !in_user()) return SYS_EINVAL;
    if (!entry || !stack) return SYS_EINVAL;
    if (entry >= USER_MAX || stack >= USER_MAX) return SYS_EINVAL;
    if (stack & 7) return SYS_EINVAL;

    uint32_t zero = 0;
    if (!copyout((void *)pid_out, &zero, sizeof(zero))) return SYS_EFAULT;

    struct task *child = task_spawn_thread(t, "thread", entry, stack, t->fs_base);
    if (!child) return SYS_ENOMEM;

    uint32_t pid = child->pid;
    if (!copyout((void *)pid_out, &pid, sizeof(pid))) return SYS_EFAULT;
    return 0;
}

static int64_t sys_thread_exit(void) {
    task_exit_code(0);
    for (;;) __asm__ volatile("hlt");
    __builtin_unreachable();
}

static int64_t sys_waitpid(int32_t pid, uintptr_t status, int32_t options) {
    struct task *t = task_current();
    if (!t || !in_user()) return SYS_EINVAL;
    if (pid < -1) return SYS_EINVAL;

    int32_t want = pid;
    if (pid == -1) want = 0;

    return (int64_t)task_wait_child(t, want, (int32_t *)status, options);
}

#define EXEC_MAX_ARGS 256
#define EXEC_MAX_PATH 512

static void exec_free_vec(char **vec) {
    if (!vec) return;
    for (size_t i = 0; vec[i]; i++) kfree(vec[i]);
    kfree(vec);
}

static char **exec_copy_vec(uintptr_t user_vec, size_t *out_n) {
    *out_n = 0;

    if (!user_vec) {
        char **v = kmalloc(sizeof(char *));
        if (!v) return NULL;
        v[0] = NULL;
        return v;
    }

    char **out = kzalloc(sizeof(char *) * (EXEC_MAX_ARGS + 1));
    if (!out) return NULL;

    size_t n = 0;
    for (;;) {
        uintptr_t up;
        if (!copyin(&up, (const void *)(user_vec + n * sizeof(uintptr_t)), sizeof(up))) {
            exec_free_vec(out);
            return NULL;
        }
        if (!up) break;
        if (n >= EXEC_MAX_ARGS) {
            exec_free_vec(out);
            return NULL;
        }

        size_t len = 0;
        char probe[2];
        if (!copyin(probe, (const void *)up, 1)) {
            exec_free_vec(out);
            return NULL;
        }
        char *s = kmalloc(EXEC_MAX_PATH);
        if (!s) {
            exec_free_vec(out);
            return NULL;
        }
        for (size_t i = 0; i + 1 < EXEC_MAX_PATH; i++) {
            char c;
            if (!copyin(&c, (const void *)(up + i), 1)) break;
            s[i] = c;
            if (!c) { s[i + 1] = 0; break; }
            len = i + 1;
        }
        s[len] = 0;
        out[n++] = s;
    }

    out[n] = NULL;
    *out_n = n;
    return out;
}

static bool exec_read_line(const fs_node_t *node, char *buf, size_t max) {
    size_t i = 0;
    for (; i + 1 < max; i++) {
        char c;
        if (!fs_node_read(node, (uint32_t)i, &c, 1)) break;
        if (c == '\n' || c == '\r' || c == 0) { buf[i] = 0; return true; }
        buf[i] = c;
    }
    buf[i] = 0;
    return i > 0;
}

static bool exec_parse_shebang(const fs_node_t *node, char *interp, size_t imax,
                               char *optarg, size_t omax) {
    char line[EXEC_MAX_PATH];
    if (!exec_read_line(node, line, sizeof line)) return false;
    if (line[0] != '#' || line[1] != '!') return false;

    const char *p = line + 2;
    while (*p == ' ' || *p == '\t') p++;

    size_t n = 0;
    while (*p && *p != ' ' && *p != '\t' && *p != '\n' && n + 1 < imax)
        interp[n++] = *p++;
    interp[n] = 0;
    if (!n) return false;

    while (*p == ' ' || *p == '\t') p++;
    n = 0;
    while (*p && n + 1 < omax) optarg[n++] = *p++;
    optarg[n] = 0;
    return true;
}

static int64_t sys_execve(uintptr_t path, uintptr_t uargv, uintptr_t uenvp) {
    struct task *t = task_current();
    struct isr_frame *frame = current_frame;
    if (!t || !in_user()) return SYS_EINVAL;
    if (!frame) return SYS_EFAULT;

    char kpath_raw[EXEC_MAX_PATH];
    char kpath[EXEC_MAX_PATH];
    if (!copyinstr(kpath_raw, (const char *)path, sizeof kpath_raw)) return SYS_EFAULT;
    size_t pn = 0;
    while (pn < sizeof kpath_raw && kpath_raw[pn]) pn++;
    if (pn == sizeof kpath_raw) return SYS_ENAMETOOLONG;
    if (!path_join(t, kpath_raw, kpath, sizeof kpath)) return SYS_ENAMETOOLONG;

    size_t argc = 0, envc = 0;
    char **argv = exec_copy_vec(uargv, &argc);
    if (!argv) return SYS_EINVAL;
    char **envp = exec_copy_vec(uenvp, &envc);
    if (!envp) {
        exec_free_vec(argv);
        return SYS_EINVAL;
    }

    fs_node_t node;
    int depth;
    for (depth = 0; depth < 8; depth++) {
        if (!fs_lookup(kpath, &node)) {
            exec_free_vec(argv);
            exec_free_vec(envp);
            return SYS_ENOENT;
        }
        if (vfs_permission(&node, 1, t)) {
            exec_free_vec(argv);
            exec_free_vec(envp);
            return SYS_EACCES;
        }

        char interp[EXEC_MAX_PATH], optarg[EXEC_MAX_PATH];
        if (!exec_parse_shebang(&node, interp, sizeof interp, optarg, sizeof optarg))
            break;

        kprintf(PRINT_SERIAL, "exec: %s is a script, interp=%s arg=%s\n",
                kpath, interp, optarg);

        size_t nargs = argc;
        if (optarg[0]) nargs++;
        if (nargs + 1 >= EXEC_MAX_ARGS) {
            exec_free_vec(argv);
            exec_free_vec(envp);
            return SYS_E2BIG;
        }

        char **nargv = kmalloc(sizeof(char *) * (EXEC_MAX_ARGS + 1));
        if (!nargv) {
            exec_free_vec(argv);
            exec_free_vec(envp);
            return SYS_ENOMEM;
        }
        size_t w = 0;
        size_t ilen = strlen(interp) + 1;
        nargv[w] = kmalloc(ilen);
        if (!nargv[w]) { exec_free_vec(nargv); exec_free_vec(argv); exec_free_vec(envp); return SYS_ENOMEM; }
        memcpy(nargv[w++], interp, ilen);
        if (optarg[0]) {
            size_t olen = strlen(optarg) + 1;
            nargv[w] = kmalloc(olen);
            if (!nargv[w]) { exec_free_vec(nargv); exec_free_vec(argv); exec_free_vec(envp); return SYS_ENOMEM; }
            memcpy(nargv[w++], optarg, olen);
        }
        size_t slen = strlen(kpath) + 1;
        nargv[w] = kmalloc(slen);
        if (!nargv[w]) { exec_free_vec(nargv); exec_free_vec(argv); exec_free_vec(envp); return SYS_ENOMEM; }
        memcpy(nargv[w++], kpath, slen);
        for (size_t i = 1; i < argc; i++) {
            size_t alen = strlen(argv[i]) + 1;
            nargv[w] = kmalloc(alen);
            if (!nargv[w]) { exec_free_vec(nargv); exec_free_vec(argv); exec_free_vec(envp); return SYS_ENOMEM; }
            memcpy(nargv[w++], argv[i], alen);
        }
        nargv[w] = NULL;

        exec_free_vec(argv);
        argv = nargv;
        argc = w;

        if (!path_join(t, interp, kpath, sizeof kpath)) {
            exec_free_vec(argv);
            exec_free_vec(envp);
            return SYS_ENAMETOOLONG;
        }
    }

    if (depth >= 8) {
        kprintf(PRINT_SERIAL, "exec: too many script recursions\n");
        exec_free_vec(argv);
        exec_free_vec(envp);
        return SYS_ELOOP;
    }

    uint8_t magic[4] = {0};
    fs_node_read(&node, 0, magic, sizeof magic);
    if (magic[0] != 0x7F || magic[1] != 'E' || magic[2] != 'L' || magic[3] != 'F') {
        kprintf(PRINT_SERIAL, "exec: %s is not an elf file\n", kpath);
        exec_free_vec(argv);
        exec_free_vec(envp);
        return SYS_ENOEXEC;
    }

    bool setuid_bit = (node.mode & 04000) != 0;
    bool setgid_bit = (node.mode & 02000) != 0;
    uint32_t new_uid = node.uid;
    uint32_t new_gid = node.gid;

    struct elf_image img;
    const char *err = NULL;
    if (elf_load_env(&node, &img, &err, (const char **)argv, argc,
                     (const char **)envp, envc)) {
        kprintf(PRINT_SERIAL, "exec: %s refused: %s\n", kpath, err ? err : "?");
        exec_free_vec(argv);
        exec_free_vec(envp);
        return SYS_EINVAL;
    }

    task_set_comm(t, argv[0] ? argv[0] : kpath);
    exec_free_vec(argv);
    exec_free_vec(envp);
    task_set_exe_path(t, kpath);

    struct vmspace *old_vs = t->vs;
    task_release_vfork_stack(t);

    t->vs = img.vs;
    t->pml4 = img.vs->pml4;
    t->user_stack_phys = 0;
    t->user_stack_base = img.vs->stack_base;
    t->user_stack_top = img.vs->stack_top;
    t->user_code_phys = 0;
    t->user_code_base = 0;
    t->user_code_pages = 0;
    t->fs_base = 0;
    t->brk_base = 0;
    t->brk_cur = 0;
    task_fpu_init_state(t);
    if (setuid_bit) t->euid = new_uid;
    if (setgid_bit) t->egid = new_gid;
    t->suid = t->euid;
    t->sgid = t->egid;
    for (int s = 1; s < 65; s++) {
        if (t->sig_act_handler[s] != ABI_SIG_IGN)
            t->sig_act_handler[s] = ABI_SIG_DFL;
        t->sig_act_mask[s] = 0;
        t->sig_act_flags[s] = 0;
    }
    t->sig_in_handler = false;
    t->sig_frame_user = 0;
    t->exit_code = 0;
    t->zombie = false;
    t->blocked = false;
    t->wait_chan = NULL;

    task_aspace_update();

    if (old_vs && old_vs != img.vs) vm_destroy(old_vs);

    fd_close_cloexec(t);

    frame->rip = img.entry;
    frame->cs = 0x23;
    frame->rflags = 0x202;
    frame->rsp = img.stack_top;
    frame->ss = 0x1b;
    frame->rax = 0;

    return 0;
}

static int64_t sys_cow_ctl(int32_t on) {
    bool prev = vmm_cow_enabled();
    if (on < 0) return (int64_t)(prev ? 1 : 0);
    if (on && !vmm_set_cow(true)) return SYS_ENOSYS;
    if (!on) vmm_set_cow(false);
    return (int64_t)(prev ? 1 : 0);
}

static int64_t sys_pipe(uintptr_t fds_ptr) {
    struct task *t = task_current();
    if (!t || !in_user()) return SYS_EINVAL;

    int fds[2];
    if (pipe_create(t, fds) != 0) return SYS_EMFILE;

    if (!copyout((void *)fds_ptr, fds, sizeof(fds))) {
        fd_close(t, fds[0]);
        fd_close(t, fds[1]);
        return SYS_EFAULT;
    }

    return 0;
}

static int copy_path(const char *up, char *out, size_t out_max) {
    if (!in_user()) {
        size_t i = 0;
        while (i < out_max && up[i]) i++;
        if (i == out_max && up[i]) return ABI_ENAMETOOLONG;
        size_t n = 0;
        while (up[n]) { out[n] = up[n]; n++; }
        out[n] = 0;
        return n ? 0 : ABI_EFAULT;
    }
    if (!copyinstr(out, up, out_max)) return ABI_EFAULT;
    size_t n = 0;
    while (n < out_max && out[n]) n++;
    if (n == out_max) return ABI_ENAMETOOLONG;
    return out[0] ? 0 : ABI_EFAULT;
}

#define NYONOS_AT_FDCWD (-100)

static size_t root_floor(struct task *t, const char *real) {
    size_t rl = 0;
    while (t->rootdir[rl]) rl++;
    if (rl <= 1) return 1;
    return strncmp(real, t->rootdir, rl) == 0 ? rl : 1;
}

static bool path_join_base(const char *base, const char *in, char *out, size_t max, size_t floor) {
    if (!base || !in || !out || max < 2) return false;
    size_t n = 0;
    out[n++] = '/';
    if (!path_append(out, &n, max, 1, base)) return false;
    if (!path_append(out, &n, max, floor, in)) return false;
    out[n] = 0;
    return true;
}

static int copy_path_at(int dirfd, uintptr_t up, char *out, size_t out_max) {
    char raw[256];
    int cp_err = copy_path((const char *)up, raw, sizeof raw);
    if (cp_err < 0) return cp_err;
    struct task *t = task_current();
    if (!t) return ABI_EINVAL;

    if (raw[0] == '/' || dirfd == NYONOS_AT_FDCWD) {
        if (!path_join(t, raw, out, out_max)) return ABI_ENAMETOOLONG;
        return 0;
    }

    struct kobject *o = fd_get_checked(t, dirfd, KOBJ_TYPE_ANY, 0);
    if (!o) return ABI_EBADF;
    if (o->type != KOBJ_FILE || !o->ops) { fd_put(o); return ABI_ENOTDIR; }
    struct file *f = (struct file *)o;
    if (!f->node || !f->node->is_dir) { fd_put(o); return ABI_ENOTDIR; }
    bool ok = path_join_base(f->path, raw, out, out_max, root_floor(t, f->path));
    fd_put(o);
    return ok ? 0 : ABI_ENAMETOOLONG;
}

static int copy_path_resolved(uintptr_t up, char *out, size_t out_max) {
    char raw[256];
    int cp_err = copy_path((const char *)up, raw, sizeof raw);
    if (cp_err < 0) return cp_err;
    struct task *t = task_current();
    if (!t) return ABI_EINVAL;
    if (!path_join(t, raw, out, out_max)) return ABI_ENAMETOOLONG;
    if (!strncasecmp(out, "/proc/", 6) || !strcasecmp(out, "/proc"))
        return 0;

    for (int depth = 0; depth < 8; depth++) {
        fs_node_t node;
        if (!fs_lookup(out, &node)) return 0;
        if (!(node.attr & FS_ATTR_SYMLINK)) return 0;
        char target[512];
        int r = fs_readlink(out, target, sizeof target - 1);
        if (r < 0) return r;
        if ((size_t)r >= sizeof target) return ABI_ENAMETOOLONG;
        target[r] = 0;
        if (target[0] == '/') {
            char joined[FS_PATH_MAX];
            const char *base = t->rootdir[0] ? t->rootdir : "/";
            if (!path_join_base(base, target, joined, sizeof joined, root_floor(t, base)))
                return ABI_ENAMETOOLONG;
            if (strlen(joined) >= out_max) return ABI_ENAMETOOLONG;
            strcpy(out, joined);
        } else {
            char dir[FS_PATH_MAX];
            strncpy(dir, out, sizeof dir - 1);
            dir[sizeof dir - 1] = 0;
            char *slash = strrchr(dir, '/');
            if (slash) slash[1] = 0; else dir[0] = 0;
            char joined[FS_PATH_MAX];
            snprintf(joined, sizeof joined, "%s%s", dir, target);
            char norm[FS_PATH_MAX];
            if (!path_join_base("/", joined, norm, sizeof norm, root_floor(t, joined)))
                return ABI_ENAMETOOLONG;
            if (strlen(norm) >= out_max) return ABI_ENAMETOOLONG;
            strcpy(out, norm);
        }
    }
    return ABI_ELOOP;
}

static void cwd_set_virtual(struct task *t, const char *real) {
    size_t rl = 0;
    while (t->rootdir[rl]) rl++;
    const char *virt = real;
    if (rl > 1 && strncmp(real, t->rootdir, rl) == 0) virt = real + rl;
    if (!virt[0]) virt = "/";
    size_t n = 0;
    while (virt[n] && n + 1 < sizeof t->cwd) { t->cwd[n] = virt[n]; n++; }
    t->cwd[n] = 0;
}

static int64_t sys_chdir(uintptr_t path) {
    struct task *t = task_current();
    if (!t) return SYS_ENOSYS;

    char kpath[256];
    int cp_err = copy_path_resolved(path, kpath, sizeof kpath);
    if (cp_err < 0) return cp_err;

    fs_node_t node;
    if (!fs_lookup(kpath, &node)) return SYS_ENOENT;
    if (!node.is_dir) return SYS_ENOTDIR;

    cwd_set_virtual(t, kpath);
    return 0;
}

static int64_t sys_fchdir(int fd) {
    struct task *t = task_current();
    if (!t || !in_user()) return SYS_EINVAL;

    struct kobject *o = fd_get_checked(t, fd, KOBJ_FILE, 0);
    if (!o) return SYS_EBADF;
    struct file *f = (struct file *)o;
    bool is_dir = f->node && f->node->is_dir;
    char real[1024];
    if (is_dir) {
        size_t n = 0;
        while (f->path[n] && n + 1 < sizeof real) { real[n] = f->path[n]; n++; }
        real[n] = 0;
    }
    fd_put(o);
    if (!is_dir) return SYS_ENOTDIR;
    cwd_set_virtual(t, real);
    return 0;
}

static int64_t sys_chroot(uintptr_t path) {
    struct task *t = task_current();
    if (!t || !in_user()) return SYS_EINVAL;
    if (t->euid != 0) return SYS_EPERM;

    char kpath[256];
    int cp_err = copy_path_resolved(path, kpath, sizeof kpath);
    if (cp_err < 0) return cp_err;

    fs_node_t node;
    if (!fs_lookup(kpath, &node)) return SYS_ENOENT;
    if (!node.is_dir) return SYS_ENOTDIR;

    size_t n = 0;
    while (kpath[n]) { t->rootdir[n] = kpath[n]; n++; }
    t->rootdir[n] = 0;
    return 0;
}

static int64_t sys_getcwd(uintptr_t buf, uint64_t size) {
    struct task *t = task_current();
    if (!t || !in_user()) return SYS_EINVAL;
    if (!buf || size == 0) return SYS_EINVAL;

    size_t n = 0;
    while (t->cwd[n]) n++;
    if (n + 1 > size) return SYS_EINVAL;
    if (!copyout((void *)buf, t->cwd, n + 1)) return SYS_EFAULT;
    return (int64_t)n;
}

static int64_t mkdir_common(const char *kpath) {
    fs_node_t node;
    if (fs_lookup(kpath, &node)) return ABI_EEXIST;
    int pr = may_modify_parent(task_current(), kpath, 3);
    if (pr) return pr;
    return (int64_t)fs_mkdir(kpath, NULL);
}

static int64_t sys_mkdir(uintptr_t path, unsigned mode) {
    (void)mode;
    char kpath[256];
    int cp_err = copy_path_resolved(path, kpath, sizeof kpath);
    if (cp_err < 0) return cp_err;
    return mkdir_common(kpath);
}

static int64_t sys_mkdirat(int dirfd, uintptr_t path, unsigned mode) {
    (void)mode;
    char kpath[256];
    int cp_err = copy_path_at(dirfd, path, kpath, sizeof kpath);
    if (cp_err < 0) return cp_err;
    return mkdir_common(kpath);
}

static int64_t sys_unlinkat(int dirfd, uintptr_t path, int flags) {
    char kpath[256];
    int cp_err = copy_path_at(dirfd, path, kpath, sizeof kpath);
    if (cp_err < 0) return cp_err;
    int pr = may_modify_parent(task_current(), kpath, 3);
    if (pr) return pr;
    if (sticky_denied(task_current(), kpath)) return SYS_EPERM;
    if (flags & 0x200) return (int64_t)fs_rmdir(kpath);
    fs_node_t node;
    bool fifo = fs_lookup(kpath, &node) && (node.attr & FS_ATTR_FIFO);
    uint64_t key = fifo ? fifo_node_key(node.dev_id, node.cache_key) : 0;
    int r = fs_unlink(kpath);
    if (r == 0 && key) fifo_unlink_key(key);
    return (int64_t)r;
}

static int64_t sys_mknod(uintptr_t path, unsigned mode, unsigned dev) {
    (void)dev;
    char kpath[256];
    int cp_err = copy_path_resolved(path, kpath, sizeof kpath);
    if (cp_err < 0) return cp_err;
    struct task *t = task_current();
    int pr = may_modify_parent(t, kpath, 3);
    if (pr) return pr;

    uint32_t type = mode & 0xF000u;
    if (type == 0x1000u) {
        fs_node_t node;
        int r = fs_mkfifo(kpath, &node, mode & 07777u,
                          t ? t->euid : 0, t ? t->egid : 0);
        if (r) return r;
        uint64_t key = fifo_node_key(node.dev_id, node.cache_key);
        if (key && fifo_register(key)) return SYS_ENOMEM;
        return 0;
    }
    if (!type || type == 0x8000u) {
        return (int64_t)fs_create(kpath, NULL, mode & 07777u,
                                  t ? t->euid : 0, t ? t->egid : 0);
    }
    return SYS_EINVAL;
}

static int64_t sys_rmdir(uintptr_t path) {
    char kpath[256];
    int cp_err = copy_path_resolved(path, kpath, sizeof kpath);
    if (cp_err < 0) return cp_err;
    int pr = may_modify_parent(task_current(), kpath, 3);
    if (pr) return pr;
    if (sticky_denied(task_current(), kpath)) return SYS_EPERM;
    return (int64_t)fs_rmdir(kpath);
}

static int64_t sys_truncate(uintptr_t path, int64_t length) {
    char kpath[256];
    int cp_err = copy_path_resolved(path, kpath, sizeof kpath);
    if (cp_err < 0) return cp_err;
    if (length < 0) return SYS_EINVAL;
    if ((uint64_t)length > 0xFFFFFFFFULL) return SYS_EFBIG;
    int pr = may_write_node(task_current(), kpath);
    if (pr) return pr;
    fs_node_t node;
    if (!fs_lookup(kpath, &node)) return SYS_ENOENT;
    return (int64_t)fs_node_resize(&node, (uint32_t)length);
}

static int64_t sys_ftruncate(int fd, int64_t length) {
    struct task *t = task_current();
    if (!t) return SYS_ENOSYS;
    if (length < 0) return SYS_EINVAL;
    return (int64_t)fd_truncate(t, fd, (uint64_t)length);
}

static int64_t sys_fsync(int fd) {
    struct task *t = task_current();
    if (!t) return SYS_ENOSYS;
    return (int64_t)fd_sync(t, fd);
}

static int64_t sys_fdatasync(int fd) {
    struct task *t = task_current();
    if (!t) return SYS_ENOSYS;
    return (int64_t)fd_sync(t, fd);
}

static int64_t sys_sync(void) {
    return fs_sync() ? 0 : SYS_EIO;
}

static int64_t sys_utimensat(int dirfd, uintptr_t path, uintptr_t times, int flags) {
    (void)flags;

    int64_t a = -1, m = -1;
    if (times) {
        struct sys_timespec2 tv;
        if (in_user()) {
            if (!copyin(&tv, (const void *)times, sizeof(tv))) return SYS_EFAULT;
        } else {
            tv = *(const struct sys_timespec2 *)times;
        }
        a = tv.asec;
        m = tv.msec;
    }

    if (path) {
        char kpath[256];
        int cp_err = copy_path_at(dirfd, path, kpath, sizeof kpath);
        if (cp_err < 0) return cp_err;
        int pr = may_write_node(task_current(), kpath);
        if (pr) return pr;
        return (int64_t)fs_utimens(kpath, a, m);
    }

    struct task *t = task_current();
    if (!t) return SYS_ENOSYS;
    return (int64_t)fd_utimens(t, dirfd, a, m);
}

static int64_t sys_poll(uintptr_t fds_ptr, uint32_t nfds, int32_t timeout,
                        uintptr_t events_ptr) {
    if (nfds > 1024) return SYS_EINVAL;

    struct sys_pollfd *fds = NULL;
    if (nfds) {
        fds = kmalloc(sizeof(struct sys_pollfd) * nfds);
        if (!fds) return SYS_ENOMEM;
    }
    uint32_t n = nfds;

    for (uint32_t i = 0; i < n; i++) {
        if (!copyin(&fds[i], (const void *)(fds_ptr + i * sizeof(struct sys_pollfd)),
                    sizeof(struct sys_pollfd))) {
            kfree(fds);
            return SYS_EFAULT;
        }
        fds[i].revents = 0;
    }

    struct task *t = task_current();
    if (!t) { kfree(fds); return SYS_EINVAL; }

    uint64_t deadline = 0;
    if (timeout > 0) deadline = pit_get_ticks() + pit_ms_to_ticks((uint64_t)timeout);

    int32_t ready = 0;
    for (;;) {
        if (task_sig_pending()) { kfree(fds); return SYS_EINTR; }
        ready = 0;
        for (uint32_t i = 0; i < n; i++) {
            uint16_t rev = 0;
            if (fds[i].fd < 0) { fds[i].revents = 0; continue; }
            if (!fd_poll_ready(t, fds[i].fd, fds[i].events, &rev)) {
                rev = 0;
            } else {
                fds[i].revents = rev;
                ready++;
            }
        }
        if (ready > 0) break;
        if (timeout == 0) break;
        if (deadline && pit_get_ticks() >= deadline) break;
        task_wait(poll_chan(), deadline);
    }

    for (uint32_t i = 0; i < n; i++)
        if (!copyout((void *)(fds_ptr + i * sizeof(struct sys_pollfd)), &fds[i],
                     sizeof(struct sys_pollfd))) {
            kfree(fds);
            return SYS_EFAULT;
        }

    if (events_ptr) {
        int32_t out = ready;
        if (!copyout((void *)events_ptr, &out, sizeof(out))) { kfree(fds); return SYS_EFAULT; }
    }

    kfree(fds);
    return ready;
}

static bool fd_is_pty(int fd, struct kobject **out) {
    struct task *t = task_current();
    if (!t) return false;
    struct kobject *o = fd_get_checked(t, fd, KOBJ_TYPE_ANY, 0);
    if (!o) return false;
    if (o->type == KOBJ_PTY_MASTER || o->type == KOBJ_PTY_SLAVE) {
        *out = o;
        return true;
    }
    fd_put(o);
    return false;
}

static int64_t sys_tcgetattr(int fd, uintptr_t attr_ptr) {
    struct kobject *o = NULL;
    if (fd_is_pty(fd, &o)) {
        int r = o->ops->ioctl(o, 0x5401, attr_ptr, task_current());
        fd_put(o);
        return r;
    }
    struct sys_termios attr;
    if (!tty_termios_get(fd, &attr)) return SYS_EINVAL;
    if (!copyout((void *)attr_ptr, &attr, sizeof(attr))) return SYS_EFAULT;
    return 0;
}

static int64_t sys_tcsetattr(int fd, int act, uintptr_t attr_ptr) {
    struct kobject *o = NULL;
    if (fd_is_pty(fd, &o)) {
        unsigned req = act == 1 ? 0x5403 : act == 2 ? 0x5404 : 0x5402;
        int r = o->ops->ioctl(o, req, attr_ptr, task_current());
        fd_put(o);
        return r;
    }
    struct sys_termios attr;
    if (!copyin(&attr, (const void *)attr_ptr, sizeof(attr))) return SYS_EFAULT;
    if (!tty_termios_set(fd, act, &attr)) return SYS_EINVAL;
    return 0;
}

static int64_t sys_tcgetwinsize(int fd, uintptr_t ws_ptr) {
    struct kobject *o = NULL;
    if (fd_is_pty(fd, &o)) {
        int r = o->ops->ioctl(o, 0x5413, ws_ptr, task_current());
        fd_put(o);
        return r;
    }
    struct sys_winsize ws;
    if (!tty_winsize_get(fd, &ws)) return SYS_EINVAL;
    if (!copyout((void *)ws_ptr, &ws, sizeof(ws))) return SYS_EFAULT;
    return 0;
}

static int64_t sys_tcsetwinsize(int fd, uintptr_t ws_ptr) {
    struct kobject *o = NULL;
    if (fd_is_pty(fd, &o)) {
        int r = o->ops->ioctl(o, 0x5414, ws_ptr, task_current());
        fd_put(o);
        return r;
    }
    struct sys_winsize ws;
    if (!copyin(&ws, (const void *)ws_ptr, sizeof(ws))) return SYS_EFAULT;
    if (!tty_winsize_set(fd, &ws)) return SYS_EINVAL;
    return 0;
}

static int64_t sys_ttyname(int fd, uintptr_t buf_ptr, uint64_t size) {
    if (size > 256) size = 256;
    char buf[256];
    memset(buf, 0, sizeof buf);
    {
        struct kobject *o = NULL;
        if (fd_is_pty(fd, &o)) {
            extern int pty_fd_index(struct kobject *o);
            uint32_t idx = (uint32_t)pty_fd_index(o);
            fd_put(o);
            const char *prefix = "/dev/pts/";
            size_t n = 0;
            while (prefix[n]) { buf[n] = prefix[n]; n++; }
            char rev[12];
            uint32_t rn = 0;
            uint32_t v = idx;
            do { rev[rn++] = (char)('0' + (v % 10)); v /= 10; } while (v);
            while (rn) buf[n++] = rev[--rn];
            buf[n] = 0;
            if (!copyout((void *)buf_ptr, buf, (size_t)size)) return SYS_EFAULT;
            return 0;
        }
    }
    if (!tty_name(fd, buf, (size_t)size)) return SYS_EINVAL;
    if (!copyout((void *)buf_ptr, buf, (size_t)size)) return SYS_EFAULT;
    return 0;
}

static int64_t sys_yield(void) {
    if (current_frame) current_frame->rax = 0;
    task_yield(current_frame);
    struct task *t = task_current();
    if (t && t->sig_terminate) task_exit_code(t->exit_code);
    return 0;
}

static int64_t sys_exit(int code) {
    task_exit_code(code);
    for (;;) __asm__ volatile("hlt");
    __builtin_unreachable();
}


static int64_t sys_open_impl(uintptr_t path, int flags, unsigned mode) {
    struct task *t = task_current();
    if (!t) return SYS_ENOSYS;


    if (!path) return SYS_EFAULT;

    char kpath[256];
    int cp_err = copy_path_resolved(path, kpath, sizeof kpath);
    if (cp_err < 0) return cp_err;

    int fd = fd_open(t, kpath, flags, mode);
    return (uint64_t)(int64_t)fd;
}

static int64_t sys_open(uintptr_t path, int flags) {
    return sys_open_impl(path, flags, 0666);
}

static int64_t sys_open3(uintptr_t path, int flags, unsigned mode) {
    return sys_open_impl(path, flags, mode);
}

static int64_t sys_openat(int dirfd, uintptr_t path, uint32_t flags, unsigned mode) {
    struct task *t = task_current();
    if (!t || !in_user()) return SYS_EINVAL;
    if (!path) return SYS_EFAULT;

    char kpath[256];
    int cp_err = copy_path_at(dirfd, path, kpath, sizeof kpath);
    if (cp_err < 0) return cp_err;

    int fd = fd_open(t, kpath, flags, mode);
    return (uint64_t)(int64_t)fd;
}

static int64_t sys_close(int fd) {
    struct task *t = task_current();
    if (!t) return SYS_ENOSYS;
    return (uint64_t)(int64_t)fd_close(t, (int)fd);
}

static int64_t sys_copy_file_range(int fd_in, uintptr_t off_in_ptr,
                                   int fd_out, uintptr_t off_out_ptr,
                                   uint32_t len, uint32_t flags) {
    struct task *t = task_current();
    if (!t || !in_user()) return SYS_EINVAL;
    if (flags) return SYS_EINVAL;

    int64_t off_in = -1, off_out = -1;
    if (off_in_ptr) {
        if (!copyin(&off_in, (const void *)off_in_ptr, sizeof off_in))
            return SYS_EFAULT;
        if (off_in < 0) return SYS_EINVAL;
    }
    if (off_out_ptr) {
        if (!copyin(&off_out, (const void *)off_out_ptr, sizeof off_out))
            return SYS_EFAULT;
        if (off_out < 0) return SYS_EINVAL;
    }

    int64_t *pin = off_in_ptr ? &off_in : NULL;
    int64_t *pout = off_out_ptr ? &off_out : NULL;
    int64_t r = fd_copy_file_range(t, fd_in, pin, fd_out, pout, len);
    if (r > 0) {
        if (off_in_ptr && !copyout((void *)off_in_ptr, &off_in, sizeof off_in))
            return SYS_EFAULT;
        if (off_out_ptr && !copyout((void *)off_out_ptr, &off_out, sizeof off_out))
            return SYS_EFAULT;
    }
    return r;
}

static int64_t sys_read(int fd, uintptr_t buf, unsigned len) {
    struct task *t = task_current();
    if (!t) return SYS_ENOSYS;

    if (len > SYS_MAX_IO) len = SYS_MAX_IO;

    if (!in_user() || fd_uses_user_bufs(t, fd))
        return (int64_t)fd_read(t, fd, (void *)buf, len);
    uint8_t *iobuf = (uint8_t *)kmalloc(len ? len : 1);
    if (!iobuf) return SYS_ENOMEM;
    if (!copyin(iobuf, (const void *)buf, len)) { kfree(iobuf); return SYS_EFAULT; }
    int64_t r = fd_read(t, fd, iobuf, len);
    if (r > 0 && !copyout((void *)buf, iobuf, (size_t)r)) { kfree(iobuf); return SYS_EFAULT; }
    kfree(iobuf);
    return r;
}

static int64_t sys_write(int fd, uintptr_t buf, unsigned len) {
    struct task *t = task_current();
    if (!t) return SYS_ENOSYS;

    if (len > SYS_MAX_IO) len = SYS_MAX_IO;

    if (!in_user() || fd_uses_user_bufs(t, fd))
        return (int64_t)fd_write(t, fd, (const void *)buf, len);
    uint8_t *iobuf = (uint8_t *)kmalloc(len ? len : 1);
    if (!iobuf) return SYS_ENOMEM;
    if (!copyin(iobuf, (const void *)buf, len)) { kfree(iobuf); return SYS_EFAULT; }
    int64_t r = fd_write(t, fd, iobuf, len);
    kfree(iobuf);
    return r;
}

static int64_t sys_lseek(int fd, int64_t off, int whence) {
    struct task *t = task_current();
    if (!t) return SYS_ENOSYS;
    return (uint64_t)fd_lseek(t, (int)fd, (int64_t)off, (int)whence);
}

static int64_t sys_dup(int fd, int cloexec, unsigned rights) {
    struct task *t = task_current();
    if (!t) return SYS_ENOSYS;

    unsigned r = rights ? rights : FD_RIGHTS_ALL;
    return (int64_t)fd_dup(t, fd, r, cloexec ? FD_FLAG_CLOEXEC : 0);
}

static int64_t sys_pread(int fd, uintptr_t buf, unsigned len, int64_t off) {
    struct task *t = task_current();
    if (!t) return SYS_ENOSYS;

    if (len > SYS_MAX_IO) len = SYS_MAX_IO;
    if (off < 0) return SYS_EINVAL;

    bool usr = in_user();
    uint8_t *iobuf = (uint8_t *)kmalloc(len ? len : 1);
    if (!iobuf) return SYS_ENOMEM;
    void *dst = usr ? (void *)iobuf : (void *)buf;

    struct kobject *o = fd_get_checked(t, fd, KOBJ_TYPE_ANY, FD_RIGHT_READ);
    if (!o) { kfree(iobuf); return SYS_EBADF; }
    if (!o->ops || !o->ops->read_at) { kobject_put(o); kfree(iobuf); return SYS_EBADF; }

    int64_t r = o->ops->read_at(o, dst, len, (uint64_t)off);
    kobject_put(o);
    if (usr && r > 0 && !copyout((void *)buf, iobuf, (size_t)r)) { kfree(iobuf); return SYS_EFAULT; }
    kfree(iobuf);
    return r;
}

static void fill_stat(struct sys_stat *out, const fs_node_t *n) {
    memset(out, 0, sizeof *out);
    out->size = n->size;
    out->cluster = n->cluster;
    out->attr = n->attr;
    out->is_dir = n->is_dir ? 1 : 0;
    if (n->mode_valid) {
        out->mode = n->mode;
        out->uid = n->uid;
        out->gid = n->gid;
    } else {
        uint32_t m = n->is_dir ? 0755 : 0644;
        if (n->attr & FS_ATTR_READ_ONLY) m &= ~0222u;
        out->mode = m;
        out->uid = 0;
        out->gid = 0;
    }
    out->pad = ((n->attr & FS_ATTR_SYMLINK) ? 1u : 0u) |
               ((n->attr & FS_ATTR_FIFO) ? 2u : 0u);
    out->atime = n->atime;
    out->mtime = n->mtime;
    out->ctime = n->ctime;
    for (unsigned i = 0; i < SYS_MAX_NAME; i++) out->name[i] = (i < FS_MAX_NAME) ? n->name[i] : 0;
}

static int64_t sys_fstat(int fd, uintptr_t st) {
    struct task *t = task_current();
    if (!t) return SYS_ENOSYS;

    struct sys_stat kst;
    struct sys_stat *out = in_user() ? &kst : (struct sys_stat *)st;

    struct kobject *o = fd_get_checked(t, fd, KOBJ_TYPE_ANY, 0);
    if (!o) return SYS_EBADF;
    if (o->type != KOBJ_FILE) { kobject_put(o); return SYS_EBADF; }

    fill_stat(out, ((struct file *)o)->node);
    kobject_put(o);
    if (in_user() && !copyout((void *)st, out, sizeof(*out))) return SYS_EFAULT;
    return 0;
}

static int64_t sys_stat(uintptr_t path, uintptr_t st) {
    struct task *t = task_current();
    if (!t) return SYS_ENOSYS;

    if (!path) return SYS_EFAULT;

    struct sys_stat kst;
    struct sys_stat *out = in_user() ? &kst : (struct sys_stat *)st;

    char kpath[256];
    int cp_err = copy_path_resolved(path, kpath, sizeof(kpath));
    if (cp_err < 0) return cp_err;

    fs_node_t n;
    if (!fs_lookup(kpath, &n)) return SYS_ENOENT;

    fill_stat(out, &n);
    if (in_user() && !copyout((void *)st, out, sizeof(*out))) return SYS_EFAULT;
    return 0;
}

static int64_t sys_getdents(int fd, unsigned index, uintptr_t buf) {
    struct task *t = task_current();
    if (!t) return SYS_ENOSYS;

    struct sys_dirent kdent;
    memset(&kdent, 0, sizeof kdent);
    struct sys_dirent *out = in_user() ? &kdent : (struct sys_dirent *)buf;

    struct kobject *o = fd_get_checked(t, fd, KOBJ_TYPE_ANY, FD_RIGHT_GETDENT);
    if (!o) return SYS_EBADF;
    if (o->type != KOBJ_FILE) { kobject_put(o); return SYS_EBADF; }

    struct file *fl = (struct file *)o;
    int64_t ret = SYS_EINVAL;
    if (fl->node->is_dir) {
        fs_node_t n;
        if (fs_iterate(fl->node, index, &n)) {
            out->size = n.size;
            out->cluster = n.cluster;
            out->attr = n.attr;
            out->is_dir = n.is_dir ? 1 : 0;
            for (unsigned i = 0; i < SYS_MAX_NAME; i++) out->name[i] = (i < FS_MAX_NAME) ? n.name[i] : 0;
            ret = 1;
        } else {
            ret = 0;
        }
    }

    kobject_put(o);
    if (in_user() && ret > 0 && !copyout((void *)buf, out, sizeof(*out))) return SYS_EFAULT;
    return (int64_t)ret;
}

static int64_t sys_isatty(int fd) {
    struct task *t = task_current();
    if (!t) return SYS_ENOSYS;

    struct kobject *o = fd_get_checked(t, (int)fd, KOBJ_TYPE_ANY, 0);
    if (!o) return SYS_EBADF;

    bool tty = (o->type == KOBJ_CONSOLE || o->type == KOBJ_PTY_SLAVE || o->type == KOBJ_PTY_MASTER);
    kobject_put(o);
    return tty ? 1 : 0;
}

#define SYS_MMAP_LO   0x0000000100000000ULL
#define SYS_MMAP_HI   0x00007FFFFFFFF000ULL
#define SYS_FUTEX_WAIT 0
#define SYS_FUTEX_WAKE 1

static int64_t sys_mprotect(uint64_t addr, uint64_t len, unsigned prot) {
    struct task *t = task_current();
    if (!t || !in_user()) return SYS_EINVAL;
    if (len == 0 || addr > USER_MAX - len) return SYS_EINVAL;
    if (addr & (PAGE_SIZE - 1)) return SYS_EINVAL;
    if (prot & ~(ABI_MMAP_PROT_READ | ABI_MMAP_PROT_WRITE | ABI_MMAP_PROT_EXEC)) return SYS_EINVAL;

    uint8_t vprot = 0;
    if (prot & ABI_MMAP_PROT_READ) vprot |= VM_PROT_READ;
    if (prot & ABI_MMAP_PROT_WRITE) vprot |= VM_PROT_WRITE;
    if (prot & ABI_MMAP_PROT_EXEC) vprot |= VM_PROT_EXEC;

    struct vm_region *r = vm_region_find(t->vs, addr);
    if (r && (vprot & ~r->maxprot)) return SYS_EACCES;

    size_t pages = (size_t)((len + PAGE_SIZE - 1) / PAGE_SIZE);

    if (!vm_protect(t->vs, addr, pages, vprot)) return SYS_ENOMEM;
    return 0;
}

static int64_t sys_mmap_anon(uint64_t addr, uint64_t len, unsigned prot, unsigned flags) {
    struct task *t = task_current();
    if (!t || !in_user()) return SYS_EINVAL;
    if (len == 0 || len > SYS_MMAP_HI - SYS_MMAP_LO) return SYS_EINVAL;
    if ((flags & ABI_MMAP_FIXED) && !user_range_ok(addr, len)) return SYS_EINVAL;
    if (prot & ~(ABI_MMAP_PROT_READ | ABI_MMAP_PROT_WRITE | ABI_MMAP_PROT_EXEC)) return SYS_EINVAL;

    uint8_t vprot = 0;
    if (prot & ABI_MMAP_PROT_READ) vprot |= VM_PROT_READ;
    if (prot & ABI_MMAP_PROT_WRITE) vprot |= VM_PROT_WRITE;
    if (prot & ABI_MMAP_PROT_EXEC) vprot |= VM_PROT_EXEC;

    size_t pages = (size_t)((len + PAGE_SIZE - 1) / PAGE_SIZE);
    size_t bytes = pages * PAGE_SIZE;

    preempt_disable();
    vaddr_t base = 0;
    if (flags & ABI_MMAP_FIXED) {
        if (addr & (PAGE_SIZE - 1)) { preempt_enable(); return SYS_EINVAL; }
        base = addr;
        vm_free_range(t->vs, base, base + bytes);
        vm_region_remove_range(t->vs, base, base + bytes);
    } else if (!vm_find_free(t->vs, SYS_MMAP_LO, SYS_MMAP_HI, bytes, &base)) {
        preempt_enable();
        return SYS_ENOMEM;
    }
    if (vm_region_add(t->vs, base, base + bytes, vprot, VM_BACKING_ANON) != 0) {
        preempt_enable();
        return SYS_ENOMEM;
    }
    if (!vm_map_anon_demand(t->vs, base, pages, vprot)) {
        vm_region_remove(t->vs, base, base + bytes);
        preempt_enable();
        return SYS_ENOMEM;
    }
    preempt_enable();
    return (int64_t)base;
}

static int64_t sys_mmap_file(uint64_t addr, uint64_t len, unsigned prot,
                             unsigned flags, int fd, int64_t offset);

static int64_t sys_mmap_ext(uint64_t addr, uint64_t len, unsigned prot, unsigned flags,
                            int fd, int64_t offset) {
    if (fd < 0) return sys_mmap_anon(addr, len, prot, flags);

    struct task *t = task_current();
    if (!t || !in_user()) return SYS_EINVAL;
    struct kobject *o = fd_get_checked(t, fd, KOBJ_TYPE_ANY, 0);
    if (!o) return SYS_EBADF;
    bool is_file = (o->type == KOBJ_FILE);
    bool has_mmap = o->ops && o->ops->mmap;
    kobject_put(o);
    if (!is_file && has_mmap) {
        uint8_t vprot = 0;
        if (prot & ABI_MMAP_PROT_READ) vprot |= VM_PROT_READ;
        if (prot & ABI_MMAP_PROT_WRITE) vprot |= VM_PROT_WRITE;
        uint64_t out = 0;
        int r = fd_mmap(t, fd, addr, len, vprot, &out);
        if (r < 0) return r;
        return (int64_t)out;
    }
    return sys_mmap_file(addr, len, prot, flags, fd, offset);
}

#define BRK_RESERVE (256u << 20)

/*
 * The break is one demand-mapped reservation; pages fault in
 * zeroed on first touch, so growing is just moving brk_cur.
 */
static int64_t sys_brk(uint64_t addr) {
    struct task *t = task_current();
    if (!t || !in_user() || !t->vs) return SYS_EINVAL;

    struct vm_region *r = t->brk_base ? vm_region_find(t->vs, t->brk_base) : NULL;
    if (!r || r->start != t->brk_base || r->backing != VM_BACKING_ANON) {
        vaddr_t base = 0;
        if (!vm_find_free(t->vs, SYS_MMAP_LO, SYS_MMAP_HI, BRK_RESERVE, &base))
            return SYS_ENOMEM;
        if (vm_region_add(t->vs, base, base + BRK_RESERVE,
                          VM_PROT_READ | VM_PROT_WRITE, VM_BACKING_ANON) != 0)
            return SYS_ENOMEM;
        if (!vm_map_anon_demand(t->vs, base, BRK_RESERVE / PAGE_SIZE,
                                VM_PROT_READ | VM_PROT_WRITE)) {
            vm_region_remove(t->vs, base, base + BRK_RESERVE);
            return SYS_ENOMEM;
        }
        t->brk_base = base;
        t->brk_cur = base;
    }

    if (addr) {
        if (addr < t->brk_base || addr >= t->brk_base + BRK_RESERVE)
            return (int64_t)t->brk_cur;
        uint64_t old = t->brk_cur;
        uint64_t a_old = (old + PAGE_SIZE - 1) & ~(uint64_t)(PAGE_SIZE - 1);
        uint64_t a_new = (addr + PAGE_SIZE - 1) & ~(uint64_t)(PAGE_SIZE - 1);
        if (addr > old && a_new > a_old) {
            struct vm_region *gr = vm_region_find(t->vs, a_old);
            if (!gr || gr->start > a_old) {
                if (vm_region_add(t->vs, a_old, a_new, VM_PROT_READ | VM_PROT_WRITE, VM_BACKING_ANON) != 0)
                    return (int64_t)t->brk_cur;
                if (!vm_map_anon_demand(t->vs, a_old, (a_new - a_old) / PAGE_SIZE,
                                        VM_PROT_READ | VM_PROT_WRITE))
                    return (int64_t)t->brk_cur;
            }
        } else if (addr < old && a_old > a_new) {
            vm_free_range(t->vs, a_new, a_old);
            vm_region_remove_range(t->vs, a_new, a_old);
        }
        t->brk_cur = addr;
    }
    return (int64_t)t->brk_cur;
}

static int64_t sys_mmap(uint64_t len, unsigned prot, unsigned flags) {
    struct task *t = task_current();
    if (!t || !in_user()) return SYS_EINVAL;
    if (len == 0 || len > SYS_MMAP_HI - SYS_MMAP_LO) return SYS_EINVAL;
    if (!(flags & ABI_MMAP_ANON)) return SYS_EINVAL;
    if (prot & ~(ABI_MMAP_PROT_READ | ABI_MMAP_PROT_WRITE | ABI_MMAP_PROT_EXEC)) return SYS_EINVAL;

    uint8_t vprot = 0;
    if (prot & ABI_MMAP_PROT_READ) vprot |= VM_PROT_READ;
    if (prot & ABI_MMAP_PROT_WRITE) vprot |= VM_PROT_WRITE;
    if (prot & ABI_MMAP_PROT_EXEC) vprot |= VM_PROT_EXEC;

    size_t pages = (size_t)((len + PAGE_SIZE - 1) / PAGE_SIZE);
    size_t bytes = pages * PAGE_SIZE;

    preempt_disable();
    vaddr_t base = 0;
    if (!vm_find_free(t->vs, SYS_MMAP_LO, SYS_MMAP_HI, bytes, &base)) {
        preempt_enable();
        return SYS_ENOMEM;
    }
    if (vm_region_add(t->vs, base, base + bytes, vprot, VM_BACKING_ANON) != 0) {
        preempt_enable();
        return SYS_ENOMEM;
    }
    if (!vm_map_anon_demand(t->vs, base, pages, vprot)) {
        vm_region_remove(t->vs, base, base + bytes);
        preempt_enable();
        return SYS_ENOMEM;
    }
    preempt_enable();
    return (int64_t)base;
}

static int64_t sys_mmap_file(uint64_t addr, uint64_t len, unsigned prot, unsigned flags,
                             int fd, int64_t offset) {
    struct task *t = task_current();
    if (!t || !in_user()) return SYS_EINVAL;
    if (len == 0 || len > SYS_MMAP_HI - SYS_MMAP_LO) return SYS_EINVAL;
    if ((flags & ABI_MMAP_FIXED) && !user_range_ok(addr, len)) return SYS_EINVAL;
    if (offset < 0) return SYS_EINVAL;
    if (offset % PAGE_SIZE) return SYS_EINVAL;
    if (prot & ~(ABI_MMAP_PROT_READ | ABI_MMAP_PROT_WRITE | ABI_MMAP_PROT_EXEC)) return SYS_EINVAL;
    if ((prot & ABI_MMAP_PROT_WRITE) && !(prot & ABI_MMAP_PROT_READ)) return SYS_EINVAL;

    bool shared = (flags & ABI_MMAP_SHARED) != 0;
    bool private_map = (flags & ABI_MMAP_PRIVATE) != 0;
    if (shared == private_map) return SYS_EINVAL;

    struct kobject *o = fd_get_checked(t, fd, KOBJ_FILE, FD_RIGHT_READ);
    if (!o) return SYS_EBADF;
    struct file *f = (struct file *)o;
    uint16_t rights = 0;
    fd_get_rights(t, fd, &rights);
    bool can_write = f->writable && (rights & FD_RIGHT_WRITE);
    if (shared && (prot & ABI_MMAP_PROT_WRITE) && !can_write) {
        kobject_put(o);
        return SYS_EACCES;
    }
    fs_node_t node = *f->node;
    kobject_put(o);

    if (node.is_dir) return SYS_EINVAL;
    if (!node.cache_key) return SYS_EOPNOTSUPP;

    struct pcache_file *c = pcache_acquire(&node);
    if (!c) return SYS_ENOMEM;

    size_t pages = (size_t)((len + PAGE_SIZE - 1) / PAGE_SIZE);
    uint32_t first_page = (uint32_t)(offset / PAGE_SIZE);

    paddr_t *phys = kmalloc(sizeof(paddr_t) * pages);
    uint8_t *own_flag = kmalloc(pages);
    if (!phys || !own_flag) {
        if (phys) kfree(phys);
        if (own_flag) kfree(own_flag);
        pcache_release(c);
        return SYS_ENOMEM;
    }
    memset(phys, 0, sizeof(paddr_t) * pages);
    memset(own_flag, 0, pages);

    uint8_t vprot = 0;
    if (prot & ABI_MMAP_PROT_READ) vprot |= VM_PROT_READ;
    if (prot & ABI_MMAP_PROT_WRITE) vprot |= VM_PROT_WRITE;
    if (prot & ABI_MMAP_PROT_EXEC) vprot |= VM_PROT_EXEC;

    for (size_t i = 0; i < pages; i++) {
        uint32_t idx = first_page + (uint32_t)i;
        if (idx < c->npages) {
            if (!pcache_ensure_page(c, idx)) {
                for (size_t j = 0; j < i; j++)
                    if (own_flag[j]) pmm_free(phys[j], 1);
                kfree(phys);
                kfree(own_flag);
                pcache_release(c);
                return SYS_ENOMEM;
            }
            phys[i] = c->phys[idx];
            continue;
        }
        paddr_t p;
        pmm_set_tag(PMM_TAG_USER);
        bool got = pmm_alloc(&p, 1);
        pmm_set_tag(PMM_TAG_NONE);
        if (!got) {
            for (size_t j = 0; j < i; j++)
                if (own_flag[j]) pmm_free(phys[j], 1);
            kfree(phys);
            kfree(own_flag);
            pcache_release(c);
            return SYS_ENOMEM;
        }
        phys[i] = p;
        own_flag[i] = 1;
        uint8_t *dst = (uint8_t *)(vmm_hhdm_offset + p);
        memset(dst, 0, PAGE_SIZE);
    }

    preempt_disable();
    vaddr_t base = 0;
    if (flags & ABI_MMAP_FIXED) {
        if (addr & (PAGE_SIZE - 1)) {
            preempt_enable();
            for (size_t j = 0; j < pages; j++)
                if (own_flag[j]) pmm_free(phys[j], 1);
            kfree(phys);
            kfree(own_flag);
            pcache_release(c);
            return SYS_EINVAL;
        }
        base = addr;
        vm_free_range(t->vs, base, base + pages * PAGE_SIZE);
        vm_region_remove_range(t->vs, base, base + pages * PAGE_SIZE);
    } else if (!vm_find_free(t->vs, SYS_MMAP_LO, SYS_MMAP_HI, pages * PAGE_SIZE, &base)) {
        preempt_enable();
        for (size_t j = 0; j < pages; j++)
            if (own_flag[j]) pmm_free(phys[j], 1);
        kfree(phys);
        kfree(own_flag);
        pcache_release(c);
        return SYS_ENOMEM;
    }
    if (vm_region_add(t->vs, base, base + pages * PAGE_SIZE, vprot, VM_BACKING_FILE) != 0) {
        preempt_enable();
        for (size_t j = 0; j < pages; j++)
            if (own_flag[j]) pmm_free(phys[j], 1);
        kfree(phys);
        kfree(own_flag);
        pcache_release(c);
        return SYS_ENOMEM;
    }
    if (shared && !can_write) {
        struct vm_region *r = vm_region_find(t->vs, base);
        if (r) r->maxprot = (uint8_t)~VM_PROT_WRITE;
    }
    bool mapped = true;
    for (size_t i = 0; i < pages; i++) {
        uint32_t idx = first_page + (uint32_t)i;
        bool cowpage = !shared && idx < c->npages;
        bool ok;
        if (cowpage)
            ok = vm_commit_cow(t->vs, base + i * PAGE_SIZE, phys[i], 1, vprot);
        else
            ok = vm_commit(t->vs, base + i * PAGE_SIZE, phys[i], 1, vprot, false);
        if (!ok) {
            mapped = false;
            break;
        }
    }
    preempt_enable();

    if (!mapped) {
        vm_free_range(t->vs, base, base + pages * PAGE_SIZE);
        vm_region_remove(t->vs, base, base + pages * PAGE_SIZE);
        for (size_t j = 0; j < pages; j++)
            if (own_flag[j]) pmm_free(phys[j], 1);
        kfree(phys);
        kfree(own_flag);
        pcache_release(c);
        return SYS_ENOMEM;
    }

    if (shared) pcache_mark_dirty(c, first_page, (uint32_t)pages);

    if (!pcache_map_add(c, node.cache_key, shared, first_page, (uint32_t)pages, base,
                        pages, phys, own_flag)) {
        vm_free_range(t->vs, base, base + pages * PAGE_SIZE);
        vm_region_remove(t->vs, base, base + pages * PAGE_SIZE);
        for (size_t j = 0; j < pages; j++)
            if (own_flag[j]) pmm_free(phys[j], 1);
        kfree(phys);
        kfree(own_flag);
        pcache_release(c);
        return SYS_ENOMEM;
    }

    return (int64_t)base;
}


static int64_t sys_msync(uint64_t addr, uint64_t len, unsigned flags) {
    (void)flags;
    struct task *t = task_current();
    if (!t || !in_user()) return SYS_EINVAL;
    if (len == 0 || (addr & (PAGE_SIZE - 1))) return SYS_EINVAL;

    size_t pages = (size_t)((len + PAGE_SIZE - 1) / PAGE_SIZE);
    struct vm_region *r = vm_region_find(t->vs, addr);
    if (!r) return SYS_EINVAL;
    if (r->backing != VM_BACKING_FILE) return 0;
    pcache_sync_addr(addr, pages);
    return 0;
}

static int64_t sys_mremap(uint64_t old_addr, uint64_t old_size, uint64_t new_size,
                          unsigned flags) {
    struct task *t = task_current();
    if (!t || !in_user()) return SYS_EINVAL;
    if (flags & ~ABI_MREMAP_MAYMOVE) return SYS_EINVAL;
    if (old_size == 0 || new_size == 0 || new_size > SYS_MMAP_HI - SYS_MMAP_LO ||
        !user_range_ok(old_addr, old_size)) return SYS_EINVAL;
    if (old_addr & (PAGE_SIZE - 1)) return SYS_EINVAL;
    if (old_size % PAGE_SIZE || new_size % PAGE_SIZE) return SYS_EINVAL;

    struct vm_region *r = vm_region_find(t->vs, old_addr);
    if (!r || r->start != old_addr || r->end != old_addr + old_size) return SYS_EINVAL;

    uint8_t prot = r->prot;
    uint8_t maxprot = r->maxprot;
    uint8_t backing = r->backing;
    size_t oldpages = (size_t)(old_size / PAGE_SIZE);
    size_t newpages = (size_t)(new_size / PAGE_SIZE);
    if (newpages == oldpages) return (int64_t)old_addr;

    bool filed = (backing == VM_BACKING_FILE);
    struct pcache_map m;
    if (filed && !pcache_map_info(old_addr, &m)) return SYS_EINVAL;
    struct pcache_file *c = filed ? m.file : NULL;

    if (newpages < oldpages) {
        if (filed && m.phys && m.own_flag) {
            paddr_t *np = kmalloc(sizeof(paddr_t) * newpages);
            uint8_t *nf = kmalloc(newpages);
            if (np && nf) {
                memcpy(np, m.phys, sizeof(paddr_t) * newpages);
                memcpy(nf, m.own_flag, newpages);
                pcache_map_update(old_addr, old_addr, oldpages, newpages, np, nf);
            } else {
                if (np) kfree(np);
                if (nf) kfree(nf);
            }
        }
        preempt_disable();
        vm_free_range(t->vs, old_addr + newpages * PAGE_SIZE, old_addr + old_size);
        r->end = old_addr + new_size;
        preempt_enable();
        return (int64_t)old_addr;
    }

    bool maymove = (flags & ABI_MREMAP_MAYMOVE) != 0;
    vaddr_t base = old_addr;
    preempt_disable();
    if (maymove) {
        if (!vm_find_free(t->vs, SYS_MMAP_LO, SYS_MMAP_HI, new_size, &base)) {
            preempt_enable();
            return SYS_ENOMEM;
        }
    } else {
        struct vm_region *nxt = vm_region_find(t->vs, old_addr + old_size);
        if (nxt && nxt->start < old_addr + new_size) {
            preempt_enable();
            return SYS_ENOMEM;
        }
    }
    preempt_enable();

    paddr_t *phys = kmalloc(sizeof(paddr_t) * newpages);
    uint8_t *flag = kmalloc(newpages);
    uint8_t *fresh = kmalloc(newpages);
    if (!phys || !flag || !fresh) {
        if (phys) kfree(phys);
        if (flag) kfree(flag);
        if (fresh) kfree(fresh);
        return SYS_ENOMEM;
    }
    memset(phys, 0, sizeof(paddr_t) * newpages);
    memset(flag, 0, newpages);
    memset(fresh, 0, newpages);

    for (size_t i = 0; i < oldpages; i++) {
        uint64_t entry = vmm_query_in(t->vs->pml4, old_addr + i * PAGE_SIZE);
        if (entry & PAGE_PRESENT) {
            phys[i] = entry & VMM_PT_ADDR_MASK;
            flag[i] = (entry & PAGE_OWNED) ? 1 : 0;
            continue;
        }
        paddr_t p;
        pmm_set_tag(PMM_TAG_USER);
        bool got = pmm_alloc(&p, 1);
        pmm_set_tag(PMM_TAG_NONE);
        if (!got) { kfree(phys); kfree(flag); kfree(fresh); return SYS_ENOMEM; }
        memset((void *)(vmm_hhdm_offset + p), 0, PAGE_SIZE);
        phys[i] = p;
        flag[i] = 1;
        fresh[i] = 1;
    }

    for (size_t i = oldpages; i < newpages; i++) {
        uint32_t idx = (filed ? m.first_page : 0) + (uint32_t)i;
        if (filed && c && idx < c->npages) pcache_ensure_page(c, idx);
        if (filed && m.shared && c && idx < c->npages && c->phys[idx]) {
            phys[i] = c->phys[idx];
            continue;
        }
        paddr_t p;
        pmm_set_tag(PMM_TAG_USER);
        bool got = pmm_alloc(&p, 1);
        pmm_set_tag(PMM_TAG_NONE);
        if (!got) { for (size_t j = 0; j < newpages; j++) if (fresh[j]) pmm_free(phys[j], 1);
                    kfree(phys); kfree(flag); kfree(fresh); return SYS_ENOMEM; }
        memset((void *)(vmm_hhdm_offset + p), 0, PAGE_SIZE);
        if (filed && c && idx < c->npages && c->phys[idx]) {
            uint8_t *src = (uint8_t *)(vmm_hhdm_offset + c->phys[idx]);
            uint64_t foff = (uint64_t)idx * PAGE_SIZE;
            uint64_t left = c->size > foff ? c->size - foff : 0;
            uint32_t chunk = left > PAGE_SIZE ? PAGE_SIZE : (uint32_t)left;
            if (chunk) memcpy((void *)(vmm_hhdm_offset + p), src, chunk);
        }
        phys[i] = p;
        flag[i] = 1;
        fresh[i] = 1;
    }

    bool owned = !(filed && m.shared);
    size_t commit_start = (base == old_addr) ? oldpages : 0;
    for (size_t i = commit_start; i < newpages; i++) {
        if (!phys[i]) { for (size_t j = 0; j < newpages; j++) if (fresh[j]) pmm_free(phys[j], 1);
                        kfree(phys); kfree(flag); kfree(fresh); return SYS_ENOMEM; }
        if (!vm_commit(t->vs, base + i * PAGE_SIZE, phys[i], 1, prot, owned)) {
            vmm_unmap_from(t->vs->pml4, base + commit_start * PAGE_SIZE, i - commit_start);
            for (size_t j = 0; j < newpages; j++) if (fresh[j]) pmm_free(phys[j], 1);
            kfree(phys); kfree(flag); kfree(fresh);
            return SYS_ENOMEM;
        }
    }

    if (base != old_addr) {
        vmm_unmap_keep(t->vs->pml4, old_addr, oldpages);
        vm_region_remove(t->vs, old_addr, old_addr + old_size);
        struct vm_region *nr = NULL;
        preempt_disable();
        if (vm_region_add(t->vs, base, base + new_size, prot, backing) == 0) {
            nr = vm_region_find(t->vs, base);
            if (nr) { nr->maxprot = maxprot; }
        }
        preempt_enable();
        if (!nr) {
            vmm_unmap_keep(t->vs->pml4, base, newpages);
            for (size_t j = 0; j < newpages; j++) if (fresh[j]) pmm_free(phys[j], 1);
            kfree(phys); kfree(flag); kfree(fresh);
            return SYS_ENOMEM;
        }
    } else {
        r->end = old_addr + new_size;
    }

    if (filed) {
        pcache_map_update(old_addr, base, oldpages, newpages, phys, flag);
    } else {
        kfree(phys);
        kfree(flag);
    }
    kfree(fresh);
    return (int64_t)base;
}

static int64_t sys_munmap(uint64_t addr, uint64_t len) {
    struct task *t = task_current();
    if (!t || !in_user()) return SYS_EINVAL;
    if (len == 0 || (addr & (PAGE_SIZE - 1)) || !user_range_ok(addr, len)) return SYS_EINVAL;

    size_t pages = (size_t)((len + PAGE_SIZE - 1) / PAGE_SIZE);
    vaddr_t end = addr + (uint64_t)pages * PAGE_SIZE;
    if (end <= addr) return SYS_EINVAL;

    struct vm_region *r = vm_region_find(t->vs, addr);
    if (!r || (r->backing != VM_BACKING_ANON && r->backing != VM_BACKING_PHYS &&
               r->backing != VM_BACKING_FILE)) return SYS_EINVAL;
    bool exact = (r->start == addr && r->end == end);

    preempt_disable();
    vm_free_range(t->vs, addr, end);
    vm_region_remove_range(t->vs, addr, end);
    preempt_enable();

    if (exact) pcache_map_remove(addr, pages);
    return 0;
}

static int64_t sys_fb_map(uintptr_t out_ptr) {
    struct task *t = task_current();
    if (!t || !in_user()) return SYS_EINVAL;

    {
        extern bool gfx_claim(uint32_t pid);
        if (!gfx_claim(t->pid)) return -16;
    }

    struct sys_fb info;
    if (!video_query(&info)) return SYS_ENODEV;

    uint64_t phys = info.phys;
    uint64_t off = phys & (PAGE_SIZE - 1);
    uint64_t phys_aligned = phys & ~(uint64_t)(PAGE_SIZE - 1);
    uint64_t bytes = (uint64_t)info.pitch * info.height + off;
    size_t pages = (size_t)((bytes + PAGE_SIZE - 1) / PAGE_SIZE);
    size_t map_bytes = pages * PAGE_SIZE;

    preempt_disable();
    vaddr_t base = 0;
    if (!vm_find_free(t->vs, SYS_MMAP_LO, SYS_MMAP_HI, map_bytes, &base)) {
        preempt_enable();
        { extern void gfx_release(uint32_t pid); gfx_release(t->pid); }
        return SYS_ENOMEM;
    }
    if (vm_region_add(t->vs, base, base + map_bytes, VM_PROT_READ | VM_PROT_WRITE,
                      VM_BACKING_PHYS) != 0) {
        preempt_enable();
        { extern void gfx_release(uint32_t pid); gfx_release(t->pid); }
        return SYS_ENOMEM;
    }
    if (!vm_map_phys(t->vs, base, phys_aligned, pages, VM_PROT_READ | VM_PROT_WRITE)) {
        vm_region_remove(t->vs, base, base + map_bytes);
        preempt_enable();
        { extern void gfx_release(uint32_t pid); gfx_release(t->pid); }
        return SYS_ENOMEM;
    }
    preempt_enable();

    info.phys = base + off;
    if (!copyout((void *)out_ptr, &info, sizeof info)) {
        preempt_disable();
        vm_free_range(t->vs, base, base + map_bytes);
        vm_region_remove(t->vs, base, base + map_bytes);
        preempt_enable();
        { extern void gfx_release(uint32_t pid); gfx_release(t->pid); }
        return SYS_EFAULT;
    }
    return 0;
}

static uint64_t clock_ns_now(void) {
    if (hpet_available()) return hpet_nanoseconds();
    uint32_t hz = pit_frequency();
    if (!hz) return 0;
    return (uint64_t)pit_get_ticks() * 1000000000ULL / hz;
}

static int64_t sys_clock_gettime(unsigned clk, uintptr_t ts) {
    if (!ts) return SYS_EFAULT;

    struct sys_timespec out;
    uint64_t ns = clock_ns_now();

    if (clk == ABI_CLOCK_MONOTONIC) {
        out.sec = (int64_t)(ns / 1000000000ULL);
        out.nsec = (int64_t)(ns % 1000000000ULL);
    } else if (clk == ABI_CLOCK_REALTIME) {
        int64_t base = rtc_unix_time();
        out.sec = base + (int64_t)(ns / 1000000000ULL);
        out.nsec = (int64_t)(ns % 1000000000ULL);
    } else {
        return SYS_EINVAL;
    }

    if (in_user()) {
        if (!copyout((void *)ts, &out, sizeof(out))) return SYS_EFAULT;
    } else {
        *(struct sys_timespec *)ts = out;
    }
    return 0;
}

static void *futex_key(struct task *t, uintptr_t addr) {
    (void)t;
    return (void *)(addr & ~(uintptr_t)0x3);
}

static int64_t sys_futex(uintptr_t addr, unsigned op, uint32_t val, uintptr_t ts) {
    struct task *t = task_current();
    if (!t || !in_user()) return SYS_EINVAL;
    if (!addr || (addr & 3)) return SYS_EINVAL;
    op &= 0x7F;
    void *key = futex_key(t, addr);

    if (op == SYS_FUTEX_WAIT) {
        uint64_t deadline = 0;
        if (ts) {
            struct sys_timespec kts;
            if (!copyin(&kts, (const void *)ts, sizeof(kts))) return SYS_EFAULT;
            if (kts.sec < 0 || kts.nsec < 0 || kts.nsec >= 1000000000LL) return SYS_EINVAL;
            uint64_t ms = (uint64_t)kts.sec * 1000 + ((uint64_t)kts.nsec + 999999) / 1000000;
            deadline = pit_get_ticks() + pit_ms_to_ticks(ms);
        }
        return task_futex_wait(key, addr, val, deadline);
    }
    if (op == SYS_FUTEX_WAKE) {
        return (int64_t)task_wake_chan_n(key, val);
    }
    return SYS_EINVAL;
}

static int64_t sys_set_fs_base(uint64_t base) {
    struct task *t = task_current();
    if (!t || !in_user()) return SYS_EINVAL;
    if (base >= USER_MAX) return SYS_EINVAL;
    t->fs_base = base;
    msr_write(MSR_FS_BASE, base);
    return 0;
}

static int64_t sys_getpid(void) {
    struct task *t = task_current();
    if (!t) return SYS_ENOSYS;
    return t->pid;
}

static int64_t sys_getppid(void) {
    struct task *t = task_current();
    if (!t) return SYS_ENOSYS;
    return (int64_t)(int32_t)t->parent_pid;
}

static int64_t sys_getuid(void) {
    struct task *t = task_current();
    return t ? t->uid : SYS_ENOSYS;
}
static int64_t sys_geteuid(void) {
    struct task *t = task_current();
    return t ? t->euid : SYS_ENOSYS;
}
static int64_t sys_getgid(void) {
    struct task *t = task_current();
    return t ? t->gid : SYS_ENOSYS;
}
static int64_t sys_getegid(void) {
    struct task *t = task_current();
    return t ? t->egid : SYS_ENOSYS;
}

static int64_t sys_getresid(uint64_t rp, uint64_t ep, uint64_t sp,
                            uint32_t r, uint32_t e, uint32_t s) {
    struct task *t = task_current();
    if (!t || !in_user()) return SYS_EINVAL;
    if (rp && !copyout((void *)rp, &r, sizeof(r))) return SYS_EFAULT;
    if (ep && !copyout((void *)ep, &e, sizeof(e))) return SYS_EFAULT;
    if (sp && !copyout((void *)sp, &s, sizeof(s))) return SYS_EFAULT;
    return 0;
}
static int64_t sys_getresuid(uint64_t r, uint64_t e, uint64_t s) {
    struct task *t = task_current();
    return t ? sys_getresid(r, e, s, t->uid, t->euid, t->suid) : SYS_ENOSYS;
}
static int64_t sys_getresgid(uint64_t r, uint64_t e, uint64_t s) {
    struct task *t = task_current();
    return t ? sys_getresid(r, e, s, t->gid, t->egid, t->sgid) : SYS_ENOSYS;
}

#define CRED_NONE ((uint32_t)-1)

static int64_t sys_setresid(uint64_t rp, uint64_t ep, uint64_t sp, bool is_gid) {
    struct task *t = task_current();
    if (!t || !in_user()) return SYS_EINVAL;
    if (!rp && !ep && !sp) return SYS_EINVAL;

    uint32_t nr = CRED_NONE, ne = CRED_NONE, ns = CRED_NONE;
    if (rp && !copyin(&nr, (const void *)rp, sizeof(nr))) return SYS_EFAULT;
    if (ep && !copyin(&ne, (const void *)ep, sizeof(ne))) return SYS_EFAULT;
    if (sp && !copyin(&ns, (const void *)sp, sizeof(ns))) return SYS_EFAULT;

    uint32_t r = is_gid ? t->gid : t->uid;
    uint32_t e = is_gid ? t->egid : t->euid;
    uint32_t s = is_gid ? t->sgid : t->suid;
    bool root = (t->euid == 0);

    if (!root) {
        if (nr != CRED_NONE && nr != r && nr != e && nr != s) return SYS_EPERM;
        if (ne != CRED_NONE && ne != r && ne != e && ne != s) return SYS_EPERM;
        if (ns != CRED_NONE && ns != r && ns != e && ns != s) return SYS_EPERM;
    }

    if (nr != CRED_NONE) { if (is_gid) t->gid = nr; else t->uid = nr; }
    if (ne != CRED_NONE) { if (is_gid) t->egid = ne; else t->euid = ne; }
    if (ns != CRED_NONE) { if (is_gid) t->sgid = ns; else t->suid = ns; }
    return 0;
}

static int64_t sys_getgroups(int size, uintptr_t list) {
    struct task *t = task_current();
    if (!t) return SYS_ENOSYS;
    int n = (int)t->ngroups;
    if (size == 0) return n;
    if (size < n) return SYS_EINVAL;
    if (!list) return SYS_EFAULT;
    if (!copyout((void *)list, t->groups, (size_t)n * sizeof(uint32_t))) return SYS_EFAULT;
    return n;
}

static int64_t sys_setgroups(int size, uintptr_t list) {
    struct task *t = task_current();
    if (!t || !in_user()) return SYS_EINVAL;
    if (t->euid != 0) return SYS_EPERM;
    if (size < 0 || size > 16) return SYS_EINVAL;
    if (size > 0) {
        if (!list) return SYS_EFAULT;
        if (!copyin(t->groups, (const void *)list, (size_t)size * sizeof(uint32_t))) return SYS_EFAULT;
    }
    t->ngroups = (uint32_t)size;
    return 0;
}

static bool parse_sockaddr(const void *uaddr, uint32_t alen, uint32_t *ip, uint16_t *port) {
    if (!uaddr || alen < 8) return false;
    uint8_t buf[8];
    if (!copyin(buf, uaddr, 8)) return false;
    uint16_t family = (uint16_t)(buf[0] | (buf[1] << 8));
    if (family != 2) return false;
    *port = (uint16_t)((buf[2] << 8) | buf[3]);
    *ip = ((uint32_t)buf[4] << 24) | ((uint32_t)buf[5] << 16) |
          ((uint32_t)buf[6] << 8) | buf[7];
    return true;
}

static int64_t sys_socket(int domain, int type, int protocol) {
    if (!in_user()) return SYS_EINVAL;
    return net_socket_create(domain, type, protocol);
}

static int64_t sys_socketpair(int domain, int type, int protocol, uintptr_t sv) {
    struct task *t = task_current();
    if (!t || !in_user()) return SYS_EINVAL;
    if (domain != 1) return -97;
    if ((type & 0xF) != 1 || protocol != 0) return SYS_EINVAL;
    if (!sv) return SYS_EFAULT;

    uint16_t flags = 0;
    if (type & 0x800) flags |= FD_FLAG_NONBLOCK;
    if (type & 0x80000) flags |= FD_FLAG_CLOEXEC;

    int fds[2];
    if (socketpair_create(t, fds, flags)) return SYS_ENOMEM;
    if (!copyout((void *)sv, fds, sizeof fds)) {
        fd_close(t, fds[0]);
        fd_close(t, fds[1]);
        return SYS_EFAULT;
    }
    return 0;
}

#define SYS_MSG_DONTWAIT 0x40
#define SYS_MSG_CTRUNC   0x8

static int64_t sys_sendmsg(int fd, uintptr_t hdr_ptr, int flags) {
    struct task *t = task_current();
    if (!t || !in_user()) return SYS_EINVAL;
    if (!hdr_ptr) return SYS_EFAULT;

    struct sys_msghdr hdr;
    if (!copyin(&hdr, (const void *)hdr_ptr, sizeof hdr)) return SYS_EFAULT;
    if (hdr.name) return SYS_EINVAL;
    if (hdr.iovlen < 0 || hdr.iovlen > 64) return SYS_EINVAL;
    if (hdr.iovlen > 0 && !hdr.iov) return SYS_EFAULT;

    struct kobject *o = fd_get_checked(t, fd, KOBJ_SOCKETPAIR, FD_RIGHT_WRITE);
    if (!o) return SYS_EBADF;

    struct pipe_iovec iov[64];
    for (int i = 0; i < hdr.iovlen; i++) {
        struct sys_iovec ki;
        if (!copyin(&ki, (const void *)((uintptr_t)hdr.iov + i * sizeof ki), sizeof ki)) {
            fd_put(o);
            return SYS_EFAULT;
        }
        iov[i].base = ki.base;
        iov[i].len = ki.len > 0xFFFFFFFFULL ? 0xFFFFFFFFu : (uint32_t)ki.len;
    }

    struct kobject *objs[16];
    uint16_t rights[16];
    uint16_t flgs[16];
    int nfds = 0;

    if (hdr.control && hdr.controllen >= sizeof(struct sys_cmsghdr)) {
        uint8_t cbuf[2048];
        size_t clen = hdr.controllen > sizeof cbuf ? sizeof cbuf : hdr.controllen;
        if (!copyin(cbuf, hdr.control, clen)) {
            fd_put(o);
            return SYS_EFAULT;
        }
        size_t off = 0;
        while (off + sizeof(struct sys_cmsghdr) <= clen) {
            struct sys_cmsghdr ch;
            memcpy(&ch, cbuf + off, sizeof ch);
            if (ch.len < sizeof ch || off + ch.len > clen + sizeof ch) break;
            if (ch.level == 1 && ch.type == 1) {
                int n = (int)((ch.len - sizeof ch) / sizeof(int));
                if (n > 16) {
                    fd_put(o);
                    return SYS_EINVAL;
                }
                const int *fds = (const int *)(cbuf + off + sizeof ch);
                for (int j = 0; j < n; j++) {
                    struct kobject *fo = fd_get_checked(t, fds[j], KOBJ_TYPE_ANY, 0);
                    if (!fo) {
                        for (int k = 0; k < nfds; k++) kobject_put(objs[k]);
                        fd_put(o);
                        return SYS_EBADF;
                    }
                    objs[nfds] = fo;
                    fd_get_rights(t, fds[j], &rights[nfds]);
                    fd_get_status(t, fds[j], &flgs[nfds]);
                    nfds++;
                }
                break;
            }
            off += (ch.len + 7) & ~(size_t)7;
        }
    }

    uint16_t st = 0;
    fd_get_status(t, fd, &st);
    bool nonblock = (flags & SYS_MSG_DONTWAIT) || (st & FD_FLAG_NONBLOCK);
    int64_t r = sockpair_sendmsg(t, o, iov, hdr.iovlen, objs, rights, flgs, nfds, nonblock);
    fd_put(o);
    return r;
}

static int64_t sys_recvmsg(int fd, uintptr_t hdr_ptr, int flags) {
    struct task *t = task_current();
    if (!t || !in_user()) return SYS_EINVAL;
    if (!hdr_ptr) return SYS_EFAULT;

    struct sys_msghdr hdr;
    if (!copyin(&hdr, (const void *)hdr_ptr, sizeof hdr)) return SYS_EFAULT;
    if (hdr.name) return SYS_EINVAL;
    if (hdr.iovlen < 0 || hdr.iovlen > 64) return SYS_EINVAL;
    if (hdr.iovlen > 0 && !hdr.iov) return SYS_EFAULT;

    struct kobject *o = fd_get_checked(t, fd, KOBJ_SOCKETPAIR, FD_RIGHT_READ);
    if (!o) return SYS_EBADF;

    struct pipe_iovec iov[64];
    for (int i = 0; i < hdr.iovlen; i++) {
        struct sys_iovec ki;
        if (!copyin(&ki, (const void *)((uintptr_t)hdr.iov + i * sizeof ki), sizeof ki)) {
            fd_put(o);
            return SYS_EFAULT;
        }
        iov[i].base = ki.base;
        iov[i].len = ki.len > 0xFFFFFFFFULL ? 0xFFFFFFFFu : (uint32_t)ki.len;
    }

    int maxfds = 0;
    if (hdr.control && hdr.controllen >= sizeof(struct sys_cmsghdr))
        maxfds = (int)((hdr.controllen - sizeof(struct sys_cmsghdr)) / sizeof(int));
    if (maxfds > 16) maxfds = 16;

    uint16_t st = 0;
    fd_get_status(t, fd, &st);
    bool nonblock = (flags & SYS_MSG_DONTWAIT) || (st & FD_FLAG_NONBLOCK);

    int fd_out[16];
    int nfds_out = 0;
    bool ctrunc = false;
    int64_t r = sockpair_recvmsg(t, o, iov, hdr.iovlen, fd_out, maxfds,
                                 &nfds_out, &ctrunc, nonblock);
    fd_put(o);
    if (r < 0) return r;

    hdr.flags = 0;
    uint32_t new_controllen = 0;
    if (ctrunc) hdr.flags |= SYS_MSG_CTRUNC;

    if (nfds_out > 0 && hdr.control) {
        uint8_t cbuf[sizeof(struct sys_cmsghdr) + 16 * sizeof(int)];
        memset(cbuf, 0, sizeof cbuf);
        struct sys_cmsghdr ch;
        ch.len = (uint32_t)(sizeof ch + nfds_out * sizeof(int));
        ch.pad = 0;
        ch.level = 1;
        ch.type = 1;
        memcpy(cbuf, &ch, sizeof ch);
        memcpy(cbuf + sizeof ch, fd_out, nfds_out * sizeof(int));
        size_t space = (ch.len + 7) & ~(size_t)7;
        size_t to_copy = space < hdr.controllen ? space : hdr.controllen;
        if (!copyout(hdr.control, cbuf, to_copy)) {
            for (int j = 0; j < nfds_out; j++) fd_close(t, fd_out[j]);
            return SYS_EFAULT;
        }
        new_controllen = (uint32_t)to_copy;
        if (space > hdr.controllen) hdr.flags |= SYS_MSG_CTRUNC;
    } else if (ctrunc) {
        for (int j = 0; j < nfds_out; j++) fd_close(t, fd_out[j]);
    }

    hdr.controllen = new_controllen;
    if (!copyout((void *)hdr_ptr, &hdr, sizeof hdr)) {
        for (int j = 0; j < nfds_out; j++) fd_close(t, fd_out[j]);
        return SYS_EFAULT;
    }
    return r;
}

static int64_t sys_bind(int fd, uintptr_t addr, uint32_t addrlen) {
    struct task *t = task_current();
    if (!t || !in_user()) return SYS_EINVAL;
    struct kobject *o = fd_get_checked(t, fd, KOBJ_SOCKET, FD_RIGHT_WRITE);
    if (!o) return SYS_EBADF;
    uint32_t ip; uint16_t port;
    int r = parse_sockaddr((const void *)addr, addrlen, &ip, &port) ?
            net_socket_bind(o, ip, port) : SYS_EINVAL;
    fd_put(o);
    return r;
}

static int64_t sys_connect(int fd, uintptr_t addr, uint32_t addrlen) {
    struct task *t = task_current();
    if (!t || !in_user()) return SYS_EINVAL;
    struct kobject *o = fd_get_checked(t, fd, KOBJ_SOCKET, FD_RIGHT_WRITE);
    if (!o) return SYS_EBADF;
    uint32_t ip; uint16_t port;
    int r = parse_sockaddr((const void *)addr, addrlen, &ip, &port) ?
            net_socket_connect(o, ip, port) : SYS_EINVAL;
    fd_put(o);
    return r;
}

static int64_t sys_listen(int fd, int backlog) {
    struct task *t = task_current();
    if (!t || !in_user()) return SYS_EINVAL;
    struct kobject *o = fd_get_checked(t, fd, KOBJ_SOCKET, FD_RIGHT_WRITE);
    if (!o) return SYS_EBADF;
    int r = net_socket_listen(o, backlog);
    fd_put(o);
    return r;
}

static int64_t sys_accept4_impl(int fd, uintptr_t addr, uintptr_t addrlen_ptr, int flags) {
    struct task *t = task_current();
    if (!t || !in_user()) return SYS_EINVAL;
    struct kobject *o = fd_get_checked(t, fd, KOBJ_SOCKET, FD_RIGHT_READ);
    if (!o) return SYS_EBADF;
    uint32_t ip = 0; uint16_t port = 0; bool has = (addr != 0);
    int r = net_socket_accept(o, &ip, &port, &has, flags);
    fd_put(o);
    if (r >= 0 && has && addr) {
        uint8_t sa[16];
        memset(sa, 0, sizeof sa);
        sa[0] = 2; sa[1] = 0;
        sa[2] = (uint8_t)(port >> 8); sa[3] = (uint8_t)port;
        sa[4] = (uint8_t)(ip >> 24); sa[5] = (uint8_t)(ip >> 16);
        sa[6] = (uint8_t)(ip >> 8); sa[7] = (uint8_t)ip;
        if (!copyout((void *)addr, sa, sizeof sa)) return SYS_EFAULT;
        if (addrlen_ptr) {
            uint32_t al = sizeof sa;
            copyout((void *)addrlen_ptr, &al, sizeof al);
        }
    }
    return r;
}

static int64_t sys_accept(int fd, uintptr_t addr, uintptr_t addrlen) {
    return sys_accept4_impl(fd, addr, addrlen, 0);
}

static int64_t sys_accept4(int fd, uintptr_t addr, uintptr_t addrlen, int flags) {
    return sys_accept4_impl(fd, addr, addrlen, flags);
}

static int64_t sys_sockname_impl(int fd, uintptr_t addr, uintptr_t addrlen_ptr, bool peer) {
    struct task *t = task_current();
    if (!t || !in_user()) return SYS_EINVAL;
    struct kobject *o = fd_get_checked(t, fd, KOBJ_SOCKET, FD_RIGHT_READ);
    if (!o) return SYS_EBADF;
    if (!addr) { fd_put(o); return SYS_EFAULT; }
    uint32_t ip = 0; uint16_t port = 0;
    int r = net_socket_sockname(o, &ip, &port, peer);
    fd_put(o);
    if (r < 0) return r;
    uint8_t sa[16];
    memset(sa, 0, sizeof sa);
    sa[0] = 2; sa[1] = 0;
    sa[2] = (uint8_t)(port >> 8); sa[3] = (uint8_t)port;
    sa[4] = (uint8_t)(ip >> 24); sa[5] = (uint8_t)(ip >> 16);
    sa[6] = (uint8_t)(ip >> 8); sa[7] = (uint8_t)ip;
    if (!copyout((void *)addr, sa, sizeof sa)) return SYS_EFAULT;
    if (addrlen_ptr) {
        uint32_t al = sizeof sa;
        copyout((void *)addrlen_ptr, &al, sizeof al);
    }
    return 0;
}

static int64_t sys_getsockname(int fd, uintptr_t addr, uintptr_t addrlen) {
    return sys_sockname_impl(fd, addr, addrlen, false);
}

static int64_t sys_getpeername(int fd, uintptr_t addr, uintptr_t addrlen) {
    return sys_sockname_impl(fd, addr, addrlen, true);
}

#define SYS_SOL_SOCKET 1
#define SYS_SO_TYPE 3
#define SYS_SO_ERROR 4

static int64_t sys_getsockopt(int fd, int level, int optname, uintptr_t optval, uintptr_t optlen_ptr) {
    struct task *t = task_current();
    if (!t || !in_user()) return SYS_EINVAL;
    struct kobject *o = fd_get_checked(t, fd, KOBJ_SOCKET, FD_RIGHT_READ);
    if (!o) return SYS_EBADF;
    int val = 0;
    int have = 1;
    if (level == SYS_SOL_SOCKET && optname == SYS_SO_ERROR) val = net_socket_so_error(o);
    else if (level == SYS_SOL_SOCKET && optname == SYS_SO_TYPE) val = net_socket_type(o);
    else have = 0;
    fd_put(o);
    if (!optval) return SYS_EFAULT;
    if (have) {
        if (!copyout((void *)optval, &val, sizeof val)) return SYS_EFAULT;
        if (optlen_ptr) {
            uint32_t l = sizeof val;
            copyout((void *)optlen_ptr, &l, sizeof l);
        }
    } else if (optlen_ptr) {
        uint32_t l = 0;
        copyout((void *)optlen_ptr, &l, sizeof l);
    }
    return 0;
}

static int64_t sys_setsockopt(int fd, int level, int optname, uintptr_t optval, uint32_t optlen) {
    (void)optval; (void)optlen;
    struct task *t = task_current();
    if (!t || !in_user()) return SYS_EINVAL;
    struct kobject *o = fd_get_checked(t, fd, KOBJ_SOCKET, FD_RIGHT_WRITE);
    if (!o) return SYS_EBADF;
    fd_put(o);
    if (level == 0 || level == SYS_SOL_SOCKET || level == 6) return 0;
    return SYS_EINVAL;
}

static int64_t sys_sendto(int fd, uintptr_t buf, unsigned len, int flags,
                          uintptr_t addr, uint32_t addrlen) {
    (void)flags;
    struct task *t = task_current();
    if (!t || !in_user()) return SYS_EINVAL;
    if (!buf) return SYS_EFAULT;
    struct kobject *o = fd_get_checked(t, fd, KOBJ_SOCKET, FD_RIGHT_WRITE);
    if (!o) return SYS_EBADF;
    uint8_t kbuf[1600];
    if (len > sizeof kbuf) { fd_put(o); return SYS_EINVAL; }
    if (!copyin(kbuf, (const void *)buf, len)) { fd_put(o); return SYS_EFAULT; }
    uint32_t ip = 0; uint16_t port = 0; bool has = false;
    if (addr && addrlen) {
        has = parse_sockaddr((const void *)addr, addrlen, &ip, &port);
        if (!has) { fd_put(o); return SYS_EINVAL; }
    }
    int r = net_socket_sendto(o, kbuf, len, ip, port);
    fd_put(o);
    return r;
}

static int64_t sys_recvfrom(int fd, uintptr_t buf, unsigned len, int flags,
                            uintptr_t addr, uintptr_t addrlen) {
    struct task *t = task_current();
    if (!t || !in_user()) return SYS_EINVAL;
    if (!buf) return SYS_EFAULT;
    struct kobject *o = fd_get_checked(t, fd, KOBJ_SOCKET, FD_RIGHT_READ);
    if (!o) return SYS_EBADF;
    uint8_t kbuf[1600];
    if (len > sizeof kbuf) { fd_put(o); return SYS_EINVAL; }
    uint32_t ip = 0; uint16_t port = 0; bool has = (addr != 0);
    int r = net_socket_recvfrom(o, kbuf, len, &ip, &port, &has, flags);
    if (r >= 0) {
        if (!copyout((void *)buf, kbuf, (uint32_t)r)) { fd_put(o); return SYS_EFAULT; }
        if (has && addr) {
            uint8_t sa[16];
            memset(sa, 0, sizeof sa);
            sa[0] = 2; sa[1] = 0;
            sa[2] = (uint8_t)(port >> 8); sa[3] = (uint8_t)port;
            sa[4] = (uint8_t)(ip >> 24); sa[5] = (uint8_t)(ip >> 16);
            sa[6] = (uint8_t)(ip >> 8); sa[7] = (uint8_t)ip;
            if (!copyout((void *)addr, sa, sizeof sa)) { fd_put(o); return SYS_EFAULT; }
            if (addrlen) {
                uint32_t al = sizeof sa;
                copyout((void *)addrlen, &al, sizeof al);
            }
        }
    }
    fd_put(o);
    return r;
}

static int64_t sys_setitimer(int which, uintptr_t newv, uintptr_t oldv) {
    if (which != 0) return SYS_EINVAL;
    struct task *t = task_current();
    if (!t || !in_user()) return SYS_EINVAL;
    struct tv { int64_t sec, usec; } vals[2];
    memset(vals, 0, sizeof vals);
    if (newv) {
        if (!copyin(vals, (const void *)newv, sizeof vals)) return SYS_EFAULT;
        if (vals[0].sec < 0 || vals[0].usec < 0 || vals[1].sec < 0 || vals[1].usec < 0)
            return SYS_EINVAL;
    }
    uint64_t iv = pit_ms_to_ticks((uint64_t)vals[0].sec * 1000 + (uint64_t)vals[0].usec / 1000);
    uint64_t v = pit_ms_to_ticks((uint64_t)vals[1].sec * 1000 + (uint64_t)vals[1].usec / 1000);
    if (v == 0) {
        t->it_active = false;
    } else {
        t->it_interval = iv;
        t->it_deadline = pit_get_ticks() + v;
        t->it_active = true;
    }
    if (oldv) {
        struct tv old[2];
        memset(old, 0, sizeof old);
        copyout((void *)oldv, old, sizeof old);
    }
    return 0;
}

static int64_t sys_net_resolve(uintptr_t name, uintptr_t out, uint32_t timeout) {
    struct task *t = task_current();
    if (!t || !in_user()) return SYS_EINVAL;
    char kname[128];
    if (!copyinstr(kname, (const char *)name, sizeof kname)) return SYS_EFAULT;
    uint8_t ip[4];
    int r = net_resolve(kname, ip, timeout ? timeout : 2000);
    if (r) return r;
    if (!copyout((void *)out, ip, 4)) return SYS_EFAULT;
    return 0;
}

static int64_t sys_setuid(int uid) {
    if (uid < 0) return SYS_EINVAL;
    uint32_t u = (uint32_t)uid;
    struct task *t = task_current();
    if (!t) return SYS_ENOSYS;
    if (t->euid == 0) {
        t->uid = t->euid = t->suid = u;
        return 0;
    }
    if (u == t->uid || u == t->suid) { t->euid = u; return 0; }
    return SYS_EPERM;
}

static int64_t sys_setgid(int gid) {
    if (gid < 0) return SYS_EINVAL;
    uint32_t g = (uint32_t)gid;
    struct task *t = task_current();
    if (!t) return SYS_ENOSYS;
    if (t->euid == 0) {
        t->gid = t->egid = t->sgid = g;
        return 0;
    }
    if (g == t->gid || g == t->sgid) { t->egid = g; return 0; }
    return SYS_EPERM;
}

static int64_t sys_seteuid(int uid) {
    if (uid < 0) return SYS_EINVAL;
    uint32_t u = (uint32_t)uid;
    struct task *t = task_current();
    if (!t) return SYS_ENOSYS;
    if (t->euid == 0 || u == t->uid || u == t->euid || u == t->suid) {
        t->euid = u; return 0;
    }
    return SYS_EPERM;
}

static int64_t sys_setegid(int gid) {
    if (gid < 0) return SYS_EINVAL;
    uint32_t g = (uint32_t)gid;
    struct task *t = task_current();
    if (!t) return SYS_ENOSYS;
    if (t->euid == 0 || g == t->gid || g == t->egid || g == t->sgid) {
        t->egid = g; return 0;
    }
    return SYS_EPERM;
}

static int64_t sys_setresuid(uint64_t r, uint64_t e, uint64_t s) { return sys_setresid(r, e, s, false); }
static int64_t sys_setresgid(uint64_t r, uint64_t e, uint64_t s) { return sys_setresid(r, e, s, true); }

static int64_t sys_setreid(uint64_t rp, uint64_t ep, bool is_gid) {
    struct task *t = task_current();
    if (!t || !in_user()) return SYS_EINVAL;
    uint32_t nr = CRED_NONE, ne = CRED_NONE;
    if (rp && !copyin(&nr, (const void *)rp, sizeof(nr))) return SYS_EFAULT;
    if (ep && !copyin(&ne, (const void *)ep, sizeof(ne))) return SYS_EFAULT;
    uint32_t r = is_gid ? t->gid : t->uid;
    uint32_t e = is_gid ? t->egid : t->euid;
    uint32_t s = is_gid ? t->sgid : t->suid;
    uint32_t old_r = r;
    bool root = (t->euid == 0);
    if (!root) {
        if (nr != CRED_NONE && nr != r && nr != e) return SYS_EPERM;
        if (ne != CRED_NONE && ne != r && ne != e && ne != s) return SYS_EPERM;
    }
    if (nr != CRED_NONE) r = nr;
    if (ne != CRED_NONE) e = ne;
    if (nr != CRED_NONE || (ne != CRED_NONE && ne != old_r)) s = e;
    if (is_gid) { t->gid = r; t->egid = e; t->sgid = s; }
    else { t->uid = r; t->euid = e; t->suid = s; }
    return 0;
}

static int64_t sys_setreuid(uint64_t r, uint64_t e) { return sys_setreid(r, e, false); }
static int64_t sys_setregid(uint64_t r, uint64_t e) { return sys_setreid(r, e, true); }

static int64_t sys_madvise(uintptr_t addr, uint64_t len, int advice) {
    struct task *t = task_current();
    if (!t || !t->vs || !in_user()) return SYS_EINVAL;
    if (advice != 4 && advice != 8) return SYS_EINVAL;
    if (len == 0 || (addr & (PAGE_SIZE - 1)) || !user_range_ok(addr, len)) return SYS_EINVAL;

    size_t pages = (size_t)((len + PAGE_SIZE - 1) / PAGE_SIZE);
    struct vm_region *r = vm_region_find(t->vs, addr);
    if (!r || r->backing != VM_BACKING_ANON) return SYS_EINVAL;
    if (addr < r->start || addr + pages * PAGE_SIZE > r->end) return SYS_EINVAL;

    vm_dontneed(t->vs, addr, pages);
    return 0;
}

static int64_t sys_unshare_ns(void) {
    struct task *t = task_current();
    if (!t) return SYS_ENOSYS;
    struct mount_ns *old = t->mnt_ns ? t->mnt_ns : mount_ns_kernel();
    struct mount_ns *n = mount_ns_clone(old);
    if (!n) return SYS_ENOMEM;
    t->mnt_ns = n;
    if (old != mount_ns_kernel()) mount_ns_unref(old);
    return 0;
}

static int64_t sys_umask(int mask) {
    struct task *t = task_current();
    if (!t) return SYS_ENOSYS;
    uint32_t old = t->umask;
    if (mask >= 0) t->umask = (uint32_t)mask & 0777;
    return old;
}

static char sys_hostname[64];

static int64_t sys_sethostname(uint64_t namep, uint64_t lenp) {
    const char *name = (const char *)namep;
    size_t len = (size_t)lenp;
    struct task *t = task_current();
    if (!t || !in_user()) return SYS_EINVAL;
    if (t->euid != 0) return SYS_EPERM;
    if (len >= sizeof(sys_hostname)) len = sizeof(sys_hostname) - 1;
    if (!name) return SYS_EFAULT;

    char tmp[sizeof(sys_hostname)];
    if (!copyin(tmp, name, len)) return SYS_EFAULT;
    tmp[len] = 0;
    memcpy(sys_hostname, tmp, len + 1);
    return 0;
}

static int64_t sys_gethostname(uint64_t namep, uint64_t lenp) {
    char *name = (char *)namep;
    size_t len = (size_t)lenp;
    struct task *t = task_current();
    if (!t || !in_user()) return SYS_EINVAL;
    if (!name) return SYS_EFAULT;
    if (len == 0) return SYS_EINVAL;
    if (len > sizeof(sys_hostname)) len = sizeof(sys_hostname);
    size_t n = 0;
    while (n < len && sys_hostname[n]) n++;
    if (n >= len) n = len - 1;
    if (!copyout(name, sys_hostname, n)) return SYS_EFAULT;
    if (!copyout(name + n, "", 1)) return SYS_EFAULT;
    return 0;
}


static int64_t sys_eventfd2(uint32_t initval, unsigned flags) {
    uint16_t fflags;
    int r = eventfd_create(initval, flags, &fflags);
    if (r < 0) return r;
    return r;
}

static int64_t sys_memfd_create(uintptr_t name, unsigned flags) {
    (void)name;
    uint16_t fflags;
    int r = memfd_create(flags, &fflags);
    if (r < 0) return r;
    return r;
}

static int64_t sys_timerfd_create(int clockid, unsigned flags) {
    uint16_t fflags;
    int r = timerfd_create(clockid, flags, &fflags);
    if (r < 0) return r;
    return r;
}

static int64_t sys_timerfd_settime(int fd, unsigned flags, uintptr_t newv, uintptr_t oldv) {
    return timerfd_settime(fd, flags, (const void *)newv, (void *)oldv);
}

static int64_t sys_timerfd_gettime(int fd, uintptr_t val) {
    return timerfd_gettime(fd, (void *)val);
}

static int64_t sys_pidfd_open(int pid, uint32_t flags) {
    return pidfd_open(pid, flags);
}

static int64_t sys_pidfd_send_signal(int fd, int sig, uintptr_t info, uint32_t flags) {
    (void)info;
    return pidfd_send_signal(fd, sig, flags);
}

static int64_t sys_inotify_init1(uint32_t flags) {
    int r = inotify_create(flags);
    return r;
}

static int64_t sys_inotify_add_watch(int fd, uintptr_t path, uint32_t mask) {
    char kpath[256];
    int cp_err = copy_path_resolved(path, kpath, sizeof kpath);
    if (cp_err < 0) return cp_err;
    return inotify_add_watch(fd, kpath, mask);
}

static int64_t sys_inotify_rm_watch(int fd, int wd) {
    return inotify_rm_watch(fd, wd);
}

static int64_t sys_signalfd(int fd, uintptr_t mask, unsigned flags) {
    uint64_t m;
    if (!copyin(&m, (const void *)mask, sizeof m)) return SYS_EFAULT;
    if (fd >= 0) return signalfd_setmask(fd, m);
    uint16_t fflags;
    int r = signalfd_create(m, flags, &fflags);
    if (r < 0) return r;
    return r;
}

static int64_t sys_epoll_create1(unsigned flags) {
    uint16_t fflags;
    int r = epoll_create1(flags, &fflags);
    if (r < 0) return r;
    return r;
}

static int64_t sys_epoll_ctl(int epfd, int op, int fd, uintptr_t event) {
    return epoll_ctl(epfd, op, fd, (const void *)event);
}

static int64_t sys_epoll_wait(int epfd, uintptr_t events, int maxevents, int timeout) {
    return epoll_wait(epfd, (void *)events, maxevents, timeout);
}

static int64_t sys_sleep(unsigned ms) {
    if (ms == 0) return 0;
    struct task *t = task_current();
    uint64_t end_ns = clock_ns_now() + (uint64_t)ms * 1000000ULL;
    for (;;) {
        uint64_t now_ns = clock_ns_now();
        if (now_ns >= end_ns) return 0;
        if (t && (t->sig_pending & ~t->sig_blocked)) return SYS_EINTR;
        uint32_t hz = pit_frequency();
        uint64_t rem_ns = end_ns - now_ns;
        uint64_t rem_ticks = hz ? (rem_ns * hz + 999999999ULL) / 1000000000ULL : 1;
        if (!rem_ticks) rem_ticks = 1;
        task_wait(NULL, pit_get_ticks() + rem_ticks);
    }
}

static int64_t sys_debug_print(uintptr_t msg, unsigned len) {
    struct task *t = task_current();
    if (!t) return SYS_ENOSYS;
    if (!t->debug_log) return SYS_EPERM;

    if (!msg) return SYS_EFAULT;
    if (len > 512) len = 512;

    char kbuf[512];
    const char *src = (const char *)msg;
    if (in_user()) {
        if (!copyin(kbuf, (const void *)msg, len)) return SYS_EFAULT;
        src = kbuf;
    }

    for (uint32_t i = 0; i < len; i++) kprintchar(src[i], PRINT_SERIAL);
    return len;
}

static int64_t sys_dup2(int oldfd, int newfd, unsigned flags) {
    struct task *t = task_current();
    if (!t) return SYS_ENOSYS;

    uint32_t fflags = 0;
    if (flags & ABI_O_CLOEXEC) fflags |= FD_FLAG_CLOEXEC;
    if (flags & ABI_O_NONBLOCK) fflags |= FD_FLAG_NONBLOCK;

    int r = fd_dup2(t, (int)oldfd, (int)newfd, fflags);
    if (r < 0) return (uint64_t)(int64_t)r;
    return (uint64_t)r;
}

static int64_t sys_fcntl(int fd, unsigned cmd, int64_t arg) {
    struct task *t = task_current();
    if (!t) return SYS_ENOSYS;

    uint32_t a = (uint32_t)arg;

    switch (cmd) {
        case 0: { int r = fd_dup_min(t, fd, a); if (r < 0) return (uint64_t)(int64_t)r; return (uint64_t)r; }
        case 1: { bool on; if (fd_get_cloexec(t, fd, &on)) return SYS_EBADF; return on ? 1 : 0; }
        case 2: { if (fd_set_cloexec(t, fd, a & 1)) return SYS_EBADF; return 0; }
        case 3: {
            uint16_t fl, rights;
            if (fd_get_status(t, fd, &fl) || fd_get_rights(t, fd, &rights)) return SYS_EBADF;
            uint64_t out = 0;
            if (rights & FD_RIGHT_READ) out |= FD_OPEN_READ;
            if (rights & FD_RIGHT_WRITE) out |= FD_OPEN_WRITE;
            if (fl & FD_FLAG_NONBLOCK) out |= FD_OPEN_NONBLOCK;
            return out;
        }
        case 4: {
            uint16_t fl = (a & FD_OPEN_NONBLOCK) ? FD_FLAG_NONBLOCK : 0;
            if (fd_set_status(t, fd, fl)) return SYS_EBADF;
            return 0;
        }
        case ABI_F_GETLK:
        case ABI_F_SETLK:
        case ABI_F_SETLKW: {
            struct sys_flock fl;
            if (!copyin(&fl, (const void *)(uintptr_t)arg, sizeof fl)) return SYS_EFAULT;
            if (fl.type != ABI_F_RDLCK && fl.type != ABI_F_WRLCK && fl.type != ABI_F_UNLCK)
                return SYS_EINVAL;

            struct kobject *lo = fd_get_checked(t, fd, KOBJ_FILE, 0);
            if (!lo) return SYS_EBADF;
            struct file *lf = (struct file *)lo;
            uint64_t fsize = lf->node->size;
            uint64_t fpos = lf->pos;
            uint64_t key = fs_node_lock_key(lf->node);
            kobject_put(lo);

            uint64_t start, end;
            if (fl.whence == 0) start = (uint64_t)fl.start;
            else if (fl.whence == 1) start = fpos + (uint64_t)fl.start;
            else if (fl.whence == 2) start = fsize + (uint64_t)fl.start;
            else return SYS_EINVAL;
            if (fl.len == 0) end = UINT64_MAX;
            else if (fl.len < 0) {
                uint64_t n = (uint64_t)(-fl.len);
                if (n > start) return SYS_EINVAL;
                end = start;
                start -= n;
            } else end = start + (uint64_t)fl.len;

            if (cmd == ABI_F_GETLK) {
                int ltype = ABI_F_UNLCK;
                uint64_t ls = 0, le = 0;
                uint32_t owner = 0;
                fs_lock_get(t->pid, key, fl.type, start, end, &ltype, &ls, &le, &owner);
                fl.type = (int16_t)ltype;
                fl.start = (int64_t)ls;
                fl.len = (le == UINT64_MAX) ? 0 : (int64_t)(le - ls);
                fl.pid = (int32_t)owner;
                if (!copyout((void *)(uintptr_t)arg, &fl, sizeof fl)) return SYS_EFAULT;
                return 0;
            }

            int lr = fs_lock_set(t->pid, key, fl.type, start, end, cmd == ABI_F_SETLKW);
            if (lr) return (uint64_t)(int64_t)lr;
            return 0;
        }
        default: return SYS_EINVAL;
    }
}

/* FIOCLEX/FIONCLEX (mlibc values): generic, handled before per-object ioctl. */
static int64_t sys_ioctl(int fd, unsigned req, int64_t arg) {
    struct task *t = task_current();
    if (!t) return SYS_ENOSYS;

    if (req == 0x5451) return fd_set_cloexec(t, fd, true);
    if (req == 0x5450) return fd_set_cloexec(t, fd, false);

    struct kobject *o = fd_get_checked(t, fd, KOBJ_TYPE_ANY, 0);
    if (!o) return SYS_EBADF;

    if (!o->ops || !o->ops->ioctl) {
        kobject_put(o);
        return SYS_EINVAL;
    }

    int r = o->ops->ioctl(o, req, (uint64_t)arg, t);
    kobject_put(o);
    return (int64_t)r;
}

static bool may_signal(struct task *self, struct task *target) {
    if (!self || !target) return false;
    if (self->euid == 0) return true;
    return self->euid == target->uid || self->euid == target->euid ||
           self->uid == target->uid || self->uid == target->euid;
}

static int64_t sys_kill(int32_t pid, int sig) {
    if (sig < 0 || sig >= 65) return SYS_EINVAL;
    struct task *self = task_current();
    if (!self) return SYS_ENOSYS;
    if (pid == -1) {
        bool denied = false;
        for (size_t i = 1; i < TASK_MAX; i++) {
            struct task *t = task_at(i);
            if (!t || !t->in_use || t->zombie) continue;
            if (t->pid == self->pid || t->pid == 1) continue;
            if (!may_signal(self, t)) { denied = true; continue; }
            if (sig) task_signal_post(t, sig);
        }
        return denied ? SYS_EPERM : 0;
    }
    if (pid <= 0) {
        uint32_t pgid = pid < 0 ? (uint32_t)(-pid) : self->pgid;
        if (!task_pgrp_exists(pgid)) return SYS_ESRCH;
        bool denied = false;
        if (sig) {
            for (size_t i = 1; i < TASK_MAX; i++) {
                struct task *t = task_at(i);
                if (!t || !t->in_use || t->zombie || t->pgid != pgid) continue;
                if (!may_signal(self, t)) { denied = true; continue; }
                task_signal_post(t, sig);
            }
        } else {
            for (size_t i = 1; i < TASK_MAX; i++) {
                struct task *t = task_at(i);
                if (!t || !t->in_use || t->zombie || t->pgid != pgid) continue;
                if (!may_signal(self, t)) { denied = true; break; }
            }
        }
        return denied ? SYS_EPERM : 0;
    }
    struct task *t = task_find_pid((uint32_t)pid);
    if (!t) return SYS_ESRCH;
    if (!may_signal(self, t)) return SYS_EPERM;
    if (sig == 0) return 0;
    task_signal_post(t, sig);
    return 0;
}

static inline void rb_outb(uint16_t port, uint8_t val) {
    __asm__ volatile("outb %0, %1" : : "a"(val), "Nd"(port) : "memory");
}

static inline void rb_outw(uint16_t port, uint16_t val) {
    __asm__ volatile("outw %0, %1" : : "a"(val), "Nd"(port) : "memory");
}

static inline uint8_t rb_inb(uint16_t port) {
    uint8_t val;
    __asm__ volatile("inb %1, %0" : "=a"(val) : "Nd"(port));
    return val;
}

/*
 * Machine reset/poweroff through the firmware power interfaces:
 * the ACPI FADT reset register and PM1a control block where
 * present, with the legacy port 0x92 / keyboard controller reset
 * and QEMU PIIX PM port as fallbacks.
 * i dont doing that much is needed,but idk.
 */
static void machine_reboot(void) {
    struct acpi_sdt_header *fadt = acpi_get_fadt();
    if (fadt && fadt->length >= 129) {
        const uint8_t *f = (const uint8_t *)fadt;
        if (f[116] == 1) {
            uint32_t addr = 0;
            for (int i = 0; i < 4; i++) addr |= (uint32_t)f[120 + i] << (i * 8);
            if (addr) {
                rb_outb((uint16_t)addr, f[128]);
                rb_outb((uint16_t)addr, f[128]);
            }
        }
    }
    rb_outb(0x92, 0x02);
    while (rb_inb(0x64) & 2) {
    }
    rb_outb(0x64, 0xFE);
}

static void machine_poweroff(void) {
    uint32_t pm1a = 0x604;
    struct acpi_sdt_header *fadt = acpi_get_fadt();
    if (fadt && fadt->length >= 68) {
        const uint8_t *f = (const uint8_t *)fadt;
        uint32_t v = 0;
        for (int i = 0; i < 4; i++) v |= (uint32_t)f[64 + i] << (i * 8);
        if (v) pm1a = v;
    }
    rb_outw((uint16_t)pm1a, (uint16_t)((7 << 10) | (1 << 13)));
    rb_outw(0x604, 0x2000);
}

#define RB_CMD_AUTOBOOT 0x01234567u
#define RB_CMD_HALT 0xcdef0123u
#define RB_CMD_POWER_OFF 0x4321fedcu
#define RB_CMD_CAD_ON 0x89abcdefu
#define RB_CMD_CAD_OFF 0u

static int64_t sys_reboot(uint32_t magic1, uint32_t magic2, uint32_t cmd) {
    struct task *t = task_current();
    if (!t || !in_user()) return SYS_EINVAL;
    if (magic1 != 0xfee1deadu || magic2 != 0x28121969u) return SYS_EINVAL;
    if (cmd != RB_CMD_AUTOBOOT && cmd != RB_CMD_HALT && cmd != RB_CMD_POWER_OFF) {
        if (cmd == RB_CMD_CAD_ON || cmd == RB_CMD_CAD_OFF || cmd == 0) return 0;
        return SYS_EINVAL;
    }
    if (t->euid != 0) return SYS_EPERM;

    kprintf(PRINT_SERIAL, "SYSTEM: %s\n",
            cmd == RB_CMD_POWER_OFF ? "powering off"
            : cmd == RB_CMD_AUTOBOOT ? "rebooting"
                                     : "halting");
    fs_sync();

    if (cmd == RB_CMD_POWER_OFF)
        machine_poweroff();
    else if (cmd == RB_CMD_AUTOBOOT)
        machine_reboot();

    __asm__ volatile("cli" ::: "memory");
    for (;;)
        __asm__ volatile("hlt" ::: "memory");
    return 0;
}

static int64_t sys_setsid(void) {
    struct task *self = task_current();
    if (!self) return SYS_ENOSYS;

    if (task_is_leader(self->pid)) return SYS_EPERM;

    task_pgrp_join(self, self->pid, self->pid);
    return (int64_t)self->pid;
}

static int64_t sys_getpgid(int32_t pid) {
    struct task *self = task_current();
    if (!self) return SYS_ENOSYS;

    if (pid == 0) return (int64_t)self->pgid;

    struct task *t = task_find_pid((uint32_t)pid);
    if (!t) return SYS_ESRCH;
    return (int64_t)t->pgid;
}

static int64_t sys_setpgid(int32_t pid, int32_t pgid) {
    int r = task_set_pgid((uint32_t)pid, (uint32_t)pgid);
    if (r == -1) return SYS_EPERM;
    if (r == -3) return SYS_ESRCH;
    return 0;
}

static int64_t sys_sigaction(int sig, uintptr_t act_ptr, uintptr_t old_ptr) {
    if (sig <= 0 || sig >= 65) return SYS_EINVAL;
    if (sig == ABI_SIGKILL || sig == ABI_SIGSTOP) return SYS_EINVAL;
    struct task *t = task_current();
    if (!t) return SYS_ENOSYS;

    if (old_ptr) {
        struct sys_sigaction old;
        old.handler = t->sig_act_handler[sig];
        old.mask = t->sig_act_mask[sig];
        old.flags = t->sig_act_flags[sig];
        old.restorer = 0;
        old.pad = 0;
        if (!copyout((void *)old_ptr, &old, sizeof old)) return SYS_EFAULT;
    }

    if (act_ptr) {
        struct sys_sigaction act;
        if (!copyin(&act, (const void *)act_ptr, sizeof act)) return SYS_EFAULT;
        if (act.handler >= USER_MAX) return SYS_EINVAL;
        uint64_t forbidden = (1ULL << (ABI_SIGKILL - 1)) | (1ULL << (ABI_SIGSTOP - 1));
        t->sig_act_handler[sig] = act.handler;
        t->sig_act_mask[sig] = act.mask & ~forbidden;
        t->sig_act_flags[sig] = act.flags;
    }

    return 0;
}

static int64_t sys_sigprocmask(int how, uintptr_t set_ptr, uintptr_t old_ptr) {
    struct task *t = task_current();
    if (!t) return SYS_ENOSYS;

    uint64_t set = 0;
    if (set_ptr) {
        if (!copyin(&set, (const void *)set_ptr, sizeof set)) return SYS_EFAULT;
    }

    uint64_t old = t->sig_blocked;
    if (old_ptr) {
        if (!copyout((void *)old_ptr, &old, sizeof old)) return SYS_EFAULT;
    }

    switch (how) {
        case ABI_SIG_BLOCK: t->sig_blocked |= set; break;
        case ABI_SIG_UNBLOCK: t->sig_blocked &= ~set; break;
        case ABI_SIG_SETMASK: t->sig_blocked = set; break;
        default: return SYS_EINVAL;
    }

    t->sig_blocked &= ~((1ULL << (ABI_SIGKILL - 1)) | (1ULL << (ABI_SIGSTOP - 1)));
    if (how == ABI_SIG_SETMASK && t->sig_in_handler && set == t->sig_saved_blocked) {
        t->sig_in_handler = false;
        t->sig_frame_user = 0;
        t->sig_blocked = set;
    }

    return 0;
}

static int64_t sys_fstatat(int dirfd, uintptr_t path, uintptr_t st, int flags) {
    struct task *t = task_current();
    if (!t) return SYS_ENOSYS;
    if (!path) return SYS_EFAULT;

    char kpath[256];
    int cp_err = copy_path_at(dirfd, path, kpath, sizeof kpath);
    if (cp_err < 0) return cp_err;

    fs_node_t n;
    if (!(flags & 0x100) ? !fs_lookup(kpath, &n) : !vfs_lstat(kpath, &n)) return SYS_ENOENT;

    struct sys_stat kst;
    fill_stat(&kst, &n);
    if (!copyout((void *)st, &kst, sizeof kst)) return SYS_EFAULT;
    return 0;
}

static int64_t sys_readlink(uintptr_t path, uintptr_t buf, uint64_t size) {
    char kpath[256];
    int cp_err = copy_path_resolved(path, kpath, sizeof kpath);
    if (cp_err < 0) return cp_err;

    char target[512];
    int r = fs_readlink(kpath, target, sizeof target);
    if (r < 0) return r;
    if (!size) return r;

    uint32_t n = (uint32_t)r;
    if (n > size) n = (uint32_t)size;
    if (!copyout((void *)buf, target, n)) return SYS_EFAULT;
    return n;
}

static int64_t sys_symlink(uintptr_t target, uintptr_t path) {
    char ktarget[256];
    char kpath[256];

    int cp_err = copy_path((const char *)target, ktarget, sizeof ktarget);
    if (cp_err < 0) return cp_err;
    cp_err = copy_path_resolved(path, kpath, sizeof kpath);
    if (cp_err < 0) return cp_err;

    int pr = may_modify_parent(task_current(), kpath, 3);
    if (pr) return pr;
    return (int64_t)fs_symlink(ktarget, kpath);
}

static int64_t sys_link(uintptr_t oldp, uintptr_t newp) {
    char ko[256];
    char kn[256];
    int cp_err = copy_path_resolved(oldp, ko, sizeof ko);
    if (cp_err < 0) return cp_err;
    cp_err = copy_path_resolved(newp, kn, sizeof kn);
    if (cp_err < 0) return cp_err;
    int pr = may_modify_parent(task_current(), kn, 3);
    if (pr) return pr;
    return (int64_t)fs_link(ko, kn);
}

static int64_t sys_rename(uintptr_t oldp, uintptr_t newp) {
    char ko[256];
    char kn[256];
    int cp_err = copy_path_resolved(oldp, ko, sizeof ko);
    if (cp_err < 0) return cp_err;
    cp_err = copy_path_resolved(newp, kn, sizeof kn);
    if (cp_err < 0) return cp_err;
    int pr = may_write_node(task_current(), ko);
    if (pr) return pr;
    pr = may_modify_parent(task_current(), ko, 3);
    if (pr) return pr;
    pr = may_modify_parent(task_current(), kn, 3);
    if (pr) return pr;
    if (sticky_denied(task_current(), ko)) return SYS_EPERM;
    if (sticky_denied(task_current(), kn)) return SYS_EPERM;
    return (int64_t)fs_rename(ko, kn);
}

static int may_chown(struct task *t, const fs_node_t *node, int uid, int gid) {
    if (!t || !node) return SYS_EINVAL;
    if (t->euid == 0) return 0;
    if (uid != -1 && (uint32_t)uid != t->euid) return SYS_EPERM;
    if (t->euid != node->uid) return SYS_EPERM;
    if (gid != -1) {
        bool member = ((uint32_t)gid == t->egid);
        if (!member)
            for (uint32_t i = 0; i < t->ngroups; i++)
                if (t->groups[i] == (uint32_t)gid) { member = true; break; }
        if (!member) return SYS_EPERM;
    }
    return 0;
}

static int64_t sys_chown(uintptr_t path, int uid, int gid) {
    char kp[256];
    int cp_err = copy_path_resolved(path, kp, sizeof kp);
    if (cp_err < 0) return cp_err;
    struct task *t = task_current();
    if (!t) return SYS_ENOSYS;
    fs_node_t node;
    if (!fs_lookup(kp, &node)) return SYS_ENOENT;
    int r = may_chown(t, &node, uid, gid);
    if (r) return r;
    r = (int64_t)fs_node_chown(&node, uid, gid);
    if (r == 0) inotify_event_path(kp, IN_ATTRIB, 0);
    return r;
}

static int64_t sys_fchown(int fd, int uid, int gid) {
    struct task *t = task_current();
    if (!t) return SYS_ENOSYS;
    struct kobject *o = fd_get_checked(t, fd, KOBJ_FILE, 0);
    if (!o) return SYS_EBADF;
    struct file *f = (struct file *)o;
    int r = may_chown(t, f->node, uid, gid);
    if (r) { kobject_put(o); return r; }
    r = fs_node_chown(f->node, uid, gid);
    if (r == 0) inotify_event_path(f->path, IN_ATTRIB, 0);
    kobject_put(o);
    return r;
}

static int64_t sys_statfs(uintptr_t path, uintptr_t buf) {
    if (!buf) return SYS_EFAULT;

    char kpath[256];
    const char *use_path = NULL;
    if (path && in_user()) {
        int cp_err = copy_path_resolved(path, kpath, sizeof kpath);
        if (cp_err < 0) return cp_err;
        use_path = kpath;
    }

    fs_statfs_t st;
    int r = vfs_statfs_at(use_path, &st);
    if (r) return r;

    struct sys_statfs out;
    memset(&out, 0, sizeof out);
    out.total_blocks = st.total_blocks;
    out.free_blocks = st.free_blocks;
    out.total_inodes = st.total_inodes;
    out.free_inodes = st.free_inodes;
    out.block_size = st.block_size;
    out.name_max = st.name_max;

    if (in_user() && !copyout((void *)buf, &out, sizeof out)) return SYS_EFAULT;
    if (!in_user()) *(struct sys_statfs *)buf = out;
    return 0;
}

static int may_chmod(struct task *t, const fs_node_t *node) {
    if (!t || !node) return SYS_EINVAL;
    if (t->euid == 0) return 0;
    if (t->euid != node->uid) return SYS_EPERM;
    return 0;
}

static int64_t sys_chmod(uintptr_t path, unsigned mode) {
    char kpath[256];
    int cp_err = copy_path_resolved(path, kpath, sizeof kpath);
    if (cp_err < 0) return cp_err;

    struct task *t = task_current();
    if (!t) return SYS_ENOSYS;
    fs_node_t node;
    if (!fs_lookup(kpath, &node)) return SYS_ENOENT;
    int r = may_chmod(t, &node);
    if (r) return r;

    r = (int64_t)fs_node_chattr(&node, mode);
    if (r == 0) inotify_event_path(kpath, IN_ATTRIB, 0);
    return r;
}

static int64_t sys_fchmod(int fd, unsigned mode) {
    struct task *t = task_current();
    if (!t) return SYS_ENOSYS;
    return (int64_t)fd_chmod(t, fd, mode);
}

static int64_t sys_utimes(uintptr_t path, uintptr_t times) {
    int64_t a = -1, m = -1;
    if (times) {
        struct sys_timespec2 tv;
        if (in_user()) {
            if (!copyin(&tv, (const void *)times, sizeof(tv))) return SYS_EFAULT;
        } else {
            tv = *(const struct sys_timespec2 *)times;
        }
        a = tv.asec;
        m = tv.msec;
    }
    char kpath[256];
    int cp_err = copy_path_resolved(path, kpath, sizeof kpath);
    if (cp_err < 0) return cp_err;
    return (int64_t)fs_utimens(kpath, a, m);
}

static void sig_return(struct isr_frame *frame) {
    struct task *t = task_current();
    if (!t || !t->sig_in_handler || !t->sig_frame_user) {
        frame->rax = SYS_EINVAL;
        return;
    }

    struct isr_frame saved;
    if (!copyin(&saved, (const void *)t->sig_frame_user, sizeof saved)) {
        frame->rax = SYS_EFAULT;
        return;
    }

    saved.cs = GDT_USER_CODE_RPL3;
    saved.ss = GDT_USER_DATA_RPL3;
    saved.rflags = (saved.rflags & 0x3C0CD5ULL) | 0x202ULL;
    if (saved.rip >= USER_MAX || saved.rsp >= USER_MAX) {
        t->sig_in_handler = false;
        t->sig_frame_user = 0;
        t->sig_blocked = t->sig_saved_blocked;
        t->exit_code = 128 + ABI_SIGSEGV;
        t->sig_terminate = true;
        t->term_signal = ABI_SIGSEGV;
        return;
    }

    t->sig_blocked = t->sig_saved_blocked;
    t->sig_in_handler = false;
    t->sig_frame_user = 0;
    *frame = saved;
}

static void deliver_signals(struct task *t, struct isr_frame *frame, bool allow_term);

static bool sig_default_ignored(int s) {
    return s == ABI_SIGCHLD || s == ABI_SIGCONT || s == ABI_SIGURG || s == ABI_SIGWINCH;
}

static bool sig_stop_continue(struct task *t, int s, uint64_t h, uint64_t bit) {
    if (s == ABI_SIGSTOP || s == ABI_SIGTSTP) {
        if (h == ABI_SIG_IGN) {
            t->sig_pending &= ~bit;
            return true;
        }
        if (h == ABI_SIG_DFL) {
            t->sig_pending &= ~bit;
            return true;
        }
        return false;
    }

    if (s == ABI_SIGCONT) {
        t->stopped = false;
        t->stop_reported = false;
        t->sig_pending &= ~((1ULL << (ABI_SIGSTOP - 1)) | (1ULL << (ABI_SIGTSTP - 1)));
        if (h == ABI_SIG_IGN) {
            t->sig_pending &= ~bit;
            return true;
        }
        if (h == ABI_SIG_DFL) {
            t->sig_pending &= ~bit;
            task_signal_wake(t);
            return true;
        }
    }

    return false;
}

void task_sig_check(struct task *t, struct isr_frame *frame) {
    if (!t || !frame) return;
    uint64_t fatal = 1ULL << (ABI_SIGKILL - 1);
    if (t->sig_pending & fatal) {
        t->sig_pending &= ~fatal;
        t->exit_code = 128 + ABI_SIGKILL;
        t->sig_terminate = true;
        t->term_signal = ABI_SIGKILL;
        return;
    }
    if (t->sig_in_handler) return;
    if ((frame->cs & 3) != 3) return;
    uint64_t pending = t->sig_pending & ~t->sig_blocked;
    if (!pending) return;
    int s = __builtin_ctzll(pending) + 1;
    uint64_t h = t->sig_act_handler[s];
    if (h == ABI_SIG_IGN) {
        t->sig_pending &= ~(1ULL << (s - 1));
        return;
    }
    if (sig_stop_continue(t, s, h, 1ULL << (s - 1))) return;
    if (h == ABI_SIG_DFL) {
        t->sig_pending &= ~(1ULL << (s - 1));
        if (sig_default_ignored(s)) return;
        t->exit_code = 128 + s;
        t->sig_terminate = true;
        t->term_signal = (uint8_t)s;
        return;
    }
    deliver_signals(t, frame, false);
}

static paddr_t sigtramp_phys;

static bool sigtramp_ensure(struct vmspace *vs) {
    if (!vs) return false;
    if (vs->sig_tramp) return true;

    if (!sigtramp_phys) {
        paddr_t p;
        if (!pmm_alloc(&p, 1)) return false;
        uint8_t *code = (uint8_t *)(vmm_hhdm_offset + p);
        memset(code, 0x90, PAGE_SIZE);
        code[0] = 0xB8;
        code[1] = SYS_SIGRETURN & 0xFF;
        code[2] = (SYS_SIGRETURN >> 8) & 0xFF;
        code[3] = 0;
        code[4] = 0;
        code[5] = 0x0F;
        code[6] = 0x05;
        code[7] = 0xC3;
        __atomic_store_n(&sigtramp_phys, p, __ATOMIC_RELEASE);
    }

    vaddr_t page;
    if (!vm_find_free(vs, 0x0000000030000000ULL, 0x000000003FF00000ULL,
                      PAGE_SIZE, &page))
        return false;
    if (vm_region_add(vs, page, page + PAGE_SIZE,
                      VM_PROT_READ | VM_PROT_EXEC, VM_BACKING_ANON) != 0)
        return false;
    if (!vm_map_phys(vs, page, __atomic_load_n(&sigtramp_phys, __ATOMIC_ACQUIRE),
                     1, VM_PROT_READ | VM_PROT_EXEC)) {
        vm_region_remove(vs, page, page + PAGE_SIZE);
        return false;
    }
    vs->sig_tramp = page;
    return true;
}

static void deliver_signals(struct task *t, struct isr_frame *frame, bool allow_term) {
    if (!t) return;
    uint64_t fatal = 1ULL << (ABI_SIGKILL - 1);
    if (t->sig_pending & fatal) {
        t->sig_pending &= ~fatal;
        t->exit_code = 128 + ABI_SIGKILL;
        t->sig_terminate = true;
        t->term_signal = ABI_SIGKILL;
        return;
    }
    if (t->sig_in_handler) return;

    uint64_t pending = t->sig_pending & ~t->sig_blocked;
    if (!pending) return;

    int s = __builtin_ctzll(pending) + 1;
    uint64_t bit = 1ULL << (s - 1);
    t->sig_pending &= ~bit;

    uint64_t h = t->sig_act_handler[s];
    if (h == ABI_SIG_IGN) return;

    if (sig_stop_continue(t, s, h, bit)) return;

    if (h == ABI_SIG_DFL) {
        if (sig_default_ignored(s)) return;
        kprintf(PRINT_SERIAL, "SIG DFL pid %u sig %d\n", t->pid, s);
        if (!allow_term) {
            t->sig_pending |= bit;
            return;
        }
        t->term_signal = (uint8_t)s;
        task_exit_code(128 + s);
        for (;;) __asm__ volatile("hlt");
    }

    uint64_t rsp0 = frame->rsp - 128;
    uint64_t top = rsp0 & ~0xFULL;
    uint64_t saved_at = top - sizeof(struct isr_frame);
    uint64_t slot = saved_at - 8;

    if (slot < 0x4000 || top >= USER_MAX) return;
    if (!sigtramp_ensure(t->vs)) return;
    uint64_t stub = t->vs->sig_tramp;

    struct isr_frame saved = *frame;
    if (!copyout((void *)saved_at, &saved, sizeof saved)) return;

    uint64_t stub_addr = stub;
    if (!copyout((void *)slot, &stub_addr, sizeof stub_addr)) return;

    t->sig_saved_blocked = t->sig_blocked;
    t->sig_blocked |= bit | t->sig_act_mask[s];
    t->sig_blocked &= ~((1ULL << (ABI_SIGKILL - 1)) | (1ULL << (ABI_SIGSTOP - 1)));
    t->sig_frame_user = saved_at;
    t->sig_in_handler = true;

    frame->rip = h;
    frame->rdi = (uint64_t)s;
    frame->rsp = slot;
}

#define X(name, num, ...) [SYS_##name] = sys_##name,

void syscall_init(void) {
    idt_set_descriptor(SYSCALL_VECTOR, isr_stub_syscall, IDT_ATTR_DPL3, 0);
    kprintf(PRINT_SERIAL, "SYSCALL: vector 0x%llx installed (int gate, DPL 3)\n", (unsigned long long)SYSCALL_VECTOR);
    syscall_msr_init();
}

#define FARG0
#define FARG1 (uint64_t)frame->rdi
#define FARG2 FARG1, (uint64_t)frame->rsi
#define FARG3 FARG2, (uint64_t)frame->rdx
#define FARG4 FARG3, (uint64_t)frame->r10
#define FARG5 FARG4, (uint64_t)frame->r8
#define FARG6 FARG5, (uint64_t)frame->r9

#undef X

#define X(name, num, ret, nargs, argnames, ...)                                        \
    case SYS_##name:                                                                  \
            frame->rax = (uint64_t)(int64_t)sys_##name(FARG##nargs);                      \
        break;

void syscall_dispatch(struct isr_frame *frame) {
    current_frame = frame;
    struct task *dis_t = task_current();
    /*
     * Syscalls enter with IF clear (SFMASK/int gate). Re-enable it:
     * a syscall that spins on a lock or waits for an IRQ-driven
     * wakeup must not keep its CPU from servicing interrupts.
     */
    if ((frame->cs & 3) != 0)
        __asm__ volatile("sti" ::: "memory");
    if (frame->rax == SYS_SIGRETURN) {
        sig_return(frame);
        current_frame = NULL;
        return;
    }
    switch (frame->rax) {
        SYSCALLS
        default:
            frame->rax = SYS_ENOSYS;
            current_frame = NULL;
            return;
    }
    net_process();
    deliver_signals(dis_t, frame, true);
    if (dis_t && dis_t->sig_terminate) task_exit_code(dis_t->exit_code);
    current_frame = NULL;
}
