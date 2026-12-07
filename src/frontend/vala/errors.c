#include "vala.h"

#include <ctype.h>

VType vala_error_type(const VParser *p) {
    return VT(TY_STRUCT_BASE + p->unit->error_record);
}

bool vala_is_error(VParser *p, VType type) {
    return vala_is_class(p, type) && p->unit->records[type.base - TY_STRUCT_BASE].error_type;
}

void vala_import_error(VParser *p) {
    VUnit *u = p->unit;
    u->error_record = u->record_count++;
    u->records[u->error_record] = (VRecord){
        .name = CF_STR_LIT("Error"), .space = CF_STR_LIT("GLib"), .parent = V_NO_RECORD,
        .is_class = true, .compact = true, .foreign = true, .defined = true, .error_type = true,
        .dup_function = CF_STR_LIT("g_error_copy"), .free_function = CF_STR_LIT("g_error_free"),
    };
}

static size_t append_words(VParser *p, char *out, size_t used, CfStr name) {
    for (size_t i = 0; i < name.len; i++) {
        unsigned char c = (unsigned char)name.ptr[i];
        if (used + 2 >= CF_IDENT_SIZE - sizeof("_get_type"))
            cf_die(vala_line(p), "Vala: error domain name is too long");
        if (i && isupper(c) && (islower((unsigned char)name.ptr[i - 1]) ||
            (isupper((unsigned char)name.ptr[i - 1]) && i + 1 < name.len &&
             islower((unsigned char)name.ptr[i + 1]))))
            out[used++] = '_';
        out[used++] = c == '.' ? '_' : (char)tolower(c);
    }
    return used;
}

void vala_error_domain(VParser *p, VRecord *record, VAttributes attr) {
    record->parent = p->unit->error_record;
    record->is_class = record->compact = record->foreign = record->defined = record->error_type = true;
    record->dup_function = CF_STR_LIT("g_error_copy");
    record->free_function = CF_STR_LIT("g_error_free");
    record->error_cprefix = attr.cprefix;
    char *symbol = record->error_quark;
    if (attr.quark_function.len) {
        vala_symbol(p, symbol, attr.quark_function);
        return;
    }
    size_t used = 0;
    if (attr.lower_case_cprefix.len) {
        used = append_words(p, symbol, used, attr.lower_case_cprefix);
        if (used && symbol[used - 1] == '_') used--;
    } else {
        if (record->binding_source && cf_str_eq(record->space, CF_STR_LIT("GLib"))) {
            symbol[used++] = 'g';
            symbol[used++] = '_';
        } else if (record->space.len) {
            used = append_words(p, symbol, used, record->space);
            symbol[used++] = '_';
        }
        used = append_words(p, symbol, used, record->name);
    }
    memcpy(symbol + used, "_quark", sizeof("_quark"));
}

VErrorSpec vala_error_spec(VParser *p) {
    VType type = vala_type(p, true);
    if (!vala_is_error(p, type) || type.nullable || type.unowned) cf_die(vala_line(p), "Vala: expected an error domain or GLib.Error");
    VErrorSpec spec = {.domain = type.base - TY_STRUCT_BASE};
    if (vala_take(p, '.')) spec.code = vala_name(p);
    if (spec.domain == p->unit->error_record && spec.code.len)
        cf_die(vala_line(p), "Vala: GLib.Error has no error codes");
    return spec;
}

void vala_add_error_spec(VParser *p, VErrorSpec spec) {
    VUnit *u = p->unit;
    u->error_specs = vala_grow(u->error_specs, &u->error_capacity, sizeof(*u->error_specs), u->error_count + 1);
    u->error_specs[u->error_count++] = spec;
}

VConstantDecl *vala_error_code(VParser *p, VErrorSpec spec) {
    VConstantDecl *code = vala_find_constant(p, (CfStr){0}, spec.domain, spec.code);
    if (!code)
        cf_die(vala_line(p), "Vala: unknown error code '%.*s'", CF_STR_FMT(spec.code));
    return code;
}

bool vala_error_covered(const VParser *p, uint32_t first, uint32_t count, VErrorSpec effect) {
    for (uint32_t i = 0; i < count; i++) {
        VErrorSpec spec = p->unit->error_specs[first + i];
        if (spec.domain == p->unit->error_record ||
            (spec.domain == effect.domain && (!spec.code.len || cf_str_eq(spec.code, effect.code))))
            return true;
    }
    return false;
}

bool vala_errors_compatible(const VParser *p, uint32_t first, uint32_t count, uint32_t allowed, uint32_t capacity) {
    for (uint32_t i = 0; i < count; i++)
        if (!vala_error_covered(p, allowed, capacity, p->unit->error_specs[first + i])) return false;
    return true;
}

