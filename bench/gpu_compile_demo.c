/* CPU/GPU compiler-pass experiment. Run with make bench-gpu-compile. */
#include "cfabric.h"
#include "cfabric_ir.h"
#include "gpu_compile_fold.h"

#ifdef __APPLE__
#include <dispatch/dispatch.h>
#else
#include <pthread.h>
#endif
#ifdef CF_BENCH_CUDA
#include "gpu_compile_cuda.h"
#endif
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { MAX_WORKERS = 64, MAX_SAMPLES = 101, NATIVE_SAMPLES = 3 };
typedef enum { PRODUCTION, CPU_PREPASS, GPU_PREPASS, GPU_MAPPED } NativeMode;
static unsigned worker_limit = 8;

#if defined(__APPLE__)
#define GPU_NAME "metal"
#elif defined(CF_BENCH_CUDA)
#define GPU_NAME "cuda"
#endif
#ifdef GPU_NAME
static const bool has_gpu = true;
#else
#define GPU_NAME "none"
static const bool has_gpu = false;
#endif

typedef struct {
    FoldJob *jobs;
    FoldNode *nodes;
    unsigned job_capacity, job_count;
    uint32_t node_capacity, node_count;
} FoldBatch;

typedef struct {
    char *source;
    unsigned first, count;
    size_t bytes;
} SourceSlice;

#ifdef __APPLE__
static const char metal_prefix[] =
    "#include <metal_stdlib>\nusing namespace metal;\n"
    "#define FOLD_DEVICE device\n#define FOLD_INLINE static inline\n";
static const char metal_suffix[] =
    "\nkernel void cf_k_0(device const uint64_t *args [[buffer(0)]],\n"
    "                    device uchar *packet [[buffer(1)]],\n"
    "                    uint tid [[thread_position_in_grid]]) {\n"
    "    if (args[2]) {\n"
    "        device uint64_t *words = (device uint64_t *)packet;\n"
    "        for (uint i = tid; i < (uint)args[2]; i += (uint)args[3]) words[i] ^= 0x5555555555555555UL;\n"
    "        return;\n"
    "    }\n"
    "    uint count = (uint)args[0];\n"
    "    if (tid >= count) return;\n"
    "    device const FoldJob *jobs = (device const FoldJob *)packet;\n"
    "    device FoldNode *nodes = (device FoldNode *)(packet + count * sizeof(FoldJob));\n"
    "    if (args[1]) fold_function_stride(nodes + jobs[tid].start, jobs[tid].count, (uint)args[1]);\n"
    "    else fold_function(nodes + jobs[tid].start, jobs[tid].count);\n"
    "}\n";
static char metal_source[sizeof(metal_prefix) + sizeof(fold_msl) + sizeof(metal_suffix)];
#endif

static void fail(const char *msg) {
    fprintf(stderr, "gpu-compile: %s\n", msg);
    exit(1);
}

static void *allocate(size_t bytes) {
    void *p = malloc(bytes);
    if (!p) fail("allocation failed");
    return p;
}

static size_t packet_size(unsigned jobs, uint32_t nodes) {
    return jobs * sizeof(FoldJob) + nodes * sizeof(FoldNode);
}

static FoldBatch view_packet(void *packet, unsigned jobs, uint32_t nodes) {
    FoldBatch b = {0};
    b.jobs = packet;
    b.nodes = (FoldNode *)((unsigned char *)packet + jobs * sizeof(FoldJob));
    b.job_capacity = jobs;
    b.node_capacity = nodes;
    return b;
}

static unsigned parse_count(const char *s, unsigned limit) {
    char *end;
    unsigned long n = strtoul(s, &end, 10);
    if (!n || n > limit || *end) fail("invalid job, step, or sample count");
    return (unsigned)n;
}

static unsigned constant_for(unsigned job, unsigned step) {
    return 17u + 2u * job + 14u * step;
}

static SourceSlice make_slice(unsigned first, unsigned count, unsigned steps) {
    static const char *const expressions[] = {
        "x = (x + %uuLL) ^ (x >> 7);\n",
        "x = (x * %uuLL) + (x & 255uLL);\n",
        "x = (x << 3) ^ (%uuLL - x);\n",
        "x = (x ^ %uuLL) - (x >> 11);\n",
    };
    size_t capacity = 64 + count * (120 + steps * 64);
    char *source = allocate(capacity);
    char *end = source + capacity;
    char *p = source;
#define APPEND(...) do { \
        int n = snprintf(p, (size_t)(end - p), __VA_ARGS__); \
        if (n < 0 || n >= end - p) fail("generated source overflow"); \
        p += n; \
    } while (0)
    APPEND("typedef unsigned long long Word;\n");
    for (unsigned j = first; j < first + count; j++) {
        APPEND("Word f_%u(Word input) { Word x = %uuLL;\n", j, constant_for(j, 0));
        for (unsigned k = 0; k < steps; k++)
            APPEND(expressions[(j + k) % 4], constant_for(j, k + 1));
        APPEND("return x ^ input; }\n");
    }
#undef APPEND
    return (SourceSlice){source, first, count, (size_t)(p - source)};
}

static uint64_t expected_result(unsigned job, unsigned steps, uint64_t input) {
    uint64_t x = constant_for(job, 0);
    for (unsigned k = 0; k < steps; k++) {
        uint64_t c = constant_for(job, k + 1);
        switch ((job + k) % 4) {
        case 0: x = (x + c) ^ (x >> 7); break;
        case 1: x = (x * c) + (x & 255u); break;
        case 2: x = (x << 3) ^ (c - x); break;
        case 3: x = (x ^ c) - (x >> 11); break;
        }
    }
    return x ^ input;
}

