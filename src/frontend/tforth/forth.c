#include "cfabric_ir.h"
#include "frontend.h"

#include <ctype.h>
#include <inttypes.h>
#include <limits.h>
#include <stdarg.h>
#include <stdlib.h>
#include <strings.h>

#define FORTH_MAX_INPUTS 16
#define FORTH_MAX_STACK 128
#define FORTH_MAX_NESTING 32

typedef struct {
    CfStr text;
    int line;
    CfStr quoted;
} ForthToken;

typedef struct {
    const char *cursor;
    int line;
} ForthLexer;

typedef enum {
    FORTH_VOID,
    FORTH_I32,
    FORTH_I64,
    FORTH_BOOL,
    FORTH_CSTR,
    FORTH_CADDR,
    FORTH_SLICE,
    FORTH_OWNED_SLICE,
    FORTH_OWNED_BYTES,
    FORTH_MUT_CADDR,
    FORTH_MUT_SLICE,
    FORTH_CELL_I32,
    FORTH_CELL_I64,
    FORTH_CELL_BOOL,
    FORTH_CELL_PAIR_I32,
    FORTH_CELL_PAIR_I64,
    FORTH_CELL_PAIR_BOOL
} ForthType;

typedef enum {
    FORTH_NO_DECLARATION,
    FORTH_DEFINITION,
    FORTH_EXTERNAL,
    FORTH_CONSTANT,
    FORTH_VARIABLE,
    FORTH_PAIR_VARIABLE
} ForthWordKind;

typedef struct {
    ForthToken name;
    const char *declaration_start;
    ForthLexer body, after_declaration;
    ForthType inputs[FORTH_MAX_INPUTS];
    unsigned input_count;
    ForthType result;
    ForthWordKind kind;
    int64_t literal;
} ForthWord;

typedef struct {
    ForthType type;
    unsigned id;
    unsigned owner; /* Zero for scalars and views from outside the word. */
} ForthValue;

typedef struct {
    ForthValue values[FORTH_MAX_STACK];
    unsigned count;
} ForthStack;

typedef struct {
    ForthStack stack;
    unsigned label;
    bool reached;
} ForthJoin;

typedef struct ForthDoLoop {
    struct ForthDoLoop *outer;
    ForthJoin exit;
    ForthValue index;
} ForthDoLoop;

typedef struct {
    ForthToken name;
    ForthValue value;
} ForthLocal;

typedef struct {
    ForthLexer lexer;
    const ForthWord *word;
    ForthDoLoop *do_loop;
    unsigned next_value, locals, next_label;
    unsigned next_declaration;
    ForthStack stack;
    ForthLocal bindings[FORTH_MAX_INPUTS];
    unsigned binding_count;
    bool reachable;
} ForthBody;

typedef enum {
    FORTH_DUP, FORTH_OVER, FORTH_PAIR_DUP, FORTH_PAIR_OVER, FORTH_SWAP, FORTH_ROT, FORTH_NROT, FORTH_PAIR_SWAP,
    FORTH_DROP, FORTH_PAIR_DROP,
    FORTH_ADD, FORTH_SUB, FORTH_MUL, FORTH_DIV, FORTH_MOD,
    FORTH_EQ, FORTH_NE, FORTH_LT, FORTH_LE, FORTH_GT, FORTH_GE,
    FORTH_AND, FORTH_OR, FORTH_XOR, FORTH_NOT, FORTH_TO_FLAG, FORTH_FROM_FLAG,
    FORTH_INC, FORTH_DEC, FORTH_ZERO_EQ, FORTH_ZERO_LT,
    FORTH_TRUE, FORTH_FALSE,
    FORTH_PRINT_INT, FORTH_TYPE, FORTH_CR, FORTH_EMIT, FORTH_SPACE, FORTH_NARROW, FORTH_WIDEN,
    FORTH_CHAR_GET, FORTH_CHAR_STORE, FORTH_CHAR_NEXT, FORTH_CHARS,
    FORTH_FETCH, FORTH_STORE, FORTH_PAIR_FETCH, FORTH_PAIR_STORE,
    FORTH_WRAP_ADD, FORTH_WRAP_SUB, FORTH_WRAP_MUL,
    FORTH_NEW, FORTH_BYTES_NEW, FORTH_BORROW, FORTH_BORROW_MUT, FORTH_LEN, FORTH_BYTES_LEN,
    FORTH_GET, FORTH_SET,
    FORTH_INVERT, FORTH_RECURSE, FORTH_TO,
    FORTH_USER_WORD
} ForthPrimitive;

static const char *const primitive_names[] = {
    [FORTH_DUP] = "dup", [FORTH_OVER] = "over", [FORTH_SWAP] = "swap", [FORTH_ROT] = "rot",
    [FORTH_NROT] = "-rot", [FORTH_PAIR_SWAP] = "2swap", [FORTH_DROP] = "drop",
    [FORTH_PAIR_DUP] = "2dup", [FORTH_PAIR_DROP] = "2drop", [FORTH_PAIR_OVER] = "2over",
    [FORTH_ADD] = "+", [FORTH_SUB] = "-", [FORTH_MUL] = "*", [FORTH_DIV] = "/",
    [FORTH_MOD] = "mod", [FORTH_EQ] = "=", [FORTH_NE] = "<>", [FORTH_LT] = "<",
    [FORTH_LE] = "<=", [FORTH_GT] = ">", [FORTH_GE] = ">=",
    [FORTH_AND] = "and", [FORTH_OR] = "or", [FORTH_XOR] = "xor", [FORTH_NOT] = "not",
    [FORTH_TO_FLAG] = "bool>flag", [FORTH_FROM_FLAG] = "flag>bool",
    [FORTH_INC] = "1+", [FORTH_DEC] = "1-", [FORTH_ZERO_EQ] = "0=", [FORTH_ZERO_LT] = "0<",
    [FORTH_TRUE] = "true", [FORTH_FALSE] = "false",
    [FORTH_PRINT_INT] = ".", [FORTH_TYPE] = "type", [FORTH_CR] = "cr",
    [FORTH_EMIT] = "emit", [FORTH_SPACE] = "space",
    [FORTH_CHAR_GET] = "c@", [FORTH_CHAR_STORE] = "c!", [FORTH_CHAR_NEXT] = "char+", [FORTH_CHARS] = "chars",
    [FORTH_FETCH] = "@", [FORTH_STORE] = "!", [FORTH_PAIR_FETCH] = "2@", [FORTH_PAIR_STORE] = "2!",
    [FORTH_NARROW] = "i64>i32", [FORTH_WIDEN] = "i32>i64",
    [FORTH_WRAP_ADD] = "wrap+", [FORTH_WRAP_SUB] = "wrap-", [FORTH_WRAP_MUL] = "wrap*",
    [FORTH_NEW] = "slice-new", [FORTH_BORROW] = "borrow", [FORTH_LEN] = "slice-len",
    [FORTH_BYTES_NEW] = "bytes-new", [FORTH_BORROW_MUT] = "borrow-mut", [FORTH_BYTES_LEN] = "bytes-len",
    [FORTH_GET] = "slice@", [FORTH_SET] = "slice!",
    [FORTH_INVERT] = "invert", [FORTH_RECURSE] = "recurse", [FORTH_TO] = "to",
};

static const char *const type_names[] = {
    [FORTH_VOID] = "void", [FORTH_I32] = "i32", [FORTH_I64] = "i64", [FORTH_BOOL] = "bool",
    [FORTH_CSTR] = "cstr", [FORTH_CADDR] = "c-addr",
    [FORTH_SLICE] = "slice", [FORTH_OWNED_SLICE] = "owned-slice",
    [FORTH_OWNED_BYTES] = "owned-bytes", [FORTH_MUT_CADDR] = "mut-c-addr",
    [FORTH_MUT_SLICE] = "mut-slice",
    [FORTH_CELL_I32] = "i32 cell", [FORTH_CELL_I64] = "i64 cell", [FORTH_CELL_BOOL] = "bool cell",
    [FORTH_CELL_PAIR_I32] = "i32 cell pair", [FORTH_CELL_PAIR_I64] = "i64 cell pair",
    [FORTH_CELL_PAIR_BOOL] = "bool cell pair",
};

/* Frontend calls are serialized. Keep the output buffer reachable across
 * cf_die's longjmp so a failed library compilation can reuse it. */
static char *forth_output;
static size_t forth_length, forth_capacity;
static ForthWord forth_words[MAX_CORES];
static unsigned forth_word_count;

