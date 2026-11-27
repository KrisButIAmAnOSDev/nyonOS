#include <stdio.h>
#include <pthread.h>
#include <stdint.h>

static __thread int tls_value = 0;
static __thread uint64_t tls_token = 0;

static void *worker(void *arg) {
    uint64_t id = (uint64_t)(uintptr_t)arg;
    tls_value = (int)id * 10;
    tls_token = 0xAABBCCDDEE000000ULL | id;
    for (volatile int i = 0; i < 10000; i++) { }
    int ok = (tls_value == (int)id * 10) &&
             (tls_token == (0xAABBCCDDEE000000ULL | id));
    printf("TLS2: thread%llu value=%d token=%llx ok=%d\n",
           (unsigned long long)id, tls_value,
           (unsigned long long)tls_token, ok);
    return (void *)(uintptr_t)(ok ? 1 : 0);
}

int main(void) {
    tls_value = 7;
    tls_token = 0x1234;
    pthread_t t[4];
    for (uint64_t i = 0; i < 4; i++) {
        if (pthread_create(&t[i], NULL, worker, (void *)(uintptr_t)(i + 1))) {
            printf("TLS2: create failed\n");
            return 1;
        }
    }
    int total = 1;
    for (int i = 0; i < 4; i++) {
        void *r = 0;
        pthread_join(t[i], &r);
        total += (int)(uintptr_t)r;
    }
    printf("TLS2: main value=%d token=%llx total=%d %s\n",
           tls_value, (unsigned long long)tls_token, total,
           (tls_value == 7 && tls_token == 0x1234 && total == 5) ? "PASSED" : "FAILED");
    return 0;
}
