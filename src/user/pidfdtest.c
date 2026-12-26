#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <sys/wait.h>
#include <sys/pidfd.h>

static int fail;

static void ck(int cond, const char *what) {
    if (!cond) {
        printf("PIDFDTEST FAIL %s errno=%d\n", what, errno);
        fail = 1;
    }
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);

    errno = 0;
    ck(pidfd_open(-1, 0) < 0 && errno == EINVAL, "open(-1) EINVAL");
    errno = 0;
    ck(pidfd_open(999999, 0) < 0 && errno == ESRCH, "open(no such) ESRCH");
    errno = 0;
    ck(pidfd_open(getpid(), 0x1234) < 0 && errno == EINVAL,
       "open(bad flags) EINVAL");

    int self_fd = pidfd_open(getpid(), PIDFD_NONBLOCK);
    ck(self_fd >= 0, "open(self)");
    struct pollfd sp = { self_fd, POLLIN, 0 };
    ck(poll(&sp, 1, 0) == 0, "self pidfd not exited yet");
    ck(pidfd_send_signal(self_fd, 0, NULL, 0) == 0, "send_signal(0)");
    errno = 0;
    ck(pidfd_send_signal(self_fd, SIGKILL, NULL, 1) < 0 && errno == EINVAL,
       "send_signal bad flags EINVAL");
    errno = 0;
    ck(pidfd_send_signal(-1, SIGTERM, NULL, 0) < 0 && errno == EBADF,
       "send_signal bad fd EBADF");
    close(self_fd);

    pid_t kid = fork();
    if (kid == 0) {
        for (;;) pause();
        _exit(0);
    }
    ck(kid > 0, "fork");
    if (kid <= 0) goto done;

    int pfd = pidfd_open(kid, PIDFD_NONBLOCK);
    ck(pfd >= 0, "pidfd_open(child)");
    if (pfd >= 0) {
        struct pollfd p = { pfd, POLLIN, 0 };
        ck(poll(&p, 1, 0) == 0, "child pidfd not ready while alive");
        ck(pidfd_send_signal(pfd, SIGTERM, NULL, 0) == 0, "send SIGTERM via pidfd");
        int r = poll(&p, 1, 2000);
        ck(r == 1 && (p.revents & (POLLIN | POLLHUP)), "pidfd readable after exit");
        errno = 0;
        ck(pidfd_send_signal(pfd, SIGTERM, NULL, 0) < 0 && errno == ESRCH,
           "send_signal after exit ESRCH");
        close(pfd);
    }

    int st = 0;
    ck(waitpid(kid, &st, 0) == kid, "waitpid child");
    ck(WIFSIGNALED(st) && WTERMSIG(st) == SIGTERM, "child died from SIGTERM");

done:
    printf("PIDFDTEST: %s\n", fail ? "FAILED" : "PASSED");
    return fail ? 1 : 0;
}
