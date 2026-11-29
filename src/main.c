/* ============================================================================
 * CFabric — Dual-ISA (ARM64 & x86-64) CLI Driver, Netlist/Disasm Dumper & Stats
 * Usage:
 *   ./cfabric [options] <file.c> [prog_args...]
 *   ./cfabric [options] -e "<c_code>"
 * Options:
 *   --arch=arm64|x64  Select target ISA (defaults to host ISA)
 *   --netlist         Dump synthesized FPGA circuit netlist
 *   --disasm          Dump raw emitted machine-code hex bytes/words
 *   --stats           Print synthesis, optimization, compile & execution telemetry
 *   --verilog         Emit synthesizable Verilog-2001 HLS RTL (-o out.v or stdout)
 *   --bare-metal      Emit bootable bare-metal kernel (-o kernel.bin / kernel.elf)
 *   -o <path>         Output file path for --verilog or --bare-metal
 *   -I <dir>          Add local #include search directory
 *   -D NAME[=VAL]     Define preprocessor macro
 * ============================================================================ */
#include "cfabric_ir.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>

static const char *op_name(uint8_t op) {
    static const char *names[OP_COUNT] = {
        "NOP","CONST","COPY","ADD","SUB","MUL","SDIV","SMOD","UDIV","UMOD",
        "AND","OR","XOR","SHL","ASR","LSR","NEG","BITNOT","LNOT","ABS","POPCNT","CTZ","CMP",
        "SXTB","SXTH","SXTW","UXTB","UXTH","UXTW",
        "MUX","MUX_CMP_IMM","MUX_TST1","DSP_MADD","DSP_MSUB","DSP_ADD_SHL","DSP_ADD_ASR","SMULH",
        "SHL_IMM","ASR_IMM","LSR_IMM","AND_IMM","ADD_IMM","SUB_IMM","CMP_IMM",
        "FADD","FSUB","FMUL","FDIV","FNEG","FABS","FSQRT","FFLOOR","FMIN","FMAX","FCMP",
        "DSP_FMADD","DSP_FMSUB","ITOF","UTOF","FTOI","FTOU","F32_TO_F64","F64_TO_F32",
        "FFLOP_RD","FFLOP_WR","STACK_ADDR","GLOB_ADDR","STR_ADDR","CORE_ADDR","MEM_LD","MEM_ST",
        "LABEL","JMP","BRZ","BRNZ","BR_CMP","BR_CMP_IMM","BR_FCMP",
        "ARG","CORE_CALL","CORE_TAIL","EXTERN_CALL","CALL_IND","RET","VA_BASE",
        "VLOAD","VSTORE","VSPLAT","VADD","VSUB","VMUL","VFMA","VBIT","VHSUM",
        "PEEK8","PEEK32","PEEK64","POKE8","POKE32","POKE64",
        "INB","OUTB","OUTW","TIMER_TICKS","TIMER_FREQ","WFI","POWEROFF"
    };
    return (op < OP_COUNT && names[op]) ? names[op] : "?";
}

static const char *arch_label(int arch) {
    if (arch == ARCH_ARM64) return "ARM64";
    if (arch == ARCH_RV64)  return "RV64";
    return "x86-64";
}

static void fmt_reg(uint8_t reg, int arch, char *buf) {
    static const char *x64_gpr[16] = {
        "rax","rcx","rdx","rbx","rsp","rbp","rsi","rdi",
        "r8","r9","r10","r11","r12","r13","r14","r15"
    };
    static const char *rv_gpr[32] = {
        "zero","ra","sp","gp","tp","t0","t1","t2",
        "s0","s1","a0","a1","a2","a3","a4","a5",
        "a6","a7","s2","s3","s4","s5","s6","s7",
        "s8","s9","s10","s11","t3","t4","t5","t6"
    };
    static const char *rv_fpr[32] = {
        "ft0","ft1","ft2","ft3","ft4","ft5","ft6","ft7",
        "fs0","fs1","fa0","fa1","fa2","fa3","fa4","fa5",
        "fa6","fa7","fs2","fs3","fs4","fs5","fs6","fs7",
        "fs8","fs9","fs10","fs11","ft8","ft9","ft10","ft11"
    };
    if (reg == REG_NONE)    { strcpy(buf, "-"); return; }
    if (reg == REG_SPILLED) { strcpy(buf, "SPILL"); return; }
    if (REG_IS_FP(reg)) {
        unsigned fn = (unsigned)REG_FP_NUM(reg);
        if (arch == ARCH_ARM64)     sprintf(buf, "d%u", fn);
        else if (arch == ARCH_RV64) strcpy(buf, (fn < 32) ? rv_fpr[fn] : "?");
        else                        sprintf(buf, "xmm%u", fn);
        return;
    }
    if (arch == ARCH_ARM64)     sprintf(buf, "x%u", (unsigned)reg);
    else if (arch == ARCH_RV64) strcpy(buf, (reg < 32) ? rv_gpr[reg] : "?");
    else                        strcpy(buf, (reg < 16) ? x64_gpr[reg] : "?");
}

