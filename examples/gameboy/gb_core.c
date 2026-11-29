/* ============================================================================
 * GB_CORE.C — LR35902 CPU core, memory map, timer, interrupts, serial. Phase 1.
 *
 * Scope (deliberately):
 *   - full opcode set (base 256 + CB 256), instruction-level timing with a
 *     canonical T-cycle table; conditional ops add their taken cost; CB ops
 *     add 4 (reg), 12 ((HL)), 8 (BIT n,(HL)) over the 4-cycle prefix;
 *   - DIV/TIMA/TMA/TAC, chunk-accumulated per instruction with the 4-cycle
 *     reload delay;
 *   - MBC1 banking (mode register stored, RAM banking absent: no cart RAM);
 *   - serial capture: FF02 write with bit 7 appends FF01 to gb_serial and
 *     raises the serial interrupt -- blargg's ROM suites self-report this way;
 *   - interrupts: IE/IF, EI-with-one-instruction-delay, RETI, HALT (wakes on
 *     any unmasked pending IRQ; with IME=0 execution simply continues -- the
 *     HALT bug is not emulated; illegal opcodes are quiet 4-cycle NOPs).
 *   - no PPU, no APU: their registers are plain RAM that reads back.
 *
 * Constraints: no stdio, no malloc, no 3-D arrays, no variadic definitions;
 * dispatch is a function-pointer table (bench/gb_dispatch_spike.c: >100x
 * realtime headroom). Everything is static; the CLI and later the tigr cart
 * include this file directly, juggler-style. Family ops read curOp, keeping
 * the function count small and the dispatch pure.
 * ========================================================================== */
#ifndef GB_CORE_C
#define GB_CORE_C

#include <stdint.h>

/* ---- register file ---- */
static uint8_t  rA, rF, rB, rC, rD, rE, rH, rL;
/* joypad: two groups, bit set = pressed (group selected by P1 bits 4/5) */
static uint8_t  gb_keys_btn;                 /* A B Select Start -> bits 0,1,2,3 */
static uint8_t  gb_keys_dpad;                /* Right Left Up Down -> bits 0,1,2,3 */
static uint16_t rSP, rPC;
static uint8_t  rIME;
static uint8_t  rHalted;
static uint8_t  imePend;        /* EI: takes effect after the next instruction */
static uint16_t curOp;          /* opcode being executed (families read it) */
static uint32_t gb_trace_left;  /* early-instruction trace ring */
static uint16_t gb_trace_pc[256];
static uint8_t  gb_trace_op[256];
static uint16_t gb_trace_n;

#define GF_Z 0x80
#define GF_N 0x40
#define GF_H 0x20
#define GF_C 0x10

/* ---- memory ---- */
static uint8_t *gb_rom;                      /* cart bytes, borrowed */
static uint32_t gb_rom_size;
static uint8_t  cartType;                    /* 0 ROM-only, 1 MBC1, 5 MBC5 */
static uint16_t romBank;                     /* bank mapped at 0x4000 (9-bit on MBC5) */
static uint8_t  eramBank;                    /* cart RAM bank (MBC5, 4 banks = 32 KB) */
static uint8_t  vram[8192];
static uint8_t  wram[8192];
static uint8_t  oam[160];
static uint8_t  hram[128];                   /* FF80-FFFF; hram[127] = IE */
static uint8_t  io[0x80];                    /* FF00-FF7F */
static uint8_t  eram[4 * 8192];              /* cart RAM at A000-BFFF, 4 banks */
static uint8_t  ramEnabled;                  /* RAM enable gate (0x0A) */
static uint64_t gb_cyc;                      /* total T-cycles executed */

#define IF_REG  io[0x0F]
#define IE_REG  hram[127]


/* ---- PPU (phase 2): scanline renderer ----
 * Line = 456 T-cycles; modes: 2 at 0..79 (OAM), 3 at 80..251 (draw), 0 at
 * 252+(hblank); lines 144..153 = mode 1 VBlank. A line is rendered when the
 * hblank edge is crossed (one scanline latency, like real hardware where the
 * pixels were still shifting out). STAT IRQs fire on entering mode 0/1/2 and
 * on the LYC==LY edge, each gated by its STAT enable bit. Framebuffer holds
 * raw shade indices 0..3 (DMG), converted to RGB by the cart/CLI. */
static uint8_t  gb_ly;              /* 0..153 current scanline */
static uint16_t gb_lline;           /* T-cycle inside line, 0..455 */
static uint8_t  gb_vblank_fired;    /* set on the 143->144 edge */
static uint16_t gb_wly;             /* window internal line counter */
static uint8_t  gb_fb[144][160];

static uint8_t  gb_read8(uint16_t a);
static void     gb_write8(uint16_t a, uint8_t v);

static uint8_t gb_stat_mode(void) {
    if (gb_ly >= 144) return 1;
    if (gb_lline < 80) return 2;
    if (gb_lline < 252) return 3;
    return 0;
}

