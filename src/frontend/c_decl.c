/* C types, declarators and declaration attributes. */
#include "c_synth_internal.h"
#include "c_virtual_decls.h"

#include <stdio.h>
#include <stdlib.h>

static CType       s_typedefs[MAX_TYPEDEFS];
static uint32_t     s_typedef_count;
static bool         s_warned_about_attributes;
static uint32_t     s_param_type_count, s_body_param_count;
static size_t       s_param_type_capacity, s_body_param_capacity;

const StructDef cf_arm_va_list_record = {
    .size = sizeof(ArmVaList), .align = 8, .defined = 1,
};

typedef struct {
    char name[10];
    uint8_t base;
} BuiltinTypedef;

/* Group by spelling length from six to nine bytes. */
static const BuiltinTypedef s_builtin_typedefs[][6] = {
    {{"int8_t", TY_I8}, {"size_t", TY_U64}},
    {{"uint8_t", TY_U8}, {"int16_t", TY_I16}, {"int32_t", TY_I32}, {"int64_t", TY_I64},
     {"ssize_t", TY_I64}},
    {{"uint16_t", TY_U16}, {"uint32_t", TY_U32}, {"uint64_t", TY_U64}, {"intptr_t", TY_I64}},
    {{"uintptr_t", TY_U64}, {"ptrdiff_t", TY_I64}},
};

static bool lookup_typedef(CfStr name, CType *type) {
    /* A declaration in this unit can override a built-in alias. */
    if (s_typedef_count) {
        int idx = cf_synth_find_symbol(SYM_TYPEDEF, name);
        if (idx >= 0) {
            *type = s_typedefs[idx];
            return true;
        }
    }
    if (cf_str_eq(name, CF_STR_LIT("bool"))) {
        *type = make_type(TY_BOOL);
        return true;
    }
    if (cf_str_eq(name, CF_STR_LIT("va_list")) ||
        cf_str_eq(name, CF_STR_LIT("__builtin_va_list"))) {
        *type = builtin_va_list_type();
        return true;
    }
    if (cf_str_eq(name, CF_STR_LIT("wchar_t"))) {
        uint32_t size = cf_wchar_size();
        bool uns = cf_wchar_is_unsigned();
        *type = make_type(size == 2 ? (uns ? TY_U16 : TY_I16)
                                    : (uns ? TY_U32 : TY_I32));
        return true;
    }
    if (name.len < 6 || name.len > 9 || name.ptr[name.len - 2] != '_' || name.ptr[name.len - 1] != 't')
        return false;
    const BuiltinTypedef *aliases = s_builtin_typedefs[name.len - 6];
    for (size_t i = 0; i < sizeof(s_builtin_typedefs[0]) / sizeof(*aliases) && aliases[i].base; i++) {
        if (memcmp(name.ptr, aliases[i].name, name.len) == 0) {
            uint8_t base = aliases[i].base;
            if (cf_target_ilp32()) {
                if (cf_str_eq(name, CF_STR_LIT("size_t")) ||
                    cf_str_eq(name, CF_STR_LIT("uintptr_t")))
                    base = TY_U32;
                else if (cf_str_eq(name, CF_STR_LIT("ssize_t")) ||
                         cf_str_eq(name, CF_STR_LIT("intptr_t")) ||
                         cf_str_eq(name, CF_STR_LIT("ptrdiff_t")))
                    base = TY_I32;
                else if (cf_str_eq(name, CF_STR_LIT("wchar_t")))
                    base = TY_I16;
            }
            *type = make_type(base);
            return true;
        }
    }
    return false;
}

typedef struct {
    uint32_t length, next;
} ArrayDimension;

static ArrayDimension *s_array_shape;
static uint32_t s_array_shapes;
static size_t s_array_capacity;

void cf_decl_reset(void) {
    s_typedef_count = 0;
    s_warned_about_attributes = false;
    s_array_shapes = 0;
    s_param_type_count = 0;
    s_body_param_count = 0;
    g_cf.fn_sig_count = 0;
}

bool cf_decl_warned_about_attributes(void) {
    return s_warned_about_attributes;
}

static uint32_t array_dimension(uint32_t length, uint32_t next) {
    for (uint32_t i = 0; i < s_array_shapes; i++) {
        if (s_array_shape[i].length == length && s_array_shape[i].next == next) return i + 1;
    }
    if (s_array_shapes == s_array_capacity) {
        size_t capacity = s_array_capacity ? 2 * s_array_capacity : 32;
        if (capacity > UINT32_MAX || capacity > SIZE_MAX / sizeof(*s_array_shape))
            cf_die((int)cur_line(), "array shape table overflow");
        ArrayDimension *shape = realloc(s_array_shape, capacity * sizeof(*shape));
        if (!shape) cf_die((int)cur_line(), "cannot grow array shape table");
        s_array_shape = shape;
        s_array_capacity = capacity;
    }
    s_array_shape[s_array_shapes++] = (ArrayDimension){length, next};
    return s_array_shapes;
}

static CType array_element(CType t) {
    if (t.inner_shape) {
        ArrayDimension dim = s_array_shape[t.inner_shape - 1];
        t.array_len = dim.length;
        t.inner_shape = dim.next;
    } else {
        t.is_array = 0;
        t.array_len = 0;
    }
    return t;
}

/* Array decay yields a pointer to the element, which may itself be an array. */
CType cf_ptr_to(CType t) {
    return addr_of_type(t.is_array && !t.ptr_to_arr ? array_element(t) : t);
}

CType cf_deref_type(CType t) {
    if (t.is_array && !t.ptr_to_arr) return array_element(t);
    if (t.ptr_depth) {
        if (atomic_object(t)) t.atomic_level = 0;
        t.ptr_depth--;
        if (t.ptr_to_arr) t.ptr_to_arr--;
        return t;
    }
    cf_die((int)cur_line(), "cannot dereference non-pointer type");
    return t;
}

