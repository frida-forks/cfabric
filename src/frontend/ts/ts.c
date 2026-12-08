#include "frontend/frontend.h"
#include "cfabric_ir.h"

#include <ctype.h>
#include <limits.h>
#include <stdlib.h>

enum {
    TS_NAME = 256, TS_NUM, TS_STRING, TS_CONSOLE, TS_FUNCTION, TS_EXPORT, TS_LET, TS_CONST, TS_RETURN,
    TS_IF, TS_ELSE, TS_WHILE, TS_TRUE, TS_FALSE, TS_VOID,
    TS_IMPORT, TS_INTERFACE, TS_EXTENDS, TS_DEFAULT,
    TS_EQ, TS_NE, TS_LE, TS_GE, TS_AND, TS_OR, TS_UNSUPPORTED,
};

/* Stay within the eight ARM64 argument registers for each type. macOS uses
 * compact stack slots for small C parameters once those registers fill up. */
enum { TS_MAX_PARAMS = 8 };

typedef struct {
    CfStr text;
    int kind;
    int line;
} TsToken;

typedef struct {
    TsToken token;
    const char *next;
} TsLexer;

typedef struct {
    CfStr name;
    TsLexer body;
    TsLexer after_body;
} TsFunction;

typedef struct {
    CfStr binding;
    uint32_t first_method;
    size_t prefix_len;
    uint32_t method_count;
} TsModule;

typedef struct {
    uint32_t param_offset;
    uint8_t count, result;
} TsSignature;

typedef struct {
    uint8_t type;
    uint16_t wire;
} TsValue;

typedef struct {
    CfStr name;
    uint16_t slot;
    uint8_t type;
    bool read_only;
} TsLocal;

typedef struct {
    TsLexer lex;
    IPCore *core;
    TsLocal locals[MAX_LOCALS];
    unsigned local_count;
    unsigned depth;
} TsParser;

/* Signatures and bodies are registered before lowering, so direct calls may
 * refer to functions declared later in the file. */
static TsFunction functions[MAX_CORES];
static TsModule modules[MAX_CORES];
static uint16_t native_methods[MAX_EXTERNS];
static uint32_t module_count, method_count;

static bool digit(char c) { return c >= '0' && c <= '9'; }

static bool name_start(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || c == '$';
}

static int keyword(CfStr name) {
    static const struct { CfStr text; int kind; } words[] = {
        {CF_STR_INIT("function"), TS_FUNCTION}, {CF_STR_INIT("export"), TS_EXPORT},
        {CF_STR_INIT("let"), TS_LET}, {CF_STR_INIT("const"), TS_CONST},
        {CF_STR_INIT("return"), TS_RETURN}, {CF_STR_INIT("if"), TS_IF},
        {CF_STR_INIT("else"), TS_ELSE}, {CF_STR_INIT("while"), TS_WHILE},
        {CF_STR_INIT("true"), TS_TRUE}, {CF_STR_INIT("false"), TS_FALSE},
        {CF_STR_INIT("void"), TS_VOID}, {CF_STR_INIT("console"), TS_CONSOLE},
        {CF_STR_INIT("import"), TS_IMPORT}, {CF_STR_INIT("interface"), TS_INTERFACE},
        {CF_STR_INIT("extends"), TS_EXTENDS}, {CF_STR_INIT("default"), TS_DEFAULT},
    };
    static const char *const reserved[] = {
        "await", "break", "case", "catch", "class", "continue", "debugger",
        "delete", "do", "enum", "finally", "for", "implements",
        "in", "instanceof", "new", "null", "package", "private",
        "protected", "public", "static", "super", "switch", "this", "throw",
        "try", "typeof", "var", "with", "yield",
    };
    for (size_t i = 0; i < sizeof(words) / sizeof(*words); i++)
        if (cf_str_eq(name, words[i].text)) return words[i].kind;
    for (size_t i = 0; i < sizeof(reserved) / sizeof(*reserved); i++)
        if (cf_str_eq(name, cf_str_cstr(reserved[i]))) return TS_UNSUPPORTED;
    return TS_NAME;
}

static void advance(TsLexer *lex) {
    static const struct { CfStr text; int kind; } operators[] = {
        {CF_STR_INIT("==="), TS_EQ}, {CF_STR_INIT("!=="), TS_NE},
        {CF_STR_INIT("<="), TS_LE}, {CF_STR_INIT(">="), TS_GE},
        {CF_STR_INIT("&&"), TS_AND}, {CF_STR_INIT("||"), TS_OR},
        {CF_STR_INIT("++"), TS_UNSUPPORTED}, {CF_STR_INIT("--"), TS_UNSUPPORTED},
    };
    const char *s = lex->next;
    int line = lex->token.line;
    for (;;) {
        if (isspace((unsigned char)*s)) {
            line += *s == '\n' || (*s == '\r' && s[1] != '\n');
            s++;
        } else if (s[0] == '/' && s[1] == '/') {
            while (*s && *s != '\n' && *s != '\r') s++;
        } else if (s[0] == '/' && s[1] == '*') {
            int start_line = line;
            s += 2;
            while (*s && !(s[0] == '*' && s[1] == '/')) {
                line += *s == '\n' || (*s == '\r' && s[1] != '\n');
                s++;
            }
            if (!*s) cf_die(start_line, "TypeScript: unterminated block comment");
            s += 2;
        } else {
            break;
        }
    }

    const char *start = s;
    int kind = (unsigned char)*s;
    if (name_start(*s)) {
        do { s++; } while (name_start(*s) || digit(*s));
        kind = keyword(cf_str_between(start, s));
    } else if (*s == '\'' || *s == '"') {
        char quote = *s++;
        while (*s && *s != quote && *s != '\n' && *s != '\r') {
            if (*s == '\\' && s[1] && s[1] != '\n' && s[1] != '\r') s++;
            s++;
        }
        if (*s != quote) cf_die(line, "TypeScript: unterminated string literal");
        s++;
        kind = TS_STRING;
    } else if (digit(*s) || (*s == '.' && digit(s[1]))) {
        if (*s == '0' && digit(s[1])) cf_die(line, "TypeScript: leading zero in decimal literal");
        while (digit(*s)) s++;
        if (*s == '.') {
            s++;
            while (digit(*s)) s++;
        }
        if (*s == 'e' || *s == 'E') {
            s++;
            if (*s == '+' || *s == '-') s++;
            if (!digit(*s)) cf_die(line, "TypeScript: expected digits in decimal exponent");
            while (digit(*s)) s++;
        }
        kind = TS_NUM;
    } else if (*s) {
        s++;
        for (size_t i = 0; i < sizeof(operators) / sizeof(*operators); i++) {
            CfStr op = operators[i].text;
            if (strncmp(start, op.ptr, op.len) != 0) continue;
            s = start + op.len;
            kind = operators[i].kind;
            break;
        }
    }
    lex->token = (TsToken){cf_str_between(start, s), kind, line};
    lex->next = s;
}

