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

    /* orbiting circles, alpha blended */
    for (int i = 0; i < 10; i++) {
        int a = t * 3 + i * 36;
        int cx = 160 + (int)((a + i * 10) % 240) - 120;
        int cy = 120 + ((t * (i + 1)) / 3 + i * 24) % 160 - 80;
        tigrFillCircle(g_screen, cx, cy, 12 + i, tigrRGBA(240, 60 + i * 18, 90, 150));
    }

    /* streak lines that follow the tick */
    for (int i = 0; i < 14; i++) {
        int y = (t * (i + 2) / 2 + i * 17) % H;
        tigrLine(g_screen, 0, y, W - 1, (y + 60) % H, tigrRGB(40 + i * 14, 200 - i * 8, 160));
    }

    /* sprite: plain, alpha, tinted (9-argument tigrBlitTint) */
    int bx = (t * 2) % (W + 64) - 32;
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
