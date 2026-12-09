#include "vala.h"

static VExpr pointer(uint16_t wire) { return vala_value(VP(TY_VOID), wire); }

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

static void write_callback_references(VParser *p, const VDelegate *delegate, const VExpr *args,
                                      const uint16_t *references, uint16_t error, bool to_native) {
    for (uint8_t i = 0; i < delegate->count; i++) {
        const VParam *param = &p->unit->params[delegate->params + i];
        if (!vala_native_bool_reference(param)) continue;
        uint8_t slot = i + (!to_native && i >= delegate->target_index);
        uint32_t done = cf_new_label(vala_line(p));
        if (param->mode == V_OUT) {
            vala_branch(p, OP_BRZ, references[i], done);
            if (error != V_NONE) {
                uint32_t write = cf_new_label(vala_line(p));
                vala_branch(p, OP_BRZ, error, write);
                vala_branch(p, OP_BRNZ, vala_load_pointer(p, error, 0), done);
                vala_branch(p, OP_LABEL, V_NONE, write);
            }
        }
        vala_write_bool_reference(p, references[i], args[slot].wire, to_native);
        vala_branch(p, OP_LABEL, V_NONE, done);
    }
}

static uint16_t native_callback_pointer(VParser *p, VDelegate *delegate, enum VNativeCallback kind) {
    if (!delegate->native_callback[kind]) {
        uint8_t count = delegate->count + 1 + (delegate->error_count != 0);
        delegate->native_callback[kind] = vala_native_core(p, "native_callback", count) + 1;
    }
    return vala_core_pointer(p, delegate->native_callback[kind] - 1);
}

uint16_t vala_native_callback(VParser *p, VExpr value, enum VCallbackScope scope, VExpr *args) {
    VUnit *u = p->unit;
    VDelegate *delegate = &u->delegates[value.type.base - V_DELEGATE_BASE];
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
    uint16_t callback = native_callback_pointer(p, delegate,
        scope == V_CALLBACK_ONCE ? V_NATIVE_CALLBACK_ONCE : V_NATIVE_CALLBACK_RETAINED);
    args[0] = pointer(vala_node(p, OP_MUX, FLAG_PURE, 0, callback, zero, data.wire, 0));
    args[1] = data;
    if (scope == V_CALLBACK_NOTIFIED) {
        uint16_t destroy = vala_core_pointer(p, vala_context_destroy(p));
        args[2] = pointer(vala_node(p, OP_MUX, FLAG_PURE, 0, destroy, zero, data.wire, 0));
    }
    return scope == V_CALLBACK_CALL ? data.wire : V_NONE;
}

static uint16_t export_borrowed_delegate(VParser *p, VExpr value, uint16_t target) {
    VDelegate *delegate = &p->unit->delegates[value.type.base - V_DELEGATE_BASE];
    VType ptr = VP(TY_VOID);
    VExpr callback = {.type = ptr, .place = V_SLOT, .wire = vala_slot(p, ptr)};
    VExpr data = {.type = ptr, .place = V_SLOT, .wire = vala_slot(p, ptr)};
    uint16_t nil = vala_int(p, 0);
    uint16_t context = value.length == V_NONE ? nil : value.length;
    vala_assign(p, callback, pointer(nil), true);
    vala_assign(p, data, pointer(nil), true);
    uint32_t done = cf_new_label(vala_line(p)), local = cf_new_label(vala_line(p));
    vala_branch(p, OP_BRZ, value.wire, done);
    uint16_t tag = vala_op(p, OP_AND, context, vala_int(p, V_CONTEXT_BORROWED));
    vala_branch(p, OP_BRZ, tag, local);
    /* Forward the native callback and target before releasing the import adapter. */
    uint16_t adapter = vala_untag_context(p, context);
    vala_assign(p, callback, pointer(vala_load_pointer(p, adapter, V_CLOSURE_PAYLOAD)), true);
    vala_assign(p, data, pointer(vala_load_pointer(p, adapter, V_CLOSURE_PAYLOAD + cf_ptr_size())), true);
    vala_branch(p, OP_JMP, V_NONE, done);
    vala_branch(p, OP_LABEL, V_NONE, local);
    uint16_t closure = native_callback_pointer(p, delegate, V_NATIVE_CALLBACK_BORROWED_CLOSURE);
    uint16_t function = native_callback_pointer(p, delegate, V_NATIVE_CALLBACK_BORROWED_FUNCTION);
    vala_assign(p, callback, pointer(vala_node(p, OP_MUX, FLAG_PURE, 0, closure, function, context, 0)), true);
    vala_assign(p, data, pointer(vala_node(p, OP_MUX, FLAG_PURE, 0, context, value.wire, context, 0)), true);
    vala_branch(p, OP_LABEL, V_NONE, done);
    uint32_t skip = cf_new_label(vala_line(p));
    vala_branch(p, OP_BRZ, target, skip);
    vala_store_pointer(p, target, 0, vala_rvalue(p, data).wire);
    vala_branch(p, OP_LABEL, V_NONE, skip);
    vala_discard(p, value);
    return vala_rvalue(p, callback).wire;
}