void cf_decl_apply_dims(CType *ty, uint32_t length) {
    if (ty->ptr_to_arr) cf_die((int)cur_line(), "array of pointers to arrays is unsupported");
    if (ty->is_array) ty->inner_shape = array_dimension(ty->array_len, ty->inner_shape);
    ty->is_array = 1;
    ty->array_len = length;
}

/* Compatibility of two declarations of the same object or parameter (C99
 * 6.2.7).  An omitted array bound is completed by a later declaration and is
 * therefore compatible with any bound. */
bool cf_type_compatible(CType a, CType b) {
    if (a.base != b.base || a.ptr_depth != b.ptr_depth ||
        a.is_array != b.is_array || a.ptr_to_arr != b.ptr_to_arr ||
        a.atomic_level != b.atomic_level || a.fn_sig != b.fn_sig)
        return false;
    if (!a.is_array) return true;
    if (a.array_len && b.array_len && a.array_len != b.array_len) return false;
    if (a.inner_shape == b.inner_shape) return true;
    return cf_type_compatible(array_element(a), array_element(b));
}

uint32_t cf_type_align(CType t) {
    if (t.is_array && t.ptr_to_arr) return cf_ptr_size();   /* T(*)[N] is a pointer */
    if (t.is_array) {
        CType elem = cf_deref_type(t);
        return cf_type_align(elem);
    }
    if (t.ptr_depth > 0) return cf_ptr_size();
    if (t.alignment) return t.alignment;
    switch (t.base) {
    case TY_VOID: case TY_BOOL: case TY_I8: case TY_U8: return 1;
    case TY_I16:  case TY_U16: return 2;
    case TY_I32:  case TY_U32: case TY_F32: return 4;
    case TY_I64:  case TY_U64: case TY_F64: return 8;
    case TY_F128: return 16;
    default:
        if (t.base >= TY_STRUCT_BASE) {
            uint32_t sid = (uint32_t)(t.base - TY_STRUCT_BASE);
            if (sid < g_cf.struct_count || t.base == TY_ARM_VA_LIST) {
                uint32_t align = type_record(t)->align;
                if (align) return align;
            }
        }
        return 8;
    }
}

uint32_t cf_type_size(CType t) {
    if (t.is_array && t.ptr_to_arr) return cf_ptr_size();   /* T(*)[N] is a pointer */
    if (t.is_array) {
        CType elem = cf_deref_type(t);
        /* 64-bit intermediate: `int big[0x40000000]` used to wrap to 0 in
         * uint32_t arithmetic, which then passed the data-arena check and the
         * stack-frame sizing, and the JIT'd program wrote straight past both. */
        uint64_t total = (uint64_t)t.array_len * (uint64_t)cf_type_size(elem);
        if (total > 0xFFFFFFFFu)
            cf_die(0, "type is too large (%llu bytes)", (unsigned long long)total);
        return (uint32_t)total;
    }
    if (t.ptr_depth > 0) return cf_ptr_size();
    switch (t.base) {
    case TY_VOID: return 1;
    case TY_BOOL: case TY_I8: case TY_U8: return 1;
    case TY_I16:  case TY_U16: return 2;
    case TY_I32:  case TY_U32: case TY_F32: return 4;
    case TY_I64:  case TY_U64: case TY_F64: return 8;
    case TY_F128: return 16;
    default:
        if (t.base >= TY_STRUCT_BASE) {
            uint32_t sid = (uint32_t)(t.base - TY_STRUCT_BASE);
            if (sid < g_cf.struct_count || t.base == TY_ARM_VA_LIST)
                return type_record(t)->size;
        }
        return 8;
    }
}

static void add_typedef(CfStr name, CType t) {
    int idx = s_typedef_count ? cf_synth_find_symbol(SYM_TYPEDEF, name) : -1;
    /* An inner typedef shadows a visible outer one with a fresh slot; the
     * outer alias stays intact for the enclosing scope. */
    if (idx >= 0 && cf_synth_in_block_scope() &&
        !cf_synth_symbol_in_current_scope(SYM_TYPEDEF, name))
        idx = -1;
    if (idx < 0) {
        if (s_typedef_count >= MAX_TYPEDEFS) cf_die((int)cur_line(), "too many typedefs");
        idx = (int)s_typedef_count++;
        cf_synth_add_symbol(SYM_TYPEDEF, idx, name);
    }
    s_typedefs[idx] = t;
}

void cf_parse_array_dimensions(CType *type, bool parameter) {
    uint32_t lengths[64];
    size_t count = 0;
    while (peek_kind() == TOK_LBRACK) {
        if (count == sizeof(lengths) / sizeof(*lengths))
            cf_die((int)cur_line(), "too many array dimensions");
        cf_token_pos++;
        bool minimum = false;
        if (parameter && !count) {
            while (is_type_qualifier(peek_kind()) || (!minimum && peek_kind() == TOK_KW_STATIC)) {
                if (peek_kind() == TOK_KW_STATIC) minimum = true;
                cf_token_pos++;
            }
        }
        if (minimum && peek_kind() == TOK_RBRACK)
            cf_die((int)cur_line(), "static array parameter requires a bound");
        if (count && peek_kind() == TOK_RBRACK)
            cf_die((int)cur_line(), "only the outer array dimension can omit its size");
        if (peek_kind() == TOK_RBRACK) {
            lengths[count++] = 0;
        } else {
            bool previous = cf_const_expr_in_array_bound(true);
            lengths[count++] = (uint32_t)cf_parse_const_expr();
            (void)cf_const_expr_in_array_bound(previous);
        }
        expect_tok(TOK_RBRACK, "']'");
    }
    while (count) cf_decl_apply_dims(type, lengths[--count]);
}

uint32_t cf_required_alignment(CType type) {
    if ((type.is_array && !type.ptr_to_arr && !type.array_len) ||
        (!type.ptr_depth && (type.base == TY_VOID ||
         (type.base >= TY_STRUCT_BASE && !type_record(type)->defined))))
        cf_die((int)cur_line(), "alignof requires a complete object type");
    return cf_type_align(type);
}

uint8_t cf_merge_visibility(uint8_t old, uint8_t next) {
    if (old && next && old != next) cf_die((int)cur_line(), "conflicting visibility attributes");
    return next ? next : old;
}

