/* ============================================================================
 * CFabric — Zilog Z80 instruction encoder
 * ============================================================================ */
#ifndef CF_Z80_ENC_H
#define CF_Z80_ENC_H

#include <stdint.h>
#include <stddef.h>

/* 8-bit register encodings (bits 0..2 / 3..5) */
typedef enum {
    Z80_R_B = 0,
    Z80_R_C = 1,
    Z80_R_D = 2,
    Z80_R_E = 3,
    Z80_R_H = 4,
    Z80_R_L = 5,
    Z80_R_HL_IND = 6, /* (HL) */
    Z80_R_A = 7
} Z80Reg8;

/* 16-bit register pair encodings (dd) */
typedef enum {
    Z80_RP_BC = 0,
    Z80_RP_DE = 1,
    Z80_RP_HL = 2,
    Z80_RP_SP = 3
} Z80Reg16;

/* 16-bit push/pop register pair encodings (qq) */
typedef enum {
    Z80_QQ_BC = 0,
    Z80_QQ_DE = 1,
    Z80_QQ_HL = 2,
    Z80_QQ_AF = 3
} Z80Reg16QQ;

/* Condition codes */
typedef enum {
    Z80_CC_NZ = 0,
    Z80_CC_Z  = 1,
    Z80_CC_NC = 2,
    Z80_CC_C  = 3,
    Z80_CC_PO = 4,
    Z80_CC_PE = 5,
    Z80_CC_P  = 6,
    Z80_CC_M  = 7
} Z80CC;

typedef struct {
    uint8_t *buf;
    uint32_t off;
    uint32_t cap;
} Z80Buf;

void z80_emit8(Z80Buf *b, uint8_t v);
void z80_emit16(Z80Buf *b, uint16_t v);

/* Misc */
void z80_nop(Z80Buf *b);
void z80_halt(Z80Buf *b);
void z80_di(Z80Buf *b);
void z80_ei(Z80Buf *b);
void z80_ex_de_hl(Z80Buf *b);
void z80_ex_sp_hl(Z80Buf *b);

/* 8-bit loads */
void z80_ld_r_r(Z80Buf *b, Z80Reg8 dst, Z80Reg8 src);
void z80_ld_r_n(Z80Buf *b, Z80Reg8 dst, uint8_t n);
void z80_ld_a_nn(Z80Buf *b, uint16_t addr);
void z80_ld_nn_a(Z80Buf *b, uint16_t addr);
void z80_ld_r_ixd(Z80Buf *b, Z80Reg8 dst, int8_t d);
void z80_ld_ixd_r(Z80Buf *b, int8_t d, Z80Reg8 src);
void z80_ld_ixd_n(Z80Buf *b, int8_t d, uint8_t n);

/* 16-bit loads */
void z80_ld_rr_nn(Z80Buf *b, Z80Reg16 rp, uint16_t nn);
void z80_ld_ix_nn(Z80Buf *b, uint16_t nn);
void z80_ld_hl_ind(Z80Buf *b, uint16_t addr);
void z80_ld_ind_hl(Z80Buf *b, uint16_t addr);
void z80_ld_sp_hl(Z80Buf *b);
void z80_ld_sp_ix(Z80Buf *b);
void z80_push(Z80Buf *b, Z80Reg16QQ qq);
void z80_pop(Z80Buf *b, Z80Reg16QQ qq);
void z80_push_ix(Z80Buf *b);
void z80_pop_ix(Z80Buf *b);

/* 8-bit ALU (with A) */
void z80_add_a_r(Z80Buf *b, Z80Reg8 r);
void z80_add_a_n(Z80Buf *b, uint8_t n);
void z80_adc_a_r(Z80Buf *b, Z80Reg8 r);
void z80_sub_r(Z80Buf *b, Z80Reg8 r);
void z80_sub_n(Z80Buf *b, uint8_t n);
void z80_sbc_a_r(Z80Buf *b, Z80Reg8 r);
void z80_and_r(Z80Buf *b, Z80Reg8 r);
void z80_and_n(Z80Buf *b, uint8_t n);
void z80_xor_r(Z80Buf *b, Z80Reg8 r);
void z80_xor_n(Z80Buf *b, uint8_t n);
void z80_or_r(Z80Buf *b, Z80Reg8 r);
void z80_or_n(Z80Buf *b, uint8_t n);
void z80_cp_r(Z80Buf *b, Z80Reg8 r);
void z80_cp_n(Z80Buf *b, uint8_t n);
void z80_inc_r(Z80Buf *b, Z80Reg8 r);
void z80_dec_r(Z80Buf *b, Z80Reg8 r);
void z80_cpl(Z80Buf *b);
void z80_neg(Z80Buf *b);

/* 16-bit ALU */
void z80_add_hl_rr(Z80Buf *b, Z80Reg16 rp);
void z80_adc_hl_rr(Z80Buf *b, Z80Reg16 rp);
void z80_sbc_hl_rr(Z80Buf *b, Z80Reg16 rp);
void z80_add_ix_sp(Z80Buf *b);
void z80_inc_rr(Z80Buf *b, Z80Reg16 rp);
void z80_dec_rr(Z80Buf *b, Z80Reg16 rp);

/* Shifts & rotates (CB prefix) */
void z80_sla_r(Z80Buf *b, Z80Reg8 r);
void z80_sra_r(Z80Buf *b, Z80Reg8 r);
void z80_srl_r(Z80Buf *b, Z80Reg8 r);
void z80_rl_r(Z80Buf *b, Z80Reg8 r);
void z80_rr_r(Z80Buf *b, Z80Reg8 r);

/* Jumps, calls, returns */
void z80_jp(Z80Buf *b, uint16_t addr);
void z80_jp_cc(Z80Buf *b, Z80CC cc, uint16_t addr);
void z80_jp_hl(Z80Buf *b);
void z80_jr(Z80Buf *b, int8_t disp);
void z80_jr_cc(Z80Buf *b, Z80CC cc, int8_t disp); /* cc must be NZ, Z, NC, C */
void z80_call(Z80Buf *b, uint16_t addr);
void z80_call_cc(Z80Buf *b, Z80CC cc, uint16_t addr);
void z80_ret(Z80Buf *b);
void z80_ret_cc(Z80Buf *b, Z80CC cc);
void z80_rst(Z80Buf *b, uint8_t vec); /* 0x00, 0x08, ..., 0x38 */

/* Sharp SM83 (Game Boy) specific instructions */
void sm83_ld_hl_sp_d(Z80Buf *b, int8_t d); /* 0xF8 d: LD HL, SP+d */
void sm83_add_sp_d(Z80Buf *b, int8_t d);    /* 0xE8 d: ADD SP, d */
void sm83_ldh_n_a(Z80Buf *b, uint8_t n);    /* 0xE0 n: LDH (0xFF00+n), A */
void sm83_ldh_a_n(Z80Buf *b, uint8_t n);    /* 0xF0 n: LDH A, (0xFF00+n) */
void sm83_ld_nn_a(Z80Buf *b, uint16_t nn);  /* 0xEA nn: LD (nn), A */
void sm83_ld_a_nn(Z80Buf *b, uint16_t nn);  /* 0xFA nn: LD A, (nn) */
void sm83_bit_r(Z80Buf *b, uint8_t bit, Z80Reg8 r); /* 0xCB (0x40 | bit<<3 | r) */

#endif /* CF_Z80_ENC_H */
