/* ============================================================================
 * CFabric — Motorola 68000 (MC68000) Big-Endian Instruction Encoder
 * ============================================================================ */
#include "m68k_enc.h"

void m68k_put16(M68kBuf *b, uint16_t w) {
    if (!b->measure && b->off + 2u <= b->cap) {
        b->buf[b->off]     = (uint8_t)((w >> 8) & 0xFFu);
        b->buf[b->off + 1] = (uint8_t)(w & 0xFFu);
    }
    b->off += 2u;
}

void m68k_put32(M68kBuf *b, uint32_t dw) {
    if (!b->measure && b->off + 4u <= b->cap) {
        b->buf[b->off]     = (uint8_t)((dw >> 24) & 0xFFu);
        b->buf[b->off + 1] = (uint8_t)((dw >> 16) & 0xFFu);
        b->buf[b->off + 2] = (uint8_t)((dw >> 8) & 0xFFu);
        b->buf[b->off + 3] = (uint8_t)(dw & 0xFFu);
    }
    b->off += 4u;
}

static inline uint16_t move_op(uint8_t sz, uint8_t dst_m, uint8_t dst_r, uint8_t src_m, uint8_t src_r) {
    return (uint16_t)(((sz & 3u) << 12) | ((dst_r & 7u) << 9) |
                      ((dst_m & 7u) << 6) | ((src_m & 7u) << 3) | (src_r & 7u));
}

void m68k_move_rr(M68kBuf *b, uint8_t sz, uint8_t src_d, uint8_t dst_d) {
    m68k_put16(b, move_op(sz, M68K_EA_DN, dst_d, M68K_EA_DN, src_d));
}

void m68k_move_imm32_d(M68kBuf *b, uint32_t imm, uint8_t dn) {
    int32_t s = (int32_t)imm;
    if (s >= -128 && s <= 127) {
        m68k_moveq(b, (int8_t)s, dn);
        return;
    }
    m68k_put16(b, move_op(M68K_SZ_L, M68K_EA_DN, dn, M68K_EA_EXT, 4));
    m68k_put32(b, imm);
}

void m68k_move_imm16_pre_sp(M68kBuf *b, uint16_t imm) {
    m68k_put16(b, move_op(M68K_SZ_W, M68K_EA_PRE, M68K_SP, M68K_EA_EXT, 4));
    m68k_put16(b, imm);
}

void m68k_move_d_pre_sp(M68kBuf *b, uint8_t sz, uint8_t dn) {
    m68k_put16(b, move_op(sz, M68K_EA_PRE, M68K_SP, M68K_EA_DN, dn));
}

void m68k_move_post_sp_d(M68kBuf *b, uint8_t sz, uint8_t dn) {
    m68k_put16(b, move_op(sz, M68K_EA_DN, dn, M68K_EA_POST, M68K_SP));
}

void m68k_move_disp_to_d(M68kBuf *b, uint8_t sz, uint8_t an, int16_t disp, uint8_t dn) {
    m68k_put16(b, move_op(sz, M68K_EA_DN, dn, M68K_EA_DISP, an));
    m68k_put16(b, (uint16_t)disp);
}

void m68k_move_d_to_disp(M68kBuf *b, uint8_t sz, uint8_t dn, uint8_t an, int16_t disp) {
    m68k_put16(b, move_op(sz, M68K_EA_DISP, an, M68K_EA_DN, dn));
    m68k_put16(b, (uint16_t)disp);
}

void m68k_move_ind_to_d(M68kBuf *b, uint8_t sz, uint8_t an, uint8_t dn) {
    m68k_put16(b, move_op(sz, M68K_EA_DN, dn, M68K_EA_IND, an));
}

void m68k_move_d_to_ind(M68kBuf *b, uint8_t sz, uint8_t dn, uint8_t an) {
    m68k_put16(b, move_op(sz, M68K_EA_IND, an, M68K_EA_DN, dn));
}

void m68k_movea_l_d(M68kBuf *b, uint8_t dn, uint8_t an) {
    m68k_put16(b, move_op(M68K_SZ_L, M68K_EA_AN, an, M68K_EA_DN, dn));
}

void m68k_movea_l_imm(M68kBuf *b, uint32_t imm, uint8_t an) {
    m68k_put16(b, move_op(M68K_SZ_L, M68K_EA_AN, an, M68K_EA_EXT, 4));
    m68k_put32(b, imm);
}

void m68k_move_a_to_d(M68kBuf *b, uint8_t an, uint8_t dn) {
    m68k_put16(b, move_op(M68K_SZ_L, M68K_EA_DN, dn, M68K_EA_AN, an));
}

void m68k_moveq(M68kBuf *b, int8_t imm8, uint8_t dn) {
    m68k_put16(b, (uint16_t)(0x7000u | ((dn & 7u) << 9) | ((uint8_t)imm8)));
}

