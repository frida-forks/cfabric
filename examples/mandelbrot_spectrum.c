/* ============================================================================
 * ZX Spectrum 48K High-Resolution 256x192 Monochrome Mandelbrot
 *   - 0x4000..0x57FF: 256x192 1-bit pixel VRAM (zebra-banded iter & 1)
 *   - 0x5800..0x5AFF: 32x24 attributes set to 0x38 (white paper, black ink)
 *   ./cfabric --arch=z80 -o mandel_spectrum.sna examples/mandelbrot_spectrum.c
 * ============================================================================ */

static int mandel_iter(int cx, int cy) {
    int x = 0;
    int y = 0;
    int iter = 0;
    while (iter < 16) {
        int xx = (x * x) >> 6;
        int yy = (y * y) >> 6;
        if (xx + yy > 256) break;
        int xy = (x * y) >> 5;
        x = xx - yy + cx;
        y = xy + cy;
        iter = iter + 1;
    }
    return iter;
}

int main(void) {
    volatile unsigned char *vram = (volatile unsigned char *)0x4000;
    volatile unsigned char *attr = (volatile unsigned char *)0x5800;

    int i = 0;
    while (i < 768) {
        attr[i] = 0x38;
        i = i + 1;
    }

    int third = 0;
    while (third < 3) {
        int yc = 0;
        while (yc < 8) {
            int yl = 0;
            while (yl < 8) {
                int y = third * 64 + yc * 8 + yl;
                int cy = -76 + ((y * 5) >> 3);
                int row_off = third * 2048 + yl * 256 + yc * 32;
                int bx = 0;
                while (bx < 32) {
                    int byte_val = 0;
                    int bit = 0;
                    int mask = 128;
                    while (bit < 8) {
                        int x = (bx << 3) + bit;
                        int cx = -140 + ((x * 3) >> 2);
                        int it = mandel_iter(cx, cy);
                        if (it == 16 || (it & 1) == 0) {
                            byte_val = byte_val | mask;
                        }
                        mask = mask >> 1;
                        bit = bit + 1;
                    }
                    vram[row_off + bx] = (unsigned char)byte_val;
                    bx = bx + 1;
                }
                yl = yl + 1;
            }
            yc = yc + 1;
        }
        third = third + 1;
    }
    return 0;
}
