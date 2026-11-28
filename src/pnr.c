/* ============================================================================
 * CFabric — ISA-Parameterized Dual-Bank Place & Route (Linear-Scan PnR)
 * Supports:
 *   - ARM64 (AAPCS64):
 *       Int Flip-Flops: x19..x28 (10) | Int Comb: x9..x15 (7)
 *       FP  Flip-Flops: d8..d15  (8)  | FP  Comb: d16..d31 (16)
 *   - x86-64 (SysV AMD64):
 *       Int Flip-Flops: rbx, r12..r15 (5) | Int Comb: rsi, rdi, r8..r11 (6)
 *       FP  Flip-Flops: xmm4..xmm11 (8 in leaf cores; 0 in non-leaf)
 *       FP  Comb:       xmm4..xmm15 (non-leaf: 12; leaf: unused xmm4..11 + xmm12..15)
 * ============================================================================ */
#include "cfabric_ir.h"

static uint32_t s_last_use[MAX_NODES];
static uint32_t s_call_pref[MAX_NODES];

typedef struct {
    int     n_int_pin_leaf;
    int     n_int_pin_call;
    uint8_t int_pin[10];
    int     n_int_comb;
    uint8_t int_comb[8];
    int     n_fp_pin_leaf;
    int     n_fp_pin_call;
    uint8_t fp_pin[8];       /* encoded as 32 + reg */
    int     n_fp_comb;
    uint8_t fp_comb[16];     /* encoded as 32 + reg */
} TargetRegs;

static const TargetRegs REGS_ARM64 = {
    .n_int_pin_leaf = 10,
    .n_int_pin_call = 10,
    .int_pin        = { 19, 20, 21, 22, 23, 24, 25, 26, 27, 28 },
    .n_int_comb     = 7,
    .int_comb       = { 9, 10, 11, 12, 13, 14, 15 },
    .n_fp_pin_leaf  = 8,
    .n_fp_pin_call  = 8,
    .fp_pin         = { 32+8, 32+9, 32+10, 32+11, 32+12, 32+13, 32+14, 32+15 },
    .n_fp_comb      = 16,
    .fp_comb        = { 32+16, 32+17, 32+18, 32+19, 32+20, 32+21, 32+22, 32+23,
                        32+24, 32+25, 32+26, 32+27, 32+28, 32+29, 32+30, 32+31 }
};

/* x86-64 physical reg IDs: 0=rax,1=rcx,2=rdx,3=rbx,4=rsp,5=rbp,6=rsi,7=rdi,8..15=r8..r15
 * Leaf cores (has_calls==0) pin up to 8 int Flip-Flops (rbx, r12..r15 + r8..r10),
 * always keeping at least 3 combinational GPRs (rsi, rdi, r11) spill-free! */
static const TargetRegs REGS_X64 = {
    .n_int_pin_leaf = 8,
    .n_int_pin_call = 5,
    .int_pin        = { 3, 12, 13, 14, 15, 8, 9, 10 },
    .n_int_comb     = 6,
    .int_comb       = { 6, 7, 11, 10, 9, 8 },
    .n_fp_pin_leaf  = 8,
    .n_fp_pin_call  = 0,
    .fp_pin         = { 32+4, 32+5, 32+6, 32+7, 32+8, 32+9, 32+10, 32+11 },
    .n_fp_comb      = 12,
    .fp_comb        = { 32+12, 32+13, 32+14, 32+15, 32+4, 32+5, 32+6, 32+7,
                        32+8, 32+9, 32+10, 32+11 }
};

static bool op_produces_value(uint8_t op) {
    switch (op) {
    case OP_NOP:
    case OP_FFLOP_WR:
    case OP_MEM_ST:
    case OP_LABEL:
    case OP_JMP:
    case OP_BRZ:
    case OP_BRNZ:
    case OP_BR_CMP:
    case OP_BR_CMP_IMM:
    case OP_BR_FCMP:
    case OP_ARG:
    case OP_CORE_TAIL:
    case OP_RET:
    case OP_POKE8: case OP_POKE32: case OP_POKE64:
    case OP_OUTB:  case OP_OUTW:
    case OP_WFI:   case OP_POWEROFF:
        return false;
    default:
        return true;
    }
}

