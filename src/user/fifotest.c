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
    if (!cond) { printf("FIFOTEST FAIL %s errno=%d\n", what, errno); fail = 1; }
}

static int write_all(int fd, const char *s, size_t len) {
    size_t off = 0;
    while (off < len) {
        ssize_t n = write(fd, s + off, len - off);
        if (n <= 0) return -1;
        off += (size_t)n;
    }
    return 0;
}

static int read_all(int fd, char *buf, size_t cap) {
    size_t off = 0;
    while (off + 1 < cap) {
        ssize_t n = read(fd, buf + off, cap - 1 - off);
        if (n < 0) return -1;
        if (n == 0) break;
        off += (size_t)n;
    }
    buf[off] = 0;
    return (int)off;
}

static int wait_exit(pid_t pid, int ms) {
    int waited = 0;
    while (waited < ms) {
        int st = 0;
        pid_t w = waitpid(pid, &st, WNOHANG);
        if (w == pid) return 1;
        if (w < 0) return -1;
        usleep(20000);
        waited += 20;
    }
    kill(pid, SIGKILL);
    int st = 0;
    waitpid(pid, &st, 0);
    return 0;
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    unlink("/test/fifo1");

    ck(mkfifo("/test/fifo1", 0600) == 0, "mkfifo");
    ck(mkfifo("/test/fifo1", 0600) == -1 && errno == EEXIST, "mkfifo exists");

    struct stat st;
    ck(stat("/test/fifo1", &st) == 0, "stat fifo");
    ck(S_ISFIFO(st.st_mode), "stat is fifo");
    ck((st.st_mode & 0777) == 0600, "stat mode 0600");

    int wfd = open("/test/fifo1", O_WRONLY | O_NONBLOCK);
    ck(wfd == -1 && errno == ENXIO, "wronly nonblock no reader ENXIO");
    if (wfd >= 0) close(wfd);

    pid_t kid = fork();
    if (kid == 0) {
        int fd = open("/test/fifo1", O_WRONLY);
        if (fd < 0) _exit(2);
        write_all(fd, "hello fifo", 10);
        close(fd);
        _exit(0);
    }
    ck(kid > 0, "fork writer");
    usleep(200000);
    int rfd = open("/test/fifo1", O_RDONLY);
    ck(rfd >= 0, "reader open rendezvous");
    char buf[64];
    memset(buf, 0, sizeof buf);
    ck(rfd >= 0 && read_all(rfd, buf, sizeof buf) == 10, "read writer payload");
    ck(!strcmp(buf, "hello fifo"), "writer payload content");
    if (rfd >= 0) close(rfd);
    if (kid > 0) ck(wait_exit(kid, 5000) == 1, "writer child exited");

    kid = fork();
    if (kid == 0) {
        int fd = open("/test/fifo1", O_RDONLY);
        if (fd < 0) _exit(2);
        char b[64];
        memset(b, 0, sizeof b);
        read_all(fd, b, sizeof b);
        close(fd);
        _exit(!strcmp(b, "from parent") ? 0 : 3);
    }
    ck(kid > 0, "fork reader");
    usleep(200000);
    wfd = open("/test/fifo1", O_WRONLY);
    ck(wfd >= 0, "writer open rendezvous");
    if (wfd >= 0) {
        write_all(wfd, "from parent", 11);
        close(wfd);
    }
    if (kid > 0) {
        int st2 = 0;
        int done = wait_exit(kid, 5000);
        ck(done == 1, "reader child exited");
        (void)st2;
    }

    int rw = open("/test/fifo1", O_RDWR | O_NONBLOCK);
    ck(rw >= 0, "rdwr open");
    if (rw >= 0) {
        write_all(rw, "loop", 4);
        char b[8];
        memset(b, 0, sizeof b);
        ssize_t n = read(rw, b, 4);
        ck(n == 4 && !memcmp(b, "loop", 4), "rdwr loopback");
        close(rw);
    }

    ck(unlink("/test/fifo1") == 0, "unlink fifo");
    ck(mkfifo("/test/fifo1", 0644) == 0, "mkfifo recreate");
    ck(stat("/test/fifo1", &st) == 0 && S_ISFIFO(st.st_mode), "recreated is fifo");
    unlink("/test/fifo1");

    printf("FIFOTEST: %s\n", fail ? "FAILED" : "PASSED");
    return fail ? 1 : 0;
}
