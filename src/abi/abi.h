#ifndef ABI_H
#define ABI_H

#include <stdint.h>
#include <stddef.h>

#define ABI_MAX_NAME 256

#define ABI_EPERM   (-1)
#define ABI_ENOENT  (-2)
#define ABI_ESRCH   (-3)
#define ABI_EINTR   (-4)
#define ABI_EIO     (-5)
#define ABI_EBADF   (-9)
#define ABI_EAGAIN  (-11)
#define ABI_EACCES  (-13)
#define ABI_EFAULT  (-14)
#define ABI_EEXIST   (-17)
#define ABI_ENOTDIR (-20)
#define ABI_EISDIR  (-21)
#define ABI_EINVAL  (-22)
#define ABI_ESPIPE  (-29)
#define ABI_EPIPE   (-32)
#define ABI_ETIMEDOUT (-110)
#define ABI_EMFILE  (-24)
#define ABI_ENOSPC  (-28)
#define ABI_ENOMEM  (-12)
#define ABI_ECHILD  (-10)
#define ABI_WNOHANG 1
#define ABI_WUNTRACED 2
#define ABI_ENAMETOOLONG (-36)
#define ABI_ENOSYS  (-38)
#define ABI_ENOTEMPTY (-39)
#define ABI_ENODEV (-19)
#define ABI_EOPNOTSUPP (-95)
#define ABI_ENXIO (-6)
#define ABI_ENOTTY (-25)
#define ABI_EROFS (-30)
#define ABI_EXDEV (-18)
#define ABI_E2BIG  (-7)
#define ABI_ELOOP  (-40)
#define ABI_ENOEXEC (-8)
#define ABI_EFBIG  (-27)

#define ABI_SIG_DFL 0
#define ABI_SIG_IGN 1
#define ABI_SIG_BLOCK 0
#define ABI_SIG_UNBLOCK 1
#define ABI_SIG_SETMASK 2

#define ABI_SIGHUP  1
#define ABI_SIGINT  2
#define ABI_SIGQUIT 3
#define ABI_SIGILL  4
#define ABI_SIGTRAP 5
#define ABI_SIGABRT 6
#define ABI_SIGBUS  7
#define ABI_SIGFPE  8
#define ABI_SIGKILL 9
#define ABI_SIGUSR1 10
#define ABI_SIGSEGV 11
#define ABI_SIGPIPE 13
#define ABI_SIGALRM 14
#define ABI_SIGTERM 15
#define ABI_SIGCHLD 17
#define ABI_SIGCONT 18
#define ABI_SIGSTOP 19
#define ABI_SIGTSTP 20
#define ABI_SIGURG  23
#define ABI_SIGWINCH 28

struct sys_sigaction {
    uint64_t handler;
    uint32_t flags;
    uint32_t pad;
    uint64_t restorer;
    uint64_t mask;
};

struct sys_iovec {
    void *base;
    uint64_t len;
};

struct sys_msghdr {
    void *name;
    uint32_t namelen;
    uint32_t pad0;
    struct sys_iovec *iov;
    int32_t iovlen;
    uint32_t pad1;
    void *control;
    uint32_t controllen;
    uint32_t pad2;
    int32_t flags;
    uint32_t pad3;
};

struct sys_cmsghdr {
    uint32_t len;
    uint32_t pad;
    int32_t level;
    int32_t type;
};

struct sys_input_event {
    uint64_t sec;
    uint64_t nsec;
    uint16_t type;
    uint16_t code;
    int32_t value;
};

#define SYS_EV_KEY 0x01
#define SYS_EV_SYN 0x00

struct sys_fb {
    uint64_t phys;
    uint32_t width;
    uint32_t height;
    uint32_t pitch;
    uint8_t red_size;
    uint8_t red_shift;
    uint8_t green_size;
    uint8_t green_shift;
    uint8_t blue_size;
    uint8_t blue_shift;
    uint8_t reserved_size;
    uint8_t reserved_shift;
};
#define ABI_EBADTYPE (-91)

