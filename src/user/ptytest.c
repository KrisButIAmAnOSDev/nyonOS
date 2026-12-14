#define _XOPEN_SOURCE 600
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include <errno.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <pty.h>
#include <sys/wait.h>

static int fail;

static void ck(int cond, const char *what) {
    if (!cond) { printf("PTYTEST FAIL %s errno=%d\n", what, errno); fail = 1; }
}

static int read_until(int fd, char *buf, size_t cap, const char *needle) {
    size_t total = 0;
    buf[0] = 0;
    for (int tries = 0; tries < 100; tries++) {
        struct pollfd pfd = { .fd = fd, .events = POLLIN };
        int r = poll(&pfd, 1, 50);
        if (r < 0) return -1;
        if (r == 0) continue;
        ssize_t n = read(fd, buf + total, cap - 1 - total);
        if (n < 0) return -1;
        if (n == 0) break;
        total += (size_t)n;
        buf[total] = 0;
        if (strstr(buf, needle)) return 0;
        if (total >= cap - 1) break;
    }
    return strstr(buf, needle) ? 0 : -1;
}

static int read_exact(int fd, char *buf, size_t len) {
    size_t off = 0;
    while (off < len) {
        struct pollfd pfd = { .fd = fd, .events = POLLIN };
        if (poll(&pfd, 1, 2000) <= 0) return -1;
        ssize_t n = read(fd, buf + off, len - off);
        if (n <= 0) return -1;
        off += (size_t)n;
    }
    return 0;
}

int main(void) {
    int master = -1, slave = -1;
    char name[64];
    ck(openpty(&master, &slave, name, NULL, NULL) == 0, "openpty");
    if (fail) { printf("PTYTEST: FAILED\n"); return 1; }
    printf("PTYTEST slave=%s master=%d slavefd=%d\n", name, master, slave);
    ck(strstr(name, "/dev/pts/") == name, "ptsname path");

    struct termios raw;
    ck(tcgetattr(slave, &raw) == 0, "tcgetattr");
    struct termios save = raw;
    raw.c_iflag &= ~(BRKINT | ICRNL | INPCK | ISTRIP | IXON);
    raw.c_cflag = (raw.c_cflag & ~(CSIZE | PARENB)) | CS8;
    raw.c_lflag &= ~(ECHO | ECHONL | ICANON | ISIG | IEXTEN);
    raw.c_oflag &= ~OPOST;
    raw.c_cc[VMIN] = 1;
    raw.c_cc[VTIME] = 0;
    ck(tcsetattr(slave, TCSANOW, &raw) == 0, "tcsetattr raw");

    static char wbuf[5000];
    static char rbuf[5000];
    for (int i = 0; i < 5000; i++) wbuf[i] = (char)(i * 13 % 251);
    ck(write(master, wbuf, sizeof wbuf) == (ssize_t)sizeof wbuf, "master write");
    ck(read_exact(slave, rbuf, sizeof rbuf) == 0, "slave read raw");
    ck(memcmp(wbuf, rbuf, sizeof wbuf) == 0, "raw m2s content");

    ck(write(slave, wbuf, sizeof wbuf) == (ssize_t)sizeof wbuf, "slave write");
    memset(rbuf, 0, sizeof rbuf);
    ck(read_exact(master, rbuf, sizeof rbuf) == 0, "master read raw");
    ck(memcmp(wbuf, rbuf, sizeof wbuf) == 0, "raw s2m content");

    ck(tcsetattr(slave, TCSANOW, &save) == 0, "restore termios");
    ck(write(master, "hellopty\n", 9) == 9, "master write line");
    char line[64];
    memset(line, 0, sizeof line);
    ck(read_exact(slave, line, 9) == 0, "slave read line");
    ck(memcmp(line, "hellopty\n", 9) == 0, "canonical line content");

    char echo[128];
    ck(read_until(master, echo, sizeof echo, "hellopty") == 0, "echo seen on master");

    {
        struct termios tio;
        ck(tcgetattr(slave, &tio) == 0, "ixon tcgetattr");
        tio.c_iflag |= IXON;
        ck(tcsetattr(slave, TCSANOW, &tio) == 0, "ixon tcsetattr");
        ck(write(slave, "AB", 2) == 2, "ixon write AB");
        char ab[2];
        ck(read_exact(master, ab, 2) == 0 && memcmp(ab, "AB", 2) == 0, "ixon read AB");
        ck(write(master, "\x13", 1) == 1, "ixon VSTOP");
        ck(write(slave, "CD", 2) == 2, "ixon write CD");
        struct pollfd pfd = { .fd = master, .events = POLLIN };
        ck(poll(&pfd, 1, 200) == 0, "ixon output held");
        ck(write(master, "\x11", 1) == 1, "ixon VSTART");
        char cd[2];
        ck(read_exact(master, cd, 2) == 0 && memcmp(cd, "CD", 2) == 0, "ixon read CD after start");
    }

    {
        int on = 1;
        ck(ioctl(master, 0x540F, &on) == 0, "packet mode on");
        ck(write(slave, "PKT!", 4) == 4, "packet write");
        char pkt[64];
        memset(pkt, 0, sizeof pkt);
        ssize_t pn = read(master, pkt, sizeof pkt);
        ck(pn == 5 && (unsigned char)pkt[0] == 1 && memcmp(pkt + 1, "PKT!", 4) == 0, "packet framing");
        int off = 0;
        ck(ioctl(master, 0x540F, &off) == 0, "packet mode off");
    }

    int m2 = -1;
    pid_t pid = forkpty(&m2, NULL, NULL, NULL);
    if (pid == 0) {
        char *argv[] = { "/BIN/bash", "-c", "echo INPTY:$((6*7))", NULL };
        execve(argv[0], argv, NULL);
        _exit(127);
    }
    ck(pid > 0, "forkpty");
    if (pid > 0) {
        char out[256];
        ck(read_until(m2, out, sizeof out, "INPTY:42") == 0, "forkpty shell output");
        int st = 0;
        ck(waitpid(pid, &st, 0) == pid, "forkpty waitpid");
        ck(WIFEXITED(st) && WEXITSTATUS(st) == 0, "forkpty exit");
        close(m2);
    }

    close(master);
    close(slave);
    printf("PTYTEST: %s\n", fail ? "FAILED" : "PASSED");
    return fail ? 1 : 0;
}
