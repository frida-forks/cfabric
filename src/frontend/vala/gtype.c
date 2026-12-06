#include "vala.h"

/* GObjectClass starts with GTypeClass and five pointer-sized members
 * before its finalize callback. GTypeQuery has two words and two guint fields. */
enum { GOBJECT_FINALIZE_SLOT = 6, GTYPE_INTERFACE = 2 << 2, GTYPE_ABSTRACT = 1 << 4 };

static VExpr pointer(uint16_t wire) { return vala_value(VP(TY_VOID), wire); }

static VExpr native(VParser *p, const char *symbol, VType result, VExpr *args, uint8_t count) {
    VBinding binding = {.path = symbol, .symbol = symbol, .result = result,
                        .count = count, .flags = V_BIND_GOBJECT};
    for (uint8_t i = 0; i < count; i++) binding.params[i] = args[i].type;
    return vala_call_binding(p, &binding, args, count);
}

static uint16_t load_int(VParser *p, uint16_t address, int32_t offset, uint8_t kind) {
    return vala_node(p, OP_MEM_LD, FLAG_PURE, kind, address, V_NONE, V_NONE, offset);
}

static VExpr empty_pointer(VParser *p) { return pointer(vala_int(p, 0)); }

static IPCore *begin_helper(VParser *p, uint16_t id) {
    IPCore *core = p->core = &g_cf.cores[id];
    core->start_node = g_cf.node_count;
    return core;
}

static void end_helper(VParser *p, IPCore *core, uint16_t value) {
    uint8_t flags = ty_is_float(core->ret_type) ?
        FLAG_FLOAT | (core->ret_type.base == TY_F32 ? FLAG_F32 : 0) : 0;
    vala_node(p, OP_RET, flags, 0, value, V_NONE, V_NONE, 0);
    core->end_node = g_cf.node_count;
}

static VExpr native_type_name(VParser *p, const VRecord *record) {
    char name[CF_IDENT_SIZE];
    size_t written = 0;
    size_t length = record->space.len + record->name.len;
    if (length + 3 >= sizeof(name)) cf_die(vala_line(p), "Vala: GType name is too long");
    if (length < 3) {
        name[written++] = 'C';
        name[written++] = 'f';
    }
    for (size_t i = 0; i < record->space.len; i++)
        if (record->space.ptr[i] != '.') name[written++] = record->space.ptr[i];
    memcpy(name + written, record->name.ptr, record->name.len);
    written += record->name.len;
    name[written] = '\0';
    uint32_t offset = cf_store_literal(name, written + 1);
    return vala_value(VT(V_STRING), vala_node(p, OP_STR_ADDR, FLAG_PURE, 0, V_NONE, V_NONE, V_NONE, offset));
}

void vala_prepare_gobjects(VParser *p) {
    for (uint16_t id = 0; id < p->unit->record_count; id++) {
        VRecord *record = &p->unit->records[id];
        if (!record->gobject || record->foreign) continue;
        uint32_t word_size = cf_ptr_size();
        record->type_core = vala_native_core(p, "get_type", 0);
        g_cf.cores[record->type_core].ret_type = vala_abi_type(vala_gtype());
        record->type_cache = vala_global_storage(p, "type_cache", word_size, false);
        record->class_init = vala_native_core(p, "class_init", 2);
        if (record->interface) continue;
        for (uint16_t i = 0; i < record->interface_count; i++)
            p->unit->interfaces[record->first_interface + i].init_core = vala_native_core(p, "interface_init", 2);
        if (record->gobject_root == id)
            record->class_base_size = vala_global_storage(p, "class_base_size", word_size, false);
        if (record->size) {
            record->private_offset = vala_global_storage(p, "private_offset", word_size, false);
            record->instance_init = vala_native_core(p, "instance_init", 2);
        }
        if (record->size || record->destructor) {
            record->parent_finalize = vala_global_storage(p, "parent_finalize", word_size, false);
            record->finalize = vala_native_core(p, "finalize", 1);
        }
    }
}

uint16_t vala_gobject_field_address(VParser *p, const VRecord *record, uint16_t receiver) {
    uint16_t offset = load_int(p, vala_global_address(p, record->private_offset), 0, MEM_I32);
    return vala_op(p, OP_ADD, receiver, offset);
}