#define ABI_O_ACCMODE   0x3
#define ABI_O_RDONLY    0x0
#define ABI_O_WRONLY    0x1
#define ABI_O_RDWR      0x2
#define ABI_O_CREAT     0x40
#define ABI_O_EXCL      0x80
#define ABI_O_TRUNC     0x200
#define ABI_O_DIRECTORY 0x10000
#define ABI_O_NONBLOCK  0x800
#define ABI_O_APPEND    0x400
#define ABI_O_NOCTTY    0x100
#define ABI_O_CLOEXEC   0x80000

#define ABI_PRINT_NONE 3

#define ABI_SEEK_SET 0
#define ABI_SEEK_CUR 1
#define ABI_SEEK_END 2

#define ABI_F_DUPFD 0
#define ABI_F_GETFD 1
#define ABI_F_SETFD 2
#define ABI_F_GETFL 3
#define ABI_F_SETFL 4

#define ABI_KTTY_GETDEST 0x5401
#define ABI_KTTY_SETDEST 0x5402
#define ABI_KTTY_GETFG   0x540F
#define ABI_KTTY_SETFG   0x5410
#define ABI_KTTY_SETCTTY 0x540E
#define ABI_KTTY_NOTTY   0x5422

#define ABI_FD_RIGHT_READ 1

struct sys_stat {
    uint64_t size;
    uint64_t cluster;
    uint32_t attr;
    uint32_t is_dir;
    uint32_t mode;
    uint32_t uid;
    uint32_t gid;
    uint32_t pad;
    int64_t atime;
    int64_t mtime;
    int64_t ctime;
    char name[ABI_MAX_NAME];
};

struct sys_inotify_event {
    int32_t wd;
    uint32_t mask;
    uint32_t cookie;
    uint32_t len;
};

struct sys_statfs {
    uint64_t total_blocks;
    uint64_t free_blocks;
    uint64_t total_inodes;
    uint64_t free_inodes;
    uint32_t block_size;
    uint32_t name_max;
};struct sys_dirent {
    uint64_t size;
    uint32_t cluster;
    uint32_t attr;
    uint32_t is_dir;
    char name[ABI_MAX_NAME];
};

struct sys_timespec {
    int64_t sec;
    int64_t nsec;
};

struct sys_timespec2 {
    int64_t asec;
    int64_t ansec;
    int64_t msec;
    int64_t mnsec;
};

struct sys_pollfd {
    int32_t fd;
    int16_t events;
    int16_t revents;
};

struct sys_termios {
    uint32_t c_iflag;
    uint32_t c_oflag;
    uint32_t c_cflag;
    uint32_t c_lflag;
    uint8_t c_line;
    uint8_t c_cc[32];
    uint32_t c_ibaud;
    uint32_t c_obaud;
};

struct sys_winsize {
    uint16_t ws_row;
    uint16_t ws_col;
    uint16_t ws_xpixel;
    uint16_t ws_ypixel;
};

#define ABI_POLLIN   0x001
#define ABI_POLLOUT  0x004
#define ABI_POLLERR  0x008
#define ABI_POLLHUP  0x010
#define ABI_POLLNVAL 0x020

#define ABI_EPOLLIN     0x001
#define ABI_EPOLLPRI    0x002
#define ABI_EPOLLOUT    0x004
#define ABI_EPOLLERR    0x008
#define ABI_EPOLLHUP    0x010
#define ABI_EPOLLRDNORM 0x040
#define ABI_EPOLLWRNORM 0x100
#define ABI_EPOLLRDHUP  0x2000
#define ABI_EPOLLET     (1U << 31)
#define ABI_EPOLL_CTL_ADD 1
#define ABI_EPOLL_CTL_DEL 2
#define ABI_EPOLL_CTL_MOD 3
#define ABI_EPOLL_CLOEXEC 0x80000

#define ABI_EFD_SEMAPHORE 0x1
#define ABI_EFD_CLOEXEC   0x80000
#define ABI_EFD_NONBLOCK  0x800

#define ABI_TFD_NONBLOCK   0x800
#define ABI_TFD_CLOEXEC    0x80000
#define ABI_TFD_TIMER_ABSTIME 0x1

