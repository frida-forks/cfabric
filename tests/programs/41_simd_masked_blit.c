/* Differential test for the 128-bit masked-blit template (V8).
 *
 * The hot loop of a 2D blit is a byte-wise conditional select through two
 * pointers:
 *     *dst = *src ? (*src | mask) : *dst;   src += ss;  dst += sd;
 * The vectorizer runs it 16 bytes at a time when both steps are +1 and the
 * destination does not overlap the source from above, and otherwise falls
 * back to the scalar loop.  Every path must agree with the plain C loop, so
 * this test covers: widths that are a multiple of the vector size, widths
 * with a remainder, widths shorter than one vector, both select forms,
 * hflip (src step -1), and an in-place blit with overlapping buffers.
 */
#include <stdio.h>

#define W 64
#define H 8

static unsigned char A[W * H], B[W * H];

static unsigned hsum(const unsigned char *p, int n, unsigned h) {
    for (int i = 0; i < n; i++) h = h * 31u + p[i];
    return h;
}

/* *dst = *src ? *src : *dst;  (copy-through with transparency) */
static void blit(int w0, int h0, int sstep) {
    int w = w0, h = h0;
    unsigned char *s = B;
    unsigned char *d = A;
    int ss = sstep, sd = 1;
    int y, x;
    for (y = 0; y != h; ++y) {
        for (x = 0; x != w; ++x) {
            *d = *s ? *s : *d;
            s += ss;
            d += sd;
        }
        d += W - w;
        s += H;
    }
}

/* *dst = *src ? mk : *dst;  (constant-colour blit) */
static void maskblit(int w0, int h0, unsigned char mk) {
    int w = w0, h = h0;
    unsigned char *s = B;
    unsigned char *d = A;
    int ss = 1, sd = 1;
    int y, x;
    for (y = 0; y != h; ++y) {
        for (x = 0; x != w; ++x) {
            *d = *s ? mk : *d;
            s += ss;
            d += sd;
        }
        d += W - w;
        s += H;
    }
}

/* In-place blit inside A: dst above src by off_d-off_s exercises the
 * overlap guard (gap < 16 falls back, gap >= 16 vectorizes). */
static void selfblit(int off_d, int off_s, int w0) {
    int w = w0;
    unsigned char *s = A + off_s;
    unsigned char *d = A + off_d;
    int ss = 1, sd = 1;
    int x;
    for (x = 0; x != w; ++x) {
        *d = *s ? *s : *d;
        s += ss;
        d += sd;
    }
}

int main(void) {
    unsigned seed = 999;
    for (int i = 0; i < W * H; i++) {
        seed = seed * 1103515245u + 12345u;
        A[i] = (unsigned char)(seed >> 16);
        seed = seed * 1103515245u + 12345u;
        B[i] = (unsigned char)((seed >> 16) % 4 == 0 ? 0 : (seed >> 9));
    }

    unsigned h = 1;
    blit(16, 5, 1);          h = hsum(A, W * H, h);
    maskblit(21, 3, 0xA5);   h = hsum(A, W * H, h);
    blit(7, 4, 1);          h = hsum(A, W * H, h);
    maskblit(32, 2, 0x3C);   h = hsum(A, W * H, h);
    blit(16, 3, -1);        h = hsum(A, W * H, h);
    blit(16, 3, 1);         h = hsum(A, W * H, h);
    selfblit(100, 90, 16);   h = hsum(A, W * H, h);
    selfblit(100, 80, 16);   h = hsum(A, W * H, h);

    printf("%u\n", h);
    return 0;
}
