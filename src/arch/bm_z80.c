/* ============================================================================
 * CFabric — Z80 binary emitter: CP/M .COM, ZX Spectrum .SNA, MSX1 .ROM
 * ============================================================================ */
#include "cfabric_ir.h"
#include "z80_enc.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CPM_ORG 0x0100u

static bool ends_with(const char *s, const char *suf) {
    size_t sl = strlen(s), xl = strlen(suf);
    return sl >= xl && strcmp(s + sl - xl, suf) == 0;
}

static void write_sna(const char *out_path, const uint8_t *code, uint32_t code_len,
                      uint32_t entry_off, const uint8_t *str_pool, uint32_t str_len) {
    /* 48K .SNA: 27-byte header + 49152 bytes RAM (0x4000..0xFFFF) */
    uint8_t hdr[27];
    memset(hdr, 0, sizeof(hdr));
    hdr[0] = 0x3fu;                 /* I */
    hdr[19] = 0x01u;                /* IFF2 = 1 (EI) */
    hdr[23] = 0x00u; hdr[24] = 0xffu; /* SP = 0xFF00 */
    hdr[25] = 0x01u;                /* IM 1 */
    hdr[26] = 0x00u;                /* border = black */

    uint8_t *ram = (uint8_t *)calloc(1, 49152u);
    if (!ram) cf_die(0, "out of memory for .SNA");

    /* Copy code at 0x8000 (offset 0x4000 in 48K RAM) */
    if (code_len > 0 && 0x4000u + code_len <= 49152u)
        memcpy(ram + 0x4000u, code, code_len);
    if (str_len > 0 && 0x4000u + code_len + str_len <= 49152u)
        memcpy(ram + 0x4000u + code_len, str_pool, str_len);

    /* Stack at 0xFF00 (ram + 0xBF00): return address 0x8000 + entry_off, then 0xFFFE (HALT) */
    uint16_t start_pc = (uint16_t)(0x8000u + entry_off);
    ram[0xbf00u] = (uint8_t)(start_pc & 0xffu);
    ram[0xbf01u] = (uint8_t)(start_pc >> 8);
    ram[0xbf02u] = 0xfeu;
    ram[0xbf03u] = 0xffu;
    ram[0xbffeu] = 0x76u; /* HALT */
    ram[0xbfffu] = 0x18u; /* JR -2 (infinite halt) */

    FILE *f = fopen(out_path, "wb");
    if (!f) { free(ram); cf_die(0, "cannot open '%s'", out_path); }
    fwrite(hdr, 1, sizeof(hdr), f);
    fwrite(ram, 1, 49152u, f);
    fclose(f);
    free(ram);
}

static void write_msx_rom(const char *out_path, const uint8_t *code, uint32_t code_len,
                          uint32_t entry_off, const uint8_t *str_pool, uint32_t str_len) {
    /* 16KB MSX1 cartridge ROM at 0x4000..0x7FFF */
    uint8_t *rom = (uint8_t *)calloc(1, 16384u);
    if (!rom) cf_die(0, "out of memory for .ROM");

    /* MSX ROM header: "AB", INIT=0x400A, stub at 0x400A sets SP=0xF380, CALLs main, HALT */
    rom[0] = 'A'; rom[1] = 'B';
    rom[2] = 0x0au; rom[3] = 0x40u; /* INIT = 0x400A */

    Z80Buf b = { rom + 0x0au, 0, 7 };
    z80_di(&b);
    z80_ld_rr_nn(&b, Z80_RP_SP, 0xf380u);
    z80_call(&b, (uint16_t)(0x4011u + entry_off));
    rom[0x0au + 7] = 0x76u; /* HALT */

    if (code_len > 0 && 0x11u + code_len <= 16384u)
        memcpy(rom + 0x11u, code, code_len);
    if (str_len > 0 && 0x11u + code_len + str_len <= 16384u)
        memcpy(rom + 0x11u + code_len, str_pool, str_len);

    FILE *f = fopen(out_path, "wb");
    if (!f) { free(rom); cf_die(0, "cannot open '%s'", out_path); }
    fwrite(rom, 1, 16384u, f);
    fclose(f);
    free(rom);
}

void cf_bm_z80_write_com(const char *out_path, const uint8_t *code, uint32_t code_len,
                         uint32_t entry_off, uint32_t init_off, bool has_init,
                         const uint8_t *str_pool, uint32_t str_len, uint32_t data_used) {
    (void)data_used;
    if (ends_with(out_path, ".sna")) {
        write_sna(out_path, code, code_len, entry_off, str_pool, str_len);
        return;
    }
    if (ends_with(out_path, ".rom")) {
        write_msx_rom(out_path, code, code_len, entry_off, str_pool, str_len);
        return;
    }

    uint8_t stub[16];
    Z80Buf b = { stub, 0, sizeof(stub) };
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