static uint8_t flop_pinned_reg(const IPCore *core, const TargetRegs *tr, int slot) {
    int bank_slot = core->flop_bank_slot[slot];
    if (core->flop_is_fp[slot]) {
        int max_fp = core->has_calls ? tr->n_fp_pin_call : tr->n_fp_pin_leaf;
        if (bank_slot < max_fp) return tr->fp_pin[bank_slot];
        return REG_NONE;
    } else {
        int max_int = core->has_calls ? tr->n_int_pin_call : tr->n_int_pin_leaf;
        if (bank_slot < max_int) return tr->int_pin[bank_slot];
        return REG_NONE;
    }
}

static void pnr_one_core(IPCore *core, const TargetRegs *tr) {
    uint32_t start = core->start_node;
    uint32_t end   = core->end_node;

    /* Step 1: Compute last_use[] and call_prefix[] */
    uint32_t call_cnt = 0;
    core->has_calls = 0;
    for (uint32_t i = start; i < end; i++) {
        s_last_use[i] = i;
        Node *n = &g_cf.nodes[i];
        if (!(n->flags & FLAG_DEAD)) {
            if (n->in0 != WIRE_NONE) s_last_use[n->in0] = i;
            if (n->in1 != WIRE_NONE) s_last_use[n->in1] = i;
            if (n->in2 != WIRE_NONE) s_last_use[n->in2] = i;
            if (n->op == OP_CORE_CALL || n->op == OP_EXTERN_CALL) {
                call_cnt++;
                core->has_calls = 1;
            }
        }
        s_call_pref[i] = call_cnt;
    }

    /* Determine active Int & FP combinational pools (exclude ONLY live pinned Flip-Flops!) */
    uint32_t live_int_pin_mask = 0;
    uint32_t live_fp_pin_mask  = 0;
    int max_int_pin = core->has_calls ? tr->n_int_pin_call : tr->n_int_pin_leaf;
    int max_fp_pin  = core->has_calls ? tr->n_fp_pin_call  : tr->n_fp_pin_leaf;
    for (uint8_t p = 0; p < core->num_params; p++) {
        int bslot = core->flop_bank_slot[p];
        if (core->flop_is_fp[p]) { if (bslot < max_fp_pin)  live_fp_pin_mask  |= (1u << bslot); }
        else                     { if (bslot < max_int_pin) live_int_pin_mask |= (1u << bslot); }
    }
    for (uint32_t i = start; i < end; i++) {
        Node *n = &g_cf.nodes[i];
        if (n->flags & FLAG_DEAD) continue;
        if (n->op == OP_FFLOP_RD || n->op == OP_FFLOP_WR) {
            int slot = n->imm;
            int bslot = core->flop_bank_slot[slot];
            if (core->flop_is_fp[slot]) { if (bslot < max_fp_pin)  live_fp_pin_mask  |= (1u << bslot); }
            else                        { if (bslot < max_int_pin) live_int_pin_mask |= (1u << bslot); }
        }
    }

    uint8_t active_int_comb[8];
    int     n_active_int_comb = 0;
    for (int k = 0; k < tr->n_int_comb; k++) {
        uint8_t cand = tr->int_comb[k];
        bool conflict = false;
        for (int p = 0; p < max_int_pin; p++) {
            if ((live_int_pin_mask & (1u << p)) && tr->int_pin[p] == cand) { conflict = true; break; }
        }
        if (!conflict) active_int_comb[n_active_int_comb++] = cand;
    }

    uint8_t active_fp_comb[16];
    int     n_active_fp_comb = 0;
    for (int k = 0; k < tr->n_fp_comb; k++) {
        uint8_t cand = tr->fp_comb[k];
        bool conflict = false;
        for (int p = 0; p < max_fp_pin; p++) {
            if ((live_fp_pin_mask & (1u << p)) && tr->fp_pin[p] == cand) { conflict = true; break; }
        }
        if (!conflict) active_fp_comb[n_active_fp_comb++] = cand;
    }

    int32_t int_free_at[8];
    int32_t fp_free_at[16];
    for (int r = 0; r < 8;  r++) int_free_at[r] = -1;
    for (int r = 0; r < 16; r++) fp_free_at[r]  = -1;

    uint16_t num_spills = 0;

    /* Step 2: Linear-scan register allocation & Flip-Flop pinning/coalescing */
    for (uint32_t i = start; i < end; i++) {
        Node *n = &g_cf.nodes[i];
        if ((n->flags & FLAG_DEAD) || !op_produces_value(n->op)) continue;

        uint32_t end_use = s_last_use[i];
        bool is_fp = (n->flags & FLAG_FLOAT) != 0;

        /* 2a. Zero-cost Flip-Flop Pinning (with swap-safety check) */
        if (n->op == OP_FFLOP_RD) {
            int slot = n->imm;
            uint8_t preg = flop_pinned_reg(core, tr, slot);
            if (preg != REG_NONE) {
                bool clobbered = false;
                for (uint32_t k = i + 1; k < end_use; k++) {
                    Node *kn = &g_cf.nodes[k];
                    if (!(kn->flags & FLAG_DEAD) && kn->op == OP_FFLOP_WR && kn->imm == slot) {
                        clobbered = true;
                        break;
                    }
                }
                if (!clobbered) {
                    n->reg = preg;
                    n->flags |= FLAG_PINNED;
                    continue;
                }
            }
        }

        /* 2b. Direct Flip-Flop Destination Coalescing */
        if (end_use > i && g_cf.nodes[end_use].op == OP_FFLOP_WR &&
            g_cf.nodes[end_use].in0 == i) {
            int slot = g_cf.nodes[end_use].imm;
            if ((core->flop_is_fp[slot] != 0) == is_fp) {
                uint8_t preg = flop_pinned_reg(core, tr, slot);
                if (preg != REG_NONE) {
                    bool safe = true;
                    /* Check 1: No earlier live wire with reg == preg has last_use > i */
                    for (uint32_t k = start; k < i; k++) {
                        Node *kn = &g_cf.nodes[k];
                        if (!(kn->flags & FLAG_DEAD) && kn->reg == preg && s_last_use[k] > i) {
                            safe = false;
                            break;
                        }
                    }
                    /* Check 2: No intervening read/write of slot or control flow */
                    for (uint32_t k = i + 1; safe && k < end_use; k++) {
                        Node *kn = &g_cf.nodes[k];
                        if (kn->flags & FLAG_DEAD) continue;
                        if ((kn->op == OP_FFLOP_RD || kn->op == OP_FFLOP_WR) && kn->imm == slot) {
                            safe = false;
                        } else if (kn->op == OP_LABEL || kn->op == OP_JMP || kn->op == OP_BRZ ||
                                   kn->op == OP_BRNZ || kn->op == OP_BR_CMP ||
                                   kn->op == OP_BR_CMP_IMM || kn->op == OP_BR_FCMP) {
                            safe = false;
                        }
                    }
                    if (safe) {
                        n->reg = preg;
                        continue;
                    }
                }
            }
        }

        /* 2c. Cross-call combinational wires must spill */
        if (s_call_pref[end_use] > s_call_pref[i]) {
            n->reg  = REG_SPILLED;
            n->next = num_spills++;
            continue;
        }

        /* 2d. Allocate from appropriate combinational register pool (lowest-first maximizes xd==xn) */
        bool got = false;
        if (is_fp) {
            for (int r = 0; r < n_active_fp_comb; r++) {
                if (fp_free_at[r] <= (int32_t)i) {
                    fp_free_at[r] = (int32_t)end_use;
                    n->reg = active_fp_comb[r];
                    got = true;
                    break;
                }
            }
        } else {
            for (int r = 0; r < n_active_int_comb; r++) {
                if (int_free_at[r] <= (int32_t)i) {
                    int_free_at[r] = (int32_t)end_use;
                    n->reg = active_int_comb[r];
                    got = true;
                    break;
                }
            }
        }
        if (!got) {
            n->reg  = REG_SPILLED;
            n->next = num_spills++;
        }
    }

    core->num_spills = num_spills;
}

void cf_pnr_allocate(int target_arch) {
    const TargetRegs *tr = (target_arch == ARCH_ARM64) ? &REGS_ARM64 : &REGS_X64;
    for (uint32_t c = 0; c < g_cf.core_count; c++) {
        IPCore *core = &g_cf.cores[c];
        if (!core->is_defined) continue;
        pnr_one_core(core, tr);
    }
}
