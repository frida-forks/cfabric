#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

int main(void) {
    int n = 64;
    int32_t *buf = (int32_t *)malloc((size_t)n * sizeof(int32_t));
    memset(buf, 0, (size_t)n * sizeof(int32_t));
    for (int i = 0; i < n; i++) buf[i] = i * i;

    int32_t *copy = (int32_t *)malloc((size_t)n * sizeof(int32_t));
    memcpy(copy, buf, (size_t)n * sizeof(int32_t));

    int64_t total = 0;
    for (int i = 0; i < n; i++) total += copy[i];

    char sbuf[64];
    snprintf(sbuf, sizeof(sbuf), "n=%d total=%lld pi=%.3f", n, (long long)total, 3.14159);
    printf("%s len=%u cmp=%d\n", sbuf, (unsigned)strlen(sbuf), strcmp("abc", "abd") < 0 ? 1 : 0);

    free(copy);
    free(buf);
    return 0;
}
