#include "kernel/lib/string.h"
#include "kprintf.h"
#include <stdbool.h>
#include "drivers/serial/serial.h"
#include "graphics/video/video.h"
#include "kernel/sync/preempt.h"
#include "kernel/mm/pmm/pmm.h"
#include "kernel/mm/vmm/vmm.h"
#include "kernel/mm/vmm/vmspace.h"
#include "kernel/multitask/task.h"

#define GLYPH_W 8
#define GLYPH_H 16

static volatile uint32_t *fb;
static volatile uint32_t *front_fb;
static volatile uint32_t *back_fb;
static paddr_t back_phys;
static size_t back_pages;
static bool back_enabled;
static bool back_wanted;
static bool dirty_rows[128];
static uint32_t gfx_owner;
static bool gfx_mode;

#define MAX_SCREENS 4
struct screen_slot {
    bool used;
    uint32_t owner;
    paddr_t phys;
    size_t pages;
    vaddr_t vaddr;
    uint32_t w, h;
    bool front;
};
static struct screen_slot screens[MAX_SCREENS];
static uint32_t active_screen;
static uint32_t fb_w, fb_h, fb_stride, cur_x, cur_y, home_x;
static uint32_t cur_fg = COLOR_WHITE;
static uint32_t cur_bg = COLOR_BLACK;
static bool cur_reverse;
static int ansi_state;
static char ansi_params[16];
static size_t ansi_n;
static uint32_t term_cols;
static uint32_t term_rows;
static uint32_t cur_col, cur_row;
static uint32_t home_col;
static uint32_t scroll_top;
static uint32_t scroll_bot = UINT32_MAX;
static uint32_t saved_col, saved_row;
static uint8_t last_print;

void kprintf_attach(volatile uint32_t *framebuffer, uint32_t width, uint32_t height,
                    uint32_t stride) {
    fb = framebuffer;
    front_fb = framebuffer;
    back_fb = NULL;
    back_enabled = false;
    back_wanted = false;
    back_phys = 0;
    back_pages = 0;
    gfx_owner = 0;
    gfx_mode = false;
    memset(screens, 0, sizeof screens);
    active_screen = 0;
    memset(dirty_rows, 0, sizeof dirty_rows);
    fb_w = width;
    fb_h = height;
    fb_stride = stride ? stride : width;
    term_cols = width / GLYPH_W;
    if (term_cols > 256) term_cols = 256;
    term_rows = height / GLYPH_H;
    if (term_rows > 128) term_rows = 128;
    home_col = 0;
    cur_col = 0;
    cur_row = 0;
    scroll_top = 0;
    scroll_bot = UINT32_MAX;
    cur_reverse = false;
    last_print = ' ';
    kprintf_home(0, 0);
}

static void fb_copy(volatile uint32_t *dst, const volatile uint32_t *src, size_t bytes);

#define DISPI_INDEX_PORT 0x01CE
#define DISPI_DATA_PORT 0x01CF
#define DISPI_ID 0
#define DISPI_XRES 1
#define DISPI_YRES 2
#define DISPI_BPP 3
#define DISPI_VIRT_WIDTH 6
#define DISPI_VIRT_HEIGHT 7
#define DISPI_X_OFFSET 8
#define DISPI_Y_OFFSET 9

static volatile uint32_t *vram_frames[2];
static uint32_t shown_frame;
static bool flip_enabled;

static inline void dispi_outw(uint16_t port, uint16_t val) {
    __asm__ volatile("outw %0, %1" : : "a"(val), "Nd"(port));
}

static inline uint16_t dispi_inw(uint16_t port) {
    uint16_t val;
    __asm__ volatile("inw %1, %0" : "=a"(val) : "Nd"(port));
    return val;
}

static uint16_t dispi_read(uint16_t idx) {
    dispi_outw(DISPI_INDEX_PORT, idx);
    return dispi_inw(DISPI_DATA_PORT);
}

static void dispi_write(uint16_t idx, uint16_t val) {
    dispi_outw(DISPI_INDEX_PORT, idx);
    dispi_outw(DISPI_DATA_PORT, val);
}

