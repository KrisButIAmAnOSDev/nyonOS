#define _GNU_SOURCE 1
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
    if (!cond) { printf("XBPSTEST FAIL %s errno=%d\n", what, errno); fail = 1; }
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

static int read_contains(const char *path, const char *needle) {
    char buf[8192];
    memset(buf, 0, sizeof buf);
    FILE *f = fopen(path, "r");
    if (!f) return 0;
    size_t n = fread(buf, 1, sizeof buf - 1, f);
    buf[n] = 0;
    fclose(f);
    return strstr(buf, needle) != NULL;
}

static int file_exists(const char *path) {
    struct stat st;
    return stat(path, &st) == 0;
}

static int seed_key(void) {
    char namebuf[128];
    memset(namebuf, 0, sizeof namebuf);
    FILE *nf = fopen("/test/xbpsrepo/keyfile-name.txt", "r");
    if (!nf) return 0;
    if (!fgets(namebuf, sizeof namebuf, nf)) { fclose(nf); return 0; }
    fclose(nf);
    size_t nl = strlen(namebuf);
    while (nl && (namebuf[nl - 1] == '\n' || namebuf[nl - 1] == '\r'))
        namebuf[--nl] = 0;

    char dst[512];
    snprintf(dst, sizeof dst, "/var/db/xbps/keys/%s", namebuf);
    mkdir("/var/db", 0755);
    mkdir("/var/db/xbps", 0755);
    mkdir("/var/db/xbps/keys", 0755);

    FILE *in = fopen("/test/xbpsrepo/seed-key.plist", "rb");
    if (!in) return 0;
    FILE *out = fopen(dst, "wb");
    if (!out) { fclose(in); return 0; }
    char buf[1024];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, in)) > 0) {
        if (fwrite(buf, 1, n, out) != n) break;
    }
    fclose(in);
    fclose(out);
    return 1;
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    mkdir("/test/xbpstest", 0755);
    mkdir("/test/xbpstest/tmp", 0755);
    mkdir("/usr/local/etc/xbps.d", 0755);

    char *envp[] = { "PATH=/usr/local/bin:/BIN:/usr/bin", "HOME=/root",
                     "XBPS_ARCH=x86_64", "TMPDIR=/tmp", NULL };

    FILE *cf = fopen("/usr/local/etc/xbps.d/00-test-repo.conf", "w");
    ck(cf != NULL, "write repo conf");
    if (cf) {
        fputs("repository=/test/xbpsrepo\n", cf);
        fclose(cf);
    }

    ck(seed_key() != 0, "seed repo pubkey");

    const char *msg = "/usr/share/hello/msg.txt";
    unlink(msg);

    char *syncargv[] = { "/usr/local/bin/xbps-install", "-S", NULL };
    int src2 = run_capture(syncargv[0], syncargv, envp, "/test/xbpstest/sync.log");
    ck(src2 == 0, "xbps-install -S sync");

    char *instargv[] = { "/usr/local/bin/xbps-install", "-y", "hello", NULL };
    int rc = run_capture(instargv[0], instargv, envp, "/test/xbpstest/inst.log");
    ck(rc == 0, "xbps-install hello from repo");
    ck(file_exists(msg), "package file installed");
    ck(read_contains(msg, "hello from xbps package"), "package file content");

    char *qargv[] = { "/usr/local/bin/xbps-query", "-l", NULL };
    rc = run_capture(qargv[0], qargv, envp, "/test/xbpstest/query.log");
    ck(rc == 0, "xbps-query -l exit");
    ck(read_contains("/test/xbpstest/query.log", "hello-1.0_1"), "query lists hello");

    char *rmargv[] = { "/usr/local/bin/xbps-remove", "-y", "hello", NULL };
    rc = run_capture(rmargv[0], rmargv, envp, "/test/xbpstest/remove.log");
    ck(rc == 0, "xbps-remove hello exit");
    ck(!file_exists(msg), "package file removed");

    rc = run_capture(qargv[0], qargv, envp, "/test/xbpstest/query2.log");
    ck(rc == 0, "xbps-query -l after remove exit");
    ck(!read_contains("/test/xbpstest/query2.log", "hello-1.0_1"), "query no longer lists hello");

    if (fail) {
        show_tail("/test/xbpstest/sync.log");
        show_tail("/test/xbpstest/inst.log");
        show_tail("/test/xbpstest/query.log");
        show_tail("/test/xbpstest/remove.log");
    }
    printf("XBPSTEST: %s\n", fail ? "FAILED" : "PASSED");
    return fail ? 1 : 0;
}
