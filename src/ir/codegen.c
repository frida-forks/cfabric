#include "cfabric_ir.h"

#include <stdlib.h>

int cf_codegen(int64_t start, int64_t parsed, int64_t lowered) {
    bool trace_phase = getenv("CF_LINK_TRACE") != NULL;
    bool trace_step = getenv("CF_JIT_TRACE") != NULL;

    if (trace_step) fprintf(stderr, "[step] opt\n");
    cf_opt_netlist();
    int64_t t_opt = cf_now_ns();

    g_cf.parse_ns = parsed - start;
    g_cf.ir_gen_ns = lowered - parsed;
    g_cf.opt_ns = t_opt - lowered;

    /* GPU targets produce kernel source text, not machine code in the JIT slab. */
    if (g_cf.target_arch == ARCH_CUDA || g_cf.target_arch == ARCH_HIP ||
        g_cf.target_arch == ARCH_METAL) {
        cf_gpu_emit_source();
        g_cf.jit_len = 0;
        int64_t tg = cf_now_ns();
        g_cf.compile_ns = tg - start;
        g_cf.codegen_ns = tg - t_opt;
        return 0;
    }

    if (g_cf.target_arch == ARCH_WASM) {
        cf_fabric_write_enable();
        cf_bitstream_emit_wasm();
        cf_fabric_exec_enable();
        int64_t tw = cf_now_ns();
        g_cf.compile_ns = tw - start;
        g_cf.codegen_ns = tw - t_opt;
        return 0;
    }

    if (trace_step) fprintf(stderr, "[step] pnr\n");
    cf_pnr_allocate(g_cf.target_arch);
    int64_t t_pnr = cf_now_ns();

    if (!(g_cf.cli_flags & CLI_VERILOG)) {
        if (trace_step) fprintf(stderr, "[step] emit\n");
        cf_fabric_write_enable();
        if (g_cf.target_arch == ARCH_ARM64) {
            cf_bitstream_emit_arm64();
        } else if (g_cf.target_arch == ARCH_RV64) {
            cf_bitstream_emit_rv64();
        } else if (g_cf.target_arch == ARCH_XTENSA) {
            cf_bitstream_emit_xtensa();
        } else {
            cf_bitstream_emit_x64();
        }
        if (!cf_link_active()) {
            cf_fabric_exec_enable();
            if (!(g_cf.cli_flags & CLI_BARE_METAL) && g_cf.target_arch == HOST_ARCH) {
                cf_fabric_flush_icache(g_cf.jit_buf, g_cf.jit_len);
            }
        }
    }

    int64_t t1 = cf_now_ns();
    g_cf.compile_ns = t1 - start;
    g_cf.codegen_ns = t1 - t_opt;
    if (trace_phase) {
        fprintf(stderr, "[phase] lex %.2f synth %.2f opt %.2f pnr %.2f emit %.2f ms\n",
                (double)(parsed - start) / 1e6, (double)(lowered - parsed) / 1e6,
                (double)(t_opt - lowered) / 1e6, (double)(t_pnr - t_opt) / 1e6,
                (double)(t1 - t_pnr) / 1e6);
    }
    return 0;
}