static void emit(const char *format, ...) __attribute__((format(printf, 1, 2)));
static void emit(const char *format, ...) {
    va_list args;
    va_start(args, format);
    va_list measure;
    va_copy(measure, args);
    int length = vsnprintf(forth_output ? forth_output + forth_length : NULL,
                           forth_capacity - forth_length, format, measure);
    va_end(measure);
    if (length < 0 || (size_t)length >= SIZE_MAX - forth_length)
        cf_die(0, "tforth: generated C is too large");
    size_t needed = forth_length + (size_t)length + 1;
    if (needed > forth_capacity) {
        size_t capacity = forth_capacity ? forth_capacity : 4096;
        while (capacity < needed && capacity <= SIZE_MAX / 2) capacity *= 2;
        if (capacity < needed) capacity = needed;
        char *grown = realloc(forth_output, capacity);
        if (!grown) cf_die(0, "tforth: cannot allocate generated C");
        forth_output = grown;
        forth_capacity = capacity;
        vsnprintf(forth_output + forth_length, forth_capacity - forth_length, format, args);
    }
    va_end(args);
    forth_length += (size_t)length;
}

static void scan_string(ForthLexer *lexer) {
    lexer->cursor++;
    while (*lexer->cursor && *lexer->cursor != '"') {
        unsigned char c = (unsigned char)*lexer->cursor++;
        if (c < ' ' || c == 127)
            cf_die(lexer->line, "tforth: unescaped control character in string literal");
        if (c == '\\') {
            if (!*lexer->cursor) break;
            if (!strchr("nrt\\\"", *lexer->cursor))
                cf_die(lexer->line, "tforth: unsupported string escape");
            lexer->cursor++;
        }
    }
    if (*lexer->cursor != '"') cf_die(lexer->line, "tforth: unterminated string literal");
    lexer->cursor++;
}

static ForthToken next_token(ForthLexer *lexer) {
    for (;;) {
        while (isspace((unsigned char)*lexer->cursor)) {
            if (*lexer->cursor++ == '\n') lexer->line++;
        }
        if (*lexer->cursor != '\\') break;
        while (*lexer->cursor && *lexer->cursor != '\n') lexer->cursor++;
    }
    const char *start = lexer->cursor;
    if ((*start == 's' || *start == 'S' || *start == '.') && start[1] == '"' &&
        (!start[2] || isspace((unsigned char)start[2]))) {
        /* Remove the word separator and parse the remainder of this input line. */
        const char *content = start + 2;
        if (*content && *content != '\n' && *content != '\r') content++;
        const char *end = content + strcspn(content, "\"\r\n");
        lexer->cursor = end + (*end == '"');
        return (ForthToken){cf_str_between(start, start + 2), lexer->line, cf_str_between(content, end)};
    }
    if (*start == '"') {
        scan_string(lexer);
    } else if (*start == '\'' && start[1] >= ' ' && start[1] <= '~' && start[2] == '\'') {
        lexer->cursor += 3;
    } else if (*start && strchr("():;", *start)) {
        lexer->cursor++;
    } else {
        while (*lexer->cursor && !isspace((unsigned char)*lexer->cursor) &&
               !strchr("():;\"", *lexer->cursor))
            lexer->cursor++;
    }
    return (ForthToken){cf_str_between(start, lexer->cursor), lexer->line, {0}};
}

static bool same_name(CfStr a, CfStr b) {
    return a.len == b.len && !strncasecmp(a.ptr, b.ptr, a.len);
}

static bool is_token(ForthToken token, const char *name) {
    return same_name(token.text, cf_str_cstr(name));
}

static ForthToken expect_token(ForthLexer *lexer, const char *name) {
    ForthToken token = next_token(lexer);
    if (!is_token(token, name))
        cf_die(token.line, "tforth: expected '%s'", name);
    return token;
}

static void skip_comment(ForthLexer *lexer, int line) {
    while (*lexer->cursor && *lexer->cursor != ')') {
        if (*lexer->cursor++ == '\n') lexer->line++;
    }
    if (!*lexer->cursor) cf_die(line, "tforth: unterminated comment");
    lexer->cursor++;
}

static ForthToken next_code_token(ForthLexer *lexer) {
    ForthToken token = next_token(lexer);
    while (is_token(token, "(")) {
        skip_comment(lexer, token.line);
        token = next_token(lexer);
    }
    return token;
}

static ForthPrimitive find_primitive(ForthToken token) {
    for (unsigned i = 0; i < FORTH_USER_WORD; i++) {
        if (is_token(token, primitive_names[i])) return (ForthPrimitive)i;
    }
    return FORTH_USER_WORD;
}

static const ForthWord *find_word(ForthToken token) {
    for (unsigned i = 0; i < forth_word_count; i++) {
        CfStr name = forth_words[i].name.text;
        if (same_name(token.text, name))
            return &forth_words[i];
    }
    return NULL;
}

static bool name_is_reserved(ForthToken token) {
    static const char *const reserved[] = {
        "if", "else", "then", "begin", "while", "repeat", "until", "again", "exit",
        "do", "?do", "loop", "leave", "case", "of", "endof", "endcase",
        "constant", "variable", "2variable", "owned-bytes", "mut-c-addr", "mut-slice",
        "i32", "i64", "bool", "cstr", "slice", "abort", "calloc", "free", "printf",
        "size_t", "ptrdiff_t", "wchar_t", "max_align_t", "intptr_t", "uintptr_t",
        "int8_t", "int16_t", "int32_t", "int64_t", "intmax_t",
        "uint8_t", "uint16_t", "uint32_t", "uint64_t", "uintmax_t",
        "alignas", "alignof", "auto", "break", "char", "const", "constexpr",
        "continue", "default", "double", "enum", "extern", "float", "for", "goto",
        "inline", "int", "long", "nullptr", "register", "restrict", "return", "short",
        "signed", "sizeof", "static", "static_assert", "struct", "switch", "thread_local",
        "typedef", "typeof", "typeof_unqual", "union", "unsigned", "void", "volatile",
    };
    if (find_primitive(token) != FORTH_USER_WORD) return true;
    for (size_t i = 0; i < sizeof(reserved) / sizeof(*reserved); i++) {
        if (is_token(token, reserved[i])) return true;
    }
    return false;
}

static void check_identifier(ForthToken token, const char *kind) {
    const char *name = token.text.ptr;
    if (!token.text.len || token.text.len >= CF_IDENT_SIZE || *name < 'a' || *name > 'z')
        cf_die(token.line, "tforth: expected a lowercase C identifier for the %s name", kind);
    for (size_t i = 1; i < token.text.len; i++) {
        char c = name[i];
        if ((c < 'a' || c > 'z') && (c < '0' || c > '9') && c != '_')
            cf_die(token.line, "tforth: expected a lowercase C identifier for the %s name", kind);
    }
    if (name_is_reserved(token))
        cf_die(token.line, "tforth: reserved %s name '%.*s'", kind, CF_STR_FMT(token.text));
}

static void check_name(ForthToken token) {
    check_identifier(token, "word");
    if (find_word(token))
        cf_die(token.line, "tforth: duplicate word '%.*s'", CF_STR_FMT(token.text));
}

static bool is_slice(ForthType type) {
    return type == FORTH_SLICE || type == FORTH_OWNED_SLICE || type == FORTH_MUT_SLICE;
}

static bool is_owner(ForthType type) {
    return type == FORTH_OWNED_SLICE || type == FORTH_OWNED_BYTES;
}

static bool is_byte_view(ForthType type) {
    return type == FORTH_CADDR || type == FORTH_MUT_CADDR;
}

static bool is_exclusive_view(ForthType type) {
    return type == FORTH_MUT_CADDR || type == FORTH_MUT_SLICE;
}

static bool has_extent(ForthType type) {
    return is_byte_view(type) || is_slice(type) || type == FORTH_OWNED_BYTES;
}

static ForthType parse_type(ForthToken token) {
    for (unsigned i = FORTH_I32; i <= FORTH_OWNED_BYTES; i++) {
        if (is_token(token, type_names[i])) return (ForthType)i;
    }
    cf_die(token.line, "tforth: expected a scalar, cstr, c-addr, slice, owned-slice or owned-bytes in the stack effect");
}

static bool integer_literal(ForthToken token, int64_t *result);

static ForthWordKind declaration_kind(ForthToken token, ForthLexer *lexer) {
    if (is_token(token, ":")) return FORTH_DEFINITION;
    if (is_token(token, "extern")) return FORTH_EXTERNAL;
    if (is_token(token, "variable")) return FORTH_VARIABLE;
    if (is_token(token, "2variable")) return FORTH_PAIR_VARIABLE;
    if (is_token(token, "constant"))
        cf_die(token.line, "tforth: CONSTANT requires a preceding scalar literal");
    ForthLexer next = *lexer;
    if (!is_token(next_code_token(&next), "constant")) return FORTH_NO_DECLARATION;
    *lexer = next;
    return FORTH_CONSTANT;
}

