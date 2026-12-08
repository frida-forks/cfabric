#include "ts_runtime.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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

CfTsString *__cf_ts_string_from_number(double number) {
    char text[32];
    int length = snprintf(text, sizeof(text), "%.15g", number);
    if (length < 0 || (size_t)length >= sizeof(text)) abort();
    return ascii_string(text, (size_t)length);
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

void *cf_ts_resolve_runtime(const char *name) {
#define RESOLVE(fn) if (strcmp(name, #fn) == 0) return (void *)(uintptr_t)&fn
    RESOLVE(__cf_ts_string_retain);
    RESOLVE(__cf_ts_string_release);
    RESOLVE(__cf_ts_string_join);
    RESOLVE(__cf_ts_string_equal);
    RESOLVE(__cf_ts_string_from_number);
    RESOLVE(__cf_ts_string_from_bool);
    RESOLVE(__cf_ts_string_log);
#undef RESOLVE
    return NULL;
}
