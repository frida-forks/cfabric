#include "vala.h"
#include <stdlib.h>

static VConstant read_constant(VParser *p, VExpr value) {
    if (value.wire != V_NONE) {
        const Node *node = &g_cf.nodes[value.wire];
        if (node->op == OP_CONST)
            return (VConstant){.type = value.type, .bits = g_cf.consts[node->imm]};
        if (node->op == OP_STR_ADDR)
            return (VConstant){.type = value.type, .bits = node->imm, .string_literal = true};
    }
    cf_die(vala_line(p), "Vala: expected a constant expression");
}

VExpr vala_constant(VParser *p, VConstant constant) {
    uint8_t flags = vala_flags(constant.type);
    uint16_t wire;
    if (constant.string_literal) {
        wire = vala_node(p, OP_STR_ADDR, FLAG_PURE, 0, V_NONE, V_NONE, V_NONE, (int32_t)constant.bits);
    } else if (flags) {
        wire = vala_node(p, OP_CONST, FLAG_PURE | flags, 0, V_NONE, V_NONE, V_NONE,
                         (int32_t)cf_add_const(constant.bits));
    } else {
        wire = vala_int(p, constant.bits);
    }
    VExpr value = vala_value(constant.type, wire);
    value.constant = true;
    return value;
}

VConstant vala_constant_expression(VParser *p, VType type) {
    // Keep the normal expression parser and type rules, then discard its scratch IR.
    uint32_t nodes = g_cf.node_count, constants = g_cf.const_count;
    bool outer = p->constant_context;
    p->constant_context = true;
    VExpr value = vala_rvalue(p, vala_expr(p));
    if (type.base == UINT16_MAX) type = value.type;
    if (!vala_is_numeric(type) && !vala_is_enum(type) && !vala_types_equal(type, VT(TY_BOOL)) &&
        !vala_types_equal(type, VT(V_STRING)))
        cf_die(vala_line(p), "Vala: constants require a numeric, bool, or string type");
    VExpr converted = vala_convert(p, value, type, false);
    VConstant result = read_constant(p, converted);
    if (vala_is_numeric(type) && vala_is_numeric(value.type) &&
        !vala_flags(type) && !vala_flags(value.type)) {
        int64_t original = read_constant(p, value).bits;
        bool from_unsigned = ty_is_unsigned(vala_abi_type(value.type));
        bool to_unsigned = ty_is_unsigned(vala_abi_type(type));
        if (original != result.bits || (from_unsigned != to_unsigned && original < 0))
            cf_die(vala_line(p), "Vala: constant is out of range for its declared type");
    }
    g_cf.node_count = nodes;
    g_cf.const_count = constants;
    p->constant_context = outer;
    return result;
}

VConstantDecl *vala_find_constant(VParser *p, CfStr space, uint16_t record, CfStr name) {
    for (size_t i = 0; i < p->unit->constant_count; i++) {
        VConstantDecl *decl = &p->unit->constants[i];
        if (decl->record == record && cf_str_eq(decl->name, name) &&
            (record != V_NO_RECORD || cf_str_eq(decl->space, space)))
            return decl;
    }
    return NULL;
}

static void initialize_constant_value(VParser *p, VType type, uint32_t offset) {
    if (!vala_is_struct(p, type)) {
        vala_initialize_global(offset, vala_constant_expression(p, type));
        return;
    }
    const VRecord *record = &p->unit->records[type.base - TY_STRUCT_BASE];
    vala_expect(p, '{', "'{' in constant struct initializer");
    for (uint32_t i = 0; i < record->field_count && vala_kind(p) != '}'; i++) {
        const VField *field = &p->unit->fields[record->first_field + i];
        if (!field->storage || field->static_member) continue;
        initialize_constant_value(p, field->type, offset + field->offset);
        if (!vala_take(p, ',')) break;
    }
    vala_expect(p, '}', "'}' after constant struct initializer");
}

static void initialize_array_level(VParser *p, VType element, unsigned rank,
                                   uint32_t size, uint32_t *offset) {
    vala_expect(p, '{', "'{' in constant array initializer");
    while (vala_kind(p) != '}') {
        if (rank > 1) {
            initialize_array_level(p, element, rank - 1, size, offset);
        } else {
            initialize_constant_value(p, element, *offset);
            *offset += size;
        }
        if (!vala_take(p, ',')) break;
    }
    vala_expect(p, '}', "'}' after constant array initializer");
}

