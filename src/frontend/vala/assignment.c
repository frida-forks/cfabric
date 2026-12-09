#include "vala.h"

#define ASSIGN_WORDS ((MAX_LOCALS + 63) / 64)

typedef struct {
    uint64_t unassigned[ASSIGN_WORDS];
    size_t first_event, end_event;
    uint32_t first, end, next[3];
    bool reached, queued;
} VAssignmentBlock;

static VAssignmentBlock *s_blocks;
static uint32_t *s_indices;
static size_t s_block_capacity, s_index_capacity;

static void add_event(VParser *p, VAssignment event) {
    VUnit *u = p->unit;
    u->assignments = vala_grow(u->assignments, &u->assignment_capacity,
                               sizeof(*u->assignments), u->assignment_count + 1);
    event.node = g_cf.node_count;
    event.line = vala_line(p);
    event.source = vala_peek(p).source;
    u->assignments[u->assignment_count++] = event;
}

void vala_note_assignment(VParser *p, VExpr value, enum VAssignmentKind kind) {
    if (!value.assignment_local || p->constant_context) return;
    if (kind == V_ASSIGN_READ && value.assignment_out) {
        if (p->in_precondition) return;
        kind = V_ASSIGN_OUT_READ;
    }
    uint16_t index = value.assignment_local - 1;
    add_event(p, (VAssignment){.name = p->locals[index].name, .local = index, .kind = kind});
}

void vala_note_fallthrough(VParser *p) {
    add_event(p, (VAssignment){.name = p->function->name, .kind = V_ASSIGN_FALLTHROUGH});
}

void vala_note_loop_test(VParser *p, uint32_t label) {
    if (!p->unit->assignment_count) return;
    /* valac analyzes the do-while condition from the loop header, including
     * the first visit. Keep that analysis edge out of the executable. */
    add_event(p, (VAssignment){.label = label, .kind = V_ASSIGN_LOOP_TEST});
    vala_branch(p, OP_LABEL, V_NONE, cf_new_label(vala_line(p)));
}

static bool ends_block(uint8_t op) {
    return op == OP_JMP || op == OP_BRZ || op == OP_BRNZ || op == OP_RET;
}

/* Propagate the union of possibly unassigned locals. Check reads after the
 * fixed point, so loops and switch arms work regardless of emission order. */
static void transfer(const VUnit *u, const VAssignmentBlock *block,
                     uint64_t *state, bool diagnose, VAssignment *error) {
    for (size_t i = block->first_event; i < block->end_event; i++) {
        VAssignment event = u->assignments[i];
        uint64_t *word = &state[event.local / 64];
        uint64_t bit = UINT64_C(1) << (event.local % 64);
        switch (event.kind) {
        case V_ASSIGN_RESET: *word |= bit; break;
        case V_ASSIGN_WRITE: *word &= ~bit; break;
        case V_ASSIGN_OUT_READ:
            if (diagnose && (*word & bit))
                vala_warn(u, event.source, event.line, "possibly unassigned out parameter '%.*s'",
                          CF_STR_FMT(event.name));
            break;
        case V_ASSIGN_READ:
            if (diagnose && (*word & bit) && !error->name.len) *error = event;
            break;
        case V_ASSIGN_FALLTHROUGH:
            if (diagnose && !error->name.len) *error = event;
            break;
        case V_ASSIGN_LOOP_TEST:
            break;
        }
    }
}

void vala_check_assignments(VParser *p) {
    VUnit *u = p->unit;
    if (!u->assignment_count) return;
    uint32_t first = p->core->start_node, end = p->core->end_node;
    uint32_t count = 0;
    for (uint32_t i = first; i < end; i++)
        if (i == first || g_cf.nodes[i].op == OP_LABEL || ends_block(g_cf.nodes[i - 1].op))
            count++;

    s_blocks = vala_reserve_scratch(s_blocks, &s_block_capacity, count, sizeof(*s_blocks));
    size_t index_count = count > g_cf.label_count ? count : g_cf.label_count;
    s_indices = vala_reserve_scratch(s_indices, &s_index_capacity, index_count, sizeof(*s_indices));
    VAssignmentBlock *blocks = s_blocks;
    uint32_t *labels = s_indices;
    memset(blocks, 0, (size_t)count * sizeof(*blocks));
    uint32_t used = 0;
    for (uint32_t i = first; i < end; i++) {
        const Node *node = &g_cf.nodes[i];
        if (i == first || node->op == OP_LABEL || ends_block(g_cf.nodes[i - 1].op)) {
            if (used) blocks[used - 1].end = i;
            if (node->op == OP_LABEL) labels[node->imm] = used;
            blocks[used++].first = i;
        }
    }
    blocks[count - 1].end = end;
    size_t event = 0;
    for (uint32_t i = 0; i < count; i++) {
        VAssignmentBlock *block = &blocks[i];
        block->first_event = event;
        while (event < u->assignment_count && u->assignments[event].node < block->end) event++;
        block->end_event = event;
        const Node *last = &g_cf.nodes[block->end - 1];
        block->next[0] = last->op != OP_JMP && last->op != OP_RET && i + 1 < count ? i + 1 : count;
        block->next[1] = block->next[2] = count;
        for (size_t j = block->first_event; j < block->end_event; j++) {
            const VAssignment *entry = &u->assignments[j];
            if (entry->kind == V_ASSIGN_LOOP_TEST) block->next[2] = labels[entry->label];
        }
        if (last->op == OP_JMP || last->op == OP_BRZ || last->op == OP_BRNZ) {
            uint64_t value;
            if (last->op == OP_JMP || !vala_contract_value(p, last->in0, &value)) {
                block->next[1] = labels[last->imm];
            } else if ((value != 0) == (last->op == OP_BRNZ)) {
                block->next[0] = labels[last->imm];
            }
        }
    }
    /* Once the successors are linked, the label index can hold the worklist. */
    uint32_t *pending = s_indices;
    uint32_t work = 1;
    pending[0] = 0;
    blocks[0].reached = blocks[0].queued = true;
    while (work) {
        VAssignmentBlock *block = &blocks[pending[--work]];
        block->queued = false;
        uint64_t state[ASSIGN_WORDS];
        memcpy(state, block->unassigned, sizeof(state));
        transfer(u, block, state, false, NULL);
        for (size_t edge = 0; edge < sizeof(block->next) / sizeof(*block->next); edge++) {
            uint32_t next = block->next[edge];
            if (next == count) continue;
            VAssignmentBlock *destination = &blocks[next];
            bool changed = !destination->reached;
            destination->reached = true;
            for (size_t word = 0; word < ASSIGN_WORDS; word++) {
                changed |= (state[word] & ~destination->unassigned[word]) != 0;
                destination->unassigned[word] |= state[word];
            }
            if (changed && !destination->queued) {
                destination->queued = true;
                pending[work++] = next;
            }
        }
    }
    VAssignment error = {0};
    for (uint32_t i = 0; i < count; i++)
        if (blocks[i].reached)
            transfer(u, &blocks[i], blocks[i].unassigned, true, &error);
    u->assignment_count = 0;
    if (error.name.len) {
        g_cf.diagnostic_file = vala_source_path(u, error.source);
        if (error.kind == V_ASSIGN_FALLTHROUGH)
            cf_die(error.line, "Vala: missing return in '%.*s'", CF_STR_FMT(error.name));
        cf_die(error.line, "Vala: possibly unassigned local variable '%.*s'", CF_STR_FMT(error.name));
    }
}
