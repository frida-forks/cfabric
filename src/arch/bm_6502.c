/* ============================================================================
 * CFabric — MOS 6502 binary emitter: Raw .bin, C64 .prg, Apple II .a2, Apple I .a1/.mon
 * ============================================================================ */
#include "cfabric_ir.h"
#include "m6502_enc.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define ZP_SP 0x0Au

static bool ends_with(const char *s, const char *suf) {
    size_t sl = strlen(s), xl = strlen(suf);
    return sl >= xl && strcmp(s + sl - xl, suf) == 0;
}

static void emit_startup_stub(uint8_t *stub, uint16_t stack_top, uint16_t code_base,
                              uint32_t entry_off, uint32_t init_off, bool has_init,
                              bool use_brk) {
    M6502Buf b = { stub, 0, 16u };
    m6502_cld(&b);
    m6502_lda_imm(&b, (uint8_t)(stack_top & 0xffu));
    m6502_sta_zp(&b, ZP_SP);
    m6502_lda_imm(&b, (uint8_t)(stack_top >> 8));
    m6502_sta_zp(&b, ZP_SP + 1u);
    if (has_init) {
        m6502_jsr(&b, (uint16_t)(code_base + init_off));
    } else {
        m6502_nop(&b); m6502_nop(&b); m6502_nop(&b);
    }
    m6502_jsr(&b, (uint16_t)(code_base + entry_off));
    if (use_brk) m6502_brk(&b);
    else m6502_rts(&b);
}

void cf_bm_6502_write(const char *out_path, const uint8_t *code, uint32_t code_len,
                      uint32_t entry_off, uint32_t init_off, bool has_init,
                      const uint8_t *str_pool, uint32_t str_len, uint32_t data_used) {
    (void)data_used;
    uint16_t code_base = g_cf.m6502_code_base ? g_cf.m6502_code_base : 0x0810u;
    uint16_t stack_top = g_cf.m6502_stack_top ? g_cf.m6502_stack_top : 0x9FFFu;
    bool is_prg = ends_with(out_path, ".prg");
    bool is_mon = ends_with(out_path, ".mon");
    bool is_raw = !is_prg && !ends_with(out_path, ".a2") && !ends_with(out_path, ".a1") && !is_mon;

    uint8_t stub[16];
    emit_startup_stub(stub, stack_top, code_base, entry_off, init_off, has_init, is_raw);

    if (is_mon) {
        /* Wozmon hex format starting at $0300 */
        uint32_t total = 16u + code_len + str_len;
        uint8_t *img = (uint8_t *)malloc(total);
        if (!img) cf_die(0, "out of memory for .mon");
        memcpy(img, stub, 16u);
        if (code_len > 0) memcpy(img + 16u, code, code_len);
        if (str_len > 0) memcpy(img + 16u + code_len, str_pool, str_len);

        FILE *f = fopen(out_path, "w");
        if (!f) { free(img); cf_die(0, "cannot open '%s'", out_path); }
        uint16_t addr = 0x0300u;
        for (uint32_t i = 0; i < total; i++) {
            if ((i & 7u) == 0u) fprintf(f, "%s%04X:", i ? "\n" : "", (unsigned)(addr + i));
            fprintf(f, " %02X", img[i]);
        }
        fprintf(f, "\n0300R\n");
        fclose(f);
        free(img);
        return;
    }

    FILE *f = fopen(out_path, "wb");
    if (!f) cf_die(0, "cannot open 6502 output '%s'", out_path);

    if (is_prg) {
        /* 2-byte load addr ($0801) + 12-byte BASIC "10 SYS 2061" stub */
        static const uint8_t prg_hdr[14] = {
            0x01, 0x08,                         /* Load address $0801 */
            0x0b, 0x08,                         /* Next BASIC line at $080B */
            0x0a, 0x00,                         /* Line number 10 */
            0x9e,                               /* SYS token */
            '2', '0', '6', '1',                 /* "2061" ($080D) */
            0x00,                               /* End of line */
            0x00, 0x00                          /* End of BASIC program */
        };
        if (fwrite(prg_hdr, 1, sizeof(prg_hdr), f) != sizeof(prg_hdr)) {
            fclose(f); cf_die(0, "failed writing .prg header");
        }
    }

    if (fwrite(stub, 1, sizeof(stub), f) != sizeof(stub) ||
        (code_len > 0 && fwrite(code, 1, code_len, f) != code_len) ||
        (str_len > 0 && fwrite(str_pool, 1, str_len, f) != str_len)) {
        fclose(f);
        cf_die(0, "failed writing 6502 output '%s'", out_path);
    }
    fclose(f);
}