uint16_t vala_export_native_delegate(VParser *p, VExpr value, uint16_t target, uint16_t destroy) {
    if (value.type.unowned) return export_borrowed_delegate(p, value, target);
    const VDelegate *delegate = &p->unit->delegates[value.type.base - V_DELEGATE_BASE];
    bool can_unwrap = value.owned_reference && value.length != V_NONE && delegate->native_import &&
                      (g_cf.target_arch == ARCH_ARM64 || g_cf.target_arch == ARCH_X64);
    VType ptr = VP(TY_VOID);
    VExpr callback;
    uint32_t done = cf_new_label(vala_line(p));
    if (can_unwrap) {
        callback = (VExpr){.type = ptr, .place = V_SLOT, .wire = vala_slot(p, ptr)};
        uint32_t wrap = cf_new_label(vala_line(p));
        uint16_t entry = vala_core_pointer(p, delegate->native_import - 1);
        uint16_t match = vala_node(p, OP_CMP, FLAG_PURE | FLAG_BOOL, CC_EQ, entry, value.wire, V_NONE, 0);
        vala_branch(p, OP_BRZ, match, wrap);
        uint16_t context = value.length;
        uint16_t tag = vala_op(p, OP_AND, context, vala_int(p, V_CONTEXT_BORROWED));
        vala_branch(p, OP_BRNZ, tag, wrap);
        uint16_t count = vala_node(p, OP_ATOMIC_LD, 0, MEM_U32, context, V_NONE, V_NONE, ATOMIC_ACQUIRE);
        uint16_t unique = vala_node(p, OP_CMP, FLAG_PURE | FLAG_BOOL, CC_EQ, count, vala_int(p, 1), V_NONE, 0);
        vala_branch(p, OP_BRZ, unique, wrap);
        /* Transfer the original native callback out of its last Vala reference. */
        uint32_t word = cf_ptr_size();
        vala_assign(p, callback, pointer(vala_load_pointer(p, context, V_CLOSURE_PAYLOAD)), true);
        vala_store_pointer(p, target, 0, vala_load_pointer(p, context, V_CLOSURE_PAYLOAD + word));
        vala_store_pointer(p, destroy, 0, vala_load_pointer(p, context, V_CLOSURE_PAYLOAD + 2 * word));
        vala_store_pointer(p, context, V_CLOSURE_PAYLOAD + 2 * word, vala_int(p, 0));
        vala_box_release(p, context);
        vala_branch(p, OP_JMP, V_NONE, done);
        vala_branch(p, OP_LABEL, V_NONE, wrap);
    }
    VExpr parts[3];
    vala_native_callback(p, value, V_CALLBACK_NOTIFIED, parts);
    vala_store_pointer(p, target, 0, parts[1].wire);
    vala_store_pointer(p, destroy, 0, parts[2].wire);
    vala_discard(p, value);
    if (!can_unwrap) return parts[0].wire;
    vala_assign(p, callback, parts[0], true);
    vala_branch(p, OP_LABEL, V_NONE, done);
    return vala_rvalue(p, callback).wire;
}

