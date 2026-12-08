/* ============================================================================
 * MSX1 Graphics 2 (Screen 2: 256x192, TMS9918A VDP) Mandelbrot
 *   - R#0=0x02 (M3=1), R#1=0xE2 (display on), R#2=0x06 (name=0x1800)
 *   - R#3=0xFF (color=0x2000, 6KB), R#4=0x03 (pattern=0x0000, 6KB)
 *   ./cfabric --arch=z80 -o mandel_msx.rom examples/mandelbrot_msx.c
 * ============================================================================ */

void outp(int port, int val);

static int mandel_iter(int cx, int cy) {
    int x = 0;
    int y = 0;
    int iter = 0;
    while (iter < 12) {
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
    /* Configure TMS9918A Graphics 2 (Screen 2) */
    outp(0x99, 0x02); outp(0x99, 0x80); /* R#0 = 0x02 (M3=1) */
    outp(0x99, 0xA2); outp(0x99, 0x81); /* R#1 = 0xA2 (display off during VRAM fill) */
    outp(0x99, 0x06); outp(0x99, 0x82); /* R#2 = 0x06 (Name = 0x1800) */
    outp(0x99, 0xFF); outp(0x99, 0x83); /* R#3 = 0xFF (Color = 0x2000) */
    outp(0x99, 0x03); outp(0x99, 0x84); /* R#4 = 0x03 (Pattern = 0x0000) */
    outp(0x99, 0x01); outp(0x99, 0x87); /* R#7 = 0x01 (Backdrop = black) */

    /* 1. Fill Name Table (0x1800..0x1AFF) with 0..255 x 3 */
    outp(0x99, 0x00); outp(0x99, 0x58);
    int i = 0;
    while (i < 768) {
        outp(0x98, i & 0xff);
        i = i + 1;
    }

    /* 2. Fill Color Table (0x2000..0x37FF) with 0xF1 (white fg, black bg) */
    outp(0x99, 0x00); outp(0x99, 0x60);
    i = 0;
    while (i < 6144) {
        outp(0x98, 0xF1);
        i = i + 1;
    }

    /* 3. Turn display ON, then stream 256x192 Mandelbrot into Pattern Table (0x0000..0x17FF) */
    outp(0x99, 0xE2); outp(0x99, 0x81); /* R#1 = 0xE2 (display on) */
    outp(0x99, 0x00); outp(0x99, 0x40);
    int ty = 0;
    while (ty < 24) {
        int bx = 0;
        while (bx < 32) {
            int yl = 0;
            while (yl < 8) {
                int y = ty * 8 + yl;
                int cy = -76 + ((y * 5) >> 3);
                int pat = 0;
                int mask = 128;
                int bit = 0;
                while (bit < 8) {
                    int x = (bx << 3) + bit;
                    int cx = -140 + ((x * 3) >> 2);
                    int it = mandel_iter(cx, cy);
                    if (it == 12 || (it & 1) == 0) {
                        pat = pat | mask;
                    }
                    mask = mask >> 1;
                    bit = bit + 1;
                }
                outp(0x98, pat);
                yl = yl + 1;
            }
            bx = bx + 1;
        }
        ty = ty + 1;
    }
    return 0;
}
