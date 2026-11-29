/* ============================================================================
 * CFabric — Dual-OS / Dual-ISA Runtime Fabric, W^X JIT Slab, Timer & dlsym FFI
 * ============================================================================ */
#include "cfabric_ir.h"

#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <string.h>
#include <errno.h>
#include <sys/mman.h>
#include <dlfcn.h>
#include <pthread.h>
#include <stdatomic.h>
#include <unistd.h>

#if defined(__APPLE__)
#include <mach/mach_time.h>
#include <libkern/OSCacheControl.h>
#ifndef MAP_JIT
#define MAP_JIT 0x0800
#endif
static mach_timebase_info_data_t g_timebase;
#else
#include <time.h>
#endif

/* Master static compiler state in .bss (zero malloc in pipeline) */
CFState g_cf;

int cf_fabric_init(void) {
    if (g_cf.jit_slab_base != NULL) {
        return 0;
    }

    /* 1. Allocate 4 MB executable JIT fabric slab */
#if defined(__APPLE__) && defined(__aarch64__)
    void *jit = mmap(NULL, JIT_BUF_SIZE,
                     PROT_READ | PROT_WRITE | PROT_EXEC,
                     MAP_PRIVATE | MAP_ANON | MAP_JIT, -1, 0);
#else
    void *jit = mmap(NULL, JIT_BUF_SIZE,
                     PROT_READ | PROT_WRITE,
                     MAP_PRIVATE | MAP_ANON, -1, 0);
#endif
    if (jit == MAP_FAILED) {
        return -1;
    }
    g_cf.jit_slab_base = (uint8_t *)jit;
    g_cf.jit_slab_cur  = (uint8_t *)jit;
    g_cf.jit_buf       = (uint8_t *)jit;

    /* 2. Allocate 16 MB lazy-paged global/static data arena */
    void *data = mmap(NULL, DATA_ARENA_SIZE,
                      PROT_READ | PROT_WRITE,
                      MAP_PRIVATE | MAP_ANON, -1, 0);
    if (data == MAP_FAILED) {
        return -1;
    }
    g_cf.data_arena = (uint8_t *)data;

#if defined(__APPLE__)
    mach_timebase_info(&g_timebase);
#endif
    return 0;
}

void cf_fabric_write_enable(void) {
#if defined(__APPLE__) && defined(__aarch64__)
    pthread_jit_write_protect_np(0);
#else
    mprotect(g_cf.jit_slab_base, JIT_BUF_SIZE, PROT_READ | PROT_WRITE);
#endif
}

void cf_fabric_exec_enable(void) {
#if defined(__APPLE__) && defined(__aarch64__)
    pthread_jit_write_protect_np(1);
#else
    mprotect(g_cf.jit_slab_base, JIT_BUF_SIZE, PROT_READ | PROT_EXEC);
#endif
}

void cf_fabric_flush_icache(void *ptr, size_t len) {
#if defined(__APPLE__) && defined(__aarch64__)
    sys_icache_invalidate(ptr, len);
#elif defined(__aarch64__) || defined(__riscv)
    __builtin___clear_cache((char *)ptr, (char *)ptr + len);
#else
    (void)ptr;
    (void)len;
#endif
}

int64_t cf_now_ns(void) {
#if defined(__APPLE__)
    uint64_t t = mach_absolute_time();
    return (int64_t)((t * g_timebase.numer) / g_timebase.denom);
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000000LL + (int64_t)ts.tv_nsec;
#endif
}

/* ============================================================================
 * Fork-Join Parallel Loop Runtime (zero malloc, zero dependency)
 *
 * The frontend lowers an eligible `for` loop into an outlined core
 *     void __cf_par_N(int64 chunk, int64 nchunks, void *ctx)
 * and a call here. Workers pull chunk indices from a shared counter so that a
 * slower efficiency core cannot stall the performance cores on a static split,
 * and the calling thread participates as a worker to save one spawn.
 * ============================================================================ */
#define CF_PAR_MAX_THREADS  64
#define CF_PAR_MIN_PER_THR  16   /* below this, run the region inline */

static pthread_t      s_par_tids[CF_PAR_MAX_THREADS];
static pthread_mutex_t s_par_lock = PTHREAD_MUTEX_INITIALIZER;
static _Thread_local int s_par_depth;

