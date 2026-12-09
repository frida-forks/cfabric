#include "cfabric_ir.h"

#include <stdlib.h>

static uint32_t     s_param_type_count, s_body_param_count;
static size_t       s_param_type_capacity, s_body_param_capacity;

uint16_t cf_ir_update_refcount(uint16_t address, int32_t offset, bool retain, uint32_t overflow) {
    bool guard = retain && overflow != UINT32_MAX;
    if (g_cf.node_count > MAX_NODES - 4u - guard) cf_die(0, "netlist node limit exceeded");
    uint16_t count = cf_ir_append(OP_MEM_LD, FLAG_PURE, MEM_I64, address, WIRE_NONE, WIRE_NONE, offset);
    uint16_t one = cf_ir_append(OP_CONST, FLAG_PURE | FLAG_NONNEG, 0,
                                WIRE_NONE, WIRE_NONE, WIRE_NONE, cf_add_const(1));
    count = cf_ir_append(retain ? OP_ADD : OP_SUB, FLAG_PURE, 0, count, one, WIRE_NONE, 0);
    if (guard) cf_ir_append(OP_BRZ, 0, 0, count, WIRE_NONE, WIRE_NONE, overflow);
    cf_ir_append(OP_MEM_ST, 0, MEM_I64, address, WIRE_NONE, count, offset);
    return count;
}

typedef struct {
    uint32_t length, next;
} ArrayDimension;

static ArrayDimension *s_array_shape;
static uint32_t s_array_shapes;
static size_t s_array_capacity;

void cf_reset_ir(void) {
    g_cf.node_count = 0;
    g_cf.const_count = 0;
    g_cf.label_count = 0;
    g_cf.switch_tbl_count = 0;
    g_cf.switch_lbl_count = 0;
    g_cf.struct_count = 0;
    g_cf.global_count = 0;
    g_cf.global_init_count = 0;
    g_cf.data_used = 0;
    g_cf.static_bss_size = 0;
    g_cf.extern_count = 0;
    g_cf.required_libraries = 0;
    g_cf.core_count = 0;
    g_cf.init_core_id = -1;
    g_cf.main_core_id = -1;
    g_cf.fn_sig_count = 0;
    g_cf.stat_mux_gates = 0;
    g_cf.stat_tail_calls = 0;
    g_cf.object_ir_batched = false;
    g_cf.function_gc_prepared = false;
    g_cf.partial_object_ir = false;
    s_param_type_count = 0;
    s_body_param_count = 0;
    s_array_shapes = 0;
}

void cf_reset_core(IPCore *core) {
    *core = (IPCore){.slots = core->slots, .slot_capacity = core->slot_capacity};
}

const GlobalInit *cf_global_initializers(uint32_t *count) {
    *count = g_cf.global_init_count;
    return g_cf.global_inits;
}

void cf_record_global_initializer(GlobalInit init) {
    static size_t allocated;
    if (g_cf.global_init_count == allocated) {
        size_t capacity = allocated ? 2 * allocated : 1024;
        if (capacity > UINT32_MAX || capacity > SIZE_MAX / sizeof(*g_cf.global_inits))
            cf_die(0, "global initializer table overflow");
        GlobalInit *inits = realloc(g_cf.global_inits, capacity * sizeof(*inits));
        if (!inits) cf_die(0, "cannot grow global initializer table");
        g_cf.global_inits = inits;
        allocated = capacity;
    }
    g_cf.global_inits[g_cf.global_init_count++] = init;
}

uint32_t cf_add_const(int64_t value) {
    static size_t capacity;
    if (g_cf.const_count == capacity) {
        size_t next = capacity ? capacity * 2 : 1024;
        if (next > INT32_MAX || next > SIZE_MAX / sizeof(*g_cf.consts))
            cf_die(0, "constant pool overflow");
        int64_t *consts = realloc(g_cf.consts, next * sizeof(*consts));
        if (!consts) cf_die(0, "cannot grow constant pool");
        g_cf.consts = consts;
        capacity = next;
    }
    uint32_t id = g_cf.const_count++;
    g_cf.consts[id] = value;
    return id;
}

