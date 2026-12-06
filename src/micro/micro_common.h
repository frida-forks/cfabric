#ifndef MICRO_COMMON_H
#define MICRO_COMMON_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

typedef struct {
    char  *data;
    size_t len;
    size_t cap;
} MicroBuf;

void mb_init(MicroBuf *b);
void mb_free(MicroBuf *b);
void mb_puts(MicroBuf *b, const char *s);
void mb_putn(MicroBuf *b, const char *s, size_t n);
void mb_putc(MicroBuf *b, char c);
void mb_printf(MicroBuf *b, const char *fmt, ...);
void mb_emit_prelude(MicroBuf *b);

/* Individual frontend entry points (each emits C99 into out and returns) */
void micro_python_to_c(const char *src, MicroBuf *out);
void micro_rust_to_c(const char *src, MicroBuf *out);
void micro_go_to_c(const char *src, MicroBuf *out);
void micro_js_to_c(const char *src, MicroBuf *out);
void micro_java_to_c(const char *src, MicroBuf *out);
void micro_php_to_c(const char *src, MicroBuf *out);
void micro_basic_to_c(const char *src, MicroBuf *out);
void micro_forth_to_c(const char *src, MicroBuf *out);
void micro_julia_to_c(const char *src, MicroBuf *out);
void micro_lua_to_c(const char *src, MicroBuf *out);
void micro_r_to_c(const char *src, MicroBuf *out);
void micro_fortran_to_c(const char *src, MicroBuf *out);
void micro_pascal_to_c(const char *src, MicroBuf *out);
void micro_cpp_to_c(const char *src, MicroBuf *out);
void micro_csharp_to_c(const char *src, MicroBuf *out);
void micro_zig_to_c(const char *src, MicroBuf *out);
void micro_nim_to_c(const char *src, MicroBuf *out);
void micro_matlab_to_c(const char *src, MicroBuf *out);
void micro_chapel_to_c(const char *src, MicroBuf *out);
void micro_odin_to_c(const char *src, MicroBuf *out);
void micro_d_to_c(const char *src, MicroBuf *out);
void micro_ada_to_c(const char *src, MicroBuf *out);
void micro_mojo_to_c(const char *src, MicroBuf *out);
void micro_v_to_c(const char *src, MicroBuf *out);

#endif /* MICRO_COMMON_H */
