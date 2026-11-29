/*
 * Unsized local arrays with initializers: `int a[] = { ... }` and
 * `char s[] = "..."`.  The frame must be sized from the initializer; sizing it
 * as zero used to make the initializer write past the frame into the caller's
 * saved registers (Doom's S_Start does this with `int spmus[] = { ... }`).
 */
#include <stdio.h>

static int sum(const int *v, int n) {
    int s = 0;
    for (int i = 0; i < n; i++) s += v[i];
    return s;
}

static int nested(void) {
    /* struct array with an unsized declarator and nested braces */
    struct pair { int a, b; };
    struct pair ps[] = { { 1, 2 }, { 3, 4 }, { 5, 6 } };
    int s = 0;
    for (unsigned i = 0; i < sizeof(ps) / sizeof(ps[0]); i++) s += ps[i].a * ps[i].b;
    return s;
}

static int chars(void) {
    char msg[] = "hello";
    int n = 0;
    while (msg[n]) n++;
    return n + (int)sizeof(msg);
}

int main(void) {
    int tab[] = { 22, 20, 21, 5, 16, 13, 15 };
    double d[] = { 1.5, 2.5, 3.0 };
    int n = (int)(sizeof(tab) / sizeof(tab[0]));

    printf("%d %d %d\n", sum(tab, n), (int)(d[0] + d[2]), nested());
    printf("%d %d\n", chars(), tab[n - 1]);

    /* the array must survive a call that clobbers the caller-saved registers */
    for (int i = 0; i < 3; i++) printf("%d", sum(tab + i, 2));
    printf("\n");
    return 0;
}
