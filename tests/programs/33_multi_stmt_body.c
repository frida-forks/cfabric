/* Multiple independent statements in one loop body.
 *
 * This shape is worth pinning regardless of how it is compiled: an earlier
 * attempt to vectorise it by splitting the body into one loop per statement left
 * the induction variable at the bound, so every loop after the first ran zero
 * times and silently skipped its array - correct in the first array, totally
 * wrong in the second.  That split has been removed (it measured 0% and cost
 * 16% code size), but the shape must stay correct, and the runtime bound is the
 * case that broke. */
#include <stdio.h>

static double A[1000], B[1000], C[1000], D[1000];

int main(void) {
    int n = 500;
    for (int i = 0; i < 1000; i++) { B[i] = i; D[i] = i * 2; A[i] = -1.0; C[i] = -1.0; }

    /* Two independent copies in one body, runtime bound. */
    for (int k = 0; k < n; k++) { A[k] = B[k]; C[k] = D[k]; }

    double sa = 0.0, sc = 0.0;
    for (int i = 0; i < n; i++) { sa += A[i]; sc += C[i]; }
    printf("a=%.1f c=%.1f both=%.1f\n", sa, sc, sa + sc);

    /* Same shape with a constant bound and three statements. */
    for (int i = 0; i < 1000; i++) { A[i] = 0.0; C[i] = 0.0; B[i] = 0.0; }
    for (int k = 0; k < 81; k++) { A[k] = (double)k; C[k] = (double)(k * 3); }
    double t = 0.0;
    for (int i = 0; i < 81; i++) t += A[i] + C[i];
    printf("t=%.1f\n", t);
    return 0;
}
