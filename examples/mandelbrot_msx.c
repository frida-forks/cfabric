/* ============================================================================
 * MSX1 Mandelbrot (TMS9918 VDP ports 0x98 data, 0x99 control)
 *   ./cfabric --arch=z80 -o mandel_msx.rom examples/mandelbrot_msx.c
 * ============================================================================ */

void outp(int port, int val);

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

static int char_for_iter(int it) {
    if (it >= 16) return '#';
    if (it >= 12) return '*';
    if (it >= 8)  return '+';
    if (it >= 4)  return ':';
    if (it >= 2)  return '.';
    return ' ';
}

static void vdp_set_addr(int addr) {
    outp(0x99, addr & 0xff);
    outp(0x99, ((addr >> 8) & 0x3f) | 0x40);
}

int main(void) {
    /* Set VDP R#2 = 2 (name table at 0x0800), R#4 = 0 (pattern table at 0x0000) */
    outp(0x99, 0x02);
    outp(0x99, 0x82);
    outp(0x99, 0x00);
    outp(0x99, 0x84);
    /* Set VDP write address = 0x0800 */
    outp(0x99, 0x00);
    outp(0x99, 0x48);
    int py = 0;
    while (py < 24) {
        int cy = -84 + py * 7;
        int px = 0;
        while (px < 40) {
            int cx = -128 + px * 5;
            outp(0x98, char_for_iter(mandel_iter(cx, cy)));
            px = px + 1;
        }
        py = py + 1;
    }
    return 0;
}
