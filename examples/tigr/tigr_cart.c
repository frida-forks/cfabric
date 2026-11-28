/* Animated TIGR cart for the SDL window host.
 *
 * Compiled by CFabric at runtime (tigr_sdl.c concatenates tigr.h +
 * tigr_internal.h + tigr_bitmaps.c + tigr_utils.c + this file and hands the
 * result to cf_compile()). Everything below is ordinary tigr API usage:
 * clear, fill, line, circle, rect, blit with alpha and tint, clip.
 */
#include "tigr.h"
#include "tigr_bitmaps.c"
#include "tigr_utils.c"

#define W 320
#define H 240

static Tigr *g_screen;
static Tigr *g_sprite;

/* 0..period..0 triangle wave: gives back-and-forth motion instead of the
 * sawtooth jump a plain `% period` produces at the wrap point. */
static int tri(int t, int period) {
    if (period <= 0) return 0;
    int m = t % (2 * period);
    if (m < 0) m += 2 * period;
    return (m < period) ? m : (2 * period - m);
}

/* Procedural 16x16 sprite (no PNG: tigr_inflate needs setjmp). */
static void make_sprite(void) {
    g_sprite = tigrBitmap(16, 16);
    for (int y = 0; y < 16; y++)
        for (int x = 0; x < 16; x++) {
            int ring = ((x - 8) * (x - 8) + (y - 8) * (y - 8)) < 40;
            TPixel c = ring ? tigrRGBA(255, 230, 80, 255) : tigrRGBA(60, 120, 220, 180);
            tigrPlot(g_sprite, x, y, c);
        }
}

Tigr *frame(unsigned tick) {
    if (!g_screen) {
        g_screen = tigrBitmap(W, H);
        make_sprite();
    }
    int t = (int)(tick % 1000000u);

    tigrClear(g_screen, tigrRGB(0x12, 0x16, 0x1e));

    /* vertical colour ramp */
    for (int y = 0; y < H; y += 2) {
        int v = y * 255 / H;
        tigrLine(g_screen, 0, y, W - 1, y, tigrRGB(v / 4, v / 3, v / 2));
    }

    /* alpha-blended circles: each bounces inside the frame at its own speed */
    for (int i = 0; i < 10; i++) {
        int cx = 24 + tri(t * (2 + i / 3) + i * 37, W - 48);
        int cy = 20 + tri(t * (1 + i / 4) + i * 53, H - 40);
        tigrFillCircle(g_screen, cx, cy, 12 + i, tigrRGBA(240, 60 + i * 18, 90, 150));
    }

    /* diagonal streaks: they scroll up and wrap entirely off-screen, so no jump */
    for (int i = 0; i < 14; i++) {
        int y = H - ((t * (1 + i / 4) + i * 41) % (H + 80));
        tigrLine(g_screen, 0, y, W - 1, y + 60, tigrRGB(40 + i * 14, 200 - i * 8, 160));
    }

    /* sprite: plain (bounces), alpha (mirrored), tinted (9-arg tigrBlitTint) */
    int bx = tri(t * 2, W - 16);
    tigrBlit(g_screen, g_sprite, bx, 24, 0, 0, 16, 16);
    tigrBlitAlpha(g_screen, g_sprite, W - bx - 16, 60, 0, 0, 16, 16, 0.6f);
    tigrBlitTint(g_screen, g_sprite, W / 2 - 8, H - 40, 0, 0, 16, 16,
                 tigrRGBA(120, 255, 160, 255));

    /* inset frame + clip test */
    tigrRect(g_screen, 4, 4, W - 8, H - 8, tigrRGB(90, 110, 140));
    tigrClip(g_screen, 8, 8, 80, 60);
    tigrFillRect(g_screen, 0, 0, W, H, tigrRGB(200, 40, 40));
    tigrClip(g_screen, 0, 0, W, H);

    return g_screen;
}