static FoldOp packed_op(uint8_t op) {
    switch (op) {
    case OP_CONST: return FOLD_CONST;
    case OP_COPY: case OP_FFLOP_WR: case OP_FFLOP_RD: return FOLD_COPY;
    case OP_ADD: return FOLD_ADD;
    case OP_SUB: return FOLD_SUB;
    case OP_MUL: return FOLD_MUL;
    case OP_AND: return FOLD_AND;
    case OP_OR:  return FOLD_OR;
    case OP_XOR: return FOLD_XOR;
    case OP_SHL: return FOLD_SHL;
    case OP_LSR: return FOLD_LSR;
    case OP_NEG: return FOLD_NEG;
    case OP_BITNOT: return FOLD_NOT;
    case OP_LNOT: return FOLD_BOOL_NOT;
    case OP_SXTB: return FOLD_SXTB;
    case OP_SXTH: return FOLD_SXTH;
    case OP_SXTW: return FOLD_SXTW;
    case OP_UXTB: return FOLD_UXTB;
    case OP_UXTH: return FOLD_UXTH;
    case OP_UXTW: return FOLD_UXTW;
    default: return FOLD_UNKNOWN;
    }
}

static uint16_t relative_wire(uint16_t wire, uint32_t start, uint32_t node) {
    return wire >= start && wire < node ? (uint16_t)(wire - start) : FOLD_NO_WIRE;
}

static void pack_core(FoldBatch *batch, const IPCore *core) {
    uint32_t start = core->start_node, count = core->end_node - start;
    if (batch->job_count == batch->job_capacity || count > batch->node_capacity - batch->node_count)
        fail("packed IR exceeded batch capacity");
    batch->jobs[batch->job_count++] = (FoldJob){batch->node_count, count};
    FoldNode *nodes = batch->nodes + batch->node_count;
    batch->node_count += count;
    if (!count) return;

    /* Each accepted core is straight-line and has no observable memory or
     * calls. The last writer of a scalar local is its reaching definition. */
    uint16_t last_write[MAX_LOCALS];
    if (core->num_locals > MAX_LOCALS) fail("too many local slots for folding");
    memset(last_write, 0xff, core->num_locals * sizeof(*last_write));
    for (uint32_t j = 0; j < count; j++) {
        const Node *n = &g_cf.nodes[start + j];
        FoldNode *p = nodes + j;
        *p = (FoldNode){.left = FOLD_NO_WIRE, .right = FOLD_NO_WIRE};
        if (n->flags & FLAG_DEAD) continue;
        p->op = packed_op(n->op);
        if ((n->flags & FLAG_FLOAT) || (p->op == FOLD_UNKNOWN && n->op != OP_NOP && n->op != OP_RET)) {
            fprintf(stderr, "unsupported demo IR: %s in %s\n", cf_op_name(n->op), core->name);
            fail("the prototype accepts straight-line integer functions");
        }
        p->left = relative_wire(n->in0, start, start + j);
        p->right = relative_wire(n->in1, start, start + j);
        if (n->op == OP_CONST) p->value = (uint64_t)g_cf.consts[n->imm];
        if (n->op == OP_FFLOP_WR || n->op == OP_FFLOP_RD) {
            if ((unsigned)n->imm >= core->num_locals) fail("invalid local slot");
            if (n->op == OP_FFLOP_WR) last_write[n->imm] = (uint16_t)j;
            else p->left = last_write[n->imm];
        }
    }
}

static void synthesize(const SourceSlice *slice) {
    cf_lex_and_preprocess(slice->source);
    cf_synth_program();
    if (g_cf.core_count != slice->count) fail("unexpected function count from CFabric");
}

static void pack_slice(FoldBatch *batch) {
    for (uint32_t c = 0; c < g_cf.core_count; c++) pack_core(batch, &g_cf.cores[c]);
}

static unsigned apply_folds(const FoldBatch *batch) {
    unsigned folded = 0;
    for (uint32_t c = 0; c < g_cf.core_count; c++) {
        IPCore *core = &g_cf.cores[c];
        FoldJob job = batch->jobs[c];
        if (job.count != core->end_node - core->start_node) fail("IR changed while folding");
        for (uint32_t j = 0; j < job.count; j++) {
            const FoldNode *p = &batch->nodes[job.start + j];
            Node *n = &g_cf.nodes[core->start_node + j];
            if (!p->known || n->op == OP_CONST || n->op == OP_FFLOP_WR) continue;
            int64_t value;
            memcpy(&value, &p->value, sizeof(value));
            n->op = OP_CONST;
            n->in0 = n->in1 = n->in2 = WIRE_NONE;
            n->flags = FLAG_PURE | (value >= 0 ? FLAG_NONNEG : 0);
            n->imm = (int32_t)cf_add_const(value);
            folded++;
        }
    }
    return folded;
}

static unsigned count_folds(const FoldBatch *b) {
    unsigned count = 0;
    for (uint32_t i = 0; i < b->node_count; i++)
        count += b->nodes[i].known && b->nodes[i].op != FOLD_CONST;
    return count;
}

static void gpu_launch(void *packet, size_t bytes, unsigned jobs, unsigned group,
                       unsigned stride, unsigned words, CfMetalLaunchProfile *profile) {
    unsigned grid = ((jobs + group - 1) / group) * group;
    /* A streaming control traverses every word. An empty control submits one group. */
    if (!grid) grid = group;
#ifdef __APPLE__
    uint64_t args[256] = {jobs, stride, words, grid};
    if (cf_metal_launch_profile(metal_source, packet ? args : NULL, 256,
                                packet, bytes, grid, group, profile))
        fail(cf_last_error());
#elif defined(CF_BENCH_CUDA)
    cuda_fold_begin(packet, bytes, jobs, stride, words, grid, group, profile != NULL);
    int64_t gpu_ns = cuda_fold_end(packet);
    if (profile) *profile = (CfMetalLaunchProfile){.gpu_ns = gpu_ns};
#else
    (void)packet; (void)bytes; (void)stride; (void)words; (void)profile;
    fail("this benchmark was built without a GPU backend");
#endif
}