uint16_t vala_gobject_virtual_address(VParser *p, const VRecord *record, uint16_t klass, uint16_t slot) {
    const VRecord *root = &p->unit->records[record->gobject_root];
    uint16_t base_size = vala_load_pointer(p, vala_global_address(p, root->class_base_size), 0);
    uint16_t base = vala_op(p, OP_ADD, klass, base_size);
    uint32_t offset = (slot - 1) * cf_ptr_size();
    return offset ? vala_node(p, OP_ADD_IMM, FLAG_PURE, 0, base, V_NONE, V_NONE, offset) : base;
}

static int32_t interface_slot(uint16_t slot) { return (slot + 1) * cf_ptr_size(); }

uint16_t vala_gobject_interface_target(VParser *p, const VFunction *method, uint16_t klass) {
    VExpr type = vala_typeof(p, VT(TY_STRUCT_BASE + method->record));
    VExpr table = native(p, "g_type_interface_peek", VP(TY_VOID), (VExpr[]){pointer(klass), type}, 2);
    return vala_load_pointer(p, table.wire, interface_slot(method->virtual_slot));
}

static VExpr register_type(VParser *p, const VRecord *record, VExpr parent,
                           uint16_t class_size, uint16_t instance_size) {
    VExpr registered = native(p, "g_type_register_static_simple", vala_gtype(), (VExpr[]){
        parent, native_type_name(p, record), vala_value(VT(TY_U32), class_size),
        pointer(vala_core_pointer(p, record->class_init)), vala_value(VT(TY_U32), instance_size),
        record->size ? pointer(vala_core_pointer(p, record->instance_init)) : empty_pointer(p),
        vala_value(VT(TY_U32), vala_int(p, record->abstract ? GTYPE_ABSTRACT : 0)),
    }, 7);
    vala_abort_unless(p, registered.wire);
    return registered;
}

static void add_prerequisite(VParser *p, VExpr iface, uint16_t prerequisite) {
    VExpr type = vala_typeof(p, VT(TY_STRUCT_BASE + prerequisite));
    native(p, "g_type_interface_add_prerequisite", VT(TY_VOID), (VExpr[]){iface, type}, 2);
}

static VExpr register_interface(VParser *p, const VRecord *record) {
    VExpr parent = vala_value(vala_gtype(), vala_int(p, GTYPE_INTERFACE));
    uint16_t size = vala_int(p, (record->virtual_count + 2) * cf_ptr_size());
    VExpr iface = register_type(p, record, parent, size, vala_int(p, 0));
    if (record->parent != V_NO_RECORD) add_prerequisite(p, iface, record->parent);
    for (uint16_t i = 0; i < record->interface_count; i++)
        add_prerequisite(p, iface, p->unit->interfaces[record->first_interface + i].record);
    return iface;
}

static void add_interface(VParser *p, VExpr instance_type, const VRecord *record, uint16_t index,
                          uint16_t info, bool *added) {
    if (added[index]) return;
    const VInterface *entry = &p->unit->interfaces[record->first_interface + index];
    const VRecord *iface = &p->unit->records[entry->record];
    for (uint16_t i = 0; i < iface->interface_count; i++) {
        uint16_t needed = p->unit->interfaces[iface->first_interface + i].record;
        for (uint16_t j = 0; j < record->interface_count; j++)
            if (p->unit->interfaces[record->first_interface + j].record == needed)
                add_interface(p, instance_type, record, j, info, added);
    }
    vala_store_pointer(p, info, 0, vala_core_pointer(p, entry->init_core));
    VExpr type = vala_typeof(p, VT(TY_STRUCT_BASE + entry->record));
    native(p, "g_type_add_interface_static", VT(TY_VOID), (VExpr[]){instance_type, type, pointer(info)}, 3);
    added[index] = true;
}