static bool dispi_try_flip(size_t bytes) {
    uint16_t id = dispi_read(DISPI_ID);
    if (id < 0xB0C0 || id > 0xB0C5) return false;
    if (dispi_read(DISPI_XRES) != fb_w || dispi_read(DISPI_YRES) != fb_h ||
        dispi_read(DISPI_BPP) != 32)
        return false;
    if (dispi_read(DISPI_VIRT_WIDTH) != fb_stride) {
        dispi_write(DISPI_VIRT_WIDTH, (uint16_t)fb_stride);
        if (dispi_read(DISPI_VIRT_WIDTH) != fb_stride) return false;
    }
    if (dispi_read(DISPI_VIRT_HEIGHT) < fb_h * 2) {
        dispi_write(DISPI_VIRT_HEIGHT, (uint16_t)(fb_h * 2));
        if (dispi_read(DISPI_VIRT_HEIGHT) < fb_h * 2) return false;
    }
    vram_frames[0] = front_fb;
    vram_frames[1] = front_fb + (size_t)fb_stride * fb_h;
    {
        paddr_t fb_phys = (paddr_t)((uint64_t)front_fb - vmm_hhdm_offset);
        paddr_t f1_phys = fb_phys + bytes;
        paddr_t f1_base = f1_phys & ~(paddr_t)(PAGE_SIZE - 1);
        vaddr_t f1_va = vmm_hhdm_offset + f1_base;
        size_t f1_pages = (bytes + PAGE_SIZE - 1) / PAGE_SIZE + 2;
        if (!(vmm_query(f1_va) & PAGE_PRESENT)) {
            if (!vmm_map(f1_va, f1_base, f1_pages, VMM_DEFAULT_FLAGS)) return false;
        }
    }
    fb_copy(vram_frames[1], vram_frames[0], bytes);
    shown_frame = 0;
    flip_enabled = true;
    back_enabled = true;
    back_fb = vram_frames[1];
    fb = back_fb;
    kprintf(PRINT_SERIAL, "KPRINTF: flip buffer id=%x virt=%ux%u\n", id,
            dispi_read(DISPI_VIRT_WIDTH), dispi_read(DISPI_VIRT_HEIGHT));
    return true;
}

void kprintf_enable_backbuffer(void) {
    if (back_enabled || !front_fb || !fb_stride || !fb_h) return;
    size_t bytes = (size_t)fb_stride * fb_h * 4;
    if (!dispi_try_flip(bytes)) {
        back_wanted = true;
        return;
    }
    for (uint32_t r = 0; r < term_rows; r++) dirty_rows[r] = true;
    kprintf_flush();
}

static void fb_copy(volatile uint32_t *dst, const volatile uint32_t *src, size_t bytes) {
    volatile uint64_t *d = (volatile uint64_t *)dst;
    const volatile uint64_t *s = (const volatile uint64_t *)src;
    size_t words = bytes / sizeof(uint64_t);
    for (size_t i = 0; i < words; i++) d[i] = s[i];
    size_t off = words * sizeof(uint64_t);
    if (bytes - off >= sizeof(uint32_t)) {
        ((volatile uint32_t *)dst)[off / sizeof(uint32_t)] =
            ((const volatile uint32_t *)src)[off / sizeof(uint32_t)];
        off += sizeof(uint32_t);
    }
    volatile uint8_t *db = (volatile uint8_t *)(dst);
    const volatile uint8_t *sb = (const volatile uint8_t *)(src);
    for (size_t i = off; i < bytes; i++) db[i] = sb[i];
}

void kprintf_flush_locked(void) {
    if (!back_enabled || gfx_mode) return;
    uint32_t first = UINT32_MAX;
    uint32_t last = 0;
    for (uint32_t r = 0; r < term_rows; r++) {
        if (!dirty_rows[r]) continue;
        if (r < first) first = r;
        last = r;
    }
    if (first == UINT32_MAX) return;
    uint32_t row_pixels = GLYPH_H * fb_stride;
    uint32_t off = first * row_pixels;
    uint32_t bytes = (last - first + 1) * row_pixels * 4;
    if (flip_enabled) {
        uint32_t show = shown_frame ^ 1;
        dispi_write(DISPI_X_OFFSET, 0);
        dispi_write(DISPI_Y_OFFSET, (uint16_t)(show * fb_h));
        shown_frame = show;
        volatile uint32_t *shownp = vram_frames[show];
        volatile uint32_t *hiddenp = vram_frames[show ^ 1];
        fb_copy(&hiddenp[off], &shownp[off], bytes);
        fb = hiddenp;
        back_fb = hiddenp;
        front_fb = shownp;
    } else {
        fb_copy(&front_fb[off], &back_fb[off], bytes);
    }
    for (uint32_t r = first; r <= last; r++) dirty_rows[r] = false;
}

void kprintf_flush(void) {
    if (!back_enabled || gfx_mode) return;
    if (!kprintf_output_trylock()) return;
    kprintf_flush_locked();
    kprintf_output_unlock();
}

bool gfx_claim(uint32_t pid) {
    if (!pid) return false;
    if (gfx_owner && gfx_owner != pid) return false;
    if (!gfx_owner) {
        kprintf_flush();
        if (flip_enabled && shown_frame == 1) {
            fb_copy(vram_frames[0], vram_frames[1], (size_t)fb_stride * fb_h * 4);
            dispi_write(DISPI_X_OFFSET, 0);
            dispi_write(DISPI_Y_OFFSET, 0);
            shown_frame = 0;
            fb = vram_frames[1];
            back_fb = fb;
            front_fb = vram_frames[0];
        }
        gfx_owner = pid;
        gfx_mode = true;
        kprintf(PRINT_SERIAL, "gfx ON pid=%u\n", pid);
    }
    return true;
}

