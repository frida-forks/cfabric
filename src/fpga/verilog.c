/* ============================================================================
 * CFabric — Synthesizable 2-Process FSMD Verilog-2001 HLS Backend (--verilog)
 * Lowers CFabric's flat 16-byte Circuit Netlist directly into Verilator-clean
 * Verilog-2001 hardware modules (combinational LUT/DSP/MUX + clocked Flip-Flops).
 * ============================================================================ */
#include "cfabric_ir.h"

#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <unistd.h>

static int  s_vfd;
static char s_vbuf[4096];
static int  s_vlen;

static void v_flush(void) {
    if (s_vlen > 0) {
        ssize_t r = write(s_vfd, s_vbuf, (size_t)s_vlen);
        (void)r;
        s_vlen = 0;
    }
}

static void v_printf(const char *fmt, ...) {
    char tmp[1024];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(tmp, sizeof(tmp), fmt, ap);
    va_end(ap);
    if (n <= 0) return;
    if ((size_t)n >= sizeof(tmp)) {
        v_flush();
        va_start(ap, fmt);
        vdprintf(s_vfd, fmt, ap);
        va_end(ap);
        return;
    }
    if (s_vlen + n >= (int)sizeof(s_vbuf)) v_flush();
    memcpy(s_vbuf + s_vlen, tmp, (size_t)n);
    s_vlen += n;
}

static const char *v_cc_op(uint8_t cc, bool *out_unsigned) {
    *out_unsigned = false;
    switch (cc) {
    case CC_EQ: return "==";
    case CC_NE: return "!=";
    case CC_LT: return "<";
    case CC_LE: return "<=";
    case CC_GT: return ">";
    case CC_GE: return ">=";
    case CC_LO: *out_unsigned = true; return "<";
    case CC_LS: *out_unsigned = true; return "<=";
    case CC_HI: *out_unsigned = true; return ">";
    case CC_HS: *out_unsigned = true; return ">=";
    default:    return "!=";
    }
}

static uint32_t s_bb_start[MAX_VERILOG_BLOCKS];
static uint32_t s_bb_end[MAX_VERILOG_BLOCKS];
static uint32_t s_lbl_to_bb[MAX_LABELS];
static uint8_t  s_cross_bb[MAX_NODES];
static uint32_t s_node_bb[MAX_NODES];

static void emit_verilog_wire_ref(uint16_t w, uint32_t cur_bb) {
    if (s_cross_bb[w] && s_node_bb[w] != cur_bb) {
        v_printf("r_w%u", (unsigned)w);
    } else {
        v_printf("w%u", (unsigned)w);
    }
}

static bool core_uses_mem(uint32_t core_id) {
    if (core_id >= g_cf.core_count) return false;
    const IPCore *c = &g_cf.cores[core_id];
    for (uint32_t i = c->start_node; i < c->end_node; i++) {
        const Node *n = &g_cf.nodes[i];
        if (n->flags & FLAG_DEAD) continue;
        if (n->op == OP_MEM_LD || n->op == OP_MEM_ST) return true;
        if (n->op == OP_CORE_CALL && (uint32_t)n->imm != core_id) {
            if (core_uses_mem((uint32_t)n->imm)) return true;
        }
    }
    return false;
}

