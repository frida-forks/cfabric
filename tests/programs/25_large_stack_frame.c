#include <stdio.h>

/* A stack frame larger than 4095 bytes.
 *
 * ADD/SUB (immediate) encodes register 31 as SP, while ADD/SUB (shifted
 * register) encodes it as XZR.  The emitter used to fall back to the shifted
 * form for frames that do not fit a 12-bit immediate, which produced
 * `neg xzr, x16` in the prologue and `add xzr, xzr, x16` in the epilogue:
 * SP was never moved, so the frame was never allocated and the function wrote
 * its locals over its caller's stack.  It is symmetric, so the function still
 * returned -- it just corrupted whatever was above SP, which is why this needs
 * a test that *checks values* rather than one that only compiles.
 *
 * Each array below is used at both ends and the totals are printed, so a
 * misallocated frame changes the output. */

static int checksum_chain(int n) {
    int total = 0;
    /* 5000 > 4095, so this frame is built from two immediate-form SUBs. */
    char a[5000];
    for (int i = 0; i < 5000; i++) a[i] = (char)((i * 7 + n) & 0x7F);
    for (int i = 0; i < 5000; i += 251) total += a[i];
    return total;
}

/* A large frame next to live locals: the frame must not land on them. */
static int frame_vs_locals(int seed) {
    int before[64];
    char big[4200];
    int after[64];
    for (int i = 0; i < 64; i++) { before[i] = seed + i; after[i] = seed - i; }
    for (int i = 0; i < 4200; i++) big[i] = (char)(i ^ seed);
    int sum = 0;
    for (int i = 0; i < 64; i++) sum += before[i] + after[i];
    for (int i = 0; i < 4200; i += 97) sum += (unsigned char)big[i];
    return sum;
}

/* The array lives in a nested block, so slot allocation and the frame size are
 * computed from a block scope rather than the function scope. */
static int nested_block(int n) {
    int total = 0;
    for (int i = 0; i < n; i++) {
        unsigned char buf[3000];
        for (int j = 0; j < 3000; j++) buf[j] = (unsigned char)(i + j);
        total += buf[0] + buf[2999] + buf[11] + buf[22];
    }
    return total;
}

int main(void) {
    int a = checksum_chain(3);
    int b = frame_vs_locals(11);
    int c = nested_block(4);
    printf("chain=%d locals=%d nested=%d\n", a, b, c);
    printf("total=%d\n", a + b + c);
    return 0;
}