void gfx_release(uint32_t pid) {
    if (gfx_owner != pid) return;
    kprintf(PRINT_SERIAL, "gfx OFF pid=%u\n", pid);
    gfx_owner = 0;
    gfx_mode = false;
    if (back_enabled && front_fb && back_fb)
        fb_copy(front_fb, back_fb, (size_t)fb_stride * fb_h * 4);
}

bool gfx_active(void) { return gfx_mode; }
uint32_t gfx_owner_pid(void) { return gfx_owner; }
void gfx_get_mode(uint32_t *mode) { if (mode) *mode = gfx_mode ? 1 : 0; }

int screen_release_id(uint32_t pid, uint32_t id);

int screen_create(uint32_t pid, uint32_t w, uint32_t h, struct fb_screen_create *out) {
    struct task *t = task_find_pid(pid);
    if (!t || !t->vs || !w || !h || !out) return -1;
    for (int i = 1; i < MAX_SCREENS; i++) {
        if (screens[i].used && screens[i].owner == pid)
            screen_release_id(pid, (uint32_t)i);
    }
    int slot = -1;
    for (int i = 1; i < MAX_SCREENS; i++) if (!screens[i].used) { slot = i; break; }
    if (slot < 0) return -1;

    size_t bytes = (size_t)w * h * 4;
    size_t pages = (bytes + PAGE_SIZE - 1) / PAGE_SIZE;
    paddr_t phys = 0;
    if (!pmm_alloc(&phys, pages)) return -1;

    screens[slot].used = true;
    screens[slot].owner = pid;
    screens[slot].phys = phys;
    screens[slot].pages = pages;
    screens[slot].w = w;
    screens[slot].h = h;
    screens[slot].front = false;

    vaddr_t base = 0;
    if (!vm_find_free(t->vs, 0x10000000, 0x40000000, pages * PAGE_SIZE, &base) ||
        vm_region_add(t->vs, base, base + pages * PAGE_SIZE, VM_PROT_READ | VM_PROT_WRITE,
                      VM_BACKING_PHYS) != 0 ||
        !vm_map_phys(t->vs, base, phys, pages, VM_PROT_READ | VM_PROT_WRITE)) {
        pmm_free(phys, pages);
        memset(&screens[slot], 0, sizeof screens[slot]);
        return -1;
    }
    screens[slot].vaddr = base;

    out->w = w; out->h = h;
    out->phys = base; out->size = bytes; out->id = (uint32_t)slot;

    if (!gfx_owner) {
        kprintf_flush();
        return screen_switch_global((uint32_t)slot);
    }
    return 0;
}

int screen_release_id(uint32_t pid, uint32_t id) {
    if (id == 0 || id >= MAX_SCREENS) return -1;
    struct screen_slot *s = &screens[id];
    if (!s->used || s->owner != pid) return -1;
    bool was_active = (active_screen == id);
    struct task *t = task_find_pid(pid);
    if (t && t->vs && s->vaddr) {
        vm_free_range(t->vs, s->vaddr, s->vaddr + s->pages * PAGE_SIZE);
        vm_region_remove(t->vs, s->vaddr, s->vaddr + s->pages * PAGE_SIZE);
    }
    if (s->phys) pmm_free(s->phys, s->pages);
    memset(s, 0, sizeof *s);
    if (was_active) {
        active_screen = 0;
        gfx_mode = false;
        gfx_owner = 0;
        if (back_enabled && front_fb && back_fb)
            fb_copy(front_fb, back_fb, (size_t)fb_stride * fb_h * 4);
        kprintf(PRINT_SERIAL, "screen: console (released)\n");
    }
    return 0;
}

int screen_present(uint32_t pid, uint32_t id, struct fb_rect *rect) {
    if (id == 0 || id >= MAX_SCREENS) return -1;
    struct screen_slot *s = &screens[id];
    if (!s->used || s->owner != pid) return -1;
    if (!s->front || !front_fb) return 0;
    uint32_t x = rect->x, y = rect->y, w = rect->w, h = rect->h;
    if (x >= s->w || y >= s->h) return -1;
    if (w > s->w - x) w = s->w - x;
    if (h > s->h - y) h = s->h - y;
    uint32_t *src = (uint32_t *)(vmm_hhdm_offset + s->phys);
    for (uint32_t row = 0; row < h; row++) {
        uint32_t dy = y + row;
        if (dy >= fb_h) break;
        uint32_t dx = x;
        uint32_t n = w;
        if (dx >= fb_w) break;
        if (n > fb_w - dx) n = fb_w - dx;
        fb_copy(&front_fb[dy * fb_stride + dx], &src[row * s->w + x], n * 4);
    }
    return 0;
}