static void gb_render_line(uint8_t ly) {
    uint8_t lcdc = io[0x40];
    uint8_t row[160];
    uint8_t i, x;

    if (!(lcdc & 0x80u)) {                          /* LCD off: white line */
        for (x = 0; x < 160; x++) gb_fb[ly][x] = 0;
        return;
    }

    /* --- background / window (color indices before BGP, for OBJ priority) --- */
    for (x = 0; x < 160; x++) row[x] = 0;
    if (lcdc & 0x01u) {
        uint16_t mapbase = (lcdc & 0x08u) ? 0x1C00u : 0x1800u;
        uint8_t  signed_map = !(lcdc & 0x10u);
        uint8_t scy = io[0x42], scx = io[0x43];
        uint16_t my = (uint16_t)(((scy + ly) & 0xFFu) >> 3);
        uint8_t  finy = (uint8_t)(((scy + ly) & 7u));
        uint8_t tlo = vram[(mapbase + my * 32u) & 0x1FFFu];
        (void)tlo;
        for (x = 0; x < 160; x++) {
            uint16_t mx = (uint16_t)(((scx + x) & 0xFFu) >> 3);
            uint8_t  finx = (uint8_t)(((scx + x) & 7u));
            uint8_t  idx = vram[(mapbase + my * 32u + mx) & 0x1FFFu];
            uint16_t taddr;
            uint8_t  ta, tb, col;
            if (signed_map) taddr = (uint16_t)(0x1000u + (int16_t)((int8_t)idx) * 16u);
            else            taddr = (uint16_t)(idx * 16u);
            ta = vram[(taddr + finy * 2u) & 0x1FFFu];
            tb = vram[(taddr + finy * 2u + 1u) & 0x1FFFu];
            col = (uint8_t)(((tb >> (7 - finx)) & 1u) << 1) | (uint8_t)((ta >> (7 - finx)) & 1u);
            row[x] = col;
        }
    }

    /* --- window overlay --- */
    if ((lcdc & 0x20u) && ly >= io[0x4A] && io[0x4B] < 167u) {
        uint16_t wmap = (lcdc & 0x40u) ? 0x1C00u : 0x1800u;
        uint8_t  signed_map = !(lcdc & 0x10u);
        uint16_t my = (uint16_t)(gb_wly >> 3);
        uint8_t  finy = (uint8_t)(gb_wly & 7u);
        for (x = 0; x < 160; x++) {
            int wx = (int)io[0x4B] - 7;
            int rx = (int)x - wx;
            uint8_t idx, ta, tb, col;
            uint16_t taddr;
            if (rx < 0) continue;
            idx = vram[(wmap + my * 32u + (uint16_t)(rx >> 3)) & 0x1FFFu];
            if (signed_map) taddr = (uint16_t)(0x1000u + (int16_t)((int8_t)idx) * 16u);
            else            taddr = (uint16_t)(idx * 16u);
            ta = vram[(taddr + finy * 2u) & 0x1FFFu];
            tb = vram[(taddr + finy * 2u + 1u) & 0x1FFFu];
            row[x] = (uint8_t)((((tb >> (7 - (rx & 7))) & 1u) << 1) |
                               ((ta >> (7 - (rx & 7))) & 1u));
        }
        gb_wly++;                                    /* hardware: one per drawn line */
    }

    /* apply BGP */
    for (x = 0; x < 160; x++)
        gb_fb[ly][x] = (uint8_t)((io[0x47] >> (row[x] * 2u)) & 3u);

    /* --- sprites (first 10 in OAM order win; drawn back to front) --- */
    if (lcdc & 0x02u) {
        uint8_t picked[10][4];
        int np = 0, h = (lcdc & 0x04u) ? 16 : 8, k;
        for (i = 0; i < 40 && np < 10; i++) {
            uint16_t oy = (uint16_t)(oam[i * 4] - 16u);
            int dy = (int)ly - oy;
            if (dy >= 0 && dy < h) {
                picked[np][0] = oam[i * 4];
                picked[np][1] = oam[i * 4 + 1];
                picked[np][2] = oam[i * 4 + 2];
                picked[np][3] = oam[i * 4 + 3];
                np++;
            }
        }
        for (k = np - 1; k >= 0; k--) {
            uint8_t oy = picked[k][0], ox = picked[k][1];
            uint8_t tile = picked[k][2], attr = picked[k][3];
            uint8_t pal = (attr & 0x10u) ? io[0x49] : io[0x48];
            int dy = (int)ly - ((int)oy - 16);
            int rowoff = (attr & 0x40u) ? (h - 1 - dy) : dy;
            uint16_t taddr = tile & (h == 16 ? 0xFEu : 0xFFu);
            uint8_t ta, tb;
            int px0 = (int)ox - 8, px;
            if (h == 16 && rowoff >= 8) taddr = (uint16_t)((taddr & 0xFEu) | 1u);
            rowoff &= 7u;
            ta = vram[(taddr * 16u + rowoff * 2u) & 0x1FFFu];
            tb = vram[(taddr * 16u + rowoff * 2u + 1u) & 0x1FFFu];
            for (px = 0; px < 8; px++) {
                int sx = px0 + px;
                int bit = (attr & 0x20u) ? px : (7 - px);
                uint8_t col;
                if (sx < 0 || sx >= 160) continue;
                col = (uint8_t)((((tb >> bit) & 1u) << 1) | ((ta >> bit) & 1u));
                if (col == 0) continue;                      /* transparent */
                if ((attr & 0x80u) && row[sx] != 0) continue; /* OBJ behind BG */
                gb_fb[ly][sx] = (uint8_t)((pal >> (col * 2u)) & 3u);
                row[sx] = 0;                                 /* sprite wins over other OBJs */
            }
        }
    }
}

static void gb_ppu_cycle(void) {
    uint8_t old_ly = gb_ly;
    uint16_t old_lline = gb_lline;
    uint8_t old_mode = gb_stat_mode();

    gb_lline++;
    if (gb_lline >= 456u) {
        gb_lline = 0;
        gb_ly++;
        if (gb_ly == 144u) {
            IF_REG = (uint8_t)(IF_REG | 1u);
            if (io[0x41] & 0x10u) IF_REG = (uint8_t)(IF_REG | 2u);
            gb_vblank_fired = 1;
        }
        if (gb_ly > 153u) { gb_ly = 0; gb_wly = 0; }
    } else if (gb_ly < 144u) {
        if (old_lline == 251u) {                             /* hblank edge */
            if (io[0x41] & 0x08u) IF_REG = (uint8_t)(IF_REG | 2u);
        }
    }
    /* mode-2 edge fires only on entry into a visible line */
    if (gb_ly != old_ly && gb_ly < 144u) {
        if (io[0x41] & 0x20u) IF_REG = (uint8_t)(IF_REG | 2u);
        gb_lline = 0;                                        /* safety alignment */
    }
    /* render line when hblank edge crossed */
    if (old_lline == 251u && gb_ly < 144u && old_mode != 0)
        gb_render_line(gb_ly);
    /* LYC compare edge */
    if ((uint8_t)io[0x45] == gb_ly) {
        if (!(io[0x41] & 0x40u)) {                           /* not yet latched */
            io[0x41] = (uint8_t)(io[0x41] | 0x40u);
            if (io[0x41] & 0x40u) {
                if (((io[0x41] >> 6) & 1u)) IF_REG = (uint8_t)(IF_REG | 2u);
            }
        }
    } else io[0x41] = (uint8_t)(io[0x41] & ~0x40u);
}

/* OAM DMA: FF46 write copies 160 bytes immediately. The 160-cycle bus stall
 * is not modeled (documented). */
