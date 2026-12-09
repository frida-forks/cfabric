/* Inline assembly is parsed here and encoded by the target emitter. */
#include "assembly.h"

typedef struct {
    CfStr name;
    LVal target;
    uint16_t wire;
} AsmRegister;

static CfStr asm_statement(CfStr *text) {
    while (text->len) {
        size_t length = 0;
        while (length < text->len && text->ptr[length] != '\n' && text->ptr[length] != ';') length++;
        CfStr statement = cf_str(text->ptr, length);
        size_t skip = length + (length < text->len);
        text->ptr += skip;
        text->len -= skip;
        statement = asm_trim(statement);
        if (statement.len) return statement;
    }
    return CF_STR_LIT("");
}

static AsmRegister *asm_register(CfStr *text, AsmRegister *regs, unsigned count) {
    asm_skip_space(text);
    if (!asm_take(text, CF_STR_LIT("%")))
        cf_die((int)cur_line(), "expected an inline assembly register operand");
    asm_take(text, CF_STR_LIT("x")); /* %x0 and %x[name] explicitly select 64-bit registers. */
    if (asm_take(text, CF_STR_LIT("["))) {
        const char *end = memchr(text->ptr, ']', text->len);
        if (!end) cf_die((int)cur_line(), "unterminated assembly register name");
        CfStr name = cf_str_between(text->ptr, end);
        text->ptr += name.len + 1;
        text->len -= name.len + 1;
        for (unsigned i = 0; i < count; i++)
            if (cf_str_eq(name, regs[i].name)) return &regs[i];
        cf_die((int)cur_line(), "unknown assembly register '%.*s'", CF_STR_FMT(name));
    } else if (asm_digit(*text)) {
        unsigned index = 0;
        do {
            index = index * 10u + (unsigned)(*text->ptr - '0');
            text->ptr++;
            text->len--;
            if (index >= count) cf_die((int)cur_line(), "assembly register index is out of range");
        } while (asm_digit(*text));
        return &regs[index];
    }
    cf_die((int)cur_line(), "expected a named or numbered assembly register");
    return NULL;
}

static void asm_comma(CfStr *text) {
    asm_skip_space(text);
    if (!asm_take(text, CF_STR_LIT(","))) cf_die((int)cur_line(), "expected ',' in assembly template");
}

static bool asm_clobbers(void) {
    bool memory = false;
    if (peek_kind() != TOK_COLON) return false;
    cf_token_pos++;
    if (peek_kind() == TOK_RPAREN) return false;
    for (;;) {
        CfStr clobber = asm_string();
        if (cf_str_eq(clobber, CF_STR_LIT("memory"))) memory = true;
        else if (!cf_str_eq(clobber, CF_STR_LIT("cc")))
            cf_die((int)cur_line(), "unsupported inline assembly clobber '%.*s'", CF_STR_FMT(clobber));
        if (peek_kind() != TOK_COMMA) break;
        cf_token_pos++;
    }
    return memory;
}

static void asm_emit_barrier(uint16_t input) {
    emit_node(OP_COMPILER_BARRIER, 0, 0, input, WIRE_NONE, WIRE_NONE, 0);
}

static bool asm_fixed_instruction(CfStr mnemonic, CfStr operands) {
    AsmInsn insn = cf_asm_fixed(g_cf.target_arch, mnemonic, operands);
    if (!insn.size) return false;
    emit_node(OP_ASM_FIXED, 0, insn.size, WIRE_NONE, WIRE_NONE, WIRE_NONE, (int32_t)insn.bits);
    return true;
}

