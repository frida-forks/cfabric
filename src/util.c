#include "util.h"

void cf_write_zeros(FILE *out, uint64_t count) {
    static const unsigned char zeros[256];
    while (count) {
        size_t chunk = count < sizeof(zeros) ? (size_t)count : sizeof(zeros);
        if (fwrite(zeros, 1, chunk, out) != chunk) return;
        count -= chunk;
    }
}