static uint8_t parse_visibility(void) {
    expect_tok(TOK_LPAREN, "'(' after visibility");
    if (peek_kind() != TOK_STR) cf_die((int)cur_line(), "visibility expects a string");
    CfStr name = cf_str(g_cf.str_pool + cur_tok()->val, cur_tok()->len);
    cf_token_pos++;
    expect_tok(TOK_RPAREN, "')' after visibility");
    if (cf_str_eq(name, CF_STR_LIT("default"))) return VIS_DEFAULT;
    if (cf_str_eq(name, CF_STR_LIT("hidden"))) return VIS_HIDDEN;
    if (cf_str_eq(name, CF_STR_LIT("protected"))) return VIS_PROTECTED;
    if (cf_str_eq(name, CF_STR_LIT("internal"))) return VIS_INTERNAL;
    cf_die((int)cur_line(), "unknown visibility '%.*s'", CF_STR_FMT(name));
    return VIS_UNSET;
}

static void parse_alignment_spec(DeclAttributes *attrs, bool standard) {
    expect_tok(TOK_LPAREN, "'(' before alignment");
    int64_t value = standard && cf_is_type_start(cf_token_pos) ? (int64_t)cf_required_alignment(cf_parse_type_name())
                                                    : cf_parse_const_expr();
    expect_tok(TOK_RPAREN, "')' after alignment");
    if (standard && value == 0) return;
    if (value < 1 || value > 16 || (value & (value - 1)))
        cf_die((int)cur_line(), "alignment must be a power of two from 1 to 16");
    if (value > attrs->alignment) attrs->alignment = (uint8_t)value;
}

void cf_parse_gnu_attributes(DeclAttributes *attrs) {
    do {
        cf_token_pos++;
        expect_tok(TOK_LPAREN, "'(' after __attribute__");
        expect_tok(TOK_LPAREN, "'(' before attribute list");
        while (peek_kind() != TOK_RPAREN) {
            const Token *attribute = cur_tok();
            if (attribute->kind != TOK_IDENT &&
                (attribute->kind < TOK_KW_VOID || attribute->kind > TOK_KW_NULL))
                cf_die((int)attribute->line, "expected attribute name");
            CfStr name = tok_name(attribute);
            if (name.len > 4 && !memcmp(name.ptr, "__", 2) &&
                !memcmp(name.ptr + name.len - 2, "__", 2))
                name = cf_str(name.ptr + 2, name.len - 4);
            cf_token_pos++;
            if (cf_str_eq(name, CF_STR_LIT("aligned")) && attrs) {
                parse_alignment_spec(attrs, false);
            } else if (cf_str_eq(name, CF_STR_LIT("packed")) && attrs) {
                attrs->packed = true;
            } else if (cf_str_eq(name, CF_STR_LIT("visibility")) && attrs) {
                attrs->visibility = cf_merge_visibility(attrs->visibility, parse_visibility());
            } else if (cf_str_eq(name, CF_STR_LIT("weak")) && (g_cf.cli_flags & CLI_HOSTED_OBJ)) {
                if (attrs) attrs->weak = true;
            } else if (cf_str_eq(name, CF_STR_LIT("noinline"))) {
                if (attrs) attrs->no_inline = true;
            } else {
                if (!(cf_str_eq(name, CF_STR_LIT("unused")) ||
                      cf_str_eq(name, CF_STR_LIT("deprecated")) ||
                      cf_str_eq(name, CF_STR_LIT("warn_unused_result")) ||
                      cf_str_eq(name, CF_STR_LIT("format")) ||
                      cf_str_eq(name, CF_STR_LIT("nonnull")) ||
                      cf_str_eq(name, CF_STR_LIT("nothrow")) ||
                      cf_str_eq(name, CF_STR_LIT("malloc")) ||
                      cf_str_eq(name, CF_STR_LIT("alloc_size")) ||
                      cf_str_eq(name, CF_STR_LIT("pure")))) {
                    s_warned_about_attributes = true;
                    fprintf(stderr, "cfabric: line %u: warning: ignoring unsupported declaration attribute '%.*s'\n",
                            attribute->line, CF_STR_FMT(name));
                }
                if (peek_kind() == TOK_LPAREN) {
                    unsigned depth = 1;
                    cf_token_pos++;
                    while (depth) {
                        uint16_t k = peek_kind();
                        if (k == TOK_EOF) cf_die((int)cur_line(), "unterminated attribute arguments");
                        if (k == TOK_LPAREN) depth++;
                        else if (k == TOK_RPAREN) depth--;
                        cf_token_pos++;
                    }
                }
            }
            if (peek_kind() != TOK_COMMA) break;
            cf_token_pos++;
        }
        expect_tok(TOK_RPAREN, "')' after attribute list");
        expect_tok(TOK_RPAREN, "')' after __attribute__");
    } while (is_attribute(cur_tok()));
}

bool cf_is_type_start(uint32_t pos) {
    uint16_t k = g_cf.tokens[pos].kind;
    switch (k) {
    case TOK_KW_VOID: case TOK_KW_BOOL: case TOK_KW_CHAR: case TOK_KW_SHORT:
    case TOK_KW_INT: case TOK_KW_LONG: case TOK_KW_SIGNED: case TOK_KW_UNSIGNED:
    case TOK_KW_FLOAT: case TOK_KW_DOUBLE: case TOK_KW_STRUCT: case TOK_KW_UNION:
    case TOK_KW_ENUM: case TOK_KW_CONST: case TOK_KW_STATIC: case TOK_KW_EXTERN: case TOK_VIRTUAL_EXTERN:
    case TOK_KW_INLINE: case TOK_KW_RESTRICT: case TOK_KW_VOLATILE:
    case TOK_KW_REGISTER: case TOK_KW_ATOMIC: case TOK_KW_ALIGNAS:
        return true;
    case TOK_IDENT: {
        CfStr name = tok_name(&g_cf.tokens[pos]);
        CType type;
        return is_attribute(&g_cf.tokens[pos]) || cf_str_eq(name, CF_STR_LIT("_Thread_local")) ||
               (g_cf.c_std >= 23 && (cf_str_eq(name, CF_STR_LIT("thread_local")) ||
                                     cf_str_eq(name, CF_STR_LIT("constexpr")) ||
                                     cf_str_eq(name, CF_STR_LIT("_BitInt")))) ||
               cf_str_eq(name, CF_STR_LIT("_Noreturn")) ||
               (lookup_typedef(name, &type) && cf_synth_find_local(name) < 0);
    }
    default:
        return false;
    }
}

