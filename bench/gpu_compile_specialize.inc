/* Benchmark-only specialization for batches with recurring IR shapes. */
enum { SPEC_MAX_SHAPES = 16, SPEC_ALIGN = 64, SPEC_SOURCE_BYTES = 1024 * 1024 };

typedef struct {
    uint16_t rep, column;
    bool live, output;
} SpecValue;

typedef void (*SpecCpuFn)(uint64_t *words, unsigned width, unsigned begin, unsigned end);

typedef struct {
    const FoldNode *nodes;
    SpecValue *value;
    uint16_t *input_wire;
    uint32_t *source_node;
    uint32_t node_count;
    unsigned jobs, width, first, inputs, outputs;
    size_t offset;
    SpecCpuFn host;
} SpecShape;

typedef struct { unsigned shape, lane; } SpecJob;

typedef struct {
    SpecShape shapes[SPEC_MAX_SHAPES];
    SpecJob *job;
    unsigned shape_count, grid;
    size_t words, input_words, output_words;
} SpecPlan;

typedef struct { char *data; size_t len; } SpecSource;

static void spec_text(SpecSource *s, const char *fmt, ...) {
    size_t room = SPEC_SOURCE_BYTES - s->len;
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(s->data + s->len, room, fmt, ap);
    va_end(ap);
    if (n < 0 || (size_t)n >= room) fail("specialized source exceeds benchmark limit");
    s->len += (size_t)n;
}

static bool same_shape(const SpecShape *s, const FoldNode *nodes, uint32_t count) {
    if (s->node_count != count) return false;
    for (uint32_t i = 0; i < count; i++) {
        const FoldNode *a = &s->nodes[i], *b = &nodes[i];
        if (a->op != b->op || a->left != b->left || a->right != b->right) return false;
    }
    return true;
}

static void spec_mark_output(SpecShape *s, uint16_t wire) {
    if (wire == FOLD_NO_WIRE) return;
    uint16_t rep = s->value[wire].rep;
    if (rep == FOLD_NO_WIRE || s->nodes[rep].op == FOLD_CONST) return;
    s->value[rep].output = s->value[rep].live = true;
}

static void spec_plan_shape(SpecShape *s, bool frontier) {
    s->value = allocate(s->node_count * sizeof(*s->value));
    for (uint32_t i = 0; i < s->node_count; i++) {
        const FoldNode *n = &s->nodes[i];
        uint16_t rep = FOLD_NO_WIRE;
        if (n->op == FOLD_CONST) rep = (uint16_t)i;
        else if (n->op != FOLD_UNKNOWN && n->left < i && s->value[n->left].rep != FOLD_NO_WIRE &&
                 (n->right == FOLD_NO_WIRE || (n->right < i && s->value[n->right].rep != FOLD_NO_WIRE)))
            rep = n->op == FOLD_COPY ? s->value[n->left].rep : (uint16_t)i;
        s->value[i] = (SpecValue){.rep = rep, .column = FOLD_NO_WIRE};
    }
    for (uint32_t i = 0; i < s->node_count; i++) {
        if (!frontier) spec_mark_output(s, (uint16_t)i);
        else if (s->value[i].rep == FOLD_NO_WIRE) {
            spec_mark_output(s, s->nodes[i].left);
            spec_mark_output(s, s->nodes[i].right);
        }
    }
    /* Walk live representatives backward. Copies have already been resolved. */
    for (uint32_t i = s->node_count; i-- > 0;) {
        const FoldNode *n = &s->nodes[i];
        if (!s->value[i].live || n->op == FOLD_CONST) continue;
        s->value[s->value[n->left].rep].live = true;
        if (n->right != FOLD_NO_WIRE) s->value[s->value[n->right].rep].live = true;
    }
    for (uint32_t i = 0; i < s->node_count; i++)
        if (s->value[i].live && s->nodes[i].op == FOLD_CONST) s->value[i].column = (uint16_t)s->inputs++;
    for (uint32_t i = 0; i < s->node_count; i++)
        if (s->value[i].output) s->value[i].column = (uint16_t)(s->inputs + s->outputs++);
    s->input_wire = allocate((s->inputs ? s->inputs : 1u) * sizeof(*s->input_wire));
    for (uint32_t i = 0; i < s->node_count; i++)
        if (s->value[i].live && s->nodes[i].op == FOLD_CONST) s->input_wire[s->value[i].column] = (uint16_t)i;
}

