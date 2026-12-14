#define _GNU_SOURCE 1
#define _XOPEN_SOURCE 700
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <termios.h>
#include <pty.h>
#include <sys/ioctl.h>
#include <sys/wait.h>

static int fail;
static unsigned long total_out;

static void ck(int cond, const char *what) {
    if (!cond) { printf("NANOTEST FAIL %s errno=%d\n", what, errno); fail = 1; }
}

static int wait_text(int fd, char *acc, size_t cap, size_t *len_io, const char *needle, int tries) {
    for (int i = 0; i < tries; i++) {
        struct pollfd pfd = { .fd = fd, .events = POLLIN };
        int r = poll(&pfd, 1, 100);
        if (r < 0) return -1;
        if (r == 0) continue;
        ssize_t n = read(fd, acc + *len_io, cap - 1 - *len_io);
        if (n < 0) return -1;
        if (n == 0) break;
        *len_io += (size_t)n;
        acc[*len_io] = 0;
        total_out += (unsigned long)n;
        if (strstr(acc, needle)) return 0;
        if (*len_io >= cap - 1) {
            memmove(acc, acc + (*len_io / 2), *len_io - *len_io / 2);
            *len_io -= *len_io / 2;
            acc[*len_io] = 0;
        }
    }
    return strstr(acc, needle) ? 0 : -1;
}

static int drain_ms(int fd, int ms) {
    char buf[1024];
    int waited = 0;
    while (waited < ms) {
        struct pollfd pfd = { .fd = fd, .events = POLLIN };
        int r = poll(&pfd, 1, 100);
        if (r < 0) return -1;
        if (r == 0) { waited += 100; continue; }
        ssize_t n = read(fd, buf, sizeof buf);
        if (n < 0) return -1;
        if (n == 0) break;
        total_out += (unsigned long)n;
        waited = 0;
    }
    return 0;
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

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    unlink("/test/nanotest.txt");

    char acc[16384];
    size_t len = 0;
    acc[0] = 0;

    int master = -1;
    pid_t pid = forkpty(&master, NULL, NULL, NULL);
    if (pid == 0) {
        char *argv[] = { "/BIN/nano", "/test/nanotest.txt", NULL };
        char *envp[] = { "TERM=xterm", "HOME=/root", "PATH=/BIN:/usr/bin", NULL };
        execve(argv[0], argv, envp);
        _exit(127);
    }
    ck(pid > 0 && master >= 0, "forkpty nano");
    if (fail) { printf("NANOTEST: FAILED\n"); return 1; }

    struct winsize ws;
    memset(&ws, 0, sizeof ws);
    ws.ws_row = 24;
    ws.ws_col = 80;
    ioctl(master, TIOCSWINSZ, &ws);

    if (wait_text(master, acc, sizeof acc, &len, "Exit", 100) != 0) {
        printf("NANOTEST master early output=[");
        for (size_t i = 0; i < len; i++) {
            unsigned char ch = (unsigned char)acc[i];
            if (ch >= 32 && ch < 127) putchar(ch);
            else printf("\\x%02x", ch);
        }
        printf("]\n");
        drain_ms(master, 1000);
        printf("NANOTEST after drain total=%lu acc=[", total_out);
        for (size_t i = 0; i < len; i++) {
            unsigned char ch = (unsigned char)acc[i];
            if (ch >= 32 && ch < 127) putchar(ch);
            else printf("\\x%02x", ch);
        }
        printf("]\n");
    }
    ck(wait_text(master, acc, sizeof acc, &len, "Exit", 10) == 0, "nano screen drawn");
    ck(wait_text(master, acc, sizeof acc, &len, "GNU nano", 50) == 0, "nano banner");

    ck(write_all(master, "hello nano\r", 11) == 0, "type line1");
    drain_ms(master, 400);

    ck(write_all(master, "abc\x7f" "d\r", 6) == 0, "type line2 with erase");
    drain_ms(master, 400);

    ck(write_all(master, "\x1b[A\x1b[C\x1b[B\x1b[D", 12) == 0, "arrow keys");
    drain_ms(master, 400);

    static char longline[151];
    memset(longline, 'y', 150);
    longline[150] = '\r';
    ck(write_all(master, longline, sizeof longline) == 0, "type long line");
    drain_ms(master, 600);

    {
        struct winsize big;
        memset(&big, 0, sizeof big);
        big.ws_row = 40;
        big.ws_col = 120;
        ck(ioctl(master, TIOCSWINSZ, &big) == 0, "resize ioctl");
        drain_ms(master, 600);
    }

    ck(write_all(master, "\x14", 1) == 0, "ctrl-t execute prompt");
    drain_ms(master, 300);
    ck(write_all(master, "\x1a", 1) == 0, "ctrl-z suspend byte");
    {
        int stopped = 0;
        for (int i = 0; i < 50 && !stopped; i++) {
            int st = 0;
            pid_t w = waitpid(pid, &st, WNOHANG | WUNTRACED);
            if (w == pid && WIFSTOPPED(st)) stopped = 1;
            if (!stopped) usleep(100000);
        }
        ck(stopped, "nano stopped on ctrl-z");
        kill(pid, SIGCONT);
        drain_ms(master, 800);
    }

    ck(write_all(master, "\x18", 1) == 0, "ctrl-x exit");
    len = 0;
    acc[0] = 0;
    ck(wait_text(master, acc, sizeof acc, &len, "Save", 100) == 0, "save prompt");
    ck(write_all(master, "y", 1) == 0, "save yes");
    drain_ms(master, 400);
    ck(write_all(master, "\r", 1) == 0, "save filename enter");

    int st = 0;
    int reaped = 0;
    for (int i = 0; i < 100 && !reaped; i++) {
        pid_t w = waitpid(pid, &st, WNOHANG);
        if (w == pid) reaped = 1;
        else usleep(100000);
    }
    ck(reaped, "nano exited");
    if (reaped) ck(WIFEXITED(st) && WEXITSTATUS(st) == 0, "nano exit code 0");
    close(master);

    char content[8192];
    memset(content, 0, sizeof content);
    FILE *f = fopen("/test/nanotest.txt", "r");
    ck(f != NULL, "saved file exists");
    if (f) {
        size_t n = fread(content, 1, sizeof content - 1, f);
        content[n] = 0;
        fclose(f);
    }
    ck(strstr(content, "hello nano") != NULL, "file has line1");
    ck(strstr(content, "abd") != NULL, "file has erased line");
    {
        int ycount = 0;
        for (const char *p = content; *p; p++)
            if (*p == 'y') ycount++;
        ck(ycount >= 100, "file has long wrapped line");
    }
    ck(total_out > 2048, "nano drew substantial screen output");
    printf("NANOTEST master output bytes=%lu\n", total_out);

    printf("NANOTEST: %s\n", fail ? "FAILED" : "PASSED");
    return fail ? 1 : 0;
}
