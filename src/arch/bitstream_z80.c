/* ============================================================================
 * CFabric — Zilog Z80 bitstream emitter (Milestone 2: calls, memory, 16-bit ALU)
 *
 * Register & frame model:
 *   IX: frame pointer (locals at IX - 2*(slot+1), args at IX + 4 + 2*idx)
 *   HL: primary 16-bit accumulator / return value
 *   DE: secondary 16-bit operand
 *   BC: scratch / loop counter
 *   SP: hardware stack pointer
 *
 * Code base address for CP/M .COM is 0x0100 + 12 (stub) = 0x010C.
 * ============================================================================ */
#include "cfabric_ir.h"
#include "z80_enc.h"

#include <stdlib.h>
#include <string.h>

#define Z80_CODE_BASE 0x010Cu

typedef struct {
    uint32_t off;     /* offset of 16-bit address immediate in g_cf.jit_buf */
    uint32_t target;  /* label id or core id */
    uint8_t  kind;    /* 0 = local label, 1 = core call */
} Z80Fixup;

typedef struct {
    uint16_t wire;
    uint8_t  idx;
} Z80Arg;

static Z80Buf   s_b;
static uint16_t s_code_base = 0x010Cu;
static uint32_t s_lbl[MAX_LABELS];
static Z80Fixup s_fix[MAX_FIXUPS];
static uint32_t s_fix_cnt;
static Z80Fixup s_core_fix[MAX_FIXUPS];
static uint32_t s_core_fix_cnt;
static Z80Arg   s_args[MAX_CALL_ARGS];
static int      s_argc;
static uint16_t s_frame_bytes;

static void z80_add_fixup(uint32_t off, uint32_t target, uint8_t kind) {
    if (kind == 1u || kind == 2u) {
        if (s_core_fix_cnt >= MAX_FIXUPS) cf_die(0, "Z80: too many core/str fixups");
        s_core_fix[s_core_fix_cnt++] = (Z80Fixup){ off, target, kind };
        return;
    }
    if (s_fix_cnt >= MAX_FIXUPS) cf_die(0, "Z80: too many fixups");
    s_fix[s_fix_cnt++] = (Z80Fixup){ off, target, kind };
}

static int8_t z80_slot_disp(uint16_t spill_idx) {
    int32_t disp = -2 * ((int32_t)spill_idx + 1);
    if (disp < -128 || disp > 127) cf_die(0, "Z80: stack frame > 128 bytes");
    return (int8_t)disp;
}

static void z80_load_slot_hl(uint16_t spill_idx) {
    int8_t d = z80_slot_disp(spill_idx);
    z80_ld_r_ixd(&s_b, Z80_R_L, d);
    z80_ld_r_ixd(&s_b, Z80_R_H, (int8_t)(d + 1));
}

static void z80_store_hl_slot(uint16_t spill_idx) {
    int8_t d = z80_slot_disp(spill_idx);
    z80_ld_ixd_r(&s_b, d, Z80_R_L);
    z80_ld_ixd_r(&s_b, (int8_t)(d + 1), Z80_R_H);
}

static void z80_load_slot_de(uint16_t spill_idx) {
    int8_t d = z80_slot_disp(spill_idx);
    z80_ld_r_ixd(&s_b, Z80_R_E, d);
    z80_ld_r_ixd(&s_b, Z80_R_D, (int8_t)(d + 1));
}

/* Emit inline 16-bit multiply: HL = HL * DE (uses BC) */
static void z80_emit_mul16(void) {
    /* BC = HL; HL = 0; loop 16 times */
    z80_ld_r_r(&s_b, Z80_R_B, Z80_R_H);
    z80_ld_r_r(&s_b, Z80_R_C, Z80_R_L);
    z80_ld_rr_nn(&s_b, Z80_RP_HL, 0u);
    z80_ld_r_n(&s_b, Z80_R_A, 16u);
    uint32_t loop = s_b.off;
    z80_add_hl_rr(&s_b, Z80_RP_HL);     /* HL <<= 1 */
    z80_sla_r(&s_b, Z80_R_C);           /* BC <<= 1 */
    z80_rl_r(&s_b, Z80_R_B);
    z80_jr_cc(&s_b, Z80_CC_NC, 1);      /* skip ADD HL, DE if carry=0 */
    z80_add_hl_rr(&s_b, Z80_RP_DE);
    z80_dec_r(&s_b, Z80_R_A);
    z80_jr_cc(&s_b, Z80_CC_NZ, (int8_t)(loop - (s_b.off + 2u)));
}