#ifdef CF_BENCH_CUDA
static void *readback;
static size_t readback_capacity;
#endif

static void *gpu_results(size_t bytes) {
#ifdef __APPLE__
    (void)bytes;
    return cf_metal_globals_ptr();
#elif defined(CF_BENCH_CUDA)
    if (bytes > readback_capacity) {
        free(readback);
        readback = allocate(bytes);
        readback_capacity = bytes;
    }
    cuda_fold_read(readback, bytes);
    return readback;
#else
    (void)bytes;
    return NULL;
#endif
}

static void cpu_fold_range(FoldBatch *b, unsigned begin, unsigned end) {
    for (unsigned j = begin; j < end; j++)
        fold_function(b->nodes + b->jobs[j].start, b->jobs[j].count);
}

static unsigned cpu_workers(unsigned jobs) {
    return jobs < worker_limit ? jobs : worker_limit;
}

#ifndef __APPLE__
/* Keep workers warm across samples, as dispatch_apply does on macOS. */
static struct {
    pthread_mutex_t lock;
    pthread_cond_t ready, done;
    pthread_t threads[MAX_WORKERS - 1];
    FoldBatch *batch;
    unsigned created, generation, chunks, pending;
    bool stop;
} pool = { .lock = PTHREAD_MUTEX_INITIALIZER, .ready = PTHREAD_COND_INITIALIZER,
           .done = PTHREAD_COND_INITIALIZER };
#endif

static void cpu_fold_chunk(void *opaque, size_t worker) {
    FoldBatch *b = opaque;
    unsigned chunks = cpu_workers(b->job_count);
    cpu_fold_range(b, (unsigned)worker * b->job_count / chunks,
                   ((unsigned)worker + 1u) * b->job_count / chunks);
}

#ifndef __APPLE__
static void *cpu_fold_worker(void *arg) {
    size_t index = (size_t)(uintptr_t)arg;
    unsigned generation = 0;
    pthread_mutex_lock(&pool.lock);
    for (;;) {
        while (generation == pool.generation && !pool.stop)
            pthread_cond_wait(&pool.ready, &pool.lock);
        if (pool.stop) break;
        generation = pool.generation;
        if (index >= pool.chunks) continue;
        FoldBatch *batch = pool.batch;
        pthread_mutex_unlock(&pool.lock);
        cpu_fold_chunk(batch, index);
        pthread_mutex_lock(&pool.lock);
        if (--pool.pending == 0) pthread_cond_signal(&pool.done);
    }
    pthread_mutex_unlock(&pool.lock);
    return NULL;
}

static void cpu_pool_close(void) {
    pthread_mutex_lock(&pool.lock);
    pool.stop = true;
    pthread_cond_broadcast(&pool.ready);
    pthread_mutex_unlock(&pool.lock);
    for (unsigned i = 0; i < pool.created; i++) pthread_join(pool.threads[i], NULL);
}
#endif

static void cpu_fold_parallel(FoldBatch *b) {
    unsigned chunks = cpu_workers(b->job_count);
    if (chunks <= 1) {
        cpu_fold_range(b, 0, b->job_count);
        return;
    }
#ifdef __APPLE__
    dispatch_apply_f(chunks, dispatch_get_global_queue(DISPATCH_QUEUE_PRIORITY_DEFAULT, 0),
                     b, cpu_fold_chunk);
#else
    pthread_mutex_lock(&pool.lock);
    /* Start the whole pool together so no newly created worker can pick up an old task. */
    if (!pool.created) {
        for (unsigned i = 1; i < worker_limit; i++) {
            if (pthread_create(&pool.threads[i - 1], NULL, cpu_fold_worker, (void *)(uintptr_t)i))
                fail("could not start CPU fold worker");
            pool.created++;
        }
    }
    pool.batch = b;
    pool.chunks = chunks;
    pool.pending = chunks - 1;
    pool.generation++;
    pthread_cond_broadcast(&pool.ready);
    pthread_mutex_unlock(&pool.lock);
    cpu_fold_chunk(b, 0);
    pthread_mutex_lock(&pool.lock);
    while (pool.pending) pthread_cond_wait(&pool.done, &pool.lock);
    pthread_mutex_unlock(&pool.lock);
#endif
}

static void fold_prepass(FoldBatch *batch, NativeMode mode) {
    if (mode == GPU_PREPASS)
        gpu_launch(batch->jobs, packet_size(batch->job_count, batch->node_count),
                   batch->job_count, 256, 0, 0, NULL);
#ifdef CF_BENCH_CUDA
    else if (mode == GPU_MAPPED) {
        cuda_fold_mapped_begin(batch->job_count, 64, 0, 0);
        cuda_fold_end(NULL);
    }
#endif
    else cpu_fold_parallel(batch);
    if (!apply_folds(batch)) fail("prepass produced no folds to import");
}

static int compare_times(const void *p, const void *q) {
    int64_t a = *(const int64_t *)p, b = *(const int64_t *)q;
    return (a > b) - (a < b);
}

static double median_us(int64_t *times, unsigned count) {
    qsort(times, count, sizeof(*times), compare_times);
    return (times[(count - 1) / 2] + (double)times[count / 2]) / 2000.0;
}

