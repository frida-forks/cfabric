/* ============================================================================
 * CFabric — Motorola 68000 (MC68000) Big-Endian Instruction Encoder
 * ============================================================================ */
#ifndef CF_M68K_ENC_H
#define CF_M68K_ENC_H

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    uint8_t *buf;
    uint32_t off;
    uint32_t cap;
    bool     measure;
} M68kBuf;

enum {
    M68K_D0 = 0, M68K_D1 = 1, M68K_D2 = 2, M68K_D3 = 3,
    M68K_D4 = 4, M68K_D5 = 5, M68K_D6 = 6, M68K_D7 = 7
};

enum {
    M68K_A0 = 0, M68K_A1 = 1, M68K_A2 = 2, M68K_A3 = 3,
    M68K_A4 = 4, M68K_A5 = 5, M68K_FP = 6, M68K_SP = 7
};

enum {
    M68K_EA_DN     = 0, /* Dn */
    M68K_EA_AN     = 1, /* An */
    M68K_EA_IND    = 2, /* (An) */
    M68K_EA_POST   = 3, /* (An)+ */
    M68K_EA_PRE    = 4, /* -(An) */
    M68K_EA_DISP   = 5, /* d16(An) */
    M68K_EA_EXT    = 7  /* sub-modes: 1=abs32, 2=d16(PC), 4=imm */
};

enum {
    M68K_SZ_B = 1,
    M68K_SZ_W = 3,
    M68K_SZ_L = 2
};

enum {
    M68K_CC_T  = 0x0, M68K_CC_F  = 0x1,
    M68K_CC_HI = 0x2, M68K_CC_LS = 0x3,
    M68K_CC_CC = 0x4, M68K_CC_CS = 0x5,
    M68K_CC_NE = 0x6, M68K_CC_EQ = 0x7,
    M68K_CC_VC = 0x8, M68K_CC_VS = 0x9,
    M68K_CC_PL = 0xA, M68K_CC_MI = 0xB,
    M68K_CC_GE = 0xC, M68K_CC_LT = 0xD,
    M68K_CC_GT = 0xE, M68K_CC_LE = 0xF
};

void m68k_put16(M68kBuf *b, uint16_t w);
void m68k_put32(M68kBuf *b, uint32_t dw);

/* Data movement */
void m68k_move_rr(M68kBuf *b, uint8_t sz, uint8_t src_d, uint8_t dst_d);
void m68k_move_imm32_d(M68kBuf *b, uint32_t imm, uint8_t dn);
void m68k_move_imm16_pre_sp(M68kBuf *b, uint16_t imm);
void m68k_move_d_pre_sp(M68kBuf *b, uint8_t sz, uint8_t dn);
void m68k_move_post_sp_d(M68kBuf *b, uint8_t sz, uint8_t dn);
void m68k_move_disp_to_d(M68kBuf *b, uint8_t sz, uint8_t an, int16_t disp, uint8_t dn);
void m68k_move_d_to_disp(M68kBuf *b, uint8_t sz, uint8_t dn, uint8_t an, int16_t disp);
void m68k_move_ind_to_d(M68kBuf *b, uint8_t sz, uint8_t an, uint8_t dn);
void m68k_move_d_to_ind(M68kBuf *b, uint8_t sz, uint8_t dn, uint8_t an);
void m68k_movea_l_d(M68kBuf *b, uint8_t dn, uint8_t an);
void m68k_movea_l_imm(M68kBuf *b, uint32_t imm, uint8_t an);
void m68k_move_a_to_d(M68kBuf *b, uint8_t an, uint8_t dn);
void m68k_moveq(M68kBuf *b, int8_t imm8, uint8_t dn);
void m68k_lea_disp(M68kBuf *b, uint8_t base_a, int16_t disp, uint8_t dst_a);
void m68k_lea_pc(M68kBuf *b, int16_t disp, uint8_t dst_a);
void m68k_lea_abs(M68kBuf *b, uint32_t addr, uint8_t dst_a);
void m68k_ext_w(M68kBuf *b, uint8_t dn);
void m68k_ext_l(M68kBuf *b, uint8_t dn);
void m68k_swap(M68kBuf *b, uint8_t dn);