static void read_storage(ForthWord *word, ForthToken token, ForthLexer *lexer) {
    if (is_token(word->name, "main"))
        cf_die(word->name.line, "tforth: main requires a word definition");
    if (word->kind == FORTH_CONSTANT) {
        if (is_token(token, "true") || is_token(token, "false")) {
            word->result = FORTH_BOOL;
            word->literal = is_token(token, "true");
        } else {
            word->result = FORTH_I64;
            if (!integer_literal(token, &word->literal))
                cf_die(token.line, "tforth: CONSTANT requires a preceding scalar literal");
        }
    } else {
        word->result = FORTH_I64;
        ForthLexer next = *lexer;
        ForthToken type = next_code_token(&next);
        for (ForthType scalar = FORTH_I32; scalar <= FORTH_BOOL; scalar++) {
            if (is_token(type, type_names[scalar])) {
                word->result = scalar;
                *lexer = next;
                break;
            }
        }
    }
}

static bool read_words(const char *source) {
    ForthLexer lexer = {source, 1};
    bool has_definition = false;
    int script_line = 0;
    for (ForthToken token = next_code_token(&lexer); token.text.len; token = next_code_token(&lexer)) {
        ForthWordKind kind = declaration_kind(token, &lexer);
        if (kind == FORTH_NO_DECLARATION) {
            if (!script_line) script_line = token.line;
            continue;
        }
        if (forth_word_count == MAX_CORES) cf_die(token.line, "tforth: too many words");
        ForthToken name = next_token(&lexer);
        check_name(name);
        ForthWord *word = &forth_words[forth_word_count++];
        *word = (ForthWord){.name = name, .kind = kind, .declaration_start = token.text.ptr};
        if (kind == FORTH_CONSTANT || kind == FORTH_VARIABLE || kind == FORTH_PAIR_VARIABLE) {
            read_storage(word, token, &lexer);
            word->after_declaration = lexer;
            has_definition = true;
            continue;
        }
        bool is_extern = kind == FORTH_EXTERNAL;
        expect_token(&lexer, "(");
        token = next_token(&lexer);
        while (!is_token(token, "--")) {
            if (word->input_count == FORTH_MAX_INPUTS)
                cf_die(token.line, "tforth: too many inputs in the stack effect");
            ForthType type = parse_type(token);
            if (is_extern && is_slice(type))
                cf_die(token.line, "tforth: extern declarations cannot take slice arguments");
            if (is_extern && is_owner(type))
                cf_die(token.line, "tforth: extern declarations cannot take owned-bytes arguments");
            word->inputs[word->input_count++] = type;
            token = next_token(&lexer);
        }
        token = next_token(&lexer);
        if (!is_token(token, ")")) {
            word->result = parse_type(token);
            if (word->result == FORTH_SLICE)
                cf_die(token.line, "tforth: a borrowed slice cannot be returned");
            if (has_extent(word->result) || word->result == FORTH_CSTR)
                cf_die(token.line, "tforth: word results must be i32, i64 or bool");
            expect_token(&lexer, ")");
        }
        if (is_token(name, "main") && (is_extern || word->input_count || word->result != FORTH_I64))
            cf_die(name.line, "tforth: main requires a definition with stack effect ( -- i64 )");

        if (is_extern) {
            expect_token(&lexer, ";");
        } else {
            has_definition = true;
            word->body = lexer;
            do {
                token = next_code_token(&lexer);
                if (!token.text.len || is_token(token, ":") || is_token(token, "extern"))
                    cf_die(token.line, "tforth: expected ';' after '%.*s'", CF_STR_FMT(name.text));
            } while (!is_token(token, ";"));
        }
        word->after_declaration = lexer;
    }
    if (script_line) {
        if (find_word((ForthToken){.text = CF_STR_LIT("main")}))
            cf_die(script_line, "tforth: top-level code cannot be combined with an explicit main");
    } else if (!has_definition) {
        cf_die(1, "tforth: expected a word definition or top-level code");
    }
    return script_line != 0;
}

static const char *value_ctype(ForthType type) {
    static const char *const types[] = {
        [FORTH_VOID] = "void", [FORTH_I32] = "int", [FORTH_I64] = "long long",
        [FORTH_BOOL] = "_Bool", [FORTH_CSTR] = "const char *",
        [FORTH_CADDR] = "const char *", [FORTH_SLICE] = "const long long *",
        [FORTH_OWNED_SLICE] = "long long *",
        [FORTH_OWNED_BYTES] = "unsigned char *", [FORTH_MUT_CADDR] = "unsigned char *",
        [FORTH_MUT_SLICE] = "long long *",
        [FORTH_CELL_I32] = "int *", [FORTH_CELL_I64] = "long long *", [FORTH_CELL_BOOL] = "_Bool *",
        [FORTH_CELL_PAIR_I32] = "int *", [FORTH_CELL_PAIR_I64] = "long long *",
        [FORTH_CELL_PAIR_BOOL] = "_Bool *",
    };
    return types[type];
}

static void signature(const ForthWord *word) {
    emit("%s %.*s(", is_token(word->name, "main") ? "int" : value_ctype(word->result),
         CF_STR_FMT(word->name.text));
    if (!word->input_count) emit("void");
    for (unsigned i = 0; i < word->input_count; i++) {
        if (i) emit(", ");
        if (has_extent(word->inputs[i]))
            emit("%s __tf_p%u, long long __tf_n%u", value_ctype(word->inputs[i]), i, i);
        else
            emit("%s __tf_v%u", value_ctype(word->inputs[i]), i);
    }
    emit(")");
}

static void push(ForthStack *stack, ForthValue value, ForthToken token) {
    if (stack->count == FORTH_MAX_STACK) cf_die(token.line, "tforth: stack depth exceeded");
    stack->values[stack->count++] = value;
}

static ForthValue peek(const ForthStack *stack, unsigned depth, ForthToken token) {
    if (stack->count <= depth)
        cf_die(token.line, "tforth: stack underflow at '%.*s'", CF_STR_FMT(token.text));
    return stack->values[stack->count - 1 - depth];
}

static ForthValue pop(ForthStack *stack, ForthToken token) {
    ForthValue value = peek(stack, 0, token);
    stack->count--;
    return value;
}

static ForthValue expect_type(ForthValue value, ForthType type, ForthToken token) {
    if (value.type != type)
        cf_die(token.line, "tforth: '%.*s' expects %s, got %s",
               CF_STR_FMT(token.text), type_names[type], type_names[value.type]);
    return value;
}

static ForthValue pop_type(ForthStack *stack, ForthType type, ForthToken token) {
    return expect_type(pop(stack, token), type, token);
}

static ForthValue new_value(ForthBody *body, ForthType type, ForthToken token) {
    body->locals += has_extent(type) ? 2 : 1;
    if (body->locals > MAX_LOCALS) cf_die(token.line, "tforth: too many locals in word");
    ForthValue value = {type, body->next_value++, 0};
    if (is_owner(type)) value.owner = value.id + 1;
    return value;
}

static void declare_value(ForthValue value) {
    if (has_extent(value.type)) {
        emit("%s __tf_p%u;\nlong long __tf_n%u;\n", value_ctype(value.type), value.id, value.id);
    } else {
        emit("%s __tf_v%u;\n", value_ctype(value.type), value.id);
    }
}

static ForthValue copy_value(ForthBody *body, ForthValue source, ForthToken token) {
    ForthValue dest = new_value(body, source.type, token);
    dest.owner = source.owner;
    return dest;
}

static void assign(ForthValue dest, ForthValue source) {
    if (has_extent(dest.type))
        emit("__tf_p%u = __tf_p%u;\n__tf_n%u = __tf_n%u;\n", dest.id, source.id, dest.id, source.id);
    else
        emit("__tf_v%u = __tf_v%u;\n", dest.id, source.id);
}

static const ForthLocal *find_local(const ForthBody *body, ForthToken token) {
    for (unsigned i = 0; i < body->binding_count; i++)
        if (same_name(body->bindings[i].name.text, token.text)) return &body->bindings[i];
    return NULL;
}

static void bind_locals(ForthBody *body) {
    ForthLexer lexer = body->lexer;
    if (!is_token(next_code_token(&lexer), "locals|")) return;
    for (ForthToken name = next_token(&lexer); !is_token(name, "|"); name = next_token(&lexer)) {
        check_identifier(name, "local");
        if (find_local(body, name))
            cf_die(name.line, "tforth: duplicate local '%.*s'", CF_STR_FMT(name.text));
        ForthValue value = pop(&body->stack, name);
        if (is_slice(value.type))
            cf_die(name.line, "tforth: locals cannot hold slice values");
        if (is_owner(value.type))
            cf_die(name.line, "tforth: locals cannot hold owned-bytes");
        body->bindings[body->binding_count++] = (ForthLocal){name, value};
    }
    body->lexer = lexer;
}

static bool local_is_mutable(ForthValue value) {
    return value.type == FORTH_I64 || value.type == FORTH_I32 || value.type == FORTH_BOOL;
}

static void check_owner_access(const ForthStack *stack, ForthValue owner, ForthToken token, bool exclusive) {
    for (unsigned i = 0; i < stack->count; i++) {
        ForthValue value = stack->values[i];
        if (value.owner == owner.owner && !is_owner(value.type) &&
            (exclusive || is_exclusive_view(value.type)))
            cf_die(token.line, "tforth: cannot '%.*s' an %s with a live borrow",
                   CF_STR_FMT(token.text), type_names[owner.type]);
    }
}

