/* ============================================================================
 * CFabric — 3-Pass FPGA Logic Synthesis Optimizer (Zero Malloc)
 * Passes per IP Core:
 *   1. Copy Bypass, Constant Prop, Strength Reduction, Immediate ALU,
 *      Fused Compare-Branch / Compare-MUX, Base+Offset Memory Folding
 *   2. Integer & Floating-Point DSP Slice Fusion (MADD, MSUB, ADD_SHL, FMADD, FMSUB)
 *   3. Backwards Liveness Dead-Wire Pruning (DCE)
 * ============================================================================ */
#include "cfabric_ir.h"

#include <string.h>

static uint16_t resolve_copy(uint16_t w) {
    while (w != WIRE_NONE && g_cf.nodes[w].op == OP_COPY) {
        w = g_cf.nodes[w].in0;
    }
    return w;
}

static uint32_t opt_add_const(int64_t val) {
    if (g_cf.const_count >= MAX_CONSTS) {
        cf_die(0, "optimizer constant pool overflow");
    }
    uint32_t idx = g_cf.const_count++;
    g_cf.consts[idx] = val;
    return idx;
}

static int is_pow2(int64_t v) {
    if (v <= 0 || (v & (v - 1)) != 0) return -1;
    int k = 0;
    uint64_t u = (uint64_t)v;
    while ((u & 1u) == 0) { u >>= 1; k++; }
    return k;
}

static uint8_t invert_cc(uint8_t cc) {
    switch (cc) {
    case CC_EQ: return CC_NE;
    case CC_NE: return CC_EQ;
    case CC_LT: return CC_GE;
    case CC_GE: return CC_LT;
    case CC_LE: return CC_GT;
    case CC_GT: return CC_LE;
    case CC_LO: return CC_HS;
    case CC_HS: return CC_LO;
    case CC_LS: return CC_HI;
    case CC_HI: return CC_LS;
    default:    return CC_NE;
    }
}

static int eval_cmp(uint8_t cc, int64_t a, int64_t b) {
    switch (cc) {
    case CC_EQ: return a == b;
    case CC_NE: return a != b;
    case CC_LT: return a < b;
    case CC_LE: return a <= b;
    case CC_GT: return a > b;
    case CC_GE: return a >= b;
    case CC_LO: return (uint64_t)a < (uint64_t)b;
    case CC_LS: return (uint64_t)a <= (uint64_t)b;
    case CC_HI: return (uint64_t)a > (uint64_t)b;
    case CC_HS: return (uint64_t)a >= (uint64_t)b;
    default:    return 0;
    }
}

static bool is_int_const(uint16_t w, int64_t *out) {
    if (w == WIRE_NONE) return false;
    Node *n = &g_cf.nodes[w];
    if (n->op == OP_CONST && !(n->flags & FLAG_FLOAT)) {
        *out = g_cf.consts[n->imm];
        return true;
    }
    return false;
}

static bool is_barrier_op(uint8_t op) {
    return op == OP_LABEL || op == OP_JMP || op == OP_BRZ || op == OP_BRNZ ||
           op == OP_BR_CMP || op == OP_BR_CMP_IMM || op == OP_BR_FCMP ||
           op == OP_CORE_CALL || op == OP_CORE_TAIL || op == OP_EXTERN_CALL || op == OP_RET;
}

