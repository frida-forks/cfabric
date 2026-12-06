#include "vala.h"

#define PTR {.base = TY_VOID, .stars = 1}
#define TYPE(t) {.base = (t)}

static bool supported_element(VType type) {
    return !type.array && !type.unowned &&
           (type.stars || (type.base >= TY_BOOL && type.base <= TY_U32) || type.base == V_STRING);
}

int vala_collection_type(VParser *p, CfStr space, CfStr name) {
    if ((space.len && !cf_str_eq(space, CF_STR_LIT("GLib"))) ||
        !cf_str_eq(name, CF_STR_LIT("HashTable")) || !vala_has_glib()) return -1;
    vala_expect(p, '<', "'<' after HashTable");
    VType key = vala_type(p, true);
    vala_expect(p, ',', "',' between HashTable type arguments");
    VType value = vala_type(p, true);
    vala_expect(p, '>', "'>' after HashTable type arguments");
    if (!supported_element(key) || !supported_element(value))
        cf_die(vala_line(p), "Vala: HashTable supports strings, pointers, and integers up to 32 bits");
    VUnit *u = p->unit;
    for (uint16_t i = 0; i < u->record_count; i++) {
        const VRecord *record = &u->records[i];
        if (record->collection == V_COLLECTION_HASH &&
            vala_types_equal(record->key_type, key) && vala_types_equal(record->element_type, value))
            return i;
    }
    if (u->record_count == MAX_STRUCTS) cf_die(vala_line(p), "Vala: too many types");
    uint16_t id = u->record_count++;
    u->records[id] = (VRecord){.name = name, .space = CF_STR_LIT("GLib"),
        .key_type = key, .element_type = value, .collection = V_COLLECTION_HASH,
        .is_class = true, .compact = true, .foreign = true, .defined = true,
        .parent = V_NO_RECORD, .release_core = -1,
        .ref_function = CF_STR_LIT("g_hash_table_ref"), .unref_function = CF_STR_LIT("g_hash_table_unref"),
    };
    return id;
}

bool vala_glib_callback(VParser *p, CfStr name, VExpr *result) {
    static const VBinding callbacks[] = {
        {"str_hash", "g_str_hash", TYPE(TY_U32), {PTR}, 1, false, V_BIND_GLIB},
        {"str_equal", "g_str_equal", TYPE(TY_I32), {PTR, PTR}, 2, false, V_BIND_GLIB},
        {"direct_hash", "g_direct_hash", TYPE(TY_U32), {PTR}, 1, false, V_BIND_GLIB},
        {"direct_equal", "g_direct_equal", TYPE(TY_I32), {PTR, PTR}, 2, false, V_BIND_GLIB},
    };
    if (!vala_has_glib()) return false;
    bool qualified = name.len > 5 && !memcmp(name.ptr, "GLib.", 5);
    if (qualified) name = cf_str(name.ptr + 5, name.len - 5);
    else if (vala_posix_profile()) return false;
    for (size_t i = 0; i < sizeof(callbacks) / sizeof(*callbacks); i++) {
        if (!cf_str_eq(name, cf_str_cstr(callbacks[i].path))) continue;
        *result = vala_binding_address(p, &callbacks[i]);
        return true;
    }
    return false;
}

static VExpr destroy_callback(VParser *p, VType type) {
    static const VBinding release = {"g_free", "g_free", TYPE(TY_VOID), {PTR}, 1, false, V_BIND_GLIB};
    if (vala_types_equal(type, VT(V_STRING))) return vala_binding_address(p, &release);
    return vala_value(VP(TY_VOID), vala_int(p, 0));
}

VExpr vala_collection_construct(VParser *p, VType type, CfStr name, VExpr *args, uint8_t count) {
    const VRecord *record = &p->unit->records[type.base - TY_STRUCT_BASE];
    if (name.len || count != 2)
        cf_die(vala_line(p), "Vala: HashTable expects two callback arguments");
    static const VBinding create = {
        "HashTable", "g_hash_table_new_full", PTR, {PTR, PTR, PTR, PTR}, 4, false, V_BIND_GLIB,
    };
    VExpr params[] = {args[0], args[1], destroy_callback(p, record->key_type),
                      destroy_callback(p, record->element_type)};
    VExpr value = vala_call_binding(p, &create, params, 4);
    value.type = type;
    value.owned_reference = true;
    return value;
}

