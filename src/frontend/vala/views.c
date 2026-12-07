#include "vala.h"

#include <stdlib.h>

enum ViewKind { VIEW_SCALAR, VIEW_OWNER, VIEW_PARAMETER, VIEW_BORROW };

typedef struct {
    CfStr name;
    enum ViewKind kind;
    uint16_t owner, parameter;
} ViewLocal;

typedef struct {
    uint16_t caller, callee, parameter, argument;
    int line;
    bool borrowed;
} ViewCall;

typedef struct {
    VParser *parser;
    ViewLocal locals[MAX_LOCALS];
    uint16_t local_count, function;
    uint64_t (*writes)[CF_PARAM_WORDS];
    ViewCall *calls;
    size_t call_count, call_capacity;
} ViewCheck;

static void check_expression(ViewCheck *check);
static void check_statement(ViewCheck *check);

static void add_local(ViewCheck *check, CfStr name, enum ViewKind kind, uint16_t owner, uint16_t parameter) {
    if (check->local_count == MAX_LOCALS)
        cf_die(vala_line(check->parser), "Vala: too many locals for --checked-views");
    check->locals[check->local_count++] = (ViewLocal){name, kind, owner, parameter};
}

static uint16_t local_index(ViewCheck *check, VToken token) {
    for (uint16_t i = check->local_count; i; i--)
        if (cf_str_eq(check->locals[i - 1].name, token.text)) return i - 1;
    cf_die(token.line, "Vala: --checked-views expected a local '%.*s'", CF_STR_FMT(token.text));
}

static uint16_t array_owner(ViewCheck *check, uint16_t local) {
    ViewLocal *value = &check->locals[local];
    if (value->kind == VIEW_SCALAR)
        cf_die(vala_line(check->parser), "Vala: --checked-views expected an array local or parameter");
    return value->kind == VIEW_BORROW ? value->owner : local;
}

static bool has_view(ViewCheck *check, uint16_t owner) {
    for (uint16_t i = 0; i < check->local_count; i++) {
        const ViewLocal *view = &check->locals[i];
        if (view->kind != VIEW_BORROW) continue;
        if (view->owner == owner) return true;
        /* Two parameters can refer to the same allocation. */
        if (check->locals[owner].kind == VIEW_PARAMETER && check->locals[view->owner].kind == VIEW_PARAMETER)
            return true;
    }
    return false;
}

static bool record_write(ViewCheck *check, uint16_t function, uint16_t parameter) {
    uint64_t *word = &check->writes[function][parameter / 64];
    uint64_t bit = UINT64_C(1) << (parameter % 64);
    if (*word & bit) return false;
    *word |= bit;
    return true;
}

static void check_write(ViewCheck *check, uint16_t local, int line, bool replace) {
    uint16_t owner = array_owner(check, local);
    const ViewLocal *array = &check->locals[owner];
    if (has_view(check, owner))
        cf_die(line, "Vala: %s of '%.*s' conflicts with a live unowned view",
               replace ? "replacement" : "write", CF_STR_FMT(array->name));
    if (array->kind == VIEW_PARAMETER) {
        if (replace)
            cf_die(line, "Vala: --checked-views cannot replace array parameter '%.*s'", CF_STR_FMT(array->name));
        record_write(check, check->function, array->parameter);
    }
}

static uint16_t borrowed_input(const VUnit *u, const VFunction *fn) {
    uint16_t input = V_NONE;
    for (uint8_t i = 0; i < fn->count; i++) {
        if (!u->params[fn->params + i].type.array) continue;
        if (input != V_NONE) return V_NONE;
        input = i;
    }
    return input;
}

static bool returns_view(const VFunction *fn) {
    return fn->result.array && fn->result.unowned && fn->result.base == TY_I32;
}

