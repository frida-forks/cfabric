#include <stdio.h>
#include <stdint.h>
/* Indirect control: function-pointer table calls, pointer-to-pointer call,
 * and computed goto (`goto *p` lowering to LABEL_ADDR/JMP_IND).  Before the
 * shiftdiv fuzzer's sign fix work, CALL_IND had a single exercising test
 * program and computed goto had none; these pins all three nodes against
 * clang on both hosted targets. */
static uint64_t ip_add(uint64_t x, uint64_t y) { return x + y; }
static uint64_t ip_mul(uint64_t x, uint64_t y) { return x * y + 1u; }
static uint64_t ip_xor(uint64_t x, uint64_t y) { return x ^ (y * 0x9E3779B9u); }
static uint64_t ip_rot(uint64_t x, uint64_t y) { return (x << (y & 63u)) | (x >> ((64u - (y & 63u)) & 63u)); }
static volatile uint64_t VI;
static uint64_t k(uint64_t seed, unsigned mix) {
    static uint64_t (*f[4])(uint64_t, uint64_t) = { ip_add, ip_mul, ip_xor, ip_rot };
    uint64_t h = seed;
    for (unsigned i = 0; i < mix; i++) {
        unsigned which = (unsigned)((h >> (i & 31u)) & 3u);
        h = f[which](h, (uint64_t)i * 0x9E3779B97F4A7C15u + seed);
    }
    uint64_t (**pp)(uint64_t, uint64_t) = f + (h & 3u);
    h ^= (*pp)(h ^ seed, h);
    {
        void *st[] = { &&s0, &&s1, &&s2, &&s3 };
        goto *st[h & 3u];
    s0: h += 0x1111111111111111u; goto gdone;
    s1: h ^= 0x2222222222222222u; goto gdone;
    s2: h *= 0x100000001B3u; goto gdone;
    s3: h = ~h; goto gdone;
    gdone: ;
    }
    return h;
}
int main(void) {
    VI = 0x243F6A8885A308D3u;
    printf("%llu %llu\n", (unsigned long long)k(VI, 7), (unsigned long long)k(VI ^ 0xFFu, 11));
    return 0;
}
