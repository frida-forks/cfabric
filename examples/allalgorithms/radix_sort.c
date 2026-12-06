/*
 * Radix Sort (LSD, base-10 counting sort per digit)
 *
 * Source: https://github.com/AllAlgorithms/c
 * Upstream file: algorithms/sorting/Radix_Sort.c
 * License: MIT (see LICENSE in this directory)
 *
 * Adapted for CFabric: getMax(), radixsort() and the per-digit counting pass
 * in countingSort() are kept as written; the scratch buffers become one
 * heap allocation and a fixed count[10] instead of VLAs (the upstream `max`
 * scan stores array[i] rather than the digit, so `count[max+1]` was sized
 * from the data and `count` was only partly zeroed); printArray() becomes a
 * checksum.  The driver function is spelled radixSort() because BSD libc
 * (and so macOS <stdlib.h>) already declares a radixsort() of its own, which
 * the upstream name would clash with.  Prints <checksum> <ms>.
 */

#include <stdio.h>
#include <stdlib.h>
#include <time.h>

#define N 200000
#define ROUNDS 12

static double now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec * 1e-6;
}

static int getMax(int array[], int n) {
    int max = array[0];
    for (int i = 1; i < n; i++)
        if (array[i] > max)
            max = array[i];
    return max;
}

static void countingSort(int array[], int size, int place, int output[], int count[10]) {
    for (int i = 0; i < 10; i++)
        count[i] = 0;

    /* Calculate count of elements: count[d] holds how many keys have digit d */
    for (int i = 0; i < size; i++)
        count[(array[i] / place) % 10]++;

    for (int i = 1; i < 10; i++)
        count[i] += count[i - 1];

    /* Place the elements in increasing order of the current digit */
    for (int i = size - 1; i >= 0; i--) {
        output[count[(array[i] / place) % 10] - 1] = array[i];
        count[(array[i] / place) % 10]--;
    }

    for (int i = 0; i < size; i++)
        array[i] = output[i];
}

static void radixSort(int array[], int size, int output[], int count[10]) {
    int max = getMax(array, size);

    for (int place = 1; max / place > 0; place *= 10)
        countingSort(array, size, place, output, count);
}

int main(void) {
    int *array = (int *)malloc((size_t)N * sizeof(int));
    int *output = (int *)malloc((size_t)(N + 1) * sizeof(int));
    int count[10];
    unsigned int rng = 0xBADC0DE5u;

    double t0 = now_ms();
    long long checksum = 0;
    for (int round = 0; round < ROUNDS; round++) {
        for (int i = 0; i < N; i++) {
            rng = rng * 1664525u + 1013904223u;
            array[i] = (int)((rng >> 7) % 100000u);   /* five decimal digits */
        }

        radixSort(array, N, output, count);

        for (int i = 0; i < N; i += 97)
            checksum += (long long)array[i] * (i + 1);
        checksum += array[N - 1 - round] + getMax(array, N) % 7;
    }
    double elapsed = now_ms() - t0;

    printf("%lld %.3f\n", checksum, elapsed);

    free(output);
    free(array);
    return 0;
}
