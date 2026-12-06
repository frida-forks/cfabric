/* V6b SIMD template: shifted-index max/min relaxation.
 *
 *   dst[w] = max_int(c + src[w - k], src[w]);
 *
 * The shift k and the scalar addend c are loop-invariant locals.  The vector
 * loop processes 8 int32 lanes per iteration over both the shifted stream and
 * the compared stream, then an exact scalar remainder covers the tail.
 * RV64/wasm disable the template and must produce the same checksum. */
#include <stdio.h>

static int max_int(int a, int b) { return (a > b) ? a : b; }
static int min_int(int a, int b) { return (a < b) ? a : b; }

static int tab[3][96], wt[3], val[3];

int main(void) {
    const int W = 80;
    int wend = W + 1;
    wt[0] = 3; wt[1] = 0; wt[2] = 11;
    val[0] = 2; val[1] = 7; val[2] = 1;

    for (int i = 0; i < 3; i++) {
        int *dst = tab[i];
        if (i == 0) {
            for (int w = 0; w < wend; w++) dst[w] = 0;
        } else {
            int *src = tab[i - 1];
            int k = wt[i - 1], c = val[i - 1];
            for (int w = k; w < wend; w++)
                dst[w] = max_int(c + src[w - k], src[w]);
        }
    }

    /* Commutative addend, and the min variant, exercise the other matcher arm */
    int mtab[96], msrc[96];
    for (int w = 0; w < wend; w++) { msrc[w] = (w * 17) & 255; mtab[w] = 255; }
    int k2 = 5, c2 = 9;
    for (int w = k2; w < wend; w++)
        mtab[w] = max_int(msrc[w - k2] + c2, msrc[w]);
    int ntab[96];
    for (int w = 0; w < wend; w++) ntab[w] = 0;
    int k3 = 2, c3 = 220;
    for (int w = k3; w < wend; w++)
        ntab[w] = min_int(c3 + msrc[w - k3], msrc[w]);

    long long checksum = 0;
    for (int i = 0; i < 3; i++)
        for (int w = 0; w < wend; w++)
            checksum = checksum * 31 + tab[i][w];
    for (int w = 0; w < wend; w++)
        checksum = checksum * 31 + mtab[w] + ntab[w];
    printf("%lld\n", checksum);
    return 0;
}
