/* FP constant folding: binary ops, conversions, FCMP, sqrt/floor on
 * values the frontend cannot see through (locals written once, then read).
 * Differential vs clang on all targets; NaN/out-of-range inputs are excluded
 * (backend-defined), but +-0, inf and f32 precision are covered.
 */
#include <math.h>
#include <stdio.h>
#include <string.h>

static void show_f64(double v) {
    unsigned long long b = 0;
    memcpy(&b, &v, 8);
    printf("%llx\n", b);
}

int main(void) {
    double vd = 2.0, ve = 3.0;
    float vf = 2.5f, vg = 1.25f;
    int vi = 7;
    show_f64(vd + ve);   /* 5.0 */
    show_f64(vd * ve);   /* 6.0 */
    show_f64(ve - vd);   /* 1.0 */
    show_f64(ve / vd);   /* 1.5 */
    show_f64((double)(vf + vg));  /* 3.75 (f32 arith) */
    show_f64((double)(vf * vg));  /* 3.125 (f32 arith) */
    show_f64((double)vi);         /* ITOF 7.0 */
    show_f64((double)(float)vd);  /* F64->F32->F64 2.0 */
    show_f64((double)vf);         /* F32->F64 2.5 */
    printf("%d\n", (int)vd);      /* FTOI 2 */
    printf("%u\n", (unsigned)vd); /* FTOU 2 */
    printf("%d %d %d\n", vd < ve, vd == ve, vd != ve); /* FCMP folds */
    show_f64(sqrt(81.0));   /* 9.0 */
    show_f64(floor(4.7));   /* 4.0 */
    show_f64(fmin(2.0, 3.0)); /* 2.0 */
    show_f64(fmax(2.0, 3.0)); /* 3.0 */
    /* Signed-zero and inf semantics must survive the fold. */
    show_f64(0.0 + -0.0);   /* +0 */
    show_f64(-0.0 + -0.0);  /* -0 */
    show_f64(1.0 / 0.0);    /* +inf (frontend folds; oracle agrees) */
    show_f64(fmin(0.0, -0.0)); /* -0 */
    show_f64(fmax(0.0, -0.0)); /* +0 */
    float ff = (float)0.1 + (float)0.2; /* f32 precision, not double 0.3 */
    show_f64((double)ff);
    return 0;
}
