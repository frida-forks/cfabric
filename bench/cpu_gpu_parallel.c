/* Paired timing: CPU serial, CPU --parallel, and GPU thread-per-element.
 * argv[1] = C source with int k(void), argv[2] = MSL file, argv[3] = CPU threads. */
#include "cfabric.h"
#include "cf_gpu_probe.h"
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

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

#define ITERS 20000

static int env_iters(const char *name, int fallback) {
    const char *v = getenv(name);
    int n = v ? atoi(v) : 0;
    return n > 0 ? n : fallback;
}

static long long time_cpu(const char *src, int nthreads, int *sum) {
    cf_reset_globals();
    cf_set_parallel_threads(nthreads);
    if (cf_compile(src) != 0) return -1;
    int (*fn)(void) = (int (*)(void))cf_get_fn("k");
    if (!fn) return -1;
    int iters = env_iters("CF_CPU_ITERS", ITERS);
    long long t0 = now_ns();
    int s = 0;
    for (int i = 0; i < iters; i++) s += fn();
    long long per = (now_ns() - t0) / iters;
    *sum = s;
    return per;
}

int main(int argc, char **argv) {
    if (argc != 6) return 2;
    char *src = slurp(argv[1]);
    char *msl = slurp(argv[2]);
    int cpus = atoi(argv[3]);
    size_t gbytes = (size_t)strtoul(argv[4], NULL, 0);
    unsigned gthreads = (unsigned)strtoul(argv[5], NULL, 0);
    if (!src || !msl) return 2;

    int sum_serial = 0, sum_par = 0;
    long long serial = time_cpu(src, 0, &sum_serial);
    long long parallel = time_cpu(src, cpus, &sum_par);
    cf_set_parallel_threads(0);

    unsigned char *globals = calloc(gbytes, 1);
    uint64_t args[256] = {0};
    long long t0 = now_ns();
    int rc = gpu_probe_launch(msl, args, 256, globals, gbytes, 1, gthreads);
    long long gpu_first = now_ns() - t0;
    int gpu_iters = env_iters("CF_GPU_ITERS", 100);
    t0 = now_ns();
    for (int i = 0; i < gpu_iters; i++) {
        if (gpu_probe_launch(msl, NULL, 0, NULL, 0, 1, gthreads) != 0) { rc = 1; break; }
    }
    long long gpu = (now_ns() - t0) / gpu_iters;

    printf("cpu_serial_ns=%lld cpu_parallel_ns=%lld gpu_ns=%lld gpu_first_ns=%lld "
           "serial=%d parallel=%d threads=%d rc=%d\n",
           serial, parallel, gpu, gpu_first, sum_serial, sum_par, cpus, rc);
    free(globals); free(src); free(msl);
    return rc;
}
