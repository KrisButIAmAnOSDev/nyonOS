#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>

static int fail;

static void ck(int cond, const char *what) {
    if (!cond) { printf("LINKSTEST FAIL %s errno=%d\n", what, errno); fail = 1; }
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
    char buf[16384];
    memset(buf, 0, sizeof buf);
    FILE *f = fopen(path, "r");
    if (!f) return 0;
    size_t n = fread(buf, 1, sizeof buf - 1, f);
    buf[n] = 0;
    fclose(f);
    return strstr(buf, needle) != NULL;
}

static int have_ipv4(void) {
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) return 0;
    struct sockaddr_in any;
    memset(&any, 0, sizeof any);
    any.sin_family = AF_INET;
    bind(fd, (struct sockaddr *)&any, sizeof any);
    struct sockaddr_in sin;
    memset(&sin, 0, sizeof sin);
    sin.sin_family = AF_INET;
    sin.sin_addr.s_addr = htonl(0x08080808);
    sin.sin_port = htons(53);
    int ok = 0;
    if (connect(fd, (struct sockaddr *)&sin, sizeof sin) == 0) {
        struct sockaddr_in local;
        socklen_t len = sizeof local;
        memset(&local, 0, sizeof local);
        if (getsockname(fd, (struct sockaddr *)&local, &len) == 0 &&
            local.sin_addr.s_addr != 0 &&
            local.sin_addr.s_addr != htonl(0x7f000001))
            ok = 1;
    }
    close(fd);
    return ok;
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    mkdir("/test/linkswork", 0755);
    mkdir("/test/linkswork/tmp", 0755);

    if (!have_ipv4()) {
        printf("LINKSTEST: network not configured, https check skipped\n");
        return 0;
    }

    char *envp[] = { "PATH=/usr/local/bin:/BIN:/usr/bin", "HOME=/root",
                     "TERM=xterm", "TMPDIR=/tmp", NULL };
    char *largv[] = { "/usr/local/bin/links", "-dump", "https://example.com", NULL };
    int rc = run_capture(largv[0], largv, envp, "/test/linkswork/links.log");
    ck(rc == 0, "links -dump exit 0");
    ck(read_contains("/test/linkswork/links.log", "documentation examples"),
       "links https page content");

    if (fail) show_tail("/test/linkswork/links.log");
    printf("LINKSTEST: %s\n", fail ? "FAILED" : "PASSED");
    return fail ? 1 : 0;
}