static void pass_const_and_sr(uint32_t start, uint32_t end) {
    uint32_t bb_start = start;

    for (uint32_t i = start; i < end; i++) {
        Node *n = &g_cf.nodes[i];
        if (n->flags & FLAG_DEAD) continue;

        if (n->op == OP_LABEL) bb_start = i + 1;

        /* Bypass OP_COPY on all inputs */
        n->in0 = resolve_copy(n->in0);
        n->in1 = resolve_copy(n->in1);
        n->in2 = resolve_copy(n->in2);

        uint8_t op = n->op;
        int64_t c0 = 0, c1 = 0;
        bool k0 = is_int_const(n->in0, &c0);
        bool k1 = is_int_const(n->in1, &c1);

        /* --- Constant Folding (Unary Int & Width Ext) --- */
        if (k0 && (op == OP_NEG || op == OP_BITNOT || op == OP_LNOT || op == OP_ABS ||
                   op == OP_SXTB || op == OP_SXTH || op == OP_SXTW ||
                   op == OP_UXTB || op == OP_UXTH || op == OP_UXTW)) {
            int64_t r = 0;
            switch (op) {
            case OP_NEG:    r = -c0; break;
            case OP_BITNOT: r = ~c0; break;
            case OP_LNOT:   r = (c0 == 0) ? 1 : 0; break;
            case OP_ABS:    r = (c0 < 0) ? -c0 : c0; break;
            case OP_SXTB:   r = (int64_t)(int8_t)c0; break;
            case OP_SXTH:   r = (int64_t)(int16_t)c0; break;
            case OP_SXTW:   r = (int64_t)(int32_t)c0; break;
            case OP_UXTB:   r = (int64_t)(uint8_t)c0; break;
            case OP_UXTH:   r = (int64_t)(uint16_t)c0; break;
            case OP_UXTW:   r = (int64_t)(uint32_t)c0; break;
            }
            n->op    = OP_CONST;
            n->flags = FLAG_PURE | (r >= 0 ? FLAG_NONNEG : 0);
            n->in0   = WIRE_NONE;
            n->imm   = (int32_t)opt_add_const(r);
            g_cf.stat_const_fold++;
            continue;
        }

        /* Redundant double extension: SXTW(SXTW(x)) -> COPY */
        if ((op == OP_SXTB || op == OP_SXTH || op == OP_SXTW ||
             op == OP_UXTB || op == OP_UXTH || op == OP_UXTW) &&
            n->in0 != WIRE_NONE && g_cf.nodes[n->in0].op == op) {
            n->op = OP_COPY;
            continue;
        }

        /* --- Constant Folding (Binary Int & CMP) --- */
        if (k0 && k1 && op >= OP_ADD && op <= OP_CMP && op != OP_NEG &&
            op != OP_BITNOT && op != OP_LNOT && op != OP_ABS) {
            int64_t r = 0;
            bool ok = true;
            switch (op) {
            case OP_ADD:  r = c0 + c1; break;
            case OP_SUB:  r = c0 - c1; break;
            case OP_MUL:  r = c0 * c1; break;
            case OP_SDIV: if (c1 == 0 || (c0 == INT64_MIN && c1 == -1)) ok = false; else r = c0 / c1; break;
            case OP_SMOD: if (c1 == 0 || (c0 == INT64_MIN && c1 == -1)) ok = false; else r = c0 % c1; break;
            case OP_UDIV: if (c1 == 0) ok = false; else r = (int64_t)((uint64_t)c0 / (uint64_t)c1); break;
            case OP_UMOD: if (c1 == 0) ok = false; else r = (int64_t)((uint64_t)c0 % (uint64_t)c1); break;
            case OP_AND:  r = c0 & c1; break;
            case OP_OR:   r = c0 | c1; break;
            case OP_XOR:  r = c0 ^ c1; break;
            case OP_SHL:  r = (int64_t)((uint64_t)c0 << (c1 & 63)); break;
            case OP_ASR:  r = c0 >> (c1 & 63); break;
            case OP_LSR:  r = (int64_t)((uint64_t)c0 >> (c1 & 63)); break;
            case OP_CMP:
                switch (n->aux) {
                case CC_EQ: r = (c0 == c1); break;
                case CC_NE: r = (c0 != c1); break;
                case CC_LT: r = (c0 <  c1); break;
                case CC_LE: r = (c0 <= c1); break;
                case CC_GT: r = (c0 >  c1); break;
                case CC_GE: r = (c0 >= c1); break;
                case CC_LO: r = ((uint64_t)c0 <  (uint64_t)c1); break;
                case CC_LS: r = ((uint64_t)c0 <= (uint64_t)c1); break;
                case CC_HI: r = ((uint64_t)c0 >  (uint64_t)c1); break;
                case CC_HS: r = ((uint64_t)c0 >= (uint64_t)c1); break;
                }
                break;
            default: ok = false; break;
            }
            if (ok) {
                n->op    = OP_CONST;
                n->flags = FLAG_PURE | (r >= 0 ? FLAG_NONNEG : 0);
                n->in0   = WIRE_NONE;
                n->in1   = WIRE_NONE;
                n->imm   = (int32_t)opt_add_const(r);
                g_cf.stat_const_fold++;
                continue;
            }
        }

        /* --- Algebraic Identities & Strength Reduction --- */
        if (op == OP_ADD) {
            if (k1 && c1 == 0) { n->op = OP_COPY; n->in1 = WIRE_NONE; continue; }
            if (k0 && c0 == 0) { n->op = OP_COPY; n->in0 = n->in1; n->in1 = WIRE_NONE; continue; }
            /* Canonicalize constant to right operand */
            if (k0 && !k1) { uint16_t t = n->in0; n->in0 = n->in1; n->in1 = t; c1 = c0; k1 = true; }
            if (k1 && c1 >= 0 && c1 <= 4095) {
                n->op  = OP_ADD_IMM;
                n->in1 = WIRE_NONE;
                n->imm = (int32_t)c1;
                continue;
            }
            if (k1 && c1 < 0 && -c1 <= 4095) {
                n->op  = OP_SUB_IMM;
                n->in1 = WIRE_NONE;
                n->imm = (int32_t)(-c1);
                continue;
            }
        } else if (op == OP_SUB) {
            if (k1 && c1 == 0) { n->op = OP_COPY; n->in1 = WIRE_NONE; continue; }
            if (k1 && c1 >= 0 && c1 <= 4095) {
                n->op  = OP_SUB_IMM;
                n->in1 = WIRE_NONE;
                n->imm = (int32_t)c1;
                continue;
            }
            if (k1 && c1 < 0 && -c1 <= 4095) {
                n->op  = OP_ADD_IMM;
                n->in1 = WIRE_NONE;
                n->imm = (int32_t)(-c1);
                continue;
            }
        } else if (op == OP_MUL) {
            if (k0 && !k1) { uint16_t t = n->in0; n->in0 = n->in1; n->in1 = t; c1 = c0; k1 = true; }
            if (k1) {
                if (c1 == 0) {
                    n->op = OP_CONST; n->in0 = n->in1 = WIRE_NONE;
                    n->imm = (int32_t)opt_add_const(0); n->flags = FLAG_PURE | FLAG_NONNEG;
                    g_cf.stat_const_fold++; continue;
                }
                if (c1 == 1) { n->op = OP_COPY; n->in1 = WIRE_NONE; continue; }
                int p2 = is_pow2(c1);
                if (p2 > 0) {
                    n->op = OP_SHL_IMM; n->aux = (uint8_t)p2; n->in1 = WIRE_NONE; continue;
                }
                /* Odd small multipliers *3, *5, *9 -> 1-cycle shifted-add / LEA! */
                if (c1 == 3 || c1 == 5 || c1 == 9) {
                    n->op  = OP_DSP_ADD_SHL;
                    n->in1 = n->in0;
                    n->aux = (c1 == 3) ? 1 : (c1 == 5 ? 2 : 3);
                    g_cf.stat_dsp_fusions++;
                    continue;
                }
            }
        } else if (op == OP_UDIV && k1) {
            if (c1 == 1) { n->op = OP_COPY; n->in1 = WIRE_NONE; continue; }
            int p2 = is_pow2(c1);
            if (p2 > 0) { n->op = OP_LSR_IMM; n->aux = (uint8_t)p2; n->in1 = WIRE_NONE; continue; }
        } else if (op == OP_UMOD && k1) {
            int p2 = is_pow2(c1);
            if (p2 >= 0) {
                n->op = OP_AND_IMM; n->in1 = WIRE_NONE;
                n->imm = (int32_t)opt_add_const(c1 - 1);
                n->flags |= FLAG_NONNEG;
                continue;
            }
        } else if (op == OP_SHL && k1) {
            if ((c1 & 63) == 0) { n->op = OP_COPY; n->in1 = WIRE_NONE; continue; }
            n->op = OP_SHL_IMM; n->aux = (uint8_t)(c1 & 63); n->in1 = WIRE_NONE; continue;
        } else if (op == OP_ASR && k1) {
            if ((c1 & 63) == 0) { n->op = OP_COPY; n->in1 = WIRE_NONE; continue; }
            n->op = OP_ASR_IMM; n->aux = (uint8_t)(c1 & 63); n->in1 = WIRE_NONE; continue;
        } else if (op == OP_LSR && k1) {
            if ((c1 & 63) == 0) { n->op = OP_COPY; n->in1 = WIRE_NONE; continue; }
            n->op = OP_LSR_IMM; n->aux = (uint8_t)(c1 & 63); n->in1 = WIRE_NONE; continue;
        } else if (op == OP_AND && k1 && is_pow2(c1 + 1) >= 1) {
            n->op = OP_AND_IMM; n->in1 = WIRE_NONE; n->imm = (int32_t)opt_add_const(c1);
            n->flags |= FLAG_NONNEG; continue;
        } else if (op == OP_CMP && k1 &&
                   (c1 >= 0 && (c1 <= 4095 || ((c1 & 4095) == 0 && c1 <= 61440)))) {
            n->op  = OP_CMP_IMM;
            n->in1 = WIRE_NONE;
            n->imm = (int32_t)c1;
            continue;
        }

        /* --- Constant Branch Folding & Immediate BR_CMP Strength Reduction --- */
        if ((op == OP_BRZ || op == OP_BRNZ) && k0) {
            bool taken = (op == OP_BRZ) ? (c0 == 0) : (c0 != 0);
            n->op  = taken ? OP_JMP : OP_NOP;
            n->in0 = WIRE_NONE;
            g_cf.stat_const_fold++;
            continue;
        }
        if (op == OP_BR_CMP && k0 && k1) {
            bool taken = eval_cmp(n->aux, c0, c1) != 0;
            n->op  = taken ? OP_JMP : OP_NOP;
            n->in0 = n->in1 = WIRE_NONE;
            g_cf.stat_const_fold++;
            continue;
        }
        if (op == OP_BR_CMP && k1 && c1 >= 0 && (c1 <= 4095 || ((c1 & 4095) == 0 && c1 <= 61440))) {
            n->op   = OP_BR_CMP_IMM;
            n->in1  = WIRE_NONE;
            n->next = (uint16_t)c1;
            continue;
        }
        if (op == OP_BR_CMP_IMM && k0) {
            bool taken = eval_cmp(n->aux, c0, (int64_t)(uint16_t)n->next) != 0;
            n->op  = taken ? OP_JMP : OP_NOP;
            n->in0 = WIRE_NONE;
            g_cf.stat_const_fold++;
            continue;
        }

        /* --- Fused Compare-and-Branch (BRZ / BRNZ of CMP / CMP_IMM / FCMP in same BB) --- */
        if ((op == OP_BRZ || op == OP_BRNZ) && n->in0 != WIRE_NONE && n->in0 >= bb_start) {
            Node *cn = &g_cf.nodes[n->in0];
            if (cn->op == OP_CMP) {
                n->op  = OP_BR_CMP;
                n->aux = (op == OP_BRZ) ? invert_cc(cn->aux) : cn->aux;
                n->in0 = cn->in0;
                n->in1 = cn->in1;
                continue;
            }
            if (cn->op == OP_CMP_IMM && cn->imm >= 0 && cn->imm <= 61440) {
                n->op   = OP_BR_CMP_IMM;
                n->aux  = (op == OP_BRZ) ? invert_cc(cn->aux) : cn->aux;
                n->in0  = cn->in0;
                n->in1  = WIRE_NONE;
                n->next = (uint16_t)cn->imm;
                continue;
            }
            if (cn->op == OP_FCMP) {
                n->op    = OP_BR_FCMP;
                n->aux   = (op == OP_BRZ) ? invert_cc(cn->aux) : cn->aux;
                n->flags = (cn->flags & FLAG_F32);
                n->in0   = cn->in0;
                n->in1   = cn->in1;
                continue;
            }
        }

        /* --- Fused Compare-MUX --- */
        if (op == OP_MUX && n->in2 != WIRE_NONE && n->in2 >= bb_start) {
            int64_t sc = 0;
            if (is_int_const(n->in2, &sc)) {
                n->op  = OP_COPY;
                n->in0 = (sc != 0) ? n->in0 : n->in1;
                n->in1 = n->in2 = WIRE_NONE;
                g_cf.stat_const_fold++;
                continue;
            }
            Node *cn = &g_cf.nodes[n->in2];
            if (cn->op == OP_CMP_IMM && !(n->flags & FLAG_FLOAT) && cn->imm >= 0 && cn->imm <= 4095) {
                /* Special bit-0 test MUX fusion: ((x & 1) == 0) ? a : b  (or != 0) */
                if (cn->imm == 0 && (cn->aux == CC_EQ || cn->aux == CC_NE) &&
                    cn->in0 != WIRE_NONE && cn->in0 >= bb_start &&
                    g_cf.nodes[cn->in0].op == OP_AND_IMM &&
                    g_cf.consts[g_cf.nodes[cn->in0].imm] == 1) {
                    uint16_t even_w = (cn->aux == CC_EQ) ? n->in0 : n->in1;
                    uint16_t odd_w  = (cn->aux == CC_EQ) ? n->in1 : n->in0;
                    uint8_t  inc    = 0;
                    if (odd_w >= bb_start && g_cf.nodes[odd_w].op == OP_ADD_IMM &&
                        g_cf.nodes[odd_w].imm == 1) {
                        odd_w = g_cf.nodes[odd_w].in0;
                        inc   = 1; /* ARM64 csinc rd, even_w, odd_w, eq! */
                    }
                    n->op  = OP_MUX_TST1;
                    n->aux = inc;
                    n->in0 = even_w;
                    n->in1 = odd_w;
                    n->in2 = g_cf.nodes[cn->in0].in0;
                    continue;
                }
                n->op  = OP_MUX_CMP_IMM;
                n->aux = cn->aux;
                n->in2 = cn->in0;
                n->imm = cn->imm;
                continue;
            }
        }

        /* --- Constant Index & Base + Immediate Offset Folding on OP_MEM_LD / OP_MEM_ST --- */
        if ((op == OP_MEM_LD || op == OP_MEM_ST) && n->in1 != WIRE_NONE) {
            int64_t ic = 0;
            if (is_int_const(n->in1, &ic)) {
                int64_t total = (int64_t)n->imm + (ic << MEM_AUX_SCALE(n->aux));
                if (total >= 0 && total <= 4095) {
                    n->in1 = WIRE_NONE;
                    n->imm = (int32_t)total;
                    n->aux = MEM_AUX(MEM_AUX_KIND(n->aux), 0);
                    g_cf.stat_const_fold++;
                }
            }
        }
        if ((op == OP_MEM_LD || op == OP_MEM_ST) && n->in1 == WIRE_NONE &&
            n->in0 != WIRE_NONE && n->in0 >= bb_start) {
            Node *bn = &g_cf.nodes[n->in0];
            if (bn->op == OP_ADD_IMM && n->imm + bn->imm >= 0 && n->imm + bn->imm <= 4095) {
                n->in0 = bn->in0;
                n->imm += bn->imm;
            }
        }
    }
}

