/* ============================================================================
 * CFabric — ISA-Parameterized Dual-Bank Place & Route (Linear-Scan PnR)
 * Supports:
 *   - ARM64 (AAPCS64):
 *       Int Flip-Flops: x19..x28 (10) | Int Comb: x9..x15 (7)
 *       FP  Flip-Flops: d8..d15  (8)  | FP  Comb: d16..d31 (16)
 *   - x86-64 (SysV AMD64) with Per-Slot Call-Crossing Analysis:
 *       Callee-saved Int Flip-Flops: rbx, r12..r15 (5)
 *       Call-free Int Flip-Flops:    r8, r9, r10 (+3 even if core calls printf later!)
 *       Int Comb:                    rsi, rdi, r11 (+ unused r8..r10)
 *       Call-free FP Flip-Flops:     xmm4..xmm11 (8)
 *       FP Comb:                     xmm12..xmm15 (+ unused xmm4..xmm11)
 * ============================================================================ */
#include "cfabric_ir.h"

#include <string.h>

static uint32_t s_last_use[MAX_NODES];
static uint32_t s_call_pref[MAX_NODES];
static uint8_t  s_in_call_loop[MAX_NODES];
static uint32_t s_lbl_node[MAX_LABELS];

static const uint8_t ARM_INT_PIN[10]  = { 19, 20, 21, 22, 23, 24, 25, 26, 27, 28 };
static const uint8_t ARM_INT_COMB[7]  = { 9, 10, 11, 12, 13, 14, 15 };
static const uint8_t ARM_FP_PIN[8]    = { 32+8, 32+9, 32+10, 32+11, 32+12, 32+13, 32+14, 32+15 };
static const uint8_t ARM_FP_COMB[16]  = { 32+16, 32+17, 32+18, 32+19, 32+20, 32+21, 32+22, 32+23,
                                          32+24, 32+25, 32+26, 32+27, 32+28, 32+29, 32+30, 32+31 };

/* x86-64 physical reg IDs: 0=rax,1=rcx,2=rdx,3=rbx,4=rsp,5=rbp,6=rsi,7=rdi,8..15=r8..r15 */
static const uint8_t X64_CALLEE_INT[5] = { 3, 12, 13, 14, 15 };
static const uint8_t X64_CALLER_INT[3] = { 8, 9, 10 };
static const uint8_t X64_INT_COMB[6]   = { 6, 7, 11, 10, 9, 8 };
static const uint8_t X64_CALLER_FP[8]  = { 32+4, 32+5, 32+6, 32+7, 32+8, 32+9, 32+10, 32+11 };
static const uint8_t X64_FP_COMB[12]   = { 32+12, 32+13, 32+14, 32+15, 32+4, 32+5, 32+6, 32+7,
                                           32+8, 32+9, 32+10, 32+11 };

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

static bool is_branch_op(uint8_t op) {
    return op == OP_JMP || op == OP_BRZ || op == OP_BRNZ ||
           op == OP_BR_CMP || op == OP_BR_CMP_IMM || op == OP_BR_FCMP;
}

