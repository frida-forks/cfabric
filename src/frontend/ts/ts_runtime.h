#ifndef CF_TS_RUNTIME_H
#define CF_TS_RUNTIME_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* A reference count of zero marks an immortal literal. Length counts UTF-16
 * code units, including any embedded zeroes or unpaired surrogates. */
typedef struct {
    uint64_t refs, length;
    uint16_t text[];
} CfTsString;

enum { CF_TS_NUMBER_TEXT = 32 };
size_t cf_ts_format_number(double number, char *text);

CfTsString *__cf_ts_string_retain(CfTsString *string);
void __cf_ts_string_release(CfTsString *string);
CfTsString *__cf_ts_string_join(const CfTsString *left, const CfTsString *right);
bool __cf_ts_string_equal(const CfTsString *left, const CfTsString *right);
CfTsString *__cf_ts_string_from_number(double number);
CfTsString *__cf_ts_string_from_bool(bool value);
void __cf_ts_string_log(const CfTsString *string);
void *cf_ts_resolve_runtime(const char *name);

#endif
