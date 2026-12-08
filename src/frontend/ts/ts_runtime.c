#include "ts_runtime.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define RYU_OPTIMIZE_SIZE
#define d2s_buffered_n cf_ts_ryu_buffered_n
#define d2s_buffered cf_ts_ryu_buffered
#define d2s cf_ts_ryu_alloc
#include "ryu/d2s.c"
#undef d2s
#undef d2s_buffered
#undef d2s_buffered_n
#undef RYU_OPTIMIZE_SIZE

static CfTsString *new_string(size_t length) {
    if (length > (SIZE_MAX - sizeof(CfTsString)) / sizeof(uint16_t)) abort();
    CfTsString *string = malloc(sizeof(*string) + length * sizeof(*string->text));
    if (!string) abort();
    string->refs = 1;
    string->length = length;
    return string;
}

CfTsString *__cf_ts_string_retain(CfTsString *string) {
    if (string->refs) string->refs++;
    return string;
}

void __cf_ts_string_release(CfTsString *string) {
    if (string->refs && --string->refs == 0) free(string);
}

CfTsString *__cf_ts_string_join(const CfTsString *left, const CfTsString *right) {
    if (left->length > SIZE_MAX - right->length) abort();
    CfTsString *result = new_string(left->length + right->length);
    memcpy(result->text, left->text, left->length * sizeof(*left->text));
    memcpy(result->text + left->length, right->text, right->length * sizeof(*right->text));
    return result;
}

bool __cf_ts_string_equal(const CfTsString *left, const CfTsString *right) {
    return left == right || (left->length == right->length &&
           memcmp(left->text, right->text, left->length * sizeof(*left->text)) == 0);
}

static CfTsString *ascii_string(const char *text, size_t length) {
    CfTsString *result = new_string(length);
    for (size_t i = 0; i < length; i++) result->text[i] = (unsigned char)text[i];
    return result;
}

/* Ryu supplies the shortest round-trip digits. Apply ECMAScript's rules
 * for choosing fixed point, the exponent spelling, and negative zero. */
size_t cf_ts_format_number(double number, char *text) {
    if (number == 0) {
        text[0] = '0';
        return 1;
    }

    char shortest[25];
    int size = cf_ts_ryu_buffered_n(number, shortest);
    const char *end = shortest + size;
    const char *exponent = memchr(shortest, 'E', (size_t)size);
    if (!exponent) {
        memcpy(text, shortest, (size_t)size);
        return (size_t)size;
    }
    const char *exp_digits = exponent + 1;
    bool negative_exp = *exp_digits == '-';
    if (negative_exp) exp_digits++;
    int exp = 0;
    for (const char *s = exp_digits; s < end; s++) exp = 10 * exp + (*s - '0');
    if (negative_exp) exp = -exp;

    char *out = text;
    const char *digits = shortest;
    if (*digits == '-') *out++ = *digits++;
    if (exp < -6 || exp >= 21) {
        size_t length = (size_t)(exponent - digits);
        memcpy(out, digits, length);
        out += length;
        *out++ = 'e';
        *out++ = negative_exp ? '-' : '+';
        length = (size_t)(end - exp_digits);
        memcpy(out, exp_digits, length);
        return (size_t)(out - text) + length;
    }

    int whole = exp + 1;
    if (whole <= 0) {
        *out++ = '0';
        *out++ = '.';
        while (whole < 0) { *out++ = '0'; whole++; }
    }
    for (; digits < exponent; digits++) {
        if (*digits == '.') continue;
        *out++ = *digits;
        if (exp >= 0 && --whole == 0 && digits + 1 < exponent) *out++ = '.';
    }
    while (whole > 0) { *out++ = '0'; whole--; }
    return (size_t)(out - text);
}

CfTsString *__cf_ts_string_from_number(double number) {
    char text[CF_TS_NUMBER_TEXT];
    size_t length = cf_ts_format_number(number, text);
    return ascii_string(text, length);
}

CfTsString *__cf_ts_string_from_bool(bool value) {
    return value ? ascii_string("true", 4) : ascii_string("false", 5);
}

