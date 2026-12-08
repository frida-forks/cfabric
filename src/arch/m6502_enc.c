/* ============================================================================
 * CFabric — MOS 6502 instruction encoder
 * ============================================================================ */
#include "m6502_enc.h"

void m6502_emit8(M6502Buf *b, uint8_t v) {
    if (b->off < b->cap) b->buf[b->off] = v;
    b->off++;
}

void m6502_emit16(M6502Buf *b, uint16_t v) {
    m6502_emit8(b, (uint8_t)(v & 0xffu));
    m6502_emit8(b, (uint8_t)((v >> 8) & 0xffu));
}

void m6502_lda_imm(M6502Buf *b, uint8_t n)     { m6502_emit8(b, 0xa9u); m6502_emit8(b, n); }
void m6502_lda_zp(M6502Buf *b, uint8_t zp)     { m6502_emit8(b, 0xa5u); m6502_emit8(b, zp); }
void m6502_lda_zpx(M6502Buf *b, uint8_t zp)    { m6502_emit8(b, 0xb5u); m6502_emit8(b, zp); }
void m6502_lda_abs(M6502Buf *b, uint16_t addr) { m6502_emit8(b, 0xadu); m6502_emit16(b, addr); }
void m6502_lda_absx(M6502Buf *b, uint16_t addr){ m6502_emit8(b, 0xbdu); m6502_emit16(b, addr); }
void m6502_lda_absy(M6502Buf *b, uint16_t addr){ m6502_emit8(b, 0xb9u); m6502_emit16(b, addr); }
void m6502_lda_indy(M6502Buf *b, uint8_t zp)   { m6502_emit8(b, 0xb1u); m6502_emit8(b, zp); }

void m6502_ldx_imm(M6502Buf *b, uint8_t n)     { m6502_emit8(b, 0xa2u); m6502_emit8(b, n); }
void m6502_ldx_zp(M6502Buf *b, uint8_t zp)     { m6502_emit8(b, 0xa6u); m6502_emit8(b, zp); }
void m6502_ldy_imm(M6502Buf *b, uint8_t n)     { m6502_emit8(b, 0xa0u); m6502_emit8(b, n); }
void m6502_ldy_zp(M6502Buf *b, uint8_t zp)     { m6502_emit8(b, 0xa4u); m6502_emit8(b, zp); }

void m6502_sta_zp(M6502Buf *b, uint8_t zp)     { m6502_emit8(b, 0x85u); m6502_emit8(b, zp); }
void m6502_sta_zpx(M6502Buf *b, uint8_t zp)    { m6502_emit8(b, 0x95u); m6502_emit8(b, zp); }
void m6502_sta_abs(M6502Buf *b, uint16_t addr) { m6502_emit8(b, 0x8du); m6502_emit16(b, addr); }
void m6502_sta_absx(M6502Buf *b, uint16_t addr){ m6502_emit8(b, 0x9du); m6502_emit16(b, addr); }
void m6502_sta_absy(M6502Buf *b, uint16_t addr){ m6502_emit8(b, 0x99u); m6502_emit16(b, addr); }
void m6502_sta_indy(M6502Buf *b, uint8_t zp)   { m6502_emit8(b, 0x91u); m6502_emit8(b, zp); }

void m6502_stx_zp(M6502Buf *b, uint8_t zp)     { m6502_emit8(b, 0x86u); m6502_emit8(b, zp); }
void m6502_sty_zp(M6502Buf *b, uint8_t zp)     { m6502_emit8(b, 0x84u); m6502_emit8(b, zp); }

void m6502_tax(M6502Buf *b) { m6502_emit8(b, 0xaau); }
void m6502_txa(M6502Buf *b) { m6502_emit8(b, 0x8au); }
void m6502_tay(M6502Buf *b) { m6502_emit8(b, 0xa8u); }
void m6502_tya(M6502Buf *b) { m6502_emit8(b, 0x98u); }
void m6502_pha(M6502Buf *b) { m6502_emit8(b, 0x48u); }
void m6502_pla(M6502Buf *b) { m6502_emit8(b, 0x68u); }

void m6502_clc(M6502Buf *b) { m6502_emit8(b, 0x18u); }
void m6502_sec(M6502Buf *b) { m6502_emit8(b, 0x38u); }
void m6502_cld(M6502Buf *b) { m6502_emit8(b, 0xd8u); }
void m6502_sei(M6502Buf *b) { m6502_emit8(b, 0x78u); }
void m6502_cli(M6502Buf *b) { m6502_emit8(b, 0x58u); }

