/* ============================================================================
 * Commodore 64 VIC-II 320x200 Hi-Res Bitmap Mandelbrot (6502)
 *   - $0400..$07E7: Screen RAM color attributes (0x10 = white on black)
 *   - $2000..$3FFF: VIC-II Bitmap RAM (320x200, 1 bpp, MSB = leftmost)
 *   ./cfabric --arch=6502 -o mandel_c64.prg examples/mandelbrot_6502_c64.c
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
    volatile unsigned char *vic_d011 = (volatile unsigned char *)0xD011;
    volatile unsigned char *vic_d018 = (volatile unsigned char *)0xD018;
    volatile unsigned char *vic_d020 = (volatile unsigned char *)0xD020;
    volatile unsigned char *vic_d021 = (volatile unsigned char *)0xD021;
    volatile unsigned char *screen = (volatile unsigned char *)0x0400;
    volatile unsigned char *bitmap = (volatile unsigned char *)0x2000;

    *vic_d020 = 0x00; /* black border */
    *vic_d021 = 0x00; /* black background */
    *vic_d011 = 0x3B; /* enable bitmap mode, 25 rows */
    *vic_d018 = 0x18; /* screen at $0400, bitmap at $2000 */

    int i = 0;
    while (i < 1000) {
        screen[i] = 0x10; /* white foreground, black background */
        i = i + 1;
    }

    int cy_cell = 0;
    while (cy_cell < 25) {
        int line = 0;
        while (line < 8) {
            int y = (cy_cell << 3) + line;
            int cy = -62 + ((y * 5) >> 3);
            int row_base = cy_cell * 320 + line;
            int cx_cell = 0;
            while (cx_cell < 40) {
                int byte_val = 0;
                int bit = 0;
                int mask = 128;
                while (bit < 8) {
                    int x = (cx_cell << 3) + bit;
                    int cx = -150 + ((x * 5) >> 3);
                    int it = mandel_iter(cx, cy);
                    if (it == 16 || (it & 1) == 0) {
                        byte_val = byte_val | mask;
                    }
                    mask = mask >> 1;
                    bit = bit + 1;
                }
                bitmap[row_base + (cx_cell << 3)] = (unsigned char)byte_val;
                cx_cell = cx_cell + 1;
            }
            line = line + 1;
        }
        cy_cell = cy_cell + 1;
    }

    while (1) {}
    return 0;
}
