#include <stdio.h>

/* C99 6.3.2.1: parentheses do not change an expression's value category, so
 * `(*p)++` and `++(a[i])` are legal.  CFabric used to drop to the rvalue inside
 * a parenthesised group, which rejected the increment forms; it also took `&f`
 * as the *function's* address and left the trailing member access unconsumed,
 * so `&get_pair()->field` did not parse.
 *
 * Everything here feeds a printed checksum, so a wrong address or a missed
 * increment changes the output instead of merely compiling.
 *
 * Not covered, because it is still unsupported (and was before this change):
 * `&(*p).field` -- address-of inside a parenthesised dereference.  Writing it
 * as `&p->field` works everywhere. */

struct pair { long a; long b; };

static struct pair g_pair = { 10, 20 };
static struct pair *get_pair(void) { return &g_pair; }

static long sum_array(const long *v, int n) {
    long s = 0;
    for (int i = 0; i < n; i++) s += v[i];
    return s;
}

int main(void) {
    long n = 5;
    long *p = &n;
    long total = 0;

    /* Postfix and prefix increment through a parenthesised dereference. */
    (*p)++;
    ++(*p);
    total += n;                     /* 7 */
    (*p)--;
    total += n;                     /* 13 */

    /* The value of the postfix form is the old value. */
    long old = (*p)++;
    total += old * 100 + n;         /* +600 + 8 -> 621 */

    /* The address of a member of a call result (the `&f()->field` bug). */
    long *pb = &get_pair()->b;
    (*pb) += 5;
    total += g_pair.b;              /* 646 */

    /* Parenthesised array element and struct field, postfix. */
    long arr[3] = { 1, 2, 0 };
    int idx = 2;
    (arr[idx]) += arr[0] + arr[1];
    (arr[0])++;
    total += sum_array(arr, 3);     /* 653 */

    struct pair local = { 3, 4 };
    (local.a)++;
    (local.b)--;
    total += local.a * 10 + local.b; /* 688 */

    printf("%ld %ld %ld %ld\n", total, g_pair.a, g_pair.b, arr[0]);
    return 0;
}

