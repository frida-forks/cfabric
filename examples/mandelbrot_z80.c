/* ============================================================================
 * 16-bit Fixed-Point (Q4.6: 1.0 = 64, 4.0 = 256) Mandelbrot for Z80
 *   - CP/M (ASCII 72x23): ./cfabric --arch=z80 -o mandel.com examples/mandelbrot_z80.c
 * ============================================================================ */

int putchar(int c);

static int mandel_iter(int cx, int cy) {
    int x = 0;
    int y = 0;
    int iter = 0;
    while (iter < 24) {
        int xx = (x * x) >> 6;
        int yy = (y * y) >> 6;
        if (xx + yy > 256) break; /* 4.0 in Q4.6 */
        int xy = (x * y) >> 5;
        x = xx - yy + cx;
        y = xy + cy;
        iter = iter + 1;
    }
    return iter;
}

static void put_shade(int it) {
    if (it >= 24) { putchar(' '); return; }
    if (it >= 18) { putchar('@'); return; }
    if (it >= 14) { putchar('#'); return; }
    if (it >= 10) { putchar('*'); return; }
    if (it >= 7)  { putchar('+'); return; }
    if (it >= 5)  { putchar('='); return; }
    if (it >= 3)  { putchar(':'); return; }
    if (it >= 2)  { putchar('.'); return; }
    putchar(' ');
}

int main(void) {
    int py = 0;
    while (py < 23) {
        int cy = -77 + py * 7;
        int px = 0;
        while (px < 72) {
            int cx = -140 + px * 3;
            put_shade(mandel_iter(cx, cy));
            px = px + 1;
        }
        putchar(10);
        py = py + 1;
    }
    return 0;
}