static bool take(TsParser *p, int kind) {
    if (p->lex.token.kind != kind) return false;
    advance(&p->lex);
    return true;
}

static void expect(TsParser *p, int kind, const char *what) {
    if (!take(p, kind)) cf_die(p->lex.token.line, "TypeScript: expected %s", what);
}

static TsToken name_token(TsParser *p) {
    TsToken name = p->lex.token;
    expect(p, TS_NAME, "an identifier");
    if (name.text.len >= CF_IDENT_SIZE) cf_die(name.line, "TypeScript: identifier too long");
    return name;
}

static void expect_word(TsParser *p, const char *word) {
    TsToken token = name_token(p);
    if (!cf_str_eq(token.text, cf_str_cstr(word))) cf_die(token.line, "TypeScript: expected '%s'", word);
}

static bool take_word(TsParser *p, CfStr word) {
    return p->lex.token.kind == TS_NAME && cf_str_eq(p->lex.token.text, word) && take(p, TS_NAME);
}

static uint8_t parse_type(TsParser *p, bool allow_void, bool allow_int32) {
    TsToken tok = p->lex.token;
    if (allow_void && take(p, TS_VOID)) return TY_VOID;
    if (take(p, TS_NAME)) {
        if (cf_str_eq(tok.text, CF_STR_LIT("number"))) return TY_F64;
        if (cf_str_eq(tok.text, CF_STR_LIT("boolean"))) return TY_BOOL;
        if (allow_int32 && cf_str_eq(tok.text, CF_STR_LIT("Int32"))) return TY_I32;
    }
    cf_die(tok.line, "TypeScript: unsupported type");
}

static const char *type_name(uint8_t type) {
    switch (type) {
    case TY_BOOL: return "boolean";
    case TY_F64: return "number";
    default: return "void";
    }
}

static void require_type(int line, uint8_t expected, uint8_t actual) {
    if (expected != actual)
        cf_die(line, "TypeScript: expected %s, got %s", type_name(expected), type_name(actual));
}

static int find_function(CfStr name) {
    for (uint32_t i = 0; i < g_cf.core_count; i++)
        if (cf_str_eq(functions[i].name, name)) return (int)i;
    return -1;
}

static const TsModule *find_module(CfStr binding) {
    for (uint32_t i = 0; i < module_count; i++)
        if (cf_str_eq(modules[i].binding, binding)) return &modules[i];
    return NULL;
}

static int find_extern(CfStr name) {
    for (uint32_t i = 0; i < g_cf.extern_count; i++)
        if (cf_str_eq(cf_str_cstr(g_cf.externs[i].name), name)) return (int)i;
    return -1;
}

static int register_extern(CfStr name, uint8_t result, const CType *params, uint8_t count,
                           bool variadic, int line) {
    if (find_function(name) >= 0)
        cf_die(line, "TypeScript: native symbol '%.*s' conflicts with a function", CF_STR_FMT(name));
    int id = find_extern(name);
    if (id >= 0) {
        const ExternFn *e = &g_cf.externs[id];
        if (e->ret_type.base != result || e->num_params != count || e->is_variadic != variadic)
            cf_die(line, "TypeScript: conflicting signatures for '%.*s'", CF_STR_FMT(name));
        for (uint8_t i = 0; i < count; i++) {
            CType previous = g_cf.param_types[e->param_offset + i];
            if (previous.base != params[i].base || previous.ptr_depth != params[i].ptr_depth)
                cf_die(line, "TypeScript: conflicting signatures for '%.*s'", CF_STR_FMT(name));
        }
        return id;
    }
    if (g_cf.extern_count == MAX_EXTERNS) cf_die(line, "TypeScript: too many native symbols");
    id = (int)g_cf.extern_count++;
    ExternFn *e = &g_cf.externs[id];
    *e = (ExternFn){.ret_type.base = result, .num_params = count, .is_variadic = variadic,
                    .param_offset = cf_reserve_param_types(count)};
    cf_str_terminate(e->name, name);
    if (count) memcpy(g_cf.param_types + e->param_offset, params, count * sizeof(*params));
    return id;
}

static TsLocal *find_local(TsParser *p, CfStr name) {
    for (unsigned i = p->local_count; i > 0; i--)
        if (cf_str_eq(p->locals[i - 1].name, name)) return &p->locals[i - 1];
    return NULL;
}

static uint8_t value_flags(uint8_t type) {
    return type == TY_F64 ? FLAG_FLOAT : type == TY_BOOL ? FLAG_BOOL : 0;
}

static uint16_t emit(TsParser *p, uint8_t op, uint8_t flags, uint8_t aux,
                     uint16_t a, uint16_t b, int32_t imm) {
    if (g_cf.node_count >= MAX_NODES) cf_die(p->lex.token.line, "TypeScript: netlist node limit exceeded");
    return cf_ir_append(op, flags, aux, a, b, WIRE_NONE, imm);
}