void screen_release(uint32_t pid) {
    for (int i = 1; i < MAX_SCREENS; i++) {
        if (screens[i].used && screens[i].owner == pid)
            screen_release_id(pid, (uint32_t)i);
    }
    if (gfx_owner == pid && active_screen == 0) {
        gfx_owner = 0;
        gfx_mode = false;
        kprintf(PRINT_SERIAL, "gfx OFF pid=%u\n", pid);
        for (int i = 1; i < MAX_SCREENS; i++) {
            if (screens[i].used && screens[i].front) {
                gfx_owner = screens[i].owner;
                gfx_mode = true;
                break;
            }
        }
        if (!gfx_owner && back_enabled && front_fb && back_fb)
            fb_copy(front_fb, back_fb, (size_t)fb_stride * fb_h * 4);
    }
}

int screen_switch_global(uint32_t id) {
    if (id >= MAX_SCREENS) return -1;
    if (id != 0 && !screens[id].used) return -1;
    if (active_screen == id) return 0;

    for (int i = 1; i < MAX_SCREENS; i++) screens[i].front = false;
    active_screen = id;
    if (id == 0) {
        gfx_mode = false;
        gfx_owner = 0;
        if (back_enabled && front_fb && back_fb)
            fb_copy(front_fb, back_fb, (size_t)fb_stride * fb_h * 4);
        kprintf(PRINT_SERIAL, "screen: console\n");
    } else {
        screens[id].front = true;
        gfx_mode = true;
        gfx_owner = screens[id].owner;
        kprintf(PRINT_SERIAL, "screen: %u pid=%u\n", id, screens[id].owner);
    }
    return 0;
}

uint32_t screen_active_id(void) { return active_screen; }

int screen_switch(uint32_t pid, uint32_t id) {
    if (id == 0 || id >= MAX_SCREENS) return -1;
    struct screen_slot *s = &screens[id];
    if (!s->used || s->owner != pid) return -1;
    return screen_switch_global(id);
}

void kprintf_home(uint32_t x, uint32_t y) {
    home_x = x;
    cur_x = x;
    cur_y = y;
}

void kprintf_reset_colors(void) {
    cur_fg = COLOR_WHITE;
    cur_bg = COLOR_BLACK;
    cur_reverse = false;
    ansi_state = 0;
}

void kprintf_clear(void) {
    kprintf_reset_colors();
    if (!fb) return;
    for (uint32_t y = 0; y < fb_h; y++) {
        for (uint32_t x = 0; x < fb_w; x++) {
            fb[y * fb_stride + x] = 0x000000;
        }
    }
    for (uint32_t r = 0; r < term_rows; r++) dirty_rows[r] = true;
}

static uint32_t ansi_color(uint32_t idx) {
    static const uint32_t normal[8] = {
        0x000000, 0xAA0000, 0x00AA00, 0xAA5500,
        0x0000AA, 0xAA00AA, 0x00AAAA, 0xAAAAAA
    };
    static const uint32_t bright[8] = {
        0x555555, 0xFF5555, 0x55FF55, 0xFFFF55,
        0x5555FF, 0xFF55FF, 0x55FFFF, 0xFFFFFF
    };
    if (idx < 8) return normal[idx];
    if (idx < 16) return bright[idx - 8];
    if (idx < 232) {
        uint32_t i = idx - 16;
        uint32_t lvl[6] = { 0, 95, 135, 175, 215, 255 };
        uint32_t r = lvl[(i / 36) % 6];
        uint32_t g = lvl[(i / 6) % 6];
        uint32_t b = lvl[i % 6];
        return (r << 16) | (g << 8) | b;
    }
    if (idx < 256) {
        uint32_t v = 8 + (idx - 232) * 10;
        return (v << 16) | (v << 8) | v;
    }
    return COLOR_WHITE;
}

static size_t ansi_ints(int *v, size_t max) {
    size_t n = 0;
    long cur = -1;
    for (size_t i = 0; i < ansi_n; i++) {
        char c = ansi_params[i];
        if (c >= '0' && c <= '9') {
            if (cur < 0) cur = 0;
            cur = cur * 10 + (c - '0');
        } else if (c == ';') {
            if (n < max) v[n++] = (int)cur;
            cur = -1;
        }
    }
    if (cur >= 0 && n < max) v[n++] = (int)cur;
    return n;
}

static void backbuffer_ensure(void) {
    if (back_enabled || !back_wanted) return;
    back_wanted = false;
    size_t bytes = (size_t)fb_stride * fb_h * 4;
    back_pages = (bytes + PAGE_SIZE - 1) / PAGE_SIZE;
    if (!pmm_alloc(&back_phys, back_pages)) return;
    back_fb = (volatile uint32_t *)(vmm_hhdm_offset + back_phys);
    fb_copy(back_fb, front_fb, bytes);
    fb = back_fb;
    back_enabled = true;
    {
        char msg[64];
        int n = snprintf(msg, sizeof msg, "KPRINTF: back buffer at %x (%zu pages)\n",
                         (uint32_t)back_phys, back_pages);
        for (int i = 0; i < n; i++) serial_putchar(msg[i]);
    }
    for (uint32_t r = 0; r < term_rows; r++) dirty_rows[r] = true;
}

