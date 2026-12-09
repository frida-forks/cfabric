#include <stdio.h>
#include <stdarg.h>

static int sum(int n, ...) {
    va_list ap;
    va_start(ap, n);
    int s = 0;
    for (int i = 0; i < n; i++) s += va_arg(ap, int);
    va_end(ap);
    return s;
}

static double dsum(int n, ...) {
    va_list ap;
    va_start(ap, n);
    double s = 0;
    for (int i = 0; i < n; i++) s += va_arg(ap, double);
    va_end(ap);
    return s;
}

static int copied(int n, ...) {
    va_list ap, aq;
    va_start(ap, n);
    va_copy(aq, ap);
    int s = 0;
    for (int i = 0; i < n; i++) s += va_arg(ap, int);
    for (int i = 0; i < n; i++) s += va_arg(aq, int);
    va_end(aq);
    va_end(ap);
    return s;
}

static void mixed(int n, ...) {
    va_list ap;
    va_start(ap, n);
    for (int i = 0; i < n; i++) {
        if (i & 1) printf("d%.1f ", va_arg(ap, double));
        else       printf("i%d ", va_arg(ap, int));
    }
    printf("\n");
    va_end(ap);
}

static int formatted(const char *fmt, ...) {
    char buf[96];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    printf("%s\n", buf);
    return n;
}

int main(void) {
    printf("%d\n", sum(5, 1, 2, 3, 4, 5));
    printf("%d\n", sum(10, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10));
    printf("%d\n", sum(0));
    printf("%.1f\n", dsum(4, 1.5, 2.5, 3.5, 4.5));
    printf("%d\n", copied(4, 10, 20, 30, 40));
    mixed(6, 1, 2.5, 3, 4.5, 5, 6.5);
    printf("%d\n", formatted("x=%d y=%s z=%.2f", 7, "ok", 2.5));
    return 0;
}
