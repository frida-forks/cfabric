/* Compare three invocation strategies for the same cached Metal kernel:
 * 1) host copies + launch per call, 2) resident device buffers + launch,
 * 3) one batched command buffer with all dispatches. */
#include "cfabric.h"
#include "cf_gpu_probe.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define N 64

static char *slurp(const char *path) {
    FILE *fp = fopen(path, "rb");
    if (!fp) return NULL;
    fseek(fp, 0, SEEK_END);
    long n = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    char *buf = malloc((size_t)n + 1);
    if (!buf || fread(buf, 1, (size_t)n, fp) != (size_t)n) return NULL;
    buf[n] = '\0';
    fclose(fp);
    return buf;
}

static long long now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000000000LL + ts.tv_nsec;
}

int main(int argc, char **argv) {
    if (argc != 2) return 2;
    char *msl = slurp(argv[1]);
    if (!msl) return 2;
    unsigned char *globals = calloc(4096, 1);
    uint64_t args[256];

    long long t0 = now_ns();
    for (int i = 0; i < N; i++) {
        for (int j = 0; j < 256; j++) args[j] = 0;
        args[0] = (uint64_t)i; args[1] = (uint64_t)(i + 1);
        if (gpu_probe_launch(msl, args, 256, globals, 4096, 1, 1024) != 0) return 1;
    }
    long long per_call = (now_ns() - t0) / N;

    uint64_t *resident_args = (uint64_t *)gpu_probe_args_ptr();
    unsigned char *resident_globals = (unsigned char *)gpu_probe_globals_ptr();
    if (!resident_args || !resident_globals) return 1;
    memset(resident_args, 0, 256 * sizeof(uint64_t));
    resident_args[0] = 3; resident_args[1] = 4;
    t0 = now_ns();
    for (int i = 0; i < N; i++) {
        /* NULL args + NULL globals: no host/device copies at all. */
        if (gpu_probe_launch(msl, NULL, 0, NULL, 0, 1, 1024) != 0) return 1;
    }
    long long resident = (now_ns() - t0) / N;

    CfGpuCall calls[N];
    uint64_t call_args[N][256];
    unsigned char call_globals[N][4096];
    for (int i = 0; i < N; i++) {
        memset(call_args[i], 0, sizeof(call_args[i]));
        memset(call_globals[i], 0, sizeof(call_globals[i]));
        call_args[i][0] = (uint64_t)i;
        call_args[i][1] = (uint64_t)(i + 1);
        calls[i].args = call_args[i];
        calls[i].nargs = 256;
        calls[i].globals = call_globals[i];
        calls[i].globals_bytes = 4096;
    }
    t0 = now_ns();
    int rc = gpu_probe_launch_batch(msl, calls, N, 1, 1024);
    long long batched = (now_ns() - t0) / N;

    printf("copy_launch_ns=%lld resident_launch_ns=%lld batched_ns=%lld rc=%d\n",
           per_call, resident, batched, rc);
    printf("resident_result=%llu batch_result=%llu\n",
           (unsigned long long)resident_args[255],
           (unsigned long long)call_args[N - 1][255]);
    free(msl); free(globals);
    return rc;
}
