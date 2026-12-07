#include <stdio.h>
#include <math.h>
#include <SDL.h>

#define W 640
#define H 400
#define PW 320
#define PH 200

struct ball { float x, y, vx, vy; Uint32 color; int r; };

#define SIN_N 1024
#define SIN_MASK (SIN_N - 1)
static int sintab[SIN_N];
static Uint32 palette[256];
static int xidx[PW], yidx[PH], radidx[PW * PH];

static void init_tables(void) {
    for (int i = 0; i < SIN_N; i++) sintab[i] = (int)(sinf((float)i * 6.283185f / SIN_N) * 1024.0f);
    for (int i = 0; i < 256; i++) {
        int r = (i * 3) & 255, g = (255 - i * 2) & 255, b = (i * 7 + 64) & 255;
        palette[i] = 0xFF000000u | ((Uint32)b << 16) | ((Uint32)g << 8) | (Uint32)r;
    }
    for (int x = 0; x < PW; x++) xidx[x] = (int)((float)x / 28.0f * SIN_N / 6.283185f);
    for (int y = 0; y < PH; y++) yidx[y] = (int)((float)y / 22.0f * SIN_N / 6.283185f);
    for (int y = 0; y < PH; y++)
        for (int x = 0; x < PW; x++) {
            float fx = (float)x / 28.0f, fy = (float)y / 22.0f;
            radidx[y * PW + x] = (int)(sqrtf(fx * fx + fy * fy) * SIN_N / 6.283185f);
        }
}

static inline Uint32 plasma_pixel(int x, int y, int t) {
    int v = sintab[(xidx[x] + t) & SIN_MASK]
          + sintab[(yidx[y] + t * 13 / 10) & SIN_MASK]
          + sintab[((xidx[x] + yidx[y]) * 7 / 10 + t * 7 / 10) & SIN_MASK]
          + sintab[(radidx[y * PW + x] - t * 17 / 10) & SIN_MASK];
    int i = ((v >> 10) + 4) * 24;
    return palette[i & 255];
}

static void draw_digit(SDL_Renderer *r, int d, int x, int y, int s, Uint32 c) {
    static const unsigned char glyphs[10][5] = {
        {14,17,19,21,14},{4,12,4,4,14},{14,1,14,16,31},{31,8,14,1,30},
        {2,6,10,31,2},{31,16,30,1,30},{14,16,30,17,14},{31,1,2,4,8},
        {14,17,14,17,14},{14,17,15,1,14}
    };
    Uint32 rr = (c >> 16) & 0xFF, gg = (c >> 8) & 0xFF, bb = c & 0xFF;
    SDL_SetRenderDrawColor(r, (Uint8)rr, (Uint8)gg, (Uint8)bb, 255);
    for (int col = 0; col < 5; col++)
        for (int row = 0; row < 5; row++)
            if (glyphs[d][col] & (1u << row))
                SDL_RenderFillRect(r, &(SDL_Rect){x + col * s, y + row * s, s - 1, s - 1});
}

int main(int argc, char **argv) {
    (void)argc; (void)argv;
    SDL_setenv("SDL_VIDEODRIVER", "nyonos", 1);
    if (SDL_Init(SDL_INIT_VIDEO) != 0) { printf("DEMO: init failed %s\n", SDL_GetError()); return 1; }
    SDL_Window *win = SDL_CreateWindow("nyonOS demo", 0, 0, W, H, SDL_WINDOW_SHOWN);
    SDL_Renderer *r = SDL_CreateRenderer(win, -1, SDL_RENDERER_SOFTWARE);
    if (!win || !r) { printf("DEMO: window/renderer failed\n"); return 1; }

    SDL_Texture *tex = SDL_CreateTexture(r, SDL_PIXELFORMAT_RGB888,
                                         SDL_TEXTUREACCESS_STREAMING, PW, PH);
    if (!tex) { printf("DEMO: texture failed %s\n", SDL_GetError()); return 1; }

    struct ball balls[6] = {
        {80, 90, 1.7f, 1.1f, 0xFF4030FF, 9},
        {200, 150, -2.3f, 1.9f, 0xFF40FF40, 12},
        {350, 70, 2.1f, -1.5f, 0xFFFFFF40, 7},
        {500, 200, -1.4f, 2.2f, 0xFFFF40FF, 14},
        {120, 300, 2.6f, -1.8f, 0xFF40FFFF, 10},
        {430, 320, -2.0f, -2.4f, 0xFFFF8040, 8}
    };

    init_tables();
    Uint64 t0 = SDL_GetTicks64();
    printf("DEMO: running\n");
    for (int frame = 0; frame < 240; frame++) {
        int t = frame * 32;
        Uint32 *pixels = NULL;
        int pitch = 0;
        if (SDL_LockTexture(tex, NULL, (void **)&pixels, &pitch) == 0) {
            for (int y = 0; y < PH; y++)
                for (int x = 0; x < PW; x++)
                    pixels[y * (pitch / 4) + x] = plasma_pixel(x, y, t);
            SDL_UnlockTexture(tex);
        }
        SDL_RenderCopy(r, tex, NULL, NULL);
        float tf = frame * 0.05f;

        for (int i = 0; i < 6; i++) {
            struct ball *b = &balls[i];
            b->x += b->vx; b->y += b->vy;
            if (b->x < b->r || b->x > W - b->r) b->vx = -b->vx;
            if (b->y < b->r || b->y > H - b->r) b->vy = -b->vy;
            Uint32 c = b->color;
            SDL_SetRenderDrawColor(r, (c >> 16) & 0xFF, (c >> 8) & 0xFF, c & 0xFF, 255);
            for (int dy = -b->r; dy <= b->r; dy++) {
                int dx = (int)sqrtf((float)(b->r * b->r - dy * dy));
                SDL_RenderDrawLine(r, (int)b->x - dx, (int)b->y + dy,
                                      (int)b->x + dx, (int)b->y + dy);
            }
        }

        float a = tf * 0.8f;
        SDL_SetRenderDrawColor(r, 255, 255, 255, 255);
        for (int k = 0; k < 5; k++) {
            float ang = a + k * 2.0f * 3.14159f / 5.0f;
            float px = W / 2 + cosf(ang) * 70, py = H / 2 + sinf(ang) * 70;
            float nx = W / 2 + cosf(a + (k + 2) * 2.0f * 3.14159f / 5.0f) * 70;
            float ny = H / 2 + sinf(a + (k + 2) * 2.0f * 3.14159f / 5.0f) * 70;
            SDL_RenderDrawLine(r, (int)px, (int)py, (int)nx, (int)ny);
        }

        int secs = frame / 20;
        draw_digit(r, secs / 10, 8, 8, 3, 0xFFFFFFFF);
        draw_digit(r, secs % 10, 8 + 4 * 3, 8, 3, 0xFFFFFFFF);

        SDL_RenderPresent(r);
        SDL_Delay(33);
    }
    Uint64 elapsed = SDL_GetTicks64() - t0;
    printf("DEMO: done, 240 frames in %llu ms = %d fps\n",
           (unsigned long long)elapsed, elapsed ? (int)(240000 / elapsed) : 0);
    SDL_DestroyTexture(tex);
    SDL_DestroyRenderer(r);
    SDL_DestroyWindow(win);
    SDL_Quit();
    return 0;
}