#ifdef CF_BENCH_CUDA
static void bench_mapped(const FoldBatch *input, const FoldBatch *reference,
                         unsigned samples) {
    unsigned jobs = input->job_count;
    size_t bytes = packet_size(jobs, input->node_count);
    void *mapped = cuda_fold_buffer(bytes);
    memcpy(mapped, input->jobs, bytes);
    int64_t times[MAX_SAMPLES];
    cuda_fold_mapped_begin(jobs, 256, 0, 0);
    cuda_fold_end(NULL);
    for (unsigned i = 0; i < samples; i++) {
        int64_t start = cf_now_ns();
        cuda_fold_mapped_begin(jobs, 256, 0, 0);
        cuda_fold_end(NULL);
        times[i] = cf_now_ns() - start;
    }
    if (memcmp(reference->jobs, mapped, bytes)) fail("mapped GPU fold mismatch");
    printf("  cuda_mapped_median_us=%.1f\n", median_us(times, samples));
}

static void bench_hybrid(const FoldBatch *input, const FoldBatch *reference,
                         FoldBatch *cpu, unsigned samples) {
    unsigned jobs = input->job_count;
    if (jobs < 2) return;

    const char *env = getenv("GPU_COMPILE_GPU_PERCENT");
    unsigned percent = env && *env ? parse_count(env, 99) : 50;
    unsigned gpu_jobs = jobs * percent / 100;
    if (!gpu_jobs) gpu_jobs = 1;
    unsigned cpu_jobs = jobs - gpu_jobs;
    uint32_t first = input->jobs[cpu_jobs].start;
    uint32_t gpu_nodes = input->node_count - first;
    size_t bytes = packet_size(gpu_jobs, gpu_nodes);
    FoldBatch tail = view_packet(cuda_fold_buffer(bytes), gpu_jobs, gpu_nodes);
    for (unsigned j = 0; j < gpu_jobs; j++) {
        tail.jobs[j] = input->jobs[cpu_jobs + j];
        tail.jobs[j].start -= first;
    }
    cpu->job_count = cpu_jobs;
    unsigned group = 256, grid = ((gpu_jobs + group - 1) / group) * group;
    int64_t times[MAX_SAMPLES];
    for (unsigned i = 0; i <= samples; i++) {
        memcpy(tail.nodes, input->nodes + first, gpu_nodes * sizeof(*tail.nodes));
        memcpy(cpu->nodes, input->nodes, first * sizeof(*cpu->nodes));
        int64_t start = cf_now_ns();
        cuda_fold_begin(tail.jobs, bytes, gpu_jobs, 0, 0, grid, group, 0);
        cpu_fold_parallel(cpu);
        cuda_fold_end(tail.jobs);
        if (i) times[i - 1] = cf_now_ns() - start;
    }
    if (memcmp(cpu->nodes, reference->nodes, first * sizeof(*cpu->nodes)) ||
        memcmp(tail.nodes, reference->nodes + first, gpu_nodes * sizeof(*tail.nodes)))
        fail("hybrid CPU/GPU fold mismatch");
    printf("  hybrid_staged_median_us=%.1f cpu_jobs=%u gpu_jobs=%u\n",
           median_us(times, samples), cpu_jobs, gpu_jobs);
    cpu->job_count = jobs;
}
#endif

enum { TILE_WIDTH = 32 };
typedef enum { PROFILE_FOLD, PROFILE_EMPTY, PROFILE_STREAM } ProfileWork;

static CfMetalLaunchProfile profile_case(const char *label, void *packet, size_t bytes,
                                         unsigned jobs, unsigned group, unsigned stride,
                                         unsigned samples, bool copy, ProfileWork work) {
    unsigned work_jobs = work == PROFILE_EMPTY ? 0 : jobs;
    unsigned words = work == PROFILE_STREAM ? (unsigned)(bytes / sizeof(uint64_t)) : 0;
    CfMetalLaunchProfile profile;
    gpu_launch(packet, bytes, work_jobs, group, stride, words, &profile);

    enum { WALL, GPU, HOST, COPY_IN, COPY_OUT, ENCODE, SUBMIT_WAIT, DRIVER, PHASES };
    int64_t times[PHASES][MAX_SAMPLES];
    for (unsigned i = 0; i < samples; i++) {
        int64_t start = cf_now_ns();
        gpu_launch(copy ? packet : NULL, bytes, work_jobs, group, stride, words, &profile);
        int64_t wall = cf_now_ns() - start;
        if (!profile.gpu_ns) fail("GPU returned no device timestamp");
        times[WALL][i] = wall;
        times[GPU][i] = profile.gpu_ns;
        times[HOST][i] = wall - profile.gpu_ns - profile.copy_in_ns - profile.copy_out_ns;
        times[COPY_IN][i] = profile.copy_in_ns;
        times[COPY_OUT][i] = profile.copy_out_ns;
        times[ENCODE][i] = profile.setup_ns + profile.encode_ns;
        times[SUBMIT_WAIT][i] = profile.submit_wait_ns;
        times[DRIVER][i] = profile.driver_ns;
    }
    printf("  %-18s group=%3u groups=%4u wall=%8.1f gpu=%8.1f host=%8.1f",
           label, group, work_jobs ? (work_jobs + group - 1) / group : 1,
           median_us(times[WALL], samples), median_us(times[GPU], samples),
           median_us(times[HOST], samples));
#ifdef __APPLE__
    printf(" copy_in=%7.1f copy_out=%7.1f setup_encode=%6.1f submit_wait=%8.1f driver=%7.1f",
           median_us(times[COPY_IN], samples),
           median_us(times[COPY_OUT], samples), median_us(times[ENCODE], samples),
           median_us(times[SUBMIT_WAIT], samples), median_us(times[DRIVER], samples));
#endif
    putchar('\n');
    return profile;
}

