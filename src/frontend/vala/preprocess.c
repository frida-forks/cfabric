#include "vala.h"
#include <ctype.h>

typedef struct {
    const char *cursor, *end;
    int line;
    unsigned depth;
} PPExpr;

static void whitespace(PPExpr *expr) {
    while (expr->cursor < expr->end && isspace((unsigned char)*expr->cursor)) expr->cursor++;
}

static CfStr word(PPExpr *expr) {
    whitespace(expr);
    const char *start = expr->cursor;
    while (expr->cursor < expr->end &&
           (isalnum((unsigned char)*expr->cursor) || *expr->cursor == '_')) expr->cursor++;
    return cf_str(start, (size_t)(expr->cursor - start));
}

static bool consume(PPExpr *expr, const char *token) {
    whitespace(expr);
    size_t size = strlen(token);
    if ((size_t)(expr->end - expr->cursor) < size || memcmp(expr->cursor, token, size)) return false;
    expr->cursor += size;
    return true;
}

static bool disjunction(PPExpr *expr);

static bool symbol_defined(CfStr symbol) {
    if (cf_str_eq(symbol, CF_STR_LIT("true"))) return true;
    if (cf_str_eq(symbol, CF_STR_LIT("false"))) return false;
    if (cf_str_eq(symbol, CF_STR_LIT("POSIX"))) return vala_posix_profile();
    if (cf_str_eq(symbol, CF_STR_LIT("GOBJECT"))) return !vala_posix_profile();
    for (uint32_t i = 0; i < g_cf.cli_def_count; i++)
        if (cf_str_eq(symbol, cf_str_cstr(g_cf.cli_defs_name[i]))) return true;
    return false;
}

static bool factor(PPExpr *expr) {
    if (++expr->depth > 256) cf_die(expr->line, "Vala: conditional expression is nested too deeply");
    bool result;
    if (consume(expr, "!")) {
        result = !factor(expr);
    } else if (consume(expr, "(")) {
        result = disjunction(expr);
        if (!consume(expr, ")")) cf_die(expr->line, "Vala: expected ')' in conditional directive");
    } else {
        CfStr symbol = word(expr);
        if (!symbol.len || !(isalpha((unsigned char)symbol.ptr[0]) || symbol.ptr[0] == '_'))
            cf_die(expr->line, "Vala: expected a symbol in conditional directive");
        result = symbol_defined(symbol);
    }
    expr->depth--;
    return result;
}

static bool equality(PPExpr *expr) {
    bool left = factor(expr);
    for (;;) {
        if (consume(expr, "==")) left = left == factor(expr);
        else if (consume(expr, "!=")) left = left != factor(expr);
        else return left;
    }
}

static bool conjunction(PPExpr *expr) {
    bool left = equality(expr);
    while (consume(expr, "&&")) left &= equality(expr);
    return left;
}

static bool disjunction(PPExpr *expr) {
    bool left = conjunction(expr);
    while (consume(expr, "||")) left |= conjunction(expr);
    return left;
}

const char *vala_preprocess(VPreprocessor *pp, const char *directive, int line) {
    const char *end = directive;
    while (*end && *end != '\n') end++;
    PPExpr expr = {.cursor = directive + 1, .end = end, .line = line};
    CfStr command = word(&expr);
    bool open = cf_str_eq(command, CF_STR_LIT("if"));
    bool more = cf_str_eq(command, CF_STR_LIT("elif"));
    bool last = cf_str_eq(command, CF_STR_LIT("else"));
    bool close = cf_str_eq(command, CF_STR_LIT("endif"));
    if (open) {
        if (pp->depth == sizeof(pp->stack) / sizeof(*pp->stack))
            cf_die(line, "Vala: conditional directives are nested too deeply");
        pp->stack[pp->depth++] = (VConditional){.parent_active = pp->active};
    } else if (!(more || last || close)) {
        cf_die(line, "Vala: unknown preprocessor directive '%.*s'", CF_STR_FMT(command));
    } else if (!pp->depth) {
        cf_die(line, "Vala: #%.*s has no matching #if", CF_STR_FMT(command));
    }
    VConditional *branch = &pp->stack[pp->depth - 1];
    if (close) {
        pp->active = branch->parent_active;
        pp->depth--;
    } else {
        if (branch->had_else) cf_die(line, "Vala: #%.*s after #else", CF_STR_FMT(command));
        bool matches = last || disjunction(&expr);
        pp->active = branch->parent_active && !branch->selected && matches;
        branch->selected |= matches;
        branch->had_else = last;
    }
    whitespace(&expr);
    if (expr.cursor != expr.end && !consume(&expr, "//"))
        cf_die(line, "Vala: unexpected text after #%.*s", CF_STR_FMT(command));
    return end;
}
