#include "checked.h"

#include <string.h>

enum { UNREACHED, QUEUED, PROCESSED };

static bool reject(CfCheckedError *error, CfCheckedSpan span, const char *message, CfStr place) {
    if (error) *error = (CfCheckedError){.span = span, .message = message, .place = place};
    return false;
}

static bool checked_type(CfCheckedType type) {
    return type == CF_CHECKED_BOOL || type == CF_CHECKED_I64;
}

static bool verify_structure(const CfCheckedFunction *fn, CfCheckedError *error) {
    const CfCheckedSpan no_span = {0};
    const CfStr no_place = {0};
    if (!fn->name || !*fn->name || strlen(fn->name) >= CF_IDENT_SIZE || !checked_type(fn->result))
        return reject(error, no_span, "invalid function signature", no_place);
    if (fn->block_count > CF_CHECKED_MAX_BLOCKS || fn->place_count > MAX_LOCALS ||
        fn->param_count > MAX_CALL_ARGS || fn->op_count > MAX_NODES / 2)
        return reject(error, no_span, "checked function exceeds IR capacity", no_place);
    if (!fn->block_count || !fn->blocks || fn->param_count > fn->place_count ||
        (fn->place_count && !fn->places) || (fn->op_count && !fn->ops))
        return reject(error, no_span, "invalid function tables", no_place);
    for (uint16_t p = 0; p < fn->place_count; p++) {
        if (!checked_type(fn->places[p].type))
            return reject(error, no_span, "invalid place type", fn->places[p].name);
    }

    uint32_t next_op = 0;
    for (uint16_t b = 0; b < fn->block_count; b++) {
        const CfCheckedBlock *block = &fn->blocks[b];
        const CfCheckedTerm *term = &block->term;
        if (block->first_op != next_op || block->op_count > fn->op_count - next_op)
            return reject(error, term->span, "invalid block operation range", no_place);
        next_op += block->op_count;
        for (uint32_t i = block->first_op; i < next_op; i++) {
            const CfCheckedOp *op = &fn->ops[i];
            if (op->dest >= fn->place_count)
                return reject(error, op->span, "invalid destination place", no_place);
            CfCheckedType type = fn->places[op->dest].type;
            switch (op->opcode) {
            case CF_CHECKED_CONST:
                if (type == CF_CHECKED_BOOL && op->value.constant != 0 && op->value.constant != 1)
                    return reject(error, op->span, "invalid boolean constant", fn->places[op->dest].name);
                break;
            case CF_CHECKED_MOVE:
                if (op->value.source == op->dest)
                    return reject(error, op->span, "cannot move a place to itself", fn->places[op->dest].name);
                /* Fall through. */
            case CF_CHECKED_COPY:
                if (op->value.source >= fn->place_count || fn->places[op->value.source].type != type)
                    return reject(error, op->span,
                                  op->opcode == CF_CHECKED_MOVE ? "invalid move operand" : "invalid copy operand",
                                  fn->places[op->dest].name);
                break;
            default:
                return reject(error, op->span, "unknown checked operation", no_place);
            }
        }

        switch (term->kind) {
        case CF_CHECKED_GOTO:
            if (term->target >= fn->block_count)
                return reject(error, term->span, "invalid jump target", no_place);
            break;
        case CF_CHECKED_BRANCH:
            if (term->value >= fn->place_count || fn->places[term->value].type != CF_CHECKED_BOOL)
                return reject(error, term->span, "branch requires a boolean place", no_place);
            if (term->target >= fn->block_count || term->otherwise >= fn->block_count)
                return reject(error, term->span, "invalid branch target", no_place);
            break;
        case CF_CHECKED_RETURN:
            if (term->value >= fn->place_count || fn->places[term->value].type != fn->result)
                return reject(error, term->span, "return place has the wrong type", no_place);
            break;
        default:
            return reject(error, term->span, "unknown block terminator", no_place);
        }
    }
    if (next_op != fn->op_count)
        return reject(error, no_span, "operation table has entries outside blocks", no_place);
    return true;
}

