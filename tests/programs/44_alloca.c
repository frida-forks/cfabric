#include <stdio.h>
#include <alloca.h>
#include <string.h>

static int fill_sum(int n) {
    int *p = (int *)alloca((unsigned)n * sizeof(int));
    for (int i = 0; i < n; i++) p[i] = i * i;
    int s = 0;
    for (int i = 0; i < n; i++) s += p[i];
    /* A call after alloca must still stage correctly. */
    char *tag = (char *)alloca(64);
    snprintf(tag, 64, "sum=%d", s);
    return (int)strlen(tag) + tag[0];
}

int main(void) {
    printf("%d\n", fill_sum(10));
    int total = 0;
    for (int k = 1; k <= 5; k++) {
        char *t = (char *)alloca((unsigned)k * 16);
        memset(t, 'a' + k, (unsigned)k * 16);
        total += t[0] + t[k * 16 - 1];
    }
    printf("%d\n", total);
    return 0;
}
