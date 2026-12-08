/* Data-parallel kernel with a conditional update: exercises MUX/BR lowering. */
#include <stdlib.h>

#define N 1024
static int a[N];

int k(void) {
#ifdef __CF_GPU__
    int i = (int)__cf_tid();
    if (i < N) a[i] = (a[i] & 1) ? a[i] + 2 : a[i] * 2 + 1;
#else
    for (int i = 0; i < N; i++) a[i] = (a[i] & 1) ? a[i] + 2 : a[i] * 2 + 1;
#endif
    return a[N - 1];
}

#ifndef __CF_GPU__
#include <stdio.h>
int main(void) { printf("%d\n", k()); printf("%d\n", k()); return 0; }
#endif
