#include <stdio.h>
#include <SDL.h>

int main(int argc, char **argv) {
    (void)argc; (void)argv;
    printf("SDL2: version %d.%d.%d\n", SDL_MAJOR_VERSION, SDL_MINOR_VERSION, SDL_PATCHLEVEL);
    SDL_setenv("SDL_VIDEODRIVER", "nyonos", 1);
    SDL_setenv("SDL_AUDIODRIVER", "dummy", 1);
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO) != 0) {
        printf("SDL2: init failed: %s\n", SDL_GetError());
        return 1;
    }
    printf("SDL2: video driver = %s\n", SDL_GetCurrentVideoDriver());
    printf("SDL2: audio driver = %s\n", SDL_GetCurrentAudioDriver());

    SDL_Window *w = SDL_CreateWindow("nyonOS SDL2 test", 0, 0, 320, 200, SDL_WINDOW_SHOWN);
    if (!w) { printf("SDL2: window failed: %s\n", SDL_GetError()); SDL_Quit(); return 1; }
    printf("SDL2: window created\n");
    SDL_Surface *s = SDL_GetWindowSurface(w);
    if (!s) { printf("SDL2: surface failed: %s\n", SDL_GetError()); SDL_DestroyWindow(w); SDL_Quit(); return 1; }
    SDL_FillRect(s, NULL, SDL_MapRGB(s->format, 40, 90, 200));
    SDL_UpdateWindowSurface(w);
    printf("SDL2: surface %dx%d filled, updated\n", s->w, s->h);

    SDL_DestroyWindow(w);
    SDL_Quit();
    printf("SDL2: done\n");
    return 0;
}