void m68k_lea_disp(M68kBuf *b, uint8_t base_a, int16_t disp, uint8_t dst_a) {
    m68k_put16(b, (uint16_t)(0x41E8u | ((dst_a & 7u) << 9) | (base_a & 7u)));
    m68k_put16(b, (uint16_t)disp);
}

void m68k_lea_pc(M68kBuf *b, int16_t disp, uint8_t dst_a) {
    m68k_put16(b, (uint16_t)(0x41FAu | ((dst_a & 7u) << 9)));
    m68k_put16(b, (uint16_t)disp);
}

void m68k_lea_abs(M68kBuf *b, uint32_t addr, uint8_t dst_a) {
    m68k_put16(b, (uint16_t)(0x41F9u | ((dst_a & 7u) << 9)));
    m68k_put32(b, addr);
}

void m68k_ext_w(M68kBuf *b, uint8_t dn) { m68k_put16(b, (uint16_t)(0x4880u | (dn & 7u))); }
void m68k_ext_l(M68kBuf *b, uint8_t dn) { m68k_put16(b, (uint16_t)(0x48C0u | (dn & 7u))); }
void m68k_swap(M68kBuf *b, uint8_t dn)  { m68k_put16(b, (uint16_t)(0x4840u | (dn & 7u))); }

void m68k_add_l_rr(M68kBuf *b, uint8_t src_d, uint8_t dst_d) {
    m68k_put16(b, (uint16_t)(0xD080u | ((dst_d & 7u) << 9) | (src_d & 7u)));
}

void m68k_addi_l(M68kBuf *b, uint32_t imm, uint8_t dn) {
    m68k_put16(b, (uint16_t)(0x0680u | (dn & 7u)));
    m68k_put32(b, imm);
}

void m68k_adda_l_d(M68kBuf *b, uint8_t dn, uint8_t an) {
    m68k_put16(b, (uint16_t)(0xD1C0u | ((an & 7u) << 9) | (dn & 7u)));
}

void m68k_adda_l_imm(M68kBuf *b, uint32_t imm, uint8_t an) {
    m68k_put16(b, (uint16_t)(0xD1FCu | ((an & 7u) << 9)));
    m68k_put32(b, imm);
}

void m68k_addq_l_d(M68kBuf *b, uint8_t imm1_8, uint8_t dn) {
    m68k_put16(b, (uint16_t)(0x5080u | (((imm1_8 & 7u)) << 9) | (dn & 7u)));
}

void m68k_addq_l_a(M68kBuf *b, uint8_t imm1_8, uint8_t an) {
    m68k_put16(b, (uint16_t)(0x5088u | (((imm1_8 & 7u)) << 9) | (an & 7u)));
}

void m68k_sub_l_rr(M68kBuf *b, uint8_t src_d, uint8_t dst_d) {
    m68k_put16(b, (uint16_t)(0x9080u | ((dst_d & 7u) << 9) | (src_d & 7u)));
}

void m68k_subi_l(M68kBuf *b, uint32_t imm, uint8_t dn) {
    m68k_put16(b, (uint16_t)(0x0480u | (dn & 7u)));
    m68k_put32(b, imm);
}

void m68k_subq_l_d(M68kBuf *b, uint8_t imm1_8, uint8_t dn) {
    m68k_put16(b, (uint16_t)(0x5180u | (((imm1_8 & 7u)) << 9) | (dn & 7u)));
}

void m68k_neg_l(M68kBuf *b, uint8_t dn) { m68k_put16(b, (uint16_t)(0x4480u | (dn & 7u))); }
void m68k_not_l(M68kBuf *b, uint8_t dn) { m68k_put16(b, (uint16_t)(0x4680u | (dn & 7u))); }

void m68k_and_l_rr(M68kBuf *b, uint8_t src_d, uint8_t dst_d) {
    m68k_put16(b, (uint16_t)(0xC080u | ((dst_d & 7u) << 9) | (src_d & 7u)));
}

void m68k_andi_l(M68kBuf *b, uint32_t imm, uint8_t dn) {
    m68k_put16(b, (uint16_t)(0x0280u | (dn & 7u)));
    m68k_put32(b, imm);
}

void m68k_or_l_rr(M68kBuf *b, uint8_t src_d, uint8_t dst_d) {
    m68k_put16(b, (uint16_t)(0x8080u | ((dst_d & 7u) << 9) | (src_d & 7u)));
}

void m68k_ori_l(M68kBuf *b, uint32_t imm, uint8_t dn) {
    m68k_put16(b, (uint16_t)(0x0080u | (dn & 7u)));
    m68k_put32(b, imm);
}

void m68k_eor_l_rr(M68kBuf *b, uint8_t src_d, uint8_t dst_d) {
    m68k_put16(b, (uint16_t)(0xB180u | ((src_d & 7u) << 9) | (dst_d & 7u)));
}

void m68k_eori_l(M68kBuf *b, uint32_t imm, uint8_t dn) {
    m68k_put16(b, (uint16_t)(0x0A80u | (dn & 7u)));
    m68k_put32(b, imm);
}

