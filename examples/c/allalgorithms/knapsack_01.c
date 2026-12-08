/*
 * 0-1 Knapsack (Dynamic Programming)
 *
 * Source: https://github.com/AllAlgorithms/c
 * Upstream file: algorithms/dynamic-programming/0-1-knapsack.c
 * License: MIT (see LICENSE in this directory)
 *
 * Adapted for CFabric: deterministic workload, heap-allocated DP table,
 * and <checksum> <ms> output for differential testing against Clang -O3.
 */

#include <stdio.h>
#include <stdlib.h>
#include <time.h>

static double now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec * 1e-6;
}

static int max_int(int a, int b) {
    return (a > b) ? a : b;
}

/* Returns the maximum value that can be put in a knapsack of capacity W */
static int knapsack(int W, const int *wt, const int *val, int n, int *K) {
    int stride = W + 1;
    for (int i = 0; i <= n; i++) {
        int *row = K + i * stride;
        int *prev = K + (i - 1) * stride;
        for (int w = 0; w <= W; w++) {
            if (i == 0 || w == 0) {
                row[w] = 0;
            } else if (wt[i - 1] <= w) {
                row[w] = max_int(val[i - 1] + prev[w - wt[i - 1]], prev[w]);
            } else {
                row[w] = prev[w];
            }
        }
    }
    return K[n * stride + W];
}

int main(void) {
    const int n = 400;
    const int W = 4000;
    int *wt = (int *)malloc((size_t)n * sizeof(int));
    int *val = (int *)malloc((size_t)n * sizeof(int));
    int *K = (int *)malloc((size_t)(n + 1) * (size_t)(W + 1) * sizeof(int));

    unsigned int rng = 0x12345678u;
    for (int i = 0; i < n; i++) {
        rng = rng * 1664525u + 1013904223u;
        wt[i] = (int)((rng >> 16) % 80u) + 1;
        rng = rng * 1664525u + 1013904223u;
        val[i] = (int)((rng >> 16) % 200u) + 10;
    }

    double t0 = now_ms();
    long long checksum = 0;
    for (int rep = 0; rep < 4; rep++) {
        checksum += (long long)knapsack(W - rep * 17, wt, val, n, K);
    }
    double elapsed = now_ms() - t0;

    printf("%lld %.3f\n", checksum, elapsed);

    free(K);
    free(val);
    free(wt);
    return 0;
}
