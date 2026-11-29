#include <stdio.h>

/* The preprocessor keeps its macros in a hash index; #undef removes an entry by
 * moving the last one into its slot, so every survivor has to be re-indexed.
 * This table is wide enough that the moved entries land in other buckets, and
 * the lookups below run both through identifiers and through #if. */
#define M00 0
#define M01 1
#define M02 2
#define M03 3
#define M04 4
#define M05 5
#define M06 6
#define M07 7
#define M08 8
#define M09 9
#define M10 10
#define M11 11
#define M12 12
#define M13 13
#define M14 14
#define M15 15
#define M16 16
#define M17 17
#define M18 18
#define M19 19
#define M20 20
#define M21 21
#define M22 22
#define M23 23
#define M24 24
#define M25 25
#define M26 26
#define M27 27
#define M28 28
#define M29 29
#define M30 30
#define M31 31

#define ADD(a, b) ((a) + (b))

#undef M00
#undef M09
#undef M31
#undef M16
#undef NEVER_DEFINED

#define M09 909                 /* redefined after #undef */
#define M01 101                 /* redefined without #undef */
#define ADD(a, b) ((a) * 10 + (b))

int main(void) {
    long sum = M01 + M02 + M03 + M04 + M05 + M06 + M07 + M08 + M09 + M10
             + M11 + M12 + M13 + M14 + M15 + M17 + M18 + M19 + M20 + M21
             + M22 + M23 + M24 + M25 + M26 + M27 + M28 + M29 + M30;
    printf("sum=%ld add=%d\n", sum, ADD(3, 4));

#if M30 == 30
    printf("M30 ok\n");
#endif
#if M02 + M29 == 31
    printf("M02+M29 ok\n");
#endif

#ifdef M31
    printf("M31 still defined\n");
#endif
#ifdef M00
    printf("M00 still defined\n");
#endif
#ifdef M16
    printf("M16 still defined\n");
#endif
#ifdef M28
    printf("M28=%d\n", M28);
#endif
    return 0;
}