/* Emit inline 16-bit unsigned divide: HL = HL / DE, DE = HL % DE */
static void z80_emit_udiv16(void) {
    /* BC = dividend (HL), HL = remainder (0), A = 16 */
    z80_ld_r_r(&s_b, Z80_R_B, Z80_R_H);
    z80_ld_r_r(&s_b, Z80_R_C, Z80_R_L);
    z80_ld_rr_nn(&s_b, Z80_RP_HL, 0u);
    z80_ld_r_n(&s_b, Z80_R_A, 16u);
    uint32_t loop = s_b.off;
    z80_sla_r(&s_b, Z80_R_C);
    z80_rl_r(&s_b, Z80_R_B);
    z80_adc_hl_rr(&s_b, Z80_RP_HL);     /* HL = (HL << 1) | carry */
    z80_or_r(&s_b, Z80_R_A);            /* clear carry (A > 0 so A|A=A, C=0) */
    z80_sbc_hl_rr(&s_b, Z80_RP_DE);     /* HL -= DE */
    z80_jr_cc(&s_b, Z80_CC_NC, 3);      /* if HL >= 0, keep and set bit 0 of C */
    z80_add_hl_rr(&s_b, Z80_RP_DE);     /* else restore HL */
    z80_jr(&s_b, 1);
    z80_inc_r(&s_b, Z80_R_C);           /* set bit 0 of quotient */
    z80_dec_r(&s_b, Z80_R_A);
    z80_jr_cc(&s_b, Z80_CC_NZ, (int8_t)(loop - (s_b.off + 2u)));
    /* Move remainder to DE, quotient (BC) to HL */
    z80_ex_de_hl(&s_b);
    z80_ld_r_r(&s_b, Z80_R_H, Z80_R_B);
    z80_ld_r_r(&s_b, Z80_R_L, Z80_R_C);
}

static void z80_prepare_cmp(uint8_t cc) {
    bool is_signed = (cc == CC_LT || cc == CC_LE || cc == CC_GT || cc == CC_GE);
    if (is_signed) {
        /* Flip sign bits so signed order matches unsigned order. */
        z80_ld_r_r(&s_b, Z80_R_A, Z80_R_H);
        z80_xor_n(&s_b, 0x80u);
        z80_ld_r_r(&s_b, Z80_R_H, Z80_R_A);
        z80_ld_r_r(&s_b, Z80_R_A, Z80_R_D);
        z80_xor_n(&s_b, 0x80u);
        z80_ld_r_r(&s_b, Z80_R_D, Z80_R_A);
    }
    z80_or_r(&s_b, Z80_R_A);
    z80_sbc_hl_rr(&s_b, Z80_RP_DE);
}

