#ifndef MICRO_COMMON_H
#define MICRO_COMMON_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

typedef enum {
    MICRO_LANG_AUTO = 0,
    MICRO_LANG_C,
    MICRO_LANG_FAB,
    MICRO_LANG_PYTHON,
    MICRO_LANG_RUST,
    MICRO_LANG_GO,
    MICRO_LANG_JS,
    MICRO_LANG_JAVA,
    MICRO_LANG_PHP,
    MICRO_LANG_BASIC,
    MICRO_LANG_FORTH,
    MICRO_LANG_JULIA,
    MICRO_LANG_LUA,
    MICRO_LANG_R,
    MICRO_LANG_FORTRAN,
    MICRO_LANG_PASCAL,
    MICRO_LANG_CPP,
    MICRO_LANG_CSHARP,
    MICRO_LANG_VALA,
    MICRO_LANG_ZIG,
    MICRO_LANG_NIM,
    MICRO_LANG_MATLAB,
    MICRO_LANG_CHAPEL,
    MICRO_LANG_ODIN,
    MICRO_LANG_D,
    MICRO_LANG_ADA,
    MICRO_LANG_MOJO,
    MICRO_LANG_V
} MicroLang;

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

MicroLang micro_detect_lang(const char *path);
MicroLang micro_parse_lang_flag(const char *name);
const char *micro_lang_name(MicroLang lang);
void micro_compile(MicroLang lang, const char *src);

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
void micro_vala_to_c(const char *src, MicroBuf *out);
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
