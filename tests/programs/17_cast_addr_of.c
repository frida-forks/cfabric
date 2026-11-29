/* 17. Address-of behind a cast, and the binary-& contrast.
 *
 * prescan_escaped_locals used to treat any ')' before '&' as an expression
 * end, so `(void *)&x` left x register-resident and `&x` died with "cannot
 * take address of non-lvalue". Cast parens must be recognized: the parens
 * enclose a *type*, not an expression. This kernel exercises both directions:
 * casts that need the address taken, and `(expr) & mask` that must stay
 * binary. Byte-for-byte comparable with clang (little-endian assumed for the
 * byte pun, same as every host this suite runs on). */
#include <stdio.h>
#include <stdint.h>

int main(void) {
    int   x = 258;        /* 0x102 */
    float f = 1.5f;
    char  buf[8];

    /* Cast parens: '&' is unary and x must land on the stack. */
    printf("p_x_nonnull=%d p_f_nonnull=%d p_buf_nonnull=%d\n",
           (void *)&x != (void *)0,
           (void *)&f != (void *)0,
           (void *)&buf != (void *)0);

    /* Pun through a cast (little-endian), from fully initialized storage. */
    unsigned halves[2] = { 0x3FC00000u, 0x40000000u };
    printf("lo_byte=%d mid=%.2f\n",
           *(const unsigned char *)&x,
           *(const volatile double *)&halves[0]);

    /* Expression parens: '&' is binary. */
    int a = 0xF0, b = 0x3C;
    printf("and=%d\n", (a + 0) & b);

    /* Cast chain then arithmetic on the pointer value. */
    uintptr_t d = (uintptr_t)(void *)&buf[3] - (uintptr_t)(void *)&buf[0];
    printf("delta=%d\n", (int)d);

    return 0;
}
