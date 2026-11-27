#define _GNU_SOURCE
#include <stdio.h>
#include <sys/mman.h>
#include <string.h>
#include <errno.h>

static long memfree_kb(void);

int main(void) {
    size_t len = 64u * 1024u * 1024u;
    long before = memfree_kb();
    void *p = mmap(0, len, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (p == MAP_FAILED) { printf("DEMAND: mmap failed errno=%d\n", errno); return 1; }
    long after_map = memfree_kb();

    memset(p, 0xAB, 4096);
    long after_one = memfree_kb();

    ((volatile char *)p)[len - 1] = 0x5A;
    long after_last = memfree_kb();

    printf("DEMAND: map=%p freed before=%ld after_map=%ld after_1page=%ld after_lastpage=%ld\n",
           p, before, after_map, after_one, after_last);
    printf("DEMAND: first=%x last=%x\n",
           (unsigned)((unsigned char *)p)[0], (unsigned)((volatile char *)p)[len-1]);

    munmap(p, len);
    printf("DEMAND: done\n");
    return 0;
}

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