static VExpr error_string(VParser *p, const char *text) {
    return vala_value(VT(V_STRING), vala_node(p, OP_STR_ADDR, FLAG_PURE, 0, V_NONE, V_NONE, V_NONE,
                                              cf_store_literal(text, strlen(text) + 1)));
}

static VExpr load_error_quark(VParser *p, uint16_t domain) {
    const VRecord *record = &p->unit->records[domain];
    if (record->binding_source) {
        VBinding quark = {.path = record->error_quark, .symbol = record->error_quark,
                          .result = VT(TY_U32), .flags = V_BIND_GLIB};
        return vala_call_binding(p, &quark, NULL, 0);
    }
    char name[CF_IDENT_SIZE];
    strcpy(name, record->error_quark);
    for (char *c = name; *c; c++)
        if (*c == '_') *c = '-';
    const VBinding quark = {.path = "error domain", .symbol = "g_quark_from_string",
                            .result = VT(TY_U32), .params = {VT(V_STRING)}, .count = 1, .flags = V_BIND_GLIB};
    VExpr arg = error_string(p, name);
    return vala_call_binding(p, &quark, &arg, 1);
}

VExpr vala_error_quark(VParser *p, uint16_t domain) {
    const VRecord *record = &p->unit->records[domain];
    if (!record->error_core) return load_error_quark(p, domain);
    return vala_value(VT(TY_U32), vala_call_abi(p, OP_CORE_CALL, record->error_core - 1,
                                               VT(TY_U32), NULL, 0, 0));
}

void vala_prepare_error_domains(VParser *p) {
    if (vala_posix_profile()) return;
    for (uint16_t id = 0; id < p->unit->record_count; id++) {
        VRecord *record = &p->unit->records[id];
        if (!record->error_quark[0] || record->binding_source) continue;
        p->pos = record->declaration;
        uint16_t core = vala_native_core(p, "error_quark", 0);
        IPCore *getter = &g_cf.cores[core];
        getter->ret_type = vala_abi_type(VT(TY_U32));
        getter->is_static = record->access == V_ACCESS_PRIVATE;
        strcpy(getter->name, record->error_quark);
        record->error_core = core + 1;
        size_t used = 0;
        char *type_name = record->native_type_function;
        if (record->space.len) {
            used = append_words(p, type_name, used, record->space);
            type_name[used++] = '_';
        }
        used = append_words(p, type_name, used, record->name);
        memcpy(type_name + used, "_get_type", sizeof("_get_type"));
        core = vala_native_core(p, "error_type", 0);
        getter = &g_cf.cores[core];
        getter->ret_type = vala_abi_type(vala_gtype());
        getter->is_static = record->access != V_ACCESS_PUBLIC;
        strcpy(getter->name, type_name);
        record->error_type_core = core + 1;
        record->type_cache = vala_global_storage(p, "error_type_cache", cf_ptr_size(), false);
    }
}

static VExpr enum_name(VParser *p, const char *text) {
    const VBinding intern = {.path = "error code name", .symbol = "g_intern_string",
                             .result = VT(V_STRING), .params = {VT(V_STRING)}, .count = 1, .flags = V_BIND_GLIB};
    VExpr arg = error_string(p, text);
    return vala_call_binding(p, &intern, &arg, 1);
}

