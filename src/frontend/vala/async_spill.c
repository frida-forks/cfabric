#include "vala.h"

typedef struct {
    uint32_t first, end, jump;
    bool falls_through, suspends;
} ResumeBlock;

static Node *s_nodes;
static uint16_t *s_map;
static uint32_t *s_indices;
static ResumeBlock *s_blocks;
static uint64_t *s_liveness;
static size_t s_node_capacity, s_map_capacity, s_index_capacity, s_block_capacity, s_live_capacity;

static bool branches(uint8_t op) {
    return op == OP_JMP || op == OP_BRZ || op == OP_BRNZ;
}

static bool terminates(uint8_t op) {
    return branches(op) || op == OP_RET;
}

static void set_live(uint64_t *bits, uint32_t index) {
    bits[index / 64] |= UINT64_C(1) << (index % 64);
}

static void clear_live(uint64_t *bits, uint32_t index) {
    bits[index / 64] &= ~(UINT64_C(1) << (index % 64));
}

static bool is_live(const uint64_t *bits, uint32_t index) {
    return (bits[index / 64] >> (index % 64)) & 1;
}

static ResumeBlock *resume_blocks(VParser *p, const Node *nodes, uint32_t first, uint32_t count,
                                  uint32_t *total) {
    const VAsyncState *state = p->async;
    s_blocks = vala_reserve_scratch(s_blocks, &s_block_capacity, count, sizeof(*s_blocks));
    ResumeBlock *blocks = s_blocks;
    uint32_t *labels = s_indices;
    memset(labels, 0, (size_t)g_cf.label_count * sizeof(*labels));

    size_t point = 0;
    for (uint32_t i = 0, start = 0; i < count; i++) {
        if (nodes[i].op == OP_LABEL) labels[nodes[i].imm] = *total;
        bool suspend = point < state->count && first + i == state->points[point].suspend;
        if (suspend) point++;
        if (suspend || terminates(nodes[i].op) || i + 1 == count || nodes[i + 1].op == OP_LABEL) {
            uint8_t op = nodes[i].op;
            blocks[(*total)++] = (ResumeBlock){
                .first = start, .end = i + 1, .jump = UINT32_MAX, .suspends = suspend,
                .falls_through = op != OP_RET && op != OP_JMP && i + 1 < count,
            };
            start = i + 1;
        }
    }
    for (uint32_t i = 0; i < *total; i++) {
        const Node *last = &nodes[blocks[i].end - 1];
        if (branches(last->op)) blocks[i].jump = labels[last->imm];
    }
    return blocks;
}

static void live_through_block(uint64_t *live, const Node *nodes, const ResumeBlock *block,
                               uint32_t first, uint32_t count) {
    for (uint32_t i = block->end; i > block->first;) {
        const Node *node = &nodes[--i];
        clear_live(live, i);
        if (node->op == OP_FFLOP_WR) clear_live(live, count + node->imm);
        if (node->op == OP_FFLOP_RD) set_live(live, count + node->imm);
        uint16_t inputs[] = {node->in0, node->in1, node->in2};
        for (size_t j = 0; j < sizeof(inputs) / sizeof(*inputs); j++)
            if (inputs[j] >= first && inputs[j] < first + count) set_live(live, inputs[j] - first);
    }
}

static const uint64_t *find_persistent_values(VParser *p, const Node *nodes, uint32_t first,
                                              uint32_t count, size_t words) {
    uint32_t total = 0;
    ResumeBlock *blocks = resume_blocks(p, nodes, first, count, &total);
    size_t entries = ((size_t)total + 2) * words;
    s_liveness = vala_reserve_scratch(s_liveness, &s_live_capacity, entries, sizeof(*s_liveness));
    uint64_t *live = s_liveness;
    uint64_t *next = live + (size_t)total * words;
    uint64_t *persistent = next + words;
    memset(live, 0, entries * sizeof(*live));

    bool changed;
    do {
        changed = false;
        for (uint32_t i = total; i > 0;) {
            const ResumeBlock *block = &blocks[--i];
            for (size_t w = 0; w < words; w++) {
                next[w] = block->falls_through ? live[(i + 1) * words + w] : 0;
                if (block->jump != UINT32_MAX) next[w] |= live[block->jump * words + w];
            }
            live_through_block(next, nodes, block, first, count);
            uint64_t *current = live + i * words;
            if (memcmp(current, next, words * sizeof(*live))) {
                memcpy(current, next, words * sizeof(*live));
                changed = true;
            }
        }
    } while (changed);

    for (uint32_t i = 0; i < total; i++)
        if (blocks[i].suspends && blocks[i].falls_through)
            for (size_t w = 0; w < words; w++) persistent[w] |= live[(i + 1) * words + w];
    return persistent;
}

static uint32_t frame_storage(VParser *p, uint32_t size, uint32_t alignment) {
    VAsyncState *state = p->async;
    uint32_t offset = (state->size + alignment - 1) & ~(alignment - 1u);
    if (offset > INT32_MAX - size) cf_die(vala_line(p), "Vala: async frame is too large");
    state->size = offset + size;
    return offset;
}

