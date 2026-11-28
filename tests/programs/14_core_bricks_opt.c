/* Differential test for Core Bricks #1-#4:
 *   1. FP constant pool, fmov #imm8, fmin/fmax, early-return clamp, popcnt/ctz + BK loop
 *   2. General LICM & indexed base+inv strength reduction
 *   3. Selective inlining (out-ptr helpers) + associative recursion loopify (fib/fact/sum)
 *   4. Cross-BB dominating Load-CSE & non-aliasing Store-to-Load Forwarding
 */
#include <stdio.h>
#include <stdint.h>
#include <math.h>

static double clamp_ret(double v) {
    if (v < 0.0) return 0.0;
    if (v > 1.0) return 1.0;
    return v;
}

static int bk_pop64(uint64_t m) {
    int c = 0;
    while (m != 0) {
        m = m & (m - 1);
        c++;
    }
    return c;
}

static int bk_pop32(uint32_t m) {
    int c = 0;
    while (m != 0) {
        m = m & (m - 1);
        c++;
    }
    return c;
}

static int fib(int n) {
    if (n <= 1) return n;
    return fib(n - 1) + fib(n - 2);
}

static int64_t fact(int64_t n) {
    if (n <= 1) return 1;
    return n * fact(n - 1);
}

static int64_t sum_rec(const int64_t *a, int i, int n) {
    if (i >= n) return 0;
    return a[i] + sum_rec(a, i + 1, n);
}

static int out_helper(double x, double y, double *out_sum, int *out_flag) {
    double s = fmax(x, -1.5) + fmin(y, 2.5);
    *out_sum = s * 0.123456789 - 0.987654321;
    *out_flag = (s > 0.0) ? 7 : 3;
    return (s > 0.0);
}

static int64_t MAT[64];

static int64_t licm_sum(int rows, int cols, int64_t scale) {
    int64_t total = 0;
    for (int r = 0; r < rows; r++) {
        int base = r * cols;
        for (int rep = 0; rep < 3; rep++) {
            for (int c = 0; c < cols; c++) {
                total += MAT[base + c] * (scale + 1);
            }
        }
    }
    return total;
}

int main(void) {
    /* 1. FP clamp, fmin/fmax, literal pool */
    double cs = clamp_ret(-0.5) + clamp_ret(0.375) + clamp_ret(2.25);
    printf("clamp=%.6f fmm=%.6f\n", cs, fmin(3.14159265, 2.71828182) + fmax(-0.57735, -1.41421));

    /* 2. Bit ops & Brian Kernighan loop */
    uint64_t b64 = 0xF00DCAFE12345678ULL;
    printf("pop=%d,%d,%d,%d ctz=%d,%d\n",
           bk_pop64(b64), bk_pop32(0xFFFFFFFFu), bk_pop32(0x10101u),
           __builtin_popcountll(b64),
           __builtin_ctz(0x40), __builtin_ctzll(1ULL << 41));

    /* 3. Associative self-recursion loopify */
    int64_t arr[8] = { 3, 1, 4, 1, 5, 9, 2, 6 };
    printf("rec=%d,%lld,%lld\n", fib(15), (long long)fact(12), (long long)sum_rec(arr, 0, 8));

    /* 4. Selective inlining + non-aliasing Store-to-Load Forwarding */
    double os = 0.0;
    int of = 0;
    int ok = out_helper(1.25, 1.75, &os, &of);
    printf("out=%d,%.6f,%d\n", ok, os, of);

    /* 5. LICM + Dominating Load-CSE */
    for (int i = 0; i < 64; i++) MAT[i] = (int64_t)(i * 3 - 20);
    int64_t ls = licm_sum(8, 8, 5);
    int64_t dom = 0;
    for (int i = 0; i < 64; i++) {
        if (MAT[i] > 10) dom += MAT[i] * 2;
    }
    printf("licm=%lld dom=%lld\n", (long long)ls, (long long)dom);
    return 0;
}
