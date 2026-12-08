/*
 * LU Decomposition & Linear System Solver (Ax = b)
 *
 * Source: https://github.com/AllAlgorithms/c
 * Upstream file: algorithms/lu_decomposition.c
 * License: MIT (see LICENSE in this directory)
 *
 * Adapted for CFabric: diagonally dominant dense double matrix (SIZE=112)
 * so LU decomposition is well-conditioned without pivoting, plus
 * <checksum> <ms> output.
 */

#include <math.h>
#include <stdio.h>
#include <time.h>

#define SIZE 112

static double A_mat[SIZE][SIZE];
static double L_mat[SIZE][SIZE];
static double U_mat[SIZE][SIZE];
static double b_vec[SIZE];
static double x_vec[SIZE];
static double y_vec[SIZE];
static double Ax_vec[SIZE];
static double res_vec[SIZE];

static double now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec * 1e-6;
}

static double VectorNorm(const double v[SIZE]) {
    double sum = 0.0;
    for (int i = 0; i < SIZE; i++) {
        sum += v[i] * v[i];
    }
    return sqrt(sum);
}

static void SubtractVector(const double a[SIZE], const double b[SIZE], double c[SIZE]) {
    for (int i = 0; i < SIZE; i++) {
        c[i] = a[i] - b[i];
    }
}

static void MatrixVector(const double S[SIZE][SIZE], const double X[SIZE], double Y[SIZE]) {
    for (int i = 0; i < SIZE; i++) {
        double acc = 0.0;
        for (int j = 0; j < SIZE; j++) {
            acc += S[i][j] * X[j];
        }
        Y[i] = acc;
    }
}

static void ForwardSubst(const double l[SIZE][SIZE], const double b[SIZE], double y[SIZE]) {
    y[0] = b[0] / l[0][0];
    for (int i = 1; i < SIZE; i++) {
        double sum = b[i];
        for (int j = 0; j < i; j++) {
            sum -= l[i][j] * y[j];
        }
        y[i] = sum / l[i][i];
    }
}

static void BackwardSubst(const double U[SIZE][SIZE], const double b[SIZE], double x[SIZE]) {
    x[SIZE - 1] = b[SIZE - 1] / U[SIZE - 1][SIZE - 1];
    for (int i = SIZE - 2; i >= 0; i--) {
        double sum = b[i];
        for (int j = i + 1; j < SIZE; j++) {
            sum -= U[i][j] * x[j];
        }
        x[i] = sum / U[i][i];
    }
}

static void LUDecomposition(const double A[SIZE][SIZE], double l[SIZE][SIZE], double u[SIZE][SIZE]) {
    for (int k = 0; k < SIZE; k++) {
        l[k][k] = 1.0;
        double sum = 0.0;
        for (int s = 0; s < k; s++) {
            sum += l[k][s] * u[s][k];
        }
        u[k][k] = (A[k][k] - sum) / l[k][k];
        for (int i = k + 1; i < SIZE; i++) {
            sum = 0.0;
            for (int s = 0; s < k; s++) {
                sum += l[k][s] * u[s][i];
            }
            u[k][i] = (A[k][i] - sum) / l[k][k];
        }
        for (int i = k + 1; i < SIZE; i++) {
            sum = 0.0;
            for (int s = 0; s < k; s++) {
                sum += l[i][s] * u[s][k];
            }
            l[i][k] = (A[i][k] - sum) / u[k][k];
        }
    }
}

static void SolveLU(const double L[SIZE][SIZE], const double U[SIZE][SIZE],
                    const double b[SIZE], double x[SIZE]) {
    ForwardSubst(L, b, y_vec);
    BackwardSubst(U, y_vec, x);
}

int main(void) {
    unsigned int rng = 0x243F6A88u;
    for (int i = 0; i < SIZE; i++) {
        double row_sum = 0.0;
        for (int j = 0; j < SIZE; j++) {
            if (i != j) {
                rng = rng * 1664525u + 1013904223u;
                double v = ((double)((rng >> 16) & 1023u) - 512.0) / 512.0;
                A_mat[i][j] = v;
                row_sum += fabs(v);
            }
        }
        A_mat[i][i] = row_sum + 2.0;
        b_vec[i] = (double)(i + 1) * 0.5;
    }

    double t0 = now_ms();
    double acc = 0.0;
    for (int rep = 0; rep < 10; rep++) {
        A_mat[0][0] += 0.01;
        LUDecomposition(A_mat, L_mat, U_mat);
        SolveLU(L_mat, U_mat, b_vec, x_vec);
        MatrixVector(A_mat, x_vec, Ax_vec);
        SubtractVector(Ax_vec, b_vec, res_vec);
        acc += x_vec[rep % SIZE] + VectorNorm(res_vec);
    }
    double elapsed = now_ms() - t0;

    printf("%.6f %.3f\n", acc, elapsed);
    return 0;
}