/* Arithmetic & Logic */
void m68k_add_l_rr(M68kBuf *b, uint8_t src_d, uint8_t dst_d);
void m68k_addi_l(M68kBuf *b, uint32_t imm, uint8_t dn);
void m68k_adda_l_d(M68kBuf *b, uint8_t dn, uint8_t an);
void m68k_adda_l_imm(M68kBuf *b, uint32_t imm, uint8_t an);
void m68k_addq_l_d(M68kBuf *b, uint8_t imm1_8, uint8_t dn);
void m68k_addq_l_a(M68kBuf *b, uint8_t imm1_8, uint8_t an);
void m68k_sub_l_rr(M68kBuf *b, uint8_t src_d, uint8_t dst_d);
void m68k_subi_l(M68kBuf *b, uint32_t imm, uint8_t dn);
void m68k_subq_l_d(M68kBuf *b, uint8_t imm1_8, uint8_t dn);
void m68k_neg_l(M68kBuf *b, uint8_t dn);
void m68k_not_l(M68kBuf *b, uint8_t dn);
void m68k_and_l_rr(M68kBuf *b, uint8_t src_d, uint8_t dst_d);
void m68k_andi_l(M68kBuf *b, uint32_t imm, uint8_t dn);
void m68k_or_l_rr(M68kBuf *b, uint8_t src_d, uint8_t dst_d);
void m68k_ori_l(M68kBuf *b, uint32_t imm, uint8_t dn);
void m68k_eor_l_rr(M68kBuf *b, uint8_t src_d, uint8_t dst_d);
void m68k_eori_l(M68kBuf *b, uint32_t imm, uint8_t dn);
void m68k_mulu_w(M68kBuf *b, uint8_t src_d, uint8_t dst_d);
void m68k_lsl_l_imm(M68kBuf *b, uint8_t cnt1_8, uint8_t dn);
void m68k_lsl_l_rr(M68kBuf *b, uint8_t cnt_d, uint8_t dn);
void m68k_lsr_l_imm(M68kBuf *b, uint8_t cnt1_8, uint8_t dn);
void m68k_lsr_l_rr(M68kBuf *b, uint8_t cnt_d, uint8_t dn);
void m68k_asr_l_imm(M68kBuf *b, uint8_t cnt1_8, uint8_t dn);
void m68k_asr_l_rr(M68kBuf *b, uint8_t cnt_d, uint8_t dn);
void m68k_roxl_l_1(M68kBuf *b, uint8_t dn);

/* Compare & Control Flow */
void m68k_cmp_l_rr(M68kBuf *b, uint8_t src_d, uint8_t dst_d);
void m68k_cmpi_l(M68kBuf *b, uint32_t imm, uint8_t dn);
void m68k_tst_l(M68kBuf *b, uint8_t dn);
void m68k_scc(M68kBuf *b, uint8_t cc, uint8_t dn);
void m68k_bra_w(M68kBuf *b, int16_t disp);
void m68k_bsr_w(M68kBuf *b, int16_t disp);
void m68k_bcc_w(M68kBuf *b, uint8_t cc, int16_t disp);
void m68k_jsr_ind(M68kBuf *b, uint8_t an);
void m68k_jsr_abs(M68kBuf *b, uint32_t addr);
void m68k_jmp_ind(M68kBuf *b, uint8_t an);
void m68k_jmp_abs(M68kBuf *b, uint32_t addr);
void m68k_link(M68kBuf *b, uint8_t an, int16_t disp);
void m68k_unlk(M68kBuf *b, uint8_t an);
void m68k_rts(M68kBuf *b);
void m68k_trap(M68kBuf *b, uint8_t vec);
void m68k_nop(M68kBuf *b);
void m68k_stop(M68kBuf *b, uint16_t sr);

#endif
