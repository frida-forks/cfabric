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
 *   clang -O2 -Iinclude -Iexamples/tigr -I/opt/homebrew/include/SDL2 \
 *         -DTIGR_DIR='"<abs path>/examples/tigr"' \
 *         -o tigr_sdl examples/tigr/tigr_sdl.c \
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

#include "cfabric.h"

#ifndef TIGR_DIR
#define TIGR_DIR "examples/tigr"
#endif

static const char *PARTS[] = {
    "tigr.h", "tigr_internal.h", "tigr_bitmaps.c", "tigr_utils.c", "tigr_cart.c"
};

/* Reads the tigr sources into one translation unit, stripping #include lines:
 * the cart includes "tigr.h" / "tigr_internal.h" itself and those are already
 * in the concatenation, and CFabric resolves quoted includes relative to the
 * source file (which does not exist here — we compile from memory). */
static char *build_source(void) {
    size_t cap = 1 << 20, len = 0;
    char *buf = (char *)malloc(cap);
    if (!buf) return NULL;
    /* The JIT'd translation unit has no platform backend either. */
    memcpy(buf, "#define TIGR_HEADLESS\n", 22);
    len = 22;
    for (size_t p = 0; p < sizeof(PARTS) / sizeof(PARTS[0]); p++) {
        char path[1024];
        snprintf(path, sizeof(path), "%s/%s", TIGR_DIR, PARTS[p]);
        FILE *f = fopen(path, "rb");
        if (!f) { fprintf(stderr, "cannot open %s\n", path); free(buf); return NULL; }
        char line[4096];
        while (fgets(line, sizeof(line), f)) {
            /* Drop quoted includes (the files are already concatenated above);
             * keep <system.h> includes so CFabric injects its virtual headers. */
            if (strncmp(line, "#include \"", 10) == 0) continue;
            size_t n = strlen(line);
            if (len + n + 1 >= cap) break;
            memcpy(buf + len, line, n);
            len += n;
        }
        fclose(f);
        if (len + 1 < cap) buf[len++] = '\n';
    }
    buf[len] = '\0';
    return buf;
}

typedef Tigr *(*frame_fn)(unsigned);

int main(int argc, char **argv) {
    int max_frames = (argc > 1) ? atoi(argv[1]) : 0;   /* 0 = run until quit */

    char *src = build_source();
    if (!src) return 1;
    if (cf_compile(src) != 0) {
        fprintf(stderr, "CFabric compile failed: %s\n", cf_last_error());
        free(src);
        return 1;
    }
    free(src);

    frame_fn frame = (frame_fn)cf_get_fn("frame");
    if (!frame) { fprintf(stderr, "frame() not found\n"); return 1; }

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
    SDL_Texture *tex = SDL_CreateTexture(ren, SDL_PIXELFORMAT_ARGB8888,
                                        SDL_TEXTUREACCESS_STREAMING, W, H);
    if (!ren || !tex) { fprintf(stderr, "SDL renderer/texture: %s\n", SDL_GetError()); SDL_Quit(); return 1; }

    int quit = 0;
    unsigned tick = 0;
    while (!quit) {
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            if (e.type == SDL_QUIT) quit = 1;
            else if (e.type == SDL_KEYDOWN && e.key.keysym.sym == SDLK_ESCAPE) quit = 1;
        }
        Tigr *t = frame(tick++);
        if (!t) break;
        SDL_UpdateTexture(tex, NULL, t->pix, W * 4);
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