static void initialize_place(uint64_t *facts, uint16_t place) {
    facts[place / 64] |= UINT64_C(1) << (place % 64);
}

static void transfer_availability(uint64_t *facts, const CfCheckedOp *op) {
    if (op->opcode == CF_CHECKED_MOVE) {
        uint16_t source = op->value.source;
        facts[source / 64] &= ~(UINT64_C(1) << (source % 64));
    }
    initialize_place(facts, op->dest);
}

static const CfCheckedOp *last_place_change(const CfCheckedFunction *fn, uint32_t first,
                                            uint32_t end, uint16_t place) {
    while (end > first) {
        const CfCheckedOp *op = &fn->ops[--end];
        if (op->dest == place || (op->opcode == CF_CHECKED_MOVE && op->value.source == place))
            return op;
    }
    return NULL;
}

/* Find one move that reaches the failed read without a reinitialization.
 * The solver needs only availability bits. Diagnostic tracking starts here. */
static const CfCheckedOp *move_origin(const CfCheckedFunction *fn, const CfCheckedScratch *scratch,
                                      uint16_t block, uint32_t read_op, uint16_t place) {
    const CfCheckedOp *change = last_place_change(fn, fn->blocks[block].first_op, read_op, place);
    if (change) return change->dest == place ? NULL : change;
    if (fn->block_count == 1 && fn->blocks[0].term.kind == CF_CHECKED_RETURN) return NULL;

    uint16_t pending[CF_CHECKED_MAX_BLOCKS] = {block};
    bool visited[CF_CHECKED_MAX_BLOCKS] = {false};
    unsigned count = 1;
    while (count) {
        uint16_t target = pending[--count];
        for (uint16_t b = 0; b < fn->block_count; b++) {
            if (visited[b] || scratch->status[b] == UNREACHED) continue;
            const CfCheckedBlock *pred = &fn->blocks[b];
            const CfCheckedTerm *term = &pred->term;
            if (term->kind == CF_CHECKED_RETURN ||
                (term->target != target && (term->kind != CF_CHECKED_BRANCH || term->otherwise != target)))
                continue;
            visited[b] = true;
            change = last_place_change(fn, pred->first_op, pred->first_op + pred->op_count, place);
            if (change && change->dest != place) return change;
            if (!change) pending[count++] = b;
        }
    }
    return NULL;
}

static bool is_initialized(const uint64_t *facts, uint16_t place) {
    return (facts[place / 64] & (UINT64_C(1) << (place % 64))) != 0;
}

static bool reject_read(const CfCheckedFunction *fn, const CfCheckedScratch *scratch,
                        uint16_t block, uint32_t read_op, uint16_t place, CfCheckedSpan span,
                        CfCheckedError *error) {
    if (!error) return false;
    const CfCheckedOp *move = move_origin(fn, scratch, block, read_op, place);
    if (move) {
        reject(error, span, "read of possibly moved-from place", fn->places[place].name);
        error->move_span = move->span;
        return false;
    }
    return reject(error, span, "read of possibly uninitialized place", fn->places[place].name);
}

static bool verify_block_reads(const CfCheckedFunction *fn, const CfCheckedScratch *scratch,
                               uint16_t b, uint64_t *facts, CfCheckedError *error) {
    const CfCheckedBlock *block = &fn->blocks[b];
    uint32_t end = block->first_op + block->op_count;
    for (uint32_t i = block->first_op; i < end; i++) {
        const CfCheckedOp *op = &fn->ops[i];
        if (op->opcode != CF_CHECKED_CONST && !is_initialized(facts, op->value.source))
            return reject_read(fn, scratch, b, i, op->value.source, op->span, error);
        transfer_availability(facts, op);
    }
    if (block->term.kind == CF_CHECKED_GOTO || is_initialized(facts, block->term.value)) return true;
    return reject_read(fn, scratch, b, end, block->term.value, block->term.span, error);
}

