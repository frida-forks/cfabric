/* ============================================================================
 * Atari ST Full-Color Mandelbrot (320x200, 16 colors, 4 interleaved bitplanes)
 * Compile: ./cfabric --arch=68000 -o build/68k/mandel_atari.tos examples/mandelbrot_68k_atari.c
 * ============================================================================ */
#include <stdint.h>

extern uint32_t xbios_physbase(void);
extern void xbios_setscreen(int32_t log, int32_t phys, int16_t res);
extern void xbios_setpalette(const uint16_t *pal);

int main(void) {
    uint16_t pal[16];
    pal[0]  = 0x0000; /* black (inside set) */
    pal[1]  = 0x0004;
    pal[2]  = 0x0007;
    pal[3]  = 0x0037;
    pal[4]  = 0x0067;
    pal[5]  = 0x0075;
    pal[6]  = 0x0072;
    pal[7]  = 0x0370;
    pal[8]  = 0x0670;
    pal[9]  = 0x0760;
    pal[10] = 0x0740;
    pal[11] = 0x0710;
    pal[12] = 0x0703;
    pal[13] = 0x0706;
    pal[14] = 0x0737;
    pal[15] = 0x0777;

    xbios_setscreen(-1, -1, 0); /* 320x200 16-color Low-Res */
    xbios_setpalette(pal);
    volatile uint16_t *fb = (volatile uint16_t *)xbios_physbase();

    /* Q12 fixed-point: 1.0 = 4096 */
    int32_t cx0 = -9011; /* -2.20 */
    int32_t cy0 = -5120; /* -1.25 */
    int32_t dx  = 40;    /* 3.125 / 320 */
    int32_t dy  = 51;    /* 2.50  / 200 */

    for (int y = 0; y < 200; y++) {
        int32_t cy = cy0 + y * dy;
        for (int wx = 0; wx < 20; wx++) {
            uint16_t p0 = 0, p1 = 0, p2 = 0, p3 = 0;
            int base_x = wx * 16;
            for (int px = 0; px < 16; px++) {
                int32_t cx = cx0 + (base_x + px) * dx;
                int32_t zx = 0, zy = 0;
                int iter = 0;
                while (iter < 30) {
                    int32_t zx2 = (zx * zx) >> 12;
                    int32_t zy2 = (zy * zy) >> 12;
                    if (zx2 + zy2 > 16384) break;
                    int32_t nzx = zx2 - zy2 + cx;
                    zy = ((zx * zy) >> 11) + cy;
                    zx = nzx;
                    iter++;
                }
                if (iter < 30) {
                    int c = 1 + (iter % 15);
                    uint16_t bit = (uint16_t)(1u << (15 - px));
                    if (c & 1) p0 |= bit;
                    if (c & 2) p1 |= bit;
                    if (c & 4) p2 |= bit;
                    if (c & 8) p3 |= bit;
                }
            }
            *fb++ = p0;
            *fb++ = p1;
            *fb++ = p2;
            *fb++ = p3;
        }
    }

    for (;;) {}
    return 0;
}