static void duplicate(ForthStack *stack, unsigned depth, ForthToken token) {
    ForthValue value = peek(stack, depth, token);
    if (is_owner(value.type) || is_exclusive_view(value.type))
        cf_die(token.line, "tforth: cannot copy %s%s with '%.*s'",
               is_owner(value.type) ? "an " : "a ", type_names[value.type], CF_STR_FMT(token.text));
    push(stack, value, token);
}

static void require_hosted(ForthToken token) {
    if ((g_cf.cli_flags & (CLI_BARE_METAL | CLI_VERILOG)) ||
        (g_cf.target_arch != ARCH_ARM64 && g_cf.target_arch != ARCH_X64 && g_cf.target_arch != ARCH_RV64))
        cf_die(token.line, "tforth: '%.*s' requires a hosted native target", CF_STR_FMT(token.text));
}

static void discard(ForthStack *stack, ForthToken token) {
    ForthValue value = pop(stack, token);
    if (is_owner(value.type)) {
        require_hosted(token);
        check_owner_access(stack, value, token, true);
        emit("free(__tf_p%u);\n", value.id);
    }
}

static void require_checked_arithmetic(ForthToken token) {
    if (!cf_target_checks_overflow())
        cf_die(token.line, "tforth: '%.*s' requires a target with integer traps", CF_STR_FMT(token.text));
}

static void emit_call(ForthBody *body, const ForthWord *word, ForthToken token) {
    if (is_token(word->name, "main"))
        cf_die(token.line, "tforth: main is an entry word and cannot be called");
    if (word->kind == FORTH_EXTERNAL) require_hosted(token);
    ForthValue args[FORTH_MAX_INPUTS];
    for (unsigned i = 0; i < word->input_count; i++) {
        ForthValue value = peek(&body->stack, word->input_count - 1 - i, token);
        args[i] = expect_type(value, word->inputs[i], token);
        if (is_owner(value.type)) check_owner_access(&body->stack, value, token, true);
    }
    body->stack.count -= word->input_count;
    if (word->result != FORTH_VOID) {
        ForthValue result = new_value(body, word->result, token);
        push(&body->stack, result, token);
        emit("%s __tf_v%u = ", value_ctype(result.type), result.id);
    }
    emit("%.*s(", CF_STR_FMT(word->name.text));
    for (unsigned i = 0; i < word->input_count; i++) {
        if (i) emit(", ");
        if (has_extent(args[i].type)) emit("__tf_p%u, __tf_n%u", args[i].id, args[i].id);
        else emit("__tf_v%u", args[i].id);
    }
    emit(");\n");
}

static unsigned literal_digit(unsigned char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return 16;
}

static bool integer_literal(ForthToken token, int64_t *result) {
    const char *p = token.text.ptr;
    const char *end = p + token.text.len;
    if (token.text.len == 3 && p[0] == '\'' && p[2] == '\'' && p[1] >= ' ' && p[1] <= '~') {
        *result = (unsigned char)p[1];
        return true;
    }
    unsigned radix = 10;
    if (*p == '#' || *p == '$' || *p == '%') {
        radix = *p == '$' ? 16 : *p == '%' ? 2 : 10;
        p++;
    }
    bool negative = *p == '-';
    if (negative || *p == '+') p++;
    if (p == end) return false;
    uint64_t value = 0;
    uint64_t max = (uint64_t)INT64_MAX + negative;
    for (const char *digit = p; digit < end; digit++) {
        if (literal_digit((unsigned char)*digit) >= radix) return false;
    }
    for (; p < end; p++) {
        unsigned digit = literal_digit((unsigned char)*p);
        if (value > (max - digit) / radix)
            cf_die(token.line, "tforth: i64 literal out of range");
        value = value * radix + digit;
    }
    *result = value > INT64_MAX ? INT64_MIN : negative ? -(int64_t)value : (int64_t)value;
    return true;
}

static void emit_literal(ForthBody *body, ForthToken token, ForthType type, int64_t literal) {
    ForthValue value = new_value(body, type, token);
    emit("%s __tf_v%u = ", value_ctype(type), value.id);
    if (literal == INT64_MIN) emit("(-9223372036854775807LL - 1LL);\n");
    else emit("%" PRId64 "LL;\n", literal);
    push(&body->stack, value, token);
}

static void emit_word_use(ForthBody *body, const ForthWord *word, ForthToken token) {
    if (word->kind == FORTH_CONSTANT) {
        emit_literal(body, token, word->result, word->literal);
    } else if (word->kind == FORTH_VARIABLE || word->kind == FORTH_PAIR_VARIABLE) {
        bool pair = word->kind == FORTH_PAIR_VARIABLE;
        ForthType first = pair ? FORTH_CELL_PAIR_I32 : FORTH_CELL_I32;
        ForthType type = first + (word->result - FORTH_I32);
        ForthValue address = new_value(body, type, token);
        emit("%s __tf_v%u = &__tf_storage%u%s;\n", value_ctype(type), address.id,
             (unsigned)(word - forth_words), pair ? "[0]" : "");
        push(&body->stack, address, token);
    } else {
        emit_call(body, word, token);
    }
}

static void emit_cell_access(ForthBody *body, ForthToken token, ForthPrimitive primitive) {
    ForthValue address = pop(&body->stack, token);
    if (address.type < FORTH_CELL_I32 || address.type > FORTH_CELL_PAIR_BOOL)
        cf_die(token.line, "tforth: '%.*s' expects a variable cell, got %s",
               CF_STR_FMT(token.text), type_names[address.type]);
    bool pair = address.type >= FORTH_CELL_PAIR_I32;
    unsigned count = primitive == FORTH_PAIR_FETCH || primitive == FORTH_PAIR_STORE ? 2 : 1;
    if (count == 2 && !pair)
        cf_die(token.line, "tforth: '%.*s' requires a two-cell variable", CF_STR_FMT(token.text));
    ForthType first = pair ? FORTH_CELL_PAIR_I32 : FORTH_CELL_I32;
    ForthType type = FORTH_I32 + (address.type - first);
    for (unsigned i = 0; i < count; i++) {
        if (primitive == FORTH_STORE || primitive == FORTH_PAIR_STORE) {
            ForthValue value = pop_type(&body->stack, type, token);
            emit("__tf_v%u[%u] = __tf_v%u;\n", address.id, i, value.id);
        } else {
            ForthValue value = new_value(body, type, token);
            emit("%s __tf_v%u = __tf_v%u[%u];\n", value_ctype(type), value.id, address.id, count - i - 1);
            push(&body->stack, value, token);
        }
    }
}

static void emit_conversion(ForthBody *body, ForthToken token, bool narrow) {
    ForthValue input = pop_type(&body->stack, narrow ? FORTH_I64 : FORTH_I32, token);
    ForthValue result = new_value(body, narrow ? FORTH_I32 : FORTH_I64, token);
    if (narrow) require_checked_arithmetic(token);
    const char *type = value_ctype(result.type);
    emit("%s __tf_v%u = (%s)__tf_v%u;\n", type, result.id, type, input.id);
    push(&body->stack, result, token);
}

static void emit_operator(ForthBody *body, ForthToken token, ForthPrimitive primitive) {
    static const char *const operators[] = {
        [FORTH_ADD] = "+", [FORTH_SUB] = "-", [FORTH_MUL] = "*", [FORTH_DIV] = "/",
        [FORTH_MOD] = "%", [FORTH_EQ] = "==", [FORTH_NE] = "!=", [FORTH_LT] = "<",
        [FORTH_LE] = "<=", [FORTH_GT] = ">", [FORTH_GE] = ">=",
    };
    ForthValue right = pop_type(&body->stack, FORTH_I64, token);
    ForthValue left = pop_type(&body->stack, FORTH_I64, token);
    ForthValue result = new_value(body, primitive >= FORTH_EQ ? FORTH_BOOL : FORTH_I64, token);
    if (primitive <= FORTH_MOD) require_checked_arithmetic(token);
    emit("%s __tf_v%u = __tf_v%u %s __tf_v%u;\n",
         value_ctype(result.type), result.id, left.id, operators[primitive], right.id);
    push(&body->stack, result, token);
}

static void emit_logic(ForthBody *body, ForthToken token, ForthPrimitive primitive) {
    ForthValue right = pop(&body->stack, token);
    if (right.type != FORTH_BOOL && right.type != FORTH_I64)
        cf_die(token.line, "tforth: '%.*s' expects bool or i64, got %s",
               CF_STR_FMT(token.text), type_names[right.type]);
    ForthValue left = pop_type(&body->stack, right.type, token);
    ForthValue result = new_value(body, right.type, token);
    const char *op = right.type == FORTH_BOOL
        ? (const char *const[]){"&&", "||", "!="}[primitive - FORTH_AND]
        : (const char *const[]){"&", "|", "^"}[primitive - FORTH_AND];
    emit("%s __tf_v%u = __tf_v%u %s __tf_v%u;\n",
         value_ctype(result.type), result.id, left.id, op, right.id);
    push(&body->stack, result, token);
}

