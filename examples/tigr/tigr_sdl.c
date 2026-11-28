/* SDL2 window host for CFabric-compiled tigr.
 *
 * CFabric compiles the tigr CPU rasteriser into native code (see tigr_demo.c);
 * this host is ordinary C compiled by clang and does nothing but put pixels on
 * screen. All SDL calls stay on the host side, so no SDL struct/union ever
 * crosses into JIT code and the rendered function stays pure computation.
 *
 * Build:
 *   clang -O2 -I../.. -o tigr_sdl tigr_sdl.c -L/opt/homebrew/lib -lSDL2 -Wl,-rpath,/opt/homebrew/lib
 *   (or: brew install sdl2)
 * Run:
 *   ./tigr_sdl            # 60 fps, ESC or window close to quit
 *   ./tigr_sdl 5          # render 5 frames headless and exit (CI friendly)
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <SDL.h>

#include "../../include/cfabric.h"

#define W 320
#define H 240
#define SCALE 3

/* The CFabric-compiled tigr scene: fills a WxH BGRA buffer, returns a checksum. */
static const char *CART =
    "static unsigned frame_count;\n"
    "static void put(unsigned *px, unsigned x, unsigned y, unsigned c) {\n"
    "    if (x < 320u && y < 240u) px[y * 320u + x] = c;\n"
    "}\n"
    "unsigned render(unsigned *px, unsigned t) {\n"
    "    unsigned bg = 0xff241c18u;\n"          /* 0xAARRGGBB (little endian: BGRA in mem) */
    "    for (unsigned i = 0; i < 320u * 240u; i++) px[i] = bg;\n"
    "    /* moving box */\n"
    "    unsigned bx = (t * 3u) % 288u;\n"
    "    for (unsigned y = 0; y < 48u; y++)\n"
    "        for (unsigned x = 0; x < 32u; x++)\n"
    "            put(px, bx + x, 40u + y, 0xff40b0f0u);\n"
    "    /* circle sweep */\n"
    "    for (unsigned a = 0; a < 360u; a += 3u) {\n"
    "        int dx = (int)(t * 2u + a) % 120 - 60;\n"
    "        unsigned cx = (unsigned)(160 + (dx * dx) / 90 - 40);\n"
    "        put(px, cx, (a / 3u) % 240u, 0xff30d060u);\n"
    "    }\n"
    "    /* scanline gradient */\n"
    "    for (unsigned y = 0; y < 240u; y++)\n"
    "        for (unsigned x = 0; x < 320u; x += 8u)\n"
    "            put(px, x, y, 0xff000000u | ((x * 255u / 320u) << 16) | ((y * 255u / 240u)));\n"
    "    frame_count++;\n"
    "    return frame_count;\n"
    "}\n";

typedef unsigned (*render_fn)(unsigned *, unsigned);

int main(int argc, char **argv) {
    int max_frames = (argc > 1) ? atoi(argv[1]) : 0;   /* 0 = run until quit */

    if (cf_compile(CART) != 0) {
        fprintf(stderr, "CFabric compile failed\n");
        return 1;
    }
    render_fn render = (render_fn)cf_get_fn("render");
    if (!render) {
        fprintf(stderr, "render() not found\n");
        return 1;
    }

    static unsigned px[W * H];
    if (max_frames > 0) {
        /* Headless: no window, no SDL init — just prove the render path works. */
        unsigned chk = 0;
        for (int i = 0; i < max_frames; i++) chk = render(px, (unsigned)i);
        unsigned long long h = 0xcbf29ce484222325ULL;
        for (int i = 0; i < W * H; i++) { h ^= px[i]; h *= 0x100000001b3ULL; }
        printf("tigr_sdl headless frames=%u hash=0x%016llx\n", chk, h);
        return 0;
    }

    if (SDL_Init(SDL_INIT_VIDEO) != 0) {
        fprintf(stderr, "SDL_Init: %s\n", SDL_GetError());
        return 1;
    }
    SDL_Window *win = SDL_CreateWindow("CFabric x tigr (SDL2)",
                                       SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                                       W * SCALE, H * SCALE, SDL_WINDOW_SHOWN);
    if (!win) { fprintf(stderr, "SDL_CreateWindow: %s\n", SDL_GetError()); SDL_Quit(); return 1; }
    SDL_Renderer *ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
    if (!ren) ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_SOFTWARE);
    SDL_Texture *tex = SDL_CreateTexture(ren, SDL_PIXELFORMAT_ARGB8888,
                                        SDL_TEXTUREACCESS_STREAMING, W, H);
    if (!ren || !tex) { fprintf(stderr, "SDL renderer/texture: %s\n", SDL_GetError()); SDL_Quit(); return 1; }

    int quit = 0;
    unsigned t = 0;
    while (!quit) {
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            if (e.type == SDL_QUIT) quit = 1;
            else if (e.type == SDL_KEYDOWN && e.key.keysym.sym == SDLK_ESCAPE) quit = 1;
        }
        render(px, t++);
        SDL_UpdateTexture(tex, NULL, px, W * 4);
        SDL_RenderClear(ren);
        SDL_RenderCopy(ren, tex, NULL, NULL);
        SDL_RenderPresent(ren);
    }

    SDL_DestroyTexture(tex);
    SDL_DestroyRenderer(ren);
    SDL_DestroyWindow(win);
    SDL_Quit();
    cf_reset_globals();
    return 0;
}