static uint16_t s_dsp_uses[MAX_NODES];

static void pass_dsp_fusion(uint32_t start, uint32_t end) {
    for (uint32_t i = start; i < end; i++) s_dsp_uses[i] = 0;
    for (uint32_t i = start; i < end; i++) {
        const Node *n = &g_cf.nodes[i];
        if (n->flags & FLAG_DEAD) continue;
        if (n->in0 != WIRE_NONE && n->in0 >= start && n->in0 < end) s_dsp_uses[n->in0]++;
        if (n->in1 != WIRE_NONE && n->in1 >= start && n->in1 < end) s_dsp_uses[n->in1]++;
        if (n->in2 != WIRE_NONE && n->in2 >= start && n->in2 < end) s_dsp_uses[n->in2]++;
    }

    uint32_t bb_start = start;

    for (uint32_t i = start; i < end; i++) {
        Node *n = &g_cf.nodes[i];
        if (n->flags & FLAG_DEAD) continue;
        if (is_barrier_op(n->op)) { bb_start = i + 1; continue; }

        if (n->op == OP_ADD) {
            /* Algebraic reassociation (3-address ARM64): (a - b) + c -> (a + c) - b
             * (starts a + c as soon as a is ready, hiding b's latency; on 2-addr x86-64,
             * keeping OP_ADD last preserves 1-insn 3-address LEA into the destination reg!) */
            if (g_cf.target_arch == ARCH_ARM64 &&
                i >= bb_start + 2 && n->in0 == i - 2 && n->in1 == i - 1 &&
                g_cf.nodes[i - 2].op == OP_SUB && s_dsp_uses[i - 2] == 1 &&
                g_cf.nodes[i - 1].op == OP_FFLOP_RD && s_dsp_uses[i - 1] == 1 &&
                !(n->flags & FLAG_FLOAT)) {
                uint16_t a = g_cf.nodes[i - 2].in0;
                uint16_t b = g_cf.nodes[i - 2].in1;
                Node rd_c = g_cf.nodes[i - 1];
                g_cf.nodes[i - 2] = rd_c;
                g_cf.nodes[i - 1].op    = OP_ADD;
                g_cf.nodes[i - 1].flags = FLAG_PURE;
                g_cf.nodes[i - 1].in0   = a;
                g_cf.nodes[i - 1].in1   = (uint16_t)(i - 2);
                g_cf.nodes[i - 1].in2   = WIRE_NONE;
                g_cf.nodes[i - 1].imm   = 0;
                n->op  = OP_SUB;
                n->in0 = (uint16_t)(i - 1);
                n->in1 = b;
                continue;
            }
            /* MADD: a*b + c or c + a*b (only when MUL is single-use) */
            if (n->in0 >= bb_start && g_cf.nodes[n->in0].op == OP_MUL && s_dsp_uses[n->in0] == 1) {
                Node *m = &g_cf.nodes[n->in0];
                n->op  = OP_DSP_MADD;
                n->in2 = n->in1;
                n->in0 = m->in0;
                n->in1 = m->in1;
                g_cf.stat_dsp_fusions++;
                continue;
            }
            if (n->in1 >= bb_start && g_cf.nodes[n->in1].op == OP_MUL && s_dsp_uses[n->in1] == 1) {
                Node *m = &g_cf.nodes[n->in1];
                n->op  = OP_DSP_MADD;
                n->in2 = n->in0;
                n->in0 = m->in0;
                n->in1 = m->in1;
                g_cf.stat_dsp_fusions++;
                continue;
            }
            /* Shifted-ADD / LEA: a + (b << k) (only when SHL_IMM is single-use) */
            if (n->in1 >= bb_start && g_cf.nodes[n->in1].op == OP_SHL_IMM && s_dsp_uses[n->in1] == 1) {
                Node *s = &g_cf.nodes[n->in1];
                if (s->aux >= 1 && s->aux <= 3) {
                    n->op  = OP_DSP_ADD_SHL;
                    n->in1 = s->in0;
                    n->aux = s->aux;
                    g_cf.stat_dsp_fusions++;
                    continue;
                }
            }
            if (n->in0 >= bb_start && g_cf.nodes[n->in0].op == OP_SHL_IMM && s_dsp_uses[n->in0] == 1) {
                Node *s = &g_cf.nodes[n->in0];
                if (s->aux >= 1 && s->aux <= 3) {
                    n->op  = OP_DSP_ADD_SHL;
                    n->in0 = n->in1;
                    n->in1 = s->in0;
                    n->aux = s->aux;
                    g_cf.stat_dsp_fusions++;
                    continue;
                }
            }
            /* Shifted-ADD with arithmetic right shift: a + (b >>s k) -> 1-insn ARM64 ADD ..., ASR #k
             * ONLY when OP_ASR_IMM has single use (so DCE actually deletes the ASR instruction
             * instead of replacing a 1-cycle plain ADD with a 2-cycle shifted ADD)! */
            if (g_cf.target_arch == ARCH_ARM64) {
                if (n->in1 >= bb_start && g_cf.nodes[n->in1].op == OP_ASR_IMM && s_dsp_uses[n->in1] == 1) {
                    Node *s = &g_cf.nodes[n->in1];
                    n->op  = OP_DSP_ADD_ASR;
                    n->in1 = s->in0;
                    n->aux = s->aux;
                    g_cf.stat_dsp_fusions++;
                    continue;
                }
                if (n->in0 >= bb_start && g_cf.nodes[n->in0].op == OP_ASR_IMM && s_dsp_uses[n->in0] == 1) {
                    Node *s = &g_cf.nodes[n->in0];
                    n->op  = OP_DSP_ADD_ASR;
                    n->in0 = n->in1;
                    n->in1 = s->in0;
                    n->aux = s->aux;
                    g_cf.stat_dsp_fusions++;
                    continue;
                }
            }
        } else if (n->op == OP_SUB) {
            /* MSUB: c - a*b */
            if (n->in1 >= bb_start && g_cf.nodes[n->in1].op == OP_MUL && s_dsp_uses[n->in1] == 1) {
                Node *m = &g_cf.nodes[n->in1];
                n->op  = OP_DSP_MSUB;
                n->in2 = n->in0;
                n->in0 = m->in0;
                n->in1 = m->in1;
                g_cf.stat_dsp_fusions++;
                continue;
            }
        } else if (n->op == OP_FADD) {
            /* FMADD: a*b + c */
            if (n->in0 >= bb_start && g_cf.nodes[n->in0].op == OP_FMUL && s_dsp_uses[n->in0] == 1) {
                Node *m = &g_cf.nodes[n->in0];
                n->op  = OP_DSP_FMADD;
                n->in2 = n->in1;
                n->in0 = m->in0;
                n->in1 = m->in1;
                g_cf.stat_dsp_fusions++;
                continue;
            }
            if (n->in1 >= bb_start && g_cf.nodes[n->in1].op == OP_FMUL && s_dsp_uses[n->in1] == 1) {
                Node *m = &g_cf.nodes[n->in1];
                n->op  = OP_DSP_FMADD;
                n->in2 = n->in0;
                n->in0 = m->in0;
                n->in1 = m->in1;
                g_cf.stat_dsp_fusions++;
                continue;
            }
        } else if (n->op == OP_FSUB) {
            /* FMSUB: c - a*b */
            if (n->in1 >= bb_start && g_cf.nodes[n->in1].op == OP_FMUL && s_dsp_uses[n->in1] == 1) {
                Node *m = &g_cf.nodes[n->in1];
                n->op  = OP_DSP_FMSUB;
                n->in2 = n->in0;
                n->in0 = m->in0;
                n->in1 = m->in1;
                g_cf.stat_dsp_fusions++;
                continue;
            }
        }
    }
}

