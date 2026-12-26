#ifndef TEST_H
#define TEST_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

typedef uint64_t vaddr_t;

bool mount_first_fat(int *out_drive);
bool mount_primary_ext2(void);
void tty_inject(const char *s);
void tty_drain(void);

void fs_test(void);
void fd_test(void);
void mm_test(void);
void pipe_test(void);
void fswrite_test(void);
void fd2_test(void);
void mmap_test(void);
void procfs_test(void);
void futex_pair_test(void);
void sysdep_test(void);
void exectest_run(void);
void tlstest_run(void);
void proctest_run(void);
void clktest_run(void);
void forktest_run(void);
void sigtest_run(void);
void asynctest_run(void);
void ev_test(void);
void fb_test(void);
void dev_test(void);
void tty_cc_test(void);
void sys_test(void);
void shell_run(void);
void thread_test(void);
void tcp_test(void);
void ssh_test(void);
void pty_test(void);
void gcc_test(void);
void nano_test(void);
void python_test(void);
void fifo_test(void);
void runit_test(void);
void ctty_test(void);
void login_test(void);
void links_test(void);
void svlog_test(void);
void xbps_test(void);
void tmpfs_test(void);
void inotify_test(void);
void pidfd_test(void);
void tinygl_test(void);
void ossh_test(void);
void mlibc_hello_test(void);
void tty_isolation_test(vaddr_t a_rip, vaddr_t b_rip, vaddr_t c_rip,
                        size_t code_bytes, size_t code_pages);
void wait_test(vaddr_t rip, size_t code_bytes, size_t code_pages);
bool run_c_program(void *node, uint64_t *entry_out, const char **argv, size_t argc);
void elf_bad_test(const char *name, const uint8_t *img, size_t len,
                  size_t file_size, int want, int *bad);
void elf_reject_test(int *bad);
void elf_run_test(void);

#endif