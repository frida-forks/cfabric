/* ============================================================================
 * CFabric — Separate compilation as a library call
 *
 * `cfabric --link a.c b.c ...` has always existed in the CLI; this is the same
 * machinery exposed to embedders (src/api.c) so a native host can compile a
 * multi-TU program and call into it.  Each TU is compiled independently, its
 * code and data are appended to the JIT slab / arena, non-static symbols are
 * published, and the recorded reference fixups are patched once every TU has
 * been seen.
 * ============================================================================ */
#include "cfabric_ir.h"

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int      s_main_off  = -1;
static uint32_t s_link_code;
static uint32_t s_link_data;
static uint32_t s_link_relocs;

/* Read one TU.  The including file's directory becomes base_dir, which is
 * searched before the caller's include dirs for #include "...". */
static int link_read_tu(const char *path) {
    const char *slash = strrchr(path, '/');
    g_cf.base_dir[0] = '\0';
    if (slash) {
        size_t dl = (size_t)(slash - path);
        if (dl >= sizeof(g_cf.base_dir)) dl = sizeof(g_cf.base_dir) - 1;
        memcpy(g_cf.base_dir, path, dl);
        g_cf.base_dir[dl] = '\0';
    }
    int fd = open(path, O_RDONLY);
    if (fd < 0) {
        snprintf(g_cf.last_err, sizeof(g_cf.last_err),
                 "cfabric: cannot open '%s'", path);
        return -1;
    }
    ssize_t n = read(fd, g_cf.src_buf, SRC_BUF_SIZE - 1);
    if (n < 0) n = 0;
    int too_big = 0;
    if (n >= SRC_BUF_SIZE - 1) {
        char extra;
        too_big = (read(fd, &extra, 1) == 1);
    }
    close(fd);
    if (too_big) {
        snprintf(g_cf.last_err, sizeof(g_cf.last_err),
                 "cfabric: '%s' exceeds the %d-byte source limit",
                 path, SRC_BUF_SIZE);
        return -1;
    }
    g_cf.src_buf[n] = '\0';
    return 0;
}

static void link_add_define(const char *def) {
    if (g_cf.cli_def_count >= 64 || !def) return;
    uint32_t idx = g_cf.cli_def_count++;
    const char *eq = strchr(def, '=');
    if (eq) {
        size_t nl = (size_t)(eq - def);
        if (nl >= sizeof(g_cf.cli_defs_name[idx])) nl = sizeof(g_cf.cli_defs_name[idx]) - 1;
        memcpy(g_cf.cli_defs_name[idx], def, nl);
        g_cf.cli_defs_name[idx][nl] = '\0';
        strncpy(g_cf.cli_defs_val[idx], eq + 1, sizeof(g_cf.cli_defs_val[idx]) - 1);
        g_cf.cli_defs_val[idx][sizeof(g_cf.cli_defs_val[idx]) - 1] = '\0';
    } else {
        strncpy(g_cf.cli_defs_name[idx], def, sizeof(g_cf.cli_defs_name[idx]) - 1);
        g_cf.cli_defs_name[idx][sizeof(g_cf.cli_defs_name[idx]) - 1] = '\0';
        strcpy(g_cf.cli_defs_val[idx], "1");
    }
}

/* Compile and link `n` translation units.  `inc_dirs` are searched for
 * #include "..." after the including file's own directory; `defs` are
 * preprocessor defines ("NAME" or "NAME=VALUE").  Returns 0 on success, -1 on
 * error (cf_last_error() has the diagnostic).  `emit_only` stops after linking
 * -- useful to validate a program without running its initializer cores. */
