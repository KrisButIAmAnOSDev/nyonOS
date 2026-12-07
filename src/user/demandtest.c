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

    memset(p, 0xAB, 4096 * 8);
    long after_touch = memfree_kb();

    int pr = posix_madvise(p, 4096 * 8, POSIX_MADV_DONTNEED);
    printf("DEMAND: posix_madvise=%d errno=%d\n", pr, errno);
    long after_dontneed = memfree_kb();

    unsigned first = (unsigned)((volatile unsigned char *)p)[0];
    printf("DEMAND: map=%p before=%ld after_map=%ld after_touch=%ld after_dontneed=%ld\n",
           p, before, after_map, after_touch, after_dontneed);
    printf("DEMAND: first_after_dontneed=%x %s\n", first,
           first == 0 ? "PASSED" : "FAILED");

    munmap(p, len);
    printf("DEMAND: done\n");
    return first == 0 ? 0 : 1;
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
