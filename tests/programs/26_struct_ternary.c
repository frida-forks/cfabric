#include <stdio.h>

/* A ternary whose arms are struct values.
 *
 * The branchless path used to emit OP_MUX for this, which is one wire -- but a
 * struct value is an address -- so coerce_wire() was handed a struct CType and
 * looked up a struct id that does not exist: the compiler itself segfaulted.
 * Struct ternaries now take the branching path and copy the taken arm into one
 * temp object.  Every result below is printed, so a wrong copy size or a wrong
 * temp offset changes the output rather than only a crash.
 *
 * Sizes matter: 8 bytes travels in registers, 20 bytes does not fit the
 * 16-byte small-struct ABI case, and the field past byte 16 of the 20-byte
 * struct is the one a partial copy would lose. */

typedef struct { int a, b; } S8;
typedef struct { unsigned char f1, f2, f3, f4, f5; unsigned int f6, f7; } S20;

static int use8(S8 s) { return s.a * 10 + s.b; }
static int use20(S20 s) {
    /* Deliberately asymmetric: m and n must not compare equal. */
    return s.f1 + s.f2 * 2 + s.f3 * 3 + s.f4 * 4 + s.f5 * 5 +
           (int)s.f6 * 60 + (int)s.f7 * 700;
}

static S8 pick8(int c, S8 x, S8 y) { return c ? x : y; }

int main(void) {
    S8 p = { 1, 2 }, q = { 3, 4 };
    S20 m, n;
    m.f1 = 1; m.f2 = 2; m.f3 = 3; m.f4 = 4; m.f5 = 5; m.f6 = 6; m.f7 = 7;
    n.f1 = 9; n.f2 = 8; n.f3 = 7; n.f4 = 6; n.f5 = 5; n.f6 = 4; n.f7 = 3;

    /* assigned, both directions */
    S8 r8 = 1 ? p : q;
    S8 s8 = 0 ? p : q;
    /* as a call argument */
    int a = use8(1 ? p : q);
    int b = use8(0 ? p : q);
    /* chained */
    S8 t8 = 0 ? p : (1 ? q : p);
    /* through a helper that takes and returns the struct */
    S8 h8 = pick8(1, q, p);

    /* 20-byte structs, including a field past byte 16 */
    S20 r20 = 1 ? m : n;
    S20 s20 = 0 ? m : n;
    int c = use20(1 ? m : n);
    int d = use20(0 ? m : n);

    printf("r8=%d s8=%d a=%d b=%d t8=%d h8=%d\n",
           use8(r8), use8(s8), a, b, use8(t8), use8(h8));
    printf("r20=%d s20=%d c=%d d=%d\n", use20(r20), use20(s20), c, d);
    return 0;
}
