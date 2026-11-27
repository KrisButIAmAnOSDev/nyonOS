#include <stdio.h>
#include <string.h>
#include <signal.h>
#include <time.h>
#include <fcntl.h>
#include <sys/mman.h>
#include "utmp.h"

int main(void) {
    int fd = shm_open(UTMP_PATH, O_RDONLY, 0);
    if (fd < 0) { printf("who: no utmp\n"); return 1; }

    struct utmp_entry *u = mmap(0, UTMP_SIZE, PROT_READ, MAP_SHARED, fd, 0);
    if (u == MAP_FAILED) { printf("who: mmap failed\n"); return 1; }

    int shown = 0;
    for (int i = 0; i < UTMP_SLOTS; i++) {
        if (u[i].pid == 0) continue;
        if (kill(u[i].pid, 0) < 0) continue;
        char when[32];
        time_t t = (time_t)u[i].start;
        struct tm *tm = localtime(&t);
        if (tm) strftime(when, sizeof when, "%H:%M", tm);
        else snprintf(when, sizeof when, "?");
        printf("%-8s %-6s %-10s %s\n", u[i].name, u[i].tty, when, "still logged in");
        shown++;
    }
    munmap(u, UTMP_SIZE);
    close(fd);
    printf("who: %d user(s) logged in\n", shown);
    return 0;
}
