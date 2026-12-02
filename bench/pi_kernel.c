/* ============================================================================
 * π hex digits via BBP, using only integer arithmetic.
 *
 * digit n (0 = first hex digit after the point) is the fractional part of
 * 16^n * pi computed as fixed-point sums with scale 2^32. No FP64 is used, so
 * the exact same source runs on the CPU JIT and on Metal (where double would
 * otherwise be lowered to float).
 *
 * Compile as native C (CPU) or with --gpu=metal --gpu-kernel=k (GPU).
 * -DPI_SERIAL=1 makes the GPU kernel loop over the whole batch in one thread;
 * otherwise one GPU thread computes one digit in the batch.
 * ============================================================================ */
#include <stdlib.h>  /* declares __cf_tid() in GPU builds */

#define PI_HEX_CAP 65536u

static unsigned char g_hex[PI_HEX_CAP];
static uint32_t g_start;
static uint32_t g_count;

static uint64_t pi_powmod16(uint64_t e, uint64_t m) {
    uint64_t r = 1u % m;
    uint64_t b = 16u % m;
    while (e) {
        if (e & 1u) r = (r * b) % m;
        b = (b * b) % m;
        e = e / 2u;
    }
    return r;
}

static uint32_t pi_digit(uint64_t n) {
    int64_t sum = 0;
    uint64_t k;
    /* k = 0..n: 16^(n-k) mod (8k+j) divided by (8k+j). */
    for (k = 0; k <= n; k++) {
        uint64_t d1 = 8u * k + 1u, d4 = 8u * k + 4u;
        uint64_t d5 = 8u * k + 5u, d6 = 8u * k + 6u;
        uint64_t p = n - k;
        sum += 4 * (int64_t)((pi_powmod16(p, d1) << 32) / d1);
        sum -= 2 * (int64_t)((pi_powmod16(p, d4) << 32) / d4);
        sum -=     (int64_t)((pi_powmod16(p, d5) << 32) / d5);
        sum -=     (int64_t)((pi_powmod16(p, d6) << 32) / d6);
    }
    /* Tail k = n+1..: 1 / ((8k+j) * 16^(k-n)), converges after a few terms.
     * Shifts are constant so the GPU emitter can use LSR_IMM. */
#define PI_TAIL(J, SH) do {                                                   \
        uint64_t kk = n + (J);                                                \
        sum += 4 * (int64_t)(((1ULL << 32) / (8u * kk + 1u)) >> (SH));        \
        sum -= 2 * (int64_t)(((1ULL << 32) / (8u * kk + 4u)) >> (SH));        \
        sum -=     (int64_t)(((1ULL << 32) / (8u * kk + 5u)) >> (SH));        \
        sum -=     (int64_t)(((1ULL << 32) / (8u * kk + 6u)) >> (SH));        \
    } while (0)
    PI_TAIL(1, 4);  PI_TAIL(2, 8);   PI_TAIL(3, 12);  PI_TAIL(4, 16);
    PI_TAIL(5, 20); PI_TAIL(6, 24);  PI_TAIL(7, 28);  PI_TAIL(8, 32);
    PI_TAIL(9, 36); PI_TAIL(10, 40); PI_TAIL(11, 44); PI_TAIL(12, 48);
#undef PI_TAIL
    /* Fixed-point fractional part, times 16, keep the top 4 bits. */
    return (uint32_t)(((uint64_t)sum >> 28) & 15u);
}

int k(void) {
#if defined(__CF_GPU__) && !defined(PI_SERIAL)
    /* One digit per GPU thread. */
    uint32_t d = g_start + (uint32_t)__cf_tid();
    if (d < g_start + g_count) g_hex[d] = (unsigned char)pi_digit(d);
#else
    /* CPU (serial or CFabric --parallel) and single-threaded GPU variant. */
    for (uint32_t d = g_start; d < g_start + g_count; d++)
        g_hex[d] = (unsigned char)pi_digit(d);
#endif
    return (int)g_hex[g_start];
}
