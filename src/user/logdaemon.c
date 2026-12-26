#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <signal.h>
#include <time.h>

static volatile sig_atomic_t stop;
static volatile sig_atomic_t hups;

static void on_term(int sig) {
    (void)sig;
    stop = 1;
}

static void on_hup(int sig) {
    (void)sig;
    hups++;
}

int main(void) {
    setvbuf(stdout, NULL, _IOLBF, 0);
    signal(SIGTERM, on_term);
    signal(SIGINT, on_term);
    signal(SIGHUP, on_hup);
    signal(SIGPIPE, SIG_IGN);

    printf("logdaemon starting pid=%d\n", (int)getpid());
    for (int i = 0; !stop; i++) {
        printf("logdaemon tick %d\n", i);
        if (hups) {
            printf("logdaemon got SIGHUP x%d\n", (int)hups);
            hups = 0;
        }
        fflush(stdout);
        struct timespec ts;
        ts.tv_sec = 1;
        ts.tv_nsec = 0;
        nanosleep(&ts, NULL);
    }
    printf("logdaemon exiting cleanly\n");
    return 0;
}