static void emit_flag_conversion(ForthBody *body, ForthToken token, bool to_flag) {
    ForthValue input = pop_type(&body->stack, to_flag ? FORTH_BOOL : FORTH_I64, token);
    ForthValue result = new_value(body, to_flag ? FORTH_I64 : FORTH_BOOL, token);
    emit("%s __tf_v%u = __tf_v%u %s;\n", value_ctype(result.type), result.id, input.id,
         to_flag ? "? -1LL : 0LL" : "!= 0LL");
    push(&body->stack, result, token);
}

static void emit_integer_unary(ForthBody *body, ForthToken token, ForthPrimitive primitive) {
    static const char *const operations[] = {"+ 1LL", "- 1LL", "== 0LL", "< 0LL"};
    ForthValue input = pop_type(&body->stack, FORTH_I64, token);
    bool arithmetic = primitive == FORTH_INC || primitive == FORTH_DEC;
    if (arithmetic) require_checked_arithmetic(token);
    ForthValue result = new_value(body, arithmetic ? FORTH_I64 : FORTH_BOOL, token);
    emit("%s __tf_v%u = __tf_v%u %s;\n", value_ctype(result.type), result.id, input.id,
         operations[primitive - FORTH_INC]);
    push(&body->stack, result, token);
}

static void emit_wrapping_operator(ForthBody *body, ForthToken token, ForthPrimitive primitive) {
    ForthValue right = pop_type(&body->stack, FORTH_I64, token);
    ForthValue left = pop_type(&body->stack, FORTH_I64, token);
    ForthValue bits = new_value(body, FORTH_I64, token);
    ForthValue result = new_value(body, FORTH_I64, token);
    char op = "+-*"[primitive - FORTH_WRAP_ADD];
    emit("unsigned long long __tf_v%u = (unsigned long long)__tf_v%u %c (unsigned long long)__tf_v%u;\n",
         bits.id, left.id, op, right.id);
    /* Convert the low 63 bits in range, then apply the sign bit with signed
     * operations whose intermediate results fit. */
    emit("long long __tf_v%u = (long long)(__tf_v%u & 9223372036854775807ULL);\n", result.id, bits.id);
    emit("if (__tf_v%u > 9223372036854775807ULL) __tf_v%u = __tf_v%u - 9223372036854775807LL - 1LL;\n",
         bits.id, result.id, result.id);
    push(&body->stack, result, token);
}

static ForthValue pop_slice(ForthBody *body, ForthToken token) {
    ForthValue value = pop(&body->stack, token);
    if (!is_slice(value.type))
        cf_die(token.line, "tforth: '%.*s' expects a slice, got %s",
               CF_STR_FMT(token.text), type_names[value.type]);
    return value;
}

static void check_bounds(ForthValue slice, ForthValue index) {
    emit("if (!__tf_p%u || __tf_v%u < 0 || __tf_v%u >= __tf_n%u) abort();\n",
         slice.id, index.id, index.id, slice.id);
}

static void emit_slice_length_guard(unsigned id) {
    /* Both the byte extent and any element-to-byte offset must fit in ptrdiff_t
     * on the supported 64-bit hosted targets. */
    emit("if (__tf_n%u < 0 || (unsigned long long)__tf_n%u > 9223372036854775807ULL / sizeof(long long))"
         " abort();\n", id, id);
}

static void emit_buffer_op(ForthBody *body, ForthToken token, ForthPrimitive primitive) {
    require_hosted(token);
    ForthStack *stack = &body->stack;
    switch (primitive) {
    case FORTH_NEW:
    case FORTH_BYTES_NEW: {
        ForthValue count = pop_type(stack, FORTH_I64, token);
        bool bytes = primitive == FORTH_BYTES_NEW;
        ForthValue owner = new_value(body, bytes ? FORTH_OWNED_BYTES : FORTH_OWNED_SLICE, token);
        emit("long long __tf_n%u = __tf_v%u;\n", owner.id, count.id);
        if (bytes) emit("if (__tf_n%u < 0) abort();\n", owner.id);
        else emit_slice_length_guard(owner.id);
        emit("%s __tf_p%u = __tf_n%u ? calloc((size_t)__tf_n%u, %s) : 0;\n",
             value_ctype(owner.type), owner.id, owner.id, owner.id, bytes ? "1" : "sizeof(long long)");
        emit("if (__tf_n%u && !__tf_p%u) abort();\n", owner.id, owner.id);
        push(stack, owner, token);
        break;
    }
    case FORTH_BORROW:
    case FORTH_BORROW_MUT: {
        ForthValue owner = pop(stack, token);
        if (!is_owner(owner.type))
            cf_die(token.line, "tforth: '%.*s' expects an owned buffer, got %s",
                   CF_STR_FMT(token.text), type_names[owner.type]);
        bool exclusive = primitive == FORTH_BORROW_MUT;
        check_owner_access(stack, owner, token, exclusive);
        ForthType type = owner.type == FORTH_OWNED_BYTES
            ? (exclusive ? FORTH_MUT_CADDR : FORTH_CADDR)
            : (exclusive ? FORTH_MUT_SLICE : FORTH_SLICE);
        ForthValue view = new_value(body, type, token);
        view.owner = owner.owner;
        emit("%s __tf_p%u = (%s)__tf_p%u;\nlong long __tf_n%u = __tf_n%u;\n",
             value_ctype(type), view.id, value_ctype(type), owner.id, view.id, owner.id);
        push(stack, owner, token);
        push(stack, view, token);
        break;
    }
    case FORTH_LEN:
    case FORTH_BYTES_LEN: {
        ForthValue slice = primitive == FORTH_LEN ? pop_slice(body, token) : pop(stack, token);
        if (primitive == FORTH_BYTES_LEN && !is_byte_view(slice.type) && slice.type != FORTH_OWNED_BYTES)
            cf_die(token.line, "tforth: 'bytes-len' expects a byte buffer or view, got %s",
                   type_names[slice.type]);
        ForthValue result = new_value(body, FORTH_I64, token);
        emit("long long __tf_v%u = __tf_n%u;\n", result.id, slice.id);
        push(stack, slice, token);
        push(stack, result, token);
        break;
    }
    case FORTH_GET: {
        ForthValue index = pop_type(stack, FORTH_I64, token);
        ForthValue slice = pop_slice(body, token);
        if (is_owner(slice.type)) check_owner_access(stack, slice, token, false);
        ForthValue result = new_value(body, FORTH_I64, token);
        check_bounds(slice, index);
        emit("long long __tf_v%u = __tf_p%u[__tf_v%u];\n", result.id, slice.id, index.id);
        push(stack, slice, token);
        push(stack, result, token);
        break;
    }
    case FORTH_SET: {
        ForthValue value = pop_type(stack, FORTH_I64, token);
        ForthValue index = pop_type(stack, FORTH_I64, token);
        ForthValue slice = pop_slice(body, token);
        if (slice.type == FORTH_SLICE)
            cf_die(token.line, "tforth: 'slice!' requires an owned-slice or mut-slice");
        if (is_owner(slice.type)) check_owner_access(stack, slice, token, true);
        check_bounds(slice, index);
        emit("__tf_p%u[__tf_v%u] = __tf_v%u;\n", slice.id, index.id, value.id);
        push(stack, slice, token);
        break;
    }
    default:
        cf_die(token.line, "tforth: invalid buffer operation");
    }
}

static void reorder_stack(ForthStack *stack, ForthToken token, const unsigned *order, unsigned count) {
    ForthValue values[4];
    for (unsigned i = 0; i < count; i++) values[i] = peek(stack, count - 1 - i, token);
    for (unsigned i = 0; i < count; i++) stack->values[stack->count - count + i] = values[order[i]];
}

static void emit_bytes(ForthBody *body, ForthToken token, ForthValue address, ForthValue count) {
    ForthValue index = new_value(body, FORTH_I64, token);
    emit("for (long long __tf_v%u = 0; __tf_v%u < __tf_v%u; ++__tf_v%u)\n"
         "printf(\"%%c\", (int)(unsigned char)__tf_p%u[__tf_v%u]);\n",
         index.id, index.id, count.id, index.id, address.id, index.id);
}

static void emit_type(ForthBody *body, ForthToken token) {
    require_hosted(token);
    ForthStack *stack = &body->stack;
    ForthValue count = pop(stack, token);
    if (count.type == FORTH_CSTR) {
        emit("printf(\"%%s\", __tf_v%u);\n", count.id);
        return;
    }
    expect_type(count, FORTH_I64, token);
    ForthValue address = pop_type(stack, FORTH_CADDR, token);
    emit("if (__tf_v%u < 0 || __tf_v%u > __tf_n%u) abort();\n",
         count.id, count.id, address.id);
    emit_bytes(body, token, address, count);
}