static void evaluate_array_constant(VParser *p, VConstantDecl *decl) {
    VType type = decl->value.type, element = vala_array_element(type);
    if (!vala_is_numeric(element) && !vala_is_enum(element) && !vala_types_equal(element, VT(TY_BOOL)) &&
        !vala_types_equal(element, VT(V_STRING)) && !vala_is_struct(p, element))
        cf_die(vala_line(p), "Vala: unsupported constant array element type");
    vala_array_initializer_extents(p, type, decl->array_extents);
    uint32_t size = vala_size(p, element), bytes = size;
    for (unsigned i = 0; i < type.array; i++) {
        uint32_t extent = decl->array_extents[i];
        if (extent == UINT32_MAX || (extent && bytes > (DATA_ARENA_SIZE - size) / extent))
            cf_die(vala_line(p), "Vala: invalid or oversized constant array initializer");
        bytes *= extent;
    }
    uint32_t offset = decl->array_offset = vala_global_storage(p, "array_constant", bytes + size, true);
    initialize_array_level(p, element, type.array, size, &offset);
}

void vala_evaluate_constant(VParser *p, VConstantDecl *decl) {
    if (!decl->initializer) return;
    if (decl->evaluating) cf_die(vala_line(p), "Vala: circular constant '%.*s'", CF_STR_FMT(decl->name));
    decl->evaluating = true;
    uint32_t pos = p->pos;
    uint16_t record = p->record;
    CfStr space = p->space;
    p->pos = decl->initializer;
    p->record = decl->record;
    p->space = decl->space;
    if (decl->value.type.array) evaluate_array_constant(p, decl);
    else decl->value = vala_constant_expression(p, decl->value.type);
    vala_expect(p, ';', "';' after constant declaration");
    p->pos = pos;
    p->record = record;
    p->space = space;
    decl->initializer = 0;
    decl->evaluating = false;
}

static VExpr native_enum_value(VParser *p, VConstantDecl *decl) {
    const VRecord *record = &p->unit->records[decl->record];
    char name[CF_IDENT_SIZE];
    vala_enum_member_name(p, name, record, decl);
    if (!record->type_function && record->c_header.len && !record->error_type) {
        decl->value.bits = vala_native_constant(p, record->c_header, cf_str_cstr(name));
        decl->native_enum = (CfStr){0};
        return vala_constant(p, decl->value);
    }
    vala_require_runtime(p);
    if (!record->type_function)
        cf_die(vala_line(p), "Vala: native enum '%.*s' has no GType getter", CF_STR_FMT(record->name));
    VBinding ref = {.path = "enum type", .symbol = "g_type_class_ref", .result = VP(TY_VOID),
                    .params = {vala_gtype()}, .count = 1};
    VExpr type;
    if (record->error_type) {
        VBinding getter = {.path = record->type_function, .symbol = record->type_function,
                           .result = vala_gtype(), .flags = V_BIND_GOBJECT};
        type = vala_call_binding(p, &getter, NULL, 0);
    } else {
        type = vala_typeof(p, decl->value.type);
    }
    VExpr klass = vala_call_binding(p, &ref, &type, 1);
    VBinding lookup = {.path = "enum member",
        .symbol = record->enum_kind == 2 ? "g_flags_get_value_by_name" : "g_enum_get_value_by_name",
        .result = VP(TY_VOID), .params = {VP(TY_VOID), VT(V_STRING)}, .count = 2};
    uint16_t literal = vala_node(p, OP_STR_ADDR, FLAG_PURE, 0, V_NONE, V_NONE, V_NONE,
                                 cf_store_literal(name, strlen(name) + 1));
    VExpr args[] = {klass, vala_value(VT(V_STRING), literal)};
    VExpr value = vala_call_binding(p, &lookup, args, 2);
    vala_abort_unless(p, vala_node(p, OP_CMP, FLAG_PURE | FLAG_BOOL, CC_NE,
                                  value.wire, vala_int(p, 0), V_NONE, 0));
    uint16_t bits = vala_node(p, OP_MEM_LD, FLAG_PURE, MEM_I32, value.wire, V_NONE, V_NONE, 0);
    VBinding unref = {.path = "enum type", .symbol = "g_type_class_unref", .result = VT(TY_VOID),
                      .params = {VP(TY_VOID)}, .count = 1};
    vala_call_binding(p, &unref, &klass, 1);
    return vala_value(decl->value.type, bits);
}