static bool is_side_effect_root(uint8_t op) {
    switch (op) {
    case OP_MEM_ST:
    case OP_LABEL:
    case OP_JMP:
    case OP_BRZ:
    case OP_BRNZ:
    case OP_BR_CMP:
    case OP_BR_CMP_IMM:
    case OP_BR_FCMP:
    case OP_ARG:
    case OP_CORE_CALL:
    case OP_CORE_TAIL:
    case OP_EXTERN_CALL:
    case OP_RET:
    case OP_PEEK8: case OP_PEEK32: case OP_PEEK64:
    case OP_POKE8: case OP_POKE32: case OP_POKE64:
    case OP_INB:   case OP_OUTB:   case OP_OUTW:
    case OP_TIMER_TICKS: case OP_TIMER_FREQ:
    case OP_WFI: case OP_POWEROFF:
        return true;
    default:
        return false;
    }
}

static void pass_dce(uint32_t start, uint32_t end) {
    /* Exact fixed-point DCE including dead Flip-Flop store elimination:
     * OP_FFLOP_WR(slot) is only live if at least one live OP_FFLOP_RD(slot) exists! */
    uint8_t flop_live[MAX_LOCALS];
    memset(flop_live, 0, sizeof(flop_live));

    for (uint32_t i = start; i < end; i++) {
        g_cf.nodes[i].flags &= (uint8_t)~(FLAG_LIVE | FLAG_DEAD);
        if (is_side_effect_root(g_cf.nodes[i].op)) {
            g_cf.nodes[i].flags |= FLAG_LIVE;
        }
    }

    bool changed = true;
    while (changed) {
        changed = false;
        for (int64_t i = (int64_t)end - 1; i >= (int64_t)start; i--) {
            Node *n = &g_cf.nodes[i];
            if (!(n->flags & FLAG_LIVE)) continue;
            if (n->op == OP_FFLOP_RD && n->imm >= 0 && n->imm < MAX_LOCALS && !flop_live[n->imm]) {
                flop_live[n->imm] = 1;
                changed = true;
            }
            if (n->in0 != WIRE_NONE && !(g_cf.nodes[n->in0].flags & FLAG_LIVE)) {
                g_cf.nodes[n->in0].flags |= FLAG_LIVE;
                changed = true;
            }
            if (n->in1 != WIRE_NONE && !(g_cf.nodes[n->in1].flags & FLAG_LIVE)) {
                g_cf.nodes[n->in1].flags |= FLAG_LIVE;
                changed = true;
            }
            if (n->in2 != WIRE_NONE && !(g_cf.nodes[n->in2].flags & FLAG_LIVE)) {
                g_cf.nodes[n->in2].flags |= FLAG_LIVE;
                changed = true;
            }
        }
        for (uint32_t i = start; i < end; i++) {
            Node *n = &g_cf.nodes[i];
            if (n->op == OP_FFLOP_WR && !(n->flags & FLAG_LIVE) &&
                n->imm >= 0 && n->imm < MAX_LOCALS && flop_live[n->imm]) {
                n->flags |= FLAG_LIVE;
                changed = true;
            }
        }
    }

    for (uint32_t i = start; i < end; i++) {
        Node *n = &g_cf.nodes[i];
        if (!(n->flags & FLAG_LIVE)) {
            n->flags |= FLAG_DEAD;
            g_cf.stat_dead_pruned++;
        } else {
            g_cf.stat_nodes_live++;
        }
    }
}