static uint16_t op(TsParser *p, uint8_t kind, uint8_t flags, uint16_t a, uint16_t b) {
    return emit(p, kind, FLAG_PURE | flags, 0, a, b, 0);
}

static uint16_t constant(TsParser *p, uint8_t flags, int64_t bits) {
    return emit(p, OP_CONST, FLAG_PURE | flags, 0, WIRE_NONE, WIRE_NONE,
                (int32_t)cf_add_const(bits));
}

static uint16_t boolean_bit(TsParser *p, uint16_t wire) {
    return emit(p, OP_AND_IMM, FLAG_PURE | FLAG_BOOL, 0, wire, WIRE_NONE,
                (int32_t)cf_add_const(1));
}

static uint16_t slot(TsParser *p, uint8_t type) {
    if (p->core->num_locals >= MAX_LOCALS)
        cf_die(p->lex.token.line, "TypeScript: too many local slots");
    bool fp = type == TY_F64;
    cf_flop_count(p->core, fp);
    return cf_add_core_slot(p->core, (FlopSlot){.is_fp = fp});
}

static uint16_t read_slot(TsParser *p, uint8_t type, uint16_t index) {
    return emit(p, OP_FFLOP_RD, FLAG_PURE | value_flags(type), 0, WIRE_NONE, WIRE_NONE, index);
}

static void write_slot(TsParser *p, TsValue value, uint16_t index) {
    emit(p, OP_FFLOP_WR, value_flags(value.type), 0, value.wire, WIRE_NONE, index);
}

static uint32_t label(TsParser *p) { return cf_new_label(p->lex.token.line); }

static void branch(TsParser *p, uint8_t kind, uint16_t condition, uint32_t target) {
    emit(p, kind, 0, 0, condition, WIRE_NONE, (int32_t)target);
}

static void add_local(TsParser *p, TsToken name, uint8_t type, bool read_only) {
    if (find_local(p, name.text) || find_function(name.text) >= 0 || find_module(name.text))
        cf_die(name.line, "TypeScript: duplicate or shadowing name '%.*s'", CF_STR_FMT(name.text));
    uint16_t index = slot(p, type);
    p->locals[p->local_count++] = (TsLocal){name.text, index, type, read_only};
}

static void enter(TsParser *p) {
    if (++p->depth > 128) cf_die(p->lex.token.line, "TypeScript: nesting limit exceeded");
}

static TsValue expression(TsParser *p, int min_precedence);

static TsSignature call_signature(uint8_t kind, int id) {
    if (kind == OP_EXTERN_CALL) {
        const ExternFn *e = &g_cf.externs[id];
        return (TsSignature){e->param_offset, e->num_params, e->ret_type.base};
    }
    const IPCore *core = &g_cf.cores[id];
    return (TsSignature){core->param_offset, core->num_params, core->ret_type.base};
}

static void emit_argument(TsParser *p, uint8_t flags, uint8_t reg, uint16_t wire,
                          int32_t size, uint16_t variadic_index) {
    uint16_t arg = emit(p, OP_ARG, flags, reg, wire, WIRE_NONE, size);
    g_cf.nodes[arg].next = variadic_index;
}

static TsValue emit_call(TsParser *p, uint8_t kind, int id, TsSignature sig, const TsValue *args) {
    uint16_t wires[TS_MAX_PARAMS];
    for (uint8_t i = 0; i < sig.count; i++) {
        wires[i] = args[i].wire;
        if (g_cf.param_types[sig.param_offset + i].base == TY_I32) {
            uint16_t integer = op(p, OP_FTOI, 0, wires[i], WIRE_NONE);
            wires[i] = op(p, OP_SXTW, 0, integer, WIRE_NONE);
        }
    }
    uint8_t gp = 0, fp = 0;
    for (uint8_t i = 0; i < sig.count; i++) {
        CType type = g_cf.param_types[sig.param_offset + i];
        bool number = type.base == TY_F64;
        emit_argument(p, value_flags(type.base), number ? fp++ : gp++, wires[i],
                      (int32_t)cf_type_size(type), UINT16_MAX);
    }
    uint8_t type = sig.result;
    bool native_bool = kind == OP_EXTERN_CALL && type == TY_BOOL;
    uint16_t wire = emit(p, kind, native_bool ? 0 : value_flags(type), sig.count, WIRE_NONE, WIRE_NONE, id);
    p->core->has_calls = true;
    if (type == TY_I32) {
        wire = op(p, OP_SXTW, 0, wire, WIRE_NONE);
        return (TsValue){TY_F64, op(p, OP_ITOF, FLAG_FLOAT, wire, WIRE_NONE)};
    }
    if (native_bool) wire = boolean_bit(p, wire);
    return (TsValue){type, wire};
}

static int find_method(const TsModule *module, TsToken method) {
    for (uint32_t i = 0; i < module->method_count; i++) {
        int id = native_methods[module->first_method + i];
        if (cf_str_eq(cf_str_cstr(g_cf.externs[id].name + module->prefix_len), method.text)) return id;
    }
    return -1;
}

static TsValue parse_call(TsParser *p, TsToken name) {
    uint8_t kind = OP_CORE_CALL;
    int id;
    if (take(p, '.')) {
        const TsModule *module = find_module(name.text);
        if (!module) cf_die(name.line, "TypeScript: unknown native module '%.*s'", CF_STR_FMT(name.text));
        name = name_token(p);
        id = find_method(module, name);
        if (id < 0) cf_die(name.line, "TypeScript: unknown native method '%.*s'", CF_STR_FMT(name.text));
        kind = OP_EXTERN_CALL;
    } else {
        id = find_function(name.text);
        if (id < 0) cf_die(name.line, "TypeScript: unknown function '%.*s'", CF_STR_FMT(name.text));
    }
    expect(p, '(', "'(' before arguments");
    TsSignature sig = call_signature(kind, id);
    TsValue args[TS_MAX_PARAMS];
    unsigned count = 0;
    if (!take(p, ')')) {
        do {
            if (count == sig.count)
                cf_die(name.line, "TypeScript: too many arguments to '%.*s'", CF_STR_FMT(name.text));
            args[count] = expression(p, 1);
            uint8_t type = g_cf.param_types[sig.param_offset + count].base;
            require_type(name.line, type == TY_I32 ? TY_F64 : type, args[count].type);
            count++;
        } while (take(p, ',') && p->lex.token.kind != ')');
        expect(p, ')', "')' after arguments");
    }
    if (count != sig.count)
        cf_die(name.line, "TypeScript: too few arguments to '%.*s'", CF_STR_FMT(name.text));
    return emit_call(p, kind, id, sig, args);
}

