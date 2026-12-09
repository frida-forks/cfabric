#include "native_variadic.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern int demo_variadic_sum(int base_value, double adjustment, ...);
extern int demo_variadic_stack(int64_t a, int64_t b, int64_t c, int64_t d, int64_t e,
                               int64_t f, int64_t g, int64_t h, int64_t i, ...);
extern int demo_variadic_vala_packed(int a, int b, int c, int d, int e, int f, int g, int h,
                                    double p, double q, double r, double s, double t, double u, double v, double w,
                                    int8_t marker, uint16_t count, float fraction, int first, int middle, int last, ...);

int demo_variadic_read_tail(va_list args) {
    double fraction = va_arg(args, double);
    const char *word = va_arg(args, const char *);
    return fraction == 2.5 && word && !strcmp(word, "ok") ? 4 : -1;
}

int demo_variadic_format_integer(const char *format, va_list args) {
    char buffer[32];
    int length = vsnprintf(buffer, sizeof(buffer), format, args);
    if (length < 0 || (size_t)length >= sizeof(buffer)) return -1;
    return atoi(buffer);
}

int demo_variadic_call_vala(void) {
    if (demo_variadic_stack(1, 2, 3, 4, 5, 6, 7, 8, 9, (int64_t)6) != 51) return -1;
    if (demo_variadic_vala_packed(1, 2, 3, 4, 5, 6, 7, 8, 1.0, 2.0, 3.0, 4.0, 5.0, 6.0, 7.0, 8.0,
                                  -3, 500, 2.5f, 11, 12, 13, 39, 3.0) != 42) return -1;
    return demo_variadic_sum(20, 1.5, 18, 2.5, "ok", (const char *)0);
}

int demo_variadic_c_packed(int a, int b, int c, int d, int e, int f, int g, int h,
                          double p, double q, double r, double s, double t, double u, double v, double w,
                          int8_t marker, uint16_t count, float fraction, int first, int middle, int last, ...) {
    if (a + b + c + d + e + f + g + h != 36 || p + q + r + s + t + u + v + w != 36.0 ||
        marker != -3 || count != 500 || fraction != 2.5f || first != 11 || middle != 12 || last != 13)
        return -1;
    va_list args;
    va_start(args, last);
    int number = va_arg(args, int);
    double adjustment = va_arg(args, double);
    va_end(args);
    return number + (int)adjustment;
}
