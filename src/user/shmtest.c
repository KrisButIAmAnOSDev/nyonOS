#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <fcntl.h>

#define SHM_SIZE 4096

int main(void) {
    int fd = shm_open("/nyon_shm", O_CREAT | O_RDWR, 0600);
    if (fd < 0) { printf("SHM: shm_open failed\n"); return 1; }
    if (ftruncate(fd, SHM_SIZE) != 0) { printf("SHM: ftruncate failed\n"); return 1; }

    volatile int *p = mmap(0, SHM_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (p == MAP_FAILED) { printf("SHM: mmap failed\n"); return 1; }
    p[0] = 1234;
    printf("SHM: parent wrote %d\n", p[0]);

    pid_t kid = fork();
    if (kid == 0) {
        int fd2 = shm_open("/nyon_shm", O_RDWR, 0);
        volatile int *q = mmap(0, SHM_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, fd2, 0);
        int val = q[0];
        printf("SHM: child read %d\n", val);
        q[0] = 5678;
        _exit(val == 1234 ? 0 : 1);
    }

    int st = 0;
    waitpid(kid, &st, 0);
    printf("SHM: child status=%d parent sees %d\n", st, p[0]);

    int ok = WIFEXITED(st) && WEXITSTATUS(st) == 0 && p[0] == 5678;
    printf("SHM: %s\n", ok ? "PASSED" : "FAILED");

    munmap((void *)p, SHM_SIZE);
    shm_unlink("/nyon_shm");
    return ok ? 0 : 1;
}