static TsValue operand(TsParser *p) {
    TsToken tok = p->lex.token;
    if (take(p, '(')) {
        TsValue value = expression(p, 1);
        expect(p, ')', "')'");
        return value;
    }
    if (take(p, '-') || take(p, '+') || take(p, '!')) {
        /* Unary operators bind tighter than every binary operator. */
        TsValue value = expression(p, 7);
        uint8_t type = tok.kind == '!' ? TY_BOOL : TY_F64;
        require_type(tok.line, type, value.type);
        if (tok.kind != '+') value.wire = op(p, tok.kind == '!' ? OP_LNOT : OP_FNEG,
                                            value_flags(type), value.wire, WIRE_NONE);
        return value;
    }
    if (take(p, TS_NUM)) {
        char *end;
        double number = strtod(tok.text.ptr, &end);
        if (end != tok.text.ptr + tok.text.len)
            cf_die(tok.line, "TypeScript: invalid decimal literal");
        int64_t bits;
        memcpy(&bits, &number, sizeof(bits));
        return (TsValue){TY_F64, constant(p, FLAG_FLOAT, bits)};
    }
    if (take(p, TS_TRUE) || take(p, TS_FALSE))
        return (TsValue){TY_BOOL, constant(p, FLAG_BOOL | FLAG_NONNEG, tok.kind == TS_TRUE)};
    if (tok.kind == TS_NAME) {
        TsToken name = name_token(p);
        if (p->lex.token.kind == '(' || p->lex.token.kind == '.') return parse_call(p, name);
        TsLocal *local = find_local(p, name.text);
        if (!local) cf_die(tok.line, "TypeScript: unknown variable '%.*s'", CF_STR_FMT(name.text));
        return (TsValue){local->type, read_slot(p, local->type, local->slot)};
    }
    cf_die(tok.line, "TypeScript: expected an expression");
}

static int precedence(int kind) {
    switch (kind) {
    case TS_OR: return 1;
    case TS_AND: return 2;
    case TS_EQ: case TS_NE: return 3;
    case '<': case '>': case TS_LE: case TS_GE: return 4;
    case '+': case '-': return 5;
    case '*': case '/': return 6;
    default: return 0;
    }
}

static uint16_t compare(TsParser *p, int kind, TsValue a, TsValue b) {
    if (a.type == TY_BOOL)
        return emit(p, OP_CMP, FLAG_PURE | FLAG_BOOL, kind == TS_EQ ? CC_EQ : CC_NE,
                    a.wire, b.wire, 0);

    if (kind == '<' || kind == TS_LE) {
        TsValue swap = a;
        a = b;
        b = swap;
    }
    bool equality = kind == TS_EQ || kind == TS_NE;
    uint8_t cc = (kind == '<' || kind == '>') ? CC_GT : CC_GE;
    /* GE and GT are false for NaN on both native backends. Keep the integer
     * result so a branch on false cannot invert the floating-point comparison. */
    uint16_t ordered = emit(p, OP_FCMP, FLAG_PURE | FLAG_BOOL, cc, a.wire, b.wire, 0);
    if (!equality) return boolean_bit(p, ordered);
    uint16_t reverse = emit(p, OP_FCMP, FLAG_PURE | FLAG_BOOL, CC_GE, b.wire, a.wire, 0);
    uint16_t result = op(p, OP_AND, FLAG_BOOL, ordered, reverse);
    return kind == TS_NE ? op(p, OP_LNOT, FLAG_BOOL, result, WIRE_NONE) : result;
}

static TsValue expression(TsParser *p, int min_precedence) {
    enter(p);
    TsValue lhs = operand(p);
    for (int prec; (prec = precedence(p->lex.token.kind)) >= min_precedence;) {
        TsToken tok = p->lex.token;
        advance(&p->lex);
        if (tok.kind == TS_AND || tok.kind == TS_OR) {
            require_type(tok.line, TY_BOOL, lhs.type);
            uint16_t index = slot(p, TY_BOOL);
            uint32_t end = label(p);
            write_slot(p, lhs, index);
            branch(p, tok.kind == TS_AND ? OP_BRZ : OP_BRNZ, lhs.wire, end);
            TsValue rhs = expression(p, prec + 1);
            require_type(tok.line, TY_BOOL, rhs.type);
            write_slot(p, rhs, index);
            branch(p, OP_LABEL, WIRE_NONE, end);
            lhs.wire = read_slot(p, TY_BOOL, index);
            continue;
        }

        TsValue rhs = expression(p, prec + 1);
        if (prec <= 4) {
            uint8_t type = prec == 3 && lhs.type == TY_BOOL ? TY_BOOL : TY_F64;
            require_type(tok.line, type, lhs.type);
            require_type(tok.line, type, rhs.type);
            lhs = (TsValue){TY_BOOL, compare(p, tok.kind, lhs, rhs)};
        } else {
            require_type(tok.line, TY_F64, lhs.type);
            require_type(tok.line, TY_F64, rhs.type);
            uint8_t kind = tok.kind == '+' ? OP_FADD : tok.kind == '-' ? OP_FSUB :
                           tok.kind == '*' ? OP_FMUL : OP_FDIV;
            lhs.wire = op(p, kind, FLAG_FLOAT, lhs.wire, rhs.wire);
        }
    }
    p->depth--;
    return lhs;
}

