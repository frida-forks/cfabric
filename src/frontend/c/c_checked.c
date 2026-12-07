#include "c_synth_internal.h"
#include "checked.h"

#define MAX_CHECKED_C_OPS 2048
#define NO_BLOCK UINT16_MAX

typedef struct {
    CfCheckedFunction fn;
    CfCheckedBlock blocks[CF_CHECKED_MAX_BLOCKS];
    CfCheckedOp ops[MAX_CHECKED_C_OPS];
    CfCheckedPlace places[MAX_LOCALS];
    uint16_t bindings[MAX_LOCALS];
    uint16_t loans[MAX_LOCALS];
    uint16_t binding_count, scope_base, block, depth;
} CheckedC;

static bool take(uint16_t kind) {
    if (peek_kind() != kind) return false;
    cf_token_pos++;
    return true;
}

static CfCheckedSpan span(const Token *token) {
    return (CfCheckedSpan){.line = token->line};
}

static CfCheckedType parse_scalar_type(void) {
    if (take(TOK_KW_BOOL)) return CF_CHECKED_BOOL;
    take(TOK_KW_SIGNED);
    if (!take(TOK_KW_LONG) || !take(TOK_KW_LONG))
        cf_die((int)cur_line(), "--checked C supports _Bool and signed long long types");
    take(TOK_KW_INT);
    return CF_CHECKED_I64;
}

static bool local_reference(CfCheckedType type) {
    return type >= CF_CHECKED_SHARED_BOOL && type <= CF_CHECKED_EXCLUSIVE_I64;
}

static CfCheckedType pointee(CfCheckedType type) {
    return type == CF_CHECKED_SHARED_BOOL || type == CF_CHECKED_EXCLUSIVE_BOOL ? CF_CHECKED_BOOL : CF_CHECKED_I64;
}

static const Token *parse_name(void) {
    const Token *token = cur_tok();
    expect_tok(TOK_IDENT, "a name in --checked C");
    return token;
}

static uint16_t add_place(CheckedC *c, CfCheckedType type, CfStr name, uint32_t line) {
    if (c->fn.place_count == MAX_LOCALS)
        cf_die((int)line, "--checked C place capacity exceeded");
    uint16_t id = c->fn.place_count++;
    c->places[id] = (CfCheckedPlace){name, type};
    c->loans[id] = WIRE_NONE;
    return id;
}

static uint16_t bind_place(CheckedC *c, CfCheckedType type, const Token *token) {
    CfStr name = tok_name(token);
    for (unsigned i = c->scope_base; i < c->binding_count; i++) {
        if (cf_str_eq(name, c->places[c->bindings[i]].name))
            cf_die((int)token->line, "redefinition of '%.*s'", CF_STR_FMT(name));
    }
    uint16_t place = add_place(c, type, name, token->line);
    c->bindings[c->binding_count++] = place;
    return place;
}

static uint16_t find_place(const CheckedC *c, const Token *token) {
    CfStr name = tok_name(token);
    for (unsigned i = c->binding_count; i > 0; i--) {
        uint16_t place = c->bindings[i - 1];
        if (cf_str_eq(name, c->places[place].name)) return place;
    }
    cf_die((int)token->line, "unknown local '%.*s' in --checked C", CF_STR_FMT(name));
}

static uint16_t new_block(CheckedC *c) {
    if (c->fn.block_count == CF_CHECKED_MAX_BLOCKS)
        cf_die((int)cur_line(), "--checked C block capacity exceeded");
    uint16_t id = c->fn.block_count++;
    c->blocks[id] = (CfCheckedBlock){.first_op = c->fn.op_count};
    return id;
}