static VExpr element_argument(VParser *p, VType type, VExpr *arg, bool store) {
    VExpr value = vala_convert(p, *arg, type, false);
    if (store && vala_types_equal(type, VT(V_STRING))) {
        if (value.owned_reference && !vala_posix_profile()) {
            arg->owned_reference = false;
        } else {
            static const VBinding duplicate = {
                "g_strdup", "g_strdup", TYPE(V_STRING), {TYPE(V_STRING)}, 1, false, V_BIND_GLIB,
            };
            value.owned_reference = false;
            value = vala_call_binding(p, &duplicate, &value, 1);
        }
    }
    return vala_value(VP(TY_VOID), value.wire);
}

static VExpr element_result(VParser *p, VType type, uint16_t wire) {
    if (type.stars) return vala_value(type, wire);
    if (type.base == V_STRING) {
        type.unowned = true;
        return vala_value(type, wire);
    }
    if (type.base == TY_BOOL)
        return vala_value(type, vala_op(p, OP_LNOT, vala_op(p, OP_LNOT, wire, V_NONE), V_NONE));
    return vala_convert(p, vala_value(VT(TY_I64), wire), type, true);
}

typedef struct {
    const char *name, *symbol;
    uint8_t count;
    bool store;
    uint16_t result;
} HashMethod;

VExpr vala_collection_method(VParser *p, VExpr receiver, CfStr name, VExpr *args, uint8_t count, bool temporary) {
    static const HashMethod methods[] = {
        {"insert", "g_hash_table_insert", 2, true, TY_BOOL},
        {"set", "g_hash_table_insert", 2, true, TY_BOOL},
        {"replace", "g_hash_table_replace", 2, true, TY_BOOL},
        {"lookup", "g_hash_table_lookup", 1, false, TY_VOID},
        {"get", "g_hash_table_lookup", 1, false, TY_VOID},
        {"contains", "g_hash_table_contains", 1, false, TY_BOOL},
        {"remove", "g_hash_table_remove", 1, false, TY_BOOL},
        {"remove_all", "g_hash_table_remove_all", 0, false, TY_VOID},
        {"size", "g_hash_table_size", 0, false, TY_U32},
    };
    const HashMethod *method = NULL;
    for (size_t i = 0; i < sizeof(methods) / sizeof(*methods); i++) {
        if (cf_str_eq(name, cf_str_cstr(methods[i].name))) {
            method = &methods[i];
            break;
        }
    }
    if (!method) cf_die(vala_line(p), "Vala: unknown HashTable method '%.*s'", CF_STR_FMT(name));
    if (count != method->count) cf_die(vala_line(p), "Vala: wrong number of HashTable arguments");
    const VRecord *record = &p->unit->records[receiver.type.base - TY_STRUCT_BASE];
    bool lookup = method->result == TY_VOID && count == 1;
    VType result_type = lookup ? VP(TY_VOID) : VT(method->result == TY_BOOL ? TY_I32 : method->result);
    VBinding binding = {
        .path = method->name, .symbol = method->symbol, .result = result_type,
        .params = {PTR, PTR, PTR}, .count = count + 1, .flags = V_BIND_GLIB,
    };
    VExpr params[] = {vala_value(VP(TY_VOID), receiver.wire), {0}, {0}};
    for (uint8_t i = 0; i < count; i++) {
        if (args[i].argument_mode != V_IN)
            cf_die(vala_line(p), "Vala: HashTable expects value arguments");
        params[i + 1] = element_argument(p, i ? record->element_type : record->key_type, &args[i], method->store);
    }
    VExpr result = vala_call_binding(p, &binding, params, count + 1);
    if (lookup) {
        result = element_result(p, record->element_type, result.wire);
        if (temporary && vala_types_equal(result.type, VT(V_STRING))) result = vala_own(p, result);
    } else if (method->result == TY_BOOL) {
        result = vala_convert(p, result, VT(TY_BOOL), true);
    }
    for (uint8_t i = 0; i < count; i++) vala_discard(p, args[i]);
    vala_discard(p, receiver);
    return result;
}