static bool statement(TsParser *p);

static void skip_to_closing(TsParser *p, int open, int close) {
    unsigned depth = 1;
    while (p->lex.token.kind) {
        if (p->lex.token.kind == open) depth++;
        if (p->lex.token.kind == close && --depth == 0) return;
        advance(&p->lex);
    }
}

static TsToken console_log_start(TsParser *p) {
    expect(p, TS_CONSOLE, "'console'");
    expect(p, '.', "'.' after console");
    TsToken method = name_token(p);
    if (!cf_str_eq(method.text, CF_STR_LIT("log")))
        cf_die(method.line, "TypeScript: console supports only log()");
    expect(p, '(', "'(' after console.log");
    TsToken literal = p->lex.token;
    expect(p, TS_STRING, "a string literal in console.log");
    return literal;
}

static void console_log_end(TsParser *p) {
    expect(p, ')', "')' after console.log argument");
    expect(p, ';', "';' after console.log");
}

static uint32_t store_string(TsToken literal) {
    /* Copy the interior and its closing quote, which leaves room for NUL. */
    uint32_t offset = cf_store_literal(literal.text.ptr + 1, literal.text.len - 1);
    char *start = g_cf.str_pool + offset, *out = start;
    const char *end = start + literal.text.len - 2;
    for (const char *s = start; s < end; s++) {
        char c = *s;
        if (c == '\\') {
            switch (c = *++s) {
            case 'n': c = '\n'; break;
            case 'r': c = '\r'; break;
            case 't': c = '\t'; break;
            case '\\': case '\'': case '"': break;
            default: cf_die(literal.line, "TypeScript: unsupported string escape \\%c", c);
            }
        }
        *out++ = c;
    }
    *out = '\0';
    g_cf.str_used = offset + (uint32_t)(out - start) + 1;
    return offset;
}

static uint16_t string_address(TsParser *p, uint32_t offset) {
    return emit(p, OP_STR_ADDR, FLAG_PURE, 0, WIRE_NONE, WIRE_NONE, (int32_t)offset);
}

static void console_log(TsParser *p) {
    TsToken literal = console_log_start(p);
    bool concatenate = take(p, '+');
    uint16_t number = WIRE_NONE;
    if (concatenate) {
        int line = p->lex.token.line;
        TsValue value = expression(p, precedence('+') + 1);
        require_type(line, TY_F64, value.type);
        number = value.wire;
    }
    console_log_end(p);

    CType arg_type = {.base = TY_I8, .ptr_depth = 1};
    CfStr name = concatenate ? CF_STR_LIT("printf") : CF_STR_LIT("puts");
    int id = register_extern(name, TY_I32, &arg_type, 1, concatenate, literal.line);
    uint16_t text = string_address(p, store_string(literal));
    uint16_t first = text;
    if (concatenate) {
        static const char format[] = "%s%.15g\n";
        first = string_address(p, cf_store_literal(format, sizeof(format)));
    }
    int32_t ptr_size = (int32_t)cf_ptr_size();
    emit_argument(p, 0, 0, first, ptr_size, UINT16_MAX);
    if (concatenate) {
        emit_argument(p, 0, 1, text, ptr_size, 0);
        emit_argument(p, FLAG_FLOAT, 0, number, (int32_t)cf_type_size((CType){.base = TY_F64}), 1);
    }
    uint16_t call = emit(p, OP_EXTERN_CALL, 0, concatenate ? 3 : 1, WIRE_NONE, WIRE_NONE, id);
    g_cf.nodes[call].next = concatenate ? 2 : 0;
    p->core->has_calls = true;
}

static void declaration(TsParser *p) {
    bool read_only = take(p, TS_CONST);
    if (!read_only) expect(p, TS_LET, "'let'");
    TsToken name = name_token(p);
    uint8_t type = take(p, ':') ? parse_type(p, false, false) : TY_VOID;
    expect(p, '=', "'=' in local declaration");
    TsValue value = expression(p, 1);
    require_type(name.line, type == TY_VOID ? value.type : type, value.type);
    if (value.type == TY_VOID) cf_die(name.line, "TypeScript: a local requires a value");
    expect(p, ';', "';' after declaration");
    add_local(p, name, value.type, read_only);
    write_slot(p, value, p->locals[p->local_count - 1].slot);
}

static bool block(TsParser *p) {
    expect(p, '{', "'{'");
    unsigned first = p->local_count;
    bool returns = false;
    while (p->lex.token.kind && p->lex.token.kind != '}') {
        if (p->lex.token.kind == TS_CONST || p->lex.token.kind == TS_LET)
            declaration(p);
        else
            returns |= statement(p);
    }
    expect(p, '}', "'}'");
    p->local_count = first;
    return returns;
}

static TsValue condition(TsParser *p) {
    int line = p->lex.token.line;
    expect(p, '(', "'(' before condition");
    TsValue value = expression(p, 1);
    require_type(line, TY_BOOL, value.type);
    expect(p, ')', "')' after condition");
    return value;
}