void cf_parse_pointer_stars(CType *type) {
    while (peek_kind() == TOK_STAR) {
        cf_token_pos++;
        *type = addr_of_type(*type);
        while (is_type_qualifier(peek_kind()) || peek_kind() == TOK_KW_ATOMIC) {
            if (peek_kind() == TOK_KW_ATOMIC) qualify_atomic(type);
            cf_token_pos++;
        }
        parse_attributes(NULL);
    }
}

static void *grow_param_pool(void *entries, size_t *capacity, size_t needed, size_t entry_size) {
    size_t next = *capacity ? *capacity * 2 : 256;
    if (next < needed) next = needed;
    if (next > SIZE_MAX / entry_size) cf_die((int)cur_line(), "function parameter table overflow");
    void *grown = realloc(entries, next * entry_size);
    if (!grown) cf_die((int)cur_line(), "cannot grow function parameter table");
    *capacity = next;
    return grown;
}

uint32_t cf_reserve_param_types(uint8_t count) {
    uint32_t offset = s_param_type_count;
    if (count > UINT32_MAX - offset) cf_die((int)cur_line(), "function parameter table overflow");
    uint32_t needed = offset + count;
    if (needed > s_param_type_capacity) {
        g_cf.param_types = grow_param_pool(g_cf.param_types, &s_param_type_capacity,
                                         needed, sizeof(*g_cf.param_types));
    }
    s_param_type_count = needed;
    return offset;
}

static bool resolve_virtual_type(VirtualDeclType spec, CType *type) {
    static const CfStr aliases[] = {
        CF_STR_LIT("size_t"), CF_STR_LIT("ssize_t"), CF_STR_LIT("FILE"),
        CF_STR_LIT("va_list"), CF_STR_LIT("wchar_t"), CF_STR_LIT("int32_t"),
        CF_STR_LIT("uint32_t"), CF_STR_LIT("int64_t"), CF_STR_LIT("uint64_t"),
    };
    if (spec.base < TY_STRUCT_BASE) {
        *type = make_type(spec.base);
    } else if (spec.base == VTYPE_LONG_DOUBLE) {
        *type = make_type(cf_uses_arm_quad() ? TY_F128 : TY_F64);
    } else {
        if (!lookup_typedef(aliases[spec.base - VTYPE_SIZE], type)) return false;
        if (type->is_array || type->fn_sig || type->atomic_level ||
            type->ptr_depth > UINT8_MAX - spec.stars) return false;
    }
    type->ptr_depth += spec.stars;
    return true;
}

bool cf_virtual_signature(const VirtualPrototype *proto, FnSig *sig) {
    if (!resolve_virtual_type(proto->result, &sig->ret_type)) return false;
    CType params[sizeof(proto->params) / sizeof(*proto->params)];
    for (uint8_t i = 0; i < proto->num_params; i++) {
        if (!resolve_virtual_type(proto->params[i], &params[i])) return false;
    }
    sig->num_params = proto->num_params;
    sig->is_variadic = proto->variadic;
    sig->param_offset = 0;
    if (sig->num_params) {
        sig->param_offset = cf_reserve_param_types(sig->num_params);
        memcpy(g_cf.param_types + sig->param_offset, params, sig->num_params * sizeof(*params));
    }
    return true;
}

uint32_t cf_save_body_params(const CfStr *names, uint8_t count) {
    uint32_t offset = s_body_param_count;
    /* At most MAX_CORES functions with MAX_CALL_ARGS parameters per unit. */
    uint32_t needed = offset + count;
    if (needed > s_body_param_capacity) {
        g_cf.body_params = grow_param_pool(g_cf.body_params, &s_body_param_capacity,
                                         needed, sizeof(*g_cf.body_params));
    }
    for (uint8_t i = 0; i < count; i++) {
        g_cf.body_params[offset + i] = (FunctionParam){.name = names[i]};
    }
    s_body_param_count = needed;
    return offset;
}

uint16_t cf_register_fn_sig(FnSig sig) {
    for (uint32_t i = 0; i < g_cf.fn_sig_count; i++) {
        const FnSig *entry = &g_cf.fn_sigs[i];
        if (entry->num_params == sig.num_params && entry->is_variadic == sig.is_variadic &&
            memcmp(&entry->ret_type, &sig.ret_type, sizeof(CType)) == 0 &&
            (!sig.num_params || entry->param_offset == sig.param_offset ||
             memcmp(g_cf.param_types + entry->param_offset, g_cf.param_types + sig.param_offset,
                    sig.num_params * sizeof(CType)) == 0)) {
            return (uint16_t)(i + 1);
        }
    }
    static uint32_t capacity;
    if (g_cf.fn_sig_count == capacity) {
        if (capacity == UINT16_MAX) cf_die((int)cur_line(), "too many function pointer signatures");
        uint32_t next = capacity ? capacity * 2 : 64;
        if (next > UINT16_MAX) next = UINT16_MAX;
        FnSig *signatures = realloc(g_cf.fn_sigs, next * sizeof(*signatures));
        if (!signatures) cf_die((int)cur_line(), "cannot grow function signature table");
        g_cf.fn_sigs = signatures;
        capacity = next;
    }
    uint32_t id = g_cf.fn_sig_count++;
    g_cf.fn_sigs[id] = sig;
    return (uint16_t)(id + 1);
}

