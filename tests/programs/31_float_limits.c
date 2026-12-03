/*
 * <float.h> on the IEEE binary32/binary64 model.  CFabric's virtual header
 * supplies the standard C99 limits; the differential runner compares every
 * value with clang.  Floating values are dumped as bit patterns so the Wasm
 * host's printf does not have to match the host libc's FP formatting.
 */
#include <stdio.h>
#include <string.h>
#include <float.h>

static void show_f32(const char *name, float value) {
    unsigned int bits;
    memcpy(&bits, &value, sizeof bits);
    printf("%s:%x\n", name, bits);
}

static void show_f64(const char *name, double value) {
    unsigned long long bits;
    memcpy(&bits, &value, sizeof bits);
    printf("%s:%llx\n", name, bits);
}

int main(void) {
    printf("radix:%d\n", FLT_RADIX);
    printf("mant:%d %d\n", FLT_MANT_DIG, DBL_MANT_DIG);
    printf("dig:%d %d\n", FLT_DIG, DBL_DIG);
    printf("minexp:%d %d\n", FLT_MIN_EXP, DBL_MIN_EXP);
    printf("maxexp:%d %d\n", FLT_MAX_EXP, DBL_MAX_EXP);
    printf("min10:%d %d\n", FLT_MIN_10_EXP, DBL_MIN_10_EXP);
    printf("max10:%d %d\n", FLT_MAX_10_EXP, DBL_MAX_10_EXP);
    printf("round:%d eval:%d\n", FLT_ROUNDS, FLT_EVAL_METHOD);
    show_f32("fmax", FLT_MAX);
    show_f32("fmin", FLT_MIN);
    show_f32("feps", FLT_EPSILON);
    show_f64("dmax", DBL_MAX);
    show_f64("dmin", DBL_MIN);
    show_f64("deps", DBL_EPSILON);
    return 0;
}