static struct {
    cf_par_fn fn;
    int64_t   nchunks;
    void     *ctx;
} s_par_job;

static atomic_int s_par_next;
static int        s_par_cap;     /* 0 = use all online CPUs */

void cf_set_par_threads(int n) { s_par_cap = (n > 0) ? n : 0; }

int cf_hw_threads(void) {
    static int s_cached = 0;
    if (s_par_cap > 0) return s_par_cap;
    if (s_cached > 0) return s_cached;
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    s_cached = (n > 0) ? (int)n : 4;
    if (s_cached > CF_PAR_MAX_THREADS) s_cached = CF_PAR_MAX_THREADS;
    return s_cached;
}

static void *cf_par_worker(void *arg) {
    (void)arg;
    s_par_depth++;
    for (;;) {
        int c = atomic_fetch_add_explicit(&s_par_next, 1, memory_order_relaxed);
        if ((int64_t)c >= s_par_job.nchunks) break;
        s_par_job.fn((int64_t)c, s_par_job.nchunks, s_par_job.ctx);
    }
    s_par_depth--;
    return NULL;
}

void cf_run_parallel(cf_par_fn fn, int nchunks, void *ctx, int64_t trips) {
    if (!fn || nchunks <= 0) return;

    /* Nested region, or too little work to pay for a spawn: run inline. */
    int hw = cf_hw_threads();
    int nt  = (int)(trips / CF_PAR_MIN_PER_THR);
    if (nt > nchunks) nt = nchunks;
    if (nt > hw)      nt = hw;
    if (s_par_depth > 0 || nt <= 1) {
        for (int c = 0; c < nchunks; c++) fn((int64_t)c, (int64_t)nchunks, ctx);
        return;
    }
    /* Another host thread owns a region: degrade instead of deadlocking. */
    if (pthread_mutex_trylock(&s_par_lock) != 0) {
        for (int c = 0; c < nchunks; c++) fn((int64_t)c, (int64_t)nchunks, ctx);
        return;
    }

    s_par_job.fn      = fn;
    s_par_job.nchunks = nchunks;
    s_par_job.ctx     = ctx;
    atomic_store_explicit(&s_par_next, 0, memory_order_relaxed);

    int spawned = 0;
    for (int i = 0; i < nt - 1; i++) {
        if (pthread_create(&s_par_tids[spawned], NULL, cf_par_worker, NULL) == 0) spawned++;
    }
    cf_par_worker(NULL);                     /* the calling thread works too */
    for (int i = 0; i < spawned; i++) pthread_join(s_par_tids[i], NULL);

    pthread_mutex_unlock(&s_par_lock);
}

void cf_die(int line, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    if (line > 0) {
        int n = snprintf(g_cf.last_err, sizeof(g_cf.last_err), "cfabric: line %d: ", line);
        if (n < 0) n = 0;
        if ((size_t)n < sizeof(g_cf.last_err)) {
            vsnprintf(g_cf.last_err + n, sizeof(g_cf.last_err) - (size_t)n, fmt, ap);
        }
    } else {
        int n = snprintf(g_cf.last_err, sizeof(g_cf.last_err), "cfabric: ");
        if (n < 0) n = 0;
        if ((size_t)n < sizeof(g_cf.last_err)) {
            vsnprintf(g_cf.last_err + n, sizeof(g_cf.last_err) - (size_t)n, fmt, ap);
        }
    }
    va_end(ap);

    if (g_cf.lib_mode) {
        longjmp(g_cf.err_jmpbuf, 1);
    }
    fprintf(stderr, "%s\n", g_cf.last_err);
    exit(1);
}

