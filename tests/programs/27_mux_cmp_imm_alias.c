/* Regression: OP_MUX_CMP_IMM lost the true value when both it and the
 * destination were assigned RAX (a spilled constant), so `n < 252 ? 3 : 0`
 * always produced 0.  Register pressure from the live globals below is what
 * forces the true value to spill; the expected sums are checked by the
 * differential suite against clang.
 *
 * This shape is how the Game Boy PPU's `gb_stat_mode()` selected the render
 * path: a wrong 0 skipped every scanline render (the state hash still
 * matched, because rendering only writes the framebuffer). */
#include <stdio.h>
#include <stdint.h>

static uint16_t n;
static uint8_t g0 = 1, g1 = 2, g2 = 3, g3 = 4, g4 = 5, g5 = 6;
static uint8_t g6 = 7, g7 = 8, g8 = 9, g9 = 10, g10 = 11, g11 = 12;

static uint8_t pick(void) {
    uint8_t a = g0, b = g1, c = g2, d = g3, e = g4, f = g5;
    uint8_t h = g6, i = g7, j = g8, k = g9, l = g10, m = g11;
    uint8_t r = (n < 80) ? 2 : (n < 252) ? 3 : 0;
    return (uint8_t)(r + a + b + c + d + e + f + h + i + j + k + l + m);
}

int main(void) {
    const unsigned sum = 1 + 2 + 3 + 4 + 5 + 6 + 7 + 8 + 9 + 10 + 11 + 12;
    unsigned bad = 0;
    unsigned n_val;
    for (n_val = 0; n_val < 456; n_val++) {
        unsigned want;
        n = (uint16_t)n_val;
        want = sum + ((n_val < 80) ? 2 : (n_val < 252) ? 3 : 0);
        if (pick() != want) bad++;
    }
    printf("bad=%u\n", bad);
    return bad == 0 ? 0 : 1;
}