static void synth_arm64_asm_registers(CfStr text, bool is_volatile) {
    size_t text_offset = (size_t)(text.ptr - g_cf.str_pool);
    AsmRegister regs[16];
    unsigned count = 0;
    for (unsigned group = 0; group < 2; group++) {
        bool output = group == 0;
        expect_tok(TOK_COLON, output ? "':' before assembly outputs" : "':' before assembly inputs");
        while (peek_kind() != TOK_COLON && peek_kind() != TOK_RPAREN) {
            if (count == sizeof(regs) / sizeof(*regs))
                cf_die((int)cur_line(), "too many inline assembly registers");
            CfStr name = {0};
            if (peek_kind() == TOK_LBRACK) {
                cf_token_pos++;
                if (peek_kind() != TOK_IDENT) cf_die((int)cur_line(), "expected assembly register name");
                name = tok_name(cur_tok());
                cf_token_pos++;
                for (unsigned i = 0; i < count; i++)
                    if (cf_str_eq(regs[i].name, name))
                        cf_die((int)cur_line(), "duplicate assembly register '%.*s'", CF_STR_FMT(name));
                expect_tok(TOK_RBRACK, "']' after assembly register name");
            }
            CfStr constraint = asm_string();
            bool valid = output ? cf_str_eq(constraint, CF_STR_LIT("=r")) ||
                                  cf_str_eq(constraint, CF_STR_LIT("=&r"))
                                : cf_str_eq(constraint, CF_STR_LIT("r"));
            if (!valid) cf_die((int)cur_line(), "unsupported ARM64 assembly operand constraint");
            expect_tok(TOK_LPAREN, "'(' before assembly operand");
            AsmRegister *reg = &regs[count++];
            *reg = (AsmRegister){.name = name, .wire = WIRE_NONE};
            CType type;
            if (output) {
                reg->target = synth_operand_lvalue();
                if (reg->target.kind == LV_NONE || reg->target.kind == LV_BITFIELD)
                    cf_die((int)cur_line(), "assembly output requires a writable lvalue");
                type = reg->target.type;
            } else {
                ExprVal input = synth_expr();
                reg->wire = input.wire;
                type = input.type;
            }
            if (type.ptr_depth || type.is_array || (type.base != TY_I64 && type.base != TY_U64))
                cf_die((int)cur_line(), "ARM64 assembly requires a 64-bit integer operand");
            expect_tok(TOK_RPAREN, "')' after assembly operand");
            if (peek_kind() != TOK_COMMA) break;
            cf_token_pos++;
            if (peek_kind() != TOK_STR && peek_kind() != TOK_LBRACK)
                cf_die((int)cur_line(), "expected an assembly operand after ','");
        }
    }
    bool memory_clobber = asm_clobbers();
    expect_tok(TOK_RPAREN, "')' after inline assembly");

    text.ptr = g_cf.str_pool + text_offset;
    for (CfStr instruction = asm_statement(&text); instruction.len; instruction = asm_statement(&text)) {
        CfStr mnemonic = asm_mnemonic(&instruction);
        const Arm64AsmOp *op = cf_arm64_asm_op(mnemonic);
        if (!op) {
            if (!asm_fixed_instruction(mnemonic, instruction))
                cf_die((int)cur_line(), "unsupported ARM64 assembly instruction '%.*s'", CF_STR_FMT(mnemonic));
            continue;
        }
        AsmRegister *dest = asm_register(&instruction, regs, count);
        asm_comma(&instruction);
        AsmRegister *lhs = asm_register(&instruction, regs, count);
        AsmRegister *rhs = NULL;
        if (!op->unary) {
            asm_comma(&instruction);
            rhs = asm_register(&instruction, regs, count);
        }
        asm_skip_space(&instruction);
        if (instruction.len) cf_die((int)cur_line(), "unexpected text after assembly operand");
        if (!dest->target.kind || lhs->wire == WIRE_NONE || (rhs && rhs->wire == WIRE_NONE))
            cf_die((int)cur_line(), "invalid assembly register use");
        dest->wire = emit_node(OP_ARM64_ASM_REG, FLAG_PURE, 0, lhs->wire,
                               rhs ? rhs->wire : WIRE_NONE, WIRE_NONE, (int32_t)op->bits);
        if (is_volatile) asm_emit_barrier(dest->wire);
    }
    for (unsigned i = 0; i < count; i++) {
        const AsmRegister *reg = &regs[i];
        if (!reg->target.kind) continue;
        if (reg->wire == WIRE_NONE) cf_die((int)cur_line(), "assembly output was not assigned");
        if (reg->target.kind == LV_FLOP) write_flop((uint16_t)reg->target.slot, reg->wire);
        else emit_mem_store(reg->target, reg->wire);
    }
    if (memory_clobber) asm_emit_barrier(WIRE_NONE);
}

static void synth_fixed_asm(CfStr text) {
    CfStr instruction = asm_statement(&text);
    bool empty = !instruction.len;
    for (; instruction.len; instruction = asm_statement(&text)) {
        CfStr operands = instruction;
        CfStr mnemonic = asm_mnemonic(&operands);
        if (!asm_fixed_instruction(mnemonic, operands))
            cf_die((int)cur_line(), "unsupported inline assembly '%.*s'", CF_STR_FMT(instruction));
    }
    bool memory_clobber = false;
    if (peek_kind() == TOK_COLON) {
        cf_token_pos++;
        expect_tok(TOK_COLON, "':' after empty assembly outputs");
        if (empty && peek_kind() == TOK_STR) {
            for (;;) {
                if (!cf_str_eq(asm_string(), CF_STR_LIT("r")))
                    cf_die((int)cur_line(), "only register inputs are supported in an assembly barrier");
                expect_tok(TOK_LPAREN, "'(' before assembly input");
                ExprVal value = synth_expr();
                expect_tok(TOK_RPAREN, "')' after assembly input");
                asm_emit_barrier(value.wire);
                if (peek_kind() != TOK_COMMA) break;
                cf_token_pos++;
            }
        }
        memory_clobber = asm_clobbers();
    }
    expect_tok(TOK_RPAREN, "')' after inline assembly");
    if (empty || memory_clobber) asm_emit_barrier(WIRE_NONE);
}

static void synth_inline_asm(void) {
    if (g_cf.cli_flags & CLI_VERILOG) cf_die((int)cur_line(), "inline assembly requires a software target");
    cf_token_pos++;
    bool is_volatile = peek_kind() == TOK_KW_VOLATILE ||
        tok_is_ident_eq(cur_tok(), CF_STR_LIT("__volatile__")) ||
        tok_is_ident_eq(cur_tok(), CF_STR_LIT("__volatile"));
    if (is_volatile) cf_token_pos++;
    expect_tok(TOK_LPAREN, "'(' before inline assembly");
    CfStr text = asm_string();
    bool has_registers = false;
    if (g_cf.target_arch == ARCH_ARM64) {
        CfStr remaining = text;
        for (CfStr instruction = asm_statement(&remaining); instruction.len;
             instruction = asm_statement(&remaining)) {
            if (cf_arm64_asm_op(asm_mnemonic(&instruction))) {
                has_registers = true;
                break;
            }
        }
    }
    if (has_registers)
        synth_arm64_asm_registers(text, is_volatile);
    else
        synth_fixed_asm(text);
    expect_tok(TOK_SEMI, "';' after inline assembly");
}
