#include "vala.h"

static bool same_signature(VParser *p, const VFunction *method, const VFunction *base) {
    if (!vala_types_equal(method->result, base->result) ||
        method->result.unowned != base->result.unowned || method->count != base->count)
        return false;
    for (uint8_t i = 0; i < method->count; i++) {
        const VParam *a = &p->unit->params[method->params + i];
        const VParam *b = &p->unit->params[base->params + i];
        if (!vala_types_equal(a->type, b->type) || a->type.unowned != b->type.unowned || a->mode != b->mode)
            return false;
    }
    return true;
}

static const VFunction *virtual_implementation(VParser *p, uint16_t record, uint16_t slot) {
    for (; record != V_NO_RECORD; record = p->unit->records[record].parent) {
        for (uint16_t i = 0; i < p->unit->function_count; i++) {
            const VFunction *method = &p->unit->functions[i];
            if (method->record == record && method->virtual_slot == slot) return method;
        }
    }
    return NULL;
}

static void resolve_class(VParser *p, uint16_t id) {
    VRecord *record = &p->unit->records[id];
    if (!record->is_class || record->dispatch_ready) return;
    uint16_t parent = record->parent;
    if (parent != V_NO_RECORD) {
        resolve_class(p, parent);
        record->virtual_count = p->unit->records[parent].virtual_count;
    }
    for (uint16_t i = 0; i < p->unit->function_count; i++) {
        VFunction *method = &p->unit->functions[i];
        if (method->record != id) continue;
        if (method->override) {
            VFunction *base = parent == V_NO_RECORD ? NULL :
                vala_function(p, parent, (CfStr){0}, method->name, false);
            if (!base || !base->virtual_slot)
                cf_die(vala_line(p), "Vala: no virtual method to override for '%.*s'", CF_STR_FMT(method->name));
            if (!same_signature(p, method, base) || method->protected != base->protected)
                cf_die(vala_line(p), "Vala: incompatible override of '%.*s'", CF_STR_FMT(method->name));
            method->virtual_slot = base->virtual_slot;
        } else if (method->virtual_decl) {
            method->virtual_slot = ++record->virtual_count;
        }
    }
    if (!record->abstract) {
        for (uint16_t slot = 1; slot <= record->virtual_count; slot++) {
            const VFunction *method = virtual_implementation(p, id, slot);
            if (method->abstract)
                cf_die(vala_line(p), "Vala: class '%.*s' must implement '%.*s'",
                       CF_STR_FMT(record->name), CF_STR_FMT(method->name));
        }
    }
    record->dispatch_ready = true;
}

void vala_resolve_dispatch(VParser *p) {
    for (uint16_t id = 0; id < p->unit->record_count; id++) resolve_class(p, id);
}

static uint8_t pointer_memory(void) { return cf_ptr_size() == 4 ? MEM_U32 : MEM_I64; }

static uint32_t class_storage(VParser *p, uint32_t size) {
    if (g_cf.global_count == MAX_GLOBALS || size > DATA_ARENA_SIZE - g_cf.data_used)
        cf_die(vala_line(p), "Vala: class dispatch storage limit exceeded");
    uint32_t offset = g_cf.data_used;
    GlobalVar *global = &g_cf.globals[g_cf.global_count++];
    *global = (GlobalVar){.type = vala_abi_type(VP(TY_VOID)), .data_off = offset, .byte_size = size,
                          .is_static = true, .alignment = cf_ptr_size(), .has_init = true};
    snprintf(global->name, sizeof(global->name), "__cf_vala_class_%u", g_cf.global_count);
    g_cf.data_used += size;
    return offset;
}

uint16_t vala_class_table(VParser *p, uint16_t id) {
    VRecord *record = &p->unit->records[id];
    if (!record->dispatch_table) {
        uint32_t offset = class_storage(p, (record->virtual_count + 1) * cf_ptr_size());
        record->dispatch_table = offset + 1;
        cf_record_global_initializer((GlobalInit){offset, pointer_memory(), INIT_CORE, record->release_core, 0});
        for (uint16_t slot = 1; slot <= record->virtual_count; slot++) {
            const VFunction *method = virtual_implementation(p, id, slot);
            uint32_t entry = offset + slot * cf_ptr_size();
            cf_record_global_initializer((GlobalInit){entry, pointer_memory(), INIT_CORE, method->core, 0});
        }
    }
    return vala_node(p, OP_GLOB_ADDR, FLAG_PURE, 0, V_NONE, V_NONE, V_NONE, record->dispatch_table - 1);
}

uint16_t vala_virtual_target(VParser *p, const VFunction *function, uint16_t receiver) {
    uint16_t table = vala_load_pointer(p, receiver, 8);
    return vala_load_pointer(p, table, function->virtual_slot * cf_ptr_size());
}

void vala_emit_dispatch_tables(VParser *p) {
    if (!g_cf.global_init_count || (g_cf.cli_flags & CLI_HOSTED_OBJ)) return;
    g_cf.init_core_id = vala_native_core(p, "init_classes", 0);
    IPCore *core = p->core = &g_cf.cores[g_cf.init_core_id];
    core->start_node = g_cf.node_count;
    for (uint32_t i = 0; i < g_cf.global_init_count; i++) {
        const GlobalInit *init = &g_cf.global_inits[i];
        uint16_t address = vala_node(p, OP_GLOB_ADDR, FLAG_PURE, 0, V_NONE, V_NONE, V_NONE, init->data_off);
        uint16_t value = vala_node(p, OP_CORE_ADDR, FLAG_PURE, 0, V_NONE, V_NONE, V_NONE, init->sym_id);
        vala_store_pointer(p, address, 0, value);
    }
    vala_node(p, OP_RET, 0, 0, V_NONE, V_NONE, V_NONE, 0);
    core->end_node = g_cf.node_count;
}