static void pack_tiled(FoldBatch *tiled, const FoldBatch *input, unsigned *order,
                       uint32_t rows, bool grouped) {
    unsigned pos = 0;
    unsigned phases = grouped ? 4u : 1u;
    for (unsigned phase = 0; phase < phases; phase++)
        for (unsigned j = phase; j < input->job_count; j += phases) order[pos++] = j;

    for (unsigned lane = 0; lane < input->job_count; lane++) {
        FoldJob src = input->jobs[order[lane]];
        uint32_t start = (lane / TILE_WIDTH) * rows * TILE_WIDTH + lane % TILE_WIDTH;
        tiled->jobs[lane] = (FoldJob){start, src.count};
        for (uint32_t i = 0; i < src.count; i++)
            tiled->nodes[start + i * TILE_WIDTH] = input->nodes[src.start + i];
    }
}

static void verify_tiled(void *packet, const FoldBatch *expected, const unsigned *order) {
    FoldBatch b = view_packet(packet, expected->job_count, 0);
    for (unsigned lane = 0; lane < expected->job_count; lane++) {
        FoldJob src = b.jobs[lane];
        FoldJob want = expected->jobs[order[lane]];
        if (src.count != want.count) fail("profile job count mismatch");
        for (uint32_t i = 0; i < src.count; i++)
            if (memcmp(&b.nodes[src.start + i * TILE_WIDTH], &expected->nodes[want.start + i],
                       sizeof(FoldNode))) fail("profile tiled fold mismatch");
    }
}

static void profile_folding(const FoldBatch *input, FoldBatch *serial, FoldBatch *parallel,
                            void *packet, size_t bytes, unsigned steps, unsigned samples) {
    unsigned jobs = input->job_count;
    int64_t cpu[MAX_SAMPLES], pool[MAX_SAMPLES];
    cpu_fold_range(serial, 0, jobs);
    cpu_fold_parallel(parallel);
    for (unsigned i = 0; i < samples; i++) {
        int64_t start = cf_now_ns();
        cpu_fold_range(serial, 0, jobs);
        cpu[i] = cf_now_ns() - start;
        start = cf_now_ns();
        cpu_fold_parallel(parallel);
        pool[i] = cf_now_ns() - start;
    }
    if (memcmp(serial->jobs, parallel->jobs, bytes)) fail("profile host fold mismatch");
    printf("profile backend=%s jobs=%u steps=%u ir_nodes=%u packet_bytes=%zu samples=%u (us)\n",
           GPU_NAME, jobs, steps, input->node_count, bytes, samples);
    printf("  cpu_serial=%.1f cpu_pool_%u=%.1f\n",
           median_us(cpu, samples), cpu_workers(jobs), median_us(pool, samples));

    CfMetalLaunchProfile p = profile_case("empty", packet, bytes, jobs, 256, 0, samples, false, PROFILE_EMPTY);
    if (p.simd_width)
        printf("  pipeline simd_width=%u max_group_size=%u max_buffer_bytes=%llu working_set_bytes=%llu\n",
               p.simd_width, p.max_group_size, (unsigned long long)p.max_buffer_bytes,
               (unsigned long long)p.recommended_working_set_bytes);
    profile_case("linear-copy", packet, bytes, jobs, 256, 0, samples, true, PROFILE_FOLD);
    if (memcmp(packet, serial->jobs, bytes)) fail("profile copy fold mismatch");
    for (unsigned group = 32; group <= 256; group *= 2) {
        profile_case("linear-resident", packet, bytes, jobs, group, 0, samples, false, PROFILE_FOLD);
        if (memcmp(gpu_results(bytes), serial->jobs, bytes)) fail("profile linear fold mismatch");
    }

    profile_case("stream-read-write", packet, bytes, jobs, 32, 0, samples, false, PROFILE_STREAM);
    /* The warm-up copies its result to packet before the resident samples. */
    uint64_t mask = samples % 2 != 0 ? 0x5555555555555555ULL : 0;
    const unsigned char *original = packet, *streamed = gpu_results(bytes);
    for (size_t i = 0; i < bytes; i += sizeof(uint64_t)) {
        uint64_t before, after;
        memcpy(&before, original + i, sizeof(before));
        memcpy(&after, streamed + i, sizeof(after));
        if (after == (before ^ mask)) continue;
        fprintf(stderr, "profile streaming mismatch at %zu: read %llx, expected %llx\n", i,
                (unsigned long long)after, (unsigned long long)(before ^ mask));
        fail("profile streaming check failed");
    }

    uint32_t rows = 0;
    for (unsigned j = 0; j < jobs; j++) if (input->jobs[j].count > rows) rows = input->jobs[j].count;
    uint32_t cells = ((jobs + TILE_WIDTH - 1) / TILE_WIDTH) * TILE_WIDTH * rows;
    size_t tiled_bytes = packet_size(jobs, cells);
    void *tiled_packet = allocate(tiled_bytes);
    unsigned *order = allocate(jobs * sizeof(*order));
    FoldBatch tiled = view_packet(tiled_packet, jobs, cells);
    for (unsigned grouped = 0; grouped < 2; grouped++) {
        int64_t start = cf_now_ns();
        memset(tiled_packet, 0, tiled_bytes);
        pack_tiled(&tiled, input, order, rows, grouped != 0);
        printf("  tiled_layout grouped=%u pack_us=%.1f packet_bytes=%zu\n",
               grouped, (cf_now_ns() - start) / 1000.0, tiled_bytes);
        for (unsigned group = 32; group <= 128; group *= 2) {
            profile_case(grouped ? "tiled-grouped" : "tiled", tiled_packet,
                         tiled_bytes, jobs, group, TILE_WIDTH, samples, false, PROFILE_FOLD);
            verify_tiled(gpu_results(tiled_bytes), serial, order);
        }
        if (grouped) {
            profile_case("tiled-grouped-copy", tiled_packet, tiled_bytes, jobs, 32,
                         TILE_WIDTH, samples, true, PROFILE_FOLD);
            verify_tiled(tiled_packet, serial, order);
        }
    }
    free(order);
    free(tiled_packet);
    printf("  verified: every profiled fold agrees with the CPU reference\n");
}

