#include "variadic_demo.h"
#include <stdio.h>

static int forward(int initial, ...) {
    va_list args;
    va_start(args, initial);
    int result = variadic_demo_add_args(initial, args);
    va_end(args);
    return result;
}

int main(void) {
    if (forward(2, 40) != 42 || variadic_demo_add(30, 12, (void *)0) != 42) return 1;
    if (variadic_demo_sum(3, 10, 29, -1) != 42) return 2;
    if (variadic_demo_format_number("%d", 42) != 42) return 3;
    puts("exported variadic: 42");
    return 0;
}