static void emit_address_add(ForthBody *body, ForthToken token, bool address_on_top) {
    require_hosted(token);
    ForthValue right = pop(&body->stack, token);
    ForthValue left = pop(&body->stack, token);
    ForthValue address = address_on_top ? right : left;
    ForthValue offset = expect_type(address_on_top ? left : right, FORTH_I64, token);
    ForthValue result = copy_value(body, address, token);
    emit("if (__tf_v%u < 0 || __tf_v%u > __tf_n%u) abort();\n",
         offset.id, offset.id, address.id);
    emit("%s __tf_p%u = __tf_v%u ? __tf_p%u + __tf_v%u : __tf_p%u;\n"
         "long long __tf_n%u = __tf_n%u - __tf_v%u;\n",
         value_ctype(result.type), result.id, offset.id, address.id, offset.id, address.id,
         result.id, address.id, offset.id);
    push(&body->stack, result, token);
}

static void emit_char_access(ForthBody *body, ForthToken token, ForthPrimitive primitive) {
    require_hosted(token);
    ForthValue address = pop(&body->stack, token);
    if (!is_byte_view(address.type)) (void)expect_type(address, FORTH_CADDR, token);
    emit("if (!__tf_n%u) abort();\n", address.id);
    ForthValue result = primitive == FORTH_CHAR_GET
        ? new_value(body, FORTH_I64, token) : copy_value(body, address, token);
    if (primitive == FORTH_CHAR_GET) {
        emit("long long __tf_v%u = (unsigned char)__tf_p%u[0];\n", result.id, address.id);
    } else {
        emit("%s __tf_p%u = __tf_p%u + 1;\nlong long __tf_n%u = __tf_n%u - 1;\n",
             value_ctype(result.type), result.id, address.id, result.id, address.id);
    }
    push(&body->stack, result, token);
}

static void emit_char_store(ForthBody *body, ForthToken token) {
    require_hosted(token);
    ForthValue address = pop_type(&body->stack, FORTH_MUT_CADDR, token);
    ForthValue value = pop_type(&body->stack, FORTH_I64, token);
    emit("if (!__tf_n%u || (unsigned long long)__tf_v%u > 255ULL) abort();\n", address.id, value.id);
    emit("__tf_p%u[0] = (unsigned char)__tf_v%u;\n", address.id, value.id);
}

static void emit_quoted(ForthBody *body, ForthToken token) {
    bool print = *token.text.ptr == '.';
    if (print) require_hosted(token);
    ForthValue address = new_value(body, FORTH_CADDR, token);
    ForthValue count = new_value(body, FORTH_I64, token);
    emit("const char *__tf_p%u = \"", address.id);
    for (size_t i = 0; i < token.quoted.len; i++) {
        unsigned char c = (unsigned char)token.quoted.ptr[i];
        if (c >= ' ' && c < 127 && c != '\\' && c != '?' && c != '"') emit("%c", c);
        else emit("\\%03o", (unsigned)c);
    }
    emit("\";\nlong long __tf_n%u = %zuLL;\nlong long __tf_v%u = __tf_n%u;\n",
         address.id, token.quoted.len, count.id, address.id);
    if (print) {
        emit_bytes(body, token, address, count);
    } else {
        push(&body->stack, address, token);
        push(&body->stack, count, token);
    }
}

static ForthDoLoop *enclosing_do(ForthBody *body, ForthToken token) {
    if (!body->do_loop)
        cf_die(token.line, "tforth: '%.*s' requires an enclosing DO or ?DO", CF_STR_FMT(token.text));
    return body->do_loop;
}

static void emit_loop_index(ForthBody *body, ForthToken token) {
    ForthValue source = enclosing_do(body, token)->index;
    ForthValue index = copy_value(body, source, token);
    declare_value(index);
    assign(index, source);
    push(&body->stack, index, token);
}

static void emit_atom(ForthBody *body, ForthToken token) {
    ForthStack *stack = &body->stack;
    if (token.quoted.ptr) {
        emit_quoted(body, token);
        return;
    }
    if (*token.text.ptr == '"') {
        ForthValue value = new_value(body, FORTH_CSTR, token);
        emit("const char *__tf_v%u = %.*s;\n", value.id, CF_STR_FMT(token.text));
        push(stack, value, token);
        return;
    }
    const ForthLocal *local = find_local(body, token);
    if (local) {
        ForthValue value = local->value;
        if (local_is_mutable(value)) {
            /* A later TO must not change a value already on the data stack. */
            value = copy_value(body, value, token);
            declare_value(value);
            assign(value, local->value);
        }
        push(stack, value, token);
        return;
    }
    ForthPrimitive primitive = find_primitive(token);
    switch (primitive) {
    case FORTH_DUP:
    case FORTH_OVER:
        duplicate(stack, primitive == FORTH_OVER, token);
        break;
    case FORTH_PAIR_DUP:
    case FORTH_PAIR_OVER: {
        unsigned depth = primitive == FORTH_PAIR_DUP ? 1 : 3;
        duplicate(stack, depth, token);
        duplicate(stack, depth, token);
        break;
    }
    case FORTH_SWAP:
        reorder_stack(stack, token, (const unsigned[]){1, 0}, 2);
        break;
    case FORTH_ROT:
        reorder_stack(stack, token, (const unsigned[]){1, 2, 0}, 3);
        break;
    case FORTH_NROT:
        reorder_stack(stack, token, (const unsigned[]){2, 0, 1}, 3);
        break;
    case FORTH_PAIR_SWAP:
        reorder_stack(stack, token, (const unsigned[]){2, 3, 0, 1}, 4);
        break;
    case FORTH_PAIR_DROP:
        (void)peek(stack, 1, token);
        discard(stack, token);
        /* Fall through to drop the remaining item. */
    case FORTH_DROP:
        discard(stack, token);
        break;
    case FORTH_TRUE:
    case FORTH_FALSE:
        emit_literal(body, token, FORTH_BOOL, primitive == FORTH_TRUE);
        break;
    case FORTH_PRINT_INT: {
        require_hosted(token);
        ForthValue value = pop_type(stack, FORTH_I64, token);
        emit("printf(\"%%lld\\n\", __tf_v%u);\n", value.id);
        break;
    }
    case FORTH_TYPE:
        emit_type(body, token);
        break;
    case FORTH_EMIT: {
        require_hosted(token);
        ForthValue value = pop_type(stack, FORTH_I64, token);
        emit("if ((unsigned long long)__tf_v%u > 255ULL) abort();\n", value.id);
        emit("printf(\"%%c\", (int)__tf_v%u);\n", value.id);
        break;
    }
    case FORTH_CR:
    case FORTH_SPACE:
        require_hosted(token);
        emit("printf(\"%s\");\n", primitive == FORTH_CR ? "\\n" : " ");
        break;
    case FORTH_INC:
    case FORTH_DEC:
    case FORTH_ZERO_EQ:
    case FORTH_ZERO_LT:
        emit_integer_unary(body, token, primitive);
        break;
    case FORTH_CHAR_GET:
    case FORTH_CHAR_NEXT:
        emit_char_access(body, token, primitive);
        break;
    case FORTH_CHAR_STORE:
        emit_char_store(body, token);
        break;
    case FORTH_CHARS:
        expect_type(peek(stack, 0, token), FORTH_I64, token);
        break;
    case FORTH_FETCH:
    case FORTH_STORE:
    case FORTH_PAIR_FETCH:
    case FORTH_PAIR_STORE:
        emit_cell_access(body, token, primitive);
        break;
    case FORTH_ADD:
        if (is_byte_view(peek(stack, 0, token).type))
            emit_address_add(body, token, true);
        else if (is_byte_view(peek(stack, 1, token).type))
            emit_address_add(body, token, false);
        else
            emit_operator(body, token, primitive);
        break;
    case FORTH_AND:
    case FORTH_OR:
    case FORTH_XOR:
        emit_logic(body, token, primitive);
        break;
    case FORTH_TO_FLAG:
    case FORTH_FROM_FLAG:
        emit_flag_conversion(body, token, primitive == FORTH_TO_FLAG);
        break;
    case FORTH_NOT:
    case FORTH_INVERT: {
        ForthValue value = pop(stack, token);
        bool flag = value.type == FORTH_BOOL;
        if (primitive == FORTH_NOT) expect_type(value, FORTH_BOOL, token);
        else if (!flag) expect_type(value, FORTH_I64, token);
        ForthValue result = new_value(body, value.type, token);
        emit("%s __tf_v%u = %c__tf_v%u;\n",
             value_ctype(value.type), result.id, flag ? '!' : '~', value.id);
        push(stack, result, token);
        break;
    }
    case FORTH_RECURSE:
        if (!body->word) cf_die(token.line, "tforth: RECURSE requires a word definition");
        emit_call(body, body->word, token);
        break;
    case FORTH_TO: {
        ForthToken name = next_code_token(&body->lexer);
        const ForthLocal *target = find_local(body, name);
        if (!target || !local_is_mutable(target->value))
            cf_die(name.line, "tforth: TO expects a mutable scalar local");
        assign(target->value, pop_type(stack, target->value.type, token));
        break;
    }
    case FORTH_NARROW:
    case FORTH_WIDEN:
        emit_conversion(body, token, primitive == FORTH_NARROW);
        break;
    case FORTH_WRAP_ADD:
    case FORTH_WRAP_SUB:
    case FORTH_WRAP_MUL:
        emit_wrapping_operator(body, token, primitive);
        break;
    case FORTH_NEW:
    case FORTH_BYTES_NEW:
    case FORTH_BORROW:
    case FORTH_BORROW_MUT:
    case FORTH_LEN:
    case FORTH_BYTES_LEN:
    case FORTH_GET:
    case FORTH_SET:
        emit_buffer_op(body, token, primitive);
        break;
    case FORTH_USER_WORD: {
        const ForthWord *word = find_word(token);
        int64_t literal;
        if (word) emit_word_use(body, word, token);
        else if (is_token(token, "i")) emit_loop_index(body, token);
        else if (integer_literal(token, &literal)) emit_literal(body, token, FORTH_I64, literal);
        else cf_die(token.line, "tforth: unknown word '%.*s'", CF_STR_FMT(token.text));
        break;
    }
    default:
        emit_operator(body, token, primitive);
        break;
    }
}

