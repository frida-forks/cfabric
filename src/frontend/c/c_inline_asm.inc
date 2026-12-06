/* Inline assembly is parsed here and encoded by the target emitter. */
typedef struct {
    CfStr name;
    LVal target;
    uint16_t wire;
} AsmRegister;

static bool asm_space(char c) {
    return c == ' ' || c == '\t' || c == '\r' || c == '\v' || c == '\f';
}

static void asm_skip_space(CfStr *text) {
    while (text->len && asm_space(*text->ptr)) {
        text->ptr++;
        text->len--;
    }
}

static bool asm_take(CfStr *text, CfStr prefix) {
    if (text->len < prefix.len || memcmp(text->ptr, prefix.ptr, prefix.len)) return false;
    text->ptr += prefix.len;
    text->len -= prefix.len;
    return true;
}

static CfStr asm_statement(CfStr *text) {
    while (text->len) {
        size_t length = 0;
        while (length < text->len && text->ptr[length] != '\n' && text->ptr[length] != ';') length++;
        CfStr statement = cf_str(text->ptr, length);
        size_t skip = length + (length < text->len);
        text->ptr += skip;
        text->len -= skip;
        asm_skip_space(&statement);
        while (statement.len && asm_space(statement.ptr[statement.len - 1])) statement.len--;
        if (statement.len) return statement;
    }
    return CF_STR_LIT("");
}

static CfStr asm_mnemonic(CfStr *statement) {
    size_t length = 0;
    while (length < statement->len && !asm_space(statement->ptr[length])) length++;
    CfStr mnemonic = cf_str(statement->ptr, length);
    statement->ptr += length;
    statement->len -= length;
    asm_skip_space(statement);
    return mnemonic;
}

typedef struct {
    CfStr mnemonic;
    uint32_t bits;  /* destination and source registers are filled by code generation */
    bool unary;
} Arm64AsmOp;

static const Arm64AsmOp *arm64_asm_op(CfStr mnemonic) {
    static const Arm64AsmOp ops[] = {
        { CF_STR_INIT("mov"), 0xAA0003E0u, true },
        { CF_STR_INIT("mvn"), 0xAA2003E0u, true },
        { CF_STR_INIT("neg"), 0xCB0003E0u, true },
        { CF_STR_INIT("add"), 0x8B000000u, false },
        { CF_STR_INIT("sub"), 0xCB000000u, false },
        { CF_STR_INIT("mul"), 0x9B007C00u, false },
        { CF_STR_INIT("smulh"), 0x9B407C00u, false },
        { CF_STR_INIT("umulh"), 0x9BC07C00u, false },
        { CF_STR_INIT("and"), 0x8A000000u, false },
        { CF_STR_INIT("orr"), 0xAA000000u, false },
        { CF_STR_INIT("eor"), 0xCA000000u, false },
        { CF_STR_INIT("lsl"), 0x9AC02000u, false },
        { CF_STR_INIT("lsr"), 0x9AC02400u, false },
        { CF_STR_INIT("asr"), 0x9AC02800u, false },
        { CF_STR_INIT("udiv"), 0x9AC00800u, false },
        { CF_STR_INIT("sdiv"), 0x9AC00C00u, false },
    };
    for (size_t i = 0; i < sizeof(ops) / sizeof(*ops); i++)
        if (cf_str_eq(mnemonic, ops[i].mnemonic)) return &ops[i];
    return NULL;
}