static VExpr register_class(VParser *p, uint16_t id, const VRecord *record) {
    VExpr parent = vala_typeof(p, VT(TY_STRUCT_BASE + record->parent));
    uint32_t word_size = cf_ptr_size();
    uint16_t query = vala_stack(p, word_size * 2 + 8, word_size);
    native(p, "g_type_query", VT(TY_VOID), (VExpr[]){parent, pointer(query)}, 2);
    uint16_t class_size = load_int(p, query, word_size * 2, MEM_U32);
    uint16_t instance_size = load_int(p, query, word_size * 2 + 4, MEM_U32);
    if (record->gobject_root == id)
        vala_store_pointer(p, vala_global_address(p, record->class_base_size), 0, class_size);
    uint16_t inherited = p->unit->records[record->parent].virtual_count;
    if (record->virtual_count > inherited)
        class_size = vala_op(p, OP_ADD, class_size, vala_int(p, (record->virtual_count - inherited) * word_size));
    VExpr registered = register_type(p, record, parent, class_size, instance_size);
    if (record->size) {
        VType size_type = VT(word_size == 4 ? TY_U32 : TY_U64);
        VExpr offset = native(p, "g_type_add_instance_private", VT(TY_I32), (VExpr[]){
            registered, vala_value(size_type, vala_int(p, record->size)),
        }, 2);
        vala_node(p, OP_MEM_ST, 0, MEM_I32, vala_global_address(p, record->private_offset),
                  V_NONE, offset.wire, 0);
    }
    if (record->interface_count) {
        uint16_t info = vala_stack(p, 3 * word_size, word_size);
        uint16_t zero = vala_int(p, 0);
        vala_store_pointer(p, info, word_size, zero);
        vala_store_pointer(p, info, 2 * word_size, zero);
        bool added[MAX_STRUCTS] = {0};
        for (uint16_t i = 0; i < record->interface_count; i++) add_interface(p, registered, record, i, info, added);
    }
    return registered;
}

static void emit_type_getter(VParser *p, uint16_t id, const VRecord *record) {
    IPCore *core = begin_helper(p, record->type_core);
    uint16_t cache = vala_global_address(p, record->type_cache);
    VExpr entered = native(p, "g_once_init_enter", VT(TY_BOOL), (VExpr[]){pointer(cache)}, 1);
    uint32_t done = cf_new_label(vala_line(p));
    vala_branch(p, OP_BRZ, entered.wire, done);

    VExpr registered = record->interface ? register_interface(p, record) : register_class(p, id, record);
    native(p, "g_once_init_leave", VT(TY_VOID), (VExpr[]){pointer(cache), registered}, 2);
    vala_branch(p, OP_LABEL, V_NONE, done);
    end_helper(p, core, vala_load_pointer(p, cache, 0));
}

static void emit_class_init(VParser *p, uint16_t id, const VRecord *record) {
    IPCore *core = begin_helper(p, record->class_init);
    uint16_t klass = vala_read_parameter(p, VP(TY_VOID));
    (void)vala_slot(p, VP(TY_VOID));
    if (record->size)
        native(p, "g_type_class_adjust_private_offset", VT(TY_VOID), (VExpr[]){
            pointer(klass), pointer(vala_global_address(p, record->private_offset)),
        }, 2);
    if (record->size || record->destructor) {
        int32_t offset = GOBJECT_FINALIZE_SLOT * cf_ptr_size();
        uint16_t parent = vala_load_pointer(p, klass, offset);
        vala_store_pointer(p, vala_global_address(p, record->parent_finalize), 0, parent);
        vala_store_pointer(p, klass, offset, vala_core_pointer(p, record->finalize));
    }
    for (uint16_t i = 0; i < p->unit->function_count; i++) {
        const VFunction *fn = &p->unit->functions[i];
        if (fn->record != id || !fn->virtual_slot || fn->abstract) continue;
        uint16_t implementation = vala_core_pointer(p, fn->core);
        if (record->interface) {
            vala_store_pointer(p, klass, interface_slot(fn->virtual_slot), implementation);
        } else {
            uint16_t address = vala_gobject_virtual_address(p, record, klass, fn->virtual_slot);
            vala_store_pointer(p, address, 0, implementation);
        }
    }
    end_helper(p, core, V_NONE);
}

static uint16_t interface_thunk(VParser *p, const VFunction *implementation) {
    VFunction *fn = &p->unit->functions[implementation - p->unit->functions];
    if (!fn->interface_thunk) {
        const IPCore *method = &g_cf.cores[fn->core];
        fn->interface_thunk = vala_native_core(p, "interface_thunk", method->num_params) + 1;
        IPCore *thunk = &g_cf.cores[fn->interface_thunk - 1];
        thunk->ret_type = method->ret_type;
        memcpy(g_cf.param_types + thunk->param_offset, g_cf.param_types + method->param_offset,
               method->num_params * sizeof(*g_cf.param_types));
    }
    return fn->interface_thunk - 1;
}