static uint16_t check_call(ViewCheck *check, VToken token, bool view_result) {
    VParser *p = check->parser;
    const VFunction *target = vala_function(p, V_NO_RECORD, (CfStr){0}, token.text, false);
    if (!target || target->external || target->entry)
        cf_die(token.line, "Vala: unknown call effects for '%.*s' in --checked-views", CF_STR_FMT(token.text));
    if (view_result != returns_view(target))
        cf_die(token.line, "Vala: checked call result must match the scalar or borrowed destination");
    uint16_t input = view_result ? borrowed_input(p->unit, target) : V_NONE;
    if (view_result && input == V_NONE)
        cf_die(token.line, "Vala: a borrowed result requires exactly one array parameter");
    uint16_t result = V_NONE;
    uint16_t callee = (uint16_t)(target - p->unit->functions);
    vala_expect(p, '(', "'('");
    for (uint8_t arg = 0; arg < target->count; arg++) {
        if (arg) vala_expect(p, ',', "',' between checked call arguments");
        if (!p->unit->params[target->params + arg].type.array) {
            check_expression(check);
            continue;
        }
        VToken name = vala_peek(p);
        vala_expect(p, V_ID, "a local array or view as the checked argument");
        uint16_t local = local_index(check, name);
        uint16_t owner = array_owner(check, local);
        if (arg == input) result = owner;
        check->calls = vala_grow(check->calls, &check->call_capacity,
                                sizeof(*check->calls), check->call_count + 1);
        check->calls[check->call_count++] = (ViewCall){
            check->function, callee, check->locals[owner].parameter, arg, name.line,
            has_view(check, owner),
        };
    }
    vala_expect(p, ')', "')' after checked call arguments");
    return result;
}

static void check_atom(ViewCheck *check) {
    VParser *p = check->parser;
    while (vala_take(p, '!') || vala_take(p, '-') || vala_take(p, '+')) {}
    if (vala_take(p, '(')) {
        check_expression(check);
        vala_expect(p, ')', "')'");
        return;
    }
    if (vala_take(p, V_INT) || vala_take_word(p, CF_STR_LIT("true")) ||
        vala_take_word(p, CF_STR_LIT("false"))) return;
    VToken token = vala_peek(p);
    vala_expect(p, V_ID, "a scalar expression in --checked-views");
    if (vala_kind(p) == '(') {
        check_call(check, token, false);
        return;
    }
    uint16_t local = local_index(check, token);
    if (check->locals[local].kind == VIEW_SCALAR) return;
    if (vala_take(p, '[')) {
        check_expression(check);
        vala_expect(p, ']', "']' after an array index");
    } else {
        vala_expect(p, '.', "an array index or '.length' in --checked-views");
        if (!vala_take_word(p, CF_STR_LIT("length")))
            cf_die(vala_line(p), "Vala: --checked-views supports only the array length member");
    }
}

static bool take_binary(VParser *p) {
    switch (vala_kind(p)) {
    case '+': case '-': case '*': case '/': case '%': case '<': case '>':
    case V_EQ: case V_NE: case V_LE: case V_GE: case V_AND: case V_OR:
        p->pos++;
        return true;
    default:
        return false;
    }
}

static void check_expression(ViewCheck *check) {
    VParser *p = check->parser;
    vala_enter(p);
    do { check_atom(check); } while (take_binary(p));
    p->depth--;
}

static void check_new_array(ViewCheck *check) {
    VParser *p = check->parser;
    if (!vala_take_word(p, CF_STR_LIT("new")) || !vala_take_word(p, CF_STR_LIT("int")))
        cf_die(vala_line(p), "Vala: a checked owner requires a fresh int array");
    vala_expect(p, '[', "'[' after new int");
    check_expression(check);
    vala_expect(p, ']', "']' after the array length");
}

