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

static bool lists_interface(VParser *p, const VRecord *record, uint16_t iface) {
    for (uint16_t i = 0; i < record->interface_count; i++)
        if (p->unit->interfaces[record->first_interface + i] == iface) return true;
    return false;
}

bool vala_record_is_a(VParser *p, uint16_t record, uint16_t parent) {
    while (record != V_NO_RECORD) {
        if (record == parent) return true;
        const VRecord *type = &p->unit->records[record];
        if (lists_interface(p, type, parent)) return true;
        if (type->interface) {
            for (uint16_t i = 0; i < type->interface_count; i++)
                if (vala_record_is_a(p, p->unit->interfaces[type->first_interface + i], parent)) return true;
        }
        record = type->parent;
    }
    return false;
}

static VFunction *named_implementation(VParser *p, uint16_t record, const VFunction *method) {
    VFunction *found = NULL;
    for (uint16_t i = 0; i < p->unit->function_count; i++) {
        VFunction *fn = &p->unit->functions[i];
        if (fn->record != record || fn->interface_implementation != method->record + 1 ||
            !cf_str_eq(fn->name, method->name)) continue;
        if (found) cf_die(vala_line(p), "Vala: duplicate interface implementation '%.*s'", CF_STR_FMT(fn->name));
        found = fn;
    }
    return found;
}

static const VFunction *interface_implementation(VParser *p, uint16_t id, const VFunction *method) {
    uint16_t owner = id;
    while (!lists_interface(p, &p->unit->records[owner], method->record))
        owner = p->unit->records[owner].parent;
    VFunction *impl = named_implementation(p, owner, method);
    if (!impl) impl = vala_class_function(p, owner, method->name);
    if (!impl || !impl->receiver || impl->private || impl->protected) return method;
    if (!same_signature(p, impl, method))
        cf_die(vala_line(p), "Vala: incompatible implementation of '%.*s'", CF_STR_FMT(method->name));
    return impl->virtual_slot ? virtual_implementation(p, id, impl->virtual_slot) : impl;
}

static VFunction *overridden_interface_method(VParser *p, uint16_t id, CfStr name) {
    VFunction *found = NULL;
    for (; id != V_NO_RECORD; id = p->unit->records[id].parent) {
        const VRecord *record = &p->unit->records[id];
        for (uint16_t i = 0; i < record->interface_count; i++) {
            uint16_t iface = p->unit->interfaces[record->first_interface + i];
            VFunction *method = vala_function(p, iface, (CfStr){0}, name, false);
            if (!method || !method->virtual_slot || !p->unit->records[method->record].interface) continue;
            if (found && found != method) cf_die(vala_line(p), "Vala: ambiguous override '%.*s'", CF_STR_FMT(name));
            found = method;
        }
    }
    return found;
}

static void check_interfaces(VParser *p, uint16_t id) {
    const VRecord *record = &p->unit->records[id];
    for (uint16_t i = 0; i < record->interface_count; i++) {
        uint16_t iface_id = p->unit->interfaces[record->first_interface + i];
        const VRecord *iface = &p->unit->records[iface_id];
        uint16_t parent = iface->parent;
        if (parent != V_NO_RECORD && !vala_record_is_a(p, record->parent, parent))
            cf_die(vala_line(p), "Vala: '%.*s' requires base class '%.*s'",
                   CF_STR_FMT(iface->name), CF_STR_FMT(p->unit->records[parent].name));
        for (uint16_t j = 0; j < iface->interface_count; j++) {
            uint16_t requirement = p->unit->interfaces[iface->first_interface + j];
            if (!vala_record_is_a(p, id, requirement))
                cf_die(vala_line(p), "Vala: '%.*s' requires interface '%.*s'",
                       CF_STR_FMT(iface->name), CF_STR_FMT(p->unit->records[requirement].name));
        }
    }
    for (uint16_t i = 0; i < p->unit->function_count; i++) {
        const VFunction *method = &p->unit->functions[i];
        if (method->record == id && method->interface_implementation) {
            uint16_t iface = method->interface_implementation - 1;
            VFunction *member = vala_function(p, iface, (CfStr){0}, method->name, false);
            if (!member || member->record != iface || !member->virtual_slot || !lists_interface(p, record, iface))
                cf_die(vala_line(p), "Vala: no interface method to implement for '%.*s'", CF_STR_FMT(method->name));
        }
        if (method->record == V_NO_RECORD || !p->unit->records[method->record].interface ||
            !method->virtual_slot || !vala_record_is_a(p, id, method->record)) continue;
        const VFunction *impl = interface_implementation(p, id, method);
        if (impl->abstract && (!record->abstract || impl == method))
            cf_die(vala_line(p), "Vala: class '%.*s' must implement '%.*s'",
                   CF_STR_FMT(record->name), CF_STR_FMT(method->name));
    }
}