static void spec_plan(SpecPlan *p, const FoldBatch *input, bool frontier) {
    p->job = allocate(input->job_count * sizeof(*p->job));
    for (unsigned j = 0; j < input->job_count; j++) {
        FoldJob job = input->jobs[j];
        const FoldNode *nodes = input->nodes + job.start;
        unsigned i = 0;
        while (i < p->shape_count && !same_shape(&p->shapes[i], nodes, job.count)) i++;
        if (i == p->shape_count) {
            if (i == SPEC_MAX_SHAPES) fail("specialization benchmark needs a small number of repeated IR shapes");
            p->shapes[i] = (SpecShape){.nodes = nodes, .node_count = job.count};
            p->shape_count++;
        }
        p->job[j] = (SpecJob){i, p->shapes[i].jobs++};
    }
    for (unsigned i = 0; i < p->shape_count; i++) {
        SpecShape *s = &p->shapes[i];
        spec_plan_shape(s, frontier);
        s->source_node = allocate(s->jobs * sizeof(*s->source_node));
        s->width = (s->jobs + SPEC_ALIGN - 1) & ~(SPEC_ALIGN - 1);
        s->first = p->grid;
        s->offset = p->words;
        p->grid += s->width;
        p->input_words += (size_t)s->width * s->inputs;
        p->output_words += (size_t)s->width * s->outputs;
        p->words += (size_t)s->width * (s->inputs + s->outputs);
    }
    for (unsigned j = 0; j < input->job_count; j++) {
        SpecJob dst = p->job[j];
        p->shapes[dst.shape].source_node[dst.lane] = input->jobs[j].start;
    }
    if (!p->output_words) fail("specialization found no folded results");
}

static void spec_pack(const SpecPlan *p, const FoldBatch *input, uint64_t *packet) {
    memset(packet, 0, p->words * sizeof(*packet));
    for (unsigned i = 0; i < p->shape_count; i++) {
        const SpecShape *s = &p->shapes[i];
        for (unsigned begin = 0; begin < s->jobs; begin += SPEC_ALIGN) {
            unsigned end = begin + SPEC_ALIGN < s->jobs ? begin + SPEC_ALIGN : s->jobs;
            for (unsigned col = 0; col < s->inputs; col++) {
                uint64_t *dst = packet + s->offset + (size_t)col * s->width;
                const FoldNode *nodes = input->nodes + s->input_wire[col];
                for (unsigned lane = begin; lane < end; lane++) dst[lane] = nodes[s->source_node[lane]].value;
            }
        }
    }
}

static void spec_poison_outputs(const SpecPlan *p, uint64_t *packet) {
    for (unsigned i = 0; i < p->shape_count; i++) {
        const SpecShape *s = &p->shapes[i];
        size_t first = s->offset + (size_t)s->inputs * s->width;
        size_t end = first + (size_t)s->outputs * s->width;
        for (size_t word = first; word < end; word++) packet[word] = ~packet[word];
    }
}

static const char *spec_binary(uint8_t op) {
    switch (op) {
    case FOLD_ADD: return "+";
    case FOLD_SUB: return "-";
    case FOLD_MUL: return "*";
    case FOLD_AND: return "&";
    case FOLD_OR: return "|";
    case FOLD_XOR: return "^";
    default: return NULL;
    }
}