static void verify_native(const SourceSlice *slice, unsigned steps) {
    for (unsigned j = slice->first; j < slice->first + slice->count; j++) {
        char name[32];
        snprintf(name, sizeof(name), "f_%u", j);
        uint64_t (*fn)(uint64_t) = (uint64_t (*)(uint64_t))cf_get_fn(name);
        uint64_t inputs[] = {7, 0x123456789abcdef0ULL ^ j};
        for (unsigned i = 0; i < sizeof(inputs) / sizeof(*inputs); i++) {
            if (fn && fn(inputs[i]) == expected_result(j, steps, inputs[i])) continue;
            fprintf(stderr, "native result mismatch: %s, input %u\n", name, i);
            exit(1);
        }
    }
}

static void emit_native_from_ir(void) {
    cf_opt_netlist();
    cf_pnr_allocate(HOST_ARCH);
    cf_fabric_write_enable();
    if (HOST_ARCH == ARCH_ARM64) cf_bitstream_emit_arm64();
    else if (HOST_ARCH == ARCH_X64) cf_bitstream_emit_x64();
    else cf_bitstream_emit_rv64();
    cf_fabric_exec_enable();
    cf_fabric_flush_icache(g_cf.jit_buf, g_cf.jit_len);
}

#ifdef __APPLE__
#include "gpu_compile_specialize.inc"
#endif

static int64_t native_compile(const SourceSlice *slices, unsigned count, unsigned steps,
                              uint32_t capacity, void *scratch, NativeMode mode) {
    int64_t total = 0;
    for (unsigned i = 0; i < count; i++) {
        const SourceSlice *s = &slices[i];
        int64_t start = cf_now_ns();
        if (mode == PRODUCTION) {
            cf_compile_pipeline(s->source);
        } else {
            FoldBatch b = view_packet(scratch, s->count, capacity);
            synthesize(s);
            pack_slice(&b);
            fold_prepass(&b, mode);
            emit_native_from_ir();
        }
        total += cf_now_ns() - start;
        verify_native(s, steps);
    }
    return total;
}

#if defined(__aarch64__)
static void compile_object(const SourceSlice *s, void *scratch, NativeMode mode, const char *path) {
    g_cf.allow_buffer_growth = s->bytes >= SRC_BUF_INITIAL_SIZE;
    if (mode == PRODUCTION) {
        cf_compile_pipeline(s->source);
    } else {
        synthesize(s);
        cf_fabric_write_enable();
        cf_arm64_emit_start();
        while (cf_load_object_batch()) {
            FoldBatch batch = view_packet(scratch, s->count, MAX_NODES);
            pack_slice(&batch);
            fold_prepass(&batch, mode);
            cf_opt_netlist();
            cf_pnr_allocate(ARCH_ARM64);
            cf_arm64_emit_batch();
        }
        cf_arm64_emit_finish();
        cf_fabric_exec_enable();
    }
    FILE *object = fopen(path, "wb");
    if (!object) fail("cannot open benchmark object output");
#ifdef __APPLE__
    bool ok = cf_arm64_write_macho(object);
#else
    bool ok = cf_arm64_write_elf(object);
#endif
    if (fclose(object) || !ok) fail("could not write benchmark object");
}

/* A warm worker owns its compiler state and writes a disjoint range of objects.
 * The controller sends a line to start each measured build. */
static int object_worker(int argc, char **argv) {
    if (argc != 8) fail("usage: --object-worker cpu|gpu|gpu-copy|gpu-mapped|source FIRST COUNT FUNCTIONS STEPS DIR");
    bool sources = !strcmp(argv[2], "source");
    bool direct = false;
    NativeMode mode = PRODUCTION;
    if (!sources && strcmp(argv[2], "cpu")) {
        if (!has_gpu) fail("GPU worker requires a GPU backend");
        if (strcmp(argv[2], "gpu") && strcmp(argv[2], "gpu-copy") && strcmp(argv[2], "gpu-mapped"))
            fail("unsupported object worker mode");
        mode = GPU_PREPASS;
#ifdef CF_BENCH_CUDA
        direct = strcmp(argv[2], "gpu-copy") != 0;
        if (!strcmp(argv[2], "gpu-mapped")) {
            if (!cuda_fold_can_map()) fail("mapped mode requires an integrated CUDA GPU with host mapping");
            mode = GPU_MAPPED;
        }
#else
        if (!strcmp(argv[2], "gpu-mapped")) fail("mapped mode requires CUDA");
#endif
    }
    unsigned first = parse_count(argv[3], 4096) - 1;
    unsigned count = parse_count(argv[4], 4096);
    unsigned functions = parse_count(argv[5], MAX_CORES);
    unsigned steps = parse_count(argv[6], 256);
    if ((first + count) * functions > 65536 || count * functions * steps > 1048576u)
        fail("object worker exceeds the benchmark size limit");
    size_t path_bytes = strlen(argv[7]) + sizeof("/object-4294967295.o");
    char *path = allocate(path_bytes);
    SourceSlice *slices = allocate(count * sizeof(*slices));
    for (unsigned i = 0; i < count; i++) {
        slices[i] = make_slice((first + i) * functions, functions, steps);
        if (!sources) continue;
        snprintf(path, path_bytes, "%s/object-%u.c", argv[7], first + i);
        FILE *file = fopen(path, "w");
        if (!file) fail("could not open benchmark C source");
        bool ok = fwrite(slices[i].source, 1, slices[i].bytes, file) == slices[i].bytes;
        if (fclose(file) || !ok) fail("could not write benchmark C source");
    }
    if (sources) goto cleanup;

    if (setenv("CF_OBJECT_JOBS", "1", 1)) fail("could not configure object worker");
    g_cf.cli_flags = CLI_HOSTED_OBJ | CLI_PIC;
    g_cf.target_arch = ARCH_ARM64;
    if (cf_fabric_init()) fail("CFabric initialization failed");
#ifdef __APPLE__
    snprintf(metal_source, sizeof(metal_source), "%s%s%s", metal_prefix, fold_msl, metal_suffix);
#endif
    size_t bytes = packet_size(functions, MAX_NODES);
    void *scratch = NULL;
#ifdef CF_BENCH_CUDA
    if (direct) scratch = cuda_fold_buffer(bytes);
#endif
    if (!direct && mode != PRODUCTION) scratch = allocate(bytes);
    snprintf(path, path_bytes, "%s/object-%u.o", argv[7], first);
    compile_object(&slices[0], scratch, mode, path);
    puts(mode == PRODUCTION ? "cpu" : mode == GPU_MAPPED ? "mapped" : direct ? "staged" : "copy");
    fflush(stdout);
    char command[16];
    while (fgets(command, sizeof(command), stdin)) {
        for (unsigned i = 0; i < count; i++) {
            snprintf(path, path_bytes, "%s/object-%u.o", argv[7], first + i);
            compile_object(&slices[i], scratch, mode, path);
        }
        puts("done");
        fflush(stdout);
    }
#ifdef CF_BENCH_CUDA
    cuda_fold_close();
#endif
    if (!direct) free(scratch);
cleanup:
    for (unsigned i = 0; i < count; i++) free(slices[i].source);
    free(slices);
    free(path);
    return 0;
}
#endif

