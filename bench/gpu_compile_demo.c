/* Metal compiler-pass experiment. Run with make bench-gpu-compile. */
#include "cfabric.h"
#include "cfabric_ir.h"
#include "gpu_compile_fold.h"

#include <dispatch/dispatch.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { CPU_WORKERS = 8, MAX_SAMPLES = 101, NATIVE_SAMPLES = 3 };
typedef enum { PRODUCTION, CPU_PREPASS, METAL_PREPASS } NativeMode;

typedef struct {
    FoldJob *jobs;
    FoldNode *nodes;
    unsigned job_capacity, job_count;
    uint32_t node_capacity, node_count;
} FoldBatch;

typedef struct {
    char *source;
    unsigned first, count;
} SourceSlice;

static const char metal_prefix[] =
    "#include <metal_stdlib>\nusing namespace metal;\n#define FOLD_DEVICE device\n";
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
    return (SourceSlice){source, first, count};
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

    /* Each accepted core is straight-line and has no observable memory or
     * calls. The last writer of a scalar local is its reaching definition. */
    uint16_t last_write[MAX_LOCALS];
    for (unsigned s = 0; s < MAX_LOCALS; s++) last_write[s] = FOLD_NO_WIRE;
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
            if (n->imm < 0 || n->imm >= MAX_LOCALS) fail("invalid local slot");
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

static void metal_fold(void *packet, unsigned jobs, size_t bytes) {
    uint64_t args[256] = {jobs};
    /* Pad to the existing launcher's 256-lane threadgroup size. */
    unsigned dispatched = (jobs + 255u) & ~255u;
    if (cf_metal_launch(metal_source, packet ? args : NULL, 256, packet, bytes, 1, dispatched) != 0)
        fail(cf_last_error());
}

static void cpu_fold_range(FoldBatch *b, unsigned begin, unsigned end) {
    for (unsigned j = begin; j < end; j++)
        fold_function(b->nodes + b->jobs[j].start, b->jobs[j].count);
}

static unsigned cpu_workers(unsigned jobs) {
    return jobs < CPU_WORKERS ? jobs : CPU_WORKERS;
}

static void cpu_fold_chunk(void *opaque, size_t worker) {
    FoldBatch *b = opaque;
    unsigned chunks = cpu_workers(b->job_count);
    cpu_fold_range(b, (unsigned)worker * b->job_count / chunks,
                   ((unsigned)worker + 1u) * b->job_count / chunks);
}

static void cpu_fold_parallel(FoldBatch *b) {
    dispatch_apply_f(cpu_workers(b->job_count),
                     dispatch_get_global_queue(DISPATCH_QUEUE_PRIORITY_DEFAULT, 0), b, cpu_fold_chunk);
}

static int compare_times(const void *p, const void *q) {
    int64_t a = *(const int64_t *)p, b = *(const int64_t *)q;
    return (a > b) - (a < b);
}

static double median_us(int64_t *times, unsigned count) {
    qsort(times, count, sizeof(*times), compare_times);
    return (times[(count - 1) / 2] + (double)times[count / 2]) / 2000.0;
}

enum { TILE_WIDTH = 32 };
typedef enum { PROFILE_FOLD, PROFILE_EMPTY, PROFILE_STREAM } ProfileWork;

