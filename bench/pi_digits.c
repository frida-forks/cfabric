/* Pi-digit timing harness.
 *
 * Usage: pi_digits <kernel.c> <serial.metal> <parallel.metal> \
 *                  <mode> <seconds> <cpu_threads> <gpu_threads>
 *
 * Modes: cpu, cpu-par, gpu, gpu-par, gpu-batch, gpu-par-batch.
 * Compiles/loads once, verifies the first 256 hex digits, then runs complete
 * 256-digit batches until the wall-clock deadline. Prints digits and the
 * human-readable decimal prefix converted from the computed hex digits.
 */
#include "cfabric.h"
#include "cf_gpu_probe.h"
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <pthread.h>

#define PREFIX_N 256u
#define VERIFY_N 4u
#define MAX_BATCH_CALLS 64u

static char *slurp(const char *path) {
    FILE *fp = fopen(path, "rb");
    if (!fp) return NULL;
    if (fseek(fp, 0, SEEK_END) != 0) { fclose(fp); return NULL; }
    long n = ftell(fp);
    if (n < 0 || fseek(fp, 0, SEEK_SET) != 0) { fclose(fp); return NULL; }
    char *buf = (char *)malloc((size_t)n + 1u);
    if (!buf || fread(buf, 1, (size_t)n, fp) != (size_t)n) {
        free(buf); fclose(fp); return NULL;
    }
    buf[n] = '\0';
    fclose(fp);
    return buf;
}

static long long now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000000000LL + ts.tv_nsec;
}

/* Convert a hex prefix to a decimal string on the host (base 1e9 bigint). */
static void decimal_prefix(const unsigned char *hex, unsigned nhex,
                           char *out, size_t outsz) {
    /* Value = 3 + H / 16^nhex, where H = 0x<hex digits>.
     * Build H as a 32-bit-limb binary bigint, multiply by 10^64, drop the low
     * 4*nhex bits (binary shift right by 4*nhex), then convert to decimal. */
    uint32_t bin[80] = {0u};
    unsigned nb = 1;
    for (unsigned i = 0; i < nhex; i++) {
        uint64_t carry = hex[i];
        for (unsigned j = 0; j < nb; j++) {
            uint64_t v = (uint64_t)bin[j] * 16u + carry;
            bin[j] = (uint32_t)v;
            carry = v >> 32;
        }
        while (carry && nb < 80u) { bin[nb++] = (uint32_t)carry; carry = 0; }
    }
    for (unsigned d = 0; d < 64; d++) {
        uint64_t carry = 0;
        for (unsigned j = 0; j < nb; j++) {
            uint64_t v = (uint64_t)bin[j] * 10u + carry;
            bin[j] = (uint32_t)v;
            carry = v >> 32;
        }
        while (carry && nb < 80u) { bin[nb++] = (uint32_t)carry; carry = 0; }
    }
    unsigned shift_limbs = (4u * nhex) / 32u;   /* nhex = 256 -> 32 limbs */
    unsigned shift_bits = (4u * nhex) % 32u;
    unsigned lo = shift_limbs;
    if (lo >= nb) { snprintf(out, outsz, "3."); return; }
    if (shift_bits) {
        uint32_t carry = 0;
        for (unsigned j = nb; j-- > lo;) {
            uint64_t v = ((uint64_t)carry << 32) | bin[j];
            bin[j] = (uint32_t)(v >> shift_bits);
            carry = (uint32_t)(v & ((1u << shift_bits) - 1u));
        }
    }
    /* Convert the remaining binary bigint to base 1e9, least significant first. */
    uint32_t dec[48] = {0u};
    unsigned nd = 0;
    while (lo < nb) {
        uint64_t rem = 0;
        for (unsigned j = nb; j-- > lo;) {
            uint64_t v = (rem << 32) | bin[j];
            bin[j] = (uint32_t)(v / 1000000000u);
            rem = v % 1000000000u;
        }
        dec[nd++] = (uint32_t)rem;
        while (nb > lo && bin[nb - 1] == 0u) nb--;
    }
    size_t at = (size_t)snprintf(out, outsz, "3.");
    for (unsigned i = nd; i-- > 0 && at + 9 < outsz;)
        at += (size_t)snprintf(out + at, outsz - at,
                               i == nd - 1u ? "%u" : "%09u", dec[i]);
    out[at] = '\0';
}

static int is_gpu_mode(const char *mode) {
    return strstr(mode, "gpu") == mode;
}

typedef struct {
    uint32_t (*fn)(uint64_t);
    unsigned char *hex;
    uint32_t base, lo, hi;
} PiJob;

