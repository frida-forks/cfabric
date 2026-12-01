#ifndef CF_STR_H
#define CF_STR_H

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

/* Borrowed text. The backing buffer must outlive the view. */
typedef struct {
    const char *ptr;
    size_t len;
} CfStr;

#define CF_STR_INIT(s) { (s), sizeof(s) - 1 }
#define CF_STR_LIT(s) ((CfStr)CF_STR_INIT(s))
#define CF_STR_FMT(s) (int)(s).len, ((s).ptr ? (s).ptr : "")

static inline CfStr cf_str(const char *ptr, size_t len) {
    return (CfStr){ ptr, len };
}

static inline CfStr cf_str_between(const char *start, const char *end) {
    return cf_str(start, (size_t)(end - start));
}

static inline CfStr cf_str_cstr(const char *s) {
    return cf_str(s, strlen(s));
}

static inline CfStr cf_str_clip(CfStr s, size_t max_len) {
    if (s.len > max_len) s.len = max_len;
    return s;
}

static inline bool cf_str_eq(CfStr a, CfStr b) {
    return a.len == b.len && (!a.len || memcmp(a.ptr, b.ptr, a.len) == 0);
}

static inline uint32_t cf_str_hash(CfStr s) {
    uint32_t h = 2166136261u; /* FNV-1a */
    for (size_t i = 0; i < s.len; i++) {
        h ^= (uint8_t)s.ptr[i];
        h *= 16777619u;
    }
    return h;
}

/* Copy to a C-string boundary. The caller provides room for len + 1 bytes. */
static inline CfStr cf_str_terminate(char *dst, CfStr s) {
    if (s.len) memcpy(dst, s.ptr, s.len);
    dst[s.len] = '\0';
    return cf_str(dst, s.len);
}

#endif