static void resolve_class(VParser *p, uint16_t id) {
    VRecord *record = &p->unit->records[id];
    if (!record->is_class || record->dispatch_ready) return;
    if (record->resolving_dispatch)
        cf_die(vala_line(p), "Vala: cyclic prerequisite for '%.*s'", CF_STR_FMT(record->name));
    record->resolving_dispatch = true;
    uint16_t parent = record->parent;
    if (parent != V_NO_RECORD) {
        resolve_class(p, parent);
        if (!record->interface) record->virtual_count = p->unit->records[parent].virtual_count;
    }
    for (uint16_t i = 0; i < record->interface_count; i++)
        resolve_class(p, p->unit->interfaces[record->first_interface + i]);
    for (uint16_t i = 0; i < p->unit->function_count; i++) {
        VFunction *method = &p->unit->functions[i];
        if (method->record != id) continue;
        if (method->override) {
            VFunction *base = vala_class_function(p, parent, method->name);
            if (!base) base = overridden_interface_method(p, id, method->name);
            if (!base || !base->virtual_slot)
                cf_die(vala_line(p), "Vala: no virtual method to override for '%.*s'", CF_STR_FMT(method->name));
            if (!same_signature(p, method, base) || method->protected != base->protected)
                cf_die(vala_line(p), "Vala: incompatible override of '%.*s'", CF_STR_FMT(method->name));
            method->virtual_slot = p->unit->records[base->record].interface ?
                ++record->virtual_count : base->virtual_slot;
        } else if (method->virtual_decl) {
            method->virtual_slot = ++record->virtual_count;
        }
    }
    if (!record->interface) check_interfaces(p, id);
    if (!record->abstract && !record->interface) {
        for (uint16_t slot = 1; slot <= record->virtual_count; slot++) {
            const VFunction *method = virtual_implementation(p, id, slot);
            if (method->abstract)
                cf_die(vala_line(p), "Vala: class '%.*s' must implement '%.*s'",
                       CF_STR_FMT(record->name), CF_STR_FMT(method->name));
        }
    }
    record->dispatch_ready = true;
    record->resolving_dispatch = false;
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
        uint32_t offset = class_storage(p, (record->virtual_count + 2) * cf_ptr_size());
        record->dispatch_table = offset + 1;
        cf_record_global_initializer((GlobalInit){offset, pointer_memory(), INIT_CORE, record->release_core, 0});
        cf_record_global_initializer((GlobalInit){offset + cf_ptr_size(), pointer_memory(), INIT_VALUE, 0, id});
        for (uint16_t slot = 1; slot <= record->virtual_count; slot++) {
            const VFunction *method = virtual_implementation(p, id, slot);
            uint32_t entry = offset + (slot + 1) * cf_ptr_size();
            cf_record_global_initializer((GlobalInit){entry, pointer_memory(), INIT_CORE, method->core, 0});
        }
    }
    return vala_node(p, OP_GLOB_ADDR, FLAG_PURE, 0, V_NONE, V_NONE, V_NONE, record->dispatch_table - 1);
}

uint16_t vala_virtual_target(VParser *p, const VFunction *function, uint16_t receiver) {
    uint16_t table = vala_load_pointer(p, receiver, 8);
    if (!p->unit->records[function->record].interface)
        return vala_load_pointer(p, table, (function->virtual_slot + 1) * cf_ptr_size());
    VFunction *method = &p->unit->functions[function - p->unit->functions];
    if (!method->interface_table) {
        uint32_t offset = class_storage(p, p->unit->record_count * cf_ptr_size());
        method->interface_table = offset + 1;
        for (uint16_t id = 0; id < p->unit->record_count; id++) {
            const VRecord *type = &p->unit->records[id];
            if (!type->is_class || type->interface || type->abstract || !vala_record_is_a(p, id, method->record))
                continue;
            uint16_t target = interface_implementation(p, id, method)->core;
            uint32_t entry = offset + id * cf_ptr_size();
            cf_record_global_initializer((GlobalInit){entry, pointer_memory(), INIT_CORE, target, 0});
        }
    }
    uint16_t type = vala_load_pointer(p, table, cf_ptr_size());
    uint16_t offset = vala_op(p, OP_MUL, type, vala_int(p, cf_ptr_size()));
    uint16_t addresses = vala_node(p, OP_GLOB_ADDR, FLAG_PURE, 0, V_NONE, V_NONE, V_NONE,
                                  method->interface_table - 1);
    return vala_load_pointer(p, vala_op(p, OP_ADD, addresses, offset), 0);
}

void vala_emit_dispatch_tables(VParser *p) {
    if (!g_cf.global_init_count || (g_cf.cli_flags & CLI_HOSTED_OBJ)) return;
    g_cf.init_core_id = vala_native_core(p, "init_classes", 0);
    IPCore *core = p->core = &g_cf.cores[g_cf.init_core_id];
    core->start_node = g_cf.node_count;
    for (uint32_t i = 0; i < g_cf.global_init_count; i++) {
        const GlobalInit *init = &g_cf.global_inits[i];
        uint16_t address = vala_node(p, OP_GLOB_ADDR, FLAG_PURE, 0, V_NONE, V_NONE, V_NONE, init->data_off);
        uint16_t value = init->sym_kind == INIT_CORE ?
            vala_node(p, OP_CORE_ADDR, FLAG_PURE, 0, V_NONE, V_NONE, V_NONE, init->sym_id) : vala_int(p, init->val);
        vala_store_pointer(p, address, 0, value);
    }
    vala_node(p, OP_RET, 0, 0, V_NONE, V_NONE, V_NONE, 0);
    core->end_node = g_cf.node_count;
}