static void emit_interface_init(VParser *p, uint16_t record, const VInterface *entry) {
    IPCore *core = begin_helper(p, entry->init_core);
    uint16_t table = vala_read_parameter(p, VP(TY_VOID));
    (void)vala_slot(p, VP(TY_VOID));
    for (uint16_t i = 0; i < p->unit->function_count; i++) {
        const VFunction *fn = &p->unit->functions[i];
        if (fn->record != entry->record || !fn->virtual_slot) continue;
        const VFunction *impl = vala_interface_implementation(p, record, fn);
        if (impl == fn) continue;
        uint16_t target = impl->virtual_slot ? interface_thunk(p, impl) : impl->core;
        vala_store_pointer(p, table, interface_slot(fn->virtual_slot), vala_core_pointer(p, target));
    }
    end_helper(p, core, V_NONE);
}

static void emit_interface_thunk(VParser *p, const VFunction *method) {
    IPCore *core = begin_helper(p, method->interface_thunk - 1);
    VExpr args[MAX_CALL_ARGS];
    for (uint8_t i = 0; i < core->num_params; i++) {
        CType abi = g_cf.param_types[core->param_offset + i];
        VType type = {.base = abi.base, .stars = abi.ptr_depth};
        args[i] = vala_value(type, vala_read_parameter(p, type));
    }
    bool hidden_result = vala_is_struct(p, method->result) || vala_delegate_has_target(p, method->result);
    uint16_t target = vala_virtual_target(p, method, args[hidden_result].wire);
    VType result = vala_is_struct(p, method->result) ? VT(TY_VOID) : method->result;
    uint16_t value = vala_call_abi(p, OP_CALL_IND, target, result, args, core->num_params, core->num_params);
    end_helper(p, core, vala_types_equal(result, VT(TY_VOID)) ? V_NONE : value);
}

void vala_emit_gobjects(VParser *p) {
    for (uint16_t id = 0; id < p->unit->record_count; id++) {
        const VRecord *record = &p->unit->records[id];
        if (!record->gobject || record->foreign) continue;
        emit_type_getter(p, id, record);
        emit_class_init(p, id, record);
        if (!record->interface) {
            for (uint16_t i = 0; i < record->interface_count; i++)
                emit_interface_init(p, id, &p->unit->interfaces[record->first_interface + i]);
        }
        if (record->size) {
            IPCore *core = begin_helper(p, record->instance_init);
            uint16_t self = vala_read_parameter(p, VP(TY_VOID));
            (void)vala_slot(p, VP(TY_VOID));
            vala_initialize_fields(p, id, self);
            end_helper(p, core, V_NONE);
        }
        if (record->size || record->destructor) {
            IPCore *core = begin_helper(p, record->finalize);
            uint16_t self = vala_read_parameter(p, VP(TY_VOID));
            vala_cleanup_fields(p, id, self);
            uint16_t parent = vala_load_pointer(p, vala_global_address(p, record->parent_finalize), 0);
            VExpr receiver = pointer(self);
            vala_call_abi(p, OP_CALL_IND, parent, VT(TY_VOID), &receiver, 1, 1);
            end_helper(p, core, V_NONE);
        }
    }
    for (uint16_t i = 0; i < p->unit->function_count; i++)
        if (p->unit->functions[i].interface_thunk) emit_interface_thunk(p, &p->unit->functions[i]);
}

VExpr vala_new_gobject(VParser *p, VType type) {
    VExpr gtype = vala_typeof(p, type);
    VExpr object = native(p, "g_object_new_with_properties", VP(TY_VOID), (VExpr[]){
        gtype, vala_value(VT(TY_U32), vala_int(p, 0)), empty_pointer(p), empty_pointer(p),
    }, 4);
    vala_abort_unless(p, object.wire);
    VExpr floating = native(p, "g_object_is_floating", VT(TY_BOOL), &object, 1);
    uint32_t done = cf_new_label(vala_line(p));
    vala_branch(p, OP_BRZ, floating.wire, done);
    vala_ref_sink(p, object);
    vala_branch(p, OP_LABEL, V_NONE, done);
    object.type = type;
    object.owned_reference = true;
    return object;
}