static void gb_oam_dma(uint8_t page) {
    int i;
    uint16_t src = (uint16_t)(page << 8);
    for (i = 0; i < 160; i++) oam[i] = gb_read8((uint16_t)(src + i));
}

/* window internal line resets when LY wraps */
/* ---- timer ---- */
static uint16_t divCnt;                      /* ticks every T-cycle; DIV = high byte */
static uint8_t  tima, tma;
static uint16_t tacAcc;                      /* accumulated T-cycles inside the period */
static uint8_t  timaReload;                  /* pending reload delay (T-cycles) */
static const uint16_t tacPeriod[4] = { 1024, 16, 64, 256 };

/* ---- serial capture ---- */
static char     gb_serial[8192];
static uint16_t serialTimer;                 /* T-cycles until transfer completes */
static uint32_t gb_serial_len;

/* ---- 8-bit register pointer table (index 6 = (HL), built at reset:
 * file-scope initialisation with data addresses is not a CFabric feature,
 * function-address tables are) ---- */
static uint8_t *regp[8];

static uint8_t gb_read8(uint16_t a);
static void    gb_write8(uint16_t a, uint8_t v);
static uint8_t gb_base_cycles(uint16_t op);

static uint16_t pair_get(int i) {
    if (i == 0) return (uint16_t)((rB << 8) | rC);
    if (i == 1) return (uint16_t)((rD << 8) | rE);
    if (i == 2) return (uint16_t)((rH << 8) | rL);
    return rSP;
}
static void pair_set(int i, uint16_t v) {
    if (i == 0) { rB = (uint8_t)(v >> 8); rC = (uint8_t)v; }
    else if (i == 1) { rD = (uint8_t)(v >> 8); rE = (uint8_t)v; }
    else if (i == 2) { rH = (uint8_t)(v >> 8); rL = (uint8_t)v; }
    else rSP = v;
}

static uint8_t reg8(int i) {
    if (i == 6) return gb_read8((uint16_t)((rH << 8) | rL));
    return *regp[i];
}
static void reg8_set(int i, uint8_t v) {
    if (i == 6) gb_write8((uint16_t)((rH << 8) | rL), v);
    else *regp[i] = v;
}

static uint8_t fetch8(void) {
    uint8_t v = gb_read8(rPC);
    rPC++;
    return v;
}
static uint16_t fetch16(void) {
    uint16_t lo = fetch8(), hi = fetch8();
    return (uint16_t)(lo | ((uint16_t)hi << 8));
}
static void push16(uint16_t v) {
    rSP--;
    gb_write8(rSP, (uint8_t)(v >> 8));
    rSP--;
    gb_write8(rSP, (uint8_t)v);
}
static uint16_t pop16(void) {
    uint16_t lo = gb_read8(rSP), hi = gb_read8((uint16_t)(rSP + 1));
    rSP += 2;
    return (uint16_t)(lo | ((uint16_t)hi << 8));
}

/* cond code: 0 NZ, 1 Z, 2 NC, 3 C — bit1 picks the flag, bit0 the polarity
 * (bit0=0 tests the flag CLEAR: NZ/NC; bit0=1 tests it SET: Z/C). */
static uint8_t cond(int t) {
    uint8_t set = (t & 2) ? (rF & GF_C) : (rF & GF_Z);
    return (t & 1) ? (uint8_t)(set != 0) : (uint8_t)(set == 0);
}

/* ---- ALU ---- */
static void alu(int fam, uint8_t v) {
    uint8_t a = rA;
    uint32_t res;
    uint8_t F = 0;
    if (fam == 0) {                                    /* ADD */
        res = (uint32_t)a + v;
        if ((res & 0xFFu) == 0) F |= GF_Z;
        if (((a & 0xFu) + (v & 0xFu)) > 0xF) F |= GF_H;
        if (res > 0xFFu) F |= GF_C;
        rA = (uint8_t)res;
    } else if (fam == 1) {                             /* ADC */
        uint8_t c = (rF & GF_C) ? 1u : 0u;
        res = (uint32_t)a + v + c;
        if ((res & 0xFFu) == 0) F |= GF_Z;
        if (((a & 0xFu) + (v & 0xFu) + c) > 0xF) F |= GF_H;
        if (res > 0xFFu) F |= GF_C;
        rA = (uint8_t)res;
    } else if (fam == 2) {                             /* SUB */
        res = (uint32_t)a - v;
        F |= GF_N;
        if ((res & 0xFFu) == 0) F |= GF_Z;
        if (((a & 0xFu) - (v & 0xFu)) > 0xF) F |= GF_H;
        if (a < v) F |= GF_C;
        rA = (uint8_t)res;
    } else if (fam == 3) {                             /* SBC */
        uint8_t c = (rF & GF_C) ? 1u : 0u;
        res = (uint32_t)a - (uint32_t)v - c;
        F |= GF_N;
        if ((res & 0xFFu) == 0) F |= GF_Z;
        if (((a & 0xFu) - (v & 0xFu) - c) > 0xF) F |= GF_H;
        if (res > 0xFFFFu) F |= GF_C;
        rA = (uint8_t)res;
    } else if (fam == 4) {                             /* AND */
        rA = (uint8_t)(a & v);
        F = (uint8_t)((rA == 0 ? GF_Z : 0) | GF_H);
    } else if (fam == 5) {                             /* XOR */
        rA = (uint8_t)(a ^ v);
        F = (rA == 0 ? GF_Z : 0);
    } else if (fam == 6) {                             /* OR */
        rA = (uint8_t)(a | v);
        F = (rA == 0 ? GF_Z : 0);
    } else {                                           /* CP */
        res = (uint32_t)a - v;
        F |= GF_N;
        if ((res & 0xFFu) == 0) F |= GF_Z;
        if (((a & 0xFu) - (v & 0xFu)) > 0xF) F |= GF_H;
        if (a < v) F |= GF_C;
    }
    rF = F;
}

static uint8_t extraCyc;

/* ---- opcode functions (families key off curOp) ---- */
static void op_halt(void)   { rHalted = 1; }
static void op_stop(void)   { rHalted = 1; }
static void op_nop(void)    { }
static void op_ld_rr(void)  { reg8_set((int)((curOp >> 3) & 7), reg8((int)(curOp & 7))); }
static void op_ld_r_imm(void) { uint8_t v = fetch8(); reg8_set((int)((curOp >> 3) & 7), v); }