static void check_join(const ForthStack *a, const ForthStack *b, ForthToken token) {
    if (a->count != b->count)
        cf_die(token.line, "tforth: stack depth differs at '%.*s' (%u versus %u)",
               CF_STR_FMT(token.text), a->count, b->count);
    for (unsigned i = 0; i < a->count; i++) {
        if (a->values[i].type != b->values[i].type)
            cf_die(token.line, "tforth: stack types differ at '%.*s' in slot %u (%s versus %s)",
                   CF_STR_FMT(token.text), i + 1, type_names[a->values[i].type], type_names[b->values[i].type]);
        if (a->values[i].owner != b->values[i].owner)
            cf_die(token.line, "tforth: ownership differs at '%.*s' in stack slot %u",
                   CF_STR_FMT(token.text), i + 1);
    }
}

static ForthStack capture_stack(ForthBody *body, ForthToken token) {
    /* Each edge gets its own storage while keeping the types and ownership of
     * the logical stack. Loop back-edges can then assign all slots in parallel. */
    ForthStack captured = {.count = body->stack.count};
    for (unsigned i = 0; i < captured.count; i++) {
        ForthValue source = body->stack.values[i];
        ForthValue dest = copy_value(body, source, token);
        captured.values[i] = dest;
        declare_value(dest);
        assign(dest, source);
    }
    return captured;
}

static void join_stack(ForthBody *body, ForthJoin *join, ForthToken token) {
    if (!join->reached) {
        join->stack = capture_stack(body, token);
        join->reached = true;
        return;
    }
    check_join(&join->stack, &body->stack, token);
    for (unsigned i = 0; i < join->stack.count; i++)
        assign(join->stack.values[i], body->stack.values[i]);
}

static void finish_join(ForthBody *body, const ForthJoin *join) {
    body->reachable = join->reached;
    if (join->reached) {
        emit("__tf_l%u:;\n", join->label);
        body->stack = join->stack;
    }
}

static void emit_back_edge(ForthBody *body, const ForthStack *entry, unsigned begin, ForthToken token) {
    check_join(entry, &body->stack, token);
    ForthStack next = capture_stack(body, token);
    for (unsigned i = 0; i < entry->count; i++) assign(entry->values[i], next.values[i]);
    emit("goto __tf_l%u;\n", begin);
}

static ForthToken emit_sequence(ForthBody *body, unsigned depth);

static void emit_return(ForthBody *body, ForthToken token) {
    const ForthWord *word = body->word;
    ForthType type = word ? word->result : FORTH_VOID;
    unsigned expected = type != FORTH_VOID;
    if (body->stack.count != expected) {
        CfStr name = word ? word->name.text : CF_STR_LIT("top-level code");
        cf_die(token.line, "tforth: '%.*s' leaves %u stack values, expected %u",
               CF_STR_FMT(name), body->stack.count, expected);
    }
    if (expected) {
        ForthValue result = pop_type(&body->stack, type, token);
        emit("return __tf_v%u;\n", result.id);
    } else {
        emit(word ? "return;\n" : "return 0;\n");
    }
    body->reachable = false;
}

static void emit_if(ForthBody *body, ForthToken token, unsigned depth) {
    bool incoming = body->reachable;
    unsigned otherwise = body->next_label++, done = body->next_label++;
    if (incoming) {
        ForthValue condition = pop_type(&body->stack, FORTH_BOOL, token);
        emit("if (!__tf_v%u) goto __tf_l%u;\n", condition.id, otherwise);
    }
    ForthStack entry = body->stack;
    ForthToken delimiter = emit_sequence(body, depth + 1);
    bool then_reaches_join = body->reachable;
    ForthStack joined;
    if (then_reaches_join) {
        joined = capture_stack(body, delimiter);
        emit("goto __tf_l%u;\n", done);
    }
    if (incoming) emit("__tf_l%u:;\n", otherwise);
    body->stack = entry;
    body->reachable = incoming;
    if (is_token(delimiter, "else")) delimiter = emit_sequence(body, depth + 1);
    if (!is_token(delimiter, "then")) cf_die(delimiter.line, "tforth: expected 'then'");
    if (then_reaches_join) {
        if (body->reachable) {
            check_join(&joined, &body->stack, delimiter);
            for (unsigned i = 0; i < joined.count; i++) assign(joined.values[i], body->stack.values[i]);
        }
        emit("__tf_l%u:;\n", done);
        body->stack = joined;
        body->reachable = true;
    }
}

static void emit_begin(ForthBody *body, ForthToken token, unsigned depth) {
    unsigned begin = body->next_label++, done = body->next_label++;
    ForthStack entry;
    if (body->reachable) {
        entry = capture_stack(body, token);
        body->stack = entry;
        emit("__tf_l%u:;\n", begin);
    }
    ForthToken delimiter = emit_sequence(body, depth + 1);
    if (is_token(delimiter, "again")) {
        if (body->reachable) emit_back_edge(body, &entry, begin, delimiter);
        body->reachable = false;
        return;
    }
    bool pre_test = is_token(delimiter, "while");
    if (!pre_test && !is_token(delimiter, "until"))
        cf_die(delimiter.line, "tforth: expected 'while', 'until' or 'again'");
    bool reaches_test = body->reachable;
    if (reaches_test) {
        ForthValue condition = pop_type(&body->stack, FORTH_BOOL, delimiter);
        emit("if (%s__tf_v%u) goto __tf_l%u;\n", pre_test ? "!" : "", condition.id, done);
    }
    /* A terminating test can leave aliases of loop inputs. The exit sees
     * those values before any back-edge assignments. */
    ForthStack exit_stack = body->stack;
    if (pre_test) {
        delimiter = emit_sequence(body, depth + 1);
        if (!is_token(delimiter, "repeat")) cf_die(delimiter.line, "tforth: expected 'repeat'");
    }
    if (body->reachable) emit_back_edge(body, &entry, begin, delimiter);
    if (reaches_test) emit("__tf_l%u:;\n", done);
    body->stack = exit_stack;
    body->reachable = reaches_test;
}

static void emit_do(ForthBody *body, ForthToken token, unsigned depth, bool conditional) {
    unsigned begin = body->next_label++;
    ForthDoLoop loop = {.outer = body->do_loop, .exit.label = body->next_label++};
    ForthStack entry;
    ForthValue limit;
    if (body->reachable) {
        ForthValue start = pop_type(&body->stack, FORTH_I64, token);
        limit = pop_type(&body->stack, FORTH_I64, token);
        loop.index = copy_value(body, start, token);
        declare_value(loop.index);
        assign(loop.index, start);
        if (conditional) {
            join_stack(body, &loop.exit, token);
            emit("if (__tf_v%u == __tf_v%u) goto __tf_l%u;\n", start.id, limit.id, loop.exit.label);
        }
        entry = capture_stack(body, token);
        body->stack = entry;
        emit("__tf_l%u:;\n", begin);
    }
    body->do_loop = &loop;
    ForthToken delimiter = emit_sequence(body, depth + 1);
    body->do_loop = loop.outer;
    if (!is_token(delimiter, "loop")) cf_die(delimiter.line, "tforth: expected 'loop'");
    if (body->reachable) {
        /* Counted loop indices advance modulo one i64 cell. */
        unsigned index = loop.index.id;
        unsigned finished = body->next_label++;
        emit("if (__tf_v%u == 9223372036854775807LL) __tf_v%u = -9223372036854775807LL - 1LL;\n"
             "else __tf_v%u = __tf_v%u + 1LL;\n", index, index, index, index);
        emit("if (__tf_v%u == __tf_v%u) goto __tf_l%u;\n", index, limit.id, finished);
        emit_back_edge(body, &entry, begin, delimiter);
        emit("__tf_l%u:;\n", finished);
        join_stack(body, &loop.exit, delimiter);
    }
    finish_join(body, &loop.exit);
}

