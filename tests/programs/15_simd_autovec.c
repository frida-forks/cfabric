/* Differential test for Brick #5: 128-bit SIMD IR (NEON & SSE2/SSE4.1) Auto-Vectorizer
 * Exercises V1 (fill), V2 (copy + overlap guard), V3 (in-place |=, +=, *=),
 * V4 (SAXPY f32/f64), V5 (sum & dot i32/i64/f32/f64) with odd lengths + global arrays.
 */
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>

static int64_t G_A[131];
static int64_t G_B[131];

static int32_t dot_i32(const int32_t *a, const int32_t *b, int n) {
    int32_t s = 0;
    for (int i = 0; i < n; i++) s += a[i] * b[i];
    return s;
}

static double dot_f64(const double *a, const double *b, int n) {
    double s = 0.0;
    for (int i = 0; i < n; i++) s += a[i] * b[i];
    return s;
}

static float saxpy_f32(float a, const float *x, float *y, int n) {
    for (int i = 0; i < n; i++) y[i] += a * x[i];
    float s = 0.0f;
    for (int i = 0; i < n; i++) s += y[i];
    return s;
}

static double saxpy_f64(double a, const double *x, double *y, int n) {
    for (int i = 0; i < n; i++) y[i] += a * x[i];
    double s = 0.0;
    for (int i = 0; i < n; i++) s += y[i];
    return s;
}

static void copy_overlap_test(int32_t *buf, int n) {
    /* Overlapping forward copy: dst = buf + 2, src = buf -> alias guard must preserve exact scalar semantics! */
    int32_t *dst = buf + 2;
    int32_t *src = buf;
    for (int i = 0; i < n; i++) dst[i] = src[i];
}

int main(void) {
    /* V1: byte & global int64 fills */
    uint8_t bytes[137];
    for (int i = 0; i < 137; i++) bytes[i] = 7;
    int64_t bsum = 0;
    for (int i = 0; i < 137; i++) bsum += bytes[i];

    for (int i = 0; i < 131; i++) G_A[i] = 0x105;
    for (int i = 0; i < 131; i++) G_B[i] = G_A[i];
    for (int i = 0; i < 131; i++) G_A[i] = 0x20A;
    for (int i = 0; i < 131; i++) G_B[i] |= G_A[i];
    int64_t gsum = 0;
    for (int i = 0; i < 131; i++) gsum += G_B[i];

    /* V2/V3/V5: int32 copy, +=, *=, dot, overlap safety */
    int32_t ia[103], ib[103], ic[103];
    for (int i = 0; i < 103; i++) { ia[i] = i * 3 - 50; ib[i] = (i & 7) - 3; }
    for (int i = 0; i < 103; i++) ic[i] = ia[i];
    for (int i = 0; i < 103; i++) ic[i] += ib[i];
    for (int i = 0; i < 103; i++) ic[i] *= ib[i];
    int32_t isum = 0;
    for (int i = 0; i < 103; i++) isum += ic[i];
    int32_t idot = dot_i32(ia, ib, 103);

    int32_t ov[40];
    for (int i = 0; i < 40; i++) ov[i] = i + 1;
    copy_overlap_test(ov, 36);
    int32_t ov_chk = ov[0] + ov[1] + ov[10] + ov[25] + ov[37];

    /* V4/V5: f32 & f64 SAXPY & dot */
    float fx[67], fy[67];
    double dx[67], dy[67];
    for (int i = 0; i < 67; i++) {
        fx[i] = (float)(i - 30) * 0.25f;
        fy[i] = (float)(i & 15) * 0.5f;
        dx[i] = (double)(i - 30) * 0.125;
        dy[i] = (double)(i & 15) * 0.25;
    }
    float  sf32 = saxpy_f32(1.5f, fx, fy, 67);
    double sf64 = saxpy_f64(2.25, dx, dy, 67);
    double df64 = dot_f64(dx, dy, 67);

    printf("bsum=%lld gsum=%lld isum=%d idot=%d ov=%d sf32=%.3f sf64=%.4f df64=%.4f\n",
           (long long)bsum, (long long)gsum, isum, idot, ov_chk, (double)sf32, sf64, df64);
    return 0;
}