static void op_ld_rp_imm(void) { uint16_t v = fetch16(); pair_set((int)((curOp >> 4) & 3), v); }

static void op_inc_r(void) {
    int i = (int)((curOp >> 3) & 7);
    uint8_t v = reg8(i), res = (uint8_t)(v + 1);
    uint8_t F = (uint8_t)(rF & GF_C);
    if (res == 0) F |= GF_Z;
    if ((v & 0xFu) == 0xF) F |= GF_H;
    reg8_set(i, res);
    rF = F;
}
static void op_dec_r(void) {
    int i = (int)((curOp >> 3) & 7);
    uint8_t v = reg8(i), res = (uint8_t)(v - 1);
    uint8_t F = (uint8_t)((rF & GF_C) | GF_N);
    if (res == 0) F |= GF_Z;
    if ((v & 0xFu) == 0) F |= GF_H;
    reg8_set(i, res);
    rF = F;
}
static void op_inc_rp(void) { int i = (int)((curOp >> 4) & 3); pair_set(i, (uint16_t)(pair_get(i) + 1)); }
static void op_dec_rp(void) { int i = (int)((curOp >> 4) & 3); pair_set(i, (uint16_t)(pair_get(i) - 1)); }

static void op_alu_r(void)  { alu((int)((curOp >> 3) & 7), reg8((int)(curOp & 7))); }
static void op_alu_imm(void) { uint8_t v = fetch8(); alu((int)((curOp >> 3) & 7), v); }

static void op_add_hl_rp(void) {
    int i = (int)((curOp >> 4) & 3);
    uint16_t hl = (uint16_t)((rH << 8) | rL), v = pair_get(i);
    uint32_t res = (uint32_t)hl + v;
    uint8_t F = (uint8_t)(rF & GF_Z);
    if (((hl & 0xFFFu) + (v & 0xFFFu)) > 0xFFFu) F |= GF_H;
    if (res > 0xFFFFu) F |= GF_C;
    rH = (uint8_t)(res >> 8);
    rL = (uint8_t)res;
    rF = F;
}

static void op_rlca(void) {
    uint8_t c = (uint8_t)((rA >> 7) & 1u);
    rA = (uint8_t)((rA << 1) | c);
    rF = c ? GF_C : 0;
}
static void op_rrca(void) {
    uint8_t c = (uint8_t)(rA & 1u);
    rA = (uint8_t)((rA >> 1) | (uint8_t)(c << 7));
    rF = c ? GF_C : 0;
}
static void op_rla(void) {
    uint8_t c = (uint8_t)((rA >> 7) & 1u);
    rA = (uint8_t)((rA << 1) | (uint8_t)((rF & GF_C) ? 1u : 0u));
    rF = c ? GF_C : 0;
}
static void op_rra(void) {
    uint8_t c = (uint8_t)(rA & 1u);
    rA = (uint8_t)((rA >> 1) | (uint8_t)((rF & GF_C) ? 0x80u : 0u));
    rF = c ? GF_C : 0;
}

static void op_daa(void) {
    uint8_t a = rA;
    if (!(rF & GF_N)) {
        if ((rF & GF_C) || a > 0x99) { a += 0x60; rF |= GF_C; }
        if ((rF & GF_H) || (a & 0xFu) > 9) a += 0x06;
    } else {
        if (rF & GF_C) a -= 0x60;
        if (rF & GF_H) a -= 0x06;
    }
    rA = a;
    rF = (uint8_t)((rF & (GF_N | GF_C)) | (rA == 0 ? GF_Z : 0));  /* N kept, H cleared */
}
static void op_cpl(void) { rA = (uint8_t)(~rA); rF = (uint8_t)(rF | GF_N | GF_H); }
static void op_scf(void) { rF = (uint8_t)((rF & GF_Z) | GF_C); }
static void op_ccf(void) { rF = (uint8_t)((rF & GF_Z) | ((rF & GF_C) ? 0u : GF_C)); }

static void op_jr(void)   { int8_t o = (int8_t)fetch8(); rPC = (uint16_t)(rPC + o); }
static void op_jr_cc(void) {
    int8_t o = (int8_t)fetch8();
    if (cond((curOp >> 3) & 3)) { rPC = (uint16_t)(rPC + o); extraCyc += 4; }
}
static void op_jp(void)   { rPC = fetch16(); }
static void op_jp_cc(void) {
    uint16_t a = fetch16();
    if (cond((curOp >> 3) & 3)) { rPC = a; extraCyc += 4; }
}
static void op_jp_hl(void) { rPC = (uint16_t)((rH << 8) | rL); }
static void op_call(void)  { uint16_t a = fetch16(); push16(rPC); rPC = a; }
static void op_call_cc(void) {
    uint16_t a = fetch16();
    if (cond((curOp >> 3) & 3)) { push16(rPC); rPC = a; extraCyc += 12; }
}
static void op_ret(void)   { rPC = pop16(); }
static void op_ret_cc(void) {
    if (cond((curOp >> 3) & 3)) { rPC = pop16(); extraCyc += 12; }
}
static void op_reti(void)  { rPC = pop16(); rIME = 1; }
static void op_rst(void)   { push16(rPC); rPC = (uint16_t)(curOp & 0x38); }
static void op_push(void) {
    int i = (int)((curOp >> 4) & 3);
    /* (op>>4)&3 indexes BC,DE,HL,AF for push/pop -- pair_get(3) is SP! */
    uint16_t v = (i == 3) ? (uint16_t)((rA << 8) | rF) : pair_get(i);
    push16(v);
}
static void op_pop(void) {
    uint16_t v = pop16();
    int i = (int)((curOp >> 4) & 3);
    if (i == 3) { rA = (uint8_t)(v >> 8); rF = (uint8_t)(v & 0xF0); }  /* AF: low nibble of F is 0 */
    else pair_set(i, v);
}

