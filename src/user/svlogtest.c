#define _GNU_SOURCE 1
#define _XOPEN_SOURCE 700
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/wait.h>

static int fail;

static void ck(int cond, const char *what) {
    if (!cond) { printf("SVLOGTEST FAIL %s errno=%d\n", what, errno); fail = 1; }
}

static int read_file(const char *path, char *buf, size_t cap) {
    memset(buf, 0, cap);
    FILE *f = fopen(path, "r");
    if (!f) return -1;
    size_t n = fread(buf, 1, cap - 1, f);
    fclose(f);
    return (int)n;
}

static int wait_text(const char *path, const char *needle, int tries) {
    char buf[8192];
    for (int i = 0; i < tries; i++) {
        if (read_file(path, buf, sizeof buf) > 0 && strstr(buf, needle)) return 1;
        usleep(200000);
    }
    return 0;
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    mkdir("/test/svlog", 0755);

    FILE *f = fopen("/test/svlog/config", "w");
    ck(f != NULL, "write config");
    if (f) {
        fputs("s10000\nn10\n", f);
        fclose(f);
    }

    int lg[2];
    ck(pipe(lg) == 0, "pipe");

    pid_t sv = fork();
    if (sv == 0) {
        close(lg[1]);
        dup2(lg[0], 0);
        if (lg[0] > 2) close(lg[0]);
        chdir("/test/svlog");
        char *argv[] = { "/usr/local/bin/svlogd", "/test/svlog", NULL };
        execve(argv[0], argv, NULL);
        _exit(127);
    }
    ck(sv > 0, "fork svlogd");
    if (sv < 0) { printf("SVLOGTEST: FAILED\n"); return 1; }
    close(lg[0]);

    usleep(400000);

    const char *l1 = "svlog line one\n";
    const char *l2 = "svlog line two\n";
    ck(write(lg[1], l1, strlen(l1)) == (ssize_t)strlen(l1), "write line one");
    ck(write(lg[1], l2, strlen(l2)) == (ssize_t)strlen(l2), "write line two");

    ck(wait_text("/test/svlog/current", "svlog line one", 30), "logged line one");
    ck(wait_text("/test/svlog/current", "svlog line two", 10), "logged line two");

    {
        char b[4096];
        int n = read_file("/test/svlog/current", b, sizeof b);
        ck(n > 0, "current log exists");
        ck(strstr(b, "svlog line one") != NULL, "line one content");
    }

    close(lg[1]);
    kill(sv, SIGTERM);
    {
        int st = 0;
        waitpid(sv, &st, 0);
    }

    if (fail) {
        char b[2048];
        if (read_file("/test/svlog/current", b, sizeof b) >= 0)
            printf("--- current ---\n%s\n", b);
    }
    printf("SVLOGTEST: %s\n", fail ? "FAILED" : "PASSED");
    return fail ? 1 : 0;
}