static bool lower_statement(TsParser *p) {
    TsToken tok = p->lex.token;
    if (tok.kind == '{') return block(p);
    if (take(p, ';')) return false;
    if (tok.kind == TS_CONSOLE) {
        console_log(p);
        return false;
    }
    if (take(p, TS_RETURN)) {
        TsValue value = {TY_VOID, WIRE_NONE};
        if (p->lex.token.kind != ';') {
            if (tok.line != p->lex.token.line)
                cf_die(tok.line, "TypeScript: a return value must start on the same line as 'return'");
            value = expression(p, 1);
        }
        require_type(tok.line, p->core->ret_type.base, value.type);
        expect(p, ';', "';' after return");
        emit(p, OP_RET, value_flags(value.type), 0,
             value.type == TY_VOID ? WIRE_NONE : value.wire, WIRE_NONE, 0);
        return true;
    }
    if (take(p, TS_IF)) {
        TsValue test = condition(p);
        uint32_t otherwise = label(p);
        branch(p, OP_BRZ, test.wire, otherwise);
        bool then_returns = statement(p);
        if (!take(p, TS_ELSE)) {
            branch(p, OP_LABEL, WIRE_NONE, otherwise);
            return false;
        }
        uint32_t end = then_returns ? otherwise : label(p);
        if (!then_returns) branch(p, OP_JMP, WIRE_NONE, end);
        branch(p, OP_LABEL, WIRE_NONE, otherwise);
        bool else_returns = statement(p);
        if (!then_returns) branch(p, OP_LABEL, WIRE_NONE, end);
        return then_returns && else_returns;
    }
    if (take(p, TS_WHILE)) {
        uint32_t head = label(p), end = label(p);
        branch(p, OP_LABEL, WIRE_NONE, head);
        TsValue test = condition(p);
        branch(p, OP_BRZ, test.wire, end);
        if (!statement(p)) branch(p, OP_JMP, WIRE_NONE, head);
        branch(p, OP_LABEL, WIRE_NONE, end);
        return false;
    }
    if (tok.kind == TS_NAME) {
        TsToken name = name_token(p);
        if (p->lex.token.kind == '(' || p->lex.token.kind == '.') {
            (void)parse_call(p, name);
        } else {
            TsLocal *local = find_local(p, name.text);
            if (!local) cf_die(name.line, "TypeScript: unknown variable '%.*s'", CF_STR_FMT(name.text));
            if (local->read_only)
                cf_die(name.line, "TypeScript: cannot assign to const '%.*s'", CF_STR_FMT(name.text));
            expect(p, '=', "'=' in assignment");
            TsValue value = expression(p, 1);
            require_type(name.line, local->type, value.type);
            write_slot(p, value, local->slot);
        }
        expect(p, ';', "';' after statement");
        return false;
    }
    cf_die(tok.line, "TypeScript: unsupported statement");
}

static bool statement(TsParser *p) {
    enter(p);
    bool returns = lower_statement(p);
    p->depth--;
    return returns;
}

static uint8_t parse_signature(TsParser *p, TsToken name, CfStr *names, CType *params,
                               uint8_t *count_out, bool allow_int32) {
    uint8_t count = 0;
    expect(p, '(', "'(' after function name");
    if (!take(p, ')')) {
        do {
            if (count >= TS_MAX_PARAMS)
                cf_die(name.line, "TypeScript: a function can have at most %d parameters", TS_MAX_PARAMS);
            TsToken param = name_token(p);
            for (uint8_t i = 0; i < count; i++)
                if (cf_str_eq(names[i], param.text))
                    cf_die(param.line, "TypeScript: duplicate parameter '%.*s'", CF_STR_FMT(param.text));
            names[count] = param.text;
            expect(p, ':', "':' before parameter type");
            params[count++] = (CType){.base = parse_type(p, false, allow_int32)};
        } while (take(p, ',') && p->lex.token.kind != ')');
        expect(p, ')', "')' after parameters");
    }
    expect(p, ':', "':' before return type");
    *count_out = count;
    return parse_type(p, true, allow_int32);
}

static void skip_body(TsParser *p) {
    expect(p, '{', "'{' at start of body");
    skip_to_closing(p, '{', '}');
    expect(p, '}', "'}' at end of body");
}

static CfStr string_text(TsParser *p, const char *what) {
    TsToken token = p->lex.token;
    expect(p, TS_STRING, what);
    return cf_str(token.text.ptr + 1, token.text.len - 2);
}

static CfStr import_path(TsParser *p, TsToken *binding) {
    expect(p, TS_IMPORT, "'import'");
    *binding = name_token(p);
    expect_word(p, "from");
    CfStr path = string_text(p, "a module path");
    expect(p, ';', "';' after import");
    return path;
}

static bool c_name(CfStr name) {
    for (size_t i = 0; i < name.len; i++) {
        char c = name.ptr[i];
        if (!(name_start(c) && c != '$') && !(i && digit(c))) return false;
    }
    return true;
}

static const char *read_spec(const char *source_path, CfStr spec, int line, char *path, size_t capacity) {
    static char buffer[65536];
    if (!((spec.len >= 2 && !memcmp(spec.ptr, "./", 2)) ||
          (spec.len >= 3 && !memcmp(spec.ptr, "../", 3))) || memchr(spec.ptr, '\\', spec.len))
        cf_die(line, "TypeScript: native module imports require a plain relative path");
    if (spec.len >= capacity) cf_die(line, "TypeScript: native module path is too long");

    const char *slash = source_path ? strrchr(source_path, '/') : NULL;
    size_t dir_len = slash ? (size_t)(slash - source_path + 1) : 0;
    if (dir_len >= capacity) cf_die(line, "TypeScript: native module path is too long");
    bool js = spec.len >= 3 && !memcmp(spec.ptr + spec.len - 3, ".js", 3);
    bool ts = spec.len >= 3 && !memcmp(spec.ptr + spec.len - 3, ".ts", 3);
    if (js) spec.len -= 3;
    int n = snprintf(path, capacity, "%.*s%.*s%s", (int)dir_len, dir_len ? source_path : "",
                     CF_STR_FMT(spec), ts ? "" : ".ts");
    if (n < 0 || (size_t)n >= capacity) cf_die(line, "TypeScript: native module path is too long");
    FILE *file = fopen(path, "rb");
    if (!file) cf_die(line, "TypeScript: cannot open native module spec '%s'", path);
    size_t length = fread(buffer, 1, sizeof(buffer), file);
    bool failed = ferror(file);
    fclose(file);
    if (failed) cf_die(line, "TypeScript: cannot read native module spec '%s'", path);
    if (length == sizeof(buffer)) cf_die(line, "TypeScript: native module spec '%s' exceeds 64 KiB", path);
    if (memchr(buffer, '\0', length)) cf_die(line, "TypeScript: NUL byte in native module spec '%s'", path);
    buffer[length] = '\0';
    return buffer;
}

