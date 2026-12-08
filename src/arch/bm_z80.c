/* ============================================================================
 * CFabric — Z80 CP/M .COM binary emitter (ORG 0x0100)
 * ============================================================================ */
#include "cfabric_ir.h"
#include "z80_enc.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CPM_ORG 0x0100u

void cf_bm_z80_write_com(const char *out_path, const uint8_t *code, uint32_t code_len,
                         uint32_t entry_off, uint32_t init_off, bool has_init,
                         const uint8_t *str_pool, uint32_t str_len, uint32_t data_used) {
    (void)data_used;
    uint8_t stub[16];
    Z80Buf b = { stub, 0, sizeof(stub) };

    /* Stub layout (fixed 12 bytes before code):
     *   0x0100: CALL init (3 bytes) or 3x NOP
     *   0x0103: CALL main (3 bytes)
     *   0x0106: LD C, 0   (2 bytes)
     *   0x0108: CALL 0005 (3 bytes) -> BDOS System Reset
     *   0x010B: RET       (1 byte)
     */
    const uint32_t stub_len = 12u;
    uint16_t code_base = (uint16_t)(CPM_ORG + stub_len);

    if (has_init) {
        z80_call(&b, (uint16_t)(code_base + init_off));
    } else {
        z80_nop(&b); z80_nop(&b); z80_nop(&b);
    }
    z80_call(&b, (uint16_t)(code_base + entry_off));
    z80_ld_r_n(&b, Z80_R_C, 0x00u);
    z80_call(&b, 0x0005u);
    z80_ret(&b);

    FILE *f = fopen(out_path, "wb");
    if (!f) cf_die(0, "cannot open Z80 output '%s'", out_path);

    if (fwrite(stub, 1, stub_len, f) != stub_len ||
        (code_len > 0 && fwrite(code, 1, code_len, f) != code_len) ||
        (str_len > 0 && fwrite(str_pool, 1, str_len, f) != str_len)) {
        fclose(f);
        cf_die(0, "failed writing Z80 output '%s'", out_path);
    }
    fclose(f);
}
