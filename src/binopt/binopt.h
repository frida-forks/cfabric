#ifndef CF_BINOPT_H
#define CF_BINOPT_H

#include <stdint.h>
#include <stddef.h>

typedef struct {
    uint64_t total_insns;
    uint64_t self_mov_eliminated;
    uint64_t zero_arith_eliminated;
    uint64_t dead_write_eliminated;
    uint64_t strength_reduced;
} cf_binopt_stats_t;

/* Optimize an existing same-architecture binary (currently Mach-O ARM64).
 * Returns 0 on success, non-zero on error. */
int cf_binopt_file(const char *in_path, const char *out_path,
                   int verbose, cf_binopt_stats_t *out_stats);

/* Optimize an in-memory ARM64 instruction buffer (length-preserving).
 * code_bytes must be a multiple of 4. */
void cf_binopt_arm64_buf(uint32_t *insns, size_t count, cf_binopt_stats_t *stats);

#endif /* CF_BINOPT_H */