CfStr cf_parse_declarator_name(void) {
    uint32_t first = cf_token_pos;
    while (peek_kind() == TOK_LPAREN) cf_token_pos++;
    uint32_t parens = cf_token_pos - first;
    if (peek_kind() != TOK_IDENT) {
        cf_token_pos = first;
        return (CfStr){0};
    }
    CfStr name = tok_name(cur_tok());
    cf_token_pos++;
    while (parens--) expect_tok(TOK_RPAREN, "')' after declarator name");
    return name;
}

FnSig cf_parse_fn_parameters(CType ret_ty, CfStr *names) {
    if (is_function_type(ret_ty)) {
        if (peek_kind() != TOK_SEMI)
            cf_die((int)cur_line(), "function type alias is only allowed in a function declaration");
        return g_cf.fn_sigs[ret_ty.fn_sig - 1];
    }
    expect_tok(TOK_LPAREN, "'(' before parameters");
    FnSig sig = {.ret_type = ret_ty};
    CType params[MAX_CALL_ARGS];
    uint32_t saved_scope = cf_synth_scope_enter();
    if (peek_kind() == TOK_KW_VOID && g_cf.tokens[cf_token_pos + 1].kind == TOK_RPAREN) {
        cf_token_pos++;
    } else if (peek_kind() != TOK_RPAREN) {
        for (;;) {
            if (peek_kind() == TOK_ELLIPSIS) { sig.is_variadic = 1; cf_token_pos++; break; }
            if (sig.num_params == MAX_CALL_ARGS)
                cf_die((int)cur_line(), "too many parameters (max %d)", MAX_CALL_ARGS);
            CType pt = parse_type_spec(NULL, NULL);
            if (peek_kind() == TOK_STAR) cf_parse_pointer_stars(&pt);
            CfStr name = {0};
            CType fnptr;
            if (peek_kind() == TOK_LPAREN && cf_try_parse_fn_ptr_decl(pt, &name, &fnptr)) {
                pt = fnptr;
            } else {
                if (peek_kind() == TOK_IDENT) {
                    name = tok_name(cur_tok());
                    cf_token_pos++;
                } else if (peek_kind() == TOK_LPAREN) {
                    name = cf_parse_declarator_name();
                }
                if (peek_kind() == TOK_LBRACK) cf_parse_array_dimensions(&pt, true);
                if (pt.is_array && !pt.ptr_to_arr) {
                    pt = cf_ptr_to(pt);
                } else if (is_function_type(pt)) {
                    pt.ptr_depth++;
                }
            }
            parse_attributes(NULL);
            if (names && name.len) {
                for (uint8_t i = 0; i < sig.num_params; i++)
                    if (names[i].len && cf_str_eq(names[i], name))
                        cf_die((int)cur_line(), "redefinition of parameter '%.*s'",
                               CF_STR_FMT(name));
            }
            if (names) names[sig.num_params] = name;
            params[sig.num_params++] = pt;
            if (peek_kind() != TOK_COMMA) break;
            cf_token_pos++;
        }
    }
    expect_tok(TOK_RPAREN, "')' after parameter list");
    cf_synth_parameter_scope_set(cf_synth_scope_current());
    cf_synth_scope_leave(saved_scope);
    if (sig.num_params) {
        sig.param_offset = cf_reserve_param_types(sig.num_params);
        memcpy(g_cf.param_types + sig.param_offset, params, sig.num_params * sizeof(params[0]));
    }
    return sig;
}

/* Parses `(*[name][ [N] ])(param_types...)` after return type specifier + return stars */
bool cf_try_parse_fn_ptr_decl(CType ret_ty, CfStr *out_name, CType *out_ty) {
    if (!is_fn_ptr_declarator()) return false;
    cf_token_pos += 2;
    unsigned pointers = 1;
    while (is_type_qualifier(peek_kind()) || peek_kind() == TOK_STAR) {
        if (peek_kind() == TOK_STAR) pointers++;
        cf_token_pos++;
    }
    if (out_name) *out_name = (CfStr){0};
    if (peek_kind() == TOK_IDENT) {
        if (out_name) *out_name = tok_name(cur_tok());
        cf_token_pos++;
    }
    CType ft = make_type(TY_VOID);
    cf_parse_array_dimensions(&ft, false);
    expect_tok(TOK_RPAREN, "')' in function pointer declarator");
    if (!ft.is_array && peek_kind() == TOK_LBRACK) {
        CType at = ret_ty;
        cf_parse_array_dimensions(&at, false);
        while (pointers--) at = addr_of_type(at);
        *out_ty = at;
        return true;
    }
    FnSig sig = cf_parse_fn_parameters(ret_ty, NULL);
    if (pointers > UINT8_MAX) cf_die((int)cur_line(), "pointer nesting is too deep");
    ft.ptr_depth = (uint8_t)pointers;
    ft.fn_sig = cf_register_fn_sig(sig);
    *out_ty = ft;
    return true;
}

static uint32_t alloc_record(void) {
    if (g_cf.struct_count >= MAX_STRUCTS) cf_die((int)cur_line(), "too many structs/unions");
    uint32_t id = g_cf.struct_count++;
    StructDef *record = &g_cf.structs[id];
    /* Reuse the backing storage when compiling the next translation unit. */
    *record = (StructDef){.fields = record->fields, .field_capacity = record->field_capacity};
    return id;
}

static void add_record_field(StructDef *record, StructField field) {
    if (record->num_fields == record->field_capacity) {
        if (record->num_fields == UINT16_MAX) cf_die((int)cur_line(), "too many struct/union fields");
        uint32_t capacity = record->field_capacity ? 2u * record->field_capacity : 8u;
        if (capacity > UINT16_MAX) capacity = UINT16_MAX;
        StructField *fields = realloc(record->fields, capacity * sizeof(*fields));
        if (!fields) cf_die((int)cur_line(), "cannot grow struct/union fields");
        record->fields = fields;
        record->field_capacity = (uint16_t)capacity;
    }
    record->fields[record->num_fields++] = field;
}