static void dump_netlist(void) {
    for (uint32_t c = 0; c < g_cf.core_count; c++) {
        const IPCore *core = &g_cf.cores[c];
        if (!core->is_defined) continue;
        fprintf(stderr, "=== IP Core: %s (int_flops=%u fp_flops=%u spills=%u stack=%uB) ===\n",
                core->name, core->num_int_flops, core->num_fp_flops, core->num_spills, core->local_mem_bytes);
        for (uint32_t i = core->start_node; i < core->end_node; i++) {
            const Node *n = &g_cf.nodes[i];
            if (n->flags & FLAG_DEAD) continue;
            char rbuf[16];
            fmt_reg(n->reg, g_cf.target_arch, rbuf);
            fprintf(stderr, "  w%-4u %-13s in=(", i, op_name(n->op));
            if (n->in0 == WIRE_NONE) fprintf(stderr, "-,"); else fprintf(stderr, "%u,", n->in0);
            if (n->in1 == WIRE_NONE) fprintf(stderr, "-,"); else fprintf(stderr, "%u,", n->in1);
            if (n->in2 == WIRE_NONE) fprintf(stderr, "-)"); else fprintf(stderr, "%u)", n->in2);
            fprintf(stderr, " reg=%-5s", rbuf);
            if (n->op == OP_CONST && !(n->flags & FLAG_FLOAT)) {
                fprintf(stderr, " val=%lld", (long long)g_cf.consts[n->imm]);
            } else if (n->op == OP_FFLOP_RD || n->op == OP_FFLOP_WR) {
                fprintf(stderr, " slot=%d", n->imm);
            } else if (n->op == OP_CMP_IMM || n->op == OP_MUX_CMP_IMM) {
                fprintf(stderr, " k=%lld cc=%u", (long long)n->imm, n->aux);
            } else if (n->op == OP_LABEL || n->op == OP_JMP || n->op == OP_BRZ || n->op == OP_BRNZ ||
                       n->op == OP_BR_CMP || n->op == OP_BR_CMP_IMM || n->op == OP_BR_FCMP) {
                fprintf(stderr, " L%d", n->imm);
                if (n->op == OP_BR_CMP_IMM)
                    fprintf(stderr, " k=%lld cc=%u", (long long)(uint16_t)n->next, n->aux);
            } else if (n->op == OP_EXTERN_CALL) {
                fprintf(stderr, " extern=%s", g_cf.externs[n->imm].name);
            } else if (n->op == OP_CORE_CALL || n->op == OP_CORE_TAIL) {
                fprintf(stderr, " core=%s", g_cf.cores[n->imm].name);
            }
            fprintf(stderr, "\n");
        }
    }
}

static void dump_disasm(void) {
    fprintf(stderr, "=== Emitted %s Bitstream (%u bytes) ===\n",
            arch_label(g_cf.target_arch), g_cf.jit_len);
    if (g_cf.target_arch == ARCH_ARM64 || g_cf.target_arch == ARCH_RV64) {
        for (uint32_t off = 0; off + 4 <= g_cf.jit_len; off += 4) {
            uint32_t w = 0;
            memcpy(&w, g_cf.jit_buf + off, 4);
            fprintf(stderr, "  %04x: %08x\n", off, w);
        }
    } else {
        for (uint32_t off = 0; off < g_cf.jit_len; off += 16) {
            fprintf(stderr, "  %04x:", off);
            for (uint32_t j = 0; j < 16 && off + j < g_cf.jit_len; j++) {
                fprintf(stderr, " %02x", g_cf.jit_buf[off + j]);
            }
            fprintf(stderr, "\n");
        }
    }
}

