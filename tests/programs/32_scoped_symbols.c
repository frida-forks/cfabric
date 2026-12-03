/*
 * Block scoping for tags, typedefs and enum constants: an inner declaration
 * shadows the visible outer one and the outer binding is restored at block
 * exit.  A struct tag reference before a later inner definition still uses
 * the outer tag.
 */
#include <stdio.h>

struct S { int a; };
typedef int T;
enum { V = 1 };

int main(void) {
    struct S outer;
    outer.a = 1;
    T x = 2;
    printf("%d %d %d\n", outer.a, x, V);

    {
        struct S { double d; struct S *next; };
        typedef double T;
        enum { V = 2 };

        struct S inner;
        inner.d = 2.5;
        inner.next = 0;
        T y = 3.5;
        printf("%.1f %.1f %d\n", inner.d, (double)y, V);

        {
            struct S { long long q; };
            typedef unsigned char T;
            enum { V = 3 };

            struct S deep;
            deep.q = 7;
            T z = 8;
            printf("%lld %u %d\n", deep.q, z, V);
        }
        printf("%.1f %d\n", (double)y, V);
    }

    {
        struct F;
        struct F *before = 0;
        struct F { int v; };
        struct F after;
        (void)before;
        after.v = 6;
        printf("%d\n", after.v);
    }

    {
        /* A tag defined in a prototype is local to that prototype. */
        void proto(struct S { double d; } *p);
    }

    struct S again;
    again.a = 4;
    T z = 5;
    printf("%d %d %d\n", again.a, z, V);
    return 0;
}