static uint16_t check_view_expression(ViewCheck *check) {
    VParser *p = check->parser;
    VToken source = vala_peek(p);
    vala_expect(p, V_ID, "a slice or borrowed call result");
    if (vala_kind(p) == '(') return check_call(check, source, true);
    uint16_t local = local_index(check, source);
    uint16_t owner = array_owner(check, local);
    if (!vala_take(p, '[')) {
        if (check->locals[local].kind != VIEW_BORROW)
            cf_die(source.line, "Vala: a checked view of an owner requires a slice");
        return owner;
    }
    if (vala_kind(p) != ':') check_expression(check);
    vala_expect(p, ':', "':' in the checked slice");
    if (vala_kind(p) != ']') check_expression(check);
    vala_expect(p, ']', "']' after the checked slice");
    return owner;
}

static void check_local(ViewCheck *check, bool unowned, bool integer) {
    VParser *p = check->parser;
    bool array = integer && vala_take(p, '[');
    if (array) vala_expect(p, ']', "']' in an array type");
    if (unowned && !array)
        cf_die(vala_line(p), "Vala: --checked-views supports unowned int arrays");
    CfStr name = vala_name(p);
    vala_expect(p, '=', "'=' in a checked initializer");
    uint16_t owner = V_NONE;
    if (unowned) {
        owner = check_view_expression(check);
    } else if (array) {
        check_new_array(check);
    } else {
        check_expression(check);
    }
    vala_expect(p, ';', "';' after the checked initializer");
    add_local(check, name, unowned ? VIEW_BORROW : array ? VIEW_OWNER : VIEW_SCALAR, owner, V_NONE);
}

static void check_scope(ViewCheck *check) {
    uint16_t count = check->local_count;
    check_statement(check);
    check->local_count = count;
}

static void check_condition(ViewCheck *check) {
    VParser *p = check->parser;
    vala_expect(p, '(', "'(' in --checked-views");
    check_expression(check);
    vala_expect(p, ')', "')' after the condition");
}

static void check_statement(ViewCheck *check) {
    VParser *p = check->parser;
    vala_enter(p);
    if (vala_take(p, '{')) {
        uint16_t count = check->local_count;
        while (!vala_take(p, '}')) check_statement(check);
        check->local_count = count;
    } else if (vala_take_word(p, CF_STR_LIT("if"))) {
        check_condition(check);
        check_scope(check);
        if (vala_take_word(p, CF_STR_LIT("else"))) check_scope(check);
    } else if (vala_take_word(p, CF_STR_LIT("while"))) {
        check_condition(check);
        check_scope(check);
    } else if (vala_take_word(p, CF_STR_LIT("return"))) {
        const VFunction *fn = &p->unit->functions[check->function];
        if (returns_view(fn)) {
            int line = vala_line(p);
            uint16_t origin = check_view_expression(check);
            if (check->locals[origin].kind != VIEW_PARAMETER ||
                check->locals[origin].parameter != borrowed_input(p->unit, fn))
                cf_die(line, "Vala: returned view must be borrowed from its array parameter");
        } else if (vala_kind(p) != ';') {
            check_expression(check);
        }
        vala_expect(p, ';', "';' after the checked return");
    } else if (!vala_take(p, ';')) {
        bool unowned = vala_take_word(p, CF_STR_LIT("unowned"));
        bool integer = vala_take_word(p, CF_STR_LIT("int"));
        if (unowned || integer || vala_take_word(p, CF_STR_LIT("bool"))) {
            if (unowned && !integer)
                cf_die(vala_line(p), "Vala: --checked-views supports unowned int arrays");
            check_local(check, unowned, integer);
        } else {
            VToken token = vala_peek(p);
            vala_expect(p, V_ID, "a checked assignment or call");
            if (vala_kind(p) == '(') {
                check_call(check, token, false);
            } else {
                uint16_t local = local_index(check, token);
                if (vala_take(p, '[')) {
                    check_expression(check);
                    vala_expect(p, ']', "']' after the index");
                    check_write(check, local, token.line, false);
                    vala_expect(p, '=', "'=' after the checked index");
                    check_expression(check);
                } else if (vala_take(p, V_ADD_EQ)) {
                    check_write(check, local, token.line, true);
                    check_expression(check);
                } else {
                    vala_expect(p, '=', "'=' in a checked assignment");
                    if (check->locals[local].kind == VIEW_SCALAR) {
                        check_expression(check);
                    } else {
                        check_write(check, local, token.line, true);
                        check_new_array(check);
                    }
                }
            }
            vala_expect(p, ';', "';' after the checked statement");
        }
    }
    p->depth--;
}