/* ============================================================================
 * Small-Leaf IP Core Inlining (Netlist-to-Netlist Circuit Instantiation)
 * Inlines small pure-leaf functions (mandel_iter, clamp01, collatz_steps, ...)
 * directly into caller netlists so BOTH ARM64, x86-64, and Verilog benefit!
 * ============================================================================ */
#define INLINE_MAX_LIVE_NODES 128
#define INLINE_BUF_CAP        16384

static Node     s_inl_buf[INLINE_BUF_CAP];
static uint16_t s_caller_map[MAX_NODES];
static uint16_t s_cal_map[MAX_NODES];
static int32_t  s_lbl_remap[MAX_LABELS];

static bool core_is_small_leaf(uint32_t cid) {
    const IPCore *cal = &g_cf.cores[cid];
    if (!cal->is_defined || cal->local_mem_bytes > 0) return false;
    if (strcmp(cal->name, "__cf_init_globals") == 0) return false;
    uint32_t live = 0;
    for (uint32_t i = cal->start_node; i < cal->end_node; i++) {
        const Node *n = &g_cf.nodes[i];
        if (n->flags & FLAG_DEAD) continue;
        if (n->op == OP_CORE_CALL || n->op == OP_CORE_TAIL ||
            n->op == OP_EXTERN_CALL || n->op == OP_STACK_ADDR) {
            return false;
        }
        live++;
    }
    return live > 0 && live <= INLINE_MAX_LIVE_NODES;
}

