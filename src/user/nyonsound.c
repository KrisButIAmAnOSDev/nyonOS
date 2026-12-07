#define MA_NO_DEVICE_IO
#define MA_NO_THREADING
#include "ma_alloc.h"
#define MINIAUDIO_IMPLEMENTATION
#include "../../build/ports/miniaudio.h"
#include <fcntl.h>
#include <unistd.h>
#include <sys/mman.h>
#include <errno.h>

#define AUDIO_SETPARAMS 1
#define AUDIO_START     2
#define AUDIO_STOP      3
#define AUDIO_GETCAPS   4

struct audio_params { unsigned rate; unsigned short channels, format; };

static long do_ioctl(int fd, unsigned req, long arg) {
    long ret;
    __asm__ volatile("syscall" : "=a"(ret) : "a"(14L), "D"((long)fd), "S"((long)req), "d"(arg)
                     : "rcx", "r11", "memory");
    return ret;
}

#define BUFSZ 98304

int main(void) {
    const char *path = "/test/nyon.mp3";
    ma_decoder_config cfg = ma_decoder_config_init(ma_format_s16, 2, 44100);
    ma_decoder dec;
    ma_result rr = ma_decoder_init_file(path, &cfg, &dec);
    if (rr != MA_SUCCESS) {
        printf("NYONSOUND: decode failed rc=%d\n", (int)rr);
        return 1;
    }

    int fd = open("/DEV/PCM0", O_RDWR);
    if (fd < 0) { printf("NYONSOUND: PCM open failed\n"); return 1; }
    struct audio_params p = { 44100, 2, 16 };
    do_ioctl(fd, AUDIO_SETPARAMS, (long)&p);

    void *ring = mmap(0, BUFSZ, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (ring == MAP_FAILED) { printf("NYONSOUND: mmap failed\n"); return 1; }

    static short pcm[BUFSZ / 2];
    ma_uint64 frames = 0;
    ma_decoder_read_pcm_frames(&dec, pcm, BUFSZ / 4, &frames);
    printf("NYONSOUND: %llu frames, playing 10x\n", (unsigned long long)frames);

    for (int i = 0; i < 10; i++) {
        memcpy(ring, pcm, frames * 2 * 2);
        do_ioctl(fd, AUDIO_START, 0);
        usleep(650000);
        do_ioctl(fd, AUDIO_STOP, 0);
        usleep(150000);
    }

    munmap(ring, BUFSZ);
    close(fd);
    ma_decoder_uninit(&dec);
    printf("NYONSOUND: done\n");
    return 0;
}