static void merge_predecessor(CfCheckedScratch *scratch, unsigned *pending,
                              unsigned words, uint16_t target, const uint64_t *facts) {
    uint64_t *input = scratch->initialized[target];
    bool changed = scratch->status[target] == UNREACHED;
    if (changed) {
        memcpy(input, facts, words * sizeof(*facts));
    } else {
        for (unsigned w = 0; w < words; w++) {
            uint64_t joined = input[w] & facts[w];
            changed |= joined != input[w];
            input[w] = joined;
        }
    }
    if (changed && scratch->status[target] != QUEUED) {
        scratch->status[target] = QUEUED;
        scratch->pending[(*pending)++] = target;
    }
}

bool cf_checked_verify(const CfCheckedFunction *fn, CfCheckedScratch *scratch, CfCheckedError *error) {
    if (error) *error = (CfCheckedError){0};
    if (!verify_structure(fn, error)) return false;

    unsigned words = (fn->place_count + 63u) / 64u;
    uint64_t facts[CF_CHECKED_PLACE_WORDS] = {0};
    for (uint16_t p = 0; p < fn->param_count; p++) initialize_place(facts, p);
    if (fn->block_count == 1 && fn->blocks[0].term.kind == CF_CHECKED_RETURN)
        return verify_block_reads(fn, scratch, 0, facts, error);

    memset(scratch->status, UNREACHED, fn->block_count * sizeof(scratch->status[0]));
    unsigned pending = 0;
    merge_predecessor(scratch, &pending, words, 0, facts);
    while (pending) {
        uint16_t b = scratch->pending[--pending];
        const CfCheckedBlock *block = &fn->blocks[b];
        scratch->status[b] = PROCESSED;
        memcpy(facts, scratch->initialized[b], words * sizeof(*facts));
        for (uint32_t i = block->first_op; i < block->first_op + block->op_count; i++)
            transfer_availability(facts, &fn->ops[i]);
        if (block->term.kind != CF_CHECKED_RETURN)
            merge_predecessor(scratch, &pending, words, block->term.target, facts);
        if (block->term.kind == CF_CHECKED_BRANCH)
            merge_predecessor(scratch, &pending, words, block->term.otherwise, facts);
    }

    /* Check every reachable read with the converged input facts. Solving
     * assumes transfers succeed. This pass proves their source reads. */
    for (uint16_t b = 0; b < fn->block_count; b++) {
        if (scratch->status[b] == UNREACHED) continue;
        memcpy(facts, scratch->initialized[b], words * sizeof(*facts));
        if (!verify_block_reads(fn, scratch, b, facts, error)) return false;
    }
    return true;
}

static CType abi_type(CfCheckedType type) {
    return (CType){.base = type == CF_CHECKED_BOOL ? TY_BOOL : TY_I64};
}

static uint8_t place_flags(const CfCheckedFunction *fn, uint16_t place) {
    return fn->places[place].type == CF_CHECKED_BOOL ? FLAG_BOOL | FLAG_NONNEG : 0;
}

static uint16_t lower_read(const CfCheckedFunction *fn, uint16_t *values, uint16_t place) {
    if (values[place] == WIRE_NONE) {
        uint8_t flags = place_flags(fn, place);
        bool abi_bool = place < fn->param_count && fn->places[place].type == CF_CHECKED_BOOL;
        uint16_t wire = cf_ir_append(OP_FFLOP_RD, FLAG_PURE | (abi_bool ? 0 : flags), 0,
                                     WIRE_NONE, WIRE_NONE, WIRE_NONE, place);
        /* A caller may leave the bits above the incoming bool byte unset. */
        if (abi_bool)
            wire = cf_ir_append(OP_UXTB, FLAG_PURE | flags, 0, wire, WIRE_NONE, WIRE_NONE, 0);
        values[place] = wire;
    }
    return values[place];
}

