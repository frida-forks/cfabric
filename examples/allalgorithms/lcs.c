/*
 * Longest Common Subsequence (Dynamic Programming + Traceback)
 *
 * Source: https://github.com/AllAlgorithms/c
 * Upstream file: algorithms/dynamic-programming/lcs.c
 * License: MIT (see LICENSE in this directory)
 *
 * Adapted for CFabric: deterministic string generation (no interactive gets),
 * traceback checksum, and <checksum> <ms> output.
 */

#include <stdio.h>
#include <string.h>
#include <time.h>

#define MAX_LEN 900

static char x[MAX_LEN + 1];
static char y[MAX_LEN + 1];
static char b[MAX_LEN + 1][MAX_LEN + 1];
static int c[MAX_LEN + 1][MAX_LEN + 1];

static double now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec * 1e-6;
}

static unsigned int trace_lcs(int i, int j, unsigned int h) {
    if (i == 0 || j == 0) {
        return h;
    }
    if (b[i][j] == 'c') {
        h = trace_lcs(i - 1, j - 1, h);
        return h * 131u + (unsigned int)(unsigned char)x[i - 1];
    } else if (b[i][j] == 'u') {
        return trace_lcs(i - 1, j, h);
    } else {
        return trace_lcs(i, j - 1, h);
    }
}

static unsigned int lcs_length(int m, int n) {
    for (int i = 0; i <= m; i++) {
        c[i][0] = 0;
    }
    for (int j = 0; j <= n; j++) {
        c[0][j] = 0;
    }
    for (int i = 1; i <= m; i++) {
        for (int j = 1; j <= n; j++) {
            if (x[i - 1] == y[j - 1]) {
                c[i][j] = c[i - 1][j - 1] + 1;
                b[i][j] = 'c';
            } else if (c[i - 1][j] >= c[i][j - 1]) {
                c[i][j] = c[i - 1][j];
                b[i][j] = 'u';
            } else {
                c[i][j] = c[i][j - 1];
                b[i][j] = 'i';
            }
        }
    }
    unsigned int h = (unsigned int)c[m][n];
    return trace_lcs(m, n, h);
}

int main(void) {
    const int m = 850;
    const int n = 850;
    const char alphabet[4] = {'A', 'C', 'G', 'T'};

    unsigned int rng = 0xCAFEBABEu;
    for (int i = 0; i < m; i++) {
        rng = rng * 1664525u + 1013904223u;
        x[i] = alphabet[(rng >> 24) & 3u];
    }
    x[m] = '\0';
    for (int j = 0; j < n; j++) {
        rng = rng * 1664525u + 1013904223u;
        y[j] = alphabet[(rng >> 24) & 3u];
    }
    y[n] = '\0';

    double t0 = now_ms();
    unsigned int checksum = 0;
    for (int rep = 0; rep < 6; rep++) {
        x[rep * 13] = alphabet[rep & 3];
        checksum ^= lcs_length(m, n) + (unsigned int)rep;
    }
    double elapsed = now_ms() - t0;

    printf("%u %.3f\n", checksum, elapsed);
    return 0;
}