#define ABI_SFD_CLOEXEC  0x80000
#define ABI_SFD_NONBLOCK 0x800

#define ABI_MFD_CLOEXEC      0x1
#define ABI_MFD_ALLOW_SEALING 0x2

struct sys_epoll_event {
    uint32_t events;
    uint64_t data;
} __attribute__((packed));

struct sys_signalfd_siginfo {
    uint32_t ssi_signo;
    int32_t ssi_errno;
    int32_t ssi_code;
    uint32_t ssi_pid;
    uint32_t ssi_uid;
    int32_t ssi_fd;
    uint32_t ssi_tid;
    uint32_t ssi_band;
    uint32_t ssi_overrun;
    uint32_t ssi_trapno;
    int32_t ssi_status;
    int32_t ssi_int;
    uint64_t ssi_ptr;
    uint64_t ssi_utime;
    uint64_t ssi_stime;
    uint64_t ssi_addr;
    uint16_t ssi_addr_lsb;
    uint16_t __pad2;
    int32_t ssi_syscall;
    uint64_t ssi_call_addr;
    uint32_t ssi_arch;
    uint8_t __pad[28];
};

struct sys_itimerspec {
    struct sys_timespec it_interval;
    struct sys_timespec it_value;
};

#define ABI_TCGETATTR 0
#define ABI_TCSETATTR 1
#define ABI_TCSANOW   0
#define ABI_TCSADRAIN 1
#define ABI_TCSaflUSH 2

#define ABI_CLOCK_REALTIME  0
#define ABI_CLOCK_MONOTONIC 1

#define ABI_MMAP_PROT_READ   1
#define ABI_MMAP_PROT_WRITE  2
#define ABI_MMAP_PROT_EXEC   4
#define ABI_MMAP_ANON       0x20
#define ABI_MMAP_SHARED     0x01
#define ABI_MMAP_PRIVATE    0x02
#define ABI_MMAP_FIXED      0x10

#define ABI_MREMAP_MAYMOVE  0x01

#define ABI_F_GETLK         5
#define ABI_F_SETLK         6
#define ABI_F_SETLKW        7
#define ABI_F_RDLCK         0
#define ABI_F_WRLCK         1
#define ABI_F_UNLCK         2

struct sys_flock {
    int16_t type;
    int16_t whence;
    int64_t start;
    int64_t len;
    int32_t pid;
    int32_t pad;
};

#define ABI_FUTEX_WAIT 0
#define ABI_FUTEX_WAKE 1

#define ABI_CLONE_VM        0x00000100ULL
#define ABI_CLONE_FS        0x00000200ULL
#define ABI_CLONE_FILES     0x00000400ULL
#define ABI_CLONE_SIGHAND   0x00000800ULL
#define ABI_CLONE_THREAD    0x00010000ULL
#define ABI_CLONE_PARENT_SETTID 0x00100000ULL
#define ABI_CLONE_CHILD_CLEARTID  0x00200000ULL
#define ABI_CLONE_SYSVSEM   0x00040000ULL
#define ABI_CLONE_SETTLS    0x00080000ULL

#define ABI_PIPE_CAPACITY 65536
#define ABI_PIPE_BUF 4096

#define ABI_AT_NULL    0
#define ABI_AT_PHDR    3
#define ABI_AT_PHENT   4
#define ABI_AT_PHNUM   5
#define ABI_AT_PAGESZ  6
#define ABI_AT_BASE    7
#define ABI_AT_ENTRY   9
#define ABI_AT_UID     11
#define ABI_AT_EUID    12
#define ABI_AT_GID     13
#define ABI_AT_EGID    14
#define ABI_AT_SECURE  23
#define ABI_AT_RANDOM  25

#include "syscalls.def"

#define X(name, num, ...) SYS_##name = num,
enum syscall_nr { SYSCALLS SYSCALL_NR_MAX = 256 };
#undef X

#define SYSCALL_NR_COUNT (SYSCALL_NR_MAX)

#endif
