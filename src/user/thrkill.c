#define _GNU_SOURCE 1
#define _DEFAULT_SOURCE 1
#define _POSIX_C_SOURCE 200809L

#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <unistd.h>

static volatile int tid_shared;
static volatile int ran;

static void *victim(void *arg) {
    (void)arg;
    tid_shared = (int)gettid();
    ran = 1;
    for (;;) sched_yield();
    return 0;
}

int main(void) {
    pthread_t th;
    ran = 0;
    if (pthread_create(&th, 0, victim, 0) != 0) {
        printf("THRKILL: create failed\n");
        return 1;
    }
    while (!ran) { }

    printf("THRKILL: tid=%d killing\n", tid_shared);
    kill(tid_shared, SIGKILL);
    printf("THRKILL: joining\n");
    void *ret = 0;
    int r = pthread_join(th, &ret);
    printf("THRKILL: join=%d %s\n", r, r == 0 ? "PASSED" : "FAILED");
    return 0;
}