static void emit_error_type(VParser *p, uint16_t domain, const VRecord *record) {
    IPCore *core = p->core = &g_cf.cores[record->error_type_core - 1];
    core->start_node = g_cf.node_count;
    unsigned word = cf_ptr_size();
    uint16_t cache = vala_global_address(p, record->type_cache);
    VType pointer = VP(TY_VOID);
    VType gtype = vala_gtype();
    VExpr cache_arg = vala_value(pointer, cache);
    const VBinding enter = {.path = "error type", .symbol = "g_once_init_enter",
                            .result = VT(TY_BOOL), .params = {VP(TY_VOID)}, .count = 1, .flags = V_BIND_GOBJECT};
    uint16_t init = vala_call_binding(p, &enter, &cache_arg, 1).wire;
    uint32_t done = cf_new_label(vala_line(p));
    vala_branch(p, OP_BRZ, init, done);
    uint32_t count = 0;
    for (size_t i = 0; i < p->unit->constant_count; i++)
        count += p->unit->constants[i].record == domain;
    /* GLib retains the GEnumValue array and its strings for the lifetime of the GType. */
    uint16_t values = vala_allocate(p, (count + 1) * 3 * word);
    uint32_t offset = 0;
    for (size_t i = 0; i < p->unit->constant_count; i++) {
        const VConstantDecl *code = &p->unit->constants[i];
        if (code->record != domain) continue;
        char name[CF_IDENT_SIZE], nick[CF_IDENT_SIZE];
        CfStr prefix = record->error_cprefix;
        if (!prefix.len) prefix = cf_str(record->native_type_function, strlen(record->native_type_function) - 8);
        if (prefix.len + code->name.len >= sizeof(name)) cf_die(vala_line(p), "Vala: error code name is too long");
        for (size_t j = 0; j < prefix.len; j++)
            name[j] = record->error_cprefix.len ? prefix.ptr[j] : (char)toupper((unsigned char)prefix.ptr[j]);
        for (size_t j = 0; j < code->name.len; j++) {
            unsigned char c = code->name.ptr[j];
            name[prefix.len + j] = c;
            nick[j] = c == '_' ? '-' : (char)tolower(c);
        }
        name[prefix.len + code->name.len] = nick[code->name.len] = '\0';
        vala_node(p, OP_MEM_ST, 0, MEM_I32, values, V_NONE, vala_int(p, code->value.bits), offset);
        vala_store_pointer(p, values, offset + word, enum_name(p, name).wire);
        vala_store_pointer(p, values, offset + 2 * word, enum_name(p, nick).wire);
        offset += 3 * word;
    }
    const VBinding reg = {.path = "error type", .symbol = "g_enum_register_static",
                          .result = gtype, .params = {VT(V_STRING), VP(TY_VOID)}, .count = 2,
                          .flags = V_BIND_GOBJECT};
    VExpr type = vala_call_binding(p, &reg, (VExpr[]){vala_native_type_name(p, record), vala_value(pointer, values)}, 2);
    vala_abort_unless(p, type.wire);
    const VBinding leave = {.path = "error type", .symbol = "g_once_init_leave",
                            .result = VT(TY_VOID), .params = {VP(TY_VOID), gtype}, .count = 2, .flags = V_BIND_GOBJECT};
    vala_call_binding(p, &leave, (VExpr[]){cache_arg, type}, 2);
    vala_branch(p, OP_LABEL, V_NONE, done);
    vala_node(p, OP_RET, 0, 0, vala_load_pointer(p, cache, 0), V_NONE, V_NONE, 0);
    core->end_node = g_cf.node_count;
}

void vala_emit_error_domains(VParser *p) {
    for (uint16_t id = 0; id < p->unit->record_count; id++) {
        const VRecord *record = &p->unit->records[id];
        if (!record->error_core) continue;
        p->pos = record->declaration;
        IPCore *core = p->core = &g_cf.cores[record->error_core - 1];
        core->start_node = g_cf.node_count;
        VExpr quark = load_error_quark(p, id);
        vala_node(p, OP_RET, 0, 0, quark.wire, V_NONE, V_NONE, 0);
        core->end_node = g_cf.node_count;
        emit_error_type(p, id, record);
    }
}

VExpr vala_new_error(VParser *p, VErrorSpec spec, CfStr constructor, VExpr *args, uint8_t count) {
    if (vala_posix_profile()) cf_die(vala_line(p), "Vala: error creation is not supported in the POSIX profile");
    VExpr native[MAX_CALL_ARGS];
    uint8_t used = 0;
    bool literal = false;
    uint32_t code = 0;
    if (spec.domain == p->unit->error_record) {
        literal = cf_str_eq(constructor, CF_STR_LIT("literal"));
        if ((constructor.len && !literal) || count < 3 || (literal && count != 3))
            cf_die(vala_line(p), "Vala: Error expects a domain, code, and message");
    } else {
        if (count < 1 || count > MAX_CALL_ARGS - 2)
            cf_die(vala_line(p), "Vala: an error code expects a message and optional format arguments");
        spec.code = constructor;
        VConstantDecl *member = vala_error_code(p, spec);
        native[used++] = vala_error_quark(p, spec.domain);
        native[used++] = vala_constant_ref(p, member);
        code = (uint32_t)(member - p->unit->constants) + 1;
        literal = count == 1;
    }
    for (uint8_t i = 0; i < count; i++) native[used++] = args[i];
    VBinding allocator = {.path = "new error", .symbol = literal ? "g_error_new_literal" : "g_error_new",
                          .result = VP(TY_VOID), .params = {VT(TY_U32), VT(TY_I32), VT(V_STRING)},
                          .count = 3, .variadic = !literal, .flags = V_BIND_GLIB};
    VExpr error = vala_call_binding(p, &allocator, native, used);
    error.type = VT(TY_STRUCT_BASE + spec.domain);
    error.owned_reference = true;
    error.error_code = code;
    return error;
}

