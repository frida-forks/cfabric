/* long double: arithmetic, conversions, aggregates, variadic pass-through and
 * comparisons using exactly representable values, so the expected output is
 * identical whether the target uses x87 80-bit, IEEE binary128 or f64. */
#include <stdarg.h>
#include <stdio.h>

struct S { int n; long double v; };

static long double half(long double x) { return x / 2; }

static long double sum(int count, ...) {
    va_list ap;
    va_start(ap, count);
    long double total = 0;
    for (int i = 0; i < count; i++) total += va_arg(ap, long double);
    va_end(ap);
    return total;
}

static long double pick(long double a, long double b) { return a > b ? a : b; }

/* On x86-64, g spills before the named x87 slot. The unnamed int then
 * misaligns the overflow cursor before the next x87 slot. The double still
 * arrives in the first SIMD register. */
static long double mixed(int a, int b, int c, int d, int e, int f, int g,
                         long double fixed, ...) {
    va_list ap;
    va_start(ap, fixed);
    int i = va_arg(ap, int);
    long double x = va_arg(ap, long double);
    double y = va_arg(ap, double);
    va_end(ap);
    return a + b + c + d + e + f + g + fixed + i + x + y;
}

int main(void) {
    long double x = 7.0L;
    long double arr[3] = {1.5L, 2.5L, 3.5L};
    struct S s = {3, 2.5L};

    printf("%d %d %d %d\n", (int)(x / 2), (int)half(x),
           (int)(arr[0] + arr[2]), (int)(s.v * s.n));
    printf("%d %d %d %d %d %d\n", x > 6.0L, x < 6.0L, x == 7.0L,
           x != 7.0L, x >= 7.0L, x <= 7.0L);
    printf("%d %d %d\n", (int)(long double)5, (int)(long double)5.9,
           (int)-(long double)5.9);
    printf("%d %d\n", (int)sum(4, 1.0L, 2.0L, 3.0L, 4.5L), (int)pick(2.5L, -1.5L));
    printf("%d\n", (int)mixed(1, 2, 3, 4, 5, 6, 7, 8.5L, 9, 10.25L, 11.25));
    long double c = 1.0L;
    c += 2.0L;
    c *= 4.0L;
    c /= 2.0L;
    int before = (int)c;
    int post = (int)c++;
    int pre = (int)++c;
    printf("%d %d %d\n", before, post, pre);
    printf("%d %d\n", !(long double)0.0L, !(long double)0.5L);
    return 0;
}
