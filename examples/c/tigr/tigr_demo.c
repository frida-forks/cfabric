/* tigr core (CPU rasteriser) compiled by CFabric.
 *
 * Build:  ./cfabric examples/c/tigr/tigr_demo.c
 * Ref:    clang -O2 -DTIGR_HEADLESS examples/c/tigr/tigr_demo.c -o /tmp/tigr_ref
 *
 * TIGR_HEADLESS drops the platform backends (ObjC/Cocoa on macOS, X11, GDI, GL);
 * the drawing primitives are pure software rasterisation over TPixel *pix, so a
 * plain clang host can blit that buffer to an SDL window (see tigr_sdl.c).
 */
#define TIGR_HEADLESS
#include "tigr.h"
#include "tigr_bitmaps.c"
#include "tigr_utils.c"

#include <stdint.h>
#include <stdio.h>

static uint64_t fnv(uint64_t h, const unsigned char *p, int n) {
    for (int i = 0; i < n; i++) { h ^= (uint64_t)p[i]; h *= 0x100000001b3ULL; }
    return h;
}

/* A sprite built procedurally (no PNG loading: tigr_inflate uses setjmp). */
static Tigr *make_sprite(void) {
    Tigr *s = tigrBitmap(16, 16);
    for (int y = 0; y < 16; y++)
        for (int x = 0; x < 16; x++) {
            int checker = ((x >> 2) ^ (y >> 2)) & 1;
            TPixel c = checker ? tigrRGBA(255, 220, 40, 255) : tigrRGBA(200, 40, 90, 160);
            tigrPlot(s, x, y, c);
        }
    return s;
}

int main(void) {
    Tigr *screen = tigrBitmap(320, 240);
    Tigr *sprite = make_sprite();
    uint64_t h = 0xcbf29ce484222325ULL;

    tigrClear(screen, tigrRGB(0x18, 0x1c, 0x24));
    for (int i = 0; i < 12; i++) {
        tigrLine(screen, i * 27, 0, 319 - i * 27, 239,
                 tigrRGB(40 + i * 15, 90, 200 - i * 12));
    }
    for (int i = 0; i < 8; i++) {
        tigrFillCircle(screen, 40 + i * 35, 60, 10 + i * 2,
                       tigrRGBA(220, 80 + i * 20, 60, 200));
    }
    for (int i = 0; i < 5; i++) {
        tigrRect(screen, 20 + i * 58, 120 + i * 6, 50, 40, tigrRGB(120, 255, 120));
    }
    tigrBlit(screen, sprite, 8, 200, 0, 0, 16, 16);
    tigrBlitAlpha(screen, sprite, 60, 200, 0, 0, 16, 16, 0.5f);
    tigrBlitTint(screen, sprite, 112, 200, 0, 0, 16, 16, tigrRGBA(80, 160, 255, 255));

    h = fnv(h, (const unsigned char *)screen->pix, 320 * 240 * 4);
    printf("tigr 320x240 hash=0x%016llx\n", (unsigned long long)h);

    FILE *f = fopen("tigr_demo.ppm", "wb");
    if (f) {
        fprintf(f, "P6\n320 240\n255\n");
        for (int i = 0; i < 320 * 240; i++) {
            TPixel p = screen->pix[i];
            fputc(p.r, f); fputc(p.g, f); fputc(p.b, f);
        }
        fclose(f);
    }
    tigrFree(sprite);
    tigrFree(screen);
    return 0;
}
