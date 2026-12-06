/*
 * Matrix Multiplication (double, i-j-k loop order)
 *
 * Source: https://github.com/AllAlgorithms/c
 * Upstream file: algorithms/math/matrix-multiplication/matmul.c
 * License: MIT (see LICENSE in this directory)
 *
 * Adapted for CFabric: MAT_SIZE 50 -> 192; srand(time(NULL)) becomes an LCG so
 * the inputs are reproducible; MatrixMultiplication() keeps the upstream loop
 * order (the inner reduction walks second_mat[k][j] by column) with `sum`
 * as a double -- the upstream `int sum` truncated every partial product, which
 * is a no-op on these integer-valued inputs anyway; DisplayMatrix() becomes a
 * checksum.  The inputs are rand()%100 integers held in doubles, exactly as
 * upstream, so every partial sum is exact and the checksum cannot depend on
 * FMA contraction.  Prints <checksum> <ms>.
 */

#include <stdio.h>
#include <time.h>

#define MAT_SIZE 192
#define ROUNDS 12

static double first_mat[MAT_SIZE][MAT_SIZE];
static double second_mat[MAT_SIZE][MAT_SIZE];
static double multi_result[MAT_SIZE][MAT_SIZE];

static double now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec * 1e-6;
}

static void MatrixInitialisation(void) {
    unsigned int rng = 0x5EED1234u;
    for (int i = 0; i < MAT_SIZE; i++) {
        for (int j = 0; j < MAT_SIZE; j++) {
            rng = rng * 1664525u + 1013904223u;
            first_mat[i][j] = (double)((rng >> 16) % 100u);
            rng = rng * 1664525u + 1013904223u;
            second_mat[i][j] = (double)((rng >> 16) % 100u);
        }
    }
}

static void MatrixMultiplication(void) {
    for (int i = 0; i < MAT_SIZE; i++) {
        for (int j = 0; j < MAT_SIZE; j++) {
            double sum = 0.0;
            for (int k = 0; k < MAT_SIZE; k++) {
                sum = sum + first_mat[i][k] * second_mat[k][j];
            }
            multi_result[i][j] = sum;
        }
    }
}

int main(void) {
    MatrixInitialisation();

    double t0 = now_ms();
    long long checksum = 0;
    for (int round = 0; round < ROUNDS; round++) {
        /* Perturb one input per round so no round's product can be reused. */
        first_mat[round][round] += 1.0;
        second_mat[round][MAT_SIZE - 1 - round] -= 1.0;

        MatrixMultiplication();

        for (int i = 0; i < MAT_SIZE; i++)
            checksum += (long long)multi_result[i][i];
        checksum += (long long)multi_result[round][MAT_SIZE - 1 - round];
    }
    double elapsed = now_ms() - t0;

    printf("%lld %.3f\n", checksum, elapsed);
    return 0;
}
