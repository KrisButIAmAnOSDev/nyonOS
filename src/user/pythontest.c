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
    if (!cond) { printf("PYNTEST FAIL %s errno=%d\n", what, errno); fail = 1; }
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

static const char script[] =
    "import json, math, sys, threading\n"
    "results = []\n"
    "def work(n):\n"
    "    results.append(n * n)\n"
    "ts = [threading.Thread(target=work, args=(i,)) for i in range(5)]\n"
    "for t in ts:\n"
    "    t.start()\n"
    "for t in ts:\n"
    "    t.join()\n"
    "print('PYOK', sum(results), round(math.sqrt(2), 3), json.dumps({'a': 1}))\n"
    "sys.exit(7)\n";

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
    mkdir("/test/pywork", 0755);
    mkdir("/test/pywork/tmp", 0755);

    FILE *f = fopen("/test/pywork/main.py", "w");
    ck(f != NULL, "write main.py");
    if (f) {
        fputs(script, f);
        fclose(f);
    }

    char *envp[] = { "PATH=/usr/local/bin:/BIN:/usr/bin", "HOME=/root",
                     "TMPDIR=/tmp", "PYTHONDONTWRITEBYTECODE=1", NULL };
    char *pargv[] = { "/usr/local/bin/python3", "/test/pywork/main.py", NULL };
    int rc = run_capture(pargv[0], pargv, envp, "/test/pywork/python.log");
    ck(rc == 7, "python script exit code 7");

    char buf[512];
    memset(buf, 0, sizeof buf);
    FILE *pf = fopen("/test/pywork/python.log", "r");
    ck(pf != NULL, "python.log open");
    if (pf) {
        size_t n = fread(buf, 1, sizeof buf - 1, pf);
        buf[n] = 0;
        fclose(pf);
    }
    ck(strstr(buf, "PYOK 30 1.414") != NULL, "PYOK arithmetic/thread output");
    ck(strstr(buf, "{\"a\": 1}") != NULL, "json output");

    if (!have_ipv4()) {
        printf("PYNTEST: network not configured, https checks skipped\n");
    } else {
        static const char sslscript[] =
            "import urllib.request\n"
            "b = urllib.request.urlopen('https://example.com', timeout=20).read()\n"
            "print('SSLBODY', len(b))\n"
            "print(b[:240].decode(errors='replace'))\n";
        FILE *sf = fopen("/test/pywork/fetch.py", "w");
        ck(sf != NULL, "write fetch.py");
        if (sf) {
            fputs(sslscript, sf);
            fclose(sf);
        }
        char *sargv[] = { "/usr/local/bin/python3", "/test/pywork/fetch.py", NULL };
        int src2 = run_capture(sargv[0], sargv, envp, "/test/pywork/ssl.log");
        ck(src2 == 0, "python https fetch exit 0");
        char sbuf[4096];
        memset(sbuf, 0, sizeof sbuf);
        FILE *sl = fopen("/test/pywork/ssl.log", "r");
        if (sl) {
            size_t sn = fread(sbuf, 1, sizeof sbuf - 1, sl);
            sbuf[sn] = 0;
            fclose(sl);
        }
        ck(strstr(sbuf, "SSLBODY") != NULL, "ssl body length printed");
        ck(strstr(sbuf, "Example Domain") != NULL, "ssl body starts at page head");
    }

    if (fail) {
        show_tail("/test/pywork/python.log");
        show_tail("/test/pywork/ssl.log");
    }
    printf("PYNTEST: %s\n", fail ? "FAILED" : "PASSED");
    return fail ? 1 : 0;
}
