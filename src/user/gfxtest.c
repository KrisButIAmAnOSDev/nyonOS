#include <stdio.h>
#include <unistd.h>
#include <sys/ioctl.h>

int main(int argc, char **argv) {
    if (argc > 1 && argv[1][0] == 'k') {
        int r = ioctl(0, 0x4B3A, 1);
        printf("GFX: claim rc=%d\n", r);
        sleep(3);
        ioctl(0, 0x4B3A, 0);
        printf("GFX: released\n");
    } else {
        int r = ioctl(0, 0x4B3A, 2);
        printf("GFX: invalid rc=%d\n", r);
    }
    return 0;
}
