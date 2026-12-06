#include "vala.h"

/* GObjectClass starts with GTypeClass and five pointer-sized members
 * before its finalize callback. GTypeQuery has two words and two guint fields. */
enum { GOBJECT_FINALIZE_SLOT = 6, GTYPE_ABSTRACT = 1 << 4 };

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
    vala_node(p, OP_RET, 0, 0, value, V_NONE, V_NONE, 0);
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

static void emit_type_getter(VParser *p, uint16_t id, const VRecord *record) {
    IPCore *core = begin_helper(p, record->type_core);
    uint16_t cache = vala_global_address(p, record->type_cache);
    VExpr entered = native(p, "g_once_init_enter", VT(TY_BOOL), (VExpr[]){pointer(cache)}, 1);
    uint32_t done = cf_new_label(vala_line(p));
    vala_branch(p, OP_BRZ, entered.wire, done);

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
    VExpr registered = native(p, "g_type_register_static_simple", vala_gtype(), (VExpr[]){
        parent, native_type_name(p, record), vala_value(VT(TY_U32), class_size),
        pointer(vala_core_pointer(p, record->class_init)), vala_value(VT(TY_U32), instance_size),
        record->size ? pointer(vala_core_pointer(p, record->instance_init)) : empty_pointer(p),
        vala_value(VT(TY_U32), vala_int(p, record->abstract ? GTYPE_ABSTRACT : 0)),
    }, 7);
    vala_abort_unless(p, registered.wire);
    if (record->size) {
        VType size_type = VT(word_size == 4 ? TY_U32 : TY_U64);
        VExpr offset = native(p, "g_type_add_instance_private", VT(TY_I32), (VExpr[]){
            registered, vala_value(size_type, vala_int(p, record->size)),
        }, 2);
        vala_node(p, OP_MEM_ST, 0, MEM_I32, vala_global_address(p, record->private_offset),
                  V_NONE, offset.wire, 0);
    }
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
        uint16_t address = vala_gobject_virtual_address(p, record, klass, fn->virtual_slot);
        vala_store_pointer(p, address, 0, vala_core_pointer(p, fn->core));
    }
    end_helper(p, core, V_NONE);
}

void vala_emit_gobjects(VParser *p) {
    for (uint16_t id = 0; id < p->unit->record_count; id++) {
        const VRecord *record = &p->unit->records[id];
        if (!record->gobject || record->foreign) continue;
        emit_type_getter(p, id, record);
        emit_class_init(p, id, record);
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
