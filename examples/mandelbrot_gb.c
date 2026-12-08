/* ============================================================================
 * Game Boy (DMG / Sharp SM83) 4-Shade Mandelbrot (144x112, 252 tiles)
 * Compile: ./cfabric --arch=gb -o build/gb/mandel_gb.gb examples/mandelbrot_gb.c
 * Run:     ./build/gb/gb_cli --rom build/gb/mandel_gb.gb --frames 4000 --ppm build/gb/mandel_gb.ppm
 * ============================================================================ */
#include <stdint.h>

int main(void) {
    volatile uint8_t *lcdc = (volatile uint8_t *)0xFF40u;
    volatile uint8_t *scy  = (volatile uint8_t *)0xFF42u;
    volatile uint8_t *scx  = (volatile uint8_t *)0xFF43u;
    volatile uint8_t *bgp  = (volatile uint8_t *)0xFF47u;

    /* Turn off LCD for unrestricted VRAM access */
    *lcdc = 0x00u;
    *scy  = 0x00u;
    *scx  = 0x00u;
    *bgp  = 0xE4u; /* shades: 0=lightest, 1=light, 2=dark, 3=darkest */

    /* Clear tile 255 (border) to shade 3 (darkest) */
    volatile uint8_t *t255 = (volatile uint8_t *)0x8FF0u;
    for (int i = 0; i < 16; i++) t255[i] = 0xFFu;

    /* Fill 32x32 BG tilemap ($9800) with border tile 255, and place
     * 18x14 = 252 unique tiles (0..251) centered at (x=1..18, y=2..15). */
    volatile uint8_t *map = (volatile uint8_t *)0x9800u;
    for (int i = 0; i < 1024; i++) map[i] = 255u;

    int tid = 0;
    for (int ty = 0; ty < 14; ty++) {
        int row = (ty + 2) * 32 + 1;
        for (int tx = 0; tx < 18; tx++) {
            map[row + tx] = (uint8_t)tid++;
        }
    }

    /* Render 144x112 Mandelbrot into 2bpp tiles 0..251 at $8000..$8FBF (Q4.6, symmetric, 2x2 Bayer dither) */
    volatile uint8_t *vram = (volatile uint8_t *)0x8000u;
    int16_t cx0 = -134; /* -2.09 * 64 */
    int16_t cy0 = -70;  /* -1.09 * 64 */

    for (int ty = 0; ty < 7; ty++) {
        int bot_ty = 13 - ty;
        for (int tx = 0; tx < 18; tx++) {
            int base_x = tx * 8;
            int base_y = ty * 8;
            int top_tile = (ty * 18 + tx) * 16;
            int bot_tile = (bot_ty * 18 + tx) * 16;
            for (int py = 0; py < 8; py++) {
                int16_t cy = cy0 + (((base_y + py) * 5) >> 2);
                uint8_t lo = 0;
                uint8_t hi = 0;
                for (int px = 0; px < 8; px++) {
                    int16_t cx = cx0 + (((base_x + px) * 5) >> 2);
                    int16_t zx = 0;
                    int16_t zy = 0;
                    int iter = 0;
                    while (iter < 24) {
                        if (zx > 127 || zx < -127 || zy > 127 || zy < -127) break;
                        int16_t zx2 = (zx * zx) >> 6;
                        int16_t zy2 = (zy * zy) >> 6;
                        if (zx2 + zy2 > 256) break;
                        int16_t nzx = zx2 - zy2 + cx;
                        zy = ((zx * zy) >> 5) + cy;
                        zx = nzx;
                        iter++;
                    }
                    /* 2x2 Bayer threshold (0..3) for 10 perceptual grey levels */
                    int bx = px & 1;
                    int by = py & 1;
                    int thresh = (bx ^ by) ? (by ? 3 : 2) : (by ? 1 : 0);
                    uint8_t shade = 3u;
                    if (iter < 24) {
                        int lvl = (iter <= 2) ? 0 : (iter <= 10 ? iter - 2 : 8 + ((iter - 10) >> 2));
                        if (lvl > 11) lvl = 11;
                        int q = lvl >> 2;
                        int r = lvl & 3;
                        shade = (uint8_t)(q + (r > thresh ? 1 : 0));
                        if (shade > 3u) shade = 3u;
                    }
                    uint8_t bit = (uint8_t)(1u << (7 - px));
                    if (shade & 1u) lo |= bit;
                    if (shade & 2u) hi |= bit;
                }
                int top_off = top_tile + py * 2;
                int bot_off = bot_tile + (7 - py) * 2;
                vram[top_off]     = lo;
                vram[top_off + 1] = hi;
                vram[bot_off]     = lo;
                vram[bot_off + 1] = hi;
            }
        }
    }

    /* Turn LCD on: LCDEN | BG_MAP_9800 | BG_DATA_8000 | BG_ON */
    *lcdc = 0x91u;
    return 0;
}
