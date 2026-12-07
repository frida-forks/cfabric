#include "vala.h"

static VExpr pointer(uint16_t wire) { return vala_value(VP(TY_VOID), wire); }

static VExpr payload(VType type, uint16_t context) {
    return (VExpr){.type = type, .place = V_MEMORY, .wire = context, .offset = V_CONTEXT_PAYLOAD,
                   .managed_string = vala_owns_string(type), .length = V_NONE};
}

static IPCore *begin_core(VParser *p, uint16_t id) {
    IPCore *core = p->core = &g_cf.cores[id];
    core->start_node = g_cf.node_count;
    return core;
}

static void end_core(VParser *p, VExpr result) {
    vala_node(p, OP_RET, vala_flags(result.type), 0, result.wire, V_NONE, V_NONE, 0);
    p->core->end_node = g_cf.node_count;
    p->core->local_mem_bytes = (p->core->local_mem_bytes + 15u) & ~15u;
}

static VType native_callback_type(VType type) {
    return !vala_posix_profile() && vala_types_equal(type, VT(TY_BOOL)) ? VT(TY_I32) : type;
}

uint16_t vala_native_callback(VParser *p, VExpr value, enum VCallbackScope scope, VExpr *args) {
    VUnit *u = p->unit;
    VDelegate *delegate = &u->delegates[value.type.base - V_DELEGATE_BASE];
    bool once = scope == V_CALLBACK_ONCE;
    if (!delegate->native_callback[once]) {
        uint8_t count = delegate->count + 1 + (delegate->error_count != 0);
        delegate->native_callback[once] = vala_native_core(p, "native_callback", count) + 1;
    }
    if (u->native_callback_cleanup == V_NONE)
        u->native_callback_cleanup = vala_native_core(p, "native_callback_cleanup", 1);

    VExpr data = {.type = VP(TY_VOID), .place = V_SLOT, .wire = vala_slot(p, VP(TY_VOID))};
    uint16_t zero = vala_int(p, 0);
    vala_assign(p, data, pointer(zero), true);
    uint32_t done = cf_new_label(vala_line(p));
    vala_branch(p, OP_BRZ, value.wire, done);
    uint16_t context = vala_context_new(p, 2 * cf_ptr_size(), u->native_callback_cleanup);
    vala_box_retain(p, value.length);
    vala_store_pointer(p, context, V_CONTEXT_PAYLOAD, value.wire);
    vala_store_pointer(p, context, V_CONTEXT_PAYLOAD + cf_ptr_size(), value.length == V_NONE ? zero : value.length);
    vala_assign(p, data, pointer(context), true);
    vala_branch(p, OP_LABEL, V_NONE, done);
    data = vala_rvalue(p, data);
    uint16_t callback = vala_core_pointer(p, delegate->native_callback[once] - 1);
    args[0] = pointer(vala_node(p, OP_MUX, FLAG_PURE, 0, callback, zero, data.wire, 0));
    args[1] = data;
    if (scope == V_CALLBACK_NOTIFIED) {
        uint16_t destroy = vala_core_pointer(p, vala_context_destroy(p));
        args[2] = pointer(vala_node(p, OP_MUX, FLAG_PURE, 0, destroy, zero, data.wire, 0));
    }
    return scope == V_CALLBACK_CALL ? data.wire : V_NONE;
}

static void emit_native_callback(VParser *p, VType type, uint16_t core, bool once) {
    const VDelegate *delegate = &p->unit->delegates[type.base - V_DELEGATE_BASE];
    IPCore *native = begin_core(p, core);
    native->ret_type = vala_abi_type(native_callback_type(delegate->result));
    VExpr args[MAX_CALL_ARGS];
    uint16_t context = V_NONE;
    uint8_t index = 0;
    for (uint8_t i = 0; i <= delegate->count; i++) {
        VType abi = VP(TY_VOID);
        if (i != delegate->target_index)
            abi = native_callback_type(p->unit->params[delegate->params + index].type);
        g_cf.param_types[native->param_offset + i] = vala_abi_type(abi);
        uint16_t wire = vala_read_parameter(p, abi);
        if (i == delegate->target_index) context = wire;
        else args[index++] = vala_value(abi, wire);
    }
    VExpr error = {0};
    if (delegate->error_count) {
        VType type = {.base = TY_VOID, .stars = 2};
        g_cf.param_types[native->param_offset + delegate->count + 1] = vala_abi_type(type);
        error = vala_value(type, vala_read_parameter(p, type));
    }
    if (!once) vala_box_retain(p, context);
    for (uint8_t i = 0; i < delegate->count; i++) {
        VType type = p->unit->params[delegate->params + i].type;
        args[i] = vala_convert(p, args[i], type, true);
    }
    VExpr callee = vala_rvalue(p, payload(type, context));
    uint16_t result = vala_invoke_delegate(p, callee, args, delegate->count, error);
    vala_box_release(p, context);
    end_core(p, vala_value(delegate->result, result));
}

