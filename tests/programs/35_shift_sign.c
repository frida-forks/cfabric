#include <stdio.h>
#include <stdint.h>
/* Signedness of >> follows the LEFT operand only; the count never
 * participates in the result type.  cfabric used to fold both sides through
 * usual_arith_type, turning `int64 >> uint64` into an unsigned (logical)
 * shift - zero-filling a negative value (found by the shiftdiv fuzzer).
 * The four sign combinations below pin the rule. */
static uint64_t s64_u64(void) { int64_t t = -123456789; uint64_t k = 1; return (uint64_t)(t >> k); }
static uint64_t u64_s64(void) { uint64_t t = 18446744073709551615u; int64_t k = 1; return (uint64_t)(t >> k); }
static uint64_t s32_s32(void) { int32_t t = -123456789; int32_t k = 1; return (uint64_t)(t >> k); }
static uint64_t u32_u32(void) { uint32_t t = 4000000000u; uint32_t k = 1; return (uint64_t)(t >> k); }
static volatile uint64_t VU;
static volatile int64_t VS;
static uint64_t rt(void) {
    uint64_t u = VU | 1u;
    int64_t t = VS;
    return (uint64_t)((t >> ((u >> 5) & 31u)) + (t >> ((((u >> 5) & 31u)) + 1u)));
}
int main(void) {
    VU = 4220855858436480213u; VS = -123456789;
    printf("%llu %llu %llu %llu %llu\n",
        (unsigned long long)s64_u64(), (unsigned long long)u64_s64(),
        (unsigned long long)s32_s32(), (unsigned long long)u32_u32(),
        (unsigned long long)rt());
    return 0;
}