static CfCheckedOp parse_value(const CheckedC *c, CfCheckedType type) {
    const Token *token = cur_tok();
    if (take(TOK_STAR)) {
        const Token *name = parse_name();
        uint16_t source = find_place(c, name);
        CfCheckedType ref = c->places[source].type;
        if (!local_reference(ref) || pointee(ref) != type)
            cf_die((int)name->line, "--checked C dereference requires a matching local borrow");
        return (CfCheckedOp){.span = span(token), .opcode = CF_CHECKED_LOAD, .value.source = source};
    }
    if (take(TOK_IDENT)) {
        uint16_t source = find_place(c, token);
        if (c->places[source].type != type)
            cf_die((int)token->line, "--checked C copies require matching types");
        return (CfCheckedOp){.span = span(token), .opcode = CF_CHECKED_COPY, .value.source = source};
    }

    int64_t value;
    if (take(TOK_KW_TRUE)) {
        value = 1;
    } else if (take(TOK_KW_FALSE)) {
        value = 0;
    } else {
        bool negative = take(TOK_MINUS);
        if (!negative) take(TOK_PLUS);
        const Token *literal = cur_tok();
        expect_tok(TOK_INT, "a signed integer literal or a local name in --checked C");
        value = negative ? -literal->val : literal->val;
    }
    if (type == CF_CHECKED_BOOL) value = value != 0;
    return (CfCheckedOp){.span = span(token), .opcode = CF_CHECKED_CONST, .value.constant = value};
}

static void write_place(CheckedC *c, uint16_t dest, CfCheckedOp op) {
    if (c->fn.op_count == MAX_CHECKED_C_OPS)
        cf_die((int)op.span.line, "--checked C operation capacity exceeded");
    op.dest = dest;
    c->ops[c->fn.op_count++] = op;
    c->blocks[c->block].op_count++;
}

static void parse_statement(CheckedC *c);

static void end_loans(CheckedC *c, uint16_t first, CfCheckedSpan location) {
    for (uint16_t i = c->binding_count; i > first; i--) {
        uint16_t loan = c->loans[c->bindings[i - 1]];
        if (loan != WIRE_NONE)
            write_place(c, WIRE_NONE, (CfCheckedOp){
                .span = location, .opcode = CF_CHECKED_END_LOAN, .value.loan = loan,
            });
    }
}

static void parse_local(CheckedC *c) {
    bool shared = take(TOK_KW_CONST);
    CfCheckedType type = parse_scalar_type();
    bool reference = take(TOK_STAR);
    if (shared && !reference)
        cf_die((int)cur_line(), "expected '*' in a checked shared borrow declaration");
    if (reference) {
        type = type == CF_CHECKED_BOOL ? (shared ? CF_CHECKED_SHARED_BOOL : CF_CHECKED_EXCLUSIVE_BOOL) :
                                        (shared ? CF_CHECKED_SHARED_I64 : CF_CHECKED_EXCLUSIVE_I64);
    }
    uint16_t dest = bind_place(c, type, parse_name());
    if (reference) {
        expect_tok(TOK_ASSIGN, "an initializer for the local borrow");
        const Token *start = cur_tok();
        bool borrow = take(TOK_AMP);
        uint16_t source = find_place(c, parse_name());
        if (c->places[source].type != (borrow ? pointee(type) : type))
            cf_die((int)start->line, "--checked C borrow requires a matching local");
        if (borrow) {
            if (c->fn.loan_count == CF_CHECKED_MAX_LOANS)
                cf_die((int)start->line, "--checked C loan capacity exceeded");
            uint16_t loan = c->fn.loan_count++;
            c->loans[dest] = loan;
            write_place(c, dest, (CfCheckedOp){
                .span = span(start), .opcode = CF_CHECKED_BORROW, .value.borrow = {source, loan},
            });
        } else {
            write_place(c, dest, (CfCheckedOp){.span = span(start), .opcode = CF_CHECKED_COPY, .value.source = source});
        }
    } else if (take(TOK_ASSIGN)) {
        write_place(c, dest, parse_value(c, type));
    }
    expect_tok(TOK_SEMI, "';' after a checked local declaration");
}