static void pnr_one_core(IPCore *core, int target_arch) {
    uint32_t start = core->start_node;
    uint32_t end   = core->end_node;

    /* Step 1: Compute last_use[], call_prefix[], and label positions */
    uint32_t call_cnt = 0;
    core->has_calls        = 0;
    core->num_extra_flops  = 0;
    core->used_callee_mask = 0;

    for (uint32_t i = start; i < end; i++) {
        s_last_use[i]     = i;
        s_in_call_loop[i] = 0;
        Node *n = &g_cf.nodes[i];
        if (!(n->flags & FLAG_DEAD)) {
            if (n->in0 != WIRE_NONE) s_last_use[n->in0] = i;
            if (n->in1 != WIRE_NONE) s_last_use[n->in1] = i;
            if (n->in2 != WIRE_NONE) s_last_use[n->in2] = i;
            if (n->op == OP_LABEL) s_lbl_node[n->imm] = i;
            if (n->op == OP_CORE_CALL || n->op == OP_EXTERN_CALL) {
                call_cnt++;
                core->has_calls = 1;
            }
        }
        s_call_pref[i] = call_cnt;
    }

    /* Mark every node enclosed by a back-edge loop that contains a call */
    if (core->has_calls) {
        for (uint32_t i = start; i < end; i++) {
            Node *n = &g_cf.nodes[i];
            if (!(n->flags & FLAG_DEAD) && is_branch_op(n->op)) {
                uint32_t target = s_lbl_node[n->imm];
                if (target >= start && target < i && s_call_pref[i] > s_call_pref[target]) {
                    for (uint32_t k = target; k <= i; k++) s_in_call_loop[k] = 1;
                }
            }
        }
    }

    /* Step 2: Per-Flip-Flop liveness & call-crossing analysis */
    uint32_t slot_first[MAX_LOCALS];
    uint32_t slot_last[MAX_LOCALS];
    uint8_t  slot_used[MAX_LOCALS];
    uint8_t  slot_cross_call[MAX_LOCALS];
    memset(slot_used, 0, sizeof(slot_used));
    memset(slot_cross_call, 0, sizeof(slot_cross_call));

    for (uint8_t p = 0; p < core->num_params; p++) {
        slot_used[p]  = 1;
        slot_first[p] = start;
        slot_last[p]  = start;
    }
    for (uint32_t i = start; i < end; i++) {
        Node *n = &g_cf.nodes[i];
        if (n->flags & FLAG_DEAD) continue;
        if (n->op == OP_FFLOP_RD || n->op == OP_FFLOP_WR) {
            int s = n->imm;
            if (!slot_used[s]) {
                slot_used[s]  = 1;
                slot_first[s] = i;
            }
            slot_last[s] = i;
            if (s_in_call_loop[i]) slot_cross_call[s] = 1;
        }
    }
    for (uint16_t s = 0; s < core->num_locals; s++) {
        if (!slot_used[s]) continue;
        if (s_call_pref[slot_last[s]] > s_call_pref[slot_first[s]]) {
            slot_cross_call[s] = 1;
        }
        if (s < core->num_params && s_call_pref[slot_last[s]] > 0) {
            slot_cross_call[s] = 1;
        }
    }

    /* Step 3: Assign Flip-Flop physical registers (core->flop_phys[s]) */
    uint8_t active_int_comb[8];
    int     n_active_int_comb = 0;
    uint8_t active_fp_comb[16];
    int     n_active_fp_comb  = 0;

    if (target_arch == ARCH_ARM64) {
        /* ARM64: compact live slots into x19..x28 (10) & d8..d15 (8), spilling only overflow */
        int int_pin_cnt = 0, fp_pin_cnt = 0;
        for (uint16_t s = 0; s < core->num_locals; s++) {
            core->flop_phys[s] = REG_SPILLED;
            core->flop_spill_idx[s] = 0;
            if (!slot_used[s]) continue;
            if (core->flop_is_fp[s]) {
                if (fp_pin_cnt < 8) {
                    core->flop_phys[s] = ARM_FP_PIN[fp_pin_cnt++];
                } else {
                    core->flop_spill_idx[s] = (uint8_t)core->num_extra_flops++;
                }
            } else {
                if (int_pin_cnt < 10) {
                    uint8_t r = ARM_INT_PIN[int_pin_cnt++];
                    core->flop_phys[s] = r;
                    core->used_callee_mask |= (1u << r);
                } else {
                    core->flop_spill_idx[s] = (uint8_t)core->num_extra_flops++;
                }
            }
        }
        core->num_int_flops = (uint16_t)int_pin_cnt;
        core->num_fp_flops  = (uint16_t)fp_pin_cnt;
        for (int k = 0; k < 7;  k++) active_int_comb[n_active_int_comb++] = ARM_INT_COMB[k];
        for (int k = 0; k < 16; k++) active_fp_comb[n_active_fp_comb++]   = ARM_FP_COMB[k];
    } else {
        /* x86-64:
         *  - Int slots crossing calls -> callee-saved rbx, r12..r15 (5)
         *  - Int slots NOT crossing calls -> remaining callee-saved OR caller-saved r8..r10 (+3)
         *    (non-param slots can safely use r8..r10 even in functions with >4 params!)
         *  - FP slots NOT crossing calls -> caller-saved xmm4..xmm11 (8)
         *  - All remaining slots -> spilled Flip-Flops on stack (flop_spill_idx) */
        int callee_int_used = 0;
        int caller_int_used = 0;
        int caller_fp_used  = 0;
        uint32_t pinned_gpr_mask = 0;
        uint32_t pinned_xmm_mask = 0;

        for (uint16_t s = 0; s < core->num_locals; s++) {
            core->flop_phys[s] = REG_SPILLED;
            core->flop_spill_idx[s] = 0;
        }

        /* Pass 3a: Prioritize call-crossing int slots for callee-saved rbx, r12..r15 */
        for (uint16_t s = 0; s < core->num_locals; s++) {
            if (!slot_used[s] || core->flop_is_fp[s] || !slot_cross_call[s]) continue;
            if (callee_int_used < 5) {
                uint8_t r = X64_CALLEE_INT[callee_int_used++];
                core->flop_phys[s] = r;
                core->used_callee_mask |= (1u << r);
                pinned_gpr_mask |= (1u << r);
            }
        }

        /* Pass 3b: Assign call-free int & FP slots (and spill overflow) */
        for (uint16_t s = 0; s < core->num_locals; s++) {
            if (!slot_used[s]) continue;
            if (core->flop_is_fp[s]) {
                if (!slot_cross_call[s] && caller_fp_used < 8) {
                    uint8_t xr = X64_CALLER_FP[caller_fp_used++];
                    core->flop_phys[s] = xr;
                    pinned_xmm_mask |= (1u << REG_FP_NUM(xr));
                } else {
                    core->flop_phys[s] = REG_SPILLED;
                    core->flop_spill_idx[s] = (uint8_t)core->num_extra_flops++;
                }
            } else {
                if (core->flop_phys[s] != REG_SPILLED) continue; /* already assigned in 3a */
                if (!slot_cross_call[s] && caller_int_used < 3 && s >= core->num_params) {
                    /* Caller-saved r8..r10: zero push/pop cost AND zero param conflict! */
                    uint8_t r = X64_CALLER_INT[caller_int_used++];
                    core->flop_phys[s] = r;
                    pinned_gpr_mask |= (1u << r);
                } else if (callee_int_used < 5) {
                    uint8_t r = X64_CALLEE_INT[callee_int_used++];
                    core->flop_phys[s] = r;
                    core->used_callee_mask |= (1u << r);
                    pinned_gpr_mask |= (1u << r);
                } else if (!slot_cross_call[s] && caller_int_used < 3) {
                    uint8_t r = X64_CALLER_INT[caller_int_used++];
                    core->flop_phys[s] = r;
                    pinned_gpr_mask |= (1u << r);
                } else {
                    core->flop_phys[s] = REG_SPILLED;
                    core->flop_spill_idx[s] = (uint8_t)core->num_extra_flops++;
                }
            }
        }

        /* Build combinational register pools excluding pinned regs */
        for (int k = 0; k < 6; k++) {
            uint8_t cand = X64_INT_COMB[k];
            if (!(pinned_gpr_mask & (1u << cand))) active_int_comb[n_active_int_comb++] = cand;
        }
        for (int k = 0; k < 12; k++) {
            uint8_t cand = X64_FP_COMB[k];
            if (!(pinned_xmm_mask & (1u << REG_FP_NUM(cand)))) active_fp_comb[n_active_fp_comb++] = cand;
        }
    }

    int32_t int_free_at[8];
    int32_t fp_free_at[16];
    for (int r = 0; r < 8;  r++) int_free_at[r] = -1;
    for (int r = 0; r < 16; r++) fp_free_at[r]  = -1;

    uint16_t num_spills = 0;

    /* Step 4: Linear-scan register allocation & Flip-Flop pinning/coalescing */
    for (uint32_t i = start; i < end; i++) {
        Node *n = &g_cf.nodes[i];
        if ((n->flags & FLAG_DEAD) || !op_produces_value(n->op)) continue;

        uint32_t end_use = s_last_use[i];
        bool is_fp = (n->flags & FLAG_FLOAT) != 0;

        /* 4a. Zero-cost Flip-Flop Pinning (with swap-safety check) */
        if (n->op == OP_FFLOP_RD) {
            int slot = n->imm;
            uint8_t preg = core->flop_phys[slot];
            if (preg != REG_SPILLED && preg != REG_NONE) {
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

        /* 4b. Direct Flip-Flop Destination Coalescing */
        if (end_use > i && g_cf.nodes[end_use].op == OP_FFLOP_WR &&
            g_cf.nodes[end_use].in0 == i) {
            int slot = g_cf.nodes[end_use].imm;
            if ((core->flop_is_fp[slot] != 0) == is_fp) {
                uint8_t preg = core->flop_phys[slot];
                if (preg != REG_SPILLED && preg != REG_NONE) {
                    bool safe = true;
                    /* Never coalesce across a call into a caller-saved register! */
                    if (s_call_pref[end_use] > s_call_pref[i] &&
                        !(target_arch == ARCH_ARM64 || (!REG_IS_FP(preg) && (core->used_callee_mask & (1u << preg))))) {
                        safe = false;
                    }
                    for (uint32_t k = start; safe && k < i; k++) {
                        Node *kn = &g_cf.nodes[k];
                        if (!(kn->flags & FLAG_DEAD) && kn->reg == preg && s_last_use[k] > i) {
                            safe = false;
                            break;
                        }
                    }
                    for (uint32_t k = i + 1; safe && k < end_use; k++) {
                        Node *kn = &g_cf.nodes[k];
                        if (kn->flags & FLAG_DEAD) continue;
                        if ((kn->op == OP_FFLOP_RD || kn->op == OP_FFLOP_WR) && kn->imm == slot) {
                            safe = false;
                        } else if (kn->op == OP_LABEL || is_branch_op(kn->op)) {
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

        /* 4c. Cross-call combinational wires must spill */
        if (s_call_pref[end_use] > s_call_pref[i]) {
            n->reg  = REG_SPILLED;
            n->next = num_spills++;
            continue;
        }

        /* 4d. Allocate from appropriate combinational register pool */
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
    for (uint32_t c = 0; c < g_cf.core_count; c++) {
        IPCore *core = &g_cf.cores[c];
        if (!core->is_defined) continue;
        pnr_one_core(core, target_arch);
    }
}