VExpr vala_native_closure(VParser *p, VExpr delegate) {
    VUnit *u = p->unit;
    if (!u->native_closure_cleanup)
        u->native_closure_cleanup = vala_native_core(p, "native_closure_cleanup", 2) + 1;
    VExpr args[3];
    vala_native_callback(p, delegate, V_CALLBACK_NOTIFIED, args);
    VType type = VP(TY_VOID);
    VExpr result = {.type = type, .place = V_SLOT, .wire = vala_slot(p, type)};
    vala_assign(p, result, pointer(vala_int(p, 0)), true);
    uint32_t done = cf_new_label(vala_line(p));
    vala_branch(p, OP_BRZ, args[0].wire, done);
    args[2] = pointer(vala_core_pointer(p, u->native_closure_cleanup - 1));
    const VBinding construct = {.path = "GClosure", .symbol = "g_cclosure_new", .result = type,
                                .params = {type, type, type}, .count = 3, .flags = V_BIND_GOBJECT};
    vala_assign(p, result, vala_call_binding(p, &construct, args, 3), true);
    vala_branch(p, OP_LABEL, V_NONE, done);
    return vala_rvalue(p, result);
}

uint16_t vala_delegate_ref_alias(VParser *p, const VDelegateReference *prior, uint8_t count,
                                 VType type, uint16_t address) {
    uint16_t alias = V_NONE;
    for (uint8_t i = 0; i < count; i++) {
        if (!vala_types_equal(prior[i].type, type) || prior[i].type.unowned != type.unowned) continue;
        uint16_t same = vala_node(p, OP_CMP, FLAG_PURE | FLAG_BOOL, CC_EQ, address, prior[i].address, V_NONE, 0);
        uint16_t other = alias == V_NONE ? vala_int(p, 0) : alias;
        alias = vala_node(p, OP_MUX, FLAG_PURE, 0, prior[i].storage, other, same, 0);
    }
    return alias;
}

uint16_t vala_native_delegate_reference(VParser *p, VType type, uint16_t destination,
                                       enum VParamMode mode, uint16_t alias, VExpr *args) {
    uint32_t word = cf_ptr_size();
    uint16_t storage = vala_stack(p, 3 * word, word);
    uint32_t ready = cf_new_label(vala_line(p));
    if (alias != V_NONE) vala_branch(p, OP_BRNZ, alias, ready);
    if (mode == V_REF) {
        VExpr callee = vala_rvalue(p, (VExpr){.type = type, .place = V_MEMORY, .wire = destination});
        uint16_t target = vala_node(p, OP_ADD_IMM, FLAG_PURE, 0, storage, V_NONE, V_NONE, word);
        uint16_t destroy = type.unowned ? V_NONE
            : vala_node(p, OP_ADD_IMM, FLAG_PURE, 0, storage, V_NONE, V_NONE, 2 * word);
        uint16_t callback = vala_export_native_delegate(p, callee, target, destroy);
        vala_store_pointer(p, storage, 0, callback);
    } else {
        vala_copy(p, storage, V_NONE, 3 * word, word);
    }
    if (alias != V_NONE) {
        vala_branch(p, OP_LABEL, V_NONE, ready);
        storage = vala_node(p, OP_MUX, FLAG_PURE, 0, alias, storage, alias, 0);
    }
    VType address = {.base = TY_VOID, .stars = 2};
    for (uint8_t i = 0; i < 3 - type.unowned; i++) {
        uint16_t slot = i ? vala_node(p, OP_ADD_IMM, FLAG_PURE, 0, storage, V_NONE, V_NONE, i * word) : storage;
        args[i] = vala_value(address, slot);
    }
    return storage;
}

static void release_native_data(VParser *p, uint16_t destroy, uint16_t data) {
    uint32_t done = cf_new_label(vala_line(p));
    vala_branch(p, OP_BRZ, destroy, done);
    VExpr arg = pointer(data);
    vala_call_abi(p, OP_CALL_IND, destroy, VT(TY_VOID), &arg, 1, 1);
    vala_branch(p, OP_LABEL, V_NONE, done);
}

