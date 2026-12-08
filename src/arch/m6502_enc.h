/* ============================================================================
 * CFabric — MOS 6502 instruction encoder
 * ============================================================================ */
#ifndef CF_M6502_ENC_H
#define CF_M6502_ENC_H

#include <stdint.h>

typedef struct {
    uint8_t *buf;
    uint32_t off;
    uint32_t cap;
} M6502Buf;

void m6502_emit8(M6502Buf *b, uint8_t v);
void m6502_emit16(M6502Buf *b, uint16_t v);

/* Load / Store */
void m6502_lda_imm(M6502Buf *b, uint8_t n);
void m6502_lda_zp(M6502Buf *b, uint8_t zp);
void m6502_lda_zpx(M6502Buf *b, uint8_t zp);
void m6502_lda_abs(M6502Buf *b, uint16_t addr);
void m6502_lda_absx(M6502Buf *b, uint16_t addr);
void m6502_lda_absy(M6502Buf *b, uint16_t addr);
void m6502_lda_indy(M6502Buf *b, uint8_t zp);

void m6502_ldx_imm(M6502Buf *b, uint8_t n);
void m6502_ldx_zp(M6502Buf *b, uint8_t zp);
void m6502_ldy_imm(M6502Buf *b, uint8_t n);
void m6502_ldy_zp(M6502Buf *b, uint8_t zp);

void m6502_sta_zp(M6502Buf *b, uint8_t zp);
void m6502_sta_zpx(M6502Buf *b, uint8_t zp);
void m6502_sta_abs(M6502Buf *b, uint16_t addr);
void m6502_sta_absx(M6502Buf *b, uint16_t addr);
void m6502_sta_absy(M6502Buf *b, uint16_t addr);
void m6502_sta_indy(M6502Buf *b, uint8_t zp);

void m6502_stx_zp(M6502Buf *b, uint8_t zp);
void m6502_sty_zp(M6502Buf *b, uint8_t zp);

/* Transfers & Stack */
void m6502_tax(M6502Buf *b);
void m6502_txa(M6502Buf *b);
void m6502_tay(M6502Buf *b);
void m6502_tya(M6502Buf *b);
void m6502_pha(M6502Buf *b);
void m6502_pla(M6502Buf *b);

/* Flags */
void m6502_clc(M6502Buf *b);
void m6502_sec(M6502Buf *b);
void m6502_cld(M6502Buf *b);
void m6502_sei(M6502Buf *b);
void m6502_cli(M6502Buf *b);

/* Arithmetic & Logic */
void m6502_adc_imm(M6502Buf *b, uint8_t n);
void m6502_adc_zp(M6502Buf *b, uint8_t zp);
void m6502_sbc_imm(M6502Buf *b, uint8_t n);
void m6502_sbc_zp(M6502Buf *b, uint8_t zp);
void m6502_and_imm(M6502Buf *b, uint8_t n);
void m6502_and_zp(M6502Buf *b, uint8_t zp);
void m6502_ora_imm(M6502Buf *b, uint8_t n);
void m6502_ora_zp(M6502Buf *b, uint8_t zp);
void m6502_eor_imm(M6502Buf *b, uint8_t n);
void m6502_eor_zp(M6502Buf *b, uint8_t zp);
void m6502_cmp_imm(M6502Buf *b, uint8_t n);
void m6502_cmp_zp(M6502Buf *b, uint8_t zp);
void m6502_cpx_imm(M6502Buf *b, uint8_t n);
void m6502_cpy_imm(M6502Buf *b, uint8_t n);

void m6502_inc_zp(M6502Buf *b, uint8_t zp);
void m6502_dec_zp(M6502Buf *b, uint8_t zp);
void m6502_inx(M6502Buf *b);
void m6502_dex(M6502Buf *b);
void m6502_iny(M6502Buf *b);
void m6502_dey(M6502Buf *b);

/* Shifts & Rotates */
void m6502_asl_a(M6502Buf *b);
void m6502_asl_zp(M6502Buf *b, uint8_t zp);
void m6502_lsr_a(M6502Buf *b);
void m6502_lsr_zp(M6502Buf *b, uint8_t zp);
void m6502_rol_a(M6502Buf *b);
void m6502_rol_zp(M6502Buf *b, uint8_t zp);
void m6502_ror_a(M6502Buf *b);
void m6502_ror_zp(M6502Buf *b, uint8_t zp);

/* Branches & Jumps */
void m6502_bcc(M6502Buf *b, int8_t rel);
void m6502_bcs(M6502Buf *b, int8_t rel);
void m6502_beq(M6502Buf *b, int8_t rel);
void m6502_bne(M6502Buf *b, int8_t rel);
void m6502_bmi(M6502Buf *b, int8_t rel);
void m6502_bpl(M6502Buf *b, int8_t rel);

void m6502_jmp(M6502Buf *b, uint16_t addr);
void m6502_jsr(M6502Buf *b, uint16_t addr);
void m6502_rts(M6502Buf *b);
void m6502_brk(M6502Buf *b);
void m6502_nop(M6502Buf *b);

#endif
