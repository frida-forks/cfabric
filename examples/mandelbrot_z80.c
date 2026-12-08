/* ============================================================================
 * 16-bit Fixed-Point (Q8.8) Mandelbrot for Z80
 *   - CP/M (ASCII):   ./cfabric --arch=z80 -DTARGET_CPM -o mandel.com examples/mandelbrot_z80.c
 *   - ZX Spectrum:    ./cfabric --arch=z80 -DTARGET_SPECTRUM -o mandel.bin examples/mandelbrot_z80.c
 *   - MSX:            ./cfabric --arch=z80 -DTARGET_MSX -o mandel.bin examples/mandelbrot_z80.c
 * ============================================================================ */

static int mandel_iter(int cx, int cy) {
    int x = 0;
    int y = 0;
    int iter = 0;
    while (iter < 16) {
        int xx = (x * x) >> 8;
        int yy = (y * y) >> 8;
        if (xx + yy > 1024) break; /* 4.0 in Q8.8 */
        int xy = (x * y) >> 7;
        x = xx - yy + cx;
        y = xy + cy;
        iter = iter + 1;
    }
    return iter;
}

int main(void) {
    /* 32x24 grid over [-2.0, 1.0] x [-1.2, 1.2] in Q8.8 */
    int py = 0;
    int total = 0;
    while (py < 24) {
        int cy = -307 + py * 26;
        int px = 0;
        while (px < 32) {
            int cx = -512 + px * 24;
            total = total + mandel_iter(cx, cy);
            px = px + 1;
        }
        py = py + 1;
    }
    return total;
}
