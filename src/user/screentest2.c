#include <stdio.h>
#include <fcntl.h>
#include <unistd.h>

#define FB_SCREEN_CREATE 0x4680
#define FB_SCREEN_PRESENT 0x4681
#define FB_SCREEN_SWITCH 0x4682

struct fb_screen_create { unsigned w, h; unsigned long long phys, size; unsigned id; };
struct fb_rect { unsigned x, y, w, h; };

static long do_ioctl(int fd, unsigned req, void *arg) {
    long ret;
    __asm__ volatile("syscall" : "=a"(ret) : "a"(14L), "D"((long)fd), "S"((long)req), "d"((long)arg)
                     : "rcx", "r11", "memory");
    return ret;
}

int main(void) {
    int fd = open("/DEV/FB0", O_RDWR);
    struct fb_screen_create c = { 320, 200, 0, 0, 0 };
    int r = do_ioctl(fd, FB_SCREEN_CREATE, &c);
    printf("S2: created id=%u phys=%llx rc=%d\n", c.id, c.phys, r);
    volatile unsigned *buf = (volatile unsigned *)(unsigned long)c.phys;
    unsigned color = 0x000000FFu;
    for (int t = 0; t < 12; t++) {
        for (int i = 0; i < 320 * 200; i++) buf[i] = color;
        struct { unsigned id; struct fb_rect rect; } p = { c.id, { 0, 0, 320, 200 } };
        do_ioctl(fd, FB_SCREEN_PRESENT, &p);
        color = (color == 0x000000FFu) ? 0x00FF0000u : 0x000000FFu;
        sleep(1);
    }
    close(fd);
    return 0;
}