static void draw_cell(uint32_t col, uint32_t row, uint8_t c,
                      uint32_t fg, uint32_t bg) {
    if (col >= term_cols || row >= term_rows) return;
    backbuffer_ensure();
    draw_char(fb, c, col * GLYPH_W, row * GLYPH_H, fg, bg, fb_w, fb_stride, fb_h);
    if (row < 128) dirty_rows[row] = true;
}

static void vt_scroll_region(void) {
    if (term_rows == 0) return;
    uint32_t top = scroll_top;
    uint32_t bot = (scroll_bot == UINT32_MAX) ? (term_rows - 1) : scroll_bot;
    if (top >= bot) return;
    uint32_t count = bot - top;
    if (count) {
        memmove((void *)&fb[(top * GLYPH_H) * fb_stride],
                (const void *)&fb[((top + 1) * GLYPH_H) * fb_stride],
                count * GLYPH_H * fb_stride * sizeof(fb[0]));
        for (uint32_t row = top; row < bot; row++) if (row < 128) dirty_rows[row] = true;
    }
    for (uint32_t col = 0; col < term_cols; col++)
        draw_cell(col, bot, ' ', cur_fg, cur_bg);
    if (cur_row > bot) cur_row = bot;
}

static void vt_newline(void) {
    cur_col = home_col;
    uint32_t bot = (scroll_bot == UINT32_MAX) ? (term_rows - 1) : scroll_bot;
    if (cur_row < bot) cur_row++;
    else vt_scroll_region();
}

static void vt_clear_screen(uint32_t mode) {
    if (mode == 2) {
        for (uint32_t row = 0; row < term_rows; row++)
            for (uint32_t col = 0; col < term_cols; col++)
                draw_cell(col, row, ' ', cur_fg, cur_bg);
        cur_col = home_col;
        cur_row = 0;
        return;
    }
    if (mode == 1) {
        for (uint32_t row = 0; row <= cur_row; row++) {
            uint32_t e = (row == cur_row) ? cur_col : term_cols;
            if (e > term_cols) e = term_cols;
            for (uint32_t col = 0; col < e; col++)
                draw_cell(col, row, ' ', cur_fg, cur_bg);
        }
        return;
    }
    for (uint32_t col = cur_col; col < term_cols; col++)
        draw_cell(col, cur_row, ' ', cur_fg, cur_bg);
    for (uint32_t row = cur_row + 1; row < term_rows; row++)
        for (uint32_t col = 0; col < term_cols; col++)
            draw_cell(col, row, ' ', cur_fg, cur_bg);
}

static void vt_erase_line(uint32_t mode) {
    if (mode == 1) {
        for (uint32_t col = 0; col <= cur_col && col < term_cols; col++)
            draw_cell(col, cur_row, ' ', cur_fg, cur_bg);
        return;
    }
    if (mode == 2) {
        for (uint32_t col = 0; col < term_cols; col++)
            draw_cell(col, cur_row, ' ', cur_fg, cur_bg);
        return;
    }
    for (uint32_t col = cur_col; col < term_cols; col++)
        draw_cell(col, cur_row, ' ', cur_fg, cur_bg);
}

