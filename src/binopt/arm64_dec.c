#include "arm64_dec.h"
#include <string.h>

static int32_t sign_extend(uint32_t val, int bits) {
    uint32_t m = 1u << (bits - 1);
    return (int32_t)((val ^ m) - m);
}

void arm64_decode(uint32_t raw, arm64_insn_t *out) {
    memset(out, 0, sizeof(*out));
    out->op = ARM64_OP_OTHER;

    if (raw == ARM64_INSN_NOP) {
        out->op = ARM64_OP_NOP;
        return;
    }

    uint8_t sf = (uint8_t)((raw >> 31) & 1u);
    out->sf = sf;

    /* Unconditional branch: B (000101) / BL (100101) */
    if ((raw & 0x7c000000u) == 0x14000000u) {
        out->op = ARM64_OP_BRANCH;
        out->branch_off = sign_extend(raw & 0x03ffffffu, 26) * 4;
        return;
    }

    /* Conditional branch: B.cond (01010100 ... 0 ...) */
    if ((raw & 0xff000010u) == 0x54000000u) {
        out->op = ARM64_OP_BRANCH;
        out->branch_off = sign_extend((raw >> 5) & 0x7ffffu, 19) * 4;
        return;
    }

    /* CBZ / CBNZ */
    if ((raw & 0x7e000000u) == 0x34000000u) {
        out->op = ARM64_OP_BRANCH;
        out->branch_off = sign_extend((raw >> 5) & 0x7ffffu, 19) * 4;
        return;
    }

    /* TBZ / TBNZ */
    if ((raw & 0x7e000000u) == 0x36000000u) {
        out->op = ARM64_OP_BRANCH;
        out->branch_off = sign_extend((raw >> 5) & 0x3fffu, 14) * 4;
        return;
    }

    /* Unconditional branch (register): BR, BLR, RET */
    if ((raw & 0xfe1ffc1fu) == 0xd61f0000u ||
        (raw & 0xfffffc1fu) == 0xd65f0000u) {
        out->op = ARM64_OP_BRANCH;
        return;
    }

    /* MOV (register): ORR Xd, XZR, Xm  => sf 01 01010 00 0 Rm 000000 11111 Rd */
    if ((raw & 0x7fe0ffe0u) == 0x2a0003e0u) {
        out->op = ARM64_OP_MOV_REG;
        out->rd = (uint8_t)(raw & 31u);
        out->rn = 31;
        out->rm = (uint8_t)((raw >> 16) & 31u);
        return;
    }

    /* ADD (immediate, non-flag-setting): sf 00 100010 sh imm12 Rn Rd */
    if ((raw & 0x7f800000u) == 0x11000000u) {
        out->op = ARM64_OP_ADD_IMM;
        out->rd = (uint8_t)(raw & 31u);
        out->rn = (uint8_t)((raw >> 5) & 31u);
        out->imm = (raw >> 10) & 0xfffu;
        out->shift = (uint8_t)(((raw >> 22) & 1u) ? 12 : 0);
        return;
    }

    /* SUB (immediate, non-flag-setting): sf 10 100010 sh imm12 Rn Rd */
    if ((raw & 0x7f800000u) == 0x51000000u) {
        out->op = ARM64_OP_SUB_IMM;
        out->rd = (uint8_t)(raw & 31u);
        out->rn = (uint8_t)((raw >> 5) & 31u);
        out->imm = (raw >> 10) & 0xfffu;
        out->shift = (uint8_t)(((raw >> 22) & 1u) ? 12 : 0);
        return;
    }

    /* MOVZ: sf 10 100101 hw imm16 Rd */
    if ((raw & 0x7f800000u) == 0x52800000u) {
        out->op = ARM64_OP_MOVZ;
        out->rd = (uint8_t)(raw & 31u);
        out->imm = (raw >> 5) & 0xffffu;
        out->shift = (uint8_t)(((raw >> 21) & 3u) * 16u);
        return;
    }

    /* MUL: sf 00 11011 000 Rm 0 11111 Rn Rd */
    if ((raw & 0x7fe0fc00u) == 0x1b007c00u) {
        out->op = ARM64_OP_MUL;
        out->rd = (uint8_t)(raw & 31u);
        out->rn = (uint8_t)((raw >> 5) & 31u);
        out->rm = (uint8_t)((raw >> 16) & 31u);
        return;
    }
}

uint32_t arm64_encode_lsl_imm(uint8_t sf, uint8_t rd, uint8_t rn, uint8_t shift) {
    /* LSL Xd, Xn, #shift => UBFM Xd, Xn, #(-shift mod 64), #(63 - shift) */
    uint32_t width = sf ? 64u : 32u;
    uint32_t immr = (width - (shift % width)) % width;
    uint32_t imms = (width - 1u) - (shift % width);
    return ((uint32_t)sf << 31) | ((uint32_t)sf << 22) | 0x53000000u |
           (immr << 16) | (imms << 10) | ((uint32_t)rn << 5) | (uint32_t)rd;
}
