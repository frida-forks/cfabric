/*
 * Bitonic Sort (sorting network, recursive)
 *
 * Source: https://github.com/AllAlgorithms/c
 * Upstream file: algorithms/sorting/bitonic_sort.c
 * License: MIT (see LICENSE in this directory)
 *
 * Adapted for CFabric: the upstream file is C++ (<bits/stdc++.h>, std::swap,
 * cout) despite its name, so this is the same algorithm in C99.  compAndSwap(),
 * the recursive bitonicMerge()/bitonicSort() and the sort() wrapper are kept
 * as written; the 8-element literal becomes a deterministic 2^16-element array
 * that is re-keyed and re-sorted every round.  Prints <checksum> <ms>.
 */

#include <stdio.h>
#include <time.h>

#define N (1 << 16)
#define ROUNDS 8

static double now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec * 1e-6;
}

/* The parameter dir indicates the sorting direction, ASCENDING or DESCENDING;
 * if (a[i] > a[j]) agrees with the direction, then a[i] and a[j] are swapped. */
static void compAndSwap(int a[], int i, int j, int dir) {
    if (dir == (a[i] > a[j])) {
        int t = a[i];
        a[i] = a[j];
        a[j] = t;
    }
}

/* It recursively sorts a bitonic sequence in ascending order, if dir = 1, and
 * in descending order otherwise (means dir=0).  The sequence to be sorted
 * starts at index position low, the parameter cnt is the number of elements. */
static void bitonicMerge(int a[], int low, int cnt, int dir) {
    if (cnt > 1) {
        int k = cnt / 2;
        for (int i = low; i < low + k; i++)
            compAndSwap(a, i, i + k, dir);
        bitonicMerge(a, low, k, dir);
        bitonicMerge(a, low + k, k, dir);
    }
}

/* This function first produces a bitonic sequence by recursively sorting its
 * two halves in opposite sorting orders, and then calls bitonicMerge(). */
static void bitonicSort(int a[], int low, int cnt, int dir) {
    if (cnt > 1) {
        int k = cnt / 2;

        /* sort in ascending order since dir here is 1 */
        bitonicSort(a, low, k, 1);

        /* sort in descending order since dir here is 0 */
        bitonicSort(a, low + k, k, 0);

        /* Will merge whole sequence in ascending order since dir=1 */
        bitonicMerge(a, low, cnt, dir);
    }
}

/* Caller of bitonicSort for sorting the entire array of length N in ASCENDING order */
static void sort(int a[], int n, int up) {
    bitonicSort(a, 0, n, up);
}

int main(void) {
    static int a[N];
    unsigned int rng = 0x600DCAFEu;
    for (int i = 0; i < N; i++) {
        rng = rng * 1664525u + 1013904223u;
        a[i] = (int)((rng >> 8) & 0x3FFFFu);   /* 18-bit keys, so there are duplicates */
    }

    double t0 = now_ms();
    long long checksum = 0;
    for (int round = 0; round < ROUNDS; round++) {
        /* Re-key in place so every round sorts a different permutation; a
         * bitwise change cannot be hoisted out of the comparison network. */
        for (int i = 0; i < N; i++)
            a[i] ^= (round << 11) | (int)(((unsigned)i * 2654435761u >> 13) & 1023u);

        sort(a, N, 1);

        for (int i = 0; i < N; i += 4096)
            checksum += (long long)a[i] * (i + 1);
        checksum += a[N - 1 - round];
    }
    double elapsed = now_ms() - t0;

    printf("%lld %.3f\n", checksum, elapsed);
    return 0;
}
