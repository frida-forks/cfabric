#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>

/* Classic prime sieve + bubble/insertion sort checksum */
static int64_t prime_sieve(int n) {
    uint8_t *is_p = (uint8_t *)malloc((size_t)n);
    for (int i = 0; i < n; i++) is_p[i] = 1;
    is_p[0] = 0;
    is_p[1] = 0;
    for (int p = 2; p * p < n; p++) {
        if (is_p[p]) {
            for (int m = p * p; m < n; m += p) {
                is_p[m] = 0;
            }
        }
    }
    int64_t cnt = 0;
    for (int i = 0; i < n; i++) cnt += is_p[i];
    free(is_p);
    return cnt;
}

int main(void) {
    printf("primes_100k=%lld\n", (long long)prime_sieve(100000));
    return 0;
}