static void ansi_run(char final) {
    int v[8];
    size_t n = ansi_ints(v, 8);
    int p0 = n > 0 ? v[0] : -1;
    uint32_t fg = cur_reverse ? cur_bg : cur_fg;
    uint32_t bg = cur_reverse ? cur_fg : cur_bg;

    if (final == 'm') {
        if (n == 0) { cur_fg = COLOR_WHITE; cur_bg = COLOR_BLACK; cur_reverse = false; return; }
        for (size_t i = 0; i < n; i++) {
            int p = v[i];
            if (p == 0) { cur_fg = COLOR_WHITE; cur_bg = COLOR_BLACK; cur_reverse = false; }
            else if (p == 1 || p == 22) { }
            else if (p == 7) cur_reverse = true;
            else if (p == 27) cur_reverse = false;
            else if (p == 39) cur_fg = COLOR_WHITE;
            else if (p == 49) cur_bg = COLOR_BLACK;
            else if (p >= 30 && p <= 37) cur_fg = ansi_color((uint32_t)(p - 30));
            else if (p >= 90 && p <= 97) cur_fg = ansi_color((uint32_t)(p - 82));
            else if (p >= 40 && p <= 47) cur_bg = ansi_color((uint32_t)(p - 40));
            else if (p >= 100 && p <= 107) cur_bg = ansi_color((uint32_t)(p - 92));
            else if (p == 38 && i + 2 < n && v[i + 1] == 5) { cur_fg = ansi_color((uint32_t)v[i + 2]); i += 2; }
            else if (p == 48 && i + 2 < n && v[i + 1] == 5) { cur_bg = ansi_color((uint32_t)v[i + 2]); i += 2; }
        }
        return;
    }
    if (final == 'J') { vt_clear_screen(p0 < 0 ? 0 : (uint32_t)p0); return; }
    if (final == 'K') { vt_erase_line(p0 < 0 ? 0 : (uint32_t)p0); return; }
    if (final == 'A') {
        uint32_t step = (p0 > 1 ? (uint32_t)p0 : 1);
        cur_row = (cur_row >= step) ? cur_row - step : 0;
        return;
    }
    if (final == 'B') {
        uint32_t step = (p0 > 1 ? (uint32_t)p0 : 1);
        cur_row += step;
        if (cur_row >= term_rows) cur_row = term_rows - 1;
        return;
    }
    if (final == 'C') {
        uint32_t step = (p0 > 1 ? (uint32_t)p0 : 1);
        cur_col += step;
        if (cur_col >= term_cols) cur_col = term_cols - 1;
        return;
    }
    if (final == 'D') {
        uint32_t step = (p0 > 1 ? (uint32_t)p0 : 1);
        cur_col = (cur_col >= step) ? cur_col - step : 0;
        return;
    }
    if (final == 'E') {
        uint32_t step = (p0 > 1 ? (uint32_t)p0 : 1);
        cur_row += step;
        if (cur_row >= term_rows) cur_row = term_rows - 1;
        cur_col = home_col;
        return;
    }
    if (final == 'F') {
        uint32_t step = (p0 > 1 ? (uint32_t)p0 : 1);
        cur_row = (cur_row >= step) ? cur_row - step : 0;
        cur_col = home_col;
        return;
    }
    if (final == 'G') {
        uint32_t c = (p0 > 0) ? (uint32_t)(p0 - 1) : 0;
        cur_col = (c < term_cols) ? c : term_cols - 1;
        return;
    }
    if (final == 'd') {
        uint32_t r = (p0 > 0) ? (uint32_t)(p0 - 1) : 0;
        cur_row = (r < term_rows) ? r : term_rows - 1;
        cur_col = home_col;
        return;
    }
    if (final == 'H' || final == 'f') {
        uint32_t r = (n > 0 && v[0] > 0) ? (uint32_t)(v[0] - 1) : 0;
        uint32_t c = (n > 1 && v[1] > 0) ? (uint32_t)(v[1] - 1) : 0;
        cur_row = (r < term_rows) ? r : term_rows - 1;
        cur_col = (c < term_cols) ? c : term_cols - 1;
        return;
    }
    if (final == 'r') {
        scroll_top = (n > 0 && v[0] > 0) ? (uint32_t)(v[0] - 1) : 0;
        scroll_bot = (n > 1 && v[1] > 0) ? (uint32_t)(v[1] - 1) : (term_rows - 1);
        if (scroll_top >= term_rows) scroll_top = term_rows - 1;
        if (scroll_bot >= term_rows) scroll_bot = term_rows - 1;
        return;
    }
    if (final == 's') { saved_col = cur_col; saved_row = cur_row; return; }
    if (final == 'u') { cur_col = saved_col; cur_row = saved_row; return; }
    if (final == 'b') {
        uint32_t rep = (p0 > 0) ? (uint32_t)p0 : 1;
        for (uint32_t i = 0; i < rep; i++) {
            if (cur_col >= term_cols) vt_newline();
            draw_cell(cur_col++, cur_row, last_print, fg, bg);
        }
        return;
    }
    if (final == 'l' || final == 'h') {
        if (v[0] == 1049) {
            vt_clear_screen(2);
            scroll_top = 0;
            scroll_bot = term_rows - 1;
        }
        return;
    }
}

static void screen_char(char c) {
    if (!fb || term_cols == 0 || term_rows == 0) return;

    if (ansi_state == 2) {
        if (c >= 0x40 && c <= 0x7e) {
            ansi_state = 0;
            ansi_params[ansi_n] = 0;
            ansi_run(c);
        } else if ((c >= '0' && c <= '9') || c == ';' || c == '?') {
            if (ansi_n < sizeof ansi_params - 1) ansi_params[ansi_n++] = c;
        } else {
            ansi_state = 0;
        }
        return;
    }
    if (ansi_state == 3) {
        ansi_state = 0;
        return;
    }
    if (ansi_state == 1) {
        if (c == '[') { ansi_state = 2; ansi_n = 0; }
        else if (c == '(' || c == ')' || c == '#') ansi_state = 3;
        else ansi_state = 0;
        return;
    }
    if (c == 27) { ansi_state = 1; return; }

    if (c == '\n') { vt_newline(); return; }
    if (c == '\r') { cur_col = home_col; return; }
    if (c == '\t') {
        cur_col = ((cur_col - home_col) / 8 + 1) * 8 + home_col;
        if (cur_col >= term_cols) { cur_col = home_col; vt_newline(); }
        return;
    }
    if (c == '\b') {
        if (cur_col > home_col) cur_col--;
        return;
    }
    if (c < 32 || c > 126) return;

    uint32_t fg = cur_reverse ? cur_bg : cur_fg;
    uint32_t bg = cur_reverse ? cur_fg : cur_bg;
    draw_cell(cur_col, cur_row, (uint8_t)c, fg, bg);
    last_print = (uint8_t)c;
    cur_col++;
    if (cur_col >= term_cols) vt_newline();
}
static uint8_t attr_flags(uint32_t attr) { return (uint8_t)(attr & 0xFF); }

