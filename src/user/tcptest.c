#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include <errno.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <sys/wait.h>

static int fail;

static void ck(int cond, const char *what) {
    if (!cond) { printf("TCPTEST FAIL %s errno=%d\n", what, errno); fail = 1; }
}

static void fill_addr(struct sockaddr_in *a, const char *ip, int port) {
    memset(a, 0, sizeof *a);
    a->sin_family = AF_INET;
    a->sin_port = htons((unsigned short)port);
    inet_pton(AF_INET, ip, &a->sin_addr);
}

static int write_all(int fd, const void *buf, size_t len) {
    const char *p = (const char *)buf;
    size_t off = 0;
    while (off < len) {
        ssize_t w = write(fd, p + off, len - off);
        if (w <= 0) return -1;
        off += (size_t)w;
    }
    return 0;
}

static int read_all(int fd, void *buf, size_t len) {
    char *p = (char *)buf;
    size_t off = 0;
    while (off < len) {
        ssize_t r = read(fd, p + off, len - off);
        if (r <= 0) return -1;
        off += (size_t)r;
    }
    return 0;
}

#define BULK 20000

int main(void) {
    pid_t pid = fork();
    if (pid == 0) {
        int s = socket(AF_INET, SOCK_STREAM, 0);
        if (s < 0) _exit(2);
        struct sockaddr_in a;
        fill_addr(&a, "127.0.0.1", 18081);
        if (bind(s, (struct sockaddr *)&a, sizeof a) < 0) _exit(3);
        if (listen(s, 4) < 0) _exit(4);
        int c = accept(s, NULL, NULL);
        if (c < 0) _exit(5);
        char buf[32];
        ssize_t n = read(c, buf, sizeof buf - 1);
        if (n <= 0) _exit(6);
        buf[n] = 0;
        if (strcmp(buf, "ping123") != 0) _exit(7);
        if (write(c, "pong456", 7) != 7) _exit(8);
        close(c);

        int c2 = accept(s, NULL, NULL);
        if (c2 < 0) _exit(9);
        static char bulk[BULK];
        if (read_all(c2, bulk, sizeof bulk) < 0) _exit(10);
        for (int i = 0; i < BULK; i++)
            if (bulk[i] != (char)(i * 7 % 251)) _exit(11);
        if (write_all(c2, bulk, sizeof bulk) < 0) _exit(12);
        close(c2);
        close(s);
        _exit(0);
    }
    ck(pid > 0, "fork");
    usleep(300000);

    int s = socket(AF_INET, SOCK_STREAM, 0);
    ck(s >= 0, "socket");
    struct sockaddr_in a;
    fill_addr(&a, "127.0.0.1", 18081);
    ck(connect(s, (struct sockaddr *)&a, sizeof a) == 0, "connect");
    ck(write(s, "ping123", 7) == 7, "write");
    char buf[32];
    memset(buf, 0, sizeof buf);
    ssize_t n = read(s, buf, sizeof buf - 1);
    ck(n == 7 && strcmp(buf, "pong456") == 0, "read pong");
    close(s);

    int s2 = socket(AF_INET, SOCK_STREAM, 0);
    ck(s2 >= 0, "socket2");
    ck(connect(s2, (struct sockaddr *)&a, sizeof a) == 0, "connect2");
    static char wbuf[BULK];
    static char rbuf[BULK];
    for (int i = 0; i < BULK; i++) wbuf[i] = (char)(i * 7 % 251);
    ck(write_all(s2, wbuf, sizeof wbuf) == 0, "write bulk");
    ck(read_all(s2, rbuf, sizeof rbuf) == 0, "read bulk");
    ck(memcmp(wbuf, rbuf, BULK) == 0, "bulk content");
    close(s2);

    int st = 0;
    ck(waitpid(pid, &st, 0) == pid, "waitpid");
    ck(WIFEXITED(st) && WEXITSTATUS(st) == 0, "child ok");

    int s3 = socket(AF_INET, SOCK_STREAM, 0);
    fill_addr(&a, "127.0.0.1", 18099);
    ck(s3 >= 0 && connect(s3, (struct sockaddr *)&a, sizeof a) < 0, "connect refused");
    close(s3);

    printf("TCPTEST: %s\n", fail ? "FAILED" : "PASSED");
    return fail ? 1 : 0;
}