void m6502_adc_imm(M6502Buf *b, uint8_t n)  { m6502_emit8(b, 0x69u); m6502_emit8(b, n); }
void m6502_adc_zp(M6502Buf *b, uint8_t zp)  { m6502_emit8(b, 0x65u); m6502_emit8(b, zp); }
void m6502_sbc_imm(M6502Buf *b, uint8_t n)  { m6502_emit8(b, 0xe9u); m6502_emit8(b, n); }
void m6502_sbc_zp(M6502Buf *b, uint8_t zp)  { m6502_emit8(b, 0xe5u); m6502_emit8(b, zp); }
void m6502_and_imm(M6502Buf *b, uint8_t n)  { m6502_emit8(b, 0x29u); m6502_emit8(b, n); }
void m6502_and_zp(M6502Buf *b, uint8_t zp)  { m6502_emit8(b, 0x25u); m6502_emit8(b, zp); }
void m6502_ora_imm(M6502Buf *b, uint8_t n)  { m6502_emit8(b, 0x09u); m6502_emit8(b, n); }
void m6502_ora_zp(M6502Buf *b, uint8_t zp)  { m6502_emit8(b, 0x05u); m6502_emit8(b, zp); }
void m6502_eor_imm(M6502Buf *b, uint8_t n)  { m6502_emit8(b, 0x49u); m6502_emit8(b, n); }
void m6502_eor_zp(M6502Buf *b, uint8_t zp)  { m6502_emit8(b, 0x45u); m6502_emit8(b, zp); }
void m6502_cmp_imm(M6502Buf *b, uint8_t n)  { m6502_emit8(b, 0xc9u); m6502_emit8(b, n); }
void m6502_cmp_zp(M6502Buf *b, uint8_t zp)  { m6502_emit8(b, 0xc5u); m6502_emit8(b, zp); }
void m6502_cpx_imm(M6502Buf *b, uint8_t n)  { m6502_emit8(b, 0xe0u); m6502_emit8(b, n); }
void m6502_cpy_imm(M6502Buf *b, uint8_t n)  { m6502_emit8(b, 0xc0u); m6502_emit8(b, n); }

void m6502_inc_zp(M6502Buf *b, uint8_t zp)  { m6502_emit8(b, 0xe6u); m6502_emit8(b, zp); }
void m6502_dec_zp(M6502Buf *b, uint8_t zp)  { m6502_emit8(b, 0xc6u); m6502_emit8(b, zp); }
void m6502_inx(M6502Buf *b) { m6502_emit8(b, 0xe8u); }
void m6502_dex(M6502Buf *b) { m6502_emit8(b, 0xcau); }
void m6502_iny(M6502Buf *b) { m6502_emit8(b, 0xc8u); }
void m6502_dey(M6502Buf *b) { m6502_emit8(b, 0x88u); }

void m6502_asl_a(M6502Buf *b)               { m6502_emit8(b, 0x0au); }
void m6502_asl_zp(M6502Buf *b, uint8_t zp)  { m6502_emit8(b, 0x06u); m6502_emit8(b, zp); }
void m6502_lsr_a(M6502Buf *b)               { m6502_emit8(b, 0x4au); }
void m6502_lsr_zp(M6502Buf *b, uint8_t zp)  { m6502_emit8(b, 0x46u); m6502_emit8(b, zp); }
void m6502_rol_a(M6502Buf *b)               { m6502_emit8(b, 0x2au); }
void m6502_rol_zp(M6502Buf *b, uint8_t zp)  { m6502_emit8(b, 0x26u); m6502_emit8(b, zp); }
void m6502_ror_a(M6502Buf *b)               { m6502_emit8(b, 0x6au); }
void m6502_ror_zp(M6502Buf *b, uint8_t zp)  { m6502_emit8(b, 0x66u); m6502_emit8(b, zp); }

void m6502_bcc(M6502Buf *b, int8_t rel) { m6502_emit8(b, 0x90u); m6502_emit8(b, (uint8_t)rel); }
void m6502_bcs(M6502Buf *b, int8_t rel) { m6502_emit8(b, 0xb0u); m6502_emit8(b, (uint8_t)rel); }
void m6502_beq(M6502Buf *b, int8_t rel) { m6502_emit8(b, 0xf0u); m6502_emit8(b, (uint8_t)rel); }
void m6502_bne(M6502Buf *b, int8_t rel) { m6502_emit8(b, 0xd0u); m6502_emit8(b, (uint8_t)rel); }
void m6502_bmi(M6502Buf *b, int8_t rel) { m6502_emit8(b, 0x30u); m6502_emit8(b, (uint8_t)rel); }
void m6502_bpl(M6502Buf *b, int8_t rel) { m6502_emit8(b, 0x10u); m6502_emit8(b, (uint8_t)rel); }

void m6502_jmp(M6502Buf *b, uint16_t addr) { m6502_emit8(b, 0x4cu); m6502_emit16(b, addr); }
void m6502_jsr(M6502Buf *b, uint16_t addr) { m6502_emit8(b, 0x20u); m6502_emit16(b, addr); }
void m6502_rts(M6502Buf *b) { m6502_emit8(b, 0x60u); }
void m6502_brk(M6502Buf *b) { m6502_emit8(b, 0x00u); }
void m6502_nop(M6502Buf *b) { m6502_emit8(b, 0xeau); }