static bool spec_imports(TsParser *p) {
    bool module = false, registry = false, int32 = false;
    while (take(p, TS_IMPORT)) {
        bool type_only = take_word(p, CF_STR_LIT("type"));
        expect(p, '{', "'{' in cfabric:native import");
        do {
            bool is_type = type_only || take_word(p, CF_STR_LIT("type"));
            TsToken binding = name_token(p);
            if (is_type && cf_str_eq(binding.text, CF_STR_LIT("NativeModule")) && !module) module = true;
            else if (is_type && cf_str_eq(binding.text, CF_STR_LIT("Int32")) && !int32) int32 = true;
            else if (!is_type && cf_str_eq(binding.text, CF_STR_LIT("NativeModuleRegistry")) && !registry)
                registry = true;
            else cf_die(binding.line, "TypeScript: invalid or duplicate cfabric:native import '%.*s'",
                        CF_STR_FMT(binding.text));
        } while (take(p, ',') && p->lex.token.kind != '}');
        expect(p, '}', "'}' after bindings");
        expect_word(p, "from");
        int line = p->lex.token.line;
        if (!cf_str_eq(string_text(p, "'cfabric:native'"), CF_STR_LIT("cfabric:native")))
            cf_die(line, "TypeScript: native module specs import from 'cfabric:native'");
        expect(p, ';', "';' after import");
    }
    if (!module || !registry)
        cf_die(p->lex.token.line, "TypeScript: native module specs require NativeModule and NativeModuleRegistry imports");
    return int32;
}

static CfStr spec_export(TsParser *p, TsToken interface) {
    expect(p, TS_EXPORT, "'export' before registry call");
    expect(p, TS_DEFAULT, "'default' before registry call");
    expect_word(p, "NativeModuleRegistry");
    expect(p, '.', "'.' before getEnforcing");
    expect_word(p, "getEnforcing");
    expect(p, '<', "'<' before interface name");
    TsToken binding = name_token(p);
    if (!cf_str_eq(binding.text, interface.text))
        cf_die(binding.line, "TypeScript: registry must use interface '%.*s'", CF_STR_FMT(interface.text));
    expect(p, '>', "'>' after interface name");
    expect(p, '(', "'(' before native symbol prefix");
    int line = p->lex.token.line;
    CfStr prefix = string_text(p, "a string prefix for native symbols");
    if (!c_name(prefix)) cf_die(line, "TypeScript: invalid C symbol prefix");
    take(p, ',');
    expect(p, ')', "')' after native symbol prefix");
    expect(p, ';', "';' after registry call");
    expect(p, 0, "end of native module spec");
    return prefix;
}

static void register_import(TsParser *p, const char *source_path) {
    TsToken binding;
    CfStr spec = import_path(p, &binding);
    if (find_module(binding.text) || find_function(binding.text) >= 0)
        cf_die(binding.line, "TypeScript: duplicate binding '%.*s'", CF_STR_FMT(binding.text));
    if (module_count == MAX_CORES) cf_die(binding.line, "TypeScript: too many native imports");

    char path[PATH_MAX];
    const char *source = read_spec(source_path, spec, binding.line, path, sizeof(path));
    TsLexer importer = p->lex;
    p->lex = (TsLexer){.token.line = 1, .next = source};
    g_cf.diagnostic_file = path;
    advance(&p->lex);
    bool allow_int32 = spec_imports(p);
    expect(p, TS_EXPORT, "'export' before native module interface");
    expect(p, TS_INTERFACE, "'interface' in native module spec");
    TsToken interface = name_token(p);
    expect(p, TS_EXTENDS, "'extends NativeModule'");
    expect_word(p, "NativeModule");
    TsLexer body = p->lex;
    skip_body(p);
    take(p, ';');
    CfStr prefix = spec_export(p, interface);

    TsModule module = {.binding = binding.text, .first_method = method_count, .prefix_len = prefix.len};
    p->lex = body;
    expect(p, '{', "'{' in native module interface");
    while (!take(p, '}')) {
        TsToken method = name_token(p);
        if (!c_name(method.text) || prefix.len + method.text.len >= CF_IDENT_SIZE)
            cf_die(method.line, "TypeScript: invalid C symbol for method '%.*s'", CF_STR_FMT(method.text));
        if (find_method(&module, method) >= 0)
            cf_die(method.line, "TypeScript: duplicate native method '%.*s'", CF_STR_FMT(method.text));
        CfStr names[TS_MAX_PARAMS];
        CType params[TS_MAX_PARAMS];
        uint8_t count;
        uint8_t result = parse_signature(p, method, names, params, &count, allow_int32);
        expect(p, ';', "';' after native method signature");
        if (method_count == MAX_EXTERNS) cf_die(method.line, "TypeScript: too many native methods");
        char symbol[CF_IDENT_SIZE];
        memcpy(symbol, prefix.ptr, prefix.len);
        memcpy(symbol + prefix.len, method.text.ptr, method.text.len);
        int id = register_extern(cf_str(symbol, prefix.len + method.text.len), result, params, count, false, method.line);
        native_methods[method_count++] = (uint16_t)id;
        module.method_count++;
    }
    modules[module_count++] = module;
    p->lex = importer;
    g_cf.diagnostic_file = source_path;
}

