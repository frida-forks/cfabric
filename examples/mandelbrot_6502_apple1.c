/* ============================================================================
 * Apple I 40x22 ASCII Mandelbrot (6502, Wozmon ECHO $FFEF)
 *   ./cfabric --arch=6502 -o mandel_apple1.mon examples/mandelbrot_6502_apple1.c
 * ============================================================================ */

int putchar(int c);

static int mandel_iter(int cx, int cy) {
    int x = 0;
    int y = 0;
    int iter = 0;
    while (iter < 24) {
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
    while (py < 22) {
        int cy = -77 + py * 7;
        int px = 0;
        while (px < 40) {
            int cx = -140 + px * 5;
            put_shade(mandel_iter(cx, cy));
            px = px + 1;
        }
        putchar(13); /* Apple I CR newline */
        py = py + 1;
    }
    return 0;
}
