#include <stdio.h>
#include <unistd.h>
#include <sys/wait.h>

static long sys_unshare_ns(void) {
    long ret;
    __asm__ volatile("syscall" : "=a"(ret) : "a"(102L) : "rcx", "r11", "memory");
    return ret;
}

static int has_hello(void) {
    FILE *f = fopen("/BIN/hello", "r");
    if (!f) return 0;
    fclose(f);
    return 1;
}

int main(void) {
    printf("NS: before=%d\n", has_hello());
    long r = sys_unshare_ns();
    printf("NS: unshare=%ld after=%d\n", r, has_hello());
    if (r != 0 || !has_hello()) return 1;

    pid_t kid = fork();
    if (kid == 0) {
        long r2 = sys_unshare_ns();
        printf("NS: child unshare=%ld hello=%d\n", r2, has_hello());
        _exit(r2 == 0 && has_hello() ? 0 : 1);
    }
    int st = 0;
    waitpid(kid, &st, 0);
    printf("NS: child status=%d %s parent hello=%d\n", st,
           WIFEXITED(st) && WEXITSTATUS(st) == 0 ? "PASSED" : "FAILED",
           has_hello());
    return 0;
}
