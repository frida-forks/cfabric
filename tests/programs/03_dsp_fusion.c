#include <stdio.h>
#include <stdint.h>

int64_t poly_mac(int64_t a, int64_t b, int64_t c, int64_t d) {
    int64_t t1 = a * b + c;
    int64_t t2 = d - a * c;
    int64_t t3 = t1 + (b << 3);
    return t3 + t2 * 5 + a * 3 + b * 9;
}

double fp_mac(double a, double b, double c, double d) {
    double t1 = a * b + c;
    double t2 = d - a * c;
    return t1 * 2.5 + t2;
}

int main(void) {
    int64_t acc = 0;
    for (int64_t i = 1; i <= 20; i++) {
        acc += poly_mac(i, i + 1, i + 2, i + 3);
    }
    double facc = 0.0;
    for (int i = 1; i <= 20; i++) {
        facc += fp_mac((double)i * 0.5, (double)i * 0.25, 1.5, 10.0);
    }
    printf("%lld %.4f\n", (long long)acc, facc);
    return 0;
}
