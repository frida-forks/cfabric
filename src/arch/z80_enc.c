/* ============================================================================
 * CFabric — Zilog Z80 instruction encoder
 * ============================================================================ */
#include "z80_enc.h"

void z80_emit8(Z80Buf *b, uint8_t v) {
    if (b->off < b->cap) b->buf[b->off] = v;
    b->off++;
}

void z80_emit16(Z80Buf *b, uint16_t v) {
    z80_emit8(b, (uint8_t)(v & 0xffu));
    z80_emit8(b, (uint8_t)((v >> 8) & 0xffu));
}

void z80_nop(Z80Buf *b)      { z80_emit8(b, 0x00u); }
void z80_halt(Z80Buf *b)     { z80_emit8(b, 0x76u); }
void z80_di(Z80Buf *b)       { z80_emit8(b, 0xf3u); }
void z80_ei(Z80Buf *b)       { z80_emit8(b, 0xfbu); }
void z80_ex_de_hl(Z80Buf *b) { z80_emit8(b, 0xebu); }
void z80_ex_sp_hl(Z80Buf *b) { z80_emit8(b, 0xe3u); }

void z80_ld_r_r(Z80Buf *b, Z80Reg8 dst, Z80Reg8 src) {
    z80_emit8(b, (uint8_t)(0x40u | ((dst & 7u) << 3) | (src & 7u)));
}

void z80_ld_r_n(Z80Buf *b, Z80Reg8 dst, uint8_t n) {
    z80_emit8(b, (uint8_t)(0x06u | ((dst & 7u) << 3)));
    z80_emit8(b, n);
}

void z80_ld_a_nn(Z80Buf *b, uint16_t addr) {
    z80_emit8(b, 0x3au);
    z80_emit16(b, addr);
}

void z80_ld_nn_a(Z80Buf *b, uint16_t addr) {
    z80_emit8(b, 0x32u);
    z80_emit16(b, addr);
}

void z80_ld_r_ixd(Z80Buf *b, Z80Reg8 dst, int8_t d) {
    z80_emit8(b, 0xddu);
    z80_emit8(b, (uint8_t)(0x46u | ((dst & 7u) << 3)));
    z80_emit8(b, (uint8_t)d);
}

void z80_ld_ixd_r(Z80Buf *b, int8_t d, Z80Reg8 src) {
    z80_emit8(b, 0xddu);
    z80_emit8(b, (uint8_t)(0x70u | (src & 7u)));
    z80_emit8(b, (uint8_t)d);
}

void z80_ld_ixd_n(Z80Buf *b, int8_t d, uint8_t n) {
    z80_emit8(b, 0xddu);
    z80_emit8(b, 0x36u);
    z80_emit8(b, (uint8_t)d);
    z80_emit8(b, n);
}

void z80_ld_rr_nn(Z80Buf *b, Z80Reg16 rp, uint16_t nn) {
    z80_emit8(b, (uint8_t)(0x01u | ((rp & 3u) << 4)));
    z80_emit16(b, nn);
}

void z80_ld_ix_nn(Z80Buf *b, uint16_t nn) {
    z80_emit8(b, 0xddu);
    z80_emit8(b, 0x21u);
    z80_emit16(b, nn);
}

void z80_ld_hl_ind(Z80Buf *b, uint16_t addr) {
    z80_emit8(b, 0x2au);
    z80_emit16(b, addr);
}

void z80_ld_ind_hl(Z80Buf *b, uint16_t addr) {
    z80_emit8(b, 0x22u);
    z80_emit16(b, addr);
}

void z80_ld_sp_hl(Z80Buf *b) { z80_emit8(b, 0xf9u); }
void z80_ld_sp_ix(Z80Buf *b) { z80_emit8(b, 0xddu); z80_emit8(b, 0xf9u); }