static uint8_t spill_memory_kind(uint8_t flags) {
    if (!(flags & FLAG_FLOAT)) return MEM_I64;
    return flags & FLAG_F32 ? MEM_F32 : MEM_F64;
}

static uint16_t resume_input(VParser *p, const Node *nodes, const uint16_t *map, const uint32_t *slots,
                             uint32_t first, uint16_t wire) {
    if (wire == V_NONE || wire < first) return wire;
    uint32_t index = wire - first;
    if (!slots[index]) return map[index];
    uint8_t flags = nodes[index].flags & (FLAG_FLOAT | FLAG_F32 | FLAG_BOOL);
    return vala_node(p, OP_MEM_LD, flags | FLAG_PURE, spill_memory_kind(flags),
                     p->async->frame, V_NONE, V_NONE, slots[index]);
}

static Node resume_node(VParser *p, const Node *nodes, const uint16_t *map, const uint32_t *slots,
                        uint32_t first, uint32_t index) {
    Node node = nodes[index];
    node.in0 = resume_input(p, nodes, map, slots, first, node.in0);
    node.in1 = resume_input(p, nodes, map, slots, first, node.in1);
    node.in2 = resume_input(p, nodes, map, slots, first, node.in2);
    return node;
}

static uint16_t append_node(VParser *p, Node node) {
    uint16_t wire = vala_node(p, node.op, node.flags, node.aux, node.in0, node.in1, node.in2, node.imm);
    g_cf.nodes[wire].next = node.next;
    return wire;
}

void vala_preserve_async_values(VParser *p) {
    VAsyncState *state = p->async;
    if (!state->count) return;
    IPCore *core = p->core;
    /* Values from the prologue are recomputed by each call to the resume function. */
    uint32_t first = state->body_start, count = g_cf.node_count - first;
    uint32_t slot_count = count + core->num_locals;
    size_t words = (slot_count + 63) / 64;
    size_t index_count = slot_count > g_cf.label_count ? slot_count : g_cf.label_count;
    s_nodes = vala_reserve_scratch(s_nodes, &s_node_capacity, count, sizeof(*s_nodes));
    s_map = vala_reserve_scratch(s_map, &s_map_capacity, count, sizeof(*s_map));
    s_indices = vala_reserve_scratch(s_indices, &s_index_capacity, index_count, sizeof(*s_indices));
    Node *nodes = s_nodes;
    uint16_t *map = s_map;
    memcpy(nodes, g_cf.nodes + first, count * sizeof(*nodes));
    const uint64_t *persistent = find_persistent_values(p, nodes, first, count, words);
    /* The liveness blocks now carry their successors, so reuse the label index. */
    uint32_t *slots = s_indices;
    memset(slots, 0, (size_t)slot_count * sizeof(*slots));
    for (uint32_t i = 0; i < slot_count; i++)
        if (is_live(persistent, i)) slots[i] = frame_storage(p, 8, 8);

    uint32_t scratch = core->local_mem_bytes ? frame_storage(p, core->local_mem_bytes, 16) : 0;
    core->local_mem_bytes = 0;
    g_cf.node_count = first;
    /* Resume dispatch precedes its targets so the prologue values stay live along each forward edge. */
    vala_emit_async_dispatcher(p);
    for (uint32_t i = 0; i < count; i++) {
        Node node;
        if (nodes[i].op == OP_ARG) {
            Node args[MAX_CALL_ARGS];
            uint8_t used = 0;
            do {
                args[used++] = resume_node(p, nodes, map, slots, first, i++);
            } while (nodes[i].op == OP_ARG);
            node = resume_node(p, nodes, map, slots, first, i);
            /* The native backend expects the argument nodes immediately before the call. */
            for (uint8_t j = 0; j < used; j++) append_node(p, args[j]);
        } else {
            node = resume_node(p, nodes, map, slots, first, i);
        }
        if (node.op == OP_STACK_ADDR) {
            node.op = OP_ADD_IMM;
            node.in0 = state->frame;
            node.imm += scratch;
        } else if (node.op == OP_FFLOP_RD || node.op == OP_FFLOP_WR) {
            uint32_t slot = slots[count + node.imm];
            if (slot) {
                bool write = node.op == OP_FFLOP_WR;
                node.op = write ? OP_MEM_ST : OP_MEM_LD;
                if (write) node.in2 = node.in0;
                node.in0 = state->frame;
                node.aux = spill_memory_kind(node.flags);
                node.imm = slot;
            }
        }
        uint16_t wire = map[i] = append_node(p, node);
        if (slots[i]) {
            uint8_t flags = node.flags & (FLAG_FLOAT | FLAG_F32);
            vala_node(p, OP_MEM_ST, flags, spill_memory_kind(flags), state->frame, V_NONE, wire, slots[i]);
        }
    }
    for (size_t i = 0; i < state->count; i++)
        state->points[i].suspend = map[state->points[i].suspend - first];
}