static void op_ld_hli_a(void) {
    uint16_t hl = (uint16_t)((rH << 8) | rL);
    gb_write8(hl, rA);
    hl++;
    rH = (uint8_t)(hl >> 8);
    rL = (uint8_t)hl;
}
static void op_ld_hld_a(void) {
    uint16_t hl = (uint16_t)((rH << 8) | rL);
    gb_write8(hl, rA);
    hl--;
    rH = (uint8_t)(hl >> 8);
    rL = (uint8_t)hl;
}
static void op_ld_a_hli(void) {
    uint16_t hl = (uint16_t)((rH << 8) | rL);
    rA = gb_read8(hl);
    hl++;
    rH = (uint8_t)(hl >> 8);
    rL = (uint8_t)hl;
}
static void op_ld_a_hld(void) {
    uint16_t hl = (uint16_t)((rH << 8) | rL);
    rA = gb_read8(hl);
    hl--;
    rH = (uint8_t)(hl >> 8);
    rL = (uint8_t)hl;
}

static void op_ldh_n_a(void) { uint8_t n = fetch8(); gb_write8((uint16_t)(0xFF00u + n), rA); }
static void op_ldh_a_n(void) { uint8_t n = fetch8(); rA = gb_read8((uint16_t)(0xFF00u + n)); }
static void op_ldh_c_a(void) { gb_write8((uint16_t)(0xFF00u + rC), rA); }
static void op_ldh_a_c(void) { rA = gb_read8((uint16_t)(0xFF00u + rC)); }

static void op_add_sp_e8(void) {
    int8_t e = (int8_t)fetch8();
    uint32_t res = (uint32_t)rSP + (uint32_t)(int32_t)e;
    uint8_t F = 0;
    if (((rSP & 0xFu) + ((uint8_t)e & 0xFu)) > 0xF) F |= GF_H;
    if (((rSP & 0xFFu) + ((uint8_t)e & 0xFFu)) > 0xFF) F |= GF_C;   /* low-byte carry */
    rSP = (uint16_t)res;
    rF = F;
}
static void op_ld_hl_sp_e8(void) {
    int8_t e = (int8_t)fetch8();
    uint32_t res = (uint32_t)rSP + (uint32_t)(int32_t)e;
    uint8_t F = 0;
    if (((rSP & 0xFu) + ((uint8_t)e & 0xFu)) > 0xF) F |= GF_H;
    if (((rSP & 0xFFu) + ((uint8_t)e & 0xFFu)) > 0xFF) F |= GF_C;   /* low-byte carry */
    rH = (uint8_t)(res >> 8);
    rL = (uint8_t)res;
    rF = F;
}
static void op_ld_sp_hl(void) { rSP = (uint16_t)((rH << 8) | rL); }
static void op_di(void) { rIME = 0; imePend = 0; }
static void op_ei(void) { imePend = 1; }

static void op_ld_bc_a(void) { gb_write8((uint16_t)((rB << 8) | rC), rA); }
static void op_ld_de_a(void) { gb_write8((uint16_t)((rD << 8) | rE), rA); }
static void op_ld_a_bc(void) { rA = gb_read8((uint16_t)((rB << 8) | rC)); }
static void op_ld_a_de(void) { rA = gb_read8((uint16_t)((rD << 8) | rE)); }
static void op_ld_a16_sp(void) {
    uint16_t a = fetch16();
    gb_write8(a, (uint8_t)rSP);
    gb_write8((uint16_t)(a + 1u), (uint8_t)(rSP >> 8));
}
static void op_ld_a16_a(void) { uint16_t a = fetch16(); gb_write8(a, rA); }
static void op_ld_a_a16(void) { rA = gb_read8(fetch16()); }

/* CB: base prefix time is 4; reg ops add 4 (=8), (HL) ops add 12 (=16),
 * BIT n,(HL) adds 8 (=12). */
static void op_cb(void) {
    uint16_t cb = fetch8();
    int fam = (int)((cb >> 3) & 7);
    int grp = (int)(cb >> 6);                       /* 0 rot, 1 bit, 2 res, 3 set */
    int idx = (int)(cb & 7);
    int bit = (int)((cb >> 3) & 7);
    uint8_t v = reg8(idx), res = 0;
    uint8_t F = 0;
    curOp = (uint16_t)(0x100u | cb);
    if (grp == 0) {
        if (fam == 0) {                             /* RLC */
            res = (uint8_t)((v << 1) | (uint8_t)((v >> 7) & 1u));
            if (v & 0x80u) F |= GF_C;
        } else if (fam == 1) {                      /* RRC */
            res = (uint8_t)((v >> 1) | (uint8_t)((v & 1u) << 7));
            if (v & 1u) F |= GF_C;
        } else if (fam == 2) {                      /* RL (through C) */
            res = (uint8_t)((v << 1) | (uint8_t)((rF & GF_C) ? 1u : 0u));
            if (v & 0x80u) F |= GF_C;
        } else if (fam == 3) {                      /* RR (through C) */
            res = (uint8_t)((v >> 1) | (uint8_t)((rF & GF_C) ? 0x80u : 0u));
            if (v & 1u) F |= GF_C;
        } else if (fam == 4) {                      /* SLA */
            res = (uint8_t)(v << 1);
            if (v & 0x80u) F |= GF_C;
        } else if (fam == 5) {                      /* SRA */
            res = (uint8_t)((v >> 1) | (uint8_t)(v & 0x80u));
            if (v & 1u) F |= GF_C;
        } else if (fam == 6) {                      /* SWAP */
            res = (uint8_t)((v << 4) | (uint8_t)(v >> 4));
        } else {                                    /* SRL */
            res = (uint8_t)(v >> 1);
            if (v & 1u) F |= GF_C;
        }
        if (res == 0) F |= GF_Z;                    /* N=0, H=0 */
        rF = F;
        reg8_set(idx, res);
        extraCyc += (idx == 6) ? 12u : 4u;
    } else if (grp == 1) {                          /* BIT n,r: value untouched */
        F = (uint8_t)(rF & GF_C);
        if (!(v & (1u << bit))) F |= GF_Z;
        F = (uint8_t)(F | GF_H);                    /* N=0 */
        rF = F;
        extraCyc += (idx == 6) ? 8u : 4u;
    } else {                                        /* RES / SET: flags unchanged */
        if (grp == 2) res = (uint8_t)(v & ~(1u << bit));
        else          res = (uint8_t)(v |  (1u << bit));
        reg8_set(idx, res);
        extraCyc += (idx == 6) ? 12u : 4u;
    }
}

