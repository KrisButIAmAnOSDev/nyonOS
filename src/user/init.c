#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <sys/wait.h>
#include <sys/ioctl.h>
#include <termios.h>

int main(void) {
    setenv("PATH", "/BIN", 1);
    setenv("TERM", "nyon", 1);
    setenv("HOME", "/root", 1);

    for (;;) {
        pid_t kid = fork();
        if (kid == 0) {
            char *argv[2] = { "/BIN/login", 0 };
            execve("/BIN/login", argv, 0);
            _exit(127);
        }
        if (kid < 0) {
            printf("init: fork failed\n");
            return 1;
        }
        int status = 0;
        waitpid(kid, &status, 0);
        while (waitpid(-1, &status, WNOHANG) > 0) { }
        printf("init: login exited, restarting\n");
        usleep(200000);
    }
    return 0;
}
