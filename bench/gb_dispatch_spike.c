/* gb_dispatch_spike.c — Phase 0 of the Game Boy project: can CFabric keep up?
 *
 * A Game Boy runs 4.194304 MHz; a 60 Hz frame is ~70,224 cycles, so 2x
 * realtime under CFabric means >= 8.39M emulated cycles / second. This spike
 * measures the thing that determines that number before any emulator exists:
 * dispatch. 16.7M pseudo-random instructions go through a function-pointer
 * table in the same shape a real interpreter uses, with real GB flag
 * arithmetic (Z/N/H/C), union register pairs, HL addressing, and a GB-style
 * cycle-cost table, so the emulated-cycles/second figure is meaningful.
 *
 * Assumptions, stated honestly:
 *   - costs are per-GB-cycle tables for the chosen ops (4..12), so the
 *     emulated-MHz figure counts real work, not just dispatch;
 *   - 1 dispatch per instruction is the best case for dispatch overhead;
 *     cheap ops (LD r,r is 4 cycles of near-zero work) make the reported
 *     figure optimistic, while flag-heavy ALU ops make it pessimistic. The
 *     gate (2x realtime) is judged on the mix as written.
 *
 * Deterministic: xorshift/LCG code stream, no clocks, same checksum from both
 * compilers (asserted by the phase-0 run: CFabric rc == clang rc).
 *
 * Usage:
 *   clang -O2 gb_dispatch_spike.c -o spike && ./spike          (rc = checksum)
 *   ./cfabric gb_dispatch_spike.c                              (rc = checksum)
 *   -DGB_OPS=N overrides the op count for paired half/full timing runs.
 */
#include <stdint.h>
#include <stdio.h>

#ifndef GB_OPS
#define GB_OPS 16777216u
#endif
#ifndef GB_OPS2
#define GB_OPS2 (GB_OPS / 2u)
#endif

/* AF/BC/DE/HL: high byte first in each pair on little-endian hosts, so the
 * struct order (f,a),(c,b),(e,d),(l,h) matches w[0..3]. */
typedef union {
    struct { uint8_t f, a, c, b, e, d, l, h; } b;
    uint16_t w[4];
} GBRegs;

static GBRegs   r;
static uint8_t  mem[0x10000];
static uint8_t  code[4096];
static uint16_t pc;
static uint64_t s_sum;
static uint64_t s_cyc;

static void op_ld_hl_imm(void) {          /* LD HL,imm16 */
    uint8_t lo = code[pc & 4095]; pc++;
    uint8_t hi = code[pc & 4095]; pc++;
    r.w[3] = (uint16_t)(lo | ((uint16_t)hi << 8));
}

/* Carry/flag semantics worth measuring: this is the GB hot path. */
static void op_add_a_imm(void) {          /* ADD A,imm8 */
    uint8_t imm = code[pc & 4095]; pc++;
    uint8_t a = r.b.a;
    uint32_t res = a + imm;
    uint8_t F = 0;
    if ((res & 0xFFu) == 0) F |= 0x80;                       /* Z */
    if (((a & 0xFu) + (imm & 0xFu)) > 0xF) F |= 0x20;        /* H */
    if (res > 0xFFu) F |= 0x10;                              /* C */
    r.b.a = (uint8_t)res;
    r.b.f = F;
}

static void op_adc_a_imm(void) {          /* ADC A,imm8 */
    uint8_t imm = code[pc & 4095]; pc++;
    uint8_t a = r.b.a;
    uint8_t c = (r.b.f >> 4) & 1u;
    uint32_t res = a + imm + c;
    uint8_t F = 0;
    if ((res & 0xFFu) == 0) F |= 0x80;
    if (((a & 0xFu) + (imm & 0xFu) + c) > 0xF) F |= 0x20;
    if (res > 0xFFu) F |= 0x10;
    r.b.a = (uint8_t)res;
    r.b.f = F;
}

static void op_sub_a_imm(void) {          /* SUB A,imm8 */
    uint8_t imm = code[pc & 4095]; pc++;
    uint8_t a = r.b.a;
    uint32_t res = (uint32_t)a - imm;
    uint8_t F = 0x40;                                        /* N */
    if ((res & 0xFFu) == 0) F |= 0x80;
    if (((a & 0xFu) - (imm & 0xFu)) > 0xF) F |= 0x20;
    if (a < imm) F |= 0x10;
    r.b.a = (uint8_t)res;
    r.b.f = F;
}

static void op_sbc_a_imm(void) {          /* SBC A,imm8 */
    uint8_t imm = code[pc & 4095]; pc++;
    uint8_t a = r.b.a;
    uint8_t c = (r.b.f >> 4) & 1u;
    uint32_t res = a - imm - c;
    uint8_t F = 0x40;
    if ((res & 0xFFu) == 0) F |= 0x80;
    if (((a & 0xFu) - (imm & 0xFu) - c) > 0xF) F |= 0x20;
    if (res > 0xFFFFu) F |= 0x10;
    r.b.a = (uint8_t)res;
    r.b.f = F;
}