/* ---- dispatch tables ---- */
static void (*opf[256])(void);

static void gb_build_tables(void) {
    int i;
    for (i = 0; i < 256; i++) opf[i] = op_nop;      /* illegal ops: quiet 4-cycle NOPs */
    opf[0x01] = op_ld_rp_imm; opf[0x02] = op_ld_bc_a; opf[0x03] = op_inc_rp;
    opf[0x04] = op_inc_r; opf[0x05] = op_dec_r; opf[0x06] = op_ld_r_imm;
    opf[0x07] = op_rlca; opf[0x08] = op_ld_a16_sp; opf[0x09] = op_add_hl_rp;
    opf[0x0A] = op_ld_a_bc; opf[0x0B] = op_dec_rp; opf[0x0C] = op_inc_r;
    opf[0x0D] = op_dec_r; opf[0x0E] = op_ld_r_imm; opf[0x0F] = op_rrca;
    opf[0x10] = op_stop; opf[0x11] = op_ld_rp_imm; opf[0x12] = op_ld_de_a;
    opf[0x13] = op_inc_rp; opf[0x14] = op_inc_r; opf[0x15] = op_dec_r;
    opf[0x16] = op_ld_r_imm; opf[0x17] = op_rla; opf[0x18] = op_jr;
    opf[0x19] = op_add_hl_rp; opf[0x1A] = op_ld_a_de; opf[0x1B] = op_dec_rp;
    opf[0x1C] = op_inc_r; opf[0x1D] = op_dec_r; opf[0x1E] = op_ld_r_imm;
    opf[0x1F] = op_rra;
    opf[0x20] = op_jr_cc; opf[0x21] = op_ld_rp_imm; opf[0x23] = op_inc_rp;
    opf[0x24] = op_inc_r; opf[0x25] = op_dec_r; opf[0x26] = op_ld_r_imm;
    opf[0x28] = op_jr_cc; opf[0x29] = op_add_hl_rp; opf[0x2B] = op_dec_rp;
    opf[0x2C] = op_inc_r; opf[0x2D] = op_dec_r; opf[0x2E] = op_ld_r_imm;
    opf[0x30] = op_jr_cc; opf[0x31] = op_ld_rp_imm; opf[0x33] = op_inc_rp;
    opf[0x34] = op_inc_r; opf[0x35] = op_dec_r; opf[0x36] = op_ld_r_imm;
    opf[0x38] = op_jr_cc; opf[0x39] = op_add_hl_rp; opf[0x3B] = op_dec_rp;
    opf[0x3C] = op_inc_r; opf[0x3D] = op_dec_r; opf[0x3E] = op_ld_r_imm;
    opf[0x22] = op_ld_hli_a; opf[0x27] = op_daa;
    opf[0x2A] = op_ld_a_hli; opf[0x2F] = op_cpl;
    opf[0x32] = op_ld_hld_a; opf[0x37] = op_scf;
    opf[0x3A] = op_ld_a_hld; opf[0x3F] = op_ccf;
    for (i = 0x40; i <= 0x7F; i++) opf[i] = op_ld_rr;
    opf[0x76] = op_halt;
    for (i = 0x80; i <= 0xBF; i++) opf[i] = op_alu_r;
    for (i = 0xC6; i <= 0xFE; i += 8) opf[i] = op_alu_imm;
    opf[0xC0] = op_ret_cc; opf[0xC1] = op_pop; opf[0xC2] = op_jp_cc;
    opf[0xC3] = op_jp; opf[0xC4] = op_call_cc; opf[0xC5] = op_push;
    opf[0xC7] = op_rst; opf[0xC8] = op_ret_cc; opf[0xC9] = op_ret;
    opf[0xCA] = op_jp_cc; opf[0xCB] = op_cb; opf[0xCC] = op_call_cc;
    opf[0xCD] = op_call; opf[0xCF] = op_rst;
    opf[0xD0] = op_ret_cc; opf[0xD1] = op_pop; opf[0xD2] = op_jp_cc;
    opf[0xD4] = op_call_cc; opf[0xD5] = op_push; opf[0xD7] = op_rst;
    opf[0xD8] = op_ret_cc; opf[0xD9] = op_reti; opf[0xDA] = op_jp_cc;
    opf[0xDC] = op_call_cc; opf[0xDF] = op_rst;
    opf[0xE0] = op_ldh_n_a; opf[0xE1] = op_pop; opf[0xE2] = op_ldh_c_a;
    opf[0xE5] = op_push; opf[0xE7] = op_rst; opf[0xE8] = op_add_sp_e8;
    opf[0xE9] = op_jp_hl; opf[0xEA] = op_ld_a16_a; opf[0xEF] = op_rst;
    opf[0xF0] = op_ldh_a_n; opf[0xF1] = op_pop; opf[0xF2] = op_ldh_a_c;
    opf[0xF3] = op_di; opf[0xF5] = op_push; opf[0xF6] = op_alu_imm;
    opf[0xF7] = op_rst; opf[0xF8] = op_ld_hl_sp_e8; opf[0xF9] = op_ld_sp_hl;
    opf[0xFA] = op_ld_a_a16; opf[0xFB] = op_ei; opf[0xFE] = op_alu_imm;
    opf[0xFF] = op_rst;
}

/* ---- memory map ---- */
static const uint8_t *rom_bank_base(int bank) {
    uint32_t off = (uint32_t)bank * 0x4000u;
    if (off >= gb_rom_size) off = 0;                /* unmapped banks fold to bank 0 */
    return gb_rom + off;
}