static void emit_verilog_core(const IPCore *core) {
    uint32_t start = core->start_node;
    uint32_t end   = core->end_node;

    /* Pass 1: Partition live nodes into FSM basic blocks (1..num_bb) */
    uint32_t num_bb = 0;
    bool cur_has_nodes = false;
    bool has_mem = false;
    bool has_tail = false;
    uint32_t call_cores[64];
    uint32_t num_call_cores = 0;
    uint32_t call_nodes[128];
    uint32_t call_node_bb[128];
    uint32_t num_call_nodes = 0;

    for (uint32_t i = start; i < end; i++) s_cross_bb[i] = 0;

    for (uint32_t i = start; i < end; i++) {
        const Node *n = &g_cf.nodes[i];
        if (n->flags & FLAG_DEAD) continue;
        if (n->op == OP_EXTERN_CALL) {
            if (strcmp(g_cf.externs[n->imm].name, "printf") != 0) {
                cf_die(0, "--verilog: external call '%s' is not synthesizable RTL",
                       g_cf.externs[n->imm].name);
            }
        }
        if (n->op == OP_MEM_LD || n->op == OP_MEM_ST) has_mem = true;
        if (n->op == OP_CORE_TAIL) has_tail = true;
        if (n->op == OP_CORE_CALL) {
            uint32_t cid = (uint32_t)n->imm;
            if (cid == (uint32_t)(core - g_cf.cores)) {
                cf_die(0, "--verilog: recursive call in '%s' is not synthesizable", core->name);
            }
            if (core_uses_mem(cid)) has_mem = true;
            bool seen = false;
            for (uint32_t k = 0; k < num_call_cores; k++) {
                if (call_cores[k] == cid) { seen = true; break; }
            }
            if (!seen && num_call_cores < 64) call_cores[num_call_cores++] = cid;
            if (num_call_nodes < 128) {
                call_nodes[num_call_nodes] = i;
                call_node_bb[num_call_nodes] = num_bb;
                num_call_nodes++;
            }
        }

        if (n->op == OP_LABEL) {
            if (cur_has_nodes) {
                s_bb_end[num_bb++] = i;
                cur_has_nodes = false;
            }
            s_lbl_to_bb[n->imm] = num_bb + 1; /* 1-based state index */
            continue;
        }
        if (!cur_has_nodes) {
            if (num_bb == MAX_VERILOG_BLOCKS)
                cf_die(0, "--verilog: too many states in '%s'", core->name);
            s_bb_start[num_bb] = i;
            cur_has_nodes = true;
        }
        s_node_bb[i] = num_bb;
        if (n->op == OP_JMP || n->op == OP_BRZ || n->op == OP_BRNZ ||
            n->op == OP_BR_CMP || n->op == OP_BR_CMP_IMM || n->op == OP_RET ||
            n->op == OP_CORE_TAIL || n->op == OP_CORE_CALL ||
            n->op == OP_MEM_LD || n->op == OP_MEM_ST) {
            s_bb_end[num_bb++] = i + 1;
            cur_has_nodes = false;
        }
    }
    if (cur_has_nodes) s_bb_end[num_bb++] = end;
    if (num_bb == 0) return;

    /* Detect cross-block SSA wires */
    for (uint32_t b = 0; b < num_bb; b++) {
        for (uint32_t i = s_bb_start[b]; i < s_bb_end[b]; i++) {
            const Node *n = &g_cf.nodes[i];
            if (n->flags & FLAG_DEAD) continue;
            uint16_t ins[3] = { n->in0, n->in1, n->in2 };
            for (int k = 0; k < 3; k++) {
                if (ins[k] != WIRE_NONE && s_node_bb[ins[k]] != b) {
                    s_cross_bb[ins[k]] = 1;
                }
            }
        }
    }

    /* Module Header */
    v_printf("module %s (\n", core->name);
    v_printf("    input  wire        clk,\n");
    v_printf("    input  wire        rst_n,\n");
    v_printf("    input  wire        start,\n");
    for (uint8_t p = 0; p < core->num_params; p++) {
        v_printf("    input  wire signed [63:0] arg%u,\n", (unsigned)p);
    }
    if (has_mem) {
        v_printf("    output reg  [63:0] mem_addr,\n");
        v_printf("    output reg  [63:0] mem_wdata,\n");
        v_printf("    output reg         mem_we,\n");
        v_printf("    input  wire [63:0] mem_rdata,\n");
    }
    v_printf("    output reg  signed [63:0] result,\n");
    v_printf("    output reg         done\n");
    v_printf(");\n\n");

    /* FSM State & Flip-Flop Bank Registers */
    v_printf("    localparam [15:0] ST_IDLE = 16'd0;\n");
    for (uint32_t b = 0; b < num_bb; b++) {
        v_printf("    localparam [15:0] ST_BB%u = 16'd%u;\n", b + 1, b + 1);
    }
    v_printf("    localparam [15:0] ST_DONE = 16'd%u;\n", num_bb + 1);
    for (uint32_t k = 0; k < num_call_nodes; k++) {
        v_printf("    localparam [15:0] ST_CALL_%u = 16'd%u;\n", call_nodes[k], num_bb + 2 + k);
    }
    v_printf("\n");

    v_printf("    reg [15:0] state, next_state;\n");
    v_printf("    reg signed [63:0] next_result;\n");
    for (uint16_t f = 0; f < core->num_locals; f++) {
        v_printf("    reg signed [63:0] ff_%u, next_ff_%u;\n", (unsigned)f, (unsigned)f);
    }
    if (has_tail) {
        for (uint8_t p = 0; p < core->num_params; p++) {
            v_printf("    reg signed [63:0] tail_arg_%u;\n", (unsigned)p);
        }
    }
    for (uint32_t i = start; i < end; i++) {
        const Node *n = &g_cf.nodes[i];
        if (n->flags & FLAG_DEAD) continue;
        if (n->op == OP_LABEL || n->op == OP_JMP || n->op == OP_BRZ || n->op == OP_BRNZ ||
            n->op == OP_BR_CMP || n->op == OP_BR_CMP_IMM || n->op == OP_FFLOP_WR ||
            n->op == OP_MEM_ST || n->op == OP_ARG || n->op == OP_CORE_TAIL || n->op == OP_RET) {
            continue;
        }
        v_printf("    reg signed [63:0] w%u;\n", i);
        if (s_cross_bb[i]) v_printf("    reg signed [63:0] r_w%u;\n", i);
    }

    /* Submodule instantiations for OP_CORE_CALL */
    for (uint32_t k = 0; k < num_call_cores; k++) {
        uint32_t cid = call_cores[k];
        const IPCore *callee = &g_cf.cores[cid];
        bool c_mem = core_uses_mem(cid);
        v_printf("    reg call_%u_start;\n", cid);
        for (uint8_t p = 0; p < callee->num_params; p++) {
            v_printf("    reg signed [63:0] call_%u_arg%u;\n", cid, (unsigned)p);
        }
        if (c_mem) {
            v_printf("    wire [63:0] call_%u_mem_addr, call_%u_mem_wdata;\n", cid, cid);
            v_printf("    wire call_%u_mem_we;\n", cid);
        }
        v_printf("    wire signed [63:0] call_%u_result;\n", cid);
        v_printf("    wire call_%u_done;\n", cid);
        v_printf("    %s u_call_%u (\n", callee->name, cid);
        v_printf("        .clk(clk), .rst_n(rst_n), .start(call_%u_start),\n", cid);
        for (uint8_t p = 0; p < callee->num_params; p++) {
            v_printf("        .arg%u(call_%u_arg%u),\n", (unsigned)p, cid, (unsigned)p);
        }
        if (c_mem) {
            v_printf("        .mem_addr(call_%u_mem_addr), .mem_wdata(call_%u_mem_wdata),\n", cid, cid);
            v_printf("        .mem_we(call_%u_mem_we), .mem_rdata(mem_rdata),\n", cid);
        }
        v_printf("        .result(call_%u_result), .done(call_%u_done)\n", cid, cid);
        v_printf("    );\n");
    }

    /* Process 1: Combinational LUT / DSP / MUX Fabric */
    v_printf("\n    always @(*) begin\n");
    for (uint32_t k = 0; k < num_call_cores; k++) {
        uint32_t cid = call_cores[k];
        v_printf("        call_%u_start = 1'b0;\n", cid);
        for (uint8_t p = 0; p < g_cf.cores[cid].num_params; p++) {
            v_printf("        call_%u_arg%u = 64'sd0;\n", cid, (unsigned)p);
        }
    }
    v_printf("        next_state  = state;\n");
    v_printf("        next_result = result;\n");
    if (has_mem) {
        v_printf("        mem_addr    = 64'd0;\n");
        v_printf("        mem_wdata   = 64'd0;\n");
        v_printf("        mem_we      = 1'b0;\n");
    }
    for (uint16_t f = 0; f < core->num_locals; f++) {
        v_printf("        next_ff_%u = ff_%u;\n", (unsigned)f, (unsigned)f);
    }
    if (has_tail) {
        for (uint8_t p = 0; p < core->num_params; p++) {
            v_printf("        tail_arg_%u = ff_%u;\n", (unsigned)p, (unsigned)p);
        }
    }
    for (uint32_t i = start; i < end; i++) {
        const Node *n = &g_cf.nodes[i];
        if (n->flags & FLAG_DEAD) continue;
        if (n->op == OP_LABEL || n->op == OP_JMP || n->op == OP_BRZ || n->op == OP_BRNZ ||
            n->op == OP_BR_CMP || n->op == OP_BR_CMP_IMM || n->op == OP_FFLOP_WR ||
            n->op == OP_MEM_ST || n->op == OP_ARG || n->op == OP_CORE_TAIL || n->op == OP_RET) {
            continue;
        }
        v_printf("        w%u = 64'sd0;\n", i);
    }

    v_printf("        case (state)\n");
    v_printf("            ST_IDLE: begin\n");
    v_printf("                if (start) begin\n");
    for (uint8_t p = 0; p < core->num_params; p++) {
        v_printf("                    next_ff_%u = arg%u;\n", (unsigned)p, (unsigned)p);
    }
    v_printf("                    next_state = ST_BB1;\n");
    v_printf("                end\n");
    v_printf("            end\n");

    for (uint32_t b = 0; b < num_bb; b++) {
        v_printf("            ST_BB%u: begin\n", b + 1);
        bool explicit_jump = false;
        for (uint32_t i = s_bb_start[b]; i < s_bb_end[b]; i++) {
            const Node *n = &g_cf.nodes[i];
            if (n->flags & FLAG_DEAD) continue;
            switch (n->op) {
            case OP_CONST:
                v_printf("                w%u = 64'h%016llx;\n", i, (unsigned long long)g_cf.consts[n->imm]);
                break;
            case OP_COPY:
                v_printf("                w%u = ", i); emit_verilog_wire_ref(n->in0, b); v_printf(";\n");
                break;
            case OP_FFLOP_RD:
                v_printf("                w%u = ff_%d;\n", i, n->imm);
                break;
            case OP_FFLOP_WR:
                v_printf("                next_ff_%d = ", n->imm); emit_verilog_wire_ref(n->in0, b); v_printf(";\n");
                break;
            case OP_SDIV: case OP_SMOD: {
                const char *ops = (n->op == OP_SDIV) ? "/" : "%";
                v_printf("                w%u = (", i);
                emit_verilog_wire_ref(n->in1, b);
                v_printf(" != 64'sd0) ? (");
                emit_verilog_wire_ref(n->in0, b);
                v_printf(" %s ", ops);
                emit_verilog_wire_ref(n->in1, b);
                v_printf(") : 64'sd0;\n");
                break;
            }
            case OP_ADD: case OP_SUB: case OP_MUL:
            case OP_AND: case OP_OR: case OP_XOR: case OP_SHL: case OP_ASR: {
                const char *ops = (n->op==OP_ADD)?"+":(n->op==OP_SUB)?"-":(n->op==OP_MUL)?"*":
                                  (n->op==OP_AND)?"&":(n->op==OP_OR)?"|":(n->op==OP_XOR)?"^":
                                  (n->op==OP_SHL)?"<<":">>>";
                v_printf("                w%u = ", i);
                emit_verilog_wire_ref(n->in0, b);
                v_printf(" %s ", ops);
                emit_verilog_wire_ref(n->in1, b);
                v_printf(";\n");
                break;
            }
            case OP_UDIV: case OP_UMOD: {
                const char *ops = (n->op == OP_UDIV) ? "/" : "%";
                v_printf("                w%u = (", i);
                emit_verilog_wire_ref(n->in1, b);
                v_printf(" != 64'sd0) ? $signed($unsigned(");
                emit_verilog_wire_ref(n->in0, b);
                v_printf(") %s $unsigned(", ops);
                emit_verilog_wire_ref(n->in1, b);
                v_printf(")) : 64'sd0;\n");
                break;
            }
            case OP_LSR: {
                v_printf("                w%u = $signed($unsigned(", i);
                emit_verilog_wire_ref(n->in0, b);
                v_printf(") >> $unsigned(");
                emit_verilog_wire_ref(n->in1, b);
                v_printf("));\n");
                break;
            }
            case OP_NEG:
                v_printf("                w%u = -", i); emit_verilog_wire_ref(n->in0, b); v_printf(";\n");
                break;
            case OP_BITNOT:
                v_printf("                w%u = ~", i); emit_verilog_wire_ref(n->in0, b); v_printf(";\n");
                break;
            case OP_LNOT:
                v_printf("                w%u = (", i); emit_verilog_wire_ref(n->in0, b);
                v_printf(" == 64'sd0) ? 64'sd1 : 64'sd0;\n");
                break;
            case OP_ABS:
                v_printf("                w%u = (", i); emit_verilog_wire_ref(n->in0, b);
                v_printf(" < 64'sd0) ? -"); emit_verilog_wire_ref(n->in0, b);
                v_printf(" : "); emit_verilog_wire_ref(n->in0, b); v_printf(";\n");
                break;
            case OP_CLZ:
                v_printf("                w%u =\n", i);
                for (unsigned bit = 0; bit < 64; bit++) {
                    v_printf("                    (");
                    emit_verilog_wire_ref(n->in0, b);
                    v_printf(" & 64'h%016llx) != 64'd0 ? 64'sd%u :\n", 1ULL << (63 - bit), bit);
                }
                v_printf("                    64'sd64;\n");
                break;
            case OP_ADD_IMM:
                v_printf("                w%u = ", i); emit_verilog_wire_ref(n->in0, b);
                v_printf(" + 64'sd%d;\n", n->imm);
                break;
            case OP_SUB_IMM:
                v_printf("                w%u = ", i); emit_verilog_wire_ref(n->in0, b);
                v_printf(" - 64'sd%d;\n", n->imm);
                break;
            case OP_SHL_IMM:
                v_printf("                w%u = ", i); emit_verilog_wire_ref(n->in0, b);
                v_printf(" << %u;\n", (unsigned)n->aux);
                break;
            case OP_ASR_IMM:
                v_printf("                w%u = ", i); emit_verilog_wire_ref(n->in0, b);
                v_printf(" >>> %u;\n", (unsigned)n->aux);
                break;
            case OP_LSR_IMM:
                v_printf("                w%u = $signed($unsigned(", i); emit_verilog_wire_ref(n->in0, b);
                v_printf(") >> %u);\n", (unsigned)n->aux);
                break;
            case OP_AND_IMM:
                v_printf("                w%u = ", i); emit_verilog_wire_ref(n->in0, b);
                v_printf(" & 64'h%016llx;\n", (unsigned long long)g_cf.consts[n->imm]);
                break;
            case OP_DSP_MADD:
                v_printf("                w%u = (", i); emit_verilog_wire_ref(n->in0, b);
                v_printf(" * "); emit_verilog_wire_ref(n->in1, b);
                v_printf(") + "); emit_verilog_wire_ref(n->in2, b); v_printf(";\n");
                break;
            case OP_DSP_MSUB:
                v_printf("                w%u = ", i); emit_verilog_wire_ref(n->in2, b);
                v_printf(" - ("); emit_verilog_wire_ref(n->in0, b);
                v_printf(" * "); emit_verilog_wire_ref(n->in1, b); v_printf(");\n");
                break;
            case OP_DSP_ADD_SHL:
                v_printf("                w%u = ", i); emit_verilog_wire_ref(n->in0, b);
                v_printf(" + ("); emit_verilog_wire_ref(n->in1, b);
                v_printf(" << %u);\n", (unsigned)n->aux);
                break;
            case OP_DSP_ADD_ASR:
                v_printf("                w%u = ", i); emit_verilog_wire_ref(n->in0, b);
                v_printf(" + ("); emit_verilog_wire_ref(n->in1, b);
                v_printf(" >>> %u);\n", (unsigned)n->aux);
                break;
            case OP_MUX_TST1:
                v_printf("                w%u = ((", i); emit_verilog_wire_ref(n->in2, b);
                v_printf(" & 64'sd1) == 64'sd0) ? "); emit_verilog_wire_ref(n->in0, b);
                v_printf(" : ("); emit_verilog_wire_ref(n->in1, b);
                v_printf(" + 64'sd%u);\n", (unsigned)n->aux);
                break;
            case OP_MUX:
                v_printf("                w%u = (", i); emit_verilog_wire_ref(n->in2, b);
                v_printf(" != 64'sd0) ? "); emit_verilog_wire_ref(n->in0, b);
                v_printf(" : "); emit_verilog_wire_ref(n->in1, b); v_printf(";\n");
                break;
            case OP_MUX_CMP_IMM: {
                bool uns = false;
                const char *cc = v_cc_op(n->aux, &uns);
                v_printf("                w%u = (%s(", i, uns ? "$unsigned" : "");
                emit_verilog_wire_ref(n->in2, b);
                v_printf(") %s %s64'd%d) ? ", cc, uns ? "" : "64'sd", n->imm);
                emit_verilog_wire_ref(n->in0, b);
                v_printf(" : "); emit_verilog_wire_ref(n->in1, b); v_printf(";\n");
                break;
            }
            case OP_CMP: case OP_CMP_IMM: {
                bool uns = false;
                const char *cc = v_cc_op(n->aux, &uns);
                v_printf("                w%u = (", i);
                if (uns) v_printf("$unsigned(");
                emit_verilog_wire_ref(n->in0, b);
                if (uns) v_printf(")");
                v_printf(" %s ", cc);
                if (n->op == OP_CMP) {
                    if (uns) v_printf("$unsigned(");
                    emit_verilog_wire_ref(n->in1, b);
                    if (uns) v_printf(")");
                } else {
                    v_printf("%s%d", uns ? "64'd" : "64'sd", n->imm);
                }
                v_printf(") ? 64'sd1 : 64'sd0;\n");
                break;
            }
            case OP_SXTB:
                v_printf("                w%u = $signed(", i); emit_verilog_wire_ref(n->in0, b); v_printf("[7:0]);\n");
                break;
            case OP_SXTH:
                v_printf("                w%u = $signed(", i); emit_verilog_wire_ref(n->in0, b); v_printf("[15:0]);\n");
                break;
            case OP_SXTW:
                v_printf("                w%u = $signed(", i); emit_verilog_wire_ref(n->in0, b); v_printf("[31:0]);\n");
                break;
            case OP_UXTB:
                v_printf("                w%u = $signed({56'd0, ", i); emit_verilog_wire_ref(n->in0, b); v_printf("[7:0]});\n");
                break;
            case OP_UXTH:
                v_printf("                w%u = $signed({48'd0, ", i); emit_verilog_wire_ref(n->in0, b); v_printf("[15:0]});\n");
                break;
            case OP_UXTW:
                v_printf("                w%u = $signed({32'd0, ", i); emit_verilog_wire_ref(n->in0, b); v_printf("[31:0]});\n");
                break;
            case OP_MEM_LD:
                v_printf("                mem_addr = "); emit_verilog_wire_ref(n->in0, b);
                if (n->in1 != WIRE_NONE) {
                    v_printf(" + ("); emit_verilog_wire_ref(n->in1, b);
                    v_printf(" << %u)", (unsigned)MEM_AUX_SCALE(n->aux));
                }
                if (n->imm != 0) v_printf(" + 64'sd%d", n->imm);
                v_printf(";\n                w%u = $signed(mem_rdata);\n", i);
                break;
            case OP_MEM_ST:
                v_printf("                mem_addr  = "); emit_verilog_wire_ref(n->in0, b);
                if (n->in1 != WIRE_NONE) {
                    v_printf(" + ("); emit_verilog_wire_ref(n->in1, b);
                    v_printf(" << %u)", (unsigned)MEM_AUX_SCALE(n->aux));
                }
                if (n->imm != 0) v_printf(" + 64'sd%d", n->imm);
                v_printf(";\n                mem_wdata = "); emit_verilog_wire_ref(n->in2, b);
                v_printf(";\n                mem_we    = 1'b1;\n");
                break;
            case OP_GLOB_ADDR:
            case OP_STR_ADDR:
                v_printf("                w%u = 64'sd%d;\n", i, n->imm);
                break;
            case OP_EXTERN_CALL:
                v_printf("                w%u = 64'sd0;\n", i);
                break;
            case OP_ARG:
                if (has_tail) {
                    v_printf("                tail_arg_%u = ", (unsigned)(n->aux & 0xF));
                    emit_verilog_wire_ref(n->in0, b); v_printf(";\n");
                }
                break;
            case OP_CORE_TAIL:
                for (uint8_t p = 0; p < core->num_params; p++) {
                    v_printf("                next_ff_%u = tail_arg_%u;\n", (unsigned)p, (unsigned)p);
                }
                v_printf("                next_state = ST_BB1;\n");
                explicit_jump = true;
                break;
            case OP_CORE_CALL:
                v_printf("                call_%u_start = 1'b1;\n", (unsigned)n->imm);
                v_printf("                next_state = ST_CALL_%u;\n", i);
                explicit_jump = true;
                break;
            case OP_JMP:
                v_printf("                next_state = ST_BB%u;\n", s_lbl_to_bb[n->imm]);
                explicit_jump = true;
                break;
            case OP_BRZ: case OP_BRNZ:
                v_printf("                if ("); emit_verilog_wire_ref(n->in0, b);
                v_printf(" %s 64'sd0) next_state = ST_BB%u;\n",
                         n->op == OP_BRZ ? "==" : "!=", s_lbl_to_bb[n->imm]);
                if (b + 1 < num_bb) v_printf("                else next_state = ST_BB%u;\n", b + 2);
                else                v_printf("                else next_state = ST_DONE;\n");
                explicit_jump = true;
                break;
            case OP_BR_CMP: case OP_BR_CMP_IMM: {
                bool uns = false;
                const char *cc = v_cc_op(n->aux, &uns);
                v_printf("                if (");
                if (uns) v_printf("$unsigned(");
                emit_verilog_wire_ref(n->in0, b);
                if (uns) v_printf(")");
                v_printf(" %s ", cc);
                if (n->op == OP_BR_CMP) {
                    if (uns) v_printf("$unsigned(");
                    emit_verilog_wire_ref(n->in1, b);
                    if (uns) v_printf(")");
                } else {
                    v_printf("%s%u", uns ? "64'd" : "64'sd", (unsigned)n->next);
                }
                v_printf(") next_state = ST_BB%u;\n", s_lbl_to_bb[n->imm]);
                if (b + 1 < num_bb) v_printf("                else next_state = ST_BB%u;\n", b + 2);
                else                v_printf("                else next_state = ST_DONE;\n");
                explicit_jump = true;
                break;
            }
            case OP_RET:
                if (n->in0 != WIRE_NONE) {
                    v_printf("                next_result = "); emit_verilog_wire_ref(n->in0, b); v_printf(";\n");
                }
                v_printf("                next_state = ST_DONE;\n");
                explicit_jump = true;
                break;
            default:
                fprintf(stderr, "cfabric: verilog HLS: unsupported IR opcode %u in core '%s' (node %u)\n",
                        (unsigned)n->op, core->name, i);
                v_printf("                /* UNSUPPORTED IR opcode %u (node %u) */\n", (unsigned)n->op, i);
                break;
            }
        }
        if (!explicit_jump) {
            if (b + 1 < num_bb) v_printf("                next_state = ST_BB%u;\n", b + 2);
            else                v_printf("                next_state = ST_DONE;\n");
        }
        v_printf("            end\n");
    }

    for (uint32_t k = 0; k < num_call_nodes; k++) {
        uint32_t ci = call_nodes[k];
        uint32_t cb = call_node_bb[k];
        uint32_t cid = (uint32_t)g_cf.nodes[ci].imm;
        v_printf("            ST_CALL_%u: begin\n", ci);
        if (core_uses_mem(cid)) {
            v_printf("                mem_addr  = call_%u_mem_addr;\n", cid);
            v_printf("                mem_wdata = call_%u_mem_wdata;\n", cid);
            v_printf("                mem_we    = call_%u_mem_we;\n", cid);
        }
        v_printf("                if (call_%u_done) begin\n", cid);
        v_printf("                    w%u = call_%u_result;\n", ci, cid);
        if (cb + 1 < num_bb) {
            v_printf("                    next_state = ST_BB%u;\n", cb + 2);
        } else {
            v_printf("                    next_state = ST_DONE;\n");
        }
        v_printf("                end\n");
        v_printf("            end\n");
    }
    v_printf("            ST_DONE: begin\n");
    v_printf("                if (!start) next_state = ST_IDLE;\n");
    v_printf("            end\n");
    v_printf("            default: next_state = ST_IDLE;\n");
    v_printf("        endcase\n");
    v_printf("    end\n\n");

    /* Process 2: Clocked Flip-Flop Bank */
    v_printf("    always @(posedge clk or negedge rst_n) begin\n");
    v_printf("        if (!rst_n) begin\n");
    v_printf("            state  <= ST_IDLE;\n");
    v_printf("            result <= 64'sd0;\n");
    v_printf("            done   <= 1'b0;\n");
    for (uint16_t f = 0; f < core->num_locals; f++) {
        v_printf("            ff_%u <= 64'sd0;\n", (unsigned)f);
    }
    for (uint32_t i = start; i < end; i++) {
        if (s_cross_bb[i]) v_printf("            r_w%u <= 64'sd0;\n", i);
    }
    v_printf("        end else begin\n");
    v_printf("            state  <= next_state;\n");
    v_printf("            result <= next_result;\n");
    v_printf("            done   <= (next_state == ST_DONE);\n");
    for (uint16_t f = 0; f < core->num_locals; f++) {
        v_printf("            ff_%u <= next_ff_%u;\n", (unsigned)f, (unsigned)f);
    }
    for (uint32_t i = start; i < end; i++) {
        if (s_cross_bb[i]) {
            v_printf("            if (state == ST_BB%u) r_w%u <= w%u;\n", s_node_bb[i] + 1, i, i);
        }
        const Node *pn = &g_cf.nodes[i];
        if (!(pn->flags & FLAG_DEAD) && pn->op == OP_EXTERN_CALL &&
            strcmp(g_cf.externs[pn->imm].name, "printf") == 0) {
            /* Emit simulation-only $display for the first formatted argument (aux == 1). */
            for (uint32_t j = i; j > start; j--) {
                const Node *an = &g_cf.nodes[j - 1];
                if (s_node_bb[j - 1] != s_node_bb[i]) break;
                if (!(an->flags & FLAG_DEAD) && an->op == OP_ARG && (an->aux & 0x3Fu) == 1) {
                    v_printf("            if (state == ST_BB%u) $display(\"PRINTF=%%0d\", ", s_node_bb[i] + 1);
                    emit_verilog_wire_ref(an->in0, s_node_bb[i]);
                    v_printf(");\n");
                    break;
                }
            }
        }
        for (uint32_t k = 0; k < num_call_nodes; k++) {
            uint32_t ci = call_nodes[k];
            uint32_t cid = (uint32_t)g_cf.nodes[ci].imm;
            if (s_cross_bb[ci]) {
                v_printf("            if (state == ST_CALL_%u && call_%u_done) r_w%u <= call_%u_result;\n",
                         ci, cid, ci, cid);
            }
        }
    }
    v_printf("        end\n");
    v_printf("    end\n");
    v_printf("endmodule\n\n");
}

