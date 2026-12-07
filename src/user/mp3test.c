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
struct audio_status { volatile unsigned hw_ptr, appl_ptr; };

static long do_ioctl(int fd, unsigned req, long arg) {
    long ret;
    __asm__ volatile("syscall" : "=a"(ret) : "a"(14L), "D"((long)fd), "S"((long)req), "d"(arg)
                     : "rcx", "r11", "memory");
    return ret;
}

#define BUFSZ 16384

int main(int argc, char **argv) {
    if (argc < 2) { printf("usage: playfile FILE\n"); return 1; }

    ma_decoder_config cfg = ma_decoder_config_init(ma_format_s16, 2, 44100);
    ma_decoder dec;
    if (ma_decoder_init_file(argv[1], &cfg, &dec) != MA_SUCCESS) {
        printf("MP3: decode init failed for %s\n", argv[1]);
        return 1;
    }
    unsigned rate = dec.outputSampleRate;
    unsigned ch = dec.outputChannels;
    printf("MP3: %s rate=%u ch=%u\n", argv[1], rate, ch);

    int fd = open("/DEV/PCM0", O_RDWR);
    if (fd < 0) { printf("MP3: open PCM failed errno=%d\n", errno); return 1; }
    struct audio_params p = { 44100, 2, 16 };
    int r = do_ioctl(fd, AUDIO_SETPARAMS, (long)&p);
    if (r) { printf("MP3: setparams failed %d\n", r); return 1; }

    void *ring = mmap(0, BUFSZ, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (ring == MAP_FAILED) { printf("MP3: mmap failed errno=%d\n", errno); return 1; }

    ma_format fmt = dec.outputFormat;
    printf("MP3: format=%d\n", fmt);

    short pcm[BUFSZ / 2];
    ma_uint64 frames = 0;
    ma_decoder_read_pcm_frames(&dec, pcm, BUFSZ / 4, &frames);
    printf("MP3: read %llu frames\n", (unsigned long long)frames);

    memcpy(ring, pcm, frames * ch * 2);
    do_ioctl(fd, AUDIO_START, 0);
    printf("MP3: playing (ring mapped)\n");

    ma_decoder_uninit(&dec);
    munmap(ring, BUFSZ);
    close(fd);
    return 0;
}