void kprintchar(char c, uint32_t attr) {
    uint8_t flags = attr_flags(attr);

    if (flags == PRINT_SCREEN) {
        screen_char(c);
        return;
    }
    if (flags == PRINT_SERIAL) {
        serial_putchar(c);
        return;
    }
    serial_putchar(c);
    screen_char(c);
}

struct fmt_sink {
    uint32_t attr;
    char *buf;
    size_t cap;
    size_t len;
};

static void sink_putc(struct fmt_sink *s, char c) {
    if (!s->buf) {
        kprintchar(c, s->attr);
        return;
    }
    if (s->len + 1 < s->cap) s->buf[s->len] = c;
    s->len++;
}

static size_t render_unsigned(char *out, size_t cap, uint64_t v, unsigned base, bool upper,
                              int min_digits, char pad) {
    const char *digits = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    char buf[24];
    int i = 0;

    do {
        if (i < 24) buf[i++] = digits[v % base];
        v /= base;
    } while (v);

    while (i < min_digits && i < 24) buf[i++] = pad;

    size_t n = 0;
    while (i--) {
        if (n < cap) out[n] = buf[i];
        n++;
    }
    return n;
}

static size_t render_signed(char *out, size_t cap, int64_t v, int prec,
                            int width, int zero_pad, int left_align) {
    int dmin = prec > 0 ? prec : 0;
    if (prec < 0 && zero_pad && !left_align) {
        int need = width - (v < 0 ? 1 : 0);
        if (need > dmin) dmin = need;
    }
    size_t n = 0;
    if (v < 0) {
        if (n < cap) out[n] = '-';
        n++;
        n += render_unsigned(out + n, cap > n ? cap - n : 0,
                             (uint64_t)(-(v + 1)) + 1, 10, false, dmin, '0');
        return n;
    }
    return render_unsigned(out, cap, (uint64_t)v, 10, false, dmin, '0');
}

static int digits_min_for(int prec, int width, int zero_pad, int left_align) {
    if (prec > 0) return prec;
    if (zero_pad && !left_align && width > 0) return width;
    return 0;
}

static void emit_aligned(struct fmt_sink *s, const char *text, size_t len,
                          int width, int left_align) {
    if (!left_align) {
        for (size_t i = len; i < (size_t)width; i++) sink_putc(s, ' ');
    }
    for (size_t i = 0; i < len; i++) sink_putc(s, text[i]);
    if (left_align) {
        for (size_t i = len; i < (size_t)width; i++) sink_putc(s, ' ');
    }
}