void cf_verilog_emit(int out_fd) {
    s_vfd  = out_fd;
    s_vlen = 0;
    v_printf("// Generated by CFabric HLS Verilog-2001 Backend\n");
    v_printf("// 2-Process Verilator-Clean FSMD (Combinational LUT/DSP/MUX + Clocked Flip-Flops)\n\n");

    for (uint32_t c = 0; c < g_cf.core_count; c++) {
        const IPCore *core = &g_cf.cores[c];
        if (!core->is_defined) continue;
        if (strcmp(core->name, "__cf_init_globals") == 0) continue;
        emit_verilog_core(core);
    }
    v_flush();
}

void cf_verilog_emit_tb(int out_fd) {
    s_vfd  = out_fd;
    s_vlen = 0;
    const IPCore *top = NULL;
    for (uint32_t c = 0; c < g_cf.core_count; c++) {
        const IPCore *core = &g_cf.cores[c];
        if (!core->is_defined) continue;
        if (strcmp(core->name, "__cf_init_globals") == 0) continue;
        top = core;
        if (strcmp(core->name, "main") == 0) break;
    }
    if (!top) return;

    bool top_has_mem = core_uses_mem((uint32_t)(top - g_cf.cores));
    v_printf("// Auto-generated Verilator-clean Testbench for %s\n", top->name);
    v_printf("module tb_%s;\n", top->name);
    v_printf("    reg clk;\n");
    v_printf("    reg rst_n;\n");
    v_printf("    reg start;\n");
    if (top_has_mem) {
        v_printf("    wire [63:0] mem_addr;\n");
        v_printf("    wire [63:0] mem_wdata;\n");
        v_printf("    wire        mem_we;\n");
        v_printf("    wire [63:0] mem_rdata;\n");
        v_printf("    reg  [63:0] mem [0:1023];\n");
        v_printf("    assign mem_rdata = mem[mem_addr[12:3]];\n");
        v_printf("    always @(posedge clk) if (mem_we) mem[mem_addr[12:3]] <= mem_wdata;\n");
    }
    v_printf("    wire done;\n");
    v_printf("    wire signed [63:0] result;\n");
    v_printf("    always #5 clk = ~clk;\n\n");
    v_printf("    %s dut (\n", top->name);
    v_printf("        .clk(clk),\n        .rst_n(rst_n),\n        .start(start),\n");
    if (top_has_mem) {
        v_printf("        .mem_addr(mem_addr),\n        .mem_wdata(mem_wdata),\n");
        v_printf("        .mem_we(mem_we),\n        .mem_rdata(mem_rdata),\n");
    }
    v_printf("        .done(done),\n        .result(result)\n    );\n\n");
    v_printf("    initial begin\n");
    if (top_has_mem) {
        v_printf("        integer mi;\n");
        v_printf("        for (mi = 0; mi < 1024; mi = mi + 1) mem[mi] = 64'd0;\n");
        for (uint32_t off = 0; off < g_cf.data_used && (off >> 3) < 1024; off += 8) {
            uint64_t val = 0;
            uint32_t rem = g_cf.data_used - off;
            memcpy(&val, &g_cf.data_arena[off], rem < 8 ? rem : 8);
            if (val != 0) {
                v_printf("        mem[%u] = 64'h%016llx;\n", off >> 3, (unsigned long long)val);
            }
        }
    }
    v_printf("        clk = 0; rst_n = 0; start = 0;\n");
    v_printf("        $dumpfile(\"%s.vcd\");\n", top->name);
    v_printf("        $dumpvars(0, tb_%s);\n", top->name);
    v_printf("        #12 rst_n = 1; start = 1;\n");
    v_printf("        #10 start = 0;\n");
    v_printf("        wait(done);\n");
    v_printf("        #10 $display(\"RESULT=%%0d\", result);\n");
    v_printf("        $finish;\n");
    v_printf("    end\n");
    v_printf("endmodule\n");
    v_flush();
}