static CfMetalLaunchProfile profile_case(const char *label, void *packet, size_t bytes,
                                         unsigned jobs, unsigned group, unsigned stride,
                                         unsigned samples, bool copy, ProfileWork work) {
    unsigned grid = ((jobs + group - 1) / group) * group;
    uint64_t args[256] = {work == PROFILE_EMPTY ? 0u : jobs, stride,
                          work == PROFILE_STREAM ? bytes / sizeof(uint64_t) : 0u, grid};
    CfMetalLaunchProfile profile;
    if (cf_metal_launch_profile(metal_source, args, 256, packet, bytes, grid, group, &profile))
        fail(cf_last_error());

    enum { WALL, GPU, HOST, COPY_IN, COPY_OUT, ENCODE, SUBMIT_WAIT, DRIVER, PHASES };
    int64_t times[PHASES][MAX_SAMPLES];
    for (unsigned i = 0; i < samples; i++) {
        int64_t start = cf_now_ns();
        if (cf_metal_launch_profile(metal_source, copy ? args : NULL, 256,
                                    copy ? packet : NULL, bytes, grid, group, &profile))
            fail(cf_last_error());
        int64_t wall = cf_now_ns() - start;
        if (!profile.gpu_ns) fail("Metal returned no device timestamp");
        times[WALL][i] = wall;
        times[GPU][i] = profile.gpu_ns;
        times[HOST][i] = wall - profile.gpu_ns - profile.copy_in_ns - profile.copy_out_ns;
        times[COPY_IN][i] = profile.copy_in_ns;
        times[COPY_OUT][i] = profile.copy_out_ns;
        times[ENCODE][i] = profile.setup_ns + profile.encode_ns;
        times[SUBMIT_WAIT][i] = profile.submit_wait_ns;
        times[DRIVER][i] = profile.driver_ns;
    }
    printf("  %-17s group=%3u groups=%4u wall=%8.1f gpu=%8.1f host=%8.1f "
           "copy_in=%7.1f copy_out=%7.1f setup_encode=%6.1f submit_wait=%8.1f driver=%7.1f\n",
           label, group, grid / group, median_us(times[WALL], samples), median_us(times[GPU], samples),
           median_us(times[HOST], samples), median_us(times[COPY_IN], samples),
           median_us(times[COPY_OUT], samples), median_us(times[ENCODE], samples),
           median_us(times[SUBMIT_WAIT], samples), median_us(times[DRIVER], samples));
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
    printf("profile jobs=%u steps=%u ir_nodes=%u packet_bytes=%zu samples=%u (us)\n",
           jobs, steps, input->node_count, bytes, samples);
    printf("  cpu_serial=%.1f cpu_pool_%u=%.1f\n",
           median_us(cpu, samples), cpu_workers(jobs), median_us(pool, samples));

    CfMetalLaunchProfile p = profile_case("empty", packet, bytes, jobs, 256, 0, samples, false, PROFILE_EMPTY);
    printf("  pipeline simd_width=%u max_group_size=%u max_buffer_bytes=%llu working_set_bytes=%llu\n",
           p.simd_width, p.max_group_size, (unsigned long long)p.max_buffer_bytes,
           (unsigned long long)p.recommended_working_set_bytes);
    profile_case("linear-copy", packet, bytes, jobs, 256, 0, samples, true, PROFILE_FOLD);
    if (memcmp(packet, serial->jobs, bytes)) fail("profile copy fold mismatch");
    for (unsigned group = 32; group <= 256; group *= 2) {
        profile_case("linear-resident", packet, bytes, jobs, group, 0, samples, false, PROFILE_FOLD);
        if (memcmp(cf_metal_globals_ptr(), serial->jobs, bytes)) fail("profile linear fold mismatch");
    }

    profile_case("stream-read-write", packet, bytes, jobs, 32, 0, samples, false, PROFILE_STREAM);
    /* The warm-up copies its result to packet before the resident samples. */
    uint64_t mask = samples % 2 != 0 ? 0x5555555555555555ULL : 0;
    const unsigned char *original = packet, *streamed = cf_metal_globals_ptr();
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
            verify_tiled(cf_metal_globals_ptr(), serial, order);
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
    cf_pnr_allocate(ARCH_ARM64);
    cf_fabric_write_enable();
    cf_bitstream_emit_arm64();
    cf_fabric_exec_enable();
    cf_fabric_flush_icache(g_cf.jit_buf, g_cf.jit_len);
}

#include "gpu_compile_specialize.inc"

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
            if (mode == METAL_PREPASS)
                metal_fold(scratch, b.job_count, packet_size(b.job_count, b.node_count));
            else cpu_fold_parallel(&b);
            if (!apply_folds(&b)) fail("prepass produced no folds to import");
            emit_native_from_ir();
        }
        total += cf_now_ns() - start;
        verify_native(s, steps);
    }
    return total;
}

