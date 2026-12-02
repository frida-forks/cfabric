/* Paired CPU/GPU timing harness for bench/gpu_vs_cpu.py.
 * argv[1] = C source with int k(void), argv[2] = MSL file emitted from it. */
#include "cfabric.h"
#include "cf_gpu_probe.h"
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

static char *slurp(const char *path) {
    FILE *fp = fopen(path, "r");
    if (!fp) return NULL;
    fseek(fp, 0, SEEK_END);
    long n = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    char *buf = malloc((size_t)n + 1);
    if (!buf) { fclose(fp); return NULL; }
    if (fread(buf, 1, (size_t)n, fp) != (size_t)n) { free(buf); fclose(fp); return NULL; }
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
    if (argc != 4) return 2;
    unsigned threads = (unsigned)strtoul(argv[3], NULL, 0);
    char *c_src = slurp(argv[1]);
    char *msl = slurp(argv[2]);
    if (!c_src || !msl) return 2;

    long long cpu_compile = 0, cpu_call = 0, gpu_first = 0, gpu_call = 0;
    int cpu_sum = 0, gpu_sum = 0;
    const int cpu_iters = 100000, gpu_iters = 5;
    uint64_t args[256];
    unsigned char *globals = calloc(4096, 1);

    if (cf_compile(c_src) == 0) {
        int (*fn)(void) = (int (*)(void))cf_get_fn("k");
        cpu_compile = cf_compile_ns();
        if (fn) {
            long long t0 = now_ns();
            for (int i = 0; i < cpu_iters; i++) cpu_sum += fn();
            cpu_call = (now_ns() - t0) / cpu_iters;
        }
    }

    for (int i = 0; i < 256; i++) args[i] = 0;
    long long t0 = now_ns();
    int rc = gpu_probe_launch(msl, args, 256, globals, 4096, 1, threads);
    gpu_first = now_ns() - t0;
    gpu_sum = *(int *)(globals + 4092);  /* a[1023], written by its own thread */
    if (rc == 0) {
        long long t1 = now_ns();
        for (int i = 0; i < gpu_iters; i++) {
            if (gpu_probe_launch(msl, args, 256, globals, 4096, 1, threads) != 0) break;
            gpu_sum += *(int *)(globals + 4092);
        }
        gpu_call = (now_ns() - t1) / gpu_iters;
    }

    printf("cpu_compile_ns=%lld cpu_call_ns=%lld cpu_sum=%d\n", cpu_compile, cpu_call, cpu_sum);
    printf("gpu_first_launch_ns=%lld gpu_call_ns=%lld gpu_sum=%d rc=%d\n",
           gpu_first, gpu_call, gpu_sum, rc);
    free(globals); free(c_src); free(msl);
    return 0;
}
