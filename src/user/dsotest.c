#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/wait.h>

static long memfree_kb(void) {
    FILE *f = fopen("/proc/meminfo", "r");
    if (!f) return -1;
    char line[128];
    long val = -1;
    while (fgets(line, sizeof line, f))
        if (sscanf(line, "MemFree: %ld", &val) == 1) break;
    fclose(f);
    return val;
}

int main(void) {
    long before = memfree_kb();
    int fd = open("/usr/lib/libc.so", O_RDONLY);
    if (fd < 0) { printf("DSO: open failed\n"); return 1; }
    void *p = mmap(0, 4096, PROT_READ, MAP_PRIVATE, fd, 0);
    if (p == MAP_FAILED) { printf("DSO: mmap failed\n"); return 1; }
    volatile char c = *(volatile char *)p;
    (void)c;
    long after_first = memfree_kb();

    pid_t kid = fork();
    if (kid == 0) {
        int fd2 = open("/usr/lib/libc.so", O_RDONLY);
        void *q = mmap(0, 4096, PROT_READ, MAP_PRIVATE, fd2, 0);
        volatile char c2 = *(volatile char *)q;
        (void)c2;
        long after_child = memfree_kb();
        printf("DSO: child free=%ld (parent=%ld) same_page=%d\n",
               after_child, after_first, q == p);
        _exit(0);
    }
    int st = 0;
    waitpid(kid, &st, 0);
    long after_all = memfree_kb();
    printf("DSO: before=%ld after_first=%ld after_all=%ld first_cost=%ld total_cost=%ld\n",
           before, after_first, after_all, before - after_first, before - after_all);
    printf("DSO: %s\n", (before - after_all) < 64 ? "PASSED (shared)" : "FAILED (not shared)");
    munmap(p, 4096);
    close(fd);
    return 0;
}