static void print_usage(void) {
    fprintf(stderr,
        "CFabric — Quad-target (ARM64, x86-64, RISC-V 64 & wasm32) C99 Compiler & Micro-JIT\n"
        "Usage: cfabric [options] <file.c> [prog_args...]\n"
        "       cfabric [options] -e \"<c_code>\"\n"
        "Options:\n"
        "  --arch=arm64|x64|rv64|wasm  Target ISA (default: %s)\n"
        "  --zbb                  RV64: use Zbb (cpop/ctz) instead of SWAR sequences\n"
        "  --wasm-names           wasm: emit the \"name\" section (debug symbols)\n"
        "  --netlist              Print synthesized FPGA circuit netlist\n"
        "  --disasm               Dump emitted machine-code hex bitstream\n"
        "  --stats                Print compile/run telemetry\n"
        "  --emit-only            Compile and emit, then stop before running (native)\n"
        "  --link a.c b.c ...     Compile each file separately and link them (ARM64)\n"
        "  --parallel[=N]         Split eligible loops across N threads (default: all CPUs)\n"
        "  --par-unroll[=N]       Force spatial unroll (N lanes, no threads; testing)\n"
        "  --verilog              Emit Verilator-clean Verilog-2001 RTL\n"
        "  --bare-metal           Emit bootable bare-metal kernel (-o path)\n"
        "  -o <path>              Output file path\n"
        "  -I <dir>               Add #include search directory\n"
        "  -D NAME[=VAL]          Define macro\n",
        HOST_ARCH == ARCH_ARM64 ? "arm64" : (HOST_ARCH == ARCH_RV64 ? "rv64" : "x64"));
}

static int load_source(const char *path) {
    const char *slash = strrchr(path, '/');
    if (slash) {
        size_t dl = (size_t)(slash - path);
        if (dl >= sizeof(g_cf.base_dir)) dl = sizeof(g_cf.base_dir) - 1;
        memcpy(g_cf.base_dir, path, dl);
        g_cf.base_dir[dl] = '\0';
    }
    int fd = open(path, O_RDONLY);
    if (fd < 0) {
        fprintf(stderr, "cfabric: cannot open '%s'\n", path);
        return -1;
    }
    ssize_t n = read(fd, g_cf.src_buf, SRC_BUF_SIZE - 1);
    close(fd);
    if (n < 0) n = 0;
    g_cf.src_buf[n] = '\0';
    return 0;
}

/* Separate compilation: every input is compiled on its own and appended to
 * the JIT slab / data arena, then the recorded cross-TU references are
 * resolved and patched.  This is what turns 80 Doom TUs into one program. */