static void spec_body(SpecSource *code, const SpecShape *s) {
    for (uint32_t i = 0; i < s->node_count; i++) {
        const SpecValue *v = &s->value[i];
        if (!v->live) continue;
        const FoldNode *n = &s->nodes[i];
        spec_text(code, "    Word v%u = ", i);
        if (n->op == FOLD_CONST) {
            spec_text(code, "p[%u * width + lane];\n", v->column);
            continue;
        }
        unsigned a = s->value[n->left].rep;
        unsigned b = n->right == FOLD_NO_WIRE ? 0u : s->value[n->right].rep;
        const char *binary = spec_binary(n->op);
        if (binary) spec_text(code, "v%u %s v%u", a, binary, b);
        else switch (n->op) {
        case FOLD_SHL: case FOLD_LSR:
            spec_text(code, "v%u %s (v%u & 63u)", a, n->op == FOLD_SHL ? "<<" : ">>", b);
            break;
        case FOLD_NEG: case FOLD_NOT: case FOLD_BOOL_NOT:
            spec_text(code, "%sv%u", n->op == FOLD_NEG ? "-" : n->op == FOLD_NOT ? "~" : "!", a);
            break;
        case FOLD_SXTB: case FOLD_SXTH: case FOLD_SXTW: {
            unsigned bits = n->op == FOLD_SXTB ? 8u : n->op == FOLD_SXTH ? 16u : 32u;
            unsigned sign = 1u << (bits - 1u);
            spec_text(code, "(((v%u & %uu) ^ %uu) - %uu)", a, (sign - 1u) | sign, sign, sign);
            break;
        }
        case FOLD_UXTB: case FOLD_UXTH: case FOLD_UXTW:
            spec_text(code, "v%u & %uu", a,
                      n->op == FOLD_UXTB ? 255u : n->op == FOLD_UXTH ? 65535u : 4294967295u);
            break;
        default: fail("unsupported specialized operation");
        }
        spec_text(code, ";\n");
        if (v->output) spec_text(code, "    p[%u * width + lane] = v%u;\n", v->column, i);
    }
}

static void spec_generate(const SpecPlan *p, SpecSource *metal, SpecSource *cpu) {
    spec_text(metal, "#include <metal_stdlib>\nusing namespace metal;\ntypedef uint64_t Word;\n"
              "kernel void cf_k_0(device const Word *args [[buffer(0)]],\n"
              "                   device Word *packet [[buffer(1)]], uint tid [[thread_position_in_grid]]) {\n");
    spec_text(cpu, "typedef unsigned long long Word;\n");
    for (unsigned i = 0; i < p->shape_count; i++) {
        spec_text(metal, "  { const uint lane = tid - (uint)args[%u];\n"
                  "    if (lane < (uint)args[%u]) {\n"
                  "    uint width = (uint)args[%u];\n    device Word *p = packet + args[%u];\n",
                  4u * i, 4u * i + 1, 4u * i + 2, 4u * i + 3);
        spec_text(cpu, "void fold_shape_%u(Word *p, unsigned width, unsigned begin, unsigned end) {\n"
                  "  for (unsigned lane = begin; lane < end; lane++) {\n", i);
        spec_body(metal, &p->shapes[i]);
        spec_body(cpu, &p->shapes[i]);
        spec_text(metal, "    return;\n    }\n  }\n");
        spec_text(cpu, "  }\n}\n");
    }
    spec_text(metal, "}\n");
}

typedef struct { const SpecPlan *plan; uint64_t *packet; unsigned workers; } SpecCpuTask;

static void spec_cpu_worker(void *opaque, size_t worker) {
    const SpecCpuTask *t = opaque;
    for (unsigned i = 0; i < t->plan->shape_count; i++) {
        const SpecShape *s = &t->plan->shapes[i];
        unsigned begin = (unsigned)worker * s->jobs / t->workers;
        unsigned end = ((unsigned)worker + 1u) * s->jobs / t->workers;
        if (begin < end) s->host(t->packet + s->offset, s->width, begin, end);
    }
}

static unsigned spec_check(const SpecPlan *p, const FoldBatch *reference, FoldBatch *result,
                           const uint64_t *packet, bool frontier) {
    unsigned folds = 0;
    for (unsigned j = 0; j < reference->job_count; j++) {
        SpecJob origin = p->job[j];
        const SpecShape *s = &p->shapes[origin.shape];
        FoldJob job = reference->jobs[j];
        for (uint32_t i = 0; i < job.count; i++) {
            const FoldNode *want = &reference->nodes[job.start + i];
            uint16_t id = s->value[i].rep;
            if ((id != FOLD_NO_WIRE) != (want->known != 0)) fail("specialization changed known wires");
            bool output = id != FOLD_NO_WIRE && s->value[id].output;
            if (!frontier && want->known && s->nodes[id].op != FOLD_CONST && !output)
                fail("specialization omitted a folded result");
            if (result) result->nodes[job.start + i].known = output;
            if (!output) continue;
            uint64_t value = packet[s->offset + (size_t)s->value[id].column * s->width + origin.lane];
            if (value != want->value) fail("specialized fold mismatch");
            if (result) result->nodes[job.start + i].value = value;
            folds++;
        }
    }
    return folds;
}