void z80_push(Z80Buf *b, Z80Reg16QQ qq) { z80_emit8(b, (uint8_t)(0xc5u | ((qq & 3u) << 4))); }
void z80_pop(Z80Buf *b, Z80Reg16QQ qq)  { z80_emit8(b, (uint8_t)(0xc1u | ((qq & 3u) << 4))); }
void z80_push_ix(Z80Buf *b) { z80_emit8(b, 0xddu); z80_emit8(b, 0xe5u); }
void z80_pop_ix(Z80Buf *b)  { z80_emit8(b, 0xddu); z80_emit8(b, 0xe1u); }

void z80_add_a_r(Z80Buf *b, Z80Reg8 r) { z80_emit8(b, (uint8_t)(0x80u | (r & 7u))); }
void z80_add_a_n(Z80Buf *b, uint8_t n) { z80_emit8(b, 0xc6u); z80_emit8(b, n); }
void z80_adc_a_r(Z80Buf *b, Z80Reg8 r) { z80_emit8(b, (uint8_t)(0x88u | (r & 7u))); }
void z80_sub_r(Z80Buf *b, Z80Reg8 r)   { z80_emit8(b, (uint8_t)(0x90u | (r & 7u))); }
void z80_sub_n(Z80Buf *b, uint8_t n)   { z80_emit8(b, 0xd6u); z80_emit8(b, n); }
void z80_sbc_a_r(Z80Buf *b, Z80Reg8 r) { z80_emit8(b, (uint8_t)(0x98u | (r & 7u))); }
void z80_and_r(Z80Buf *b, Z80Reg8 r)   { z80_emit8(b, (uint8_t)(0xa0u | (r & 7u))); }
void z80_and_n(Z80Buf *b, uint8_t n)   { z80_emit8(b, 0xe6u); z80_emit8(b, n); }
void z80_xor_r(Z80Buf *b, Z80Reg8 r)   { z80_emit8(b, (uint8_t)(0xa8u | (r & 7u))); }
void z80_xor_n(Z80Buf *b, uint8_t n)   { z80_emit8(b, 0xeeu); z80_emit8(b, n); }
void z80_or_r(Z80Buf *b, Z80Reg8 r)    { z80_emit8(b, (uint8_t)(0xb0u | (r & 7u))); }
void z80_or_n(Z80Buf *b, uint8_t n)    { z80_emit8(b, 0xf6u); z80_emit8(b, n); }
void z80_cp_r(Z80Buf *b, Z80Reg8 r)    { z80_emit8(b, (uint8_t)(0xb8u | (r & 7u))); }
void z80_cp_n(Z80Buf *b, uint8_t n)    { z80_emit8(b, 0xfeu); z80_emit8(b, n); }

void z80_inc_r(Z80Buf *b, Z80Reg8 r) { z80_emit8(b, (uint8_t)(0x04u | ((r & 7u) << 3))); }
void z80_dec_r(Z80Buf *b, Z80Reg8 r) { z80_emit8(b, (uint8_t)(0x05u | ((r & 7u) << 3))); }
void z80_cpl(Z80Buf *b) { z80_emit8(b, 0x2fu); }
void z80_neg(Z80Buf *b) { z80_emit8(b, 0xedu); z80_emit8(b, 0x44u); }

void z80_add_hl_rr(Z80Buf *b, Z80Reg16 rp) { z80_emit8(b, (uint8_t)(0x09u | ((rp & 3u) << 4))); }
void z80_adc_hl_rr(Z80Buf *b, Z80Reg16 rp) { z80_emit8(b, 0xedu); z80_emit8(b, (uint8_t)(0x4au | ((rp & 3u) << 4))); }
void z80_sbc_hl_rr(Z80Buf *b, Z80Reg16 rp) { z80_emit8(b, 0xedu); z80_emit8(b, (uint8_t)(0x42u | ((rp & 3u) << 4))); }
void z80_add_ix_sp(Z80Buf *b) { z80_emit8(b, 0xddu); z80_emit8(b, 0x39u); }
void z80_inc_rr(Z80Buf *b, Z80Reg16 rp) { z80_emit8(b, (uint8_t)(0x03u | ((rp & 3u) << 4))); }
void z80_dec_rr(Z80Buf *b, Z80Reg16 rp) { z80_emit8(b, (uint8_t)(0x0bu | ((rp & 3u) << 4))); }