bool cf_checked_lower(const CfCheckedFunction *fn, CfCheckedScratch *scratch, CfCheckedError *error) {
    if (!cf_checked_verify(fn, scratch, error)) return false;
    /* A read may also normalize an incoming boolean before use. */
    if (g_cf.core_count >= MAX_CORES || fn->block_count > MAX_LABELS - g_cf.label_count ||
        3 * fn->op_count + 5 * fn->block_count > MAX_NODES - g_cf.node_count)
        return reject(error, (CfCheckedSpan){0}, "checked function exceeds netlist capacity", (CfStr){0});

    IPCore *core = &g_cf.cores[g_cf.core_count++];
    cf_reset_core(core);
    strcpy(core->name, fn->name);
    core->is_defined = true;
    core->ret_type = abi_type(fn->result);
    core->num_params = (uint8_t)fn->param_count;
    core->param_offset = cf_reserve_param_types(core->num_params);
    for (uint16_t p = 0; p < fn->param_count; p++)
        g_cf.param_types[core->param_offset + p] = abi_type(fn->places[p].type);
    for (uint16_t p = 0; p < fn->place_count; p++) {
        cf_add_core_slot(core, (FlopSlot){0});
        cf_flop_count(core, false);
    }

    uint32_t label_base = g_cf.label_count;
    g_cf.label_count += fn->block_count;
    core->start_node = g_cf.node_count;
    uint16_t values[MAX_LOCALS];
    for (uint16_t b = 0; b < fn->block_count; b++) {
        const CfCheckedBlock *block = &fn->blocks[b];
        /* Within a block, reads use the latest wire. A flip-flop read in
         * the same RTL state would see the value before the clock edge. */
        for (uint16_t p = 0; p < fn->place_count; p++) values[p] = WIRE_NONE;
        cf_ir_append(OP_LABEL, 0, 0, WIRE_NONE, WIRE_NONE, WIRE_NONE, label_base + b);
        for (uint32_t i = block->first_op; i < block->first_op + block->op_count; i++) {
            const CfCheckedOp *op = &fn->ops[i];
            uint8_t flags = place_flags(fn, op->dest);
            uint16_t wire;
            if (op->opcode == CF_CHECKED_CONST) {
                if (op->value.constant >= 0) flags |= FLAG_NONNEG;
                wire = cf_ir_append(OP_CONST, FLAG_PURE | flags, 0, WIRE_NONE, WIRE_NONE,
                                    WIRE_NONE, cf_add_const(op->value.constant));
            } else {
                wire = lower_read(fn, values, op->value.source);
                if (op->opcode == CF_CHECKED_MOVE) values[op->value.source] = WIRE_NONE;
            }
            values[op->dest] = wire;
            cf_ir_append(OP_FFLOP_WR, flags, 0, wire, WIRE_NONE, WIRE_NONE, op->dest);
        }
        const CfCheckedTerm *term = &block->term;
        switch (term->kind) {
        case CF_CHECKED_GOTO:
            if (term->target != b + 1)
                cf_ir_append(OP_JMP, 0, 0, WIRE_NONE, WIRE_NONE, WIRE_NONE, label_base + term->target);
            break;
        case CF_CHECKED_BRANCH: {
            uint16_t condition = lower_read(fn, values, term->value);
            bool true_falls_through = term->target == b + 1;
            uint16_t target = true_falls_through ? term->otherwise : term->target;
            cf_ir_append(true_falls_through ? OP_BRZ : OP_BRNZ, 0, 0, condition,
                         WIRE_NONE, WIRE_NONE, label_base + target);
            if (!true_falls_through && term->otherwise != b + 1)
                cf_ir_append(OP_JMP, 0, 0, WIRE_NONE, WIRE_NONE, WIRE_NONE, label_base + term->otherwise);
            break;
        }
        case CF_CHECKED_RETURN: {
            uint16_t result = lower_read(fn, values, term->value);
            cf_ir_append(OP_RET, 0, 0, result, WIRE_NONE, WIRE_NONE, 0);
            break;
        }
        }
    }
    core->end_node = g_cf.node_count;
    return true;
}
