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
    if (!cond) { printf("RUNSVTEST FAIL %s errno=%d\n", what, errno); fail = 1; }
}

static int read_file(const char *path, char *buf, size_t cap) {
    memset(buf, 0, cap);
    FILE *f = fopen(path, "r");
    if (!f) return -1;
    size_t n = fread(buf, 1, cap - 1, f);
    fclose(f);
    return (int)n;
}

static int count_in_file(const char *path, const char *needle) {
    char buf[8192];
    if (read_file(path, buf, sizeof buf) < 0) return 0;
    int count = 0;
    const char *p = buf;
    size_t nl = strlen(needle);
    while ((p = strstr(p, needle)) != NULL) {
        count++;
        p += nl;
    }
    return count;
}

static int wait_count(const char *path, const char *needle, int want, int tries) {
    for (int i = 0; i < tries; i++) {
        if (count_in_file(path, needle) >= want) return 1;
        usleep(200000);
    }
    return count_in_file(path, needle) >= want;
}

static int wait_text(const char *path, const char *needle, int tries) {
    char buf[4096];
    for (int i = 0; i < tries; i++) {
        if (read_file(path, buf, sizeof buf) >= 0 && strstr(buf, needle)) return 1;
        usleep(200000);
    }
    return read_file(path, buf, sizeof buf) >= 0 && strstr(buf, needle) != NULL;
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

static long file_size(const char *path) {
    struct stat st;
    if (stat(path, &st)) return -1;
    return (long)st.st_size;
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    const char *base = "/test/runsvtest";
    const char *svc = "/test/runsvtest/svc";
    const char *log = "/test/runsvtest/svc.log";
    const char *pidfile = "/test/runsvtest/svc/supervise/pid";

    mkdir(base, 0755);
    mkdir(svc, 0755);
    unlink(log);

    FILE *f = fopen("/test/runsvtest/svc/run", "w");
    ck(f != NULL, "write svc run");
    if (f) {
        fputs("#!/usr/local/bin/python3\n"
              "import time\n"
              "log = open('/test/runsvtest/svc.log', 'a')\n"
              "log.write('started\\n')\n"
              "log.flush()\n"
              "while True:\n"
              "    log.write('tick\\n')\n"
              "    log.flush()\n"
              "    time.sleep(1)\n", f);
        fclose(f);
        chmod("/test/runsvtest/svc/run", 0755);
    }

    char *envp[] = { "PATH=/usr/local/bin:/BIN:/usr/bin", "HOME=/root", NULL };

    pid_t dir = fork();
    if (dir == 0) {
        setsid();
        int lfd = open("/test/runsvtest/runsvdir.log", O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (lfd >= 0) {
            dup2(lfd, 1);
            dup2(lfd, 2);
            if (lfd > 2) close(lfd);
        }
        if (chdir(base) != 0) _exit(126);
        char *argv[] = { "/usr/local/bin/runsvdir", "/test/runsvtest", NULL };
        execve(argv[0], argv, envp);
        _exit(127);
    }
    ck(dir > 0, "fork runsvdir");
    if (dir < 0) {
        printf("RUNSVTEST: FAILED\n");
        return 1;
    }

    ck(wait_count(log, "started", 1, 75), "service started");
    {
        int pid_ok = 0;
        char pb[64];
        for (int i = 0; i < 25 && !pid_ok; i++) {
            if (read_file(pidfile, pb, sizeof pb) > 0 && atoi(pb) > 0) pid_ok = 1;
            else usleep(200000);
        }
        ck(pid_ok, "supervise pid file");
    }

    struct stat st;
    ck(stat("/test/runsvtest/svc/supervise/control", &st) == 0 && S_ISFIFO(st.st_mode),
       "control is fifo");

    char *svst[] = { "/usr/local/bin/sv", "status", (char *)svc, NULL };
    int rc = -1;
    for (int i = 0; i < 25; i++) {
        rc = run_capture(svst[0], svst, envp, "/test/runsvtest/sv1.log");
        if (rc == 0) break;
        usleep(200000);
    }
    ck(rc == 0, "sv status exit");
    ck(wait_text("/test/runsvtest/sv1.log", "run:", 5), "sv status run");

    char pidbuf[64];
    int spid = read_file(pidfile, pidbuf, sizeof pidbuf) > 0 ? atoi(pidbuf) : 0;
    ck(spid > 0, "service pid nonzero");
    if (spid > 0) kill((pid_t)spid, SIGKILL);
    ck(wait_count(log, "started", 2, 75), "service restarted after kill");

    char *svdown[] = { "/usr/local/bin/sv", "down", (char *)svc, NULL };
    rc = run_capture(svdown[0], svdown, envp, "/test/runsvtest/sv2.log");
    ck(rc == 0, "sv down exit");
    rc = run_capture(svst[0], svst, envp, "/test/runsvtest/sv3.log");
    ck(rc == 0, "sv status down exit");
    ck(wait_text("/test/runsvtest/sv3.log", "down:", 10), "sv status down");
    long sz1 = file_size(log);
    usleep(2500000);
    long sz2 = file_size(log);
    ck(sz1 >= 0 && sz2 == sz1, "ticks stopped while down");

    char *svup[] = { "/usr/local/bin/sv", "up", (char *)svc, NULL };
    rc = run_capture(svup[0], svup, envp, "/test/runsvtest/sv4.log");
    ck(rc == 0, "sv up exit");
    int ticks_then = count_in_file(log, "tick");
    ck(wait_count(log, "tick", ticks_then + 1, 50), "ticks resumed after up");

    kill(-dir, SIGKILL);
    {
        int st2 = 0;
        waitpid(dir, &st2, 0);
    }

    if (fail) {
        char lbuf[4096];
        if (read_file("/test/runsvtest/runsvdir.log", lbuf, sizeof lbuf) >= 0)
            printf("--- runsvdir.log ---\n%s\n", lbuf);
        if (read_file("/test/runsvtest/sv1.log", lbuf, sizeof lbuf) >= 0)
            printf("--- sv1.log ---\n%s\n", lbuf);
    }

    printf("RUNSVTEST: %s\n", fail ? "FAILED" : "PASSED");
    return fail ? 1 : 0;
}