int main(int argc, char **argv) {
    if (argc > 1 && !strcmp(argv[1], "--object-worker")) {
#if defined(__aarch64__)
        return object_worker(argc, argv);
#else
        fail("native object benchmarking requires an ARM64 host");
#endif
    }
    bool profile = argc == 5 && strcmp(argv[4], "--profile") == 0;
    bool specialize = argc == 5 && strcmp(argv[4], "--specialize") == 0;
    if (argc != 4 && !profile && !specialize)
        fail("usage: gpu_compile_demo JOBS STEPS SAMPLES [--profile|--specialize]");
    unsigned jobs = parse_count(argv[1], profile || specialize ? 65536u : 16384u);
    unsigned steps = parse_count(argv[2], specialize ? 64 : 256);
    unsigned samples = parse_count(argv[3], MAX_SAMPLES);
    if (jobs * steps > 1048576u) fail("job and step product exceeds the demo limit");
    const char *workers = getenv("GPU_COMPILE_WORKERS");
    if (workers && *workers) worker_limit = parse_count(workers, MAX_WORKERS);
#ifndef __APPLE__
    if (specialize) fail("specialization profiling requires Metal");
#endif
    if (profile && !has_gpu) fail("GPU profiling requires a GPU backend");
    if (sizeof(FoldJob) != 8 || sizeof(FoldNode) != 16) fail("unexpected packet layout");
    g_cf.target_arch = HOST_ARCH;
    if (cf_fabric_init() != 0) fail("CFabric initialization failed");
#ifdef __APPLE__
    snprintf(metal_source, sizeof(metal_source), "%s%s%s", metal_prefix, fold_msl, metal_suffix);
#elif defined(CF_BENCH_CUDA)
    printf("CUDA device: %s\n", cuda_fold_device());
#endif

    /* Measure the four generated shapes before choosing slice boundaries.
     * Leave headroom under the frontend's 16-bit wire limit. */
    SourceSlice shape_probe = make_slice(0, 4, steps);
    synthesize(&shape_probe);
    uint32_t per_function = 0;
    for (uint32_t c = 0; c < g_cf.core_count; c++) {
        uint32_t nodes = g_cf.cores[c].end_node - g_cf.cores[c].start_node;
        if (nodes > per_function) per_function = nodes;
    }
    free(shape_probe.source);
    per_function += 4u;
    unsigned slice_size = MAX_NODES / per_function;
    if (slice_size > MAX_CORES) slice_size = MAX_CORES;
    unsigned slice_count = (jobs + slice_size - 1) / slice_size;
    SourceSlice *slices = allocate(slice_count * sizeof(*slices));
    for (unsigned i = 0; i < slice_count; i++) {
        unsigned first = i * slice_size, n = jobs - first;
        slices[i] = make_slice(first, n < slice_size ? n : slice_size, steps);
    }
    uint32_t capacity = jobs * per_function;
    void *input = allocate(packet_size(jobs, capacity));
    FoldBatch b = view_packet(input, jobs, capacity);
    int64_t synth_ns = 0, pack_ns = 0;
    for (unsigned i = 0; i < slice_count; i++) {
        int64_t start = cf_now_ns();
        synthesize(&slices[i]);
        int64_t synthesized = cf_now_ns();
        pack_slice(&b);
        synth_ns += synthesized - start;
        pack_ns += cf_now_ns() - synthesized;
    }
    size_t bytes = packet_size(jobs, b.node_count);
    void *serial = allocate(bytes), *parallel = allocate(bytes), *gpu = allocate(bytes);
    memcpy(serial, input, bytes);
    memcpy(parallel, input, bytes);
    memcpy(gpu, input, bytes);
    FoldBatch sb = view_packet(serial, jobs, b.node_count);
    FoldBatch pb = view_packet(parallel, jobs, b.node_count);
    sb.job_count = jobs;
    pb.job_count = jobs;
    if (profile) {
        profile_folding(&b, &sb, &pb, gpu, bytes, steps, samples);
        goto cleanup;
    }
#ifdef __APPLE__
    if (specialize) {
        FoldBatch results = view_packet(gpu, jobs, b.node_count);
        results.job_count = jobs;
        results.node_count = b.node_count;
        specialize_folding(&b, &sb, &results, slices, slice_count, steps, samples);
        goto cleanup;
    }
#endif

    /* Warm both host implementations before collecting samples. */
    cpu_fold_range(&sb, 0, jobs);
    cpu_fold_parallel(&pb);
    double first_us = 0;
    if (has_gpu) {
        int64_t start = cf_now_ns();
        gpu_launch(gpu, bytes, jobs, 256, 0, 0, NULL);
        first_us = (cf_now_ns() - start) / 1000.0;
        if (memcmp(serial, gpu, bytes)) fail("initial GPU fold mismatch");
    }

    int64_t cpu_times[MAX_SAMPLES], pool_times[MAX_SAMPLES];
    int64_t copy_times[MAX_SAMPLES], cached_times[MAX_SAMPLES];
#ifdef CF_BENCH_CUDA
    void *staged = cuda_fold_buffer(bytes);
    int64_t staged_times[MAX_SAMPLES];
#endif
    for (unsigned i = 0; i < samples; i++) {
        int64_t start = cf_now_ns();
        cpu_fold_range(&sb, 0, jobs);
        cpu_times[i] = cf_now_ns() - start;
        start = cf_now_ns();
        cpu_fold_parallel(&pb);
        pool_times[i] = cf_now_ns() - start;
        if (has_gpu) {
            start = cf_now_ns();
            gpu_launch(gpu, bytes, jobs, 256, 0, 0, NULL);
            copy_times[i] = cf_now_ns() - start;
            start = cf_now_ns();
            gpu_launch(NULL, bytes, jobs, 256, 0, 0, NULL);
            cached_times[i] = cf_now_ns() - start;
#ifdef CF_BENCH_CUDA
            start = cf_now_ns();
            gpu_launch(staged, bytes, jobs, 256, 0, 0, NULL);
            staged_times[i] = cf_now_ns() - start;
#endif
        }
    }
    if (memcmp(serial, parallel, bytes)) fail("timed CPU fold mismatch");
    if (has_gpu && (memcmp(serial, gpu, bytes) || memcmp(serial, gpu_results(bytes), bytes)))
        fail("timed GPU fold mismatch");
#ifdef CF_BENCH_CUDA
    if (memcmp(serial, staged, bytes)) fail("staged GPU fold mismatch");
#endif
    FoldBatch gb = view_packet(serial, jobs, b.node_count);
    gb.node_count = b.node_count;
    unsigned folded = count_folds(&gb);
    if (!folded) fail("workload did not exercise constant folding");

    uint32_t scratch_nodes = (jobs < slice_size ? jobs : slice_size) * per_function;
    size_t scratch_bytes = packet_size(jobs < slice_size ? jobs : slice_size, scratch_nodes);
    void *scratch = allocate(scratch_bytes);
    struct {
        const char *label;
        NativeMode mode;
        void *scratch;
        int64_t times[NATIVE_SAMPLES];
    } native[] = {
        {"production_cpu", PRODUCTION, scratch, {0}},
        {"cpu_prepass", CPU_PREPASS, scratch, {0}},
        {GPU_NAME "_prepass", GPU_PREPASS, has_gpu ? scratch : NULL, {0}},
#ifdef CF_BENCH_CUDA
        {"cuda_staged_prepass", GPU_PREPASS, cuda_fold_buffer(scratch_bytes), {0}},
        {"cuda_mapped_prepass", GPU_MAPPED, cuda_fold_can_map() ? cuda_fold_buffer(scratch_bytes) : NULL, {0}},
#endif
    };
    for (unsigned i = 0; i <= NATIVE_SAMPLES; i++)
        for (size_t j = 0; j < sizeof(native) / sizeof(*native); j++) {
            if (!native[j].scratch) continue;
            int64_t ns = native_compile(slices, slice_count, steps, scratch_nodes,
                                        native[j].scratch, native[j].mode);
            if (i) native[j].times[i - 1] = ns;
        }

    printf("backend=%s jobs=%u steps=%u ir_nodes=%u folded_values=%u packet_bytes=%zu slices=%u\n",
           GPU_NAME, jobs, steps, b.node_count, folded, bytes, slice_count);
    printf("  frontend_us=%.1f pack_us=%.1f", synth_ns / 1000.0, pack_ns / 1000.0);
    if (has_gpu) printf(" first_%s_us=%.1f", GPU_NAME, first_us);
    printf("\n  pass_median_us (%u samples): cpu_serial=%.1f cpu_pool_%u=%.1f",
           samples, median_us(cpu_times, samples), cpu_workers(jobs), median_us(pool_times, samples));
    if (has_gpu)
        printf(" %s_copy=%.1f %s_resident=%.1f",
               GPU_NAME, median_us(copy_times, samples), GPU_NAME, median_us(cached_times, samples));
#ifdef CF_BENCH_CUDA
    printf(" cuda_staged=%.1f", median_us(staged_times, samples));
#endif
    printf("\n  native_compile_median_us (%u samples):", NATIVE_SAMPLES);
    for (size_t j = 0; j < sizeof(native) / sizeof(*native); j++)
        if (native[j].scratch)
            printf(" %s=%.1f", native[j].label, median_us(native[j].times, NATIVE_SAMPLES));
    putchar('\n');
#ifdef CF_BENCH_CUDA
    bench_hybrid(&b, &sb, &pb, samples);
    if (cuda_fold_can_map()) bench_mapped(&b, &sb, samples);
#endif
    puts("  verified: byte-identical folded packets and two native test inputs per function");

    free(scratch);
cleanup:
#ifdef CF_BENCH_CUDA
    cuda_fold_close();
    free(readback);
#endif
#ifndef __APPLE__
    cpu_pool_close();
#endif
    for (unsigned i = 0; i < slice_count; i++) free(slices[i].source);
    free(slices);
    free(input);
    free(serial);
    free(parallel);
    free(gpu);
    return 0;
}
