/* Build once per checkout against that checkout's src/ and libcfabric. */
#include "cfabric_ir.h"

#include <stdlib.h>

int main(int argc, char **argv) {
    char *end;
    long reps = argc == 3 ? strtol(argv[1], &end, 10) : 0;
    if (reps <= 0 || *end) {
        fprintf(stderr, "usage: %s <iterations> <source.c>\n", argv[0]);
        return 2;
    }

    const char *path = argv[2];
    FILE *f = fopen(path, "rb");
    if (!f) {
        perror(path);
        return 1;
    }
    size_t len = fread(g_cf.src_buf, 1, sizeof(g_cf.src_buf), f);
    bool read_ok = !ferror(f) && len < sizeof(g_cf.src_buf);
    fclose(f);
    if (!read_ok) {
        fprintf(stderr, "cannot read source or source exceeds buffer: %s\n", path);
        return 1;
    }
    g_cf.src_buf[len] = '\0';

    const char *slash = strrchr(path, '/');
    if (slash) {
        size_t dir_len = (size_t)(slash - path);
        if (dir_len >= sizeof(g_cf.base_dir)) {
            fprintf(stderr, "source directory exceeds include path buffer: %s\n", path);
            return 1;
        }
        memcpy(g_cf.base_dir, path, dir_len);
        g_cf.base_dir[dir_len] = '\0';
    }
    g_cf.target_arch = HOST_ARCH;
    if (cf_fabric_init() != 0) return 1;

    cf_lex_and_preprocess(g_cf.src_buf);
    cf_synth_program();

    int64_t lex = 0, synth = 0;
    for (long i = 0; i < reps; i++) {
        int64_t start = cf_now_ns();
        cf_lex_and_preprocess(g_cf.src_buf);
        int64_t split = cf_now_ns();
        cf_synth_program();
        lex += split - start;
        synth += cf_now_ns() - split;
    }
    printf("%s: %.3f us lex, %.3f us synth, %.3f us total (%u tokens, %u nodes)\n",
           path, (double)lex / reps / 1000, (double)synth / reps / 1000,
           (double)(lex + synth) / reps / 1000, g_cf.tok_count, g_cf.node_count);
    return 0;
}
