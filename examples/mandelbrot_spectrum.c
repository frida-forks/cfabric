/* ============================================================================
 * ZX Spectrum 48K Mandelbrot (32x24 attribute blocks at 0x5800..0x5AFF)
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

static int attr_for_iter(int it) {
    /* ZX Spectrum attribute: bits 3..5 = PAPER color (0..7) */
    if (it >= 16) return 0x00; /* black */
    if (it >= 12) return 0x08; /* blue */
    if (it >= 8)  return 0x10; /* red */
    if (it >= 5)  return 0x18; /* magenta */
    if (it >= 3)  return 0x20; /* green */
    if (it >= 2)  return 0x28; /* cyan */
    return 0x38;               /* white */
}

int main(void) {
    volatile unsigned char *attr = (volatile unsigned char *)0x5800;
    int py = 0;
    while (py < 24) {
        int cy = -84 + py * 7;
        int px = 0;
        while (px < 32) {
            int cx = -132 + px * 6;
            int it = mandel_iter(cx, cy);
            attr[py * 32 + px] = (unsigned char)attr_for_iter(it);
            px = px + 1;
        }
        py = py + 1;
    }
    return 0;
}