int main(int argc, char **argv) {
    bool profile = argc == 5 && strcmp(argv[4], "--profile") == 0;
    bool specialize = argc == 5 && strcmp(argv[4], "--specialize") == 0;
    if (argc != 4 && !profile && !specialize)
        fail("usage: gpu_compile_demo JOBS STEPS SAMPLES [--profile|--specialize]");
    unsigned jobs = parse_count(argv[1], profile || specialize ? 65536u : 16384u);
    unsigned steps = parse_count(argv[2], specialize ? 64 : 256);
    unsigned samples = parse_count(argv[3], MAX_SAMPLES);
    if (jobs * steps > 1048576u) fail("job and step product exceeds the demo limit");
    if (HOST_ARCH != ARCH_ARM64) fail("the native verification requires Apple Silicon");
    if (sizeof(FoldJob) != 8 || sizeof(FoldNode) != 16) fail("unexpected packet layout");
    if (cf_fabric_init() != 0) fail("CFabric initialization failed");
    snprintf(metal_source, sizeof(metal_source), "%s%s%s", metal_prefix, fold_msl, metal_suffix);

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
    if (specialize) {
        FoldBatch results = view_packet(gpu, jobs, b.node_count);
        results.job_count = jobs;
        results.node_count = b.node_count;
        specialize_folding(&b, &sb, &results, slices, slice_count, steps, samples);
        goto cleanup;
    }

    int64_t start = cf_now_ns();
    metal_fold(gpu, jobs, bytes);
    double first_us = (cf_now_ns() - start) / 1000.0;
    /* Warm both host implementations before collecting samples. */
    cpu_fold_range(&sb, 0, jobs);
    cpu_fold_parallel(&pb);
    if (memcmp(serial, gpu, bytes) || memcmp(serial, parallel, bytes)) fail("initial CPU/GPU fold mismatch");

    int64_t cpu_times[MAX_SAMPLES], pool_times[MAX_SAMPLES];
    int64_t copy_times[MAX_SAMPLES], cached_times[MAX_SAMPLES];
    for (unsigned i = 0; i < samples; i++) {
        start = cf_now_ns();
        cpu_fold_range(&sb, 0, jobs);
        cpu_times[i] = cf_now_ns() - start;
        start = cf_now_ns();
        cpu_fold_parallel(&pb);
        pool_times[i] = cf_now_ns() - start;
        start = cf_now_ns();
        metal_fold(gpu, jobs, bytes);
        copy_times[i] = cf_now_ns() - start;
        start = cf_now_ns();
        metal_fold(NULL, jobs, bytes);
        cached_times[i] = cf_now_ns() - start;
    }
    if (memcmp(serial, gpu, bytes) || memcmp(serial, parallel, bytes) ||
        memcmp(serial, cf_metal_globals_ptr(), bytes)) fail("timed CPU/GPU fold mismatch");
    FoldBatch gb = view_packet(gpu, jobs, b.node_count);
    gb.node_count = b.node_count;
    unsigned folded = count_folds(&gb);
    if (!folded) fail("workload did not exercise constant folding");

    uint32_t scratch_nodes = (jobs < slice_size ? jobs : slice_size) * per_function;
    void *scratch = allocate(packet_size(jobs < slice_size ? jobs : slice_size, scratch_nodes));
    native_compile(slices, slice_count, steps, scratch_nodes, scratch, PRODUCTION);
    native_compile(slices, slice_count, steps, scratch_nodes, scratch, CPU_PREPASS);
    native_compile(slices, slice_count, steps, scratch_nodes, scratch, METAL_PREPASS);
    int64_t native_cpu[NATIVE_SAMPLES], native_pool[NATIVE_SAMPLES], native_gpu[NATIVE_SAMPLES];
    for (unsigned i = 0; i < NATIVE_SAMPLES; i++) {
        native_cpu[i] = native_compile(slices, slice_count, steps, scratch_nodes, scratch, PRODUCTION);
        native_pool[i] = native_compile(slices, slice_count, steps, scratch_nodes, scratch, CPU_PREPASS);
        native_gpu[i] = native_compile(slices, slice_count, steps, scratch_nodes, scratch, METAL_PREPASS);
    }

    printf("jobs=%u steps=%u ir_nodes=%u folded_values=%u packet_bytes=%zu slices=%u\n",
           jobs, steps, b.node_count, folded, bytes, slice_count);
    printf("  frontend_us=%.1f pack_us=%.1f first_metal_us=%.1f\n",
           synth_ns / 1000.0, pack_ns / 1000.0, first_us);
    printf("  pass_median_us (%u samples): cpu_serial=%.1f cpu_pool_%u=%.1f metal_copy=%.1f metal_resident=%.1f\n",
           samples, median_us(cpu_times, samples), cpu_workers(jobs), median_us(pool_times, samples),
           median_us(copy_times, samples), median_us(cached_times, samples));
    printf("  native_compile_median_us (%u samples): production_cpu=%.1f cpu_prepass=%.1f metal_prepass=%.1f\n",
           NATIVE_SAMPLES, median_us(native_cpu, NATIVE_SAMPLES), median_us(native_pool, NATIVE_SAMPLES),
           median_us(native_gpu, NATIVE_SAMPLES));
    printf("  verified: byte-identical folded packets and two native test inputs per function\n");

    free(scratch);
cleanup:
    for (unsigned i = 0; i < slice_count; i++) free(slices[i].source);
    free(slices);
    free(input);
    free(serial);
    free(parallel);
    free(gpu);
    return 0;
}
