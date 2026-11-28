#include <stdio.h>
#include <stdint.h>

static void swap_i32(int *a, int *b) {
    int t = *a;
    *a = *b;
    *b = t;
}

static void inc_param(int x, int *out) {
    int *px = &x;
    *px += 15;
    *out = x;
}

int main(void) {
    int x = 10, y = 25;
    swap_i32(&x, &y);

    int out = 0;
    inc_param(7, &out);

    int arr[8] = { 3, 1, 4, 1, 5, 9, 2, 6 };
    int *p = arr + 2;
    int diff = (int)((arr + 7) - p);
    *p = 40;
    p[3] = 90;

    uint8_t bytes[4] = { 10, 200, 30, 250 };
    int bsum = 0;
    for (int i = 0; i < 4; i++) bsum += bytes[i];

    int asum = 0;
    for (int i = 0; i < 8; i++) asum += arr[i];

    printf("%d %d %d %d %d %d\n", x, y, out, diff, asum, bsum);
    return 0;
}