static void parse_struct_body(int sid, bool is_union, DeclAttributes attrs) {
    StructDef *sd = &g_cf.structs[sid];
    sd->num_fields = 0;
    sd->size  = 0;
    bool have_named = false;

    expect_tok(TOK_LBRACE, "'{' in struct/union");
    while (peek_kind() != TOK_RBRACE && peek_kind() != TOK_EOF) {
        if (cf_is_static_assert()) {
            cf_parse_static_assert();
            continue;
        }
        if (peek_kind() == TOK_SEMI) {
            cf_token_pos++;
            continue;
        }
        DeclAttributes declaration = {0};
        CType fbase = cf_parse_type_spec_attrs(NULL, NULL, &declaration);
        for (;;) {
            CType ft = fbase;
            cf_parse_pointer_stars(&ft);
            CfStr fname = {0};
            bool flexible = false;
            if (is_fn_ptr_declarator()) {
                CType fpt;
                cf_try_parse_fn_ptr_decl(ft, &fname, &fpt);
                ft = fpt;
            } else if (peek_kind() == TOK_IDENT) {
                fname = tok_name(cur_tok());
                cf_token_pos++;
                flexible = peek_kind() == TOK_LBRACK && g_cf.tokens[cf_token_pos + 1].kind == TOK_RBRACK;
                cf_parse_array_dimensions(&ft, false);
            }
            uint8_t bit_size = 0;
            if (peek_kind() == TOK_COLON) {
                cf_token_pos++;
                if (atomic_object(ft) || ty_is_ptr_or_arr(ft) || ty_is_struct(ft) ||
                    ty_is_float(ft) || ft.base == TY_VOID)
                    cf_die((int)cur_line(), "bit-field requires an integer type");
                int64_t width = cf_parse_const_expr();
                if (width < 0 || width > (ft.base == TY_BOOL ? 1 : (int64_t)cf_type_size(ft) * 8) ||
                    (!width && fname.len))
                    cf_die((int)cur_line(), "invalid bit-field width %lld", (long long)width);
                bit_size = (uint8_t)(width + 1);
            } else if (!fname.len) {
                const StructDef *record = ty_is_struct(ft) ? type_record(ft) : NULL;
                if (!record || !record->defined || strncmp(record->name, "__anon_", 7))
                    cf_die((int)cur_line(), "expected struct/union field name");
            }
            DeclAttributes field = declaration;
            parse_attributes(&field);
            if (flexible && (is_union || !have_named || peek_kind() != TOK_SEMI ||
                             g_cf.tokens[cf_token_pos + 1].kind != TOK_RBRACE))
                cf_die((int)cur_line(), "flexible array must be the last member of a struct with another named member");
            if (fname.len || ty_is_struct(ft)) have_named = true;
            if (fname.len) {
                for (uint16_t i = 0; i < sd->num_fields; i++)
                    if (sd->fields[i].name.len && cf_str_eq(sd->fields[i].name, fname))
                        cf_die((int)cur_line(), "duplicate member '%.*s'", CF_STR_FMT(fname));
            }
            add_record_field(sd, (StructField){
                .name = fname, .type = ft, .alignment = field.alignment, .packed = field.packed,
                .bit_size = bit_size,
            });

            if (peek_kind() == TOK_COMMA) { cf_token_pos++; continue; }
            break;
        }
        expect_tok(TOK_SEMI, "';' after struct/union field");
    }
    expect_tok(TOK_RBRACE, "'}' after struct/union body");
    parse_attributes(&attrs);

    uint64_t bits = 0;
    bool align_unnamed = g_cf.target_arch == ARCH_ARM64 && !CF_ABI_DARWIN;
    sd->align = attrs.alignment ? attrs.alignment : 1;
    for (uint16_t i = 0; i < sd->num_fields; i++) {
        StructField *field = &sd->fields[i];
        bool packed = attrs.packed || field->packed;
        uint32_t align = packed ? 1 : cf_type_align(field->type);
        if (field->alignment > align) align = field->alignment;
        if (atomic_object(field->type) && align < cf_type_align(field->type))
            cf_die((int)cur_line(), "atomic field requires natural alignment");
        uint64_t field_bits = (uint64_t)cf_type_size(field->type) * 8;
        uint64_t start = is_union ? 0 : bits;
        uint32_t align_bits = align * 8;
        if (field->name.len || is_anonymous_member(field) || align_unnamed) {
            if (align > sd->align) sd->align = align;
        }
        if (field->bit_size) {
            unsigned width = field->bit_size - 1;
            if (!width) align_bits = cf_type_align(field->type) * 8;
            if (!width || field->alignment || (!packed && (start % align_bits) + width > field_bits))
                start = (start + align_bits - 1) & ~((uint64_t)align_bits - 1);
            if (!is_union || packed || !width) field_bits = width;
        } else {
            start = (start + align_bits - 1) & ~((uint64_t)align_bits - 1);
        }
        field->offset = (uint32_t)(start / 8);
        field->bit_shift = (uint8_t)(start % 8);
        uint64_t end = start + field_bits;
        if (is_union) {
            if (end > bits) bits = end;
        } else {
            bits = end;
        }
    }
    uint64_t size = ((bits + 7) / 8 + sd->align - 1) & ~((uint64_t)sd->align - 1);
    if (size > UINT32_MAX) cf_die((int)cur_line(), "record type is too large");
    sd->size = (uint32_t)size;
    if (sd->size == 0) sd->size = 1;
    sd->is_union = is_union;
    sd->defined = 1;
}

/* C11 `_Static_assert` (and the `static_assert` macro from <assert.h>, which
 * expands to it).  It is a declaration, so it may appear at file scope, at
 * block scope, or inside a struct/union body. */
bool cf_is_static_assert(void) {
    return peek_kind() == TOK_IDENT &&
           (tok_is_ident_eq(cur_tok(), CF_STR_LIT("_Static_assert")) ||
            tok_is_ident_eq(cur_tok(), CF_STR_LIT("static_assert")));
}

