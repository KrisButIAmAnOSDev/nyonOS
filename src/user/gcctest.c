#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/wait.h>

static int fail;

static void ck(int cond, const char *what) {
    if (!cond) { printf("GCCNTEST FAIL %s errno=%d\n", what, errno); fail = 1; }
}

static void show_tail(const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) return;
    char buf[4096];
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    if (size > (long)sizeof buf - 1) fseek(f, size - (sizeof buf - 1), SEEK_SET);
    else fseek(f, 0, SEEK_SET);
    size_t n = fread(buf, 1, sizeof buf - 1, f);
    fclose(f);
    buf[n] = 0;
    printf("--- %s ---\n%s\n", path, buf);
}

static int run_capture(const char *path, char *const argv[], char *const envp[],
                       const char *logpath) {
    pid_t p = fork();
    if (p == 0) {
        int fd = open(logpath, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (fd >= 0) {
            dup2(fd, 1);
            dup2(fd, 2);
            if (fd > 2) close(fd);
        }
        execve(path, argv, envp);
        _exit(127);
    }
    if (p < 0) return -1;
    int st = 0;
    if (waitpid(p, &st, 0) != p) return -1;
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    mkdir("/test/gccwork", 0755);
    mkdir("/test/gccwork/tmp", 0755);

    FILE *f = fopen("/test/gccwork/hello.c", "w");
    ck(f != NULL, "write hello.c");
    if (f) {
        fputs("#include <stdio.h>\nint main(void){printf(\"HELLO_FROM_GCC\\n\");return 42;}\n", f);
        fclose(f);
    }

    char *envp[] = { "PATH=/usr/local/bin:/BIN:/usr/bin", "TMPDIR=/test/gccwork/tmp", NULL };
    char *gargv[] = { "/usr/local/bin/x86_64-nyonos-gcc", "-v",
                      "/test/gccwork/hello.c", "-o", "/test/gccwork/hello", NULL };
    int rc = run_capture(gargv[0], gargv, envp, "/test/gccwork/gcc.log");
    ck(rc == 0, "gcc compile hello.c");

    char *hargv[] = { "/test/gccwork/hello", NULL };
    rc = run_capture(hargv[0], hargv, envp, "/test/gccwork/hello.log");
    ck(rc == 42, "hello exit code 42");

    char buf[256];
    memset(buf, 0, sizeof buf);
    FILE *hf = fopen("/test/gccwork/hello.log", "r");
    ck(hf != NULL, "hello.log open");
    if (hf) {
        size_t n = fread(buf, 1, sizeof buf - 1, hf);
        buf[n] = 0;
        fclose(hf);
    }
    ck(strstr(buf, "HELLO_FROM_GCC") != NULL, "HELLO_FROM_GCC in output");

    if (fail) {
        show_tail("/test/gccwork/gcc.log");
        show_tail("/test/gccwork/hello.log");
    }
    printf("GCCNTEST: %s\n", fail ? "FAILED" : "PASSED");
    return fail ? 1 : 0;
}
