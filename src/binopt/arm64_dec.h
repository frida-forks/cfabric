#ifndef CF_ARM64_DEC_H
#define CF_ARM64_DEC_H

#include <stdint.h>

#define ARM64_INSN_NOP 0xd503201fu

typedef enum {
    ARM64_OP_OTHER = 0,
    ARM64_OP_NOP,
    ARM64_OP_MOV_REG,   /* ORR Xd/Wd, XZR/WZR, Xm/Wm */
    ARM64_OP_ADD_IMM,   /* ADD Xd/Wd, Xn/Wn, #imm12{, lsl #12} */
    ARM64_OP_SUB_IMM,   /* SUB Xd/Wd, Xn/Wn, #imm12{, lsl #12} */
    ARM64_OP_MOVZ,      /* MOVZ Xd/Wd, #imm16{, lsl #hw*16} */
    ARM64_OP_MUL,       /* MADD Xd/Wd, Xn/Wn, Xm/Wm, XZR/WZR */
    ARM64_OP_BRANCH     /* B, BL, B.cond, CBZ, CBNZ, TBZ, TBNZ, RET, BR, BLR */
} arm64_op_t;

typedef struct {
    arm64_op_t op;
    uint8_t    sf;      /* 1 = 64-bit, 0 = 32-bit */
    uint8_t    rd;      /* destination reg (0..31) */
    uint8_t    rn;      /* source reg 1 (0..31) */
    uint8_t    rm;      /* source reg 2 (0..31) */
    uint32_t   imm;     /* decoded immediate */
    uint8_t    shift;   /* shift amount (e.g., 0 or 12, or hw*16) */
    int32_t    branch_off; /* PC-relative byte offset for direct branches (0 if indirect/unknown) */
} arm64_insn_t;

void arm64_decode(uint32_t raw, arm64_insn_t *out);
uint32_t arm64_encode_lsl_imm(uint8_t sf, uint8_t rd, uint8_t rn, uint8_t shift);

#endif /* CF_ARM64_DEC_H */