int cf_link_files(const char *const *paths, int n,
                  const char *const *inc_dirs, int n_inc,
                  const char *const *defs, int n_defs,
                  int emit_only) {
    g_cf.last_err[0] = '\0';
    g_cf.lib_mode  = 1;
    /* The pipeline must not inherit CLI modes (--bare-metal/--verilog); the
     * caller's flags are restored on the way out so `--stats` etc. still work. */
    uint32_t saved_cli_flags = g_cf.cli_flags;
    g_cf.cli_flags = 0;
    g_cf.target_arch = HOST_ARCH;

    if (HOST_ARCH != ARCH_ARM64) {
        snprintf(g_cf.last_err, sizeof(g_cf.last_err),
                 "cfabric: linking is implemented for ARM64 hosts only");
        g_cf.cli_flags = saved_cli_flags;
        return -1;
    }
    if (cf_fabric_init() != 0) {
        snprintf(g_cf.last_err, sizeof(g_cf.last_err),
                 "cfabric: failed to initialize JIT fabric");
        g_cf.cli_flags = saved_cli_flags;
        return -1;
    }
    if (setjmp(g_cf.err_jmpbuf) != 0) {
        cf_link_end();   /* cf_die unwinds here from anywhere below */
        g_cf.cli_flags = saved_cli_flags;
        return -1;
    }

    g_cf.inc_dir_count = 0;
    for (int i = 0; i < n_inc; i++) {
        if (g_cf.inc_dir_count >= MAX_INC_DIRS || !inc_dirs[i]) break;
        /* The CLI passes CFabric's own g_cf.inc_dirs back in here, so the
         * source may be the destination: strncpy with identical pointers is
         * overlapping-copy UB (AddressSanitizer aborts on it).  Same pointer
         * means the slot already holds the string. */
        if (inc_dirs[i] != g_cf.inc_dirs[g_cf.inc_dir_count]) {
            strncpy(g_cf.inc_dirs[g_cf.inc_dir_count], inc_dirs[i],
                    sizeof(g_cf.inc_dirs[0]) - 1);
            g_cf.inc_dirs[g_cf.inc_dir_count][sizeof(g_cf.inc_dirs[0]) - 1] = '\0';
        }
        g_cf.inc_dir_count++;
    }
    g_cf.cli_def_count = 0;
    for (int i = 0; i < n_defs; i++) link_add_define(defs[i]);

    cf_link_begin();
    g_cf.jit_len  = 0;
    s_main_off    = -1;
    s_link_code   = 0;
    s_link_data   = 0;
    s_link_relocs = 0;

    int trace_tu = getenv("CF_LINK_TRACE") != NULL;

    for (int i = 0; i < n; i++) {
        int64_t tu_t0 = trace_tu ? cf_now_ns() : 0;
        if (link_read_tu(paths[i]) != 0) {
            cf_link_end();
            g_cf.cli_flags = saved_cli_flags;
            return -1;
        }

        g_cf.jit_base_off = g_cf.jit_len;
        g_cf.data_base    = cf_link_data_end();

        cf_compile_pipeline(g_cf.src_buf);

        /* Optional per-TU netlist dump for tools/netlist_graph.py.  Append, so
         * one file accumulates every TU behind a banner that names it; the
         * caller is responsible for starting from an empty file. */
        {
            const char *nl = getenv("CF_LINK_NETLIST");
            if (nl && nl[0]) {
                FILE *nf = fopen(nl, "a");
                if (nf) {
                    cf_netlist_dump(nf, paths[i]);
                    fclose(nf);
                }
            }
        }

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
        if (g_cf.main_core_id >= 0) s_main_off = (int)g_cf.cores[g_cf.main_core_id].jit_offset;
        if (g_cf.init_core_id >= 0) cf_link_note_init(g_cf.cores[g_cf.init_core_id].jit_offset);

        /* Strings go into the arena after this TU's globals: the compiler's
         * str_pool is reset for the next TU, so they cannot stay there. */
        uint32_t str_off = (g_cf.data_used + 15u) & ~15u;
        uint32_t tu_end  = str_off + g_cf.str_used;
        if ((uint64_t)g_cf.data_base + tu_end >= DATA_ARENA_SIZE) {
            snprintf(g_cf.last_err, sizeof(g_cf.last_err),
                     "cfabric: link: data arena overflow (%d TUs, %u bytes)",
                     n, (unsigned)(g_cf.data_base + tu_end));
            cf_link_end();
            g_cf.cli_flags = saved_cli_flags;
            return -1;
        }
        if (g_cf.str_used > 0) {
            memcpy(g_cf.data_arena + g_cf.data_base + str_off, g_cf.str_pool, g_cf.str_used);
        }
        cf_link_set_data_end(g_cf.data_base + ((tu_end + 15u) & ~15u));

        if (trace_tu) {
            fprintf(stderr, "[tu] %8.3f ms %8u B  %s\n",
                    (double)(cf_now_ns() - tu_t0) / 1e6,
                    (unsigned)(g_cf.jit_len - g_cf.jit_base_off), paths[i]);
        }
    }

    if (cf_link_finalize() > 0) {
        snprintf(g_cf.last_err, sizeof(g_cf.last_err),
                 "cfabric: link: unresolved symbols (see stderr)");
        cf_link_end();
        g_cf.cli_flags = saved_cli_flags;
        return -1;
    }

    cf_fabric_exec_enable();
    cf_fabric_flush_icache(g_cf.jit_buf, g_cf.jit_len);

    s_link_code   = g_cf.jit_len;
    s_link_data   = cf_link_data_end();
    s_link_relocs = cf_link_reloc_count();

    if (!emit_only) cf_link_run_inits();
    cf_link_end();
    g_cf.cli_flags = saved_cli_flags;
    return 0;
}

/* Address of the linked program's main(), or NULL if no TU defined one. */
void *cf_link_entry(void) {
    if (s_main_off < 0 || !g_cf.jit_buf) return NULL;
    return (void *)(g_cf.jit_buf + s_main_off);
}

/* Any linked symbol (function or object) by name. */
void *cf_link_get_fn(const char *name) {
    return cf_link_lookup(name);
}

void cf_link_run_initializers(void) { cf_link_run_inits(); }

uint32_t cf_link_code_size(void)          { return s_link_code; }
uint32_t cf_link_data_size(void)          { return s_link_data; }
uint32_t cf_link_relocation_count(void)   { return s_link_relocs; }