VExpr vala_error_field(VParser *p, VExpr error, CfStr name) {
    VField field = {.record = V_NO_RECORD};
    if (cf_str_eq(name, CF_STR_LIT("domain"))) field.type = VT(TY_U32);
    else if (cf_str_eq(name, CF_STR_LIT("code"))) {
        field.type = VT(TY_I32);
        field.offset = 4;
    } else if (cf_str_eq(name, CF_STR_LIT("message"))) {
        field.type = VT(V_STRING);
        field.offset = 8;
        field.managed_string = true;
    } else {
        cf_die(vala_line(p), "Vala: unknown error field '%.*s'", CF_STR_FMT(name));
    }
    error = vala_rvalue(p, error);
    VExpr value = vala_field_storage(p, &field, error.wire);
    value.read_only = true;
    if (!error.owned_reference) return value;
    value = vala_rvalue(p, value);
    if (value.managed_string) value = vala_own(p, value);
    vala_discard(p, error);
    return value;
}

uint16_t vala_error_matches(VParser *p, VExpr error, VErrorSpec spec) {
    error = vala_rvalue(p, error);
    if (spec.domain == p->unit->error_record)
        return vala_node(p, OP_CMP, FLAG_PURE | FLAG_BOOL, CC_NE, error.wire, vala_int(p, 0), V_NONE, 0);
    error.owned_reference = false;
    VExpr domain = vala_error_quark(p, spec.domain);
    if (spec.code.len) {
        const VBinding matches = {.path = "error matches", .symbol = "g_error_matches", .result = VT(TY_BOOL),
                                  .params = {VP(TY_VOID), VT(TY_U32), VT(TY_I32)}, .count = 3, .flags = V_BIND_GLIB};
        VExpr args[] = {vala_value(VP(TY_VOID), error.wire), domain, vala_constant_ref(p, vala_error_code(p, spec))};
        return vala_call_binding(p, &matches, args, 3).wire;
    }
    /* A type test may be applied to a nullable error. */
    VExpr result = {.type = VT(TY_BOOL), .place = V_SLOT, .wire = vala_slot(p, VT(TY_BOOL))};
    uint32_t done = cf_new_label(vala_line(p));
    vala_assign(p, result, vala_value(VT(TY_BOOL), vala_int(p, 0)), true);
    vala_branch(p, OP_BRZ, error.wire, done);
    VExpr field = vala_rvalue(p, vala_error_field(p, error, CF_STR_LIT("domain")));
    vala_assign(p, result, vala_value(VT(TY_BOOL), vala_node(p, OP_CMP, FLAG_PURE | FLAG_BOOL, CC_EQ,
                field.wire, domain.wire, V_NONE, 0)), true);
    vala_branch(p, OP_LABEL, V_NONE, done);
    return vala_rvalue(p, result).wire;
}

void vala_propagate_error(VParser *p, VExpr error) {
    uint32_t done = cf_new_label(vala_line(p));
    if (p->function && p->function->error_count) {
        uint32_t propagate = cf_new_label(vala_line(p));
        for (uint32_t i = 0; i < p->function->error_count; i++) {
            VErrorSpec spec = p->unit->error_specs[p->function->errors + i];
            vala_branch(p, OP_BRNZ, vala_error_matches(p, error, spec), propagate);
        }
        uint32_t report = cf_new_label(vala_line(p));
        vala_branch(p, OP_JMP, V_NONE, report);
        vala_branch(p, OP_LABEL, V_NONE, propagate);
        VType pointer = {.base = TY_VOID, .stars = 2};
        const VBinding propagate_binding = {.path = "propagate error", .symbol = "g_propagate_error",
                                            .result = VT(TY_VOID), .params = {pointer, VP(TY_VOID)},
                                            .count = 2, .flags = V_BIND_GLIB};
        VExpr args[] = {vala_value(pointer, p->error_out), vala_value(VP(TY_VOID), error.wire)};
        vala_call_binding(p, &propagate_binding, args, 2);
        vala_branch(p, OP_JMP, V_NONE, done);
        vala_branch(p, OP_LABEL, V_NONE, report);
    }
    const VBinding log = {.path = "uncaught error", .symbol = "g_log", .result = VT(TY_VOID),
                          .params = {VT(V_STRING), VT(TY_U32), VT(V_STRING)}, .count = 3,
                          .variadic = true, .flags = V_BIND_GLIB};
    VExpr borrow = error;
    borrow.owned_reference = false;
    VExpr args[] = {vala_value(VT(V_STRING), vala_int(p, 0)), vala_value(VT(TY_U32), vala_int(p, 8)),
                    error_string(p, "uncaught Vala error: %s"),
                    vala_rvalue(p, vala_error_field(p, borrow, CF_STR_LIT("message")))};
    vala_call_binding(p, &log, args, 4);
    vala_discard(p, error);
    vala_branch(p, OP_LABEL, V_NONE, done);
}
