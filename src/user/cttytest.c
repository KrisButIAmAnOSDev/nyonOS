#define _GNU_SOURCE 1
#define _XOPEN_SOURCE 700
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <termios.h>

static int fail;

static void ck(int cond, const char *what) {
    if (!cond) { printf("CTTYTEST FAIL %s errno=%d\n", what, errno); fail = 1; }
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);

    int pre = open("/dev/tty", O_RDWR);
    ck(pre < 0, "no ctty initially");
    if (pre >= 0) close(pre);

    ck(setsid() >= 0, "setsid");

    int cfd = open("/dev/console", O_RDWR);
    ck(cfd >= 0, "open console");
    if (cfd < 0) {
        printf("CTTYTEST: FAILED\n");
        return 1;
    }

    ck(ioctl(cfd, TIOCSCTTY, 0) == 0, "tiocsctty");

    int tfd = open("/dev/tty", O_RDWR);
    ck(tfd >= 0, "open /dev/tty after acquire");
    if (tfd >= 0) {
        pid_t fg = tcgetpgrp(tfd);
        printf("CTTYPROBE tcgetpgrp=%d getpgrp=%d getpid=%d\n",
               (int)fg, (int)getpgrp(), (int)getpid());
        ck(fg >= 0, "tcgetpgrp succeeds");
        ck(tcsetpgrp(tfd, getpgrp()) == 0, "tcsetpgrp succeeds");
    }

    ck(ioctl(tfd >= 0 ? tfd : cfd, TIOCNOTTY, 0) == 0, "tiocnotty release");
    if (tfd >= 0) close(tfd);
    close(cfd);

    printf("CTTYTEST: %s\n", fail ? "FAILED" : "PASSED");
    return fail ? 1 : 0;
}