void m68k_mulu_w(M68kBuf *b, uint8_t src_d, uint8_t dst_d) {
    m68k_put16(b, (uint16_t)(0xC0C0u | ((dst_d & 7u) << 9) | (src_d & 7u)));
}

void m68k_lsl_l_imm(M68kBuf *b, uint8_t cnt1_8, uint8_t dn) {
    m68k_put16(b, (uint16_t)(0xE188u | (((cnt1_8 & 7u)) << 9) | (dn & 7u)));
}

void m68k_lsl_l_rr(M68kBuf *b, uint8_t cnt_d, uint8_t dn) {
    m68k_put16(b, (uint16_t)(0xE1A8u | ((cnt_d & 7u) << 9) | (dn & 7u)));
}

void m68k_lsr_l_imm(M68kBuf *b, uint8_t cnt1_8, uint8_t dn) {
    m68k_put16(b, (uint16_t)(0xE088u | (((cnt1_8 & 7u)) << 9) | (dn & 7u)));
}

void m68k_lsr_l_rr(M68kBuf *b, uint8_t cnt_d, uint8_t dn) {
    m68k_put16(b, (uint16_t)(0xE0A8u | ((cnt_d & 7u) << 9) | (dn & 7u)));
}

void m68k_asr_l_imm(M68kBuf *b, uint8_t cnt1_8, uint8_t dn) {
    m68k_put16(b, (uint16_t)(0xE080u | (((cnt1_8 & 7u)) << 9) | (dn & 7u)));
}

void m68k_asr_l_rr(M68kBuf *b, uint8_t cnt_d, uint8_t dn) {
    m68k_put16(b, (uint16_t)(0xE0A0u | ((cnt_d & 7u) << 9) | (dn & 7u)));
}

void m68k_roxl_l_1(M68kBuf *b, uint8_t dn) {
    m68k_put16(b, (uint16_t)(0xE390u | (dn & 7u)));
}

void m68k_cmp_l_rr(M68kBuf *b, uint8_t src_d, uint8_t dst_d) {
    m68k_put16(b, (uint16_t)(0xB080u | ((dst_d & 7u) << 9) | (src_d & 7u)));
}

void m68k_cmpi_l(M68kBuf *b, uint32_t imm, uint8_t dn) {
    m68k_put16(b, (uint16_t)(0x0C80u | (dn & 7u)));
    m68k_put32(b, imm);
}

void m68k_tst_l(M68kBuf *b, uint8_t dn) {
    m68k_put16(b, (uint16_t)(0x4A80u | (dn & 7u)));
}

void m68k_scc(M68kBuf *b, uint8_t cc, uint8_t dn) {
    m68k_put16(b, (uint16_t)(0x50C0u | ((cc & 15u) << 8) | (dn & 7u)));
}

void m68k_bra_w(M68kBuf *b, int16_t disp) {
    m68k_put16(b, 0x6000u);
    m68k_put16(b, (uint16_t)disp);
}

void m68k_bsr_w(M68kBuf *b, int16_t disp) {
    m68k_put16(b, 0x6100u);
    m68k_put16(b, (uint16_t)disp);
}

void m68k_bcc_w(M68kBuf *b, uint8_t cc, int16_t disp) {
    m68k_put16(b, (uint16_t)(0x6000u | ((cc & 15u) << 8)));
    m68k_put16(b, (uint16_t)disp);
}

void m68k_jsr_ind(M68kBuf *b, uint8_t an) { m68k_put16(b, (uint16_t)(0x4E90u | (an & 7u))); }
void m68k_jsr_abs(M68kBuf *b, uint32_t addr) { m68k_put16(b, 0x4EB9u); m68k_put32(b, addr); }
void m68k_jmp_ind(M68kBuf *b, uint8_t an) { m68k_put16(b, (uint16_t)(0x4ED0u | (an & 7u))); }
void m68k_jmp_abs(M68kBuf *b, uint32_t addr) { m68k_put16(b, 0x4EF9u); m68k_put32(b, addr); }

void m68k_link(M68kBuf *b, uint8_t an, int16_t disp) {
    m68k_put16(b, (uint16_t)(0x4E50u | (an & 7u)));
    m68k_put16(b, (uint16_t)disp);
}

void m68k_unlk(M68kBuf *b, uint8_t an) { m68k_put16(b, (uint16_t)(0x4E58u | (an & 7u))); }
void m68k_rts(M68kBuf *b)  { m68k_put16(b, 0x4E75u); }
void m68k_trap(M68kBuf *b, uint8_t vec) { m68k_put16(b, (uint16_t)(0x4E40u | (vec & 15u))); }
void m68k_nop(M68kBuf *b)  { m68k_put16(b, 0x4E71u); }
void m68k_stop(M68kBuf *b, uint16_t sr) { m68k_put16(b, 0x4E72u); m68k_put16(b, sr); }