static bool asm_digit(CfStr text) {
    return text.len && *text.ptr >= '0' && *text.ptr <= '9';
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

static bool asm_fixed_instruction(CfStr mnemonic, CfStr operands);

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
        const Arm64AsmOp *op = arm64_asm_op(mnemonic);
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

static bool asm_fixed_instruction(CfStr mnemonic, CfStr operands) {
    if (g_cf.target_arch == ARCH_ARM64 && cf_str_eq(mnemonic, CF_STR_LIT("brk"))) {
        asm_take(&operands, CF_STR_LIT("#"));
        asm_skip_space(&operands);
        if (!asm_digit(operands)) return false;
        char *end;
        unsigned long value = strtoul(operands.ptr, &end, 0);
        if (end != operands.ptr + operands.len || value > UINT16_MAX) return false;
        emit_node(OP_BREAKPOINT, 0, 0, WIRE_NONE, WIRE_NONE, WIRE_NONE, (int32_t)value);
        return true;
    }
    if (g_cf.target_arch == ARCH_ARM64 &&
        (cf_str_eq(mnemonic, CF_STR_LIT("dmb")) || cf_str_eq(mnemonic, CF_STR_LIT("dsb")))) {
        static const CfStr domains[16] = {
            [1] = CF_STR_INIT("oshld"), [2] = CF_STR_INIT("oshst"), [3] = CF_STR_INIT("osh"),
            [5] = CF_STR_INIT("nshld"), [6] = CF_STR_INIT("nshst"), [7] = CF_STR_INIT("nsh"),
            [9] = CF_STR_INIT("ishld"), [10] = CF_STR_INIT("ishst"), [11] = CF_STR_INIT("ish"),
            [13] = CF_STR_INIT("ld"), [14] = CF_STR_INIT("st"), [15] = CF_STR_INIT("sy"),
        };
        for (unsigned i = 1; i < 16; i++) {
            if (operands.len && cf_str_eq(operands, domains[i])) {
                uint32_t code = cf_str_eq(mnemonic, CF_STR_LIT("dmb")) ? 0xD50330BFu : 0xD503309Fu;
                emit_node(OP_ASM_FIXED, 0, 4, WIRE_NONE, WIRE_NONE, WIRE_NONE, (int32_t)(code | (i << 8)));
                return true;
            }
        }
        return false;
    }
    if (g_cf.target_arch == ARCH_ARM64 && cf_str_eq(mnemonic, CF_STR_LIT("isb")) &&
        (!operands.len || cf_str_eq(operands, CF_STR_LIT("sy")))) {
        emit_node(OP_ASM_FIXED, 0, 4, WIRE_NONE, WIRE_NONE, WIRE_NONE, (int32_t)0xD5033FDFu);
        return true;
    }
    if (operands.len) return false;
    if ((g_cf.target_arch == ARCH_X64 && cf_str_eq(mnemonic, CF_STR_LIT("int3"))) ||
        (g_cf.target_arch == ARCH_RV64 && cf_str_eq(mnemonic, CF_STR_LIT("ebreak")))) {
        emit_node(OP_BREAKPOINT, 0, 0, WIRE_NONE, WIRE_NONE, WIRE_NONE, 0);
        return true;
    }
    static const struct {
        CfStr mnemonic;
        uint32_t bits;
        uint8_t arch, size;
    } ops[] = {
        { CF_STR_INIT("nop"), 0xD503201Fu, ARCH_ARM64, 4 },
        { CF_STR_INIT("yield"), 0xD503203Fu, ARCH_ARM64, 4 },
        { CF_STR_INIT("wfe"), 0xD503205Fu, ARCH_ARM64, 4 },
        { CF_STR_INIT("wfi"), 0xD503207Fu, ARCH_ARM64, 4 },
        { CF_STR_INIT("sev"), 0xD503209Fu, ARCH_ARM64, 4 },
        { CF_STR_INIT("sevl"), 0xD50320BFu, ARCH_ARM64, 4 },
        { CF_STR_INIT("nop"), 0x90u, ARCH_X64, 1 },
        { CF_STR_INIT("pause"), 0x90F3u, ARCH_X64, 2 },
        { CF_STR_INIT("lfence"), 0xE8AE0Fu, ARCH_X64, 3 },
        { CF_STR_INIT("mfence"), 0xF0AE0Fu, ARCH_X64, 3 },
        { CF_STR_INIT("sfence"), 0xF8AE0Fu, ARCH_X64, 3 },
        { CF_STR_INIT("nop"), 0x00000013u, ARCH_RV64, 4 },
        { CF_STR_INIT("fence"), 0x0FF0000Fu, ARCH_RV64, 4 },
    };
    for (size_t i = 0; i < sizeof(ops) / sizeof(*ops); i++) {
        if (ops[i].arch != g_cf.target_arch || !cf_str_eq(mnemonic, ops[i].mnemonic)) continue;
        emit_node(OP_ASM_FIXED, 0, ops[i].size, WIRE_NONE, WIRE_NONE, WIRE_NONE, (int32_t)ops[i].bits);
        return true;
    }
    return false;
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
            if (arm64_asm_op(asm_mnemonic(&instruction))) {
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