VExpr vala_constant_ref(VParser *p, VConstantDecl *decl) {
    if (!vala_can_access(p, decl->record, decl->private, decl->protected))
        cf_die(vala_line(p), "Vala: constant '%.*s' is %s", CF_STR_FMT(decl->name),
               decl->private ? "private" : "protected");
    if (decl->native_enum.len) return native_enum_value(p, decl);
    if (decl->native_header.len) {
        decl->value.string_literal = vala_types_equal(decl->value.type, VT(V_STRING));
        decl->value.bits = decl->value.string_literal ?
            vala_native_string_constant(p, decl->native_header, decl->c_name) :
            vala_native_constant(p, decl->native_header, decl->c_name);
        decl->native_header = (CfStr){0};
    }
    vala_evaluate_constant(p, decl);
    if (decl->value.type.array) {
        VType type = decl->value.type;
        type.unowned = true;
        VExpr array = vala_value(type, vala_global_address(p, decl->array_offset));
        array.constant = array.read_only = true;
        for (unsigned i = 0; i < type.array; i++)
            array.lengths[i] = vala_int(p, decl->array_extents[i]);
        return array;
    }
    return vala_constant(p, decl->value);
}

static const char *literal_text(VConstant constant) {
    return constant.string_literal ? g_cf.str_pool + constant.bits : NULL;
}

VExpr vala_fold_string(VParser *p, int op, VExpr left, VExpr right) {
    const char *a = literal_text(read_constant(p, left));
    const char *b = literal_text(read_constant(p, right));
    if (op == V_EQ || op == V_NE) {
        bool equal = a && b ? !strcmp(a, b) : a == b;
        return vala_value(VT(TY_BOOL), vala_int(p, op == V_EQ ? equal : !equal));
    }
    if (!a || !b) cf_die(vala_line(p), "Vala: string concatenation requires non-null constants");
    size_t an = strlen(a), bn = strlen(b);
    char *text = malloc(an + bn + 1);
    if (!text) cf_die(vala_line(p), "Vala: cannot allocate string constant");
    memcpy(text, a, an);
    memcpy(text + an, b, bn + 1);
    uint32_t offset = cf_store_literal(text, an + bn + 1);
    free(text);
    return vala_constant(p, (VConstant){.type = VT(V_STRING), .bits = offset, .string_literal = true});
}

static uint64_t operand(VParser *p, uint16_t wire) {
    if (wire == V_NONE) return 0;
    VConstant value = read_constant(p, vala_value(VT(TY_VOID), wire));
    // A literal offset of zero still denotes a non-null address.
    return (uint64_t)value.bits + value.string_literal;
}

static double float_value(uint64_t bits, bool single) {
    if (single) {
        uint32_t raw = (uint32_t)bits;
        float value;
        memcpy(&value, &raw, sizeof(value));
        return value;
    }
    double value;
    memcpy(&value, &bits, sizeof(value));
    return value;
}

static uint64_t float_bits(double value, bool single) {
    if (single) {
        float narrow = (float)value;
        uint32_t bits;
        memcpy(&bits, &narrow, sizeof(bits));
        return bits;
    }
    uint64_t bits;
    memcpy(&bits, &value, sizeof(bits));
    return bits;
}

static bool compare_constant(uint8_t cc, int order) {
    switch (cc) {
    case CC_EQ: return order == 0;
    case CC_NE: return order != 0;
    case CC_LT: case CC_LO: return order < 0;
    case CC_LE: case CC_LS: return order <= 0;
    case CC_GT: case CC_HI: return order > 0;
    case CC_GE: case CC_HS: return order >= 0;
    default: return false;
    }
}