static void parse_compound(CheckedC *c, bool function_body) {
    if (c->depth == CF_CHECKED_MAX_BLOCKS)
        cf_die((int)cur_line(), "--checked C nesting capacity exceeded");
    c->depth++;
    expect_tok(TOK_LBRACE, "'{' in --checked C");
    uint16_t saved_base = c->scope_base;
    uint16_t saved_count = c->binding_count;
    if (!function_body) c->scope_base = saved_count;
    while (peek_kind() != TOK_RBRACE && peek_kind() != TOK_EOF) {
        if (c->block == NO_BLOCK)
            cf_die((int)cur_line(), "unreachable statement is outside the --checked C subset");
        uint16_t kind = peek_kind();
        if (kind == TOK_KW_BOOL || kind == TOK_KW_LONG || kind == TOK_KW_SIGNED || kind == TOK_KW_CONST) {
            parse_local(c);
        } else {
            parse_statement(c);
        }
    }
    CfCheckedSpan end = span(cur_tok());
    expect_tok(TOK_RBRACE, "'}' in --checked C");
    if (c->block != NO_BLOCK && c->fn.loan_count) end_loans(c, saved_count, end);
    c->scope_base = saved_base;
    c->binding_count = saved_count;
    c->depth--;
}

static void branch_join(CheckedC *c, uint16_t from, uint16_t to, CfCheckedSpan location) {
    if (from != NO_BLOCK)
        c->blocks[from].term = (CfCheckedTerm){.span = location, .kind = CF_CHECKED_GOTO, .target = to};
}

static void parse_if(CheckedC *c, CfCheckedSpan location) {
    expect_tok(TOK_LPAREN, "'(' after if");
    const Token *condition = parse_name();
    uint16_t value = find_place(c, condition);
    if (c->places[value].type != CF_CHECKED_BOOL)
        cf_die((int)condition->line, "--checked C if requires a _Bool local or parameter");
    expect_tok(TOK_RPAREN, "')' after the checked condition");

    CfCheckedTerm *branch = &c->blocks[c->block].term;
    *branch = (CfCheckedTerm){.span = span(condition), .kind = CF_CHECKED_BRANCH, .value = value,
                              .target = new_block(c)};
    c->block = branch->target;
    parse_statement(c);
    uint16_t then_end = c->block;

    if (!take(TOK_KW_ELSE)) {
        c->block = new_block(c);
        branch->otherwise = c->block;
        branch_join(c, then_end, c->block, location);
        return;
    }
    branch->otherwise = new_block(c);
    c->block = branch->otherwise;
    parse_statement(c);
    uint16_t else_end = c->block;
    if (then_end != NO_BLOCK || else_end != NO_BLOCK) {
        c->block = new_block(c);
        branch_join(c, then_end, c->block, location);
        branch_join(c, else_end, c->block, location);
    }
}

