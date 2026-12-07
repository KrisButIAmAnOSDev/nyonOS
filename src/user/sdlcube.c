#include <stdio.h>
#include <math.h>
#include <SDL.h>

#define W 480
#define H 320

struct vec { float x, y, z; };

static const struct vec verts[8] = {
    {-1,-1,-1},{ 1,-1,-1},{ 1, 1,-1},{-1, 1,-1},
    {-1,-1, 1},{ 1,-1, 1},{ 1, 1, 1},{-1, 1, 1}
};

static const int edges[12][2] = {
    {0,1},{1,2},{2,3},{3,0},
    {4,5},{5,6},{6,7},{7,4},
    {0,4},{1,5},{2,6},{3,7}
};

static struct vec rotate(struct vec v, float ax, float ay) {
    float c = cosf(ax), s = sinf(ax);
    float y = v.y * c - v.z * s;
    float z = v.y * s + v.z * c;
    v.y = y; v.z = z;
    c = cosf(ay); s = sinf(ay);
    float x = v.x * c + v.z * s;
    z = -v.x * s + v.z * c;
    v.x = x; v.z = z;
    return v;
}

int main(int argc, char **argv) {
    (void)argc; (void)argv;
    SDL_setenv("SDL_VIDEODRIVER", "nyonos", 1);
    if (SDL_Init(SDL_INIT_VIDEO) != 0) { printf("CUBE: init failed %s\n", SDL_GetError()); return 1; }

    SDL_Window *win = SDL_CreateWindow("nyonOS cube", 0, 0, W, H, SDL_WINDOW_SHOWN);
    if (!win) { printf("CUBE: window failed %s\n", SDL_GetError()); return 1; }
    SDL_Renderer *r = SDL_CreateRenderer(win, -1, SDL_RENDERER_SOFTWARE);
    if (!r) { printf("CUBE: renderer failed %s\n", SDL_GetError()); return 1; }

    printf("CUBE: rotating for 10s\n");
    float ax = 0, ay = 0;
    for (int frame = 0; frame < 200; frame++) {
        SDL_SetRenderDrawColor(r, 0, 0, 24, 255);
        SDL_RenderClear(r);
        struct vec p[8];
        for (int i = 0; i < 8; i++) {
            struct vec v = rotate(verts[i], ax, ay);
            float z = v.z + 5.0f;
            p[i].x = W / 2 + v.x * 60.0f / z;
            p[i].y = H / 2 + v.y * 60.0f / z;
            p[i].z = z;
        }
        SDL_SetRenderDrawColor(r, 80, 220, 120, 255);
        for (int i = 0; i < 12; i++) {
            SDL_RenderDrawLine(r, (int)p[edges[i][0]].x, (int)p[edges[i][0]].y,
                                  (int)p[edges[i][1]].x, (int)p[edges[i][1]].y);
        }
        SDL_RenderPresent(r);
        ax += 0.03f; ay += 0.05f;
        SDL_Delay(50);
    }
    printf("CUBE: done\n");
    SDL_DestroyRenderer(r);
    SDL_DestroyWindow(win);
    SDL_Quit();
    return 0;
}