static bool inline_into_core(uint32_t caller_id) {
    IPCore *caller = &g_cf.cores[caller_id];
    uint32_t start = caller->start_node;
    uint32_t end   = caller->end_node;

    /* Quick scan: does caller have any inlinable OP_CORE_CALL? */
    bool any_cand = false;
    for (uint32_t i = start; i < end; i++) {
        const Node *n = &g_cf.nodes[i];
        if (!(n->flags & FLAG_DEAD) && n->op == OP_CORE_CALL &&
            (uint32_t)n->imm != caller_id && core_is_small_leaf((uint32_t)n->imm)) {
            any_cand = true;
            break;
        }
    }
    if (!any_cand) return false;

    uint32_t out_cnt = 0;
    bool did_inline  = false;
    uint32_t pending_args[16];
    uint32_t n_pending = 0;

    for (uint32_t i = start; i < end; i++) {
        Node n = g_cf.nodes[i];
        if (n.flags & FLAG_DEAD) {
            s_caller_map[i] = WIRE_NONE;
            continue;
        }
        if (n.op == OP_ARG) {
            if (n_pending < 16) pending_args[n_pending++] = i;
            s_caller_map[i] = WIRE_NONE;
            continue;
        }

        if (n.op == OP_CORE_CALL && (uint32_t)n.imm != caller_id &&
            core_is_small_leaf((uint32_t)n.imm)) {
            IPCore *cal = &g_cf.cores[n.imm];
            bool has_ret = !(cal->ret_type.base == TY_VOID && cal->ret_type.ptr_depth == 0);
            uint32_t cal_span = cal->end_node - cal->start_node;

            /* Detect which callee slots are live and which params are read-only */
            uint8_t cal_used[MAX_LOCALS], cal_written[MAX_LOCALS];
            memset(cal_used, 0, sizeof(cal_used));
            memset(cal_written, 0, sizeof(cal_written));
            for (uint32_t j = cal->start_node; j < cal->end_node; j++) {
                const Node *cn = &g_cf.nodes[j];
                if (cn->flags & FLAG_DEAD) continue;
                if (cn->op == OP_FFLOP_RD) cal_used[cn->imm] = 1;
                if (cn->op == OP_FFLOP_WR) { cal_used[cn->imm] = 1; cal_written[cn->imm] = 1; }
            }

            /* Check if caller arguments for read-only params are direct FFLOP_RD or OP_CONST wires! */
            int reuse_caller_slot[16];
            int reuse_const_node[16];
            uint32_t new_int_slots = 0, new_slots_total = 0;
            uint8_t pi = 0, pf = 0;
            for (uint8_t p = 0; p < cal->num_params; p++) {
                reuse_caller_slot[p] = -1;
                reuse_const_node[p]  = -1;
                bool pfp = (cal->flop_is_fp[p] != 0);
                uint8_t want_ridx = pfp ? pf++ : pi++;
                if (cal_used[p] && !cal_written[p]) {
                    for (uint32_t a = 0; a < n_pending; a++) {
                        const Node *an = &g_cf.nodes[pending_args[a]];
                        bool afp = (an->flags & FLAG_FLOAT) != 0;
                        if (afp == pfp && (an->aux & 0x0F) == want_ridx) {
                            const Node *src = &g_cf.nodes[an->in0];
                            if (src->op == OP_FFLOP_RD) {
                                reuse_caller_slot[p] = src->imm;
                            } else if (src->op == OP_CONST && !pfp) {
                                reuse_const_node[p] = (int)an->in0;
                            }
                            break;
                        }
                    }
                }
            }
            for (uint16_t s = 0; s < cal->num_locals; s++) {
                if (!cal_used[s]) continue;
                if (s < cal->num_params && (reuse_caller_slot[s] >= 0 || reuse_const_node[s] >= 0)) continue;
                new_slots_total++;
                if (!cal->flop_is_fp[s]) new_int_slots++;
            }
            if (has_ret) new_slots_total++;

            /* Count caller live int flops accurately for ARM64 register budget */
            uint8_t caller_live_int[MAX_LOCALS];
            memset(caller_live_int, 0, sizeof(caller_live_int));
            uint32_t caller_int_cnt = 0;
            for (uint32_t ci = start; ci < end; ci++) {
                const Node *cn = &g_cf.nodes[ci];
                if (!(cn->flags & FLAG_DEAD) && (cn->op == OP_FFLOP_RD || cn->op == OP_FFLOP_WR) &&
                    !caller->flop_is_fp[cn->imm] && !caller_live_int[cn->imm]) {
                    caller_live_int[cn->imm] = 1;
                    caller_int_cnt++;
                }
            }
            bool reg_ok = true;
            if (g_cf.target_arch == ARCH_ARM64 && cal_span > 25 &&
                caller_int_cnt + new_int_slots > 10) {
                reg_ok = false;
            }

            if (reg_ok && caller->num_locals + new_slots_total <= MAX_LOCALS &&
                out_cnt + cal_span + 32 < INLINE_BUF_CAP &&
                g_cf.node_count + out_cnt + cal_span + 64 < MAX_NODES) {
                did_inline = true;

                /* 1. Map callee locals (reusing caller slots & substituting const params!) */
                uint16_t slot_map[MAX_LOCALS];
                for (uint16_t s = 0; s < cal->num_locals; s++) {
                    if (!cal_used[s] || (s < cal->num_params && reuse_const_node[s] >= 0)) {
                        slot_map[s] = 0;
                        continue;
                    }
                    if (s < cal->num_params && reuse_caller_slot[s] >= 0) {
                        slot_map[s] = (uint16_t)reuse_caller_slot[s];
                        continue;
                    }
                    uint16_t ns = caller->num_locals++;
                    caller->flop_is_fp[ns]     = cal->flop_is_fp[s];
                    caller->flop_is_f32[ns]    = cal->flop_is_f32[s];
                    caller->flop_bank_slot[ns] = (uint8_t)(cal->flop_is_fp[s]
                                               ? caller->num_fp_flops++
                                               : caller->num_int_flops++);
                    slot_map[s] = ns;
                }
                int ret_slot = -1;
                if (has_ret) {
                    uint16_t rs = caller->num_locals++;
                    bool rfp = ty_is_float(cal->ret_type);
                    caller->flop_is_fp[rs]     = rfp ? 1 : 0;
                    caller->flop_is_f32[rs]    = ty_is_f32(cal->ret_type) ? 1 : 0;
                    caller->flop_bank_slot[rs] = (uint8_t)(rfp ? caller->num_fp_flops++
                                                               : caller->num_int_flops++);
                    ret_slot = (int)rs;
                }

                /* 2. Bind non-reused arguments -> callee parameter Flip-Flops */
                uint8_t int_idx = 0, fp_idx = 0;
                for (uint8_t p = 0; p < cal->num_params; p++) {
                    bool pfp = (cal->flop_is_fp[p] != 0);
                    uint8_t want_ridx = pfp ? fp_idx++ : int_idx++;
                    if (!cal_used[p] || reuse_caller_slot[p] >= 0 || reuse_const_node[p] >= 0) continue;
                    uint16_t arg_wire = WIRE_NONE;
                    for (uint32_t a = 0; a < n_pending; a++) {
                        const Node *an = &g_cf.nodes[pending_args[a]];
                        bool afp = (an->flags & FLAG_FLOAT) != 0;
                        if (afp == pfp && (an->aux & 0x0F) == want_ridx) {
                            arg_wire = s_caller_map[an->in0];
                            break;
                        }
                    }
                    if (arg_wire != WIRE_NONE) {
                        Node wr;
                        memset(&wr, 0, sizeof(wr));
                        wr.op    = OP_FFLOP_WR;
                        wr.flags = pfp ? (FLAG_FLOAT | (cal->flop_is_f32[p] ? FLAG_F32 : 0)) : 0;
                        wr.reg   = REG_NONE;
                        wr.in0   = arg_wire;
                        wr.in1   = WIRE_NONE;
                        wr.in2   = WIRE_NONE;
                        wr.imm   = (int32_t)slot_map[p];
                        s_inl_buf[out_cnt++] = wr;
                    }
                }
                n_pending = 0;

                /* 3. Pre-allocate fresh labels for all labels in callee + end_lbl */
                uint32_t end_lbl = g_cf.label_count++;
                for (uint32_t j = cal->start_node; j < cal->end_node; j++) {
                    const Node *cn = &g_cf.nodes[j];
                    if (!(cn->flags & FLAG_DEAD) && cn->op == OP_LABEL) {
                        if (g_cf.label_count >= MAX_LABELS) cf_die(0, "label overflow during inlining");
                        s_lbl_remap[cn->imm] = (int32_t)(g_cf.label_count++);
                    }
                }

                /* 4. Clone callee nodes with remapped wires, slots, labels & OP_RET */
                for (uint32_t j = cal->start_node; j < cal->end_node; j++) {
                    Node cn = g_cf.nodes[j];
                    if (cn.flags & FLAG_DEAD) {
                        s_cal_map[j] = WIRE_NONE;
                        continue;
                    }
                    if (cn.in0 != WIRE_NONE) cn.in0 = s_cal_map[cn.in0];
                    if (cn.in1 != WIRE_NONE) cn.in1 = s_cal_map[cn.in1];
                    if (cn.in2 != WIRE_NONE) cn.in2 = s_cal_map[cn.in2];
                    cn.reg = REG_NONE;

                    if (cn.op == OP_FFLOP_RD && cn.imm < cal->num_params &&
                        reuse_const_node[cn.imm] >= 0) {
                        const Node *kn = &g_cf.nodes[reuse_const_node[cn.imm]];
                        cn.op    = OP_CONST;
                        cn.flags = kn->flags;
                        cn.in0   = cn.in1 = cn.in2 = WIRE_NONE;
                        cn.imm   = kn->imm;
                    } else if (cn.op == OP_FFLOP_RD || cn.op == OP_FFLOP_WR) {
                        cn.imm = (int32_t)slot_map[cn.imm];
                    } else if (cn.op == OP_LABEL || cn.op == OP_JMP || cn.op == OP_BRZ ||
                               cn.op == OP_BRNZ || cn.op == OP_BR_CMP ||
                               cn.op == OP_BR_CMP_IMM || cn.op == OP_BR_FCMP) {
                        cn.imm = s_lbl_remap[cn.imm];
                    } else if (cn.op == OP_RET) {
                        if (ret_slot >= 0 && cn.in0 != WIRE_NONE) {
                            Node wr;
                            memset(&wr, 0, sizeof(wr));
                            wr.op    = OP_FFLOP_WR;
                            wr.flags = cn.flags & (FLAG_FLOAT | FLAG_F32);
                            wr.reg   = REG_NONE;
                            wr.in0   = cn.in0;
                            wr.in1   = WIRE_NONE;
                            wr.in2   = WIRE_NONE;
                            wr.imm   = (int32_t)ret_slot;
                            s_inl_buf[out_cnt++] = wr;
                        }
                        if (j + 1 < cal->end_node) {
                            Node jmp;
                            memset(&jmp, 0, sizeof(jmp));
                            jmp.op  = OP_JMP;
                            jmp.reg = REG_NONE;
                            jmp.in0 = jmp.in1 = jmp.in2 = WIRE_NONE;
                            jmp.imm = (int32_t)end_lbl;
                            s_inl_buf[out_cnt++] = jmp;
                        }
                        s_cal_map[j] = WIRE_NONE;
                        continue;
                    }
                    s_cal_map[j] = (uint16_t)out_cnt;
                    s_inl_buf[out_cnt++] = cn;
                }

                /* 5. Emit end_lbl and read return value wire */
                Node el;
                memset(&el, 0, sizeof(el));
                el.op  = OP_LABEL;
                el.reg = REG_NONE;
                el.in0 = el.in1 = el.in2 = WIRE_NONE;
                el.imm = (int32_t)end_lbl;
                s_inl_buf[out_cnt++] = el;

                if (ret_slot >= 0) {
                    Node rd;
                    memset(&rd, 0, sizeof(rd));
                    rd.op    = OP_FFLOP_RD;
                    rd.flags = FLAG_PURE | (n.flags & (FLAG_FLOAT | FLAG_F32));
                    rd.reg   = REG_NONE;
                    rd.in0   = rd.in1 = rd.in2 = WIRE_NONE;
                    rd.imm   = (int32_t)ret_slot;
                    s_caller_map[i] = (uint16_t)out_cnt;
                    s_inl_buf[out_cnt++] = rd;
                } else {
                    s_caller_map[i] = WIRE_NONE;
                }
                continue;
            }
        }

        /* Flush buffered OP_ARG nodes for non-inlined calls */
        if (n_pending > 0 && (n.op == OP_CORE_CALL || n.op == OP_CORE_TAIL || n.op == OP_EXTERN_CALL)) {
            for (uint32_t a = 0; a < n_pending; a++) {
                Node an = g_cf.nodes[pending_args[a]];
                if (an.in0 != WIRE_NONE) an.in0 = s_caller_map[an.in0];
                an.reg = REG_NONE;
                if (out_cnt >= INLINE_BUF_CAP) cf_die(0, "inline buffer overflow");
                s_inl_buf[out_cnt++] = an;
            }
            n_pending = 0;
        }

        if (n.in0 != WIRE_NONE) n.in0 = s_caller_map[n.in0];
        if (n.in1 != WIRE_NONE) n.in1 = s_caller_map[n.in1];
        if (n.in2 != WIRE_NONE) n.in2 = s_caller_map[n.in2];
        n.reg = REG_NONE;
        if (out_cnt >= INLINE_BUF_CAP) cf_die(0, "inline buffer overflow");
        s_caller_map[i] = (uint16_t)out_cnt;
        s_inl_buf[out_cnt++] = n;
    }

    if (!did_inline) return false;
    if (g_cf.node_count + out_cnt >= MAX_NODES) return false;

    /* Copy expanded netlist into g_cf.nodes[] and rebase internal wire IDs */
    uint32_t base = g_cf.node_count;
    for (uint32_t k = 0; k < out_cnt; k++) {
        Node cn = s_inl_buf[k];
        if (cn.in0 != WIRE_NONE) cn.in0 = (uint16_t)(cn.in0 + base);
        if (cn.in1 != WIRE_NONE) cn.in1 = (uint16_t)(cn.in1 + base);
        if (cn.in2 != WIRE_NONE) cn.in2 = (uint16_t)(cn.in2 + base);
        g_cf.nodes[base + k] = cn;
    }
    g_cf.node_count    = base + out_cnt;
    caller->start_node = base;
    caller->end_node   = base + out_cnt;
    return true;
}