static int run_link(char **inputs, int n_inputs, int argc, char **argv, int prog_start) {
    int64_t t0 = cf_now_ns();

    if (g_cf.target_arch != HOST_ARCH || HOST_ARCH != ARCH_ARM64) {
        fprintf(stderr, "cfabric: --link is implemented for ARM64 hosts only\n");
        return 1;
    }
    if (g_cf.cli_flags & (CLI_BARE_METAL | CLI_VERILOG)) {
        fprintf(stderr, "cfabric: --link cannot be combined with --bare-metal/--verilog\n");
        return 1;
    }

    cf_link_begin();
    g_cf.jit_len = 0;
    int main_off = -1;

    for (int i = 0; i < n_inputs; i++) {
        if (load_source(inputs[i]) != 0) return 1;

        g_cf.jit_base_off = g_cf.jit_len;
        g_cf.data_base    = cf_link_data_end();

        cf_compile_pipeline(g_cf.src_buf);

        /* Publish this TU's externally visible symbols.  `static` functions and
         * objects are invisible to other TUs, so they must not enter the table
         * (Doom has many file-local helpers with identical names). */
        for (uint32_t c = 0; c < g_cf.core_count; c++) {
            IPCore *co = &g_cf.cores[c];
            if (co->is_defined && !co->is_static)
                cf_link_add_sym(co->name, 1, co->jit_offset, co->body_offset);
        }
        for (uint32_t gi = 0; gi < g_cf.global_count; gi++) {
            GlobalVar *gv = &g_cf.globals[gi];
            if (gv->is_static || strncmp(gv->name, "__sl_", 5) == 0) continue;
            cf_link_add_sym(gv->name, 0, g_cf.data_base + gv->data_off, 0);
        }
        if (g_cf.main_core_id >= 0) main_off = (int)g_cf.cores[g_cf.main_core_id].jit_offset;
        if (g_cf.init_core_id >= 0) cf_link_note_init(g_cf.cores[g_cf.init_core_id].jit_offset);

        /* Strings go into the arena after this TU's globals: the compiler's
         * str_pool is reset for the next TU, so they cannot stay there. */
        uint32_t str_off  = (g_cf.data_used + 15u) & ~15u;
        uint32_t tu_end   = str_off + g_cf.str_used;
        if ((uint64_t)g_cf.data_base + tu_end >= DATA_ARENA_SIZE) {
            cf_die(0, "link: data arena overflow (%u TUs, %u bytes)",
                   (unsigned)n_inputs, (unsigned)(g_cf.data_base + tu_end));
        }
        if (g_cf.str_used > 0) {
            memcpy(g_cf.data_arena + g_cf.data_base + str_off, g_cf.str_pool, g_cf.str_used);
        }
        cf_link_set_data_end(g_cf.data_base + ((tu_end + 15u) & ~15u));
    }

    int unresolved = cf_link_finalize();
    if (unresolved > 0) {
        fprintf(stderr, "cfabric: %d undefined symbol%s across %d translation unit%s\n",
                unresolved, unresolved == 1 ? "" : "s",
                n_inputs, n_inputs == 1 ? "" : "s");
        return 1;
    }

    cf_fabric_exec_enable();
    cf_fabric_flush_icache(g_cf.jit_buf, g_cf.jit_len);

    if (getenv("CF_LINK_DUMP")) {
        FILE *df = fopen(getenv("CF_LINK_DUMP"), "wb");
        if (df) { fwrite(g_cf.jit_buf, 1, g_cf.jit_len, df); fclose(df); }
    }
    if (getenv("CF_LINK_TRACE")) {
        fprintf(stderr, "jit_buf=%p data_arena=%p len=%u data=%u\n",
                (void *)g_cf.jit_buf, (void *)g_cf.data_arena,
                g_cf.jit_len, cf_link_data_end());
    }

    int64_t t1 = cf_now_ns();
    if (g_cf.cli_flags & CLI_DUMP_STATS) {
        fprintf(stderr, "[CFabric link] %d TUs | code=%u B | data=%u B | relocs=%u | compile=%.1f us\n",
                n_inputs, g_cf.jit_len, cf_link_data_end(), cf_link_reloc_count(),
                (double)(t1 - t0) / 1000.0);
    }
    if (g_cf.cli_flags & CLI_EMIT_ONLY) return 0;

    if (main_off < 0) {
        fprintf(stderr, "cfabric: linked program has no main()\n");
        return 1;
    }

    cf_link_run_inits();

    int p_argc = 1 + (argc - prog_start);
    char *p_argv[64];
    int pi = 0;
    p_argv[pi++] = (char *)inputs[0];
    for (int i = prog_start; i < argc && pi < 63; i++) p_argv[pi++] = argv[i];
    p_argv[pi] = NULL;

    int (*entry)(int, char **) = (int (*)(int, char **))(void *)(g_cf.jit_buf + main_off);
    return entry(p_argc, p_argv);
}