static size_t encode_utf8(char *out, uint32_t c) {
    if (c < 0x80) {
        out[0] = (char)c;
        return 1;
    }
    if (c < 0x800) {
        out[0] = (char)(0xc0 | (c >> 6));
        out[1] = (char)(0x80 | (c & 63));
        return 2;
    }
    if (c < 0x10000) {
        out[0] = (char)(0xe0 | (c >> 12));
        out[1] = (char)(0x80 | ((c >> 6) & 63));
        out[2] = (char)(0x80 | (c & 63));
        return 3;
    }
    out[0] = (char)(0xf0 | (c >> 18));
    out[1] = (char)(0x80 | ((c >> 12) & 63));
    out[2] = (char)(0x80 | ((c >> 6) & 63));
    out[3] = (char)(0x80 | (c & 63));
    return 4;
}

void __cf_ts_string_log(const CfTsString *string) {
    char buffer[256];
    size_t size = 0;
    for (size_t i = 0; i < string->length; i++) {
        uint32_t c = string->text[i];
        if (c >= 0xd800 && c <= 0xdfff) {
            uint32_t next = i + 1 < string->length ? string->text[i + 1] : 0;
            if (c < 0xdc00 && next >= 0xdc00 && next <= 0xdfff) {
                c = 0x10000 + ((c - 0xd800) << 10) + (next - 0xdc00);
                i++;
            } else {
                c = 0xfffd;
            }
        }
        size += encode_utf8(buffer + size, c);
        if (size > sizeof(buffer) - 4) {
            fwrite(buffer, 1, size, stdout);
            size = 0;
        }
    }
    buffer[size++] = '\n';
    fwrite(buffer, 1, size, stdout);
}

enum CfTsTag { CF_TS_UNDEFINED, CF_TS_NULL, CF_TS_BOOLEAN, CF_TS_NUMBER, CF_TS_STRING };

struct CfTsAny {
    uint64_t refs;
    enum CfTsTag tag;
    union {
        bool boolean;
        double number;
        CfTsString *string;
    } as;
};

static CfTsAny *new_any(enum CfTsTag tag) {
    CfTsAny *value = malloc(sizeof(*value));
    if (!value) abort();
    value->refs = 1;
    value->tag = tag;
    return value;
}

CfTsAny *__cf_ts_any_retain(CfTsAny *value) {
    if (value->refs) value->refs++;
    return value;
}

void __cf_ts_any_release(CfTsAny *value) {
    if (value->refs && --value->refs == 0) {
        if (value->tag == CF_TS_STRING) __cf_ts_string_release(value->as.string);
        free(value);
    }
}

CfTsAny *__cf_ts_any_empty(bool is_null) {
    static CfTsAny values[] = {{.tag = CF_TS_UNDEFINED}, {.tag = CF_TS_NULL}};
    return &values[is_null];
}

CfTsAny *__cf_ts_any_from_number(double number) {
    CfTsAny *value = new_any(CF_TS_NUMBER);
    value->as.number = number;
    return value;
}

CfTsAny *__cf_ts_any_from_bool(bool boolean) {
    static CfTsAny values[] = {
        {.tag = CF_TS_BOOLEAN, .as.boolean = false}, {.tag = CF_TS_BOOLEAN, .as.boolean = true},
    };
    return &values[boolean];
}

static CfTsAny *box_owned_string(CfTsString *string) {
    CfTsAny *value = new_any(CF_TS_STRING);
    value->as.string = string;
    return value;
}

CfTsAny *__cf_ts_any_from_string(CfTsString *string) {
    return box_owned_string(__cf_ts_string_retain(string));
}

static void expect_tag(const CfTsAny *value, enum CfTsTag tag, const char *name) {
    if (value->tag == tag) return;
    fprintf(stderr, "cfabric: TypeScript: expected %s at typed value boundary\n", name);
    exit(EXIT_FAILURE);
}

double __cf_ts_any_expect_number(const CfTsAny *value) {
    expect_tag(value, CF_TS_NUMBER, "number");
    return value->as.number;
}

bool __cf_ts_any_expect_bool(const CfTsAny *value) {
    expect_tag(value, CF_TS_BOOLEAN, "boolean");
    return value->as.boolean;
}