void *cf_resolve_extern(const char *name) {
    /* 1. Check host-registered symbols from cf_add_symbol() */
    for (uint32_t i = 0; i < g_cf.user_sym_count; i++) {
        if (strcmp(g_cf.user_syms[i].name, name) == 0) {
            return g_cf.user_syms[i].addr;
        }
    }
    /* 2. Fast pre-bound table for common libc functions (avoids cold dlsym overhead!) */
    if (strcmp(name, "printf")   == 0) return (void *)(uintptr_t)&printf;
    if (strcmp(name, "fprintf")  == 0) return (void *)(uintptr_t)&fprintf;
    if (strcmp(name, "snprintf") == 0) return (void *)(uintptr_t)&snprintf;
    if (strcmp(name, "puts")     == 0) return (void *)(uintptr_t)&puts;
    if (strcmp(name, "putchar")  == 0) return (void *)(uintptr_t)&putchar;
    if (strcmp(name, "malloc")   == 0) return (void *)(uintptr_t)&malloc;
    if (strcmp(name, "calloc")   == 0) return (void *)(uintptr_t)&calloc;
    if (strcmp(name, "realloc")  == 0) return (void *)(uintptr_t)&realloc;
    if (strcmp(name, "free")     == 0) return (void *)(uintptr_t)&free;
    if (strcmp(name, "getenv")   == 0) return (void *)(uintptr_t)&getenv;
    if (strcmp(name, "memcpy")   == 0) return (void *)(uintptr_t)&memcpy;
    if (strcmp(name, "memmove")  == 0) return (void *)(uintptr_t)&memmove;
    if (strcmp(name, "memset")   == 0) return (void *)(uintptr_t)&memset;
    if (strcmp(name, "memcmp")   == 0) return (void *)(uintptr_t)&memcmp;
    if (strcmp(name, "strlen")   == 0) return (void *)(uintptr_t)&strlen;
    if (strcmp(name, "strcmp")   == 0) return (void *)(uintptr_t)&strcmp;
    /* Darwin redirects these to __stdoutp/__stderrp, so dlsym("stdout")
     * misses; binding the address here is both faster and portable. */
    if (strcmp(name, "stdout")   == 0) return (void *)(uintptr_t)&stdout;
    /* errno is (*__error()) on Darwin, so &errno is not a linkable symbol. */
    if (strcmp(name, "errno")    == 0) return (void *)(uintptr_t)__error();
    if (strcmp(name, "stderr")   == 0) return (void *)(uintptr_t)&stderr;
    if (strcmp(name, "fopen")    == 0) return (void *)(uintptr_t)&fopen;
    if (strcmp(name, "fread")    == 0) return (void *)(uintptr_t)&fread;
    if (strcmp(name, "fwrite")   == 0) return (void *)(uintptr_t)&fwrite;
    if (strcmp(name, "fclose")   == 0) return (void *)(uintptr_t)&fclose;
    if (strcmp(name, "exit")     == 0) return (void *)(uintptr_t)&exit;
    if (strcmp(name, "cf_run_parallel") == 0) return (void *)(uintptr_t)&cf_run_parallel;

    /* 3. Dynamic lookup in host libc/libSystem/libm via dlsym */
    void *sym = dlsym(RTLD_DEFAULT, name);
    if (sym != NULL) {
        return sym;
    }
    fprintf(stderr, "cf_resolve: MISS '%s'\n", name);
    return NULL;
}

int cf_compile_pipeline(const char *src) {
    int64_t t0 = cf_now_ns();

    cf_lex_and_preprocess(src);
    cf_synth_program();
    cf_opt_netlist();

    if (g_cf.target_arch == ARCH_WASM) {
        cf_fabric_write_enable();
        cf_bitstream_emit_wasm();
        cf_fabric_exec_enable();
        int64_t tw = cf_now_ns();
        g_cf.compile_ns = tw - t0;
        return 0;
    }

    cf_pnr_allocate(g_cf.target_arch);

    if (!(g_cf.cli_flags & CLI_VERILOG)) {
        cf_fabric_write_enable();
        if (g_cf.target_arch == ARCH_ARM64) {
            cf_bitstream_emit_arm64();
        } else if (g_cf.target_arch == ARCH_RV64) {
            cf_bitstream_emit_rv64();
        } else {
            cf_bitstream_emit_x64();
        }
        cf_fabric_exec_enable();
        if (!(g_cf.cli_flags & CLI_BARE_METAL) && g_cf.target_arch == HOST_ARCH) {
            cf_fabric_flush_icache(g_cf.jit_buf, g_cf.jit_len);
        }
    }

    int64_t t1 = cf_now_ns();
    g_cf.compile_ns = t1 - t0;
    return 0;
}