static bool is_opt_branch(uint8_t op) {
    return op == OP_JMP || op == OP_BRZ || op == OP_BRNZ ||
           op == OP_BR_CMP || op == OP_BR_CMP_IMM || op == OP_BR_FCMP;
}

/* ============================================================================
 * Pass 5: Out-of-Line Cold Loop-Exit Layout
 * Inside loops, turns:
 *     if (!exit_cond) goto L_cont;   // TAKEN on every hot iteration!
 *     <short exit: return / break>
 *   L_cont:
 *     <hot loop body>
 * into straight-line hot fallthrough:
 *     if (exit_cond) goto L_cold;    // NOT-TAKEN on hot iterations!
 *     <hot loop body>
 *   ... (after core's final RET/JMP) ...
 *   L_cold:
 *     <short exit: return / break>
 * ============================================================================ */
static uint32_t s_opt_lbl_pos[MAX_LABELS];
static uint32_t s_opt_lbl_uses[MAX_LABELS];
static uint32_t s_opt_loop_end[MAX_NODES];
static uint8_t  s_opt_skip_node[MAX_NODES];

static void pass_outline_cold_exits(IPCore *core) {
    uint32_t start = core->start_node;
    uint32_t end   = core->end_node;
    if (end <= start) return;

    /* Ensure the core terminates unconditionally so appending cold blocks never falls through */
    int32_t last_live = -1;
    for (uint32_t i = start; i < end; i++) {
        const Node *n = &g_cf.nodes[i];
        if (n->flags & FLAG_DEAD) continue;
        last_live = (int32_t)i;
        if (n->op == OP_LABEL) {
            s_opt_lbl_pos[n->imm]  = i;
            s_opt_lbl_uses[n->imm] = 0;
        }
    }
    if (last_live < 0) return;
    uint8_t last_op = g_cf.nodes[last_live].op;
    if (last_op != OP_RET && last_op != OP_JMP && last_op != OP_CORE_TAIL) return;

    /* Count label references and locate innermost enclosing loop end for each node */
    for (uint32_t i = start; i < end; i++) {
        s_opt_loop_end[i]  = 0;
        s_opt_skip_node[i] = 0;
    }
    for (uint32_t i = start; i < end; i++) {
        const Node *n = &g_cf.nodes[i];
        if (n->flags & FLAG_DEAD) continue;
        if (is_opt_branch(n->op)) {
            s_opt_lbl_uses[n->imm]++;
            uint32_t target = s_opt_lbl_pos[n->imm];
            if (target >= start && target < i) {
                for (uint32_t k = target; k <= i; k++) {
                    if (s_opt_loop_end[k] == 0 || i < s_opt_loop_end[k]) {
                        s_opt_loop_end[k] = i;
                    }
                }
            }
        }
    }

    /* Identify self-contained short exit blocks guarded by a conditional branch inside a loop */
    uint32_t c_br[32], c_bstart[32], c_bend[32], c_lbl[32];
    int n_cands = 0;
    uint32_t total_cold_nodes = 0;

    for (uint32_t i = start; i < end && n_cands < 32; i++) {
        if (s_opt_loop_end[i] == 0) continue;
        const Node *n = &g_cf.nodes[i];
        if (n->flags & FLAG_DEAD) continue;
        if (n->op != OP_BRZ && n->op != OP_BRNZ &&
            n->op != OP_BR_CMP && n->op != OP_BR_CMP_IMM) continue;

        uint32_t cont_lbl = (uint32_t)n->imm;
        uint32_t cont_pos = s_opt_lbl_pos[cont_lbl];
        if (cont_pos <= i + 1 || cont_pos > s_opt_loop_end[i]) continue;

        uint32_t bstart = i + 1;
        uint32_t bend   = cont_pos;
        uint32_t live_cnt = 0;
        int32_t  blk_last = -1;
        bool ok = true;
        for (uint32_t k = bstart; k < bend; k++) {
            const Node *kn = &g_cf.nodes[k];
            if (kn->flags & FLAG_DEAD) continue;
            if (kn->op == OP_LABEL || kn->op == OP_CORE_CALL ||
                kn->op == OP_EXTERN_CALL || kn->op == OP_CORE_TAIL || kn->op == OP_ARG) {
                ok = false; break;
            }
            if ((kn->in0 != WIRE_NONE && (kn->in0 < bstart || kn->in0 >= k)) ||
                (kn->in1 != WIRE_NONE && (kn->in1 < bstart || kn->in1 >= k)) ||
                (kn->in2 != WIRE_NONE && (kn->in2 < bstart || kn->in2 >= k))) {
                ok = false; break;
            }
            live_cnt++;
            blk_last = (int32_t)k;
        }
        if (!ok || live_cnt == 0 || live_cnt > 8 || blk_last < 0) continue;

        const Node *ln = &g_cf.nodes[blk_last];
        bool exits_loop = (ln->op == OP_RET) ||
                          (ln->op == OP_JMP && s_opt_lbl_pos[ln->imm] > s_opt_loop_end[i]);
        if (!exits_loop) continue;

        /* Verify no wire outside [bstart..bend) references a wire inside [bstart..bend) */
        for (uint32_t u = bend; u < end; u++) {
            const Node *un = &g_cf.nodes[u];
            if (un->flags & FLAG_DEAD) continue;
            if ((un->in0 != WIRE_NONE && un->in0 >= bstart && un->in0 < bend) ||
                (un->in1 != WIRE_NONE && un->in1 >= bstart && un->in1 < bend) ||
                (un->in2 != WIRE_NONE && un->in2 >= bstart && un->in2 < bend)) {
                ok = false; break;
            }
        }
        if (!ok) continue;
        if (g_cf.label_count >= MAX_LABELS) break;

        uint32_t cold_lbl = g_cf.label_count++;
        c_br[n_cands]     = i;
        c_bstart[n_cands] = bstart;
        c_bend[n_cands]   = bend;
        c_lbl[n_cands]    = cold_lbl;
        n_cands++;
        total_cold_nodes += live_cnt + 1;

        for (uint32_t k = bstart; k < bend; k++) s_opt_skip_node[k] = 1;
        if (s_opt_lbl_uses[cont_lbl] == 1) s_opt_skip_node[cont_pos] = 1;
        i = cont_pos - 1;
    }

    if (n_cands == 0) return;
    if ((end - start) + total_cold_nodes + 16 >= INLINE_BUF_CAP) return;
    if (g_cf.node_count + (end - start) + total_cold_nodes + 16 >= MAX_NODES) return;

    /* Rebuild hot body in s_inl_buf[] with inverted branches */
    uint32_t out_cnt = 0;
    int cand_cur = 0;
    for (uint32_t i = start; i < end; i++) {
        Node n = g_cf.nodes[i];
        if ((n.flags & FLAG_DEAD) || s_opt_skip_node[i]) {
            s_caller_map[i] = WIRE_NONE;
            continue;
        }
        if (cand_cur < n_cands && i == c_br[cand_cur]) {
            if (n.op == OP_BRZ)       n.op = OP_BRNZ;
            else if (n.op == OP_BRNZ) n.op = OP_BRZ;
            else                      n.aux = invert_cc(n.aux);
            n.imm = (int32_t)c_lbl[cand_cur];
            cand_cur++;
        }
        if (n.in0 != WIRE_NONE) n.in0 = s_caller_map[n.in0];
        if (n.in1 != WIRE_NONE) n.in1 = s_caller_map[n.in1];
        if (n.in2 != WIRE_NONE) n.in2 = s_caller_map[n.in2];
        n.reg = REG_NONE;
        s_caller_map[i] = (uint16_t)out_cnt;
        s_inl_buf[out_cnt++] = n;
    }

    uint32_t cold_rel_start = out_cnt;

    /* Append cold exit trampolines after core's unconditional terminator */
    for (int c = 0; c < n_cands; c++) {
        Node lbl;
        memset(&lbl, 0, sizeof(lbl));
        lbl.op  = OP_LABEL;
        lbl.reg = REG_NONE;
        lbl.in0 = lbl.in1 = lbl.in2 = WIRE_NONE;
        lbl.imm = (int32_t)c_lbl[c];
        s_inl_buf[out_cnt++] = lbl;

        for (uint32_t k = c_bstart[c]; k < c_bend[c]; k++) {
            Node cn = g_cf.nodes[k];
            if (cn.flags & FLAG_DEAD) { s_cal_map[k] = WIRE_NONE; continue; }
            if (cn.in0 != WIRE_NONE) cn.in0 = s_cal_map[cn.in0];
            if (cn.in1 != WIRE_NONE) cn.in1 = s_cal_map[cn.in1];
            if (cn.in2 != WIRE_NONE) cn.in2 = s_cal_map[cn.in2];
            cn.reg = REG_NONE;
            s_cal_map[k] = (uint16_t)out_cnt;
            s_inl_buf[out_cnt++] = cn;
        }
    }

    /* Copy into g_cf.nodes[] and rebase wire IDs */
    uint32_t base = g_cf.node_count;
    for (uint32_t k = 0; k < out_cnt; k++) {
        Node cn = s_inl_buf[k];
        if (cn.in0 != WIRE_NONE) cn.in0 = (uint16_t)(cn.in0 + base);
        if (cn.in1 != WIRE_NONE) cn.in1 = (uint16_t)(cn.in1 + base);
        if (cn.in2 != WIRE_NONE) cn.in2 = (uint16_t)(cn.in2 + base);
        g_cf.nodes[base + k] = cn;
    }
    g_cf.node_count  = base + out_cnt;
    core->start_node = base;
    core->cold_start = base + cold_rel_start;
    core->end_node   = base + out_cnt;
}

