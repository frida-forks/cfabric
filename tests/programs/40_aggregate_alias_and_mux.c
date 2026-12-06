/* By-value aggregate parameters and boolean branch sinking.
 *
 * A read-only struct parameter may be read straight from the caller's object,
 * but that aliasing must stay invisible: a write to the caller's object through
 * another alias (a global, here) may not change what the parameter observes,
 * and a parameter the body writes must keep its private copy.  The predicates
 * below also feed `if`, so the boolean MUX tree a return value leaves behind
 * has to branch to exactly the same places. */
#include <stdio.h>

typedef struct { int a, b, c, d; } Quad;
typedef struct { int v[4]; } WithArr;
typedef union { int i; unsigned u; } Word;

static Quad g_q = {1, 2, 3, 4};

static int read_only(Quad q) { return q.a + q.b * 10 + q.c * 100 + q.d * 1000; }

static void mutate_global(void) { g_q.a = 99; g_q.d = -7; }

/* Must observe the *copy*, not the global that mutate_global() wrote. */
static int observes_alias(Quad q) { mutate_global(); return q.a * 1000 + q.d; }

/* The parameter is written: by-value semantics require a private object. */
static int writes_param(Quad q) { q.a = 42; q.d = q.a + q.b; return q.a + q.b + q.d; }

static void fill(int *p) { p[0] = 7; p[1] = 9; }

/* An array member decays to a pointer into the parameter; that address escapes. */
static int array_member_escapes(WithArr w) { fill(w.v); return w.v[0] * 10 + w.v[1]; }

static int classify(int x, int y) {
    if (x > 0 && y > 0 && x < y) return 1;
    if (x > 0 || y > 0) return 2;
    return 3;
}

static int word_value(Word w) { return w.i == 0 ? 5 : (int)(w.u & 0xff); }

int main(void) {
    Quad q = {5, 6, 7, 8};
    printf("%d %d %d %d\n", read_only(q), observes_alias(q), writes_param(q), read_only(g_q));

    WithArr w;
    for (int i = 0; i < 4; i++) w.v[i] = i + 1;
    printf("%d %d\n", array_member_escapes(w), w.v[0]);

    printf("%d %d %d %d %d\n", classify(2, 5), classify(5, 2), classify(-1, -1),
           classify(0, 3), classify(3, 3));

    Word zero = {0}, nonzero = {-2};
    printf("%d %d\n", word_value(zero), word_value(nonzero));
    return 0;
}
