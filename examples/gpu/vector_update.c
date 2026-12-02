/* Runs on the CPU JIT and on the GPU backend via --gpu=cuda|hip|metal.
 *
 * The device side uses one thread per element (__cf_tid()); the CPU side uses
 * the equivalent serial loop. main()/I/O exist only in the CPU build so the
 * GPU emitter never sees a libc extern. */
#include <stdlib.h>

#define N 1024
static int a[N];

int k(void) {
#ifdef __CF_GPU__
    int i = (int)__cf_tid();
    if (i < N) a[i] = a[i] * 3 + 1;
#else
    for (int i = 0; i < N; i++) a[i] = a[i] * 3 + 1;
#endif
    return a[N - 1];
}

#ifndef __CF_GPU__
#include <stdio.h>
int main(void) {
    printf("%d\n", k());   /* first run: 1 */
    printf("%d\n", k());   /* second run: 4 */
    return 0;
}
#endif
