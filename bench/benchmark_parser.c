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

    const char *source = cf_load_source(argv[2]);
    if (!source) {
        fprintf(stderr, "%s\n", g_cf.last_err);
        return 1;
    }
    g_cf.target_arch = HOST_ARCH;
    if (cf_fabric_init() != 0) return 1;

    cf_lex_and_preprocess(source);
    cf_synth_program();

    int64_t lex = 0, synth = 0;
    for (long i = 0; i < reps; i++) {
        int64_t start = cf_now_ns();
        cf_lex_and_preprocess(source);
        int64_t split = cf_now_ns();
        cf_synth_program();
        lex += split - start;
        synth += cf_now_ns() - split;
    }
    printf("%s: %.3f us lex, %.3f us synth, %.3f us total (%u tokens, %u nodes)\n",
           argv[2], (double)lex / reps / 1000, (double)synth / reps / 1000,
           (double)(lex + synth) / reps / 1000, g_cf.tok_count, g_cf.node_count);
    return 0;
}
