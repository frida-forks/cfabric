#include "vala.h"

#define PTR {.base = TY_VOID, .stars = 1}
#define TYPE(t) {.base = (t)}

static bool supported_element(VType type) {
    return !type.array && !type.unowned &&
           (type.stars || (type.base >= TY_BOOL && type.base <= TY_U32) || type.base == V_STRING);
}

int vala_collection_type(VParser *p, CfStr space, CfStr name) {
    if ((space.len && !cf_str_eq(space, CF_STR_LIT("GLib"))) || !vala_has_glib()) return -1;
    static const char *names[] = {
        [V_COLLECTION_HASH] = "HashTable", [V_COLLECTION_LIST] = "List", [V_COLLECTION_SLIST] = "SList",
        [V_COLLECTION_QUEUE] = "Queue", [V_COLLECTION_ARRAY] = "GenericArray",
    };
    enum VCollection kind = V_COLLECTION_NONE;
    for (size_t i = 1; i < sizeof(names) / sizeof(*names); i++) {
        if (cf_str_eq(name, cf_str_cstr(names[i]))) kind = (enum VCollection)i;
    }
    if (!kind) return -1;
    vala_expect(p, '<', "'<' after collection type");
    VType key = VT(TY_VOID);
    if (kind == V_COLLECTION_HASH) {
        key = vala_type(p, true);
        vala_expect(p, ',', "',' between HashTable type arguments");
    }
    VType value = vala_type(p, true);
    vala_expect(p, '>', "'>' after collection type arguments");
    if ((kind == V_COLLECTION_HASH && !supported_element(key)) || !supported_element(value))
        cf_die(vala_line(p), "Vala: collections support strings, pointers, and integers up to 32 bits");
    VUnit *u = p->unit;
    for (uint16_t i = 0; i < u->record_count; i++) {
        const VRecord *record = &u->records[i];
        if (record->collection == kind &&
            vala_types_equal(record->key_type, key) && vala_types_equal(record->element_type, value))
            return i;
    }
    if (u->record_count == MAX_STRUCTS) cf_die(vala_line(p), "Vala: too many types");
    uint16_t id = u->record_count++;
    u->records[id] = (VRecord){.name = name, .space = CF_STR_LIT("GLib"),
        .key_type = key, .element_type = value, .collection = kind,
        .is_class = true, .compact = true, .foreign = true, .defined = true,
        .parent = V_NO_RECORD, .release_core = -1,
    };
    if (kind == V_COLLECTION_HASH) {
        u->records[id].ref_function = CF_STR_LIT("g_hash_table_ref");
        u->records[id].unref_function = CF_STR_LIT("g_hash_table_unref");
    } else if (kind == V_COLLECTION_ARRAY) {
        u->records[id].ref_function = CF_STR_LIT("g_ptr_array_ref");
        u->records[id].unref_function = CF_STR_LIT("g_ptr_array_unref");
    }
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
    if (record->collection != V_COLLECTION_HASH) {
        if (name.len || count) cf_die(vala_line(p), "Vala: collection constructor takes no arguments");
        VExpr result = vala_value(type, V_NONE);
        if (record->collection == V_COLLECTION_LIST || record->collection == V_COLLECTION_SLIST) {
            result.wire = vala_int(p, 0);
        } else if (record->collection == V_COLLECTION_QUEUE) {
            static const VBinding queue = {"Queue", "g_queue_new", PTR, {{0}}, 0, false, V_BIND_GLIB};
            result.wire = vala_call_binding(p, &queue, NULL, 0).wire;
        } else {
            static const VBinding array = {"GenericArray", "g_ptr_array_new_full", PTR,
                                            {TYPE(TY_U32), PTR}, 2, false, V_BIND_GLIB};
            VExpr params[] = {vala_value(VT(TY_U32), vala_int(p, 0)), destroy_callback(p, record->element_type)};
            result.wire = vala_call_binding(p, &array, params, 2).wire;
        }
        result.owned_reference = true;
        return result;
    }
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

static VExpr hash_method(VParser *p, VExpr receiver, CfStr name, VExpr *args, uint8_t count, bool temporary) {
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

static VExpr pointer_field(VParser *p, uint16_t address, int32_t offset) {
    VExpr value = {.type = VP(TY_VOID), .place = V_MEMORY, .wire = address, .offset = offset};
    return vala_rvalue(p, value);
}

bool vala_is_list(VParser *p, VType type) {
    if (!vala_is_class(p, type)) return false;
    enum VCollection collection = p->unit->records[type.base - TY_STRUCT_BASE].collection;
    return collection == V_COLLECTION_LIST || collection == V_COLLECTION_SLIST;
}

VExpr vala_list_element(VParser *p, VType type, uint16_t node) {
    VType element = p->unit->records[type.base - TY_STRUCT_BASE].element_type;
    return element_result(p, element, pointer_field(p, node, 0).wire);
}

VExpr vala_list_next(VParser *p, uint16_t node) {
    return pointer_field(p, node, cf_ptr_size());
}

bool vala_collection_release(VParser *p, VExpr value) {
    const VRecord *record = &p->unit->records[value.type.base - TY_STRUCT_BASE];
    static const char *releases[][2] = {
        [V_COLLECTION_LIST] = {"g_list_free", "g_list_free_full"},
        [V_COLLECTION_SLIST] = {"g_slist_free", "g_slist_free_full"},
        [V_COLLECTION_QUEUE] = {"g_queue_free", "g_queue_free_full"},
    };
    if (record->collection < V_COLLECTION_LIST || record->collection > V_COLLECTION_QUEUE) return false;
    bool destroy_elements = vala_types_equal(record->element_type, VT(V_STRING));
    const char *symbol = releases[record->collection][destroy_elements];
    VBinding binding = {
        .path = symbol, .symbol = symbol, .result = VT(TY_VOID),
        .params = {PTR, PTR}, .count = 1 + destroy_elements, .flags = V_BIND_GLIB,
    };
    VExpr args[] = {vala_value(VP(TY_VOID), vala_rvalue(p, value).wire),
                    destroy_callback(p, record->element_type)};
    uint32_t done = cf_new_label(vala_line(p));
    vala_branch(p, OP_BRZ, args[0].wire, done);
    vala_call_binding(p, &binding, args, binding.count);
    vala_branch(p, OP_LABEL, V_NONE, done);
    return true;
}

bool vala_collection_property(VParser *p, VExpr receiver, CfStr name, VExpr *result) {
    if (!cf_str_eq(name, CF_STR_LIT("length")) || !vala_is_class(p, receiver.type) ||
        p->unit->records[receiver.type.base - TY_STRUCT_BASE].collection != V_COLLECTION_ARRAY) return false;
    VExpr length = {.type = VT(TY_U32), .place = V_MEMORY, .offset = (int32_t)cf_ptr_size(),
                    .wire = vala_rvalue(p, receiver).wire};
    *result = vala_rvalue(p, length);
    vala_discard(p, receiver);
    return true;
}

bool vala_collection_index(VParser *p, VExpr receiver, VExpr index, VExpr *result) {
    if (!vala_is_class(p, receiver.type)) return false;
    const VRecord *record = &p->unit->records[receiver.type.base - TY_STRUCT_BASE];
    if (record->collection != V_COLLECTION_ARRAY) return false;
    if (!vala_is_numeric(index.type) || vala_flags(index.type))
        cf_die(vala_line(p), "Vala: collection index must be an integer");
    receiver = vala_rvalue(p, receiver);
    uint16_t data = pointer_field(p, receiver.wire, 0).wire;
    uint16_t offset = vala_op(p, OP_MUL, index.wire, vala_int(p, cf_ptr_size()));
    uint16_t address = vala_op(p, OP_ADD, data, offset);
    *result = element_result(p, record->element_type, pointer_field(p, address, 0).wire);
    if (receiver.owned_reference && vala_types_equal(result->type, VT(V_STRING))) *result = vala_own(p, *result);
    vala_discard(p, receiver);
    return true;
}

enum SequenceAction { SEQ_STORE, SEQ_SET_HEAD, SEQ_PEEK, SEQ_NTH, SEQ_POP, SEQ_LENGTH, SEQ_EMPTY };

typedef struct {
    const char *name;
    const char *suffix;
    enum SequenceAction action;
} SequenceMethod;

static VExpr sequence_method(VParser *p, VExpr storage, VExpr receiver, CfStr name, VExpr *args, uint8_t count) {
    static const SequenceMethod list[] = {
        {"append", "append", SEQ_SET_HEAD}, {"prepend", "prepend", SEQ_SET_HEAD},
        {"nth_data", "nth_data", SEQ_NTH}, {"length", "length", SEQ_LENGTH}, {0},
    };
    static const SequenceMethod queue[] = {
        {"push_head", "push_head", SEQ_STORE}, {"push_tail", "push_tail", SEQ_STORE},
        {"peek_head", "peek_head", SEQ_PEEK}, {"peek_tail", "peek_tail", SEQ_PEEK},
        {"pop_head", "pop_head", SEQ_POP}, {"pop_tail", "pop_tail", SEQ_POP},
        {"get_length", "get_length", SEQ_LENGTH}, {"is_empty", "is_empty", SEQ_EMPTY}, {0},
    };
    static const SequenceMethod array[] = {{"add", "add", SEQ_STORE}, {0}};
    const VRecord *record = &p->unit->records[receiver.type.base - TY_STRUCT_BASE];
    static const char *prefixes[] = {
        [V_COLLECTION_LIST] = "g_list_", [V_COLLECTION_SLIST] = "g_slist_",
        [V_COLLECTION_QUEUE] = "g_queue_", [V_COLLECTION_ARRAY] = "g_ptr_array_",
    };
    if (record->collection == V_COLLECTION_ARRAY && cf_str_eq(name, CF_STR_LIT("get"))) {
        VExpr result;
        if (count != 1) cf_die(vala_line(p), "Vala: get requires one index");
        vala_collection_index(p, receiver, args[0], &result);
        return result;
    }
    const SequenceMethod *method = record->collection == V_COLLECTION_QUEUE ? queue :
                                   record->collection == V_COLLECTION_ARRAY ? array : list;
    while (method->name && !cf_str_eq(name, cf_str_cstr(method->name))) method++;
    if (!method->name) cf_die(vala_line(p), "Vala: unknown collection method '%.*s'", CF_STR_FMT(name));
    enum SequenceAction action = method->action;
    bool store = action == SEQ_STORE || action == SEQ_SET_HEAD;
    if (count != (uint8_t)(store || action == SEQ_NTH) || (count && args[0].argument_mode != V_IN))
        cf_die(vala_line(p), "Vala: wrong collection method arguments");
    if (action == SEQ_SET_HEAD &&
        (storage.place == V_VALUE || storage.read_only || storage.type.unowned))
        cf_die(vala_line(p), "Vala: list mutation requires an owning variable");
    char symbol[CF_IDENT_SIZE];
    snprintf(symbol, sizeof(symbol), "%s%s", prefixes[record->collection], method->suffix);
    bool element = action == SEQ_NTH || action == SEQ_PEEK || action == SEQ_POP;
    VType result_type = element || action == SEQ_SET_HEAD ? VP(TY_VOID) :
                       VT(action == SEQ_LENGTH ? TY_U32 : action == SEQ_EMPTY ? TY_I32 : TY_VOID);
    VBinding binding = {.path = method->name, .symbol = symbol, .result = result_type,
                        .params = {PTR, PTR}, .count = count + 1, .flags = V_BIND_GLIB};
    VExpr params[] = {vala_value(VP(TY_VOID), receiver.wire), {0}};
    if (action == SEQ_NTH) {
        binding.params[1] = VT(TY_U32);
        params[1] = vala_convert(p, args[0], VT(TY_U32), false);
    } else if (store) {
        params[1] = element_argument(p, record->element_type, &args[0], true);
    }
    VExpr result = vala_call_binding(p, &binding, params, count + 1);
    if (action == SEQ_SET_HEAD) {
        VExpr head = vala_value(storage.type, result.wire);
        head.owned_reference = true;
        /* GLib returns the same list with a possibly different head. */
        vala_assign(p, storage, head, true);
        result = vala_value(VT(TY_VOID), V_NONE);
    } else if (element) {
        result = element_result(p, record->element_type, result.wire);
        if (vala_types_equal(result.type, VT(V_STRING))) {
            if (action == SEQ_POP) {
                if (vala_posix_profile()) {
                    VExpr original = vala_value(VP(TY_VOID), result.wire);
                    static const VBinding release = {"g_free", "g_free", TYPE(TY_VOID),
                                                     {PTR}, 1, false, V_BIND_GLIB};
                    result = vala_own(p, result);
                    vala_call_binding(p, &release, &original, 1);
                }
                result.owned_reference = true;
            } else if (storage.owned_reference) {
                result = vala_own(p, result);
            }
        }
    } else if (action == SEQ_EMPTY) {
        result = vala_convert(p, result, VT(TY_BOOL), true);
    }
    if (count) vala_discard(p, args[0]);
    vala_discard(p, receiver);
    return result;
}

VExpr vala_collection_method(VParser *p, VExpr storage, VExpr receiver, CfStr name, VExpr *args, uint8_t count) {
    if (p->unit->records[receiver.type.base - TY_STRUCT_BASE].collection == V_COLLECTION_HASH)
        return hash_method(p, receiver, name, args, count, storage.owned_reference);
    return sequence_method(p, storage, receiver, name, args, count);
}
