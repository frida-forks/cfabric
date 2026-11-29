#include <stdio.h>
#include <stdint.h>

/* Compare-and-branch immediates in the range 0x8000..0xFFFF are unsigned
 * 16-bit values. They used to be sign-extended on the if-conversion path
 * (netlist CMP_IMM) and in the RV64/Wasm branch emitters, which turned
 * `a < 0xC000u` into `a < 0xFFFFC000` and made every address classify as
 * "RAM". This is the Game Boy memory-map dispatch shape. */

static int classify16(uint16_t a) {
    if (a < 0x8000u) return 1;
    else if (a < 0xA000u) return 2;
    else if (a < 0xC000u) return 3;
    else if (a < 0xFE00u) return 4;
    return 5;
}

static int classify32(uint32_t a) {
    if (a < 0x8000u) return 1;
    return 5;
}

static uint32_t ternary(uint32_t a) {
    return (a < 0x8000u) ? 11u : 22u;
}

static int chain(uint32_t a) {
    int c;
    if (a < 0x8000u) c = 1;
    else if (a < 0xA000u) c = 2;
    else if (a < 0xC000u) c = 3;
    else c = 4;
    return c;
}

int main(void) {
    static const uint16_t vals[] = {
        0x0000, 0x7FFF, 0x8000, 0x9FFF, 0xA000, 0xBFFF,
        0xC000, 0xFDFF, 0xFE00, 0xFFFF
    };
    unsigned i;
    for (i = 0; i < sizeof(vals) / sizeof(vals[0]); i++)
        printf("%d", classify16(vals[i]));
    printf("\n");
    printf("%d %d %d %d\n", classify32(0x7FFFu), classify32(0x8000u),
           classify32(0xC000u), classify32(0xFFFFFFFFu));
    printf("%u %u %u\n", ternary(0x7FFFu), ternary(0x8000u), ternary(0xBFFFu));
    printf("%d %d %d %d\n", chain(0x7FFFu), chain(0x9000u),
           chain(0xB000u), chain(0xD000u));
    return 0;
}
