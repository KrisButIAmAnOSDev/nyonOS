#include "graphics/font/font.h"
#include "graphics/video/video.h"

static uint64_t video_phys;
static uint32_t video_width;
static uint32_t video_height;
static uint32_t video_pitch;
static uint8_t video_rs, video_rsh, video_gs, video_gsh, video_bs, video_bsh, video_as, video_ash;

void video_setup(uint64_t phys, uint32_t width, uint32_t height, uint32_t pitch,
                  uint8_t rs, uint8_t rsh, uint8_t gs, uint8_t gsh,
                  uint8_t bs, uint8_t bsh, uint8_t as, uint8_t ash) {
    video_phys = phys;
    video_width = width;
    video_height = height;
    video_pitch = pitch;
    video_rs = rs; video_rsh = rsh;
    video_gs = gs; video_gsh = gsh;
    video_bs = bs; video_bsh = bsh;
    video_as = as; video_ash = ash;
}

bool video_query(struct sys_fb *out) {
    if (!out || !video_phys) return false;
    out->phys = video_phys;
    out->width = video_width;
    out->height = video_height;
    out->pitch = video_pitch;
    out->red_size = video_rs;
    out->red_shift = video_rsh;
    out->green_size = video_gs;
    out->green_shift = video_gsh;
    out->blue_size = video_bs;
    out->blue_shift = video_bsh;
    out->reserved_size = video_as;
    out->reserved_shift = video_ash;
    return true;
}

static inline void fb_flush(volatile uint32_t *addr) {
    __asm__ volatile("clflush %0" : : "m"(*(volatile char *)addr) : "memory");
}

void draw_char(volatile uint32_t *fb, uint8_t c, uint32_t x, uint32_t y, uint32_t fg, uint32_t bg, uint32_t width, uint32_t stride, uint32_t height) {
    const uint8_t *font = font_8x16[c];
    for (int row = 0; row < 16; row++) {
        if (y + row >= height || x >= width) break;
        uint8_t bits = font[row];
        uint32_t last = x;
        for (int col = 0; col < 8; col++) {
            if (x + col >= width) break;
            fb[(y + row) * stride + (x + col)] = (bits & (0x80 >> col)) ? fg : bg;
            last = x + col;
        }
        fb_flush(&fb[(y + row) * stride + x]);
        fb_flush(&fb[(y + row) * stride + last]);
    }
}