static void emit_bound_delegate(VParser *p, const VBoundDelegate *bound) {
    const VDelegate *delegate = &p->unit->delegates[bound->type.base - V_DELEGATE_BASE];
    IPCore *core = begin_core(p, bound->core);
    core->ret_type = vala_abi_type(delegate->result);
    VExpr args[MAX_CALL_ARGS];
    for (uint8_t i = 0; i < delegate->count; i++) {
        VType type = p->unit->params[delegate->params + i].type;
        g_cf.param_types[core->param_offset + i] = vala_abi_type(type);
        args[i] = vala_value(type, vala_read_parameter(p, type));
    }
    uint16_t context = vala_read_parameter(p, VP(TY_VOID));
    VFunction wrapper = {.result = delegate->result, .errors = delegate->errors, .error_count = delegate->error_count};
    p->function = &wrapper;
    p->error_out = V_NONE;
    if (delegate->error_count) {
        VType error = {.base = TY_VOID, .stars = 2};
        g_cf.param_types[core->param_offset + delegate->count + 1] = vala_abi_type(error);
        p->error_out = vala_read_parameter(p, error);
    }
    VExpr receiver = vala_rvalue(p, payload(bound->receiver, context));
    receiver.base_receiver = bound->base_receiver;
    VExpr value = vala_call_function(p, &p->unit->functions[bound->method], receiver, args, delegate->count);
    end_core(p, value);
    p->function = NULL;
}

void vala_emit_delegates(VParser *p) {
    VUnit *u = p->unit;
    VExpr empty = vala_value(VT(TY_VOID), V_NONE);
    p->local_count = 0;
    p->error_scope = p->finally_boundary = NULL;
    p->temporaries = NULL;
    p->constructor_object = p->inside_finally = false;
    for (size_t i = 0; i < u->bound_delegate_count; i++) emit_bound_delegate(p, &u->bound_delegates[i]);
    for (size_t i = 0; i < u->box_cleanup_count; i++) {
        VBoxCleanup box = u->box_cleanups[i];
        begin_core(p, box.core);
        VExpr value = payload(box.type, vala_read_parameter(p, VP(TY_VOID)));
        value.owned_reference = true;
        vala_discard(p, value);
        end_core(p, empty);
    }
    for (size_t i = 0; i < u->closure_cleanup_count; i++) {
        VClosureCleanup closure = u->closure_cleanups[i];
        begin_core(p, closure.core);
        uint16_t context = vala_read_parameter(p, VP(TY_VOID));
        for (uint32_t j = closure.first; j < closure.end; j++)
            if (u->captures[j].boxed)
                vala_box_release(p, vala_load_pointer(p, context, (int32_t)u->captures[j].offset));
        end_core(p, empty);
    }
    if (u->native_callback_cleanup != V_NONE) {
        begin_core(p, u->native_callback_cleanup);
        uint16_t context = vala_read_parameter(p, VP(TY_VOID));
        vala_box_release(p, vala_load_pointer(p, context, V_CONTEXT_PAYLOAD + cf_ptr_size()));
        end_core(p, empty);
    }
    for (uint16_t i = 0; i < u->delegate_count; i++)
        for (uint8_t once = 0; once < 2; once++)
            if (u->delegates[i].native_callback[once])
                emit_native_callback(p, VT(V_DELEGATE_BASE + i), u->delegates[i].native_callback[once] - 1, once);
}