static void *pi_worker(void *arg) {
    PiJob *j = (PiJob *)arg;
    for (uint32_t i = j->lo; i < j->hi; i++)
        j->hex[j->base + i] = (unsigned char)j->fn((uint64_t)j->base + i);
    return NULL;
}

int main(int argc, char **argv) {
    if (argc != 8) return 2;
    const char *src_path = argv[1], *msl_s = argv[2], *msl_p = argv[3];
    const char *mode = argv[4];
    double secs = atof(argv[5]);
    int cpus = atoi(argv[6]);
    unsigned threads = (unsigned)strtoul(argv[7], NULL, 0);
    if (secs <= 0.0) return 2;

    char *csrc = slurp(src_path);
    char *smsl = slurp(msl_s), *pmsl = slurp(msl_p);
    if (!csrc || !smsl || !pmsl) { fprintf(stderr, "cannot read inputs\n"); return 2; }

    cf_set_parallel_threads(is_gpu_mode(mode) ? 0 : cpus);
    if (cf_compile(csrc) != 0) {
        fprintf(stderr, "cf_compile: %s\n", cf_last_error()); return 1;
    }
    int (*fn)(void) = (int (*)(void))cf_get_fn("k");
    uint32_t oh = cf_global_offset("g_hex"), os = cf_global_offset("g_start");
    uint32_t oc = cf_global_offset("g_count");
    if (!fn || oh == 0xFFFFFFFFu || os == 0xFFFFFFFFu || oc == 0xFFFFFFFFu) {
        fprintf(stderr, "kernel or globals not found\n"); return 1;
    }
    unsigned char *arena = (unsigned char *)cf_data_arena_ptr();
    size_t dsz = cf_data_size();
    size_t gbytes = (dsz + 65536u + 4095u) & ~4095u;
    unsigned char *host = (unsigned char *)calloc(gbytes, 1);
    if (!host) return 2;
    memcpy(host, arena, dsz);

    unsigned batch_calls = 64u;
    if (getenv("PI_batch_calls")) {
        unsigned v = (unsigned)strtoul(getenv("PI_batch_calls"), NULL, 0);
        if (v > 0u && v <= MAX_BATCH_CALLS) batch_calls = v;
    }
    int batched = strstr(mode, "batch") != NULL;
    int parallel_gpu = strcmp(mode, "gpu-par") == 0 || strcmp(mode, "gpu-par-batch") == 0;
    const char *msl = parallel_gpu ? pmsl : smsl;
    /* 64-bit modular division on the device is costly; keep a single GPU
     * thread's batch short so a batch never overshoots the time window. */
    uint32_t chunk = 256u;
    if (is_gpu_mode(mode) && !parallel_gpu) chunk = 1u;
    else if (is_gpu_mode(mode) && parallel_gpu) chunk = 8u;

    unsigned char prefix[PREFIX_N];
    memset(prefix, 0, sizeof(prefix));

    /* Warm-up on the CPU: also supplies the human-readable prefix. */
    *(uint32_t *)(arena + os) = 0u;
    *(uint32_t *)(arena + oc) = PREFIX_N;
    fn();
    memcpy(prefix, arena + oh, PREFIX_N);
    memcpy(host, arena, dsz);   /* include the warm-up's batch parameters */

    if (is_gpu_mode(mode)) {
        uint64_t args[256] = {0};
        if (!batched) {
            if (gpu_probe_launch(msl, args, 256, host, gbytes, 1, threads) != 0) {
                fprintf(stderr, "warm-up launch: %s\n", cf_last_error()); return 1;
            }
            unsigned char *dev = (unsigned char *)gpu_probe_globals_ptr();
            if (!dev) return 1;
            if (memcmp(dev + oh, prefix, VERIFY_N) != 0) {
                fprintf(stderr, "GPU prefix mismatch: cpu=%X%X%X%X gpu=%X%X%X%X "
                        "offs=%u,%u,%u gs=%u gc=%u hgs=%u hgc=%u\n", prefix[0], prefix[1], prefix[2], prefix[3],
                        dev[oh], dev[oh+1], dev[oh+2], dev[oh+3], oh, os, oc,
                        *(uint32_t *)(dev + os), *(uint32_t *)(dev + oc),
                        *(uint32_t *)(host + os), *(uint32_t *)(host + oc));
                return 1;
            }
        } else {
            unsigned char *bg[MAX_BATCH_CALLS] = {0};
            CfGpuCall calls[MAX_BATCH_CALLS];
            uint64_t bargs[MAX_BATCH_CALLS][256];
            for (unsigned i = 0; i < batch_calls; i++) {
                bg[i] = (unsigned char *)calloc(gbytes, 1);
                if (!bg[i]) return 2;
                memcpy(bg[i], host, gbytes);
                *(uint32_t *)(bg[i] + os) = 0u;
                *(uint32_t *)(bg[i] + oc) = VERIFY_N;
                memset(bargs[i], 0, sizeof(bargs[i]));
                calls[i].args = bargs[i]; calls[i].nargs = 256;
                calls[i].globals = bg[i]; calls[i].globals_bytes = gbytes;
            }
            if (gpu_probe_launch_batch(msl, calls, batch_calls, 1, threads) != 0) {
                fprintf(stderr, "warm-up batch: %s\n", cf_last_error()); return 1;
            }
            if (memcmp(bg[0] + oh, prefix, VERIFY_N) != 0) {
                fprintf(stderr, "GPU batch prefix mismatch\n"); return 1;
            }
        }
    }

    long long t0 = now_ns(), deadline = t0 + (long long)(secs * 1000000000.0);
    uint64_t batches = 0;
    uint32_t next = chunk;
    if (!is_gpu_mode(mode)) {
        uint32_t (*digit_fn)(uint64_t) = (uint32_t (*)(uint64_t))cf_get_fn("pi_digit");
        if (!digit_fn) { fprintf(stderr, "pi_digit not found\n"); return 1; }
        int nthreads = strcmp(mode, "cpu-par") == 0 ? cpus : 1;
        if (nthreads < 1) nthreads = 1;
        while (now_ns() < deadline && next + chunk <= 65536u) {
            /* Direct calls, split across pthreads; writes are to distinct
             * g_hex slots, so no synchronization is needed. */
            const uint32_t base = next, cnt = chunk;
            PiJob jobs[64];
            pthread_t th[64];
            unsigned nj = (unsigned)nthreads;
            if (nj > 64u) nj = 64u;
            for (unsigned t = 0; t < nj; t++) {
                jobs[t].fn = digit_fn; jobs[t].hex = arena + oh;
                jobs[t].base = base;
                jobs[t].lo = (cnt * t) / nj;
                jobs[t].hi = (cnt * (t + 1)) / nj;
            }
            for (unsigned t = 1; t < nj; t++)
                pthread_create(&th[t], NULL, pi_worker, &jobs[t]);
            pi_worker(&jobs[0]);
            for (unsigned t = 1; t < nj; t++) pthread_join(th[t], NULL);
            batches++;
            next += chunk;
        }
    } else if (!batched) {
        uint64_t args[256] = {0};
        while (now_ns() < deadline && next + chunk <= 65536u) {
            unsigned char *dev = (unsigned char *)gpu_probe_globals_ptr();
            *(uint32_t *)(dev + os) = next;
            *(uint32_t *)(dev + oc) = chunk;
            if (gpu_probe_launch(msl, args, 256, NULL, gbytes, 1, threads) != 0) {
                fprintf(stderr, "launch failed: %s\n", cf_last_error()); return 1;
            }
            batches++;
            next += chunk;
        }
    } else {
        unsigned char *bg[MAX_BATCH_CALLS] = {0};
        CfGpuCall calls[MAX_BATCH_CALLS];
        uint64_t bargs[MAX_BATCH_CALLS][256];
        for (unsigned i = 0; i < batch_calls; i++) {
            bg[i] = (unsigned char *)calloc(gbytes, 1);
            if (!bg[i]) return 2;
            memcpy(bg[i], host, gbytes);
            memset(bargs[i], 0, sizeof(bargs[i]));
            calls[i].args = bargs[i]; calls[i].nargs = 256;
            calls[i].globals = bg[i]; calls[i].globals_bytes = gbytes;
        }
        while (now_ns() < deadline && next + batch_calls * chunk <= 65536u) {
            for (unsigned i = 0; i < batch_calls; i++) {
                *(uint32_t *)(bg[i] + os) = next + i * chunk;
                *(uint32_t *)(bg[i] + oc) = chunk;
            }
            if (gpu_probe_launch_batch(msl, calls, batch_calls, 1, threads) != 0) {
                fprintf(stderr, "batch failed: %s\n", cf_last_error()); return 1;
            }
            batches += batch_calls;
            next += batch_calls * chunk;
        }
    }
    long long elapsed = now_ns() - t0;

    char dec[256];
    decimal_prefix(prefix, PREFIX_N, dec, sizeof(dec));
    uint64_t digits = batches * chunk;
    printf("mode=%s digits=%" PRIu64 " batches=%" PRIu64 " ns=%lld "
           "hex_per_s=%.1f prefix=%s\n",
           mode, digits, batches, elapsed,
           (double)digits * 1e9 / (double)(elapsed ? elapsed : 1), dec);
    return 0;
}
