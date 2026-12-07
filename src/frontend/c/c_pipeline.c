#include "c_synth_internal.h"

#include <stdlib.h>

int cf_compile_pipeline(const char *src) {
    int64_t t0 = cf_now_ns();
    int trace_phase = getenv("CF_LINK_TRACE") != NULL;
    int trace_step  = getenv("CF_JIT_TRACE") != NULL;

    if (trace_step) fprintf(stderr, "[step] lex\n");
    cf_lex_and_preprocess(src);
    int64_t t_lex = cf_now_ns();
#if CF_FRONTEND_CHECKED_C
    if (g_cf.cli_flags & CLI_CHECKED) {
        cf_synth_checked_c();
        return cf_codegen(t0, t_lex, cf_now_ns());
    }
#endif
#if defined(__aarch64__) && (defined(__APPLE__) || defined(__linux__))
    uint32_t lex_strings = g_cf.str_used;
    if (cf_batches_object_ir()) cf_arm64_object_pipeline_begin(trace_phase, true);
#endif
    if (trace_step) fprintf(stderr, "[step] synth\n");
    cf_synth_program();
    int64_t t_synth = cf_now_ns();
    if (cf_batches_object_ir()) {
#if defined(__aarch64__) && (defined(__APPLE__) || defined(__linux__))
        bool from_source = cf_arm64_object_source_active();
        bool emitted = cf_arm64_object_pipeline_finish();
        if (!emitted && from_source) {
            g_cf.str_used = lex_strings;
            cf_arm64_object_pipeline_begin(trace_phase, false);
            cf_synth_program();
            t_synth = cf_now_ns();
            emitted = cf_arm64_object_pipeline_finish();
        }
        if (emitted) {
            g_cf.compile_ns = cf_now_ns() - t0;
            if (trace_phase)
                fprintf(stderr, "[phase] lex %.2f synth %.2f backend wait and merge %.2f ms\n",
                        (double)(t_lex - t0) / 1e6, (double)(t_synth - t_lex) / 1e6,
                        (double)(g_cf.compile_ns - (t_synth - t0)) / 1e6);
            return 0;
        }
#endif
        cf_fabric_write_enable();
        cf_arm64_emit_start();
        int64_t opt_ns = 0, pnr_ns = 0, emit_ns = 0;
        bool time_phases = trace_phase || (g_cf.cli_flags & CLI_DUMP_STATS);
        while (cf_load_object_batch()) {
            int64_t before = time_phases ? cf_now_ns() : 0;
            cf_opt_netlist();
            int64_t after_opt = time_phases ? cf_now_ns() : 0;
            cf_pnr_allocate(ARCH_ARM64);
            int64_t after_pnr = time_phases ? cf_now_ns() : 0;
            if (g_cf.cli_flags & CLI_DUMP_NETLIST) cf_netlist_dump(stderr, NULL);
            cf_arm64_emit_batch();
            if (time_phases) {
                opt_ns += after_opt - before;
                pnr_ns += after_pnr - after_opt;
                emit_ns += cf_now_ns() - after_pnr;
            }
        }
        cf_arm64_emit_finish();
        cf_fabric_exec_enable();
        g_cf.compile_ns = cf_now_ns() - t0;
        g_cf.parse_ns = t_lex - t0;
        g_cf.ir_gen_ns = t_synth - t_lex;
        g_cf.opt_ns = opt_ns;
        g_cf.codegen_ns = pnr_ns + emit_ns;
        if (trace_phase) {
            fprintf(stderr, "[phase] lex %.2f synth %.2f opt %.2f pnr %.2f emit %.2f ms\n",
                    (double)(t_lex - t0) / 1e6, (double)(t_synth - t_lex) / 1e6,
                    (double)opt_ns / 1e6, (double)pnr_ns / 1e6, (double)emit_ns / 1e6);
        }
        return 0;
    }
    return cf_codegen(t0, t_lex, t_synth);
}
