#ifndef KPRINTF_H
#define KPRINTF_H

#include <stdint.h>
#include <stddef.h>
#include <stdarg.h>
#include <stdbool.h>

#define PRINT_SERIAL 0
#define PRINT_SCREEN 1
#define PRINT_BOTH   2
#define PRINT_NONE   3

#define COLOR_BLACK   0x000000
#define COLOR_WHITE   0xFFFFFF

void kprintchar(char c, uint32_t attr);
bool kprintf_busy(void);
void kprintf_output_force(void);
bool kprintf_output_trylock(void);
void kprintf_output_lock(void);
void kprintf_output_unlock(void);
void kprintf(uint32_t attr, const char *fmt, ...);
void kvprintf(uint32_t attr, const char *fmt, va_list args);
int vsnprintf(char *buf, size_t size, const char *fmt, va_list args);
int snprintf(char *buf, size_t size, const char *fmt, ...);

void kprintf_attach(volatile uint32_t *fb, uint32_t width, uint32_t height, uint32_t stride);
void kprintf_enable_backbuffer(void);
void kprintf_flush(void);
void kprintf_flush_locked(void);
bool gfx_claim(uint32_t pid);
void gfx_release(uint32_t pid);
bool gfx_active(void);
void gfx_get_mode(uint32_t *mode);
uint32_t gfx_owner_pid(void);

#define FB_SCREEN_CREATE 0x4680
#define FB_SCREEN_DESTROY 0x4683
#define FB_SCREEN_PRESENT 0x4681
#define FB_SCREEN_SWITCH 0x4682

struct fb_rect { uint32_t x, y, w, h; };
struct fb_screen_create { uint32_t w, h; uint64_t phys; uint64_t size; uint32_t id; };

int screen_create(uint32_t pid, uint32_t w, uint32_t h, struct fb_screen_create *out);
int screen_present(uint32_t pid, uint32_t id, struct fb_rect *rect);
void screen_release(uint32_t pid);
int screen_release_id(uint32_t pid, uint32_t id);
int screen_switch(uint32_t pid, uint32_t id);
int screen_switch_global(uint32_t id);
uint32_t screen_active_id(void);
void kprintf_home(uint32_t x, uint32_t y);
void kprintf_clear(void);
void kprintf_reset_colors(void);

#endif
