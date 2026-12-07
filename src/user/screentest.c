#include <stdio.h>
#include <fcntl.h>
#include <unistd.h>
#include <string.h>
#include <errno.h>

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
    if (fd < 0) { printf("SCREEN: open failed %d\n", errno); return 1; }
    struct fb_screen_create c = { 320, 200, 0, 0, 0 };
    int r = do_ioctl(fd, FB_SCREEN_CREATE, &c);
    printf("SCREEN: create rc=%d id=%u phys=%llx size=%llu\n", r, c.id, c.phys, c.size);
    if (r) return 1;
    r = do_ioctl(fd, FB_SCREEN_SWITCH, &c.id);
    printf("SCREEN: switch rc=%d\n", r);
    volatile unsigned *buf = (volatile unsigned *)(unsigned long)c.phys;
    for (int i = 0; i < 320 * 200; i++) buf[i] = 0x00FF0000u;
    struct { unsigned id; struct fb_rect rect; } p = { c.id, { 0, 0, 320, 200 } };
    r = do_ioctl(fd, FB_SCREEN_PRESENT, &p);
    printf("SCREEN: present rc=%d\n", r);
    sleep(2);
    close(fd);
    return 0;
}
