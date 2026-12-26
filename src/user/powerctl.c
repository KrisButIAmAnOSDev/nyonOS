#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include <errno.h>
#include <sys/reboot.h>

int main(int argc, char **argv) {
    const char *name = argc > 0 && argv[0] ? argv[0] : "poweroff";
    const char *base = strrchr(name, '/');
    base = base ? base + 1 : name;

    int cmd;
    const char *what;
    if (!strcmp(base, "reboot")) {
        cmd = RB_AUTOBOOT;
        what = "Rebooting";
    } else if (!strcmp(base, "halt")) {
        cmd = RB_HALT_SYSTEM;
        what = "Halting";
    } else {
        cmd = RB_POWER_OFF;
        what = "Powering off";
    }

    printf("%s...\n", what);
    fflush(stdout);
    sync();

    if (reboot(cmd) < 0) {
        fprintf(stderr, "%s: reboot failed: %s\n", base, strerror(errno));
        return 1;
    }
    return 0;
}