static void z80_emit_core(IPCore *core) {
    core->jit_offset = s_b.off;
    s_fix_cnt = 0;
    s_argc = 0;
    memset(s_lbl, 0, sizeof(s_lbl));

    /* Prologue: PUSH IX; LD IX, 0; ADD IX, SP; allocate locals */
    z80_push_ix(&s_b);
    z80_ld_ix_nn(&s_b, 0u);
    z80_add_ix_sp(&s_b);

    s_frame_bytes = (uint16_t)((core->num_extra_flops + 32u) * 2u);
    if (s_frame_bytes > 0) {
        z80_ld_rr_nn(&s_b, Z80_RP_HL, (uint16_t)(0u - s_frame_bytes));
        z80_add_hl_rr(&s_b, Z80_RP_SP);
        z80_ld_sp_hl(&s_b);
    }

    /* Copy incoming stack args (at IX+4, IX+6, ...) into param slots if any */
    for (uint16_t p = 0; p < core->num_params; p++) {
        int8_t arg_d = (int8_t)(4 + 2 * (int)p);
        z80_ld_r_ixd(&s_b, Z80_R_L, arg_d);
        z80_ld_r_ixd(&s_b, Z80_R_H, (int8_t)(arg_d + 1));
        z80_store_hl_slot(core->slots[p].spill_idx);
    }

    for (uint32_t i = core->start_node; i < core->end_node; i++) {
        const Node *n = &g_cf.nodes[i];
        if (n->flags & FLAG_DEAD) continue;
        uint16_t dst_slot = (uint16_t)(core->num_extra_flops + n->next);
        switch (n->op) {
        case OP_NOP:
            break;
        case OP_LABEL:
            if ((uint32_t)n->imm < MAX_LABELS) s_lbl[n->imm] = s_b.off;
            break;
        case OP_CONST:
            z80_ld_rr_nn(&s_b, Z80_RP_HL, (uint16_t)g_cf.consts[n->imm]);
            z80_store_hl_slot(dst_slot);
            break;
        case OP_FFLOP_RD:
            z80_load_slot_hl(core->slots[n->imm].spill_idx);
            z80_store_hl_slot(dst_slot);
            break;
        case OP_FFLOP_WR:
            z80_load_slot_hl((uint16_t)(core->num_extra_flops + g_cf.nodes[n->in0].next));
            z80_store_hl_slot(core->slots[n->imm].spill_idx);
            break;
        case OP_UXTB:
            z80_load_slot_hl((uint16_t)(core->num_extra_flops + g_cf.nodes[n->in0].next));
            z80_ld_r_n(&s_b, Z80_R_H, 0u);
            z80_store_hl_slot(dst_slot);
            break;
        case OP_COPY:
        case OP_SXTW:
            z80_load_slot_hl((uint16_t)(core->num_extra_flops + g_cf.nodes[n->in0].next));
            z80_store_hl_slot(dst_slot);
            break;
        case OP_ADD_IMM:
            z80_load_slot_hl((uint16_t)(core->num_extra_flops + g_cf.nodes[n->in0].next));
            z80_ld_rr_nn(&s_b, Z80_RP_DE, (uint16_t)n->imm);
            z80_add_hl_rr(&s_b, Z80_RP_DE);
            z80_store_hl_slot(dst_slot);
            break;
        case OP_ADD:
            z80_load_slot_hl((uint16_t)(core->num_extra_flops + g_cf.nodes[n->in0].next));
            z80_load_slot_de((uint16_t)(core->num_extra_flops + g_cf.nodes[n->in1].next));
            z80_add_hl_rr(&s_b, Z80_RP_DE);
            z80_store_hl_slot(dst_slot);
            break;
        case OP_SUB_IMM:
            z80_load_slot_hl((uint16_t)(core->num_extra_flops + g_cf.nodes[n->in0].next));
            z80_ld_rr_nn(&s_b, Z80_RP_DE, (uint16_t)n->imm);
            z80_or_r(&s_b, Z80_R_A);
            z80_sbc_hl_rr(&s_b, Z80_RP_DE);
            z80_store_hl_slot(dst_slot);
            break;
        case OP_SUB:
            z80_load_slot_hl((uint16_t)(core->num_extra_flops + g_cf.nodes[n->in0].next));
            z80_load_slot_de((uint16_t)(core->num_extra_flops + g_cf.nodes[n->in1].next));
            z80_or_r(&s_b, Z80_R_A);
            z80_sbc_hl_rr(&s_b, Z80_RP_DE);
            z80_store_hl_slot(dst_slot);
            break;
        case OP_MUL:
            z80_load_slot_hl((uint16_t)(core->num_extra_flops + g_cf.nodes[n->in0].next));
            z80_load_slot_de((uint16_t)(core->num_extra_flops + g_cf.nodes[n->in1].next));
            z80_emit_mul16();
            z80_store_hl_slot(dst_slot);
            break;
        case OP_SDIV:
        case OP_UDIV:
            z80_load_slot_hl((uint16_t)(core->num_extra_flops + g_cf.nodes[n->in0].next));
            z80_load_slot_de((uint16_t)(core->num_extra_flops + g_cf.nodes[n->in1].next));
            z80_emit_udiv16();
            z80_store_hl_slot(dst_slot);
            break;
        case OP_SMOD:
        case OP_UMOD:
            z80_load_slot_hl((uint16_t)(core->num_extra_flops + g_cf.nodes[n->in0].next));
            z80_load_slot_de((uint16_t)(core->num_extra_flops + g_cf.nodes[n->in1].next));
            z80_emit_udiv16();
            z80_ex_de_hl(&s_b);
            z80_store_hl_slot(dst_slot);
            break;
        case OP_SHL_IMM:
        case OP_LSR_IMM:
        case OP_ASR_IMM: {
            z80_load_slot_hl((uint16_t)(core->num_extra_flops + g_cf.nodes[n->in0].next));
            uint8_t sh = (uint8_t)(n->aux & 0x1fu);
            for (uint8_t s = 0; s < sh; s++) {
                if (n->op == OP_SHL_IMM) {
                    z80_add_hl_rr(&s_b, Z80_RP_HL);
                } else if (n->op == OP_LSR_IMM) {
                    z80_srl_r(&s_b, Z80_R_H);
                    z80_rr_r(&s_b, Z80_R_L);
                } else {
                    z80_sra_r(&s_b, Z80_R_H);
                    z80_rr_r(&s_b, Z80_R_L);
                }
            }
            z80_store_hl_slot(dst_slot);
            break;
        }
        case OP_SHL:
        case OP_LSR:
        case OP_ASR: {
            z80_load_slot_hl((uint16_t)(core->num_extra_flops + g_cf.nodes[n->in0].next));
            z80_load_slot_de((uint16_t)(core->num_extra_flops + g_cf.nodes[n->in1].next));
            z80_ld_r_r(&s_b, Z80_R_A, Z80_R_E);
            z80_and_n(&s_b, 0x0fu);
            z80_jr_cc(&s_b, Z80_CC_Z, 8); /* skip if shift == 0 */
            z80_ld_r_r(&s_b, Z80_R_B, Z80_R_A);
            uint32_t sloop = s_b.off;
            if (n->op == OP_SHL) {
                z80_add_hl_rr(&s_b, Z80_RP_HL);
            } else if (n->op == OP_LSR) {
                z80_srl_r(&s_b, Z80_R_H);
                z80_rr_r(&s_b, Z80_R_L);
            } else {
                z80_sra_r(&s_b, Z80_R_H);
                z80_rr_r(&s_b, Z80_R_L);
            }
            z80_dec_r(&s_b, Z80_R_B);
            z80_jr_cc(&s_b, Z80_CC_NZ, (int8_t)(sloop - (s_b.off + 2u)));
            z80_store_hl_slot(dst_slot);
            break;
        }
        case OP_DSP_ADD_SHL: {
            z80_load_slot_hl((uint16_t)(core->num_extra_flops + g_cf.nodes[n->in1].next));
            uint8_t sh = (uint8_t)(n->aux & 0x0fu);
            for (uint8_t s = 0; s < sh; s++) z80_add_hl_rr(&s_b, Z80_RP_HL);
            z80_load_slot_de((uint16_t)(core->num_extra_flops + g_cf.nodes[n->in0].next));
            z80_add_hl_rr(&s_b, Z80_RP_DE);
            z80_store_hl_slot(dst_slot);
            break;
        }
        case OP_AND_IMM:
            z80_load_slot_hl((uint16_t)(core->num_extra_flops + g_cf.nodes[n->in0].next));
            z80_ld_rr_nn(&s_b, Z80_RP_DE, (uint16_t)g_cf.consts[n->imm]);
            z80_ld_r_r(&s_b, Z80_R_A, Z80_R_L); z80_and_r(&s_b, Z80_R_E); z80_ld_r_r(&s_b, Z80_R_L, Z80_R_A);
            z80_ld_r_r(&s_b, Z80_R_A, Z80_R_H); z80_and_r(&s_b, Z80_R_D); z80_ld_r_r(&s_b, Z80_R_H, Z80_R_A);
            z80_store_hl_slot(dst_slot);
            break;
        case OP_AND:
            z80_load_slot_hl((uint16_t)(core->num_extra_flops + g_cf.nodes[n->in0].next));
            z80_load_slot_de((uint16_t)(core->num_extra_flops + g_cf.nodes[n->in1].next));
            z80_ld_r_r(&s_b, Z80_R_A, Z80_R_L); z80_and_r(&s_b, Z80_R_E); z80_ld_r_r(&s_b, Z80_R_L, Z80_R_A);
            z80_ld_r_r(&s_b, Z80_R_A, Z80_R_H); z80_and_r(&s_b, Z80_R_D); z80_ld_r_r(&s_b, Z80_R_H, Z80_R_A);
            z80_store_hl_slot(dst_slot);
            break;
        case OP_OR:
            z80_load_slot_hl((uint16_t)(core->num_extra_flops + g_cf.nodes[n->in0].next));
            z80_load_slot_de((uint16_t)(core->num_extra_flops + g_cf.nodes[n->in1].next));
            z80_ld_r_r(&s_b, Z80_R_A, Z80_R_L); z80_or_r(&s_b, Z80_R_E); z80_ld_r_r(&s_b, Z80_R_L, Z80_R_A);
            z80_ld_r_r(&s_b, Z80_R_A, Z80_R_H); z80_or_r(&s_b, Z80_R_D); z80_ld_r_r(&s_b, Z80_R_H, Z80_R_A);
            z80_store_hl_slot(dst_slot);
            break;
        case OP_XOR:
            z80_load_slot_hl((uint16_t)(core->num_extra_flops + g_cf.nodes[n->in0].next));
            z80_load_slot_de((uint16_t)(core->num_extra_flops + g_cf.nodes[n->in1].next));
            z80_ld_r_r(&s_b, Z80_R_A, Z80_R_L); z80_xor_r(&s_b, Z80_R_E); z80_ld_r_r(&s_b, Z80_R_L, Z80_R_A);
            z80_ld_r_r(&s_b, Z80_R_A, Z80_R_H); z80_xor_r(&s_b, Z80_R_D); z80_ld_r_r(&s_b, Z80_R_H, Z80_R_A);
            z80_store_hl_slot(dst_slot);
            break;
        case OP_NEG:
            z80_ld_rr_nn(&s_b, Z80_RP_HL, 0u);
            z80_load_slot_de((uint16_t)(core->num_extra_flops + g_cf.nodes[n->in0].next));
            z80_or_r(&s_b, Z80_R_A);
            z80_sbc_hl_rr(&s_b, Z80_RP_DE);
            z80_store_hl_slot(dst_slot);
            break;
        case OP_MUX: {
            z80_load_slot_hl((uint16_t)(core->num_extra_flops + g_cf.nodes[n->in2].next));
            z80_ld_r_r(&s_b, Z80_R_A, Z80_R_H);
            z80_or_r(&s_b, Z80_R_L);
            z80_load_slot_hl((uint16_t)(core->num_extra_flops + g_cf.nodes[n->in0].next));
            z80_jr_cc(&s_b, Z80_CC_NZ, 6);
            z80_load_slot_hl((uint16_t)(core->num_extra_flops + g_cf.nodes[n->in1].next));
            z80_store_hl_slot(dst_slot);
            break;
        }
        case OP_MUX_CMP_IMM: {
            z80_load_slot_hl((uint16_t)(core->num_extra_flops + g_cf.nodes[n->in2].next));
            z80_ld_rr_nn(&s_b, Z80_RP_DE, (uint16_t)(int16_t)n->imm);
            z80_prepare_cmp(n->aux);
            /* Evaluate condition -> A = 1 if true, 0 if false, then select in0 or in1 */
            z80_ld_r_n(&s_b, Z80_R_A, 1u);
            if (n->aux == CC_EQ)      { z80_jr_cc(&s_b, Z80_CC_Z, 2); }
            else if (n->aux == CC_NE) { z80_jr_cc(&s_b, Z80_CC_NZ, 2); }
            else if (n->aux == CC_GE) { z80_jr_cc(&s_b, Z80_CC_NC, 2); }
            else if (n->aux == CC_LE) { z80_jr_cc(&s_b, Z80_CC_C, 4); z80_jr_cc(&s_b, Z80_CC_Z, 2); }
            else if (n->aux == CC_GT) { z80_jr_cc(&s_b, Z80_CC_C, 2); z80_jr_cc(&s_b, Z80_CC_NZ, 2); z80_xor_r(&s_b, Z80_R_A); }
            else                      { z80_jr_cc(&s_b, Z80_CC_C, 2); }
            if (n->aux != CC_GT) z80_xor_r(&s_b, Z80_R_A);
            z80_or_r(&s_b, Z80_R_A);
            z80_load_slot_hl((uint16_t)(core->num_extra_flops + g_cf.nodes[n->in0].next));
            z80_jr_cc(&s_b, Z80_CC_NZ, 6);
            z80_load_slot_hl((uint16_t)(core->num_extra_flops + g_cf.nodes[n->in1].next));
            z80_store_hl_slot(dst_slot);
            break;
        }
        case OP_CMP: {
            z80_load_slot_hl((uint16_t)(core->num_extra_flops + g_cf.nodes[n->in0].next));
            z80_load_slot_de((uint16_t)(core->num_extra_flops + g_cf.nodes[n->in1].next));
            z80_prepare_cmp(n->aux);
            z80_ld_rr_nn(&s_b, Z80_RP_HL, 1u);
            if (n->aux == CC_EQ) {
                z80_jr_cc(&s_b, Z80_CC_Z, 3);
            } else if (n->aux == CC_NE) {
                z80_jr_cc(&s_b, Z80_CC_NZ, 3);
            } else if (n->aux == CC_GE) {
                z80_jr_cc(&s_b, Z80_CC_NC, 3);
            } else if (n->aux == CC_LE) {
                z80_jr_cc(&s_b, Z80_CC_C, 5);
                z80_jr_cc(&s_b, Z80_CC_Z, 3);
            } else if (n->aux == CC_GT) {
                z80_jr_cc(&s_b, Z80_CC_C, 2);
                z80_jr_cc(&s_b, Z80_CC_NZ, 3);
            } else {
                z80_jr_cc(&s_b, Z80_CC_C, 3);
            }
            z80_ld_rr_nn(&s_b, Z80_RP_HL, 0u);
            z80_store_hl_slot(dst_slot);
            break;
        }
        case OP_MEM_LD: {
            z80_load_slot_hl((uint16_t)(core->num_extra_flops + g_cf.nodes[n->in0].next));
            if (n->in1 != 0xffffu) {
                z80_load_slot_de((uint16_t)(core->num_extra_flops + g_cf.nodes[n->in1].next));
                uint8_t sc = (uint8_t)((n->aux >> 4) & 3u);
                if (sc > 0) {
                    z80_ex_de_hl(&s_b);
                    for (uint8_t s = 0; s < sc; s++) z80_add_hl_rr(&s_b, Z80_RP_HL);
                    z80_ex_de_hl(&s_b);
                }
                z80_add_hl_rr(&s_b, Z80_RP_DE);
            }
            if (n->imm != 0) {
                z80_ld_rr_nn(&s_b, Z80_RP_DE, (uint16_t)n->imm);
                z80_add_hl_rr(&s_b, Z80_RP_DE);
            }
            uint8_t mk = (uint8_t)(n->aux & 0x0fu);
            if (mk == MEM_I8 || mk == MEM_U8) {
                z80_ld_r_r(&s_b, Z80_R_L, Z80_R_HL_IND);
                z80_ld_r_n(&s_b, Z80_R_H, 0u);
            } else {
                z80_ld_r_r(&s_b, Z80_R_E, Z80_R_HL_IND);
                z80_inc_rr(&s_b, Z80_RP_HL);
                z80_ld_r_r(&s_b, Z80_R_D, Z80_R_HL_IND);
                z80_ex_de_hl(&s_b);
            }
            z80_store_hl_slot(dst_slot);
            break;
        }
        case OP_MEM_ST: {
            z80_load_slot_hl((uint16_t)(core->num_extra_flops + g_cf.nodes[n->in0].next));
            if (n->in1 != 0xffffu) {
                z80_load_slot_de((uint16_t)(core->num_extra_flops + g_cf.nodes[n->in1].next));
                uint8_t sc = (uint8_t)((n->aux >> 4) & 3u);
                if (sc > 0) {
                    z80_ex_de_hl(&s_b);
                    for (uint8_t s = 0; s < sc; s++) z80_add_hl_rr(&s_b, Z80_RP_HL);
                    z80_ex_de_hl(&s_b);
                }
                z80_add_hl_rr(&s_b, Z80_RP_DE);
            }
            if (n->imm != 0) {
                z80_ld_rr_nn(&s_b, Z80_RP_DE, (uint16_t)n->imm);
                z80_add_hl_rr(&s_b, Z80_RP_DE);
            }
            z80_load_slot_de((uint16_t)(core->num_extra_flops + g_cf.nodes[n->in2].next));
            uint8_t mk = (uint8_t)(n->aux & 0x0fu);
            z80_ld_r_r(&s_b, Z80_R_HL_IND, Z80_R_E);
            if (mk != MEM_I8 && mk != MEM_U8) {
                z80_inc_rr(&s_b, Z80_RP_HL);
                z80_ld_r_r(&s_b, Z80_R_HL_IND, Z80_R_D);
            }
            break;
        }
        case OP_ARG:
            if (s_argc >= MAX_CALL_ARGS) cf_die(0, "Z80: too many call arguments");
            s_args[s_argc++] = (Z80Arg){ n->in0, n->aux };
            break;
        case OP_CORE_CALL: {
            int argc = s_argc;
            for (int k = argc - 1; k >= 0; k--) {
                z80_load_slot_hl((uint16_t)(core->num_extra_flops + g_cf.nodes[s_args[k].wire].next));
                z80_push(&s_b, Z80_QQ_HL);
            }
            s_argc = 0;
            z80_call(&s_b, 0u);
            z80_add_fixup(s_b.off - 2u, (uint32_t)n->imm, 1u);
            if (argc > 0) {
                z80_ex_de_hl(&s_b);
                z80_ld_rr_nn(&s_b, Z80_RP_HL, (uint16_t)(argc * 2));
                z80_add_hl_rr(&s_b, Z80_RP_SP);
                z80_ld_sp_hl(&s_b);
                z80_ex_de_hl(&s_b);
            }
            if (n->reg != REG_NONE) z80_store_hl_slot(dst_slot);
            break;
        }
        case OP_STR_ADDR:
            z80_ld_rr_nn(&s_b, Z80_RP_HL, 0u);
            z80_add_fixup(s_b.off - 2u, (uint32_t)n->imm, 2u);
            z80_store_hl_slot(dst_slot);
            break;
        case OP_BR_CMP:
        case OP_BR_CMP_IMM: {
            z80_load_slot_hl((uint16_t)(core->num_extra_flops + g_cf.nodes[n->in0].next));
            if (n->op == OP_BR_CMP_IMM) {
                z80_ld_rr_nn(&s_b, Z80_RP_DE, (uint16_t)(int16_t)n->next);
            } else {
                z80_load_slot_de((uint16_t)(core->num_extra_flops + g_cf.nodes[n->in1].next));
            }
            z80_prepare_cmp(n->aux);
            if (n->aux == CC_EQ) {
                z80_jp_cc(&s_b, Z80_CC_Z, 0u);
            } else if (n->aux == CC_NE) {
                z80_jp_cc(&s_b, Z80_CC_NZ, 0u);
            } else if (n->aux == CC_GE) {
                z80_jp_cc(&s_b, Z80_CC_NC, 0u);
            } else if (n->aux == CC_LE) {
                z80_jp_cc(&s_b, Z80_CC_C, 0u);
                z80_add_fixup(s_b.off - 2u, (uint32_t)n->imm, 0u);
                z80_jp_cc(&s_b, Z80_CC_Z, 0u);
            } else if (n->aux == CC_GT) {
                z80_jr_cc(&s_b, Z80_CC_C, 5);
                z80_jr_cc(&s_b, Z80_CC_Z, 3);
                z80_jp(&s_b, 0u);
            } else {
                z80_jp_cc(&s_b, Z80_CC_C, 0u);
            }
            z80_add_fixup(s_b.off - 2u, (uint32_t)n->imm, 0u);
            break;
        }
        case OP_EXTERN_CALL: {
            if (s_argc == 2) {
                /* outp(port, val): LD C, port; LD A, val; OUT (C), A (0xED 0x79) */
                z80_load_slot_hl((uint16_t)(core->num_extra_flops + g_cf.nodes[s_args[0].wire].next));
                z80_ld_r_r(&s_b, Z80_R_C, Z80_R_L);
                z80_load_slot_hl((uint16_t)(core->num_extra_flops + g_cf.nodes[s_args[1].wire].next));
                z80_ld_r_r(&s_b, Z80_R_A, Z80_R_L);
                z80_emit8(&s_b, 0xedu);
                z80_emit8(&s_b, 0x79u);
            } else {
                if (s_argc > 0) {
                    z80_load_slot_hl((uint16_t)(core->num_extra_flops + g_cf.nodes[s_args[0].wire].next));
                }
                /* CP/M BDOS putchar: LD E, L; LD C, 2; CALL 0x0005 */
                z80_ld_r_r(&s_b, Z80_R_E, Z80_R_L);
                z80_ld_r_n(&s_b, Z80_R_C, 0x02u);
                z80_call(&s_b, 0x0005u);
            }
            s_argc = 0;
            if (n->reg != REG_NONE) z80_store_hl_slot(dst_slot);
            break;
        }
        case OP_JMP:
            z80_jp(&s_b, 0u);
            z80_add_fixup(s_b.off - 2u, (uint32_t)n->imm, 0u);
            break;
        case OP_BRNZ:
        case OP_BRZ:
            z80_load_slot_hl((uint16_t)(core->num_extra_flops + g_cf.nodes[n->in0].next));
            z80_ld_r_r(&s_b, Z80_R_A, Z80_R_H);
            z80_or_r(&s_b, Z80_R_L);
            z80_jp_cc(&s_b, (n->op == OP_BRNZ) ? Z80_CC_NZ : Z80_CC_Z, 0u);
            z80_add_fixup(s_b.off - 2u, (uint32_t)n->imm, 0u);
            break;
        case OP_RET:
            if (n->in0 != 0xffffu) {
                z80_load_slot_hl((uint16_t)(core->num_extra_flops + g_cf.nodes[n->in0].next));
            } else {
                z80_ld_rr_nn(&s_b, Z80_RP_HL, 0u);
            }
            z80_ld_sp_ix(&s_b);
            z80_pop_ix(&s_b);
            z80_ret(&s_b);
            break;
        default:
            cf_die(0, "Z80: unsupported IR op %u (%s)", (unsigned)n->op, cf_op_name(n->op));
        }
    }

    z80_ld_sp_ix(&s_b);
    z80_pop_ix(&s_b);
    z80_ret(&s_b);

    for (uint32_t f = 0; f < s_fix_cnt; f++) {
        uint16_t addr = (uint16_t)(s_code_base + s_lbl[s_fix[f].target]);
        s_b.buf[s_fix[f].off]     = (uint8_t)(addr & 0xffu);
        s_b.buf[s_fix[f].off + 1] = (uint8_t)((addr >> 8) & 0xffu);
    }
}

void cf_bitstream_emit_z80(void) {
    s_b.buf = g_cf.jit_buf;
    s_b.off = 0;
    s_b.cap = JIT_BUF_SIZE;
    s_code_base = g_cf.z80_code_base ? g_cf.z80_code_base : Z80_CODE_BASE;
    s_core_fix_cnt = 0;

    for (uint32_t c = 0; c < g_cf.core_count; c++) {
        z80_emit_core(&g_cf.cores[c]);
    }
    for (uint32_t f = 0; f < s_core_fix_cnt; f++) {
        uint16_t addr = (s_core_fix[f].kind == 1u)
            ? (uint16_t)(s_code_base + g_cf.cores[s_core_fix[f].target].jit_offset)
            : (uint16_t)(s_code_base + s_b.off + s_core_fix[f].target);
        s_b.buf[s_core_fix[f].off]     = (uint8_t)(addr & 0xffu);
        s_b.buf[s_core_fix[f].off + 1] = (uint8_t)((addr >> 8) & 0xffu);
    }
    g_cf.jit_len = s_b.off;
}