static uint8_t gb_read8(uint16_t a) {
    if (a < 0x4000u) return gb_rom[a];
    if (a < 0x8000u) return rom_bank_base(romBank)[a - 0x4000u];
    if (a < 0xA000u) return vram[a - 0x8000u];
    if (a < 0xC000u) {
        if (ramEnabled) return eram[(uint32_t)eramBank * 8192u + (a - 0xA000u)];
        return 0xFFu;
    }
    if (a < 0xFE00u) return wram[a - 0xC000u];      /* 0xC000-0xFDFF + echo region */
    if (a < 0xFF00u) return oam[a - 0xFE00u];
    if (a < 0xFF80u) {
        if (a == 0xFF04u) return (uint8_t)(divCnt >> 8);
        if (a == 0xFF05u) return tima;
        if (a == 0xFF07u) return (uint8_t)(io[7] | 0xF8u);
        if (a == 0xFF0Fu) return (uint8_t)(io[0x0Fu] | 0xE0u);
        if (a == 0xFF44u) return gb_ly;
        if (a == 0xFF41u)
            return (uint8_t)((io[0x41] & 0x78u) | (gb_stat_mode()));
        if (a == 0xFF00u) {                          /* joypad matrix */
            uint8_t sel = io[0], out = 0x0Fu;
            if (!(sel & 0x10u)) out &= (uint8_t)~gb_keys_dpad;   /* P14: directions */
            if (!(sel & 0x20u)) out &= (uint8_t)~gb_keys_btn;    /* P15: buttons */
            return (uint8_t)(sel | 0xC0u | out);
        }
        return io[a - 0xFF00u];
    }
    if (a == 0xFFFFu) return IE_REG;
    return hram[a - 0xFF80u];
}

static void gb_write8(uint16_t a, uint8_t v) {
    if (a < 0x8000u) {                              /* mapper control */
        if (cartType == 5) {                        /* MBC5 */
            if (a < 0x2000u) ramEnabled = (uint8_t)((v & 0x0Fu) == 0x0Au);
            else if (a < 0x3000u) romBank = (uint16_t)((romBank & 0x100u) | v);
            else if (a < 0x4000u) romBank = (uint16_t)((romBank & 0xFFu) | ((uint16_t)(v & 1u) << 8));
            else if (a < 0x6000u) eramBank = (uint8_t)(v & 3u);
            /* bank 0 is selectable on MBC5 (unlike MBC1) */
        } else if (cartType == 1) {                 /* MBC1 */
            if (a < 0x2000u) ramEnabled = (uint8_t)((v & 0x0Fu) == 0x0Au);
            else if (a >= 0x2000u && a <= 0x3FFFu) {
                uint8_t b = (uint8_t)(v & 0x1Fu);
                romBank = b ? b : 1;
            }
        }
        return;
    }
    if (a < 0xA000u) { vram[a - 0x8000u] = v; return; }
    if (a < 0xC000u) {
        if (ramEnabled) eram[(uint32_t)eramBank * 8192u + (a - 0xA000u)] = v;
        return;
    }
    if (a < 0xFE00u) { wram[a - 0xC000u] = v; return; }
    if (a < 0xFF00u) { oam[a - 0xFE00u] = v; return; }
    if (a < 0xFF80u) {
        if (a == 0xFF02u) {
            io[2] = v;
            if (v & 0x80u) {
                /* Internal clock: 8192 Hz, 8 bits -> ~4096 T-cycles. The byte
                 * is captured and the serial IRQ raised when the transfer
                 * completes, not on the write -- boot-time writes of 0xFF to
                 * the IO area start a real transfer on hardware too. */
                serialTimer = 4096;
            }
            return;
        }
        if (a == 0xFF04u) { divCnt = 0; return; }   /* writing DIV resets it */
        if (a == 0xFF05u) { tima = v; timaReload = 0; return; }
        if (a == 0xFF07u) { io[7] = (uint8_t)(v & 7u); return; }
        if (a == 0xFF41u) { io[0x41] = (uint8_t)(v & 0x78u); return; }
        if (a == 0xFF46u) { gb_oam_dma(v); io[0x46] = v; return; }
        if (a == 0xFF40u) {
            if (!(v & 0x80u)) { gb_ly = 0; gb_lline = 0; gb_wly = 0; }
            io[0x40] = v;
            return;
        }
        if (a == 0xFF0Fu) { IF_REG = (uint8_t)(v & 0x1Fu); return; }
        io[a - 0xFF00u] = v;
        return;
    }
    if (a == 0xFFFFu) { IE_REG = v; return; }
    hram[a - 0xFF80u] = v;
}

/* ---- timer: chunk-accumulated, per-T-cycle threshold semantics ---- */
static void gb_tick(uint32_t cycles) {
    uint32_t period, left = cycles;
    divCnt = (uint16_t)(divCnt + cycles);
    while (left--) gb_ppu_cycle();
    if (serialTimer) {
        if (cycles >= serialTimer) {
            serialTimer = 0;
            if (gb_serial_len < sizeof(gb_serial) - 1)
                gb_serial[gb_serial_len++] = (char)io[1];
            gb_serial[gb_serial_len] = 0;
            IF_REG = (uint8_t)(IF_REG | 0x08u);
            io[2] = (uint8_t)(io[2] & 0x7Fu);
        } else serialTimer = (uint16_t)(serialTimer - cycles);
    }
    if (!(io[7] & 4u)) {
        if (timaReload) {
            if (cycles >= timaReload) { tima = tma; timaReload = 0; }
            else timaReload = (uint8_t)(timaReload - cycles);
        }
        return;
    }
    period = tacPeriod[io[7] & 3u];
    tacAcc = (uint16_t)(tacAcc + cycles);
    while (tacAcc >= period) {
        tacAcc = (uint16_t)(tacAcc - period);
        if (tima == 0xFFu) {
            tima = 0;
            IF_REG = (uint8_t)(IF_REG | 4u);
            timaReload = 4;
        } else tima++;
    }
    if (timaReload) {
        if (cycles >= timaReload) { tima = tma; timaReload = 0; }
        else timaReload = (uint8_t)(timaReload - cycles);
    }
}

/* ---- interrupt service ---- */
static void gb_service(void) {
    uint8_t p = (uint8_t)(IF_REG & IE_REG);
    int i;
    for (i = 0; i < 4; i++) {
        if (p & (1u << i)) {
            IF_REG = (uint8_t)(IF_REG & ~(1u << i));
            rIME = 0;
            rHalted = 0;
            push16(rPC);
            rPC = (uint16_t)(0x40u + i * 8u);
            gb_cyc += 20;
            gb_tick(20);
            return;
        }
    }
}