static void emit_leave(ForthBody *body, ForthToken token) {
    ForthDoLoop *loop = enclosing_do(body, token);
    join_stack(body, &loop->exit, token);
    emit("goto __tf_l%u;\n", loop->exit.label);
    body->reachable = false;
}

static void emit_case(ForthBody *body, ForthToken token, unsigned depth) {
    ForthType type = FORTH_VOID;
    if (body->reachable) {
        type = peek(&body->stack, 0, token).type;
        if (type != FORTH_I64 && type != FORTH_I32 && type != FORTH_BOOL)
            cf_die(token.line, "tforth: 'case' expects i64, i32 or bool");
    }
    ForthJoin join = {.label = body->next_label++};
    ForthToken delimiter = emit_sequence(body, depth + 1);
    while (is_token(delimiter, "of")) {
        bool unmatched_reachable = body->reachable;
        unsigned next = body->next_label++;
        ForthStack unmatched;
        if (unmatched_reachable) {
            ForthValue match = pop_type(&body->stack, type, delimiter);
            unmatched = body->stack;
            ForthValue selector = pop_type(&body->stack, type, delimiter);
            emit("if (__tf_v%u != __tf_v%u) goto __tf_l%u;\n", selector.id, match.id, next);
        }
        delimiter = emit_sequence(body, depth + 1);
        if (!is_token(delimiter, "endof")) cf_die(delimiter.line, "tforth: expected 'endof'");
        if (body->reachable) {
            join_stack(body, &join, delimiter);
            emit("goto __tf_l%u;\n", join.label);
        }
        if (unmatched_reachable) {
            emit("__tf_l%u:;\n", next);
            body->stack = unmatched;
        }
        body->reachable = unmatched_reachable;
        delimiter = emit_sequence(body, depth + 1);
    }
    if (!is_token(delimiter, "endcase")) cf_die(delimiter.line, "tforth: expected 'endcase'");
    if (body->reachable) (void)pop_type(&body->stack, type, delimiter);
    if (join.reached) {
        if (body->reachable) join_stack(body, &join, delimiter);
        finish_join(body, &join);
    }
}

static bool at_script_declaration(const ForthBody *body, ForthToken token) {
    return !body->word && body->next_declaration < forth_word_count &&
           token.text.ptr == forth_words[body->next_declaration].declaration_start;
}

static ForthToken emit_sequence(ForthBody *body, unsigned depth) {
    for (;;) {
        ForthToken token = next_code_token(&body->lexer);
        if (!token.text.len || is_token(token, ";") || is_token(token, "else") ||
            is_token(token, "then") || is_token(token, "while") || is_token(token, "repeat") ||
            is_token(token, "until") || is_token(token, "again") || is_token(token, "loop") ||
            is_token(token, "of") || is_token(token, "endof") || is_token(token, "endcase") ||
            at_script_declaration(body, token))
            return token;
        bool branch = is_token(token, "if"), begin = is_token(token, "begin");
        bool do_loop = is_token(token, "do"), conditional_do = is_token(token, "?do");
        if (branch || begin || do_loop || conditional_do || is_token(token, "case")) {
            if (depth == FORTH_MAX_NESTING)
                cf_die(token.line, "tforth: control-flow nesting limit exceeded");
            if (branch) emit_if(body, token, depth);
            else if (begin) emit_begin(body, token, depth);
            else if (do_loop || conditional_do) emit_do(body, token, depth, conditional_do);
            else emit_case(body, token, depth);
        } else if (body->reachable) {
            if (is_token(token, "exit")) emit_return(body, token);
            else if (is_token(token, "leave")) emit_leave(body, token);
            else emit_atom(body, token);
        }
    }
}

static void emit_parameter_guards(const ForthWord *word) {
    for (unsigned i = 0; i < word->input_count; i++) {
        ForthType type = word->inputs[i];
        if (type == FORTH_CSTR) {
            require_hosted(word->name);
            emit("if (!__tf_v%u) abort();\n", i);
        } else if (has_extent(type)) {
            require_hosted(word->name);
            if (is_slice(type)) emit_slice_length_guard(i);
            else emit("if (__tf_n%u < 0) abort();\n", i);
            emit("unsigned long long __tf_start%u = (unsigned long long)__tf_p%u;\n", i, i);
            emit("unsigned long long __tf_bytes%u = (unsigned long long)__tf_n%u%s;\n",
                 i, i, is_slice(type) ? " * sizeof(long long)" : "");
            if (is_slice(type)) emit("if (__tf_start%u & (_Alignof(long long) - 1U)) abort();\n", i);
            emit("if ((!__tf_start%u && __tf_bytes%u) || __tf_bytes%u > (~0ULL - __tf_start%u)) abort();\n",
                 i, i, i, i);
            emit("unsigned long long __tf_end%u = __tf_start%u + __tf_bytes%u;\n", i, i, i);
        }
    }
    /* Shared views can overlap. If either argument owns its buffer, the
     * described ranges must be disjoint and nonnull base addresses distinct. */
    for (unsigned i = 0; i < word->input_count; i++) {
        if (!has_extent(word->inputs[i])) continue;
        for (unsigned j = i + 1; j < word->input_count; j++) {
            if (!has_extent(word->inputs[j]) ||
                (!is_owner(word->inputs[i]) && !is_owner(word->inputs[j]))) continue;
            emit("if (__tf_start%u && __tf_start%u && (__tf_start%u == __tf_start%u ||"
                 " (__tf_bytes%u && __tf_bytes%u && __tf_start%u < __tf_end%u && __tf_start%u < __tf_end%u)))"
                 " abort();\n", i, j, i, j, i, j, i, j, j, i);
        }
    }
}

static void emit_word(const ForthWord *word) {
    ForthBody body = {
        .lexer = word->body, .word = word, .next_value = word->input_count, .reachable = true,
    };
    for (unsigned i = 0; i < word->input_count; i++) {
        ForthType type = word->inputs[i];
        unsigned owner = is_owner(type) ? i + 1 : 0;
        push(&body.stack, (ForthValue){type, i, owner}, word->name);
        body.locals += has_extent(type) ? 5 : 1; /* A bounded address also needs three guard locals. */
    }
    signature(word);
    emit(" {\n");
    emit_parameter_guards(word);
    bind_locals(&body);
    ForthToken end = emit_sequence(&body, 0);
    if (!is_token(end, ";"))
        cf_die(end.line, "tforth: unexpected '%.*s'", CF_STR_FMT(end.text));
    if (body.reachable) emit_return(&body, end);
    emit("}\n");
}

static void emit_script(const char *source) {
    ForthBody body = {.lexer = {source, 1}, .reachable = true};
    emit("int main(void) {\n");
    ForthToken end = emit_sequence(&body, 0);
    while (at_script_declaration(&body, end)) {
        body.lexer = forth_words[body.next_declaration++].after_declaration;
        end = emit_sequence(&body, 0);
    }
    if (end.text.len)
        cf_die(end.line, "tforth: unexpected '%.*s' in top-level code", CF_STR_FMT(end.text));
    if (body.reachable) emit_return(&body, end);
    emit("}\n");
}

void typed_forth_compile_pipeline(const char *source, const char *path) {
    const char *previous_file = g_cf.diagnostic_file;
    if (path) g_cf.diagnostic_file = path;
    forth_length = 0;
    forth_word_count = 0;
    bool has_script = read_words(source);
    emit("#include <stddef.h>\n"
         "extern void abort(void);\nextern void *calloc(size_t, size_t);\nextern void free(void *);\n"
         "extern int printf(const char *, ...);\n");
    for (unsigned i = 0; i < forth_word_count; i++) {
        const ForthWord *word = &forth_words[i];
        if (word->kind == FORTH_VARIABLE || word->kind == FORTH_PAIR_VARIABLE) {
            emit("static %s __tf_storage%u%s;\n", value_ctype(word->result), i,
                 word->kind == FORTH_PAIR_VARIABLE ? "[2]" : "");
        } else if (word->kind != FORTH_CONSTANT) {
            if (word->kind == FORTH_EXTERNAL) emit("extern ");
            signature(word);
            emit(";\n");
        }
    }
    for (unsigned i = 0; i < forth_word_count; i++) {
        if (forth_words[i].kind == FORTH_DEFINITION) emit_word(&forth_words[i]);
    }
    if (has_script) emit_script(source);
    g_cf.diagnostic_file = previous_file;
    cf_compile_generated_c(forth_output, cf_target_checks_overflow());
}