void z80_sla_r(Z80Buf *b, Z80Reg8 r) { z80_emit8(b, 0xcbu); z80_emit8(b, (uint8_t)(0x20u | (r & 7u))); }
void z80_sra_r(Z80Buf *b, Z80Reg8 r) { z80_emit8(b, 0xcbu); z80_emit8(b, (uint8_t)(0x28u | (r & 7u))); }
void z80_srl_r(Z80Buf *b, Z80Reg8 r) { z80_emit8(b, 0xcbu); z80_emit8(b, (uint8_t)(0x38u | (r & 7u))); }
void z80_rl_r(Z80Buf *b, Z80Reg8 r)  { z80_emit8(b, 0xcbu); z80_emit8(b, (uint8_t)(0x10u | (r & 7u))); }
void z80_rr_r(Z80Buf *b, Z80Reg8 r)  { z80_emit8(b, 0xcbu); z80_emit8(b, (uint8_t)(0x18u | (r & 7u))); }

void z80_jp(Z80Buf *b, uint16_t addr) { z80_emit8(b, 0xc3u); z80_emit16(b, addr); }
void z80_jp_cc(Z80Buf *b, Z80CC cc, uint16_t addr) {
    z80_emit8(b, (uint8_t)(0xc2u | ((cc & 7u) << 3)));
    z80_emit16(b, addr);
}
void z80_jp_hl(Z80Buf *b) { z80_emit8(b, 0xe9u); }

void z80_jr(Z80Buf *b, int8_t disp) { z80_emit8(b, 0x18u); z80_emit8(b, (uint8_t)disp); }
void z80_jr_cc(Z80Buf *b, Z80CC cc, int8_t disp) {
    z80_emit8(b, (uint8_t)(0x20u | ((cc & 3u) << 3)));
    z80_emit8(b, (uint8_t)disp);
}

void z80_call(Z80Buf *b, uint16_t addr) { z80_emit8(b, 0xcdu); z80_emit16(b, addr); }
void z80_call_cc(Z80Buf *b, Z80CC cc, uint16_t addr) {
    z80_emit8(b, (uint8_t)(0xc4u | ((cc & 7u) << 3)));
    z80_emit16(b, addr);
}

void z80_ret(Z80Buf *b) { z80_emit8(b, 0xc9u); }
void z80_ret_cc(Z80Buf *b, Z80CC cc) { z80_emit8(b, (uint8_t)(0xc0u | ((cc & 7u) << 3))); }
void z80_rst(Z80Buf *b, uint8_t vec) { z80_emit8(b, (uint8_t)(0xc7u | (vec & 0x38u))); }

void sm83_ld_hl_sp_d(Z80Buf *b, int8_t d) { z80_emit8(b, 0xf8u); z80_emit8(b, (uint8_t)d); }
void sm83_add_sp_d(Z80Buf *b, int8_t d)    { z80_emit8(b, 0xe8u); z80_emit8(b, (uint8_t)d); }
void sm83_ldh_n_a(Z80Buf *b, uint8_t n)    { z80_emit8(b, 0xe0u); z80_emit8(b, n); }
void sm83_ldh_a_n(Z80Buf *b, uint8_t n)    { z80_emit8(b, 0xf0u); z80_emit8(b, n); }
void sm83_ld_nn_a(Z80Buf *b, uint16_t nn)  { z80_emit8(b, 0xeau); z80_emit16(b, nn); }
void sm83_ld_a_nn(Z80Buf *b, uint16_t nn)  { z80_emit8(b, 0xfau); z80_emit16(b, nn); }
void sm83_bit_r(Z80Buf *b, uint8_t bit, Z80Reg8 r) {
    z80_emit8(b, 0xcbu);
    z80_emit8(b, (uint8_t)(0x40u | ((bit & 7u) << 3) | (r & 7u)));
}