static void register_function(TsParser *p) {
    take(p, TS_EXPORT);
    expect(p, TS_FUNCTION, "a top-level function declaration");
    TsToken name = name_token(p);
    if (find_function(name.text) >= 0 || find_module(name.text))
        cf_die(name.line, "TypeScript: duplicate binding '%.*s'", CF_STR_FMT(name.text));
    if (find_extern(name.text) >= 0)
        cf_die(name.line, "TypeScript: function '%.*s' conflicts with a native symbol", CF_STR_FMT(name.text));
    if (g_cf.core_count >= MAX_CORES)
        cf_die(name.line, "TypeScript: too many functions");

    CfStr names[TS_MAX_PARAMS];
    CType params[TS_MAX_PARAMS];
    uint8_t count;
    uint8_t result = parse_signature(p, name, names, params, &count, false);
    bool is_main = cf_str_eq(name.text, CF_STR_LIT("main"));
    if (is_main && (count || result == TY_BOOL))
        cf_die(name.line, "TypeScript: main must have no parameters and return number or void");

    uint32_t id = g_cf.core_count++;
    IPCore *core = &g_cf.cores[id];
    cf_reset_core(core);
    cf_str_terminate(core->name, is_main ? CF_STR_LIT(".Lcf_ts_main") : name.text);
    core->is_static = is_main;
    core->no_fp_contract = true;
    core->ret_type = (CType){.base = result};
    core->num_params = count;
    core->param_offset = cf_reserve_param_types(count);
    if (count) memcpy(g_cf.param_types + core->param_offset, params, count * sizeof(*params));
    core->body_param_offset = cf_save_body_params(names, count);
    functions[id] = (TsFunction){.name = name.text, .body = p->lex};
    skip_body(p);
    functions[id].after_body = p->lex;
}

static void lower_function(TsParser *p, uint32_t id) {
    p->lex = functions[id].body;
    IPCore *core = p->core = &g_cf.cores[id];
    core->start_node = g_cf.node_count;
    for (uint8_t i = 0; i < core->num_params; i++) {
        CfStr name = g_cf.body_params[core->body_param_offset + i].name;
        uint8_t type = g_cf.param_types[core->param_offset + i].base;
        add_local(p, (TsToken){name, TS_NAME, p->lex.token.line}, type, false);
        if (type == TY_BOOL) {
            /* The native ABI may leave the high bits of a bool argument unspecified. */
            uint16_t incoming = emit(p, OP_FFLOP_RD, FLAG_PURE, 0, WIRE_NONE, WIRE_NONE, i);
            write_slot(p, (TsValue){TY_BOOL, boolean_bit(p, incoming)}, i);
        }
    }
    if (!statement(p)) {
        if (core->ret_type.base != TY_VOID)
            cf_die(functions[id].body.token.line, "TypeScript: '%.*s' can reach the end without returning a value",
                   CF_STR_FMT(functions[id].name));
        emit(p, OP_RET, 0, 0, WIRE_NONE, WIRE_NONE, 0);
    }
    core->end_node = g_cf.node_count;
    p->local_count = 0;
}

static void lower_entry(TsParser *p, int id, TsLexer first) {
    if (g_cf.core_count >= MAX_CORES) cf_die(0, "TypeScript: too many functions for a native entry point");
    if (find_extern(CF_STR_LIT("main")) >= 0) cf_die(0, "TypeScript: native symbol 'main' conflicts with the entry point");
    IPCore *core = p->core = &g_cf.cores[g_cf.core_count];
    cf_reset_core(core);
    strcpy(core->name, "main");
    core->no_fp_contract = true;
    core->ret_type = (CType){.base = TY_I32};
    core->start_node = g_cf.node_count;
    p->lex = first;
    uint32_t function = 0;
    while (p->lex.token.kind) {
        if (take(p, ';')) continue;
        if (p->lex.token.kind == TS_CONSOLE) console_log(p);
        else if (p->lex.token.kind == TS_IMPORT) {
            TsToken binding;
            (void)import_path(p, &binding);
        }
        else p->lex = functions[function++].after_body;
    }
    TsValue value = id >= 0 ? emit_call(p, OP_CORE_CALL, id, call_signature(OP_CORE_CALL, id), NULL) :
                   (TsValue){TY_VOID, WIRE_NONE};
    uint16_t status = value.type == TY_VOID ? constant(p, FLAG_NONNEG, 0) : op(p, OP_FTOI, 0, value.wire, WIRE_NONE);
    emit(p, OP_RET, 0, 0, status, WIRE_NONE, 0);
    core->end_node = g_cf.node_count;
    g_cf.main_core_id = (int32_t)g_cf.core_count++;
}

void ts_compile_pipeline(const char *source, const char *path) {
    int64_t start = cf_now_ns();
    cf_reset_ir();
    g_cf.str_used = 0;
    module_count = method_count = 0;
    g_cf.diagnostic_file = path;
    if ((g_cf.target_arch != ARCH_ARM64 && g_cf.target_arch != ARCH_X64) ||
        (g_cf.cli_flags & (CLI_VERILOG | CLI_BARE_METAL)))
        cf_die(0, "TypeScript: the experimental frontend requires an ARM64 or x86-64 native target");

    TsParser p = {.lex = {.token.line = 1, .next = source}};
    advance(&p.lex);
    TsLexer first = p.lex;
    bool has_top_level_log = false;
    while (p.lex.token.kind) {
        if (take(&p, ';')) continue;
        if (p.lex.token.kind == TS_CONSOLE) {
            (void)console_log_start(&p);
            if (take(&p, '+')) skip_to_closing(&p, '(', ')');
            console_log_end(&p);
            has_top_level_log = true;
        } else if (p.lex.token.kind == TS_IMPORT) {
            register_import(&p, path);
        } else {
            register_function(&p);
        }
    }
    if (!g_cf.core_count && !has_top_level_log)
        cf_die(1, "TypeScript: expected a function or console.log statement");
    int entry = find_function(CF_STR_LIT("main"));
    int64_t parsed = cf_now_ns();
    for (uint32_t id = 0; id < g_cf.core_count; id++) lower_function(&p, id);
    if (entry >= 0 || has_top_level_log) lower_entry(&p, entry, first);
    for (uint32_t id = 0; id < g_cf.core_count; id++) g_cf.cores[id].is_defined = true;
    cf_codegen(start, parsed, cf_now_ns());
    g_cf.diagnostic_file = NULL;
}
