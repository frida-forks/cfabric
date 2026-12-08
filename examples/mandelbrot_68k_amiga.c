/* ============================================================================
 * Commodore Amiga Full-Color Mandelbrot (320x200, 32 colors, 5 bitplanes OCS/ECS)
 * Compile: ./cfabric --arch=68000 -o build/68k/mandel_amiga.adf examples/mandelbrot_68k_amiga.c
 * ============================================================================ */
#include <stdint.h>

int main(void) {
    volatile uint16_t *custom = (volatile uint16_t *)0x00DFF000u;
    volatile uint32_t *custom32 = (volatile uint32_t *)0x00DFF000u;

    /* Disable all interrupts & DMA while configuring Copper + bitplanes */
    custom[0x09A / 2] = 0x7FFFu; /* INTENA */
    custom[0x096 / 2] = 0x07FFu; /* DMACON */

    /* Clear 5 bitplanes (5 * 8000 = 40000 bytes = 10000 longs) at 0x00040000 */
    volatile uint32_t *bpl_clr = (volatile uint32_t *)0x00040000u;
    for (int i = 0; i < 10000; i++) bpl_clr[i] = 0u;

    /* Build Copper list at 0x0003F000 to load BPL1PT..BPL5PT every frame */
    volatile uint16_t *cop = (volatile uint16_t *)0x0003F000u;
    int ci = 0;
    for (int p = 0; p < 5; p++) {
        uint32_t addr = 0x00040000u + (uint32_t)(p * 8000);
        uint16_t reg_hi = (uint16_t)(0x00E0u + p * 4u);
        uint16_t reg_lo = (uint16_t)(0x00E2u + p * 4u);
        cop[ci++] = reg_hi;
        cop[ci++] = (uint16_t)(addr >> 16);
        cop[ci++] = reg_lo;
        cop[ci++] = (uint16_t)(addr & 0xFFFFu);
    }
    cop[ci++] = 0xFFFFu;
    cop[ci++] = 0xFFFEu;

    /* Configure 320x200 32-color (5 bitplanes) display */
    custom[0x100 / 2] = 0x5200u; /* BPLCON0: 5 bitplanes, COLOR=1 */
    custom[0x102 / 2] = 0x0000u; /* BPLCON1 */
    custom[0x104 / 2] = 0x0000u; /* BPLCON2 */
    custom[0x108 / 2] = 0x0000u; /* BPL1MOD */
    custom[0x10A / 2] = 0x0000u; /* BPL2MOD */
    custom[0x08E / 2] = 0x2C81u; /* DIWSTRT */
    custom[0x090 / 2] = 0xF4C1u; /* DIWSTOP */
    custom[0x092 / 2] = 0x0038u; /* DDFSTRT */
    custom[0x094 / 2] = 0x00D0u; /* DDFSTOP */

    /* 32-color RGB444 palette: COLOR00 = black, COLOR01..31 = smooth spectrum */
    static const uint16_t pal[32] = {
        0x0000, 0x0005, 0x0009, 0x000D, 0x002F, 0x005F, 0x009F, 0x00DF,
        0x00FB, 0x00F6, 0x00F1, 0x03F0, 0x07F0, 0x0BF0, 0x0FF0, 0x0FD0,
        0x0FA0, 0x0F70, 0x0F30, 0x0F00, 0x0F04, 0x0F08, 0x0F0C, 0x0E0F,
        0x0A0F, 0x062F, 0x045F, 0x069F, 0x08DF, 0x0BFF, 0x0EFF, 0x0FFF
    };
    for (int c = 0; c < 32; c++) {
        custom[(0x180 / 2) + c] = pal[c];
    }

    /* Start Copper + Bitplane DMA */
    custom32[0x080 / 4] = 0x0003F000u; /* COP1LC */
    custom[0x088 / 2]   = 0x0000u;     /* COPJMP1 */
    custom[0x096 / 2]   = 0x8380u;     /* DMACON: SET | DMAEN | BPLEN | COPEN */

    volatile uint16_t *p0_buf = (volatile uint16_t *)(0x00040000u);
    volatile uint16_t *p1_buf = (volatile uint16_t *)(0x00040000u + 8000u);
    volatile uint16_t *p2_buf = (volatile uint16_t *)(0x00040000u + 16000u);
    volatile uint16_t *p3_buf = (volatile uint16_t *)(0x00040000u + 24000u);
    volatile uint16_t *p4_buf = (volatile uint16_t *)(0x00040000u + 32000u);

    /* Q12 fixed-point: 1.0 = 4096 */
    int32_t cx0 = -9011; /* -2.20 */
    int32_t cy0 = -5120; /* -1.25 */
    int32_t dx  = 40;
    int32_t dy  = 51;

    for (int y = 0; y < 100; y++) {
        int32_t cy = cy0 + y * dy;
        int top_row = y * 20;
        int bot_row = (199 - y) * 20;
        for (int wx = 0; wx < 20; wx++) {
            uint16_t m0 = 0, m1 = 0, m2 = 0, m3 = 0, m4 = 0;
            int base_x = wx * 16;
            for (int px = 0; px < 16; px++) {
                int32_t cx = cx0 + (base_x + px) * dx;
                int32_t zx = 0, zy = 0;
                int iter = 0;
                while (iter < 31) {
                    int32_t zx2 = (zx * zx) >> 12;
                    int32_t zy2 = (zy * zy) >> 12;
                    if (zx2 + zy2 > 16384) break;
                    int32_t nzx = zx2 - zy2 + cx;
                    zy = ((zx * zy) >> 11) + cy;
                    zx = nzx;
                    iter++;
                }
                if (iter < 31) {
                    int c = 1 + iter;
                    uint16_t bit = (uint16_t)(1u << (15 - px));
                    if (c & 1)  m0 |= bit;
                    if (c & 2)  m1 |= bit;
                    if (c & 4)  m2 |= bit;
                    if (c & 8)  m3 |= bit;
                    if (c & 16) m4 |= bit;
                }
            }
            int wt = top_row + wx;
            int wb = bot_row + wx;
            p0_buf[wt] = m0; p0_buf[wb] = m0;
            p1_buf[wt] = m1; p1_buf[wb] = m1;
            p2_buf[wt] = m2; p2_buf[wb] = m2;
            p3_buf[wt] = m3; p3_buf[wb] = m3;
            p4_buf[wt] = m4; p4_buf[wb] = m4;
        }
    }

    for (;;) {}
    return 0;
}