void cf_opt_netlist(void) {
    g_cf.stat_const_fold  = 0;
    g_cf.stat_dsp_fusions = 0;
    g_cf.stat_dead_pruned = 0;
    g_cf.stat_nodes_live  = 0;

    /* Round 1: Optimize every core so leaf sizes & dead writes are accurate before inlining */
    for (uint32_t c = 0; c < g_cf.core_count; c++) {
        IPCore *core = &g_cf.cores[c];
        if (!core->is_defined) continue;
        pass_const_and_sr(core->start_node, core->end_node);
        pass_dsp_fusion(core->start_node, core->end_node);
        pass_dce(core->start_node, core->end_node);
    }

    /* Round 2: Inline small pure-leaf IP Cores & re-optimize expanded callers */
    for (uint32_t c = 0; c < g_cf.core_count; c++) {
        IPCore *core = &g_cf.cores[c];
        if (!core->is_defined) continue;
        if (inline_into_core(c)) {
            pass_const_and_sr(core->start_node, core->end_node);
            pass_dsp_fusion(core->start_node, core->end_node);
            pass_dce(core->start_node, core->end_node);
        }
    }

    /* Round 3: Outline cold loop-exit blocks (return/break inside loops -> straight-line hot fallthrough) */
    for (uint32_t c = 0; c < g_cf.core_count; c++) {
        IPCore *core = &g_cf.cores[c];
        if (!core->is_defined) continue;
        pass_outline_cold_exits(core);
    }
}