static void parse_statement(CheckedC *c) {
    const Token *token = cur_tok();
    if (peek_kind() == TOK_LBRACE) {
        parse_compound(c, false);
    } else if (take(TOK_KW_IF)) {
        parse_if(c, span(token));
    } else if (take(TOK_KW_RETURN)) {
        CfCheckedOp value = parse_value(c, c->fn.result);
        expect_tok(TOK_SEMI, "';' after the checked return value");
        uint16_t place;
        if (value.opcode == CF_CHECKED_COPY && !c->fn.loan_count) {
            place = value.value.source;
        } else {
            place = add_place(c, c->fn.result, (CfStr){0}, value.span.line);
            write_place(c, place, value);
        }
        if (c->fn.loan_count) end_loans(c, 0, value.span);
        c->blocks[c->block].term = (CfCheckedTerm){
            .span = value.span, .kind = CF_CHECKED_RETURN, .value = place,
        };
        c->block = NO_BLOCK;
    } else if (take(TOK_STAR)) {
        const Token *name = parse_name();
        uint16_t dest = find_place(c, name);
        CfCheckedType ref = c->places[dest].type;
        if (!local_reference(ref))
            cf_die((int)name->line, "--checked C indirect assignment requires a local borrow");
        expect_tok(TOK_ASSIGN, "'=' after the checked dereference");
        CfCheckedOp value = parse_value(c, pointee(ref));
        uint16_t source;
        if (value.opcode == CF_CHECKED_COPY) {
            source = value.value.source;
        } else {
            source = add_place(c, pointee(ref), (CfStr){0}, value.span.line);
            write_place(c, source, value);
        }
        write_place(c, dest, (CfCheckedOp){.span = span(token), .opcode = CF_CHECKED_STORE, .value.source = source});
        expect_tok(TOK_SEMI, "';' after the checked assignment value");
    } else if (take(TOK_IDENT)) {
        uint16_t dest = find_place(c, token);
        if (local_reference(c->places[dest].type))
            cf_die((int)token->line, "--checked C borrow bindings cannot be reassigned");
        expect_tok(TOK_ASSIGN, "a simple assignment in --checked C");
        write_place(c, dest, parse_value(c, c->places[dest].type));
        expect_tok(TOK_SEMI, "';' after the checked assignment value");
    } else if (!take(TOK_SEMI)) {
        cf_die((int)token->line, "unsupported statement in --checked C");
    }
}

static void parse_function(CheckedC *c, CfCheckedScratch *scratch) {
    CfCheckedType result = parse_scalar_type();
    const Token *name_token = parse_name();
    char name[CF_IDENT_SIZE];
    cf_str_terminate(name, tok_name(name_token));
    for (uint32_t i = 0; i < g_cf.core_count; i++) {
        if (!strcmp(name, g_cf.cores[i].name))
            cf_die((int)name_token->line, "redefinition of function '%s'", name);
    }
    if (!strcmp(name, "main") || !strcmp(name, "__cf_init_globals"))
        cf_die((int)name_token->line, "unsupported function name '%s' in --checked C", name);

    c->fn = (CfCheckedFunction){
        .name = name, .places = c->places, .blocks = c->blocks, .ops = c->ops, .result = result,
    };
    c->binding_count = c->scope_base = c->depth = 0;
    c->block = new_block(c);
    expect_tok(TOK_LPAREN, "'(' after a checked function name");
    if (!take(TOK_KW_VOID) && peek_kind() != TOK_RPAREN) {
        do {
            if (c->fn.param_count == MAX_CALL_ARGS)
                cf_die((int)cur_line(), "--checked C parameter capacity exceeded");
            CfCheckedType type = parse_scalar_type();
            bind_place(c, type, parse_name());
            c->fn.param_count++;
        } while (take(TOK_COMMA));
    }
    expect_tok(TOK_RPAREN, "')' after the checked parameters");
    parse_compound(c, true);
    if (c->block != NO_BLOCK)
        cf_die((int)g_cf.tokens[cf_token_pos - 1].line, "checked function '%s' can reach its end without returning", name);

    CfCheckedError error;
    if (!cf_checked_lower(&c->fn, scratch, &error)) {
        if (error.loan_span.line)
            cf_die((int)error.span.line, "%s '%.*s' in '%s' (borrow starts at line %u)",
                   error.message, CF_STR_FMT(error.place), name, error.loan_span.line);
        if (error.place.len)
            cf_die((int)error.span.line, "%s '%.*s' in '%s'", error.message, CF_STR_FMT(error.place), name);
        cf_die((int)(error.span.line ? error.span.line : name_token->line), "%s in '%s'", error.message, name);
    }
}

void cf_synth_checked_c(void) {
    cf_reset_ir();
    cf_token_pos = 0;
    CheckedC builder;
    CfCheckedScratch scratch;
    if (peek_kind() == TOK_EOF) cf_die((int)cur_line(), "--checked C requires a function definition");
    while (peek_kind() != TOK_EOF) parse_function(&builder, &scratch);
}