VExpr vala_adopt_native_delegate(VParser *p, VType type, uint16_t storage, bool preserve_native) {
    VUnit *u = p->unit;
    VDelegate *delegate = &u->delegates[type.base - V_DELEGATE_BASE];
    bool throws = delegate->error_count != 0;
    uint32_t word = cf_ptr_size();
    uint16_t fn = vala_load_pointer(p, storage, 0);
    uint16_t data = vala_load_pointer(p, storage, word);
    uint16_t destroy = type.unowned ? V_NONE : vala_load_pointer(p, storage, 2 * word);
    VExpr callee = {.type = VP(TY_VOID), .place = V_SLOT, .wire = vala_slot(p, VP(TY_VOID))};
    VExpr context = {.type = VP(TY_VOID), .place = V_SLOT, .wire = vala_slot(p, VP(TY_VOID))};
    uint16_t nil = vala_int(p, 0);
    vala_assign(p, callee, pointer(nil), true);
    vala_assign(p, context, pointer(nil), true);
    uint32_t empty = cf_new_label(vala_line(p)), done = cf_new_label(vala_line(p));
    vala_branch(p, OP_BRZ, fn, empty);
    if (!type.unowned && !preserve_native && delegate->native_callback[V_NATIVE_CALLBACK_RETAINED]) {
        uint32_t foreign = cf_new_label(vala_line(p));
        uint16_t thunk = vala_core_pointer(p, delegate->native_callback[V_NATIVE_CALLBACK_RETAINED] - 1);
        uint16_t release = vala_core_pointer(p, vala_context_destroy(p));
        uint16_t same_thunk = vala_node(p, OP_CMP, FLAG_PURE | FLAG_BOOL, CC_EQ, thunk, fn, V_NONE, 0);
        uint16_t same_release = vala_node(p, OP_CMP, FLAG_PURE | FLAG_BOOL, CC_EQ, release, destroy, V_NONE, 0);
        vala_branch(p, OP_BRZ, vala_op(p, OP_AND, same_thunk, same_release), foreign);
        /* Reuse the Vala delegate when C returns a callback we exported. */
        uint16_t original = vala_load_pointer(p, data, V_CONTEXT_PAYLOAD + word);
        vala_box_retain(p, original);
        vala_assign(p, callee, pointer(vala_load_pointer(p, data, V_CONTEXT_PAYLOAD)), true);
        vala_assign(p, context, pointer(original), true);
        vala_box_release(p, data);
        vala_branch(p, OP_JMP, V_NONE, done);
        vala_branch(p, OP_LABEL, V_NONE, foreign);
    }
    if (!delegate->native_import)
        delegate->native_import = vala_native_core(p, "imported_callback", delegate->count + 1 + throws) + 1;
    if (!type.unowned && u->native_import_cleanup == V_NONE)
        u->native_import_cleanup = vala_native_core(p, "native_import_cleanup", 1);
    uint16_t entry = vala_core_pointer(p, delegate->native_import - 1);
    uint16_t address = vala_closure_context(p, (type.unowned ? 2 : 3) * word,
                                           type.unowned ? V_NONE : u->native_import_cleanup, entry);
    vala_store_pointer(p, address, V_CLOSURE_PAYLOAD, fn);
    vala_store_pointer(p, address, V_CLOSURE_PAYLOAD + word, data);
    if (!type.unowned) vala_store_pointer(p, address, V_CLOSURE_PAYLOAD + 2 * word, destroy);
    vala_assign(p, callee, pointer(entry), true);
    if (type.unowned)
        address = vala_op(p, OP_OR, address, vala_int(p, V_CONTEXT_BORROWED));
    vala_assign(p, context, pointer(address), true);
    vala_branch(p, OP_JMP, V_NONE, done);
    vala_branch(p, OP_LABEL, V_NONE, empty);
    if (!type.unowned) release_native_data(p, destroy, data);
    vala_branch(p, OP_LABEL, V_NONE, done);
    VExpr value = vala_value(type, vala_rvalue(p, callee).wire);
    value.length = vala_rvalue(p, context).wire;
    value.owned_reference = true;
    value.borrowed_delegate_ref = type.unowned;
    return value;
}