static void specialize_mode(const FoldBatch *input, const FoldBatch *reference, FoldBatch *result,
                            const SourceSlice *slices, unsigned slice_count, unsigned steps,
                            unsigned samples, bool frontier) {
    int64_t start = cf_now_ns();
    SpecPlan p = {0};
    spec_plan(&p, input, frontier);
    SpecSource metal = {allocate(SPEC_SOURCE_BYTES), 0}, cpu = {allocate(SPEC_SOURCE_BYTES), 0};
    spec_generate(&p, &metal, &cpu);
    int64_t plan_ns = cf_now_ns() - start;

    size_t bytes = p.words * sizeof(uint64_t);
    uint64_t *packet = allocate(bytes);
    start = cf_now_ns();
    spec_pack(&p, input, packet);
    int64_t pack_ns = cf_now_ns() - start;

    start = cf_now_ns();
    if (cf_compile(cpu.data)) fail(cf_last_error());
    int64_t cpu_jit_ns = cf_now_ns() - start;
    for (unsigned i = 0; i < p.shape_count; i++) {
        char name[32];
        snprintf(name, sizeof(name), "fold_shape_%u", i);
        p.shapes[i].host = (SpecCpuFn)cf_get_fn(name);
        if (!p.shapes[i].host) fail("could not find specialized CPU code");
    }

    SpecCpuTask task = {&p, packet, cpu_workers(input->job_count)};
    dispatch_queue_t queue = dispatch_get_global_queue(DISPATCH_QUEUE_PRIORITY_DEFAULT, 0);
    dispatch_apply_f(task.workers, queue, &task, spec_cpu_worker);
    spec_check(&p, reference, NULL, packet, frontier);

    uint64_t args[256] = {0};
    for (unsigned i = 0; i < p.shape_count; i++) {
        const SpecShape *s = &p.shapes[i];
        args[4u * i] = s->first;
        args[4u * i + 1] = s->jobs;
        args[4u * i + 2] = s->width;
        args[4u * i + 3] = s->offset;
    }
    CfMetalLaunchProfile profile;
    spec_poison_outputs(&p, packet);
    start = cf_now_ns();
    if (cf_metal_launch_profile(metal.data, args, 256, (unsigned char *)packet,
                                bytes, p.grid, SPEC_ALIGN, &profile)) fail(cf_last_error());
    int64_t first_metal_ns = cf_now_ns() - start;
    spec_check(&p, reference, NULL, packet, frontier);

    int64_t cpu_times[MAX_SAMPLES], copy_times[MAX_SAMPLES], resident_times[MAX_SAMPLES];
    int64_t copy_gpu[MAX_SAMPLES], resident_gpu[MAX_SAMPLES];
    for (unsigned i = 0; i < samples; i++) {
        start = cf_now_ns();
        dispatch_apply_f(task.workers, queue, &task, spec_cpu_worker);
        cpu_times[i] = cf_now_ns() - start;
        start = cf_now_ns();
        if (cf_metal_launch_profile(metal.data, args, 256, (unsigned char *)packet,
                                    bytes, p.grid, SPEC_ALIGN, &profile)) fail(cf_last_error());
        copy_times[i] = cf_now_ns() - start;
        copy_gpu[i] = profile.gpu_ns;
        start = cf_now_ns();
        if (cf_metal_launch_profile(metal.data, NULL, 256, NULL,
                                    bytes, p.grid, SPEC_ALIGN, &profile)) fail(cf_last_error());
        resident_times[i] = cf_now_ns() - start;
        resident_gpu[i] = profile.gpu_ns;
    }
    if (!profile.gpu_ns) fail("Metal returned no device timestamp");
    spec_check(&p, reference, NULL, packet, frontier);
    spec_poison_outputs(&p, cf_metal_globals_ptr());
    if (cf_metal_launch_profile(metal.data, NULL, 256, NULL,
                                bytes, p.grid, SPEC_ALIGN, &profile)) fail(cf_last_error());
    unsigned folds = spec_check(&p, reference, frontier ? result : NULL, cf_metal_globals_ptr(), frontier);
    printf("  %-8s shapes=%u packet_bytes=%zu inputs_bytes=%zu outputs_bytes=%zu verified_folds=%u\n",
           frontier ? "frontier" : "all", p.shape_count, bytes, p.input_words * sizeof(*packet),
           p.output_words * sizeof(*packet), folds);
    printf("    plan_emit_us=%.1f pack_us=%.1f cpu_jit_us=%.1f first_metal_us=%.1f\n",
           plan_ns / 1000.0, pack_ns / 1000.0, cpu_jit_ns / 1000.0, first_metal_ns / 1000.0);
    printf("    median_us cpu_specialized_pool=%.1f metal_copy=%.1f (gpu %.1f) "
           "metal_resident=%.1f (gpu %.1f)\n",
           median_us(cpu_times, samples), median_us(copy_times, samples), median_us(copy_gpu, samples),
           median_us(resident_times, samples), median_us(resident_gpu, samples));

    if (frontier) {
        /* Time the boundary a fresh compiler batch would actually cross.
         * The CPU writes the packed constants directly into shared storage. */
        uint64_t *shared = cf_metal_globals_ptr();
        int64_t pack_cpu[MAX_SAMPLES], pack_metal[MAX_SAMPLES];
        for (unsigned i = 0; i < samples; i++) {
            start = cf_now_ns();
            spec_pack(&p, input, packet);
            dispatch_apply_f(task.workers, queue, &task, spec_cpu_worker);
            pack_cpu[i] = cf_now_ns() - start;
            start = cf_now_ns();
            spec_pack(&p, input, shared);
            if (cf_metal_launch_profile(metal.data, NULL, 256, NULL,
                                        bytes, p.grid, SPEC_ALIGN, &profile)) fail(cf_last_error());
            pack_metal[i] = cf_now_ns() - start;
        }
        spec_check(&p, reference, NULL, packet, true);
        spec_check(&p, reference, result, shared, true);
        printf("    fresh_batch_median_us pack_plus_cpu=%.1f shared_pack_plus_metal=%.1f\n",
               median_us(pack_cpu, samples), median_us(pack_metal, samples));

        g_cf.lib_mode = 0;
        for (unsigned i = 0; i < slice_count; i++) {
            const SourceSlice *s = &slices[i];
            FoldBatch view = *result;
            view.jobs += s->first;
            synthesize(s);
            if (!apply_folds(&view)) fail("specialized GPU data produced no importable folds");
            emit_native_from_ir();
            verify_native(s, steps);
        }
        printf("    verified native code from the GPU frontier on two inputs per function\n");
    }
    for (unsigned i = 0; i < p.shape_count; i++) {
        free(p.shapes[i].value);
        free(p.shapes[i].input_wire);
        free(p.shapes[i].source_node);
    }
    free(p.job);
    free(packet);
    free(metal.data);
    free(cpu.data);
}

static void specialize_folding(const FoldBatch *input, FoldBatch *reference, FoldBatch *result,
                               const SourceSlice *slices, unsigned slice_count, unsigned steps,
                               unsigned samples) {
    cpu_fold_parallel(reference);
    int64_t cpu_times[MAX_SAMPLES];
    for (unsigned i = 0; i < samples; i++) {
        int64_t start = cf_now_ns();
        cpu_fold_parallel(reference);
        cpu_times[i] = cf_now_ns() - start;
    }
    printf("specialize jobs=%u steps=%u ir_nodes=%u samples=%u\n",
           input->job_count, steps, input->node_count, samples);
    printf("  baseline cpu_generic_pool=%.1f us\n", median_us(cpu_times, samples));
    specialize_mode(input, reference, result, slices, slice_count, steps, samples, false);
    specialize_mode(input, reference, result, slices, slice_count, steps, samples, true);
}
