/* ============================================================================
 * Apple II 280x192 Hi-Res Page 1 (HIRES1) Mandelbrot (6502)
 *   - $C050/$C052/$C054/$C057: Full-screen HIRES Page 1 soft switches
 *   - $2000..$3FFF: 280x192 1-bit VRAM (40 bytes/row, 7 pixels/byte, LSB first)
 *   ./cfabric --arch=6502 -o mandel_apple2.a2 examples/mandelbrot_6502_apple2.c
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
    volatile unsigned char *sw_txtclr = (volatile unsigned char *)0xC050;
    volatile unsigned char *sw_mixclr = (volatile unsigned char *)0xC052;
    volatile unsigned char *sw_page1  = (volatile unsigned char *)0xC054;
    volatile unsigned char *sw_hires  = (volatile unsigned char *)0xC057;
    volatile unsigned char *hires     = (volatile unsigned char *)0x2000;

    *sw_txtclr = 0;
    *sw_mixclr = 0;
    *sw_page1  = 0;
    *sw_hires  = 0;

    int third = 0;
    while (third < 3) {
        int yc = 0;
        while (yc < 8) {
            int yl = 0;
            while (yl < 8) {
                int y = third * 64 + (yc << 3) + yl;
                int cy = -60 + ((y * 5) >> 3);
                int row_off = (yl << 10) + (yc << 7) + third * 40;
                int bx = 0;
                while (bx < 40) {
                    int byte_val = 0;
                    int bit = 0;
                    int mask = 1;
                    while (bit < 7) {
                        int x = bx * 7 + bit;
                        int cx = -140 + ((x * 5) >> 3);
                        int it = mandel_iter(cx, cy);
                        if (it == 16 || (it & 1) == 0) {
                            byte_val = byte_val | mask;
                        }
                        mask = mask << 1;
                        bit = bit + 1;
                    }
                    hires[row_off + bx] = (unsigned char)byte_val;
                    bx = bx + 1;
                }
                yl = yl + 1;
            }
            yc = yc + 1;
        }
        third = third + 1;
    }

    while (1) {}
    return 0;
}