static void emit_native_callback(VParser *p, VType type, uint16_t core, enum VNativeCallback kind) {
    const VDelegate *delegate = &p->unit->delegates[type.base - V_DELEGATE_BASE];
    IPCore *native = begin_core(p, core);
    native->ret_type = vala_abi_type(native_callback_type(delegate->result));
    VExpr args[MAX_CALL_ARGS];
    uint16_t references[MAX_CALL_ARGS];
    uint16_t context = V_NONE;
    uint8_t index = 0;
    for (uint8_t i = 0; i <= delegate->count; i++) {
        VType abi = VP(TY_VOID);
        if (i != delegate->target_index) {
            const VParam *param = &p->unit->params[delegate->params + index];
            abi = vala_native_bool_reference(param) ? VP(TY_I32) : native_callback_type(param->type);
        }
        g_cf.param_types[native->param_offset + i] = vala_abi_type(abi);
        uint16_t wire = vala_read_parameter(p, abi);
        if (i == delegate->target_index) context = wire;
        else args[index++] = vala_value(abi, wire);
    }
    VExpr error = {.wire = V_NONE};
    if (delegate->error_count) {
        VType type = {.base = TY_VOID, .stars = 2};
        g_cf.param_types[native->param_offset + delegate->count + 1] = vala_abi_type(type);
        error = vala_value(type, vala_read_parameter(p, type));
    }
    bool has_context = kind != V_NATIVE_CALLBACK_BORROWED_FUNCTION;
    if (has_context && kind != V_NATIVE_CALLBACK_ONCE) vala_box_retain(p, context);
    for (uint8_t i = 0; i < delegate->count; i++) {
        const VParam *param = &p->unit->params[delegate->params + i];
        if (vala_native_bool_reference(param)) {
            references[i] = args[i].wire;
            args[i] = vala_value(param->type, vala_bridge_bool_reference(p, references[i], param->mode, false));
        } else {
            args[i] = vala_convert(p, args[i], param->type, true);
        }
    }
    VExpr callee = vala_value(type, context);
    if (kind == V_NATIVE_CALLBACK_BORROWED_CLOSURE) {
        callee.wire = vala_load_pointer(p, context, V_CLOSURE_ENTRY);
        callee.length = context;
    } else if (has_context) {
        callee = vala_rvalue(p, vala_box_place(type, context));
    }
    uint16_t result = vala_invoke_delegate(p, callee, args, delegate->count, error);
    write_callback_references(p, delegate, args, references, error.wire, true);
    if (has_context) vala_box_release(p, context);
    end_core(p, vala_value(delegate->result, result));
}

static void emit_native_import(VParser *p, const VDelegate *delegate) {
    IPCore *core = begin_core(p, delegate->native_import - 1);
    core->ret_type = vala_abi_type(delegate->result);
    VExpr args[MAX_CALL_ARGS];
    uint16_t references[MAX_CALL_ARGS];
    for (uint8_t i = 0; i < delegate->count; i++) {
        VType type = p->unit->params[delegate->params + i].type;
        g_cf.param_types[core->param_offset + i] = vala_abi_type(type);
        uint8_t target = i + (i >= delegate->target_index);
        args[target] = vala_value(type, vala_read_parameter(p, type));
    }
    uint16_t context = vala_untag_context(p, vala_read_parameter(p, VP(TY_VOID)));
    uint8_t count = delegate->count + 1;
    uint16_t error = V_NONE;
    if (delegate->error_count) {
        VType type = {.base = TY_VOID, .stars = 2};
        g_cf.param_types[core->param_offset + count] = vala_abi_type(type);
        error = vala_read_parameter(p, type);
        args[count++] = vala_value(type, error);
    }
    for (uint8_t i = 0; i <= delegate->count; i++) {
        if (i == delegate->target_index) {
            args[i] = pointer(vala_load_pointer(p, context, V_CLOSURE_PAYLOAD + cf_ptr_size()));
            continue;
        }
        uint8_t index = i - (i > delegate->target_index);
        const VParam *param = &p->unit->params[delegate->params + index];
        if (vala_native_bool_reference(param)) {
            references[index] = args[i].wire;
            args[i] = vala_value(VP(TY_I32), vala_bridge_bool_reference(p, args[i].wire, param->mode, true));
        } else {
            args[i] = vala_convert(p, args[i], native_callback_type(args[i].type), true);
        }
    }
    uint16_t fn = vala_load_pointer(p, context, V_CLOSURE_PAYLOAD);
    VType result = native_callback_type(delegate->result);
    uint16_t wire = vala_call_abi(p, OP_CALL_IND, fn, result, args, count, count);
    write_callback_references(p, delegate, args, references, error, false);
    end_core(p, vala_convert(p, vala_value(result, wire), delegate->result, true));
}

