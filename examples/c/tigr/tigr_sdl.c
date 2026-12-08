/* SDL2 window host for a CFabric-compiled TIGR cart.
 *
 * The host is ordinary C compiled by clang. At startup it reads the vendored
 * tigr sources plus tigr_cart.c, concatenates them (dropping #include lines so
 * no path resolution is needed), hands the result to CFabric's JIT, and then
 * blits the cart's framebuffer into an SDL texture every frame. All SDL calls
 * stay on the host side, so no SDL struct crosses into JIT'd code and the cart
 * itself stays pure computation (the same cart runs on bare-metal RISC-V).
 *
 * Build (from the repository root):
 *   clang -O2 -Iinclude -Iexamples/c/tigr -I/opt/homebrew/include/SDL2 \
 *         -DTIGR_DIR='"<abs path>/examples/c/tigr"' \
 *         -o tigr_sdl examples/c/tigr/tigr_sdl.c \
 *         -L. -lcfabric -L/opt/homebrew/lib -lSDL2 \
 *         -Wl,-rpath,<abs path> -Wl,-rpath,/opt/homebrew/lib
 *   (or just: make demo-tigr-window)
 *
 * Run:
 *   ./tigr_sdl            # 60 fps, ESC or window close to quit
 *   ./tigr_sdl 3          # headless: render 3 frames, print a hash, exit
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <SDL.h>

#define TIGR_HEADLESS
#include "tigr.h"

#include "tigr_host.h"

typedef Tigr *(*frame_fn)(unsigned);

/* Colour-channel check: convert tigr's R,G,B,A byte order through the same
 * SDL texture format the window uses and report the RGB a consumer would see. */
static int dumpcolor(void) {
    unsigned char src[4] = {200, 40, 40, 255};   /* exactly how tigr stores a pixel */
    unsigned char out[3] = {0, 0, 0};
    SDL_ConvertPixels(1, 1, SDL_PIXELFORMAT_ABGR8888, src, 4,
                      SDL_PIXELFORMAT_RGB24, out, 3);
    printf("tigr_sdl dumpcolor rgb=(%d,%d,%d)%s\n", out[0], out[1], out[2],
           (out[0] == 200 && out[1] == 40 && out[2] == 40) ? "" : " MISMATCH");
    return (out[0] == 200 && out[1] == 40 && out[2] == 40) ? 0 : 1;
}

int main(int argc, char **argv) {
    int max_frames = (argc > 1) ? atoi(argv[1]) : 0;   /* 0 = run until quit */
    if (argc > 1 && strcmp(argv[1], "--dumpcolor") == 0) {
        if (SDL_Init(SDL_INIT_VIDEO) != 0) return 1;
        int rc = dumpcolor();
        SDL_Quit();
        return rc;
    }

    const char *cart = NULL;
    const char *extra[TIGR_MAX_EXTRA];
    const char *defs[TIGR_MAX_DEFINES];
    int n_extra = 0, n_defs = 0;
    struct tigr_build_opts opts;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--cart") == 0 && i + 1 < argc) {
            cart = argv[++i];
        } else if (strcmp(argv[i], "--include") == 0 && i + 1 < argc) {
            if (n_extra < TIGR_MAX_EXTRA) extra[n_extra++] = argv[++i];
        } else if (strcmp(argv[i], "--define") == 0 && i + 1 < argc) {
            if (n_defs < TIGR_MAX_DEFINES) defs[n_defs++] = argv[++i];
        }
    }
    opts.dir = TIGR_DIR; opts.cart = cart;
    opts.extra = extra; opts.n_extra = n_extra;
    opts.defines = defs; opts.n_defines = n_defs;
    frame_fn frame = (frame_fn)tigr_build_cart_opts(&opts);
    if (!frame) return 1;

    int W = 320, H = 240, SCALE = 3;

    if (max_frames > 0) {
        /* Headless: no window, no SDL init — just prove the render path works. */
        Tigr *t = NULL;
        for (int i = 0; i < max_frames; i++) t = frame((unsigned)i);
        if (!t) { fprintf(stderr, "frame() returned NULL\n"); return 1; }
        unsigned long long h = 0xcbf29ce484222325ULL;
        for (int i = 0; i < t->w * t->h; i++) {
            unsigned v = *(unsigned *)&t->pix[i];
            h ^= v; h *= 0x100000001b3ULL;
        }
        printf("tigr_sdl headless frames=%d %dx%d hash=0x%016llx\n", max_frames, t->w, t->h, h);
        return 0;
    }

    /* Size the window from the cart: the Juggler is 320x200, Pong 320x240. */
    Tigr *first = frame(0);
    if (!first) { fprintf(stderr, "frame() returned NULL\n"); return 1; }
    W = first->w; H = first->h;

    if (SDL_Init(SDL_INIT_VIDEO) != 0) {
        fprintf(stderr, "SDL_Init: %s\n", SDL_GetError());
        return 1;
    }
    SDL_Window *win = SDL_CreateWindow("CFabric x tigr",
                                       SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                                       W * SCALE, H * SCALE, SDL_WINDOW_SHOWN);
    if (!win) { fprintf(stderr, "SDL_CreateWindow: %s\n", SDL_GetError()); SDL_Quit(); return 1; }

    SDL_Renderer *ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
    if (!ren) ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_SOFTWARE);
    /* tigr's TPixel memory order is R,G,B,A, which is ABGR8888 on little-endian
     * (ARGB8888 would swap red and blue). */
    SDL_Texture *tex = SDL_CreateTexture(ren, SDL_PIXELFORMAT_ABGR8888,
                                        SDL_TEXTUREACCESS_STREAMING, W, H);
    if (!ren || !tex) { fprintf(stderr, "SDL renderer/texture: %s\n", SDL_GetError()); SDL_Quit(); return 1; }

    int quit = 0;
    unsigned tick = 1;                          /* frame 0 already rendered above */
    while (!quit) {
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            if (e.type == SDL_QUIT) quit = 1;
            else if (e.type == SDL_KEYDOWN && e.key.keysym.sym == SDLK_ESCAPE) quit = 1;
        }
        Tigr *t = frame(tick++);
        if (!t) break;
        SDL_UpdateTexture(tex, NULL, t->pix, t->w * 4);
        SDL_RenderClear(ren);
        SDL_RenderCopy(ren, tex, NULL, NULL);
        SDL_RenderPresent(ren);
    }

    SDL_DestroyTexture(tex);
    SDL_DestroyRenderer(ren);
    SDL_DestroyWindow(win);
    SDL_Quit();
    return 0;
}
