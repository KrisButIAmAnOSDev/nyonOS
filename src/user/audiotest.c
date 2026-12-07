#include <stdio.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>

struct audio_params { unsigned rate; unsigned short channels, format; };

static long do_ioctl(int fd, unsigned req, long arg) {
    long ret;
    __asm__ volatile("syscall" : "=a"(ret) : "a"(14L), "D"((long)fd), "S"((long)req), "d"(arg)
                     : "rcx", "r11", "memory");
    return ret;
}

int main(void) {
    int fd = open("/DEV/PCM0", O_RDWR);
    if (fd < 0) { printf("AUDIO: open failed errno=%d\n", errno); return 1; }
    printf("AUDIO: opened fd=%d\n", fd);

    unsigned caps = 0;
    int r = do_ioctl(fd, 5, (long)&caps);
    printf("AUDIO: GETCAPS rc=%d caps=%u errno=%d\n", r, caps, errno);

    struct audio_params p = { 44100, 2, 16 };
    r = do_ioctl(fd, 1, (long)&p);
    printf("AUDIO: SETPARAMS rc=%d errno=%d\n", r, errno);
    return 0;
}