static void check_function(ViewCheck *check, const VFunction *fn) {
    VParser *p = check->parser;
    int line = p->unit->tokens[fn->body].line;
    if (fn->space.len || fn->record != V_NO_RECORD ||
        (fn->result.array && !returns_view(fn)) || fn->result.stars ||
        (fn->result.base != TY_I32 && fn->result.base != TY_BOOL && fn->result.base != TY_VOID) ||
        (fn->entry && fn->count))
        cf_die(line, "Vala: --checked-views requires top-level functions and a parameterless main");
    uint16_t input = returns_view(fn) ? borrowed_input(p->unit, fn) : V_NONE;
    if (returns_view(fn) && input == V_NONE)
        cf_die(line, "Vala: a borrowed result requires exactly one array parameter");
    check->local_count = 0;
    for (uint8_t i = 0; i < fn->count; i++) {
        const VParam *param = &p->unit->params[fn->params + i];
        if (param->mode != V_IN || param->initializer || param->type.stars || param->type.nullable ||
            (param->type.base != TY_I32 && (param->type.array || param->type.base != TY_BOOL)))
            cf_die(line, "Vala: --checked-views parameters must be int, bool, or int[] input values");
        add_local(check, param->name, param->type.array ? VIEW_PARAMETER : VIEW_SCALAR, V_NONE, i);
    }
    if (fn->requires) {
        p->pos = fn->requires;
        while (vala_take_word(p, CF_STR_LIT("requires"))) check_condition(check);
    }
    if (fn->ensures) {
        p->pos = fn->ensures;
        if (fn->result.base != TY_VOID)
            add_local(check, CF_STR_LIT("result"), returns_view(fn) ? VIEW_BORROW : VIEW_SCALAR, input, V_NONE);
        while (vala_take_word(p, CF_STR_LIT("ensures"))) check_condition(check);
        check->local_count = fn->count;
    }
    p->pos = fn->body;
    check_statement(check);
}

void vala_check_views(VParser *p) {
    VUnit *u = p->unit;
    ViewCheck check = {.parser = p, .writes = calloc(u->function_count, sizeof(*check.writes))};
    if (u->function_count && !check.writes) cf_die(0, "Vala: cannot allocate checked call effects");
    uint32_t saved = p->pos;
    for (uint16_t i = 0; i < u->function_count; i++) {
        if (u->functions[i].external) continue;
        check.function = i;
        check_function(&check, &u->functions[i]);
    }
    p->pos = saved;

    /* All checked functions have non-escaping parameters. Propagate writes
     * through forwarded arguments until even recursive call summaries settle. */
    bool changed;
    do {
        changed = false;
        for (size_t i = 0; i < check.call_count; i++) {
            const ViewCall *site = &check.calls[i];
            uint16_t arg = site->argument;
            if (!(check.writes[site->callee][arg / 64] & (UINT64_C(1) << (arg % 64)))) continue;
            if (site->borrowed)
                cf_die(site->line, "Vala: call to '%.*s' may write storage with a live unowned view",
                       CF_STR_FMT(u->functions[site->callee].name));
            if (site->parameter != V_NONE)
                changed |= record_write(&check, site->caller, site->parameter);
        }
    } while (changed);
    for (uint16_t i = 0; i < u->function_count; i++) {
        const VFunction *fn = &u->functions[i];
        if (fn->external || !returns_view(fn)) continue;
        uint16_t input = borrowed_input(u, fn);
        if (check.writes[i][input / 64] & (UINT64_C(1) << (input % 64)))
            cf_die(u->tokens[fn->body].line, "Vala: a borrowed-result function must leave its input read-only");
    }
    free(check.calls);
    free(check.writes);
}