/* Canonical LR35902 base timings (T-cycles), not-taken for conditionals. */
static uint8_t gb_base_cycles(uint16_t op) {
    static const uint8_t tab[256] = {
        /*00*/ 4,12, 8, 8, 4, 4, 8, 4,20, 8, 8, 8, 4, 4, 8, 4,
        /*10*/ 4,12, 8, 8, 4, 4, 8, 4,12, 8, 8, 8, 4, 4, 8, 4,
        /*20*/ 8,12, 8, 8, 4, 4, 8, 4, 8, 8, 8, 8, 4, 4, 8, 4,
        /*30*/ 8,12, 8, 8,12,12,12, 4, 8, 8, 8, 8, 4, 4, 8, 4,
        /*40*/ 4, 4, 4, 4, 4, 4, 8, 4, 4, 4, 4, 4, 4, 4, 8, 4,
        /*50*/ 4, 4, 4, 4, 4, 4, 8, 4, 4, 4, 4, 4, 4, 4, 8, 4,
        /*60*/ 4, 4, 4, 4, 4, 4, 8, 4, 4, 4, 4, 4, 4, 4, 8, 4,
        /*70*/ 8, 8, 8, 8, 8, 8, 4, 8,
        /*78*/ 4, 4, 4, 4, 4, 4, 8, 4,
        /*80*/ 4, 4, 4, 4, 4, 4, 8, 4, 4, 4, 4, 4, 4, 4, 8, 4,
        /*90*/ 4, 4, 4, 4, 4, 4, 8, 4, 4, 4, 4, 4, 4, 4, 8, 4,
        /*A0*/ 4, 4, 4, 4, 4, 4, 8, 4, 4, 4, 4, 4, 4, 4, 8, 4,
        /*B0*/ 4, 4, 4, 4, 4, 4, 8, 4, 4, 4, 4, 4, 4, 4, 8, 4,
        /*C0*/ 8,12,12,16,12,16, 8,16, 8,16,12, 4,12,24, 8,16,
        /*D0*/ 8,12,12, 4,12,16, 8,16, 8,16,12, 4,12, 4, 8,16,
        /*E0*/12,12, 8, 4, 4,16, 8,16,16, 4,16, 4, 4, 4, 8,16,
        /*F0*/12,12, 8, 4, 4,16, 8,16,12, 8,16, 4, 4, 4, 8,16,
    };
    if (op > 0xFFu) return 4;
    return tab[op];
}

/* ---- one instruction ---- */
static uint64_t gb_step(void) {
    uint32_t t;
    if (imePend) { rIME = 1; imePend = 0; }
    if (rHalted) {
        if (IF_REG & IE_REG) rHalted = 0;           /* wake; executes the next instr */
        else { gb_tick(4); gb_cyc += 4; return gb_cyc; }
    }
    curOp = fetch8();
    if (gb_trace_left) {
        gb_trace_pc[gb_trace_n & 255u] = rPC - 1;
        gb_trace_op[gb_trace_n & 255u] = (uint8_t)curOp;
        gb_trace_n++;
        gb_trace_left--;
    }
    t = gb_base_cycles(curOp);
    extraCyc = 0;
    opf[curOp]();
    t += extraCyc;    gb_cyc += t;
    gb_tick(t);
    if (rIME && (IF_REG & IE_REG)) gb_service();
    return gb_cyc;
}

/* ---- lifecycle ---- */
static void gb_attach_rom(uint8_t *bytes, uint32_t size) {
    uint8_t t;
    gb_rom = bytes;
    gb_rom_size = size;
    romBank = 1;
    cartType = 0;
    if (size > 0x0148u) {
        t = bytes[0x0147];
        if (t >= 0x01 && t <= 0x03) cartType = 1;            /* MBC1 */
        else if (t >= 0x19 && t <= 0x1E) cartType = 5;       /* MBC5 */
        /* MBC2 (0x05/0x06) and MBC3 (0x0F-0x13) are not emulated: the ROM
         * still boots with no banking (banks fold to the first 32 KB). */
    }
}

static void gb_reset(void) {
    int i, j;
    regp[0] = &rB; regp[1] = &rC; regp[2] = &rD; regp[3] = &rE;
    regp[4] = &rH; regp[5] = &rL; regp[6] = 0;   regp[7] = &rA;
    gb_build_tables();
    rA = 0x01; rF = 0xB0; rB = 0x00; rC = 0x13;     /* post-boot DMG values */
    rD = 0x00; rE = 0xD8; rH = 0x01; rL = 0x4D;
    rSP = 0xFFFE; rPC = 0x0100;
    rIME = 0; rHalted = 0; imePend = 0;
    ramEnabled = 0;
    divCnt = 0xAB00; tima = 0; tma = 0; tacAcc = 0; timaReload = 0;
    for (i = 0; i < 8192; i++) { vram[i] = 0; wram[i] = 0; }
    for (i = 0; i < 160; i++) oam[i] = 0;
    for (i = 0; i < 128; i++) hram[i] = 0;
    for (i = 0; i < 0x80; i++) io[i] = 0;
    IF_REG = 0xE1; IE_REG = 0;
    gb_cyc = 0;
    gb_ly = 0; gb_lline = 0; gb_vblank_fired = 0; gb_wly = 0;
    for (i = 0; i < 144; i++)
        for (j = 0; j < 160; j++) gb_fb[i][j] = 0;
    gb_keys_btn = 0; gb_keys_dpad = 0;
    gb_serial_len = 0;
    gb_serial[0] = 0;
    serialTimer = 0;
}

static uint8_t serial_has(const char *word) {
    uint32_t n = 0, i2;
    while (word[n]) n++;
    if (gb_serial_len < n) return 0;
    for (i2 = 0; ; i2++) {
        uint32_t j;
        if (i2 + n > gb_serial_len) return 0;
        for (j = 0; j < n; j++)
            if (gb_serial[i2 + j] != word[j]) break;
        if (j == n) return 1;
    }
}

/* runs until the cycle budget; returns 1 if serial said "Passed", -1 "Failed" */
static int gb_run(uint64_t budget) {
    while (gb_cyc < budget) {
        gb_step();
        if (serial_has("Passed")) return 1;
        if (serial_has("Failed")) return -1;
    }
    return 0;
}

/* runs one frame: until the 143->144 edge (VBlank) or a generous budget */
static void gb_run_frame(void) {
    uint64_t start = gb_cyc;
    gb_vblank_fired = 0;
    do {
        gb_step();
        if (gb_vblank_fired) return;
    } while (gb_cyc - start < 70224u + 64u);
}

/* total frames emulated is caller-visible via gb_vblank_fired / return */

#endif /* GB_CORE_C */