static void kvformat(struct fmt_sink *s, const char *fmt, va_list args) {
    for (; *fmt; fmt++) {
        if (*fmt != '%') {
            sink_putc(s, *fmt);
            continue;
        }

        fmt++;
        if (!*fmt) return;

        int left_align = 0;
        int zero_pad = 0;
        for (;;) {
            if (*fmt == '-') { left_align = 1; fmt++; continue; }
            if (*fmt == '0') { zero_pad = 1; fmt++; continue; }
            if (*fmt == '+' || *fmt == ' ' || *fmt == '#') { fmt++; continue; }
            break;
        }

        int width = 0;
        if (*fmt == '*') {
            fmt++;
            width = va_arg(args, int);
            if (width < 0) { left_align = 1; width = -width; }
        } else {
            while (*fmt >= '0' && *fmt <= '9') { width = width * 10 + (*fmt - '0'); fmt++; }
        }

        int prec = -1;
        if (*fmt == '.') {
            fmt++;
            prec = 0;
            if (*fmt == '*') {
                fmt++;
                prec = va_arg(args, int);
                if (prec < 0) prec = -1;
            } else {
                while (*fmt >= '0' && *fmt <= '9') { prec = prec * 10 + (*fmt - '0'); fmt++; }
            }
        }

        int longness = 0;
        while (*fmt == 'l') { longness++; fmt++; }
        if (*fmt == 'z') { longness = 1; fmt++; }
        int shortness = 0;
        while (*fmt == 'h') { shortness++; fmt++; }
        if (*fmt == 'j') { longness = 2; fmt++; }

        int min_digits = digits_min_for(prec, width, zero_pad, left_align);

        switch (*fmt) {
            case 'd':
            case 'i': {
                int64_t v;
                if (shortness >= 2) v = (signed char)va_arg(args, int);
                else if (shortness == 1) v = (short)va_arg(args, int);
                else if (longness >= 2) v = va_arg(args, long long);
                else if (longness == 1) v = (long)va_arg(args, long);
                else v = va_arg(args, int);
                char tmp[32];
                size_t n = render_signed(tmp, sizeof tmp, v, prec, width, zero_pad, left_align);
                emit_aligned(s, tmp, n, width, left_align);
                break;
            }
            case 'u': {
                uint64_t v;
                if (shortness >= 2) v = (unsigned char)va_arg(args, unsigned int);
                else if (shortness == 1) v = (unsigned short)va_arg(args, unsigned int);
                else if (longness >= 2) v = va_arg(args, unsigned long long);
                else if (longness == 1) v = (unsigned long)va_arg(args, unsigned long);
                else v = va_arg(args, unsigned int);
                char tmp[32];
                size_t n = render_unsigned(tmp, sizeof tmp, v, 10, false, min_digits, '0');
                emit_aligned(s, tmp, n, width, left_align);
                break;
            }
            case 'x':
            case 'X': {
                uint64_t v;
                if (shortness >= 2) v = (unsigned char)va_arg(args, unsigned int);
                else if (shortness == 1) v = (unsigned short)va_arg(args, unsigned int);
                else if (longness >= 2) v = va_arg(args, unsigned long long);
                else if (longness == 1) v = (unsigned long)va_arg(args, unsigned long);
                else v = va_arg(args, unsigned int);
                char tmp[32];
                size_t n = render_unsigned(tmp, sizeof tmp, v, 16, *fmt == 'X',
                                           min_digits, '0');
                emit_aligned(s, tmp, n, width, left_align);
                break;
            }
            case 'p': {
                sink_putc(s, '0');
                sink_putc(s, 'x');
                uint64_t v = (uint64_t)(uintptr_t)va_arg(args, void *);
                char tmp[32];
                size_t n = render_unsigned(tmp, sizeof tmp, v, 16, false, min_digits, '0');
                emit_aligned(s, tmp, n, width, left_align);
                break;
            }
            case 's': {
                const char *str = va_arg(args, const char *);
                if (!str) str = "(null)";

                size_t slen = 0;
                while (str[slen] && slen < (size_t)prec) slen++;
                if (!left_align) {
                    for (size_t i = slen; i < (size_t)width; i++) sink_putc(s, ' ');
                }
                for (size_t i = 0; i < slen; i++) sink_putc(s, str[i]);
                if (left_align) {
                    for (size_t i = slen; i < (size_t)width; i++) sink_putc(s, ' ');
                }
                break;
            }
            case 'c':
                sink_putc(s, (char)va_arg(args, int));
                break;
            case '%':
                sink_putc(s, '%');
                break;
            default:
                sink_putc(s, '%');
                sink_putc(s, *fmt);
                break;
        }
    }
}

void kvprintf(uint32_t attr, const char *fmt, va_list args) {
    struct fmt_sink s = { .attr = attr, .buf = NULL, .cap = 0, .len = 0 };
    kvformat(&s, fmt, args);
}

int vsnprintf(char *buf, size_t size, const char *fmt, va_list args) {
    struct fmt_sink s = { .attr = 0, .buf = buf, .cap = size, .len = 0 };
    kvformat(&s, fmt, args);
    if (size) {
        size_t n = s.len < size ? s.len : size - 1;
        buf[n] = 0;
    }
    return (int)s.len;
}

int snprintf(char *buf, size_t size, const char *fmt, ...) {
    va_list args;
    va_start(args, fmt);
    int r = vsnprintf(buf, size, fmt, args);
    va_end(args);
    return r;
}

static volatile uint32_t printing;

bool kprintf_busy(void) {
    return __atomic_load_n(&printing, __ATOMIC_ACQUIRE) != 0;
}

bool kprintf_output_trylock(void) {
    preempt_disable();
    if (__atomic_test_and_set(&printing, __ATOMIC_ACQ_REL)) {
        preempt_enable();
        return false;
    }
    return true;
}

void kprintf_output_lock(void) {
    for (;;) {
        preempt_disable();
        if (!__atomic_test_and_set(&printing, __ATOMIC_ACQ_REL)) return;
        preempt_enable();
        __builtin_ia32_pause();
    }
}

void kprintf_output_unlock(void) {
    __atomic_clear(&printing, __ATOMIC_RELEASE);
    preempt_enable();
}

void kprintf_output_force(void) {
    __atomic_store_n(&printing, 0, __ATOMIC_RELEASE);
    preempt_disable();
    __atomic_test_and_set(&printing, __ATOMIC_ACQ_REL);
}

void kprintf(uint32_t attr, const char *fmt, ...) {
    va_list args;

    if (!kprintf_output_trylock()) return;

    va_start(args, fmt);
    kvprintf(attr, fmt, args);
    va_end(args);

    if (attr_flags(attr) != PRINT_SCREEN) serial_flush();
    if (attr_flags(attr) != PRINT_SERIAL) kprintf_flush_locked();
    kprintf_output_unlock();
}
