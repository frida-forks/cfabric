/*
 * C99 constructs that real Doom (and other large legacy code) depends on, all
 * of which used to be rejected or silently miscompiled:
 *
 *   - enum constants named false/true (Doom's `typedef enum { false, true }`)
 *   - a block-scope enum with no declarator, and `register` storage class
 *   - `char *table[] = { "..." }` -- string literals in global initializers
 *   - a char-array struct field initialized from a literal
 *   - `&array[index]` as a global initializer
 *   - `sizeof("literal")` / `sizeof(*table)` in a constant initializer
 *   - char matrix rows given as string literals
 *   - aggregate initializers for locals (struct with a nested array, 2-D char)
 *   - `(void)expr;`
 *   - a parenthesised lvalue as an assignment target: `(x) |= bit;`
 *   - a function-like macro call whose arguments span lines
 *   - a multi-statement macro, such as Doom's DOOUTCODE
 *
 * Output is deterministic so the differential runner can diff it against clang.
 */
#include <stdio.h>
#include <string.h>

typedef enum { false = 0, true = 1 } boolean;

typedef struct {
    char  name[8];
    int   priority;
    const int *link;
} entry_t;

static const int values[4] = { 10, 20, 30, 40 };

/* string literals in a global pointer table, and &array[i] */
entry_t table[] = {
    { "none",  0, 0 },
    { "pistol", 64, &values[1] },
    { "shotgun", 32, &values[3] },
};
static entry_t *first = &table[1];

/* sizeof in a constant initializer, both literal and deref forms */
static int msg_len  = (int)sizeof("e1m1") - 1;
static int tbl_step = (int)(sizeof(values) / sizeof(*values));

/* char matrix rows as string literals */
static char episodes[3][6] = { "e1m1", "e2m2", "e3m3" };

#define GIBBERISH "the quick " \
                  "brown fox"

/* a multi-statement macro: note the bare `;` inside */
#define DOOUTCODE(oc, v) \
    (oc) = 0;             \
    if ((v) < 0) (oc) |= 1; \
    else if ((v) > 8) (oc) |= 2

static int classify(int v) {
    enum { LEFT = 1, RIGHT = 2 };
    int outcode;
    DOOUTCODE(outcode, v);
    return (outcode & LEFT) ? -LEFT : ((outcode & RIGHT) ? RIGHT : 0);
}

int main(void) {
    struct { int w, h; int rows[3]; } img = { 320, 200, { 1, 2, 3 } };
    char grid[2][4] = { "ab", "cde" };
    boolean ok = true;
    int bits = 0;

    register int i = 0;
    (void)i;

    bits |= 1;
    (bits) |= 4;

    printf("enum:%d\n", (int)ok);
    printf("strings:%s %s\n", table[0].name, first->name);
    printf("link:%d\n", *first->link);
    printf("sizeof:%d %d\n", msg_len, tbl_step);
    printf("rows:%s %s %s\n", episodes[0], episodes[1], episodes[2]);
    printf("macro:%s\n", GIBBERISH);
    printf("outcode:-1=%d 9=%d 3=%d\n", classify(-1), classify(9), classify(3));
    printf("local:%d %d %d\n", img.w + img.h, img.rows[2], grid[1][1] == 'd');
    printf("bits:%d\n", bits);

    /* block-scope prototype: a declaration, not a definition */
    {
        extern int puts(const char *);
        puts("block-scope extern ok");
    }
    return 0;
}