static void emit_bound_delegate(VParser *p, const VBoundDelegate *bound) {
    const VDelegate *delegate = &p->unit->delegates[bound->type.base - V_DELEGATE_BASE];
    IPCore *core = begin_core(p, bound->core);
    core->ret_type = vala_abi_type(delegate->result);
    VExpr args[MAX_CALL_ARGS];
    for (uint8_t i = 0; i < delegate->count; i++) {
        const VParam *param = &p->unit->params[delegate->params + i];
        VType type = param->type;
        g_cf.param_types[core->param_offset + i] = vala_abi_type(type);
        args[i] = vala_value(type, vala_read_parameter(p, type));
        args[i].argument_mode = param->mode;
        args[i].assignment_out = param->mode == V_OUT;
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
    VExpr storage = vala_box_place(bound->receiver, context);
    storage.offset = V_CLOSURE_PAYLOAD;
    VExpr receiver = vala_rvalue(p, storage);
    receiver.base_receiver = bound->base_receiver;
    VExpr value = vala_call_function(p, &p->unit->functions[bound->method], receiver, args, delegate->count);
    end_core(p, value);
    p->function = NULL;
}

static bool signal_type_compatible(VParser *p, VType from, VType to) {
    return vala_types_equal(from, to) || vala_is_subtype(p, from, to);
}

uint16_t vala_signal_method(VParser *p, VNativeSignal signal, const VSignalReference *reference) {
    const VFunction *method = reference->method;
    bool sender = method->count == signal.count + 1;
    if ((!sender && method->count > signal.count) ||
        !signal_type_compatible(p, method->result, signal.result) ||
        method->error_count || method->async || method->variadic || method->entry)
        cf_die(vala_line(p), "Vala: method '%.*s' does not match signal '%.*s'",
               CF_STR_FMT(method->name), CF_STR_FMT(signal.name));
    for (uint8_t i = 0; i < method->count; i++) {
        const VParam *param = &p->unit->params[method->params + i];
        VType input = sender && !i ? VT(TY_STRUCT_BASE + signal.record) :
                       p->unit->params[signal.params + i - sender].type;
        if (param->mode != V_IN || !signal_type_compatible(p, input, param->type))
            cf_die(vala_line(p), "Vala: method '%.*s' does not match signal '%.*s'",
                   CF_STR_FMT(method->name), CF_STR_FMT(signal.name));
    }

    VUnit *u = p->unit;
    uint16_t index = (uint16_t)(method - u->functions);
    bool base = reference->receiver.base_receiver;
    for (size_t i = 0; i < u->signal_method_count; i++) {
        const VSignalMethod *entry = &u->signal_methods[i];
        if (entry->method == index && entry->signal.record == signal.record &&
            cf_str_eq(entry->signal.name, signal.name) && entry->base_receiver == base)
            return entry->core;
    }
    uint16_t core = vala_native_core(p, "signal_method", vala_signal_arity(u, signal) + 2);
    u->signal_methods = vala_grow(u->signal_methods, &u->signal_method_capacity,
                                  sizeof(*u->signal_methods), u->signal_method_count + 1);
    u->signal_methods[u->signal_method_count++] = (VSignalMethod){
        .signal = signal, .method = index, .core = core,
        .base_receiver = base, .sender_argument = sender,
    };
    return core;
}

static void emit_signal_method(VParser *p, const VSignalMethod *entry) {
    VNativeSignal signal = entry->signal;
    const VFunction *method = &p->unit->functions[entry->method];
    IPCore *core = begin_core(p, entry->core);
    VType result_type = vala_signal_abi(signal.result);
    vala_signal_signature(p->unit, signal, core);
    VType sender_type = VT(TY_STRUCT_BASE + signal.record);
    VExpr sender = vala_value(sender_type, vala_read_parameter(p, VP(TY_VOID)));
    VExpr values[MAX_CALL_ARGS];
    for (uint8_t i = 0; i < signal.count; i++) {
        VType type = vala_signal_abi(p->unit->params[signal.params + i].type);
        values[i] = vala_value(type, vala_read_parameter(p, type));
        if (type.array) values[i].length = vala_read_parameter(p, VT(TY_I32));
    }
    uint16_t context = vala_read_parameter(p, VP(TY_VOID));
    VExpr args[MAX_CALL_ARGS];
    for (uint8_t i = 0; i < method->count; i++) {
        if (entry->sender_argument && !i) {
            args[i] = sender;
        } else {
            uint8_t offset = i - entry->sender_argument;
            VType type = p->unit->params[signal.params + offset].type;
            args[i] = vala_convert(p, values[offset], type, true);
        }
    }
    VType target = method->receiver ? VT(TY_STRUCT_BASE + method->record) : VT(TY_VOID);
    VExpr receiver = vala_value(target, context);
    receiver.base_receiver = entry->base_receiver;
    VExpr result = vala_call_function(p, method, receiver, args, method->count);
    result = vala_convert(p, result, signal.result, false);
    if (vala_owns_storage(p, signal.result)) result = vala_own(p, result);
    end_core(p, vala_convert(p, result, result_type, true));
}

void vala_emit_delegates(VParser *p) {
    VUnit *u = p->unit;
    VExpr empty = vala_value(VT(TY_VOID), V_NONE);
    p->local_count = 0;
    p->error_scope = p->finally_boundary = NULL;
    p->temporaries = NULL;
    p->constructor_object = p->inside_finally = false;
    for (size_t i = 0; i < u->signal_method_count; i++) emit_signal_method(p, &u->signal_methods[i]);
    for (size_t i = 0; i < u->bound_delegate_count; i++) emit_bound_delegate(p, &u->bound_delegates[i]);
    for (size_t i = 0; i < u->box_cleanup_count; i++) {
        VBoxCleanup box = u->box_cleanups[i];
        begin_core(p, box.core);
        VExpr value = vala_box_place(box.type, vala_read_parameter(p, VP(TY_VOID)));
        value.offset = box.offset;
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
    if (u->native_closure_cleanup) {
        begin_core(p, u->native_closure_cleanup - 1);
        uint16_t data = vala_read_parameter(p, VP(TY_VOID));
        (void)vala_read_parameter(p, VP(TY_VOID));
        vala_box_release(p, data);
        end_core(p, empty);
    }
    if (u->native_import_cleanup != V_NONE) {
        begin_core(p, u->native_import_cleanup);
        uint16_t context = vala_read_parameter(p, VP(TY_VOID));
        uint16_t data = vala_load_pointer(p, context, V_CLOSURE_PAYLOAD + cf_ptr_size());
        uint16_t destroy = vala_load_pointer(p, context, V_CLOSURE_PAYLOAD + 2 * cf_ptr_size());
        release_native_data(p, destroy, data);
        end_core(p, empty);
    }
    for (uint16_t i = 0; i < u->delegate_count; i++) {
        if (u->delegates[i].native_import) emit_native_import(p, &u->delegates[i]);
        for (enum VNativeCallback kind = 0; kind < V_NATIVE_CALLBACK_COUNT; kind++)
            if (u->delegates[i].native_callback[kind])
                emit_native_callback(p, VT(V_DELEGATE_BASE + i), u->delegates[i].native_callback[kind] - 1, kind);
    }
}
