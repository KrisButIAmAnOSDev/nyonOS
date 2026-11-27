#ifndef NYON_UTMP_H
#define NYON_UTMP_H

#include <stdint.h>

#define UTMP_NAME 32
#define UTMP_TTY  16
#define UTMP_SLOTS 32

struct utmp_entry {
    int32_t pid;
    uint32_t uid;
    int64_t start;
    char name[UTMP_NAME];
    char tty[UTMP_TTY];
};

#define UTMP_PATH "/nyon_utmp"
#define UTMP_SIZE ((size_t)(UTMP_SLOTS * sizeof(struct utmp_entry)))

#endif
