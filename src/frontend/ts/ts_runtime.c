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

bool __cf_ts_string_equal(const CfTsString *left, const CfTsString *right) {
    return left == right || (left->length == right->length &&
           memcmp(left->text, right->text, left->length * sizeof(*left->text)) == 0);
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

static void part_ascii(CfTsStringPart *part, const char *text, size_t length) {
    memcpy(part->ascii, text, length);
    part->length = length;
}

static void part_boolean(CfTsStringPart *part, bool value) {
    if (value) part_ascii(part, "true", 4);
    else part_ascii(part, "false", 5);
}

/* ToString for a supported dynamic primitive. The characters stay in the
 * original string or in the caller's scratch buffer until copied or logged. */
static void any_to_string_part(CfTsStringPart *part, const CfTsAny *value) {
    switch (value->tag) {
    case CF_TS_UNDEFINED: part_ascii(part, "undefined", 9); break;
    case CF_TS_NULL: part_ascii(part, "null", 4); break;
    case CF_TS_BOOLEAN: part_boolean(part, value->as.boolean); break;
    case CF_TS_NUMBER: part->length = cf_ts_format_number(value->as.number, part->ascii); break;
    case CF_TS_STRING:
        part->kind = CF_TS_PART_STRING;
        part->value.string = value->as.string;
        part->length = value->as.string->length;
        break;
    }
}

static void part_to_string(CfTsStringPart *part) {
    switch (part->kind) {
    case CF_TS_PART_STRING: part->length = part->value.string->length; break;
    case CF_TS_PART_NUMBER: part->length = cf_ts_format_number(part->value.number, part->ascii); break;
    case CF_TS_PART_BOOLEAN: part_boolean(part, part->value.boolean != 0); break;
    case CF_TS_PART_ANY: any_to_string_part(part, part->value.any); break;
    default: abort();
    }
}

CfTsString *__cf_ts_join_parts(CfTsStringPart *parts, size_t count) {
    size_t length = 0;
    for (size_t i = 0; i < count; i++) {
        part_to_string(&parts[i]);
        if (parts[i].length > SIZE_MAX - length) abort();
        length += parts[i].length;
    }
    CfTsString *string = new_string(length);
    uint16_t *out = string->text;
    for (size_t i = 0; i < count; i++) {
        const CfTsStringPart *part = &parts[i];
        if (part->kind == CF_TS_PART_STRING) {
            memcpy(out, part->value.string->text, part->length * sizeof(*out));
        } else {
            for (size_t j = 0; j < part->length; j++) out[j] = (unsigned char)part->ascii[j];
        }
        out += part->length;
    }
    return string;
}

typedef struct {
    char buffer[256];
    size_t used;
    uint32_t high;
} TsOutput;

static void write_codepoint(TsOutput *out, uint32_t c) {
    out->used += encode_utf8(out->buffer + out->used, c);
    if (out->used > sizeof(out->buffer) - 4) {
        fwrite(out->buffer, 1, out->used, stdout);
        out->used = 0;
    }
}

static void write_codeunit(TsOutput *out, uint32_t c) {
    if (out->high) {
        uint32_t high = out->high;
        out->high = 0;
        if (c >= 0xdc00 && c <= 0xdfff) {
            write_codepoint(out, 0x10000 + ((high - 0xd800) << 10) + (c - 0xdc00));
            return;
        }
        write_codepoint(out, 0xfffd);
    }
    if (c >= 0xd800 && c < 0xdc00) out->high = c;
    else write_codepoint(out, c >= 0xdc00 && c <= 0xdfff ? 0xfffd : c);
}

void __cf_ts_log_parts(CfTsStringPart *parts, size_t count) {
    TsOutput out = {0};
    flockfile(stdout);
    for (size_t i = 0; i < count; i++) {
        CfTsStringPart *part = &parts[i];
        part_to_string(part);
        if (part->kind == CF_TS_PART_STRING) {
            const uint16_t *text = part->value.string->text;
            for (size_t j = 0; j < part->length; j++) write_codeunit(&out, text[j]);
        } else {
            for (size_t j = 0; j < part->length; j++) write_codeunit(&out, (unsigned char)part->ascii[j]);
        }
    }
    write_codeunit(&out, '\n');
    if (out.used) fwrite(out.buffer, 1, out.used, stdout);
    funlockfile(stdout);
}

void __cf_ts_string_log(const CfTsString *string) {
    CfTsStringPart part = {.kind = CF_TS_PART_STRING, .value.string = string};
    __cf_ts_log_parts(&part, 1);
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
        CfTsStringPart parts[] = {
            {.kind = CF_TS_PART_ANY, .value.any = left},
            {.kind = CF_TS_PART_ANY, .value.any = right},
        };
        return box_owned_string(__cf_ts_join_parts(parts, 2));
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
    RESOLVE(__cf_ts_string_equal);
    RESOLVE(__cf_ts_string_log);
    RESOLVE(__cf_ts_join_parts);
    RESOLVE(__cf_ts_log_parts);
    RESOLVE(__cf_ts_any_retain);
    RESOLVE(__cf_ts_any_release);
    RESOLVE(__cf_ts_any_empty);
    RESOLVE(__cf_ts_any_from_number);
    RESOLVE(__cf_ts_any_from_bool);
    RESOLVE(__cf_ts_any_from_string);
    RESOLVE(__cf_ts_any_expect_number);
    RESOLVE(__cf_ts_any_expect_bool);
    RESOLVE(__cf_ts_any_expect_string);
    RESOLVE(__cf_ts_any_add);
    RESOLVE(__cf_ts_any_equal);
    RESOLVE(__cf_ts_any_truthy);
#undef RESOLVE
    return NULL;
}