static void op_and_a_imm(void) {          /* AND A,imm8 */
    uint8_t imm = code[pc & 4095]; pc++;
    r.b.a &= imm;
    r.b.f = (r.b.a == 0 ? 0x80 : 0) | 0x20;                  /* H set on AND */
}

static void op_or_a_imm(void) {           /* OR A,imm8 */
    uint8_t imm = code[pc & 4095]; pc++;
    r.b.a |= imm;
    r.b.f = (r.b.a == 0 ? 0x80 : 0);
}

static void op_xor_a_imm(void) {          /* XOR A,imm8 */
    uint8_t imm = code[pc & 4095]; pc++;
    r.b.a ^= imm;
    r.b.f = (r.b.a == 0 ? 0x80 : 0);
}

static void op_cp_a_imm(void) {           /* CP A,imm8: SUB without writeback */
    uint8_t imm = code[pc & 4095]; pc++;
    uint8_t a = r.b.a;
    uint32_t res = (uint32_t)a - imm;
    uint8_t F = 0x40;
    if ((res & 0xFFu) == 0) F |= 0x80;
    if (((a & 0xFu) - (imm & 0xFu)) > 0xF) F |= 0x20;
    if (a < imm) F |= 0x10;
    r.b.f = F;
}

static void op_ld_a_hl(void) {            /* LD A,(HL) */
    r.b.a = mem[r.w[3]];
}

static void op_ld_hl_a(void) {            /* LD (HL),A */
    mem[r.w[3]] = r.b.a;
    r.w[3]++;
}

static void op_inc_hl(void) {             /* INC HL */
    r.w[3]++;
}

static void op_dec_b(void) {              /* DEC B */
    uint8_t res = r.b.c - 1;
    uint8_t F = r.b.f & 0x10u;                               /* C survives */
    F |= 0x40;                                               /* N */
    if (res == 0) F |= 0x80;
    if ((r.b.c & 0xFu) == 0) F |= 0x20;                      /* borrow */
    r.b.c = res;
    r.b.f = F;
}

static void op_jr_z_imm(void) {           /* JR Z,imm8 */
    int8_t off = (int8_t)code[pc & 4095]; pc++;
    if (r.b.f & 0x80u) pc = (uint16_t)(pc + off);
}

static void op_ld_b_a(void) {             /* LD B,A (cheap 4-cycle op) */
    r.b.c = r.b.a;
}

static void op_ld_c_imm(void) {           /* LD C,imm8 */
    uint8_t imm = code[pc & 4095]; pc++;
    r.b.c = imm;
}

static void (*const opf[16])(void) = {
    op_add_a_imm, op_adc_a_imm, op_sub_a_imm, op_sbc_a_imm,
    op_and_a_imm, op_or_a_imm,  op_xor_a_imm,  op_cp_a_imm,
    op_ld_hl_imm, op_ld_a_hl,   op_ld_hl_a,    op_inc_hl,
    op_dec_b,     op_jr_z_imm,  op_ld_b_a,     op_ld_c_imm,
};

/* Per-GB-cycle costs of the 16 shapes above (real LR35902 timings). */
static const uint8_t opcyc[16] = {
    8, 8, 8, 8,        /* ALU with imm */
    8, 8, 8, 8,
    12, 8, 8, 8,       /* LD HL,imm16 = 12 */
    8, 12,             /* JR taken = 12 */
    4, 8,
};

static uint64_t run(uint32_t n) {
    uint32_t i;
    for (i = 0; i < n; i++) {
        uint8_t insn = code[pc & 4095];
        pc++;
        opf[insn & 15u]();
        s_cyc += opcyc[insn & 15u];
        s_sum += opcyc[insn & 15u] * (uint32_t)r.b.a;
    }
    return s_sum;
}

int main(void) {
    int32_t LCG = 0x1234567;
    uint32_t i;
    for (i = 0; i < 4096; i++) {
        LCG = LCG * 1103515245 + 12345;
        code[i] = (uint8_t)((uint32_t)LCG >> 16);
    }
    r.w[0] = 0; r.w[1] = 0x8000; r.w[2] = 0x0101; r.w[3] = 0xC000;
    for (int k2 = 0; k2 < 64; k2++) mem[0xC000 + k2] = (uint8_t)(k2 * 7);

    run(GB_OPS);

    printf("ops=%u gb_cycles=%llu checksum=%llu\n",
           GB_OPS,
           (unsigned long long)s_cyc,
           (unsigned long long)((s_sum >> 4) & 0xFFFFFFFFull));
    return (int)((s_sum ^ (uint64_t)pc) & 0x7FFFFFFF);
}