CfTsString *__cf_ts_any_expect_string(const CfTsAny *value) {
    expect_tag(value, CF_TS_STRING, "string");
    return __cf_ts_string_retain(value->as.string);
}

/* All supported dynamic tags are primitives, so ToPrimitive preserves them. */
CfTsString *__cf_ts_any_to_string(const CfTsAny *value) {
    switch (value->tag) {
    case CF_TS_UNDEFINED: return ascii_string("undefined", 9);
    case CF_TS_NULL: return ascii_string("null", 4);
    case CF_TS_BOOLEAN: return __cf_ts_string_from_bool(value->as.boolean);
    case CF_TS_NUMBER: return __cf_ts_string_from_number(value->as.number);
    case CF_TS_STRING: return __cf_ts_string_retain(value->as.string);
    }
    abort();
}

static double numeric_primitive(const CfTsAny *value) {
    switch (value->tag) {
    case CF_TS_UNDEFINED: return NAN;
    case CF_TS_NULL: return 0;
    case CF_TS_BOOLEAN: return value->as.boolean;
    case CF_TS_NUMBER: return value->as.number;
    case CF_TS_STRING: break; /* Addition dispatches strings before numeric conversion. */
    }
    abort();
}

CfTsAny *__cf_ts_any_add(const CfTsAny *left, const CfTsAny *right) {
    if (left->tag == CF_TS_STRING || right->tag == CF_TS_STRING) {
        CfTsString *a = __cf_ts_any_to_string(left);
        CfTsString *b = __cf_ts_any_to_string(right);
        CfTsString *result = __cf_ts_string_join(a, b);
        __cf_ts_string_release(b);
        __cf_ts_string_release(a);
        return box_owned_string(result);
    }
    return __cf_ts_any_from_number(numeric_primitive(left) + numeric_primitive(right));
}

bool __cf_ts_any_equal(const CfTsAny *left, const CfTsAny *right) {
    if (left->tag != right->tag) return false;
    switch (left->tag) {
    case CF_TS_UNDEFINED: case CF_TS_NULL: return true;
    case CF_TS_BOOLEAN: return left->as.boolean == right->as.boolean;
    case CF_TS_NUMBER: return left->as.number == right->as.number;
    case CF_TS_STRING: return __cf_ts_string_equal(left->as.string, right->as.string);
    }
    abort();
}

bool __cf_ts_any_truthy(const CfTsAny *value) {
    switch (value->tag) {
    case CF_TS_UNDEFINED: case CF_TS_NULL: return false;
    case CF_TS_BOOLEAN: return value->as.boolean;
    case CF_TS_NUMBER: return value->as.number != 0 && !isnan(value->as.number);
    case CF_TS_STRING: return value->as.string->length != 0;
    }
    abort();
}

void *cf_ts_resolve_runtime(const char *name) {
#define RESOLVE(fn) if (strcmp(name, #fn) == 0) return (void *)(uintptr_t)&fn
    RESOLVE(__cf_ts_string_retain);
    RESOLVE(__cf_ts_string_release);
    RESOLVE(__cf_ts_string_join);
    RESOLVE(__cf_ts_string_equal);
    RESOLVE(__cf_ts_string_from_number);
    RESOLVE(__cf_ts_string_from_bool);
    RESOLVE(__cf_ts_string_log);
    RESOLVE(__cf_ts_any_retain);
    RESOLVE(__cf_ts_any_release);
    RESOLVE(__cf_ts_any_empty);
    RESOLVE(__cf_ts_any_from_number);
    RESOLVE(__cf_ts_any_from_bool);
    RESOLVE(__cf_ts_any_from_string);
    RESOLVE(__cf_ts_any_expect_number);
    RESOLVE(__cf_ts_any_expect_bool);
    RESOLVE(__cf_ts_any_expect_string);
    RESOLVE(__cf_ts_any_to_string);
    RESOLVE(__cf_ts_any_add);
    RESOLVE(__cf_ts_any_equal);
    RESOLVE(__cf_ts_any_truthy);
#undef RESOLVE
    return NULL;
}