uint32_t cf_reserve_literal(size_t length) {
    static size_t capacity;
    uint32_t offset = g_cf.str_used;
    if (length > INT32_MAX - offset) cf_die(0, "literal pool overflow");
    size_t required = offset + length;
    if (required > capacity) {
        size_t next = capacity ? capacity * 2 : 4096;
        if (next < required || next > INT32_MAX) next = required;
        char *pool = realloc(g_cf.str_pool, next);
        if (!pool) cf_die(0, "cannot grow literal pool");
        g_cf.str_pool = pool;
        capacity = next;
    }
    g_cf.str_used = (uint32_t)required;
    return offset;
}

uint32_t cf_store_literal(const void *data, size_t length) {
    uint32_t offset = cf_reserve_literal(length);
    memcpy(g_cf.str_pool + offset, data, length);
    return offset;
}

static void *grow_param_pool(void *entries, size_t *capacity, size_t needed, size_t entry_size) {
    size_t next = *capacity ? *capacity * 2 : 256;
    if (next < needed) next = needed;
    if (next > SIZE_MAX / entry_size) cf_die(0, "function parameter table overflow");
    void *grown = realloc(entries, next * entry_size);
    if (!grown) cf_die(0, "cannot grow function parameter table");
    *capacity = next;
    return grown;
}

uint32_t cf_reserve_param_types(uint8_t count) {
    uint32_t offset = s_param_type_count;
    if (count > UINT32_MAX - offset) cf_die(0, "function parameter table overflow");
    uint32_t needed = offset + count;
    if (needed > s_param_type_capacity) {
        g_cf.param_types = grow_param_pool(g_cf.param_types, &s_param_type_capacity,
                                         needed, sizeof(*g_cf.param_types));
    }
    s_param_type_count = needed;
    return offset;
}

uint32_t cf_save_body_params(const CfStr *names, uint8_t count) {
    uint32_t offset = s_body_param_count;
    /* At most MAX_CORES functions with MAX_CALL_ARGS parameters per unit. */
    uint32_t needed = offset + count;
    if (needed > s_body_param_capacity) {
        g_cf.body_params = grow_param_pool(g_cf.body_params, &s_body_param_capacity,
                                         needed, sizeof(*g_cf.body_params));
    }
    for (uint8_t i = 0; i < count; i++) {
        g_cf.body_params[offset + i] = (FunctionParam){.name = names[i]};
    }
    s_body_param_count = needed;
    return offset;
}

uint32_t cf_array_dimension(uint32_t length, uint32_t next, int line) {
    for (uint32_t i = 0; i < s_array_shapes; i++) {
        if (s_array_shape[i].length == length && s_array_shape[i].next == next) return i + 1;
    }
    if (s_array_shapes == s_array_capacity) {
        size_t capacity = s_array_capacity ? 2 * s_array_capacity : 32;
        if (capacity > UINT32_MAX || capacity > SIZE_MAX / sizeof(*s_array_shape))
            cf_die(line, "array shape table overflow");
        ArrayDimension *shape = realloc(s_array_shape, capacity * sizeof(*shape));
        if (!shape) cf_die(line, "cannot grow array shape table");
        s_array_shape = shape;
        s_array_capacity = capacity;
    }
    s_array_shape[s_array_shapes++] = (ArrayDimension){length, next};
    return s_array_shapes;
}

CType cf_array_element(CType t) {
    if (t.inner_shape) {
        ArrayDimension dim = s_array_shape[t.inner_shape - 1];
        t.array_len = dim.length;
        t.inner_shape = dim.next;
    } else {
        t.is_array = 0;
        t.array_len = 0;
    }
    return t;
}