int main(int argc, char **argv) {
    g_cf.lib_mode    = 0;
    g_cf.cli_flags   = 0;
    g_cf.target_arch = HOST_ARCH;
    g_cf.inc_dir_count = 0;
    g_cf.cli_def_count = 0;
    g_cf.base_dir[0]   = '\0';

    const char *input_arg = NULL;
    const char *out_path  = NULL;
    int prog_arg_start    = argc;
    char *link_inputs[256];
    int   link_count = 0;
    bool  link_mode = false;

    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (link_mode && strcmp(a, "--") == 0) { prog_arg_start = i + 1; break; }
        if (link_mode && a[0] != '-') {
            if (link_count < 256) link_inputs[link_count++] = argv[i];
            continue;
        }
        if (input_arg != NULL) {
            prog_arg_start = i;
            break;
        }
        if (strcmp(a, "--link") == 0) { link_mode = true; continue; }
        if (strcmp(a, "--netlist") == 0)    { g_cf.cli_flags |= CLI_DUMP_NETLIST; continue; }
        if (strcmp(a, "--disasm") == 0)     { g_cf.cli_flags |= CLI_DUMP_DISASM;  continue; }
        if (strcmp(a, "--stats") == 0)      { g_cf.cli_flags |= CLI_DUMP_STATS;   continue; }
        if (strcmp(a, "--emit-only") == 0)  { g_cf.cli_flags |= CLI_EMIT_ONLY;    continue; }
        if (strcmp(a, "--verilog") == 0)    { g_cf.cli_flags |= CLI_VERILOG;      continue; }
        if (strcmp(a, "--bare-metal") == 0) { g_cf.cli_flags |= CLI_BARE_METAL;   continue; }
        if (strcmp(a, "--arch=arm64") == 0 || strcmp(a, "--arch=aarch64") == 0) {
            g_cf.target_arch = ARCH_ARM64; continue;
        }
        if (strcmp(a, "--arch=x64") == 0 || strcmp(a, "--arch=x86_64") == 0 || strcmp(a, "--arch=x86-64") == 0) {
            g_cf.target_arch = ARCH_X64; continue;
        }
        if (strcmp(a, "--arch=rv64") == 0 || strcmp(a, "--arch=riscv64") == 0 || strcmp(a, "--arch=riscv") == 0) {
            g_cf.target_arch = ARCH_RV64; continue;
        }
        if (strcmp(a, "--arch=wasm") == 0 || strcmp(a, "--wasm") == 0) {
            g_cf.target_arch = ARCH_WASM; continue;
        }
        if (strcmp(a, "--wasm-names") == 0) {
            g_cf.target_arch = ARCH_WASM;
            g_cf.cli_flags |= CLI_WASM_NAMES;
            continue;
        }
        if (strcmp(a, "--parallel") == 0) {
            g_cf.par_threads = cf_hw_threads(); continue;
        }
        if (strncmp(a, "--parallel=", 11) == 0) {
            int n = atoi(a + 11);
            g_cf.par_threads = (n > 0) ? n : 0;
            continue;
        }
        if (strncmp(a, "--par-unroll=", 13) == 0) {
            int n = atoi(a + 13);
            g_cf.par_threads = (n > 0) ? n : 0;
            g_cf.par_unroll  = 1;
            continue;
        }
        if (strcmp(a, "--zbb") == 0 || strcmp(a, "--arch=rv64_zbb") == 0 ||
            strcmp(a, "--arch=rv64-zbb") == 0) {
            g_cf.target_arch = ARCH_RV64;
            g_cf.cli_flags |= CLI_ZBB;
            continue;
        }
        if (strcmp(a, "-o") == 0 && i + 1 < argc) { out_path = argv[++i]; continue; }
        if (strcmp(a, "-e") == 0 && i + 1 < argc) {
            g_cf.cli_flags |= CLI_INLINE_CODE;
            input_arg = argv[++i];
            continue;
        }
        if (strncmp(a, "-I", 2) == 0) {
            const char *dir = (a[2] != '\0') ? (a + 2) : ((i + 1 < argc) ? argv[++i] : NULL);
            if (dir && g_cf.inc_dir_count < MAX_INC_DIRS) {
                strncpy(g_cf.inc_dirs[g_cf.inc_dir_count++], dir, 255);
            }
            continue;
        }
        if (strncmp(a, "-D", 2) == 0) {
            const char *def = (a[2] != '\0') ? (a + 2) : ((i + 1 < argc) ? argv[++i] : NULL);
            if (def && g_cf.cli_def_count < 64) {
                const char *eq = strchr(def, '=');
                uint32_t idx = g_cf.cli_def_count++;
                if (eq) {
                    size_t nl = (size_t)(eq - def);
                    if (nl >= 64) nl = 63;
                    memcpy(g_cf.cli_defs_name[idx], def, nl);
                    g_cf.cli_defs_name[idx][nl] = '\0';
                    strncpy(g_cf.cli_defs_val[idx], eq + 1, 127);
                } else {
                    strncpy(g_cf.cli_defs_name[idx], def, 63);
                    strcpy(g_cf.cli_defs_val[idx], "1");
                }
            }
            continue;
        }
        if (strcmp(a, "-h") == 0 || strcmp(a, "--help") == 0) {
            print_usage();
            return 0;
        }
        input_arg = a;
    }

    if (link_mode && link_count > 0) {
        if (cf_fabric_init() != 0) {
            fprintf(stderr, "cfabric: failed to initialize JIT fabric\n");
            return 1;
        }
        return run_link(link_inputs, link_count, argc, argv,
                        prog_arg_start < argc ? prog_arg_start : argc);
    }
    if (!input_arg) {
        print_usage();
        return 1;
    }

    if (cf_fabric_init() != 0) {
        fprintf(stderr, "cfabric: failed to initialize JIT fabric\n");
        return 1;
    }

    if (g_cf.cli_flags & CLI_INLINE_CODE) {
        strncpy(g_cf.src_buf, input_arg, SRC_BUF_SIZE - 1);
        g_cf.src_buf[SRC_BUF_SIZE - 1] = '\0';
    } else {
        if (load_source(input_arg) != 0) return 1;
    }

    cf_compile_pipeline(g_cf.src_buf);
    cf_set_par_threads(g_cf.par_threads);

    if (g_cf.cli_flags & CLI_DUMP_NETLIST) dump_netlist();
    if ((g_cf.cli_flags & CLI_DUMP_DISASM) && !(g_cf.cli_flags & CLI_VERILOG) &&
        g_cf.target_arch != ARCH_WASM) dump_disasm();

    /* Mode 1: Verilog-2001 HLS RTL emission */
    if (g_cf.cli_flags & CLI_VERILOG) {
        int out_fd = STDOUT_FILENO;
        if (out_path) {
            out_fd = open(out_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
            if (out_fd < 0) cf_die(0, "cannot create Verilog file '%s'", out_path);
        }
        cf_verilog_emit(out_fd);
        if (out_path) close(out_fd);
        if (g_cf.cli_flags & CLI_DUMP_STATS) {
            fprintf(stderr, "[CFabric Verilog] compile=%.1f us | nodes=%u live=%u mux=%u dsp=%u\n",
                    (double)g_cf.compile_ns / 1000.0, g_cf.node_count, g_cf.stat_nodes_live,
                    g_cf.stat_mux_gates, g_cf.stat_dsp_fusions);
        }
        return 0;
    }

    /* Mode 2: WebAssembly module emission */
    if (g_cf.target_arch == ARCH_WASM) {
        if (!out_path) cf_die(0, "--wasm requires -o <output.wasm>");
        FILE *fp = fopen(out_path, "wb");
        if (!fp) cf_die(0, "cannot create '%s'", out_path);
        if (g_cf.jit_len && fwrite(g_cf.jit_buf, 1, g_cf.jit_len, fp) != g_cf.jit_len)
            cf_die(0, "short write to '%s'", out_path);
        fclose(fp);
        if (g_cf.cli_flags & CLI_DUMP_STATS) {
            fprintf(stderr, "[CFabric WASM] compile=%.1f us | module=%u B | out=%s\n",
                    (double)g_cf.compile_ns / 1000.0, g_cf.jit_len, out_path);
        }
        return 0;
    }

    /* Mode 2: Bare-Metal Kernel Emission (ARM64 EL1, x86-64 Long Mode, or RISC-V 64 M-Mode) */
    if (g_cf.cli_flags & CLI_BARE_METAL) {
        if (!out_path) cf_die(0, "--bare-metal requires -o <output_path>");
        if (g_cf.target_arch == ARCH_ARM64) {
            FILE *fp = fopen(out_path, "wb");
            if (!fp) cf_die(0, "cannot create '%s'", out_path);
            fwrite(g_cf.jit_buf, 1, g_cf.jit_len, fp);
            fclose(fp);
        } else if (g_cf.target_arch == ARCH_RV64) {
            if (g_cf.main_core_id < 0) cf_die(0, "--bare-metal requires main() or kmain()");
            uint32_t init_off = (g_cf.init_core_id >= 0) ? g_cf.cores[g_cf.init_core_id].jit_offset : 0u;
            cf_bm_rv64_write_elf(out_path, g_cf.jit_buf, g_cf.jit_len,
                                 g_cf.cores[g_cf.main_core_id].jit_offset,
                                 init_off, g_cf.init_core_id >= 0,
                                 (const uint8_t *)g_cf.str_pool, g_cf.str_used, g_cf.data_used);
        } else {
            if (g_cf.main_core_id < 0) cf_die(0, "--bare-metal requires main() or kmain()");
            cf_bm_x64_write_elf(out_path, g_cf.jit_buf, g_cf.jit_len,
                                g_cf.cores[g_cf.main_core_id].jit_offset,
                                (const uint8_t *)g_cf.str_pool, g_cf.str_used);
        }
        if (g_cf.cli_flags & CLI_DUMP_STATS) {
            fprintf(stderr, "[CFabric Bare-Metal %s] compile=%.1f us | code=%u B | out=%s\n",
                    arch_label(g_cf.target_arch),
                    (double)g_cf.compile_ns / 1000.0, g_cf.jit_len, out_path);
        }
        return 0;
    }

    /* Mode 3: Direct JIT Execution (requires target_arch == HOST_ARCH) */
    if (g_cf.target_arch != HOST_ARCH) {
        if (g_cf.cli_flags & CLI_DUMP_STATS) {
            fprintf(stderr, "[CFabric Cross-%s] compile=%.1f us | code=%u B | live=%u mux=%u dsp=%u\n",
                    arch_label(g_cf.target_arch),
                    (double)g_cf.compile_ns / 1000.0, g_cf.jit_len,
                    g_cf.stat_nodes_live, g_cf.stat_mux_gates, g_cf.stat_dsp_fusions);
        }
        return 0;
    }

    if (g_cf.cli_flags & CLI_EMIT_ONLY) {
        /* Native emission succeeded (every extern resolved); stop before the
         * entry point so tools can check "does this compile?" without running. */
        if (g_cf.cli_flags & CLI_DUMP_STATS) {
            fprintf(stderr,
                    "[CFabric %s] compile=%.1f us | code=%u B | nodes=%u live=%u\n",
                    arch_label(g_cf.target_arch),
                    (double)g_cf.compile_ns / 1000.0, g_cf.jit_len,
                    g_cf.node_count, g_cf.stat_nodes_live);
        }
        return 0;
    }

    if (g_cf.main_core_id < 0) {
        cf_die(0, "no main() function found");
    }

    /* Build prog_argc / prog_argv for C main(int argc, char **argv) */
    int    p_argc = 1 + (argc - prog_arg_start);
    char  *p_argv_buf[64];
    p_argv_buf[0] = (char *)input_arg;
    int pi = 1;
    for (int i = prog_arg_start; i < argc && pi < 63; i++) {
        p_argv_buf[pi++] = argv[i];
    }
    p_argv_buf[pi] = NULL;

    int64_t t0 = cf_now_ns();
    if (g_cf.init_core_id >= 0) {
        void (*init_fn)(void) = (void (*)(void))(void *)(g_cf.jit_buf + g_cf.cores[g_cf.init_core_id].jit_offset);
        init_fn();
    }
    int (*entry)(int, char **) = (int (*)(int, char **))(void *)(g_cf.jit_buf + g_cf.cores[g_cf.main_core_id].jit_offset);
    int rc = entry(p_argc, p_argv_buf);
    int64_t t1 = cf_now_ns();
    g_cf.exec_ns = t1 - t0;

    if (g_cf.cli_flags & CLI_DUMP_STATS) {
        fprintf(stderr,
                "[CFabric %s] compile=%.1f us | exec=%.3f ms | code=%u B | "
                "nodes=%u live=%u dead=%u fold=%u dsp=%u mux=%u tail=%u\n",
                arch_label(g_cf.target_arch),
                (double)g_cf.compile_ns / 1000.0,
                (double)g_cf.exec_ns / 1000000.0,
                g_cf.jit_len, g_cf.node_count, g_cf.stat_nodes_live, g_cf.stat_dead_pruned,
                g_cf.stat_const_fold, g_cf.stat_dsp_fusions, g_cf.stat_mux_gates, g_cf.stat_tail_calls);
    }

    return rc;
}