void cf_parse_static_assert(void) {
    uint32_t line = cur_line();
    cf_token_pos++;
    expect_tok(TOK_LPAREN, "'(' after static assertion");
    int64_t condition = cf_parse_const_expr();
    CfStr message = CF_STR_LIT("static assertion failed");
    if (peek_kind() == TOK_COMMA) {
        cf_token_pos++;
        if (peek_kind() != TOK_STR)
            cf_die((int)cur_line(), "static assertion requires a string literal");
        const Token *text = cur_tok();
        message = cf_str(g_cf.str_pool + text->val, text->len);
        cf_token_pos++;
        /* Adjacent string literals are concatenated; only the message is
         * needed, so consume the rest without rebuilding the text. */
        while (peek_kind() == TOK_STR) cf_token_pos++;
    }
    expect_tok(TOK_RPAREN, "')' after static assertion");
    expect_tok(TOK_SEMI, "';' after static assertion");
    if (!condition)
        cf_die((int)line, "static assertion failed: %.*s", CF_STR_FMT(message));
}

static void parse_enum_body(void) {
    expect_tok(TOK_LBRACE, "'{' in enum");
    int64_t next_val = 0;
    uint32_t first_enumerator = cf_synth_enum_mark();
    while (peek_kind() != TOK_RBRACE && peek_kind() != TOK_EOF) {
        /* `true`, `false` and `NULL` are lexed as keywords, but C allows them
         * as ordinary identifiers -- real code does `enum { false, true }`
         * (Doom's doomtype.h does exactly that). Accept them as constant
         * names; the keyword's val/len still point at the source text. */
        uint16_t nk = peek_kind();
        if (nk != TOK_IDENT && nk != TOK_KW_TRUE && nk != TOK_KW_FALSE && nk != TOK_KW_NULL)
            cf_die((int)cur_line(), "expected enum constant");
        CfStr ename = tok_name(cur_tok());
        cf_token_pos++;
        if (peek_kind() == TOK_ASSIGN) {
            cf_token_pos++;
            next_val = cf_parse_const_expr();
        }
        if (cf_synth_enum_defined_since(first_enumerator, ename) ||
            (cf_synth_in_block_scope() &&
             cf_synth_symbol_in_current_scope(SYM_ENUM, ename)))
            cf_die((int)cur_line(), "redefinition of enumerator '%.*s'", CF_STR_FMT(ename));
        cf_synth_add_enum(ename, next_val++);
        if (peek_kind() == TOK_COMMA) cf_token_pos++;
    }
    expect_tok(TOK_RBRACE, "'}' after enum");
}