static uint64_t fold(VParser *p, uint8_t op, uint8_t flags, uint8_t cc, uint64_t a, uint64_t b) {
    int64_t sa = (int64_t)a, sb = (int64_t)b;
    unsigned shift = b & 63;
    bool single = (flags & FLAG_F32) != 0;
    switch (op) {
    case OP_ADD: return a + b;
    case OP_SUB: return a - b;
    case OP_MUL: return a * b;
    case OP_SDIV: case OP_SMOD:
        if (sa == INT64_MIN && sb == -1) return op == OP_SDIV ? a : 0;
        if (b) return op == OP_SDIV ? sa / sb : sa % sb;
        break;
    case OP_UDIV: case OP_UMOD:
        if (b) return op == OP_UDIV ? a / b : a % b;
        break;
    case OP_AND: return a & b;
    case OP_OR: return a | b;
    case OP_XOR: return a ^ b;
    case OP_SHL: return a << shift;
    case OP_LSR: return a >> shift;
    case OP_ASR: return sa >> shift;
    case OP_NEG: return -a;
    case OP_BITNOT: return ~a;
    case OP_LNOT: return !a;
    case OP_SXTB: return (int64_t)(int8_t)a;
    case OP_SXTH: return (int64_t)(int16_t)a;
    case OP_SXTW: return (int64_t)(int32_t)a;
    case OP_UXTB: return (uint8_t)a;
    case OP_UXTH: return (uint16_t)a;
    case OP_UXTW: return (uint32_t)a;
    case OP_CMP:
        return compare_constant(cc, cc >= CC_LO ? (a > b) - (a < b) : (sa > sb) - (sa < sb));
    case OP_FADD: return float_bits(float_value(a, single) + float_value(b, single), single);
    case OP_FSUB: return float_bits(float_value(a, single) - float_value(b, single), single);
    case OP_FMUL: return float_bits(float_value(a, single) * float_value(b, single), single);
    case OP_FDIV: return float_bits(float_value(a, single) / float_value(b, single), single);
    case OP_FNEG: return a ^ (UINT64_C(1) << (single ? 31 : 63));
    case OP_FCMP: {
        double x = float_value(a, single), y = float_value(b, single);
        if (x != x || y != y) return cc == CC_NE;
        return compare_constant(cc, (x > y) - (x < y));
    }
    case OP_F32_TO_F64: return float_bits(float_value(a, true), false);
    case OP_F64_TO_F32: return float_bits(float_value(a, false), true);
    case OP_ITOF: return single ? float_bits((float)sa, true) : float_bits((double)sa, false);
    case OP_UTOF: return single ? float_bits((float)a, true) : float_bits((double)a, false);
    case OP_FTOI: case OP_FTOU: {
        double x = float_value(a, single);
        if (op == OP_FTOI && x >= -0x1p63 && x < 0x1p63) return (int64_t)x;
        if (op == OP_FTOU && x > -1 && x < 0x1p64) return (uint64_t)x;
        cf_die(vala_line(p), "Vala: float constant is out of integer range");
    }
    default: cf_die(vala_line(p), "Vala: expected a constant expression");
    }
    cf_die(vala_line(p), "Vala: division by zero in constant expression");
}

static bool contract_operand(VParser *p, const Node *nodes, uint16_t wire, const VContractCall *call,
                             unsigned *budget, uint64_t *value) {
    if (wire == V_NONE || !*budget) return false;
    --*budget;
    const Node *node = &nodes[wire];
    if (node->flags & FLAG_FLOAT) return false;
    if (node->op == OP_CONST) {
        *value = g_cf.consts[node->imm];
        return true;
    }
    if (node->op == OP_FFLOP_RD && call && (uint32_t)node->imm < MAX_CALL_ARGS) {
        uint32_t slot = node->imm;
        if (!(call->known[slot / 64] & (UINT64_C(1) << (slot % 64)))) return false;
        *value = call->arguments[slot];
        return true;
    }

    uint64_t a, b = 0;
    switch (node->op) {
    case OP_CMP: case OP_ADD: case OP_SUB: case OP_MUL: case OP_AND: case OP_OR:
        if (!contract_operand(p, nodes, node->in1, call, budget, &b)) return false;
        break;
    case OP_NEG: case OP_LNOT:
    case OP_SXTB: case OP_SXTH: case OP_SXTW: case OP_UXTB: case OP_UXTH: case OP_UXTW:
        break;
    default:
        return false;
    }
    if (!contract_operand(p, nodes, node->in0, call, budget, &a)) return false;
    *value = fold(p, node->op, node->flags, node->aux, a, b);
    return true;
}

bool vala_contract_guard(VParser *p, const Node *nodes, uint16_t wire, const VContractCall *call, uint64_t *value) {
    unsigned budget = 64;
    return contract_operand(p, nodes, wire, call, &budget, value);
}

bool vala_contract_value(VParser *p, uint16_t wire, uint64_t *value) {
    return vala_contract_guard(p, g_cf.nodes, wire, NULL, value);
}

uint16_t vala_fold_constant(VParser *p, uint8_t op, uint8_t flags, uint8_t cc,
                            uint16_t a, uint16_t b) {
    uint64_t bits = fold(p, op, flags, cc, operand(p, a), operand(p, b));
    uint8_t result_flags = flags & (FLAG_FLOAT | FLAG_F32);
    if (!(result_flags & FLAG_FLOAT)) result_flags = (int64_t)bits >= 0 ? FLAG_NONNEG : 0;
    return cf_ir_append(OP_CONST, FLAG_PURE | result_flags, 0, V_NONE, V_NONE, V_NONE,
                        (int32_t)cf_add_const((int64_t)bits));
}
