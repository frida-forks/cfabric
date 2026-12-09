#include "native_variadic.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern int demo_variadic_sum(int base_value, double adjustment, ...);
extern int demo_variadic_stack(int64_t a, int64_t b, int64_t c, int64_t d, int64_t e,
                               int64_t f, int64_t g, int64_t h, int64_t i, ...);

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
    return demo_variadic_sum(20, 1.5, 18, 2.5, "ok", (const char *)0);
}
