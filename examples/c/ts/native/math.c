#include <stdbool.h>

double native_math_scale(double value, bool twice) {
    return twice ? value * 2 : value;
}