CType cf_parse_type_spec_attrs(bool *out_is_extern, bool *out_is_static, DeclAttributes *attrs) {
    if (out_is_extern) *out_is_extern = false;
    if (out_is_static) *out_is_static = false;

    bool is_unsigned = false;
    bool is_signed = false;
    int  long_cnt = 0;
    bool is_short = false, is_char = false;
    bool is_void = false, is_bool = false, is_float = false, is_double = false;
    bool got_base = false, named_type = false, atomic = false;
    CType res;

    for (;;) {
        parse_attributes(attrs);
        uint16_t k = peek_kind();
        if (is_type_qualifier(k) || k == TOK_KW_INLINE || k == TOK_KW_REGISTER) {
            cf_token_pos++;
            continue;
        }
        if (k == TOK_KW_EXTERN || k == TOK_VIRTUAL_EXTERN) {
            if (out_is_extern) *out_is_extern = true;
            cf_token_pos++;
            continue;
        }
        if (k == TOK_KW_STATIC) { if (out_is_static) *out_is_static = true; cf_token_pos++; continue; }
        if (g_cf.c_std >= 23 && tok_is_ident_eq(cur_tok(), CF_STR_LIT("constexpr"))) {
            cf_token_pos++;
            continue;
        }
        if (g_cf.c_std >= 23 && tok_is_ident_eq(cur_tok(), CF_STR_LIT("_BitInt"))) {
            cf_token_pos++;
            expect_tok(TOK_LPAREN, "'(' after _BitInt");
            int64_t bits = cf_parse_const_expr();
            expect_tok(TOK_RPAREN, "')' after _BitInt");
            if (bits <= 8)       is_char = true;
            else if (bits <= 16) is_short = true;
            else if (bits > 32)  long_cnt = 2;
            got_base = true;
            continue;
        }
        if (tok_is_ident_eq(cur_tok(), CF_STR_LIT("_Noreturn"))) {
            cf_token_pos++;
            continue;
        }
        if (tok_is_ident_eq(cur_tok(), CF_STR_LIT("_Thread_local")) ||
            (g_cf.c_std >= 23 && tok_is_ident_eq(cur_tok(), CF_STR_LIT("thread_local")))) {
            if (!attrs || !CF_ABI_DARWIN || !(g_cf.cli_flags & CLI_HOSTED_OBJ) ||
                g_cf.target_arch != ARCH_ARM64)
                cf_die((int)cur_line(), "_Thread_local requires macOS ARM64 object output");
            attrs->thread_local = true;
            cf_token_pos++;
            continue;
        }
        if (k == TOK_KW_ALIGNAS) {
            if (!attrs) cf_die((int)cur_line(), "_Alignas requires an object declaration");
            cf_token_pos++;
            parse_alignment_spec(attrs, true);
            continue;
        }
        if (k == TOK_KW_ATOMIC) {
            cf_token_pos++;
            if (peek_kind() == TOK_LPAREN && !got_base && !named_type) {
                cf_token_pos++;
                res = cf_parse_type_name();
                expect_tok(TOK_RPAREN, "')' after _Atomic type");
                named_type = true;
            }
            atomic = true;
            continue;
        }
        if (named_type) break;
        if (k == TOK_KW_UNSIGNED) { is_unsigned = true; got_base = true; cf_token_pos++; continue; }
        if (k == TOK_KW_SIGNED || k == TOK_KW_INT) { if (k == TOK_KW_SIGNED) is_signed = true; got_base = true; cf_token_pos++; continue; }
        if (k == TOK_KW_SHORT)    { is_short    = true; got_base = true; cf_token_pos++; continue; }
        if (k == TOK_KW_LONG)     { long_cnt++;         got_base = true; cf_token_pos++; continue; }
        if (k == TOK_KW_CHAR)     { is_char     = true; got_base = true; cf_token_pos++; continue; }
        if (k == TOK_KW_VOID)     { is_void     = true; got_base = true; cf_token_pos++; continue; }
        if (k == TOK_KW_BOOL)     { is_bool     = true; got_base = true; cf_token_pos++; continue; }
        if (k == TOK_KW_FLOAT)    { is_float    = true; got_base = true; cf_token_pos++; continue; }
        if (k == TOK_KW_DOUBLE)   { is_double   = true; got_base = true; cf_token_pos++; continue; }

        if ((k == TOK_KW_STRUCT || k == TOK_KW_UNION) && !got_base) {
            bool is_union = (k == TOK_KW_UNION);
            cf_token_pos++;
            DeclAttributes record = {0};
            parse_attributes(&record);
            char anon_name[48];
            CfStr sname;
            if (peek_kind() == TOK_IDENT) {
                sname = tok_name(cur_tok());
                cf_token_pos++;
            } else {
                int len = snprintf(anon_name, sizeof(anon_name),
                                   is_union ? "__anon_union_%u" : "__anon_struct_%u", g_cf.struct_count);
                sname = cf_str(anon_name, (size_t)len);
            }
            bool definition = peek_kind() == TOK_LBRACE;
            bool introduces = definition || peek_kind() == TOK_SEMI;
            int sid = cf_synth_find_symbol(SYM_STRUCT, sname);
            /* A declaration that introduces a tag in an inner block shadows
             * a visible outer tag; a mere type reference still uses the
             * outer one. */
            if (sid >= 0 && introduces && cf_synth_in_block_scope() &&
                !cf_synth_symbol_in_current_scope(SYM_STRUCT, sname))
                sid = -1;
            if (sid >= 0 && definition && g_cf.structs[sid].defined)
                cf_die((int)cur_line(), "redefinition of %s '%.*s'",
                       is_union ? "union" : "struct", CF_STR_FMT(sname));
            if (sid < 0) {
                sid = (int)alloc_record();
                cf_synth_add_symbol(SYM_STRUCT, sid, cf_str_terminate(g_cf.structs[sid].name, sname));
            }
            if (definition) {
                parse_struct_body(sid, is_union, record);
            }
            res = make_type((uint16_t)(TY_STRUCT_BASE + sid));
            named_type = true;
            continue;
        }

        if (k == TOK_KW_ENUM && !got_base) {
            cf_token_pos++;
            if (peek_kind() == TOK_IDENT) cf_token_pos++;
            if (peek_kind() == TOK_LBRACE) parse_enum_body();
            res = make_type(TY_I32);
            named_type = true;
            continue;
        }

        if (k == TOK_IDENT && !got_base) {
            CfStr name = tok_name(cur_tok());
            if (lookup_typedef(name, &res)) {
                cf_token_pos++;
                named_type = true;
                continue;
            }
        }
        break;
    }

    if (named_type) {
        if (atomic) qualify_atomic(&res);
        return res;
    }
    if (!got_base) {
        cf_die((int)cur_line(), "expected type specifier");
    }
    if (is_void)        res = make_type(TY_VOID);
    else if (is_bool)   res = make_type(TY_BOOL);
    else if (is_float)  res = make_type(TY_F32);
    else if (is_double) res = make_type(long_cnt && cf_uses_arm_quad() ? TY_F128 : TY_F64);
    else if (is_char)   res = make_type((is_unsigned || (!is_signed && cf_char_is_unsigned())) ? TY_U8 : TY_I8);
    else if (is_short)  res = make_type(is_unsigned ? TY_U16 : TY_I16);
    else if (long_cnt >= 1) {
        /* LP64: `long` is 64-bit.  ILP32 (Xtensa) and LLP64 (Windows x64):
         * only `long long` is 64-bit. */
        bool wide = long_cnt >= 2 || cf_long_size() == 8;
        if (wide) res = make_type(is_unsigned ? TY_U64 : TY_I64);
        else      res = make_type(is_unsigned ? TY_U32 : TY_I32);
    }
    else                res = make_type(is_unsigned ? TY_U32 : TY_I32);
    if (atomic) qualify_atomic(&res);
    return res;
}

CType cf_parse_type_name(void) {
    CType t = parse_type_spec(NULL, NULL);
    cf_parse_pointer_stars(&t);
    if (is_fn_ptr_declarator()) {
        CType fpt;
        cf_try_parse_fn_ptr_decl(t, NULL, &fpt);
        return fpt;
    }
    cf_parse_array_dimensions(&t, false);
    return t;
}

void cf_parse_typedef_decl(void) {
    cf_token_pos++; /* 'typedef' */
    DeclAttributes common = {0};
    CType type = cf_parse_type_spec_attrs(NULL, NULL, &common);
    for (;;) {
        CType base = type;
        DeclAttributes attrs = common;
        cf_parse_pointer_stars(&base);
        CfStr alias;
        if (is_fn_ptr_declarator()) {
            CType fpt;
            cf_try_parse_fn_ptr_decl(base, &alias, &fpt);
            base = fpt;
        } else {
            alias = cf_parse_declarator_name();
            if (!alias.len) cf_die((int)cur_line(), "expected typedef alias name");
            if (peek_kind() == TOK_LPAREN) {
                FnSig sig = cf_parse_fn_parameters(base, NULL);
                base = make_type(TY_VOID);
                base.fn_sig = cf_register_fn_sig(sig);
            }
            cf_parse_array_dimensions(&base, false);
        }
        parse_attributes(&attrs);
        if (attrs.packed)
            cf_die((int)cur_line(), "packed attribute must be applied to a struct, union or field");
        if (attrs.alignment) {
            base.alignment = 0;
            if (base.ptr_depth || base.is_array || ty_is_struct(base) || attrs.alignment > cf_type_align(base))
                cf_die((int)cur_line(), "aligned typedef requires a scalar and alignment no greater than its natural alignment");
            base.alignment = attrs.alignment;
        }
        add_typedef(alias, base);
        if (peek_kind() != TOK_COMMA) break;
        cf_token_pos++;
    }
    expect_tok(TOK_SEMI, "';' after typedef");
}
