#include "micro_common.h"
#include "cfabric_ir.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void mb_init(MicroBuf *b) {
    b->cap = 4096;
    b->len = 0;
    b->data = (char *)malloc(b->cap);
    if (b->data) b->data[0] = '\0';
}

void mb_free(MicroBuf *b) {
    free(b->data);
    b->data = NULL;
    b->len = 0;
    b->cap = 0;
}

static void mb_grow(MicroBuf *b, size_t extra) {
    if (b->len + extra + 1 <= b->cap) return;
    size_t ncap = b->cap ? b->cap * 2 : 4096;
    while (ncap < b->len + extra + 1) ncap *= 2;
    char *nd = (char *)realloc(b->data, ncap);
    if (!nd) cf_die(0, "micro_common: out of memory");
    b->data = nd;
    b->cap = ncap;
}

void mb_putn(MicroBuf *b, const char *s, size_t n) {
    if (!s || n == 0) return;
    mb_grow(b, n);
    memcpy(b->data + b->len, s, n);
    b->len += n;
    b->data[b->len] = '\0';
}

void mb_puts(MicroBuf *b, const char *s) {
    if (!s) return;
    mb_putn(b, s, strlen(s));
}

void mb_putc(MicroBuf *b, char c) {
    mb_grow(b, 1);
    b->data[b->len++] = c;
    b->data[b->len] = '\0';
}

void mb_printf(MicroBuf *b, const char *fmt, ...) {
    char tmp[2048];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(tmp, sizeof(tmp), fmt, ap);
    va_end(ap);
    if (n <= 0) return;
    if ((size_t)n < sizeof(tmp)) {
        mb_putn(b, tmp, (size_t)n);
        return;
    }
    char *dyn = (char *)malloc((size_t)n + 1);
    if (!dyn) cf_die(0, "micro_common: out of memory");
    va_start(ap, fmt);
    vsnprintf(dyn, (size_t)n + 1, fmt, ap);
    va_end(ap);
    mb_putn(b, dyn, (size_t)n);
    free(dyn);
}

void mb_emit_prelude(MicroBuf *b) {
    mb_puts(b,
        "#include <stdio.h>\n"
        "#include <stdint.h>\n"
        "#include <stdbool.h>\n\n");
}

static bool ends_with_ci(const char *s, const char *sfx) {
    size_t sl = strlen(s), xl = strlen(sfx);
    if (sl < xl) return false;
    for (size_t i = 0; i < xl; i++) {
        if (tolower((unsigned char)s[sl - xl + i]) != tolower((unsigned char)sfx[i]))
            return false;
    }
    return true;
}

MicroLang micro_detect_lang(const char *path) {
    if (!path) return MICRO_LANG_C;
    if (ends_with_ci(path, ".fab"))  return MICRO_LANG_FAB;
    if (ends_with_ci(path, ".py"))   return MICRO_LANG_PYTHON;
    if (ends_with_ci(path, ".rs"))   return MICRO_LANG_RUST;
    if (ends_with_ci(path, ".go"))   return MICRO_LANG_GO;
    if (ends_with_ci(path, ".js") || ends_with_ci(path, ".ts")) return MICRO_LANG_JS;
    if (ends_with_ci(path, ".java")) return MICRO_LANG_JAVA;
    if (ends_with_ci(path, ".php"))  return MICRO_LANG_PHP;
    if (ends_with_ci(path, ".bas"))  return MICRO_LANG_BASIC;
    if (ends_with_ci(path, ".fs") || ends_with_ci(path, ".fth") || ends_with_ci(path, ".4th"))
        return MICRO_LANG_FORTH;
    if (ends_with_ci(path, ".jl"))   return MICRO_LANG_JULIA;
    if (ends_with_ci(path, ".lua"))  return MICRO_LANG_LUA;
    if (ends_with_ci(path, ".r"))    return MICRO_LANG_R;
    if (ends_with_ci(path, ".f90") || ends_with_ci(path, ".f"))
        return MICRO_LANG_FORTRAN;
    if (ends_with_ci(path, ".pas"))  return MICRO_LANG_PASCAL;
    if (ends_with_ci(path, ".cpp") || ends_with_ci(path, ".cc") || ends_with_ci(path, ".cxx"))
        return MICRO_LANG_CPP;
    if (ends_with_ci(path, ".cs"))   return MICRO_LANG_CSHARP;
    if (ends_with_ci(path, ".vala")) return MICRO_LANG_VALA;
    if (ends_with_ci(path, ".zig"))  return MICRO_LANG_ZIG;
    if (ends_with_ci(path, ".nim"))  return MICRO_LANG_NIM;
    if (ends_with_ci(path, ".m"))    return MICRO_LANG_MATLAB;
    if (ends_with_ci(path, ".chpl")) return MICRO_LANG_CHAPEL;
    if (ends_with_ci(path, ".odin")) return MICRO_LANG_ODIN;
    if (ends_with_ci(path, ".d"))    return MICRO_LANG_D;
    if (ends_with_ci(path, ".adb") || ends_with_ci(path, ".ads")) return MICRO_LANG_ADA;
    if (ends_with_ci(path, ".mojo")) return MICRO_LANG_MOJO;
    if (ends_with_ci(path, ".v")) return MICRO_LANG_V;
    return MICRO_LANG_C;
}

MicroLang micro_parse_lang_flag(const char *name) {
    if (!name) return MICRO_LANG_AUTO;
    if (strcmp(name, "c") == 0) return MICRO_LANG_C;
    if (strcmp(name, "fab") == 0) return MICRO_LANG_FAB;
    if (strcmp(name, "py") == 0 || strcmp(name, "python") == 0 || strcmp(name, "micropython") == 0)
        return MICRO_LANG_PYTHON;
    if (strcmp(name, "rs") == 0 || strcmp(name, "rust") == 0 || strcmp(name, "microrust") == 0)
        return MICRO_LANG_RUST;
    if (strcmp(name, "go") == 0 || strcmp(name, "microgo") == 0)
        return MICRO_LANG_GO;
    if (strcmp(name, "js") == 0 || strcmp(name, "ts") == 0 || strcmp(name, "microjs") == 0)
        return MICRO_LANG_JS;
    if (strcmp(name, "java") == 0 || strcmp(name, "microjava") == 0)
        return MICRO_LANG_JAVA;
    if (strcmp(name, "php") == 0 || strcmp(name, "microphp") == 0)
        return MICRO_LANG_PHP;
    if (strcmp(name, "bas") == 0 || strcmp(name, "basic") == 0 || strcmp(name, "microbasic") == 0)
        return MICRO_LANG_BASIC;
    if (strcmp(name, "forth") == 0 || strcmp(name, "microforth") == 0)
        return MICRO_LANG_FORTH;
    if (strcmp(name, "jl") == 0 || strcmp(name, "julia") == 0 || strcmp(name, "microjulia") == 0)
        return MICRO_LANG_JULIA;
    if (strcmp(name, "lua") == 0 || strcmp(name, "microlua") == 0)
        return MICRO_LANG_LUA;
    if (strcmp(name, "r") == 0 || strcmp(name, "micror") == 0)
        return MICRO_LANG_R;
    if (strcmp(name, "f90") == 0 || strcmp(name, "fortran") == 0 || strcmp(name, "microfortran") == 0)
        return MICRO_LANG_FORTRAN;
    if (strcmp(name, "pas") == 0 || strcmp(name, "pascal") == 0 || strcmp(name, "micropascal") == 0)
        return MICRO_LANG_PASCAL;
    if (strcmp(name, "cpp") == 0 || strcmp(name, "c++") == 0 || strcmp(name, "microcpp") == 0)
        return MICRO_LANG_CPP;
    if (strcmp(name, "odin") == 0 || strcmp(name, "microodin") == 0)
        return MICRO_LANG_ODIN;
    if (strcmp(name, "d") == 0 || strcmp(name, "dlang") == 0 || strcmp(name, "microd") == 0)
        return MICRO_LANG_D;
    if (strcmp(name, "ada") == 0 || strcmp(name, "microada") == 0)
        return MICRO_LANG_ADA;
    if (strcmp(name, "mojo") == 0 || strcmp(name, "micromojo") == 0)
        return MICRO_LANG_MOJO;
    if (strcmp(name, "v") == 0 || strcmp(name, "vlang") == 0 || strcmp(name, "microv") == 0)
        return MICRO_LANG_V;
    if (strcmp(name, "cs") == 0 || strcmp(name, "csharp") == 0 || strcmp(name, "microcsharp") == 0)
        return MICRO_LANG_CSHARP;
    if (strcmp(name, "vala") == 0 || strcmp(name, "microvala") == 0)
        return MICRO_LANG_VALA;
    if (strcmp(name, "zig") == 0 || strcmp(name, "microzig") == 0)
        return MICRO_LANG_ZIG;
    if (strcmp(name, "nim") == 0 || strcmp(name, "micronim") == 0)
        return MICRO_LANG_NIM;
    if (strcmp(name, "m") == 0 || strcmp(name, "matlab") == 0 || strcmp(name, "micromatlab") == 0)
        return MICRO_LANG_MATLAB;
    if (strcmp(name, "chpl") == 0 || strcmp(name, "chapel") == 0 || strcmp(name, "microchapel") == 0)
        return MICRO_LANG_CHAPEL;
    return MICRO_LANG_AUTO;
}

const char *micro_lang_name(MicroLang lang) {
    switch (lang) {
        case MICRO_LANG_C:       return "c";
        case MICRO_LANG_FAB:     return "fab";
        case MICRO_LANG_PYTHON:  return "micropython";
        case MICRO_LANG_RUST:    return "microrust";
        case MICRO_LANG_GO:      return "microgo";
        case MICRO_LANG_JS:      return "microjs";
        case MICRO_LANG_JAVA:    return "microjava";
        case MICRO_LANG_PHP:     return "microphp";
        case MICRO_LANG_BASIC:   return "microbasic";
        case MICRO_LANG_FORTH:   return "microforth";
        case MICRO_LANG_JULIA:   return "microjulia";
        case MICRO_LANG_LUA:     return "microlua";
        case MICRO_LANG_R:       return "micror";
        case MICRO_LANG_FORTRAN: return "microfortran";
        case MICRO_LANG_PASCAL:  return "micropascal";
        case MICRO_LANG_CPP:     return "microcpp";
        case MICRO_LANG_CSHARP:  return "microcsharp";
        case MICRO_LANG_VALA:    return "microvala";
        case MICRO_LANG_ZIG:     return "microzig";
        case MICRO_LANG_NIM:     return "micronim";
        case MICRO_LANG_MATLAB:  return "micromatlab";
        case MICRO_LANG_CHAPEL:  return "microchapel";
        case MICRO_LANG_ODIN:    return "microodin";
        case MICRO_LANG_D:       return "microd";
        case MICRO_LANG_ADA:     return "microada";
        case MICRO_LANG_MOJO:    return "micromojo";
        case MICRO_LANG_V:       return "microv";
        default:                 return "auto";
    }
}

void micro_compile(MicroLang lang, const char *src) {
    MicroBuf out;
    mb_init(&out);
    switch (lang) {
        case MICRO_LANG_PYTHON:  micro_python_to_c(src, &out); break;
        case MICRO_LANG_RUST:    micro_rust_to_c(src, &out); break;
        case MICRO_LANG_GO:      micro_go_to_c(src, &out); break;
        case MICRO_LANG_JS:      micro_js_to_c(src, &out); break;
        case MICRO_LANG_JAVA:    micro_java_to_c(src, &out); break;
        case MICRO_LANG_PHP:     micro_php_to_c(src, &out); break;
        case MICRO_LANG_BASIC:   micro_basic_to_c(src, &out); break;
        case MICRO_LANG_FORTH:   micro_forth_to_c(src, &out); break;
        case MICRO_LANG_JULIA:   micro_julia_to_c(src, &out); break;
        case MICRO_LANG_LUA:     micro_lua_to_c(src, &out); break;
        case MICRO_LANG_R:       micro_r_to_c(src, &out); break;
        case MICRO_LANG_FORTRAN: micro_fortran_to_c(src, &out); break;
        case MICRO_LANG_PASCAL:  micro_pascal_to_c(src, &out); break;
        case MICRO_LANG_CPP:     micro_cpp_to_c(src, &out); break;
        case MICRO_LANG_CSHARP:  micro_csharp_to_c(src, &out); break;
        case MICRO_LANG_VALA:    micro_vala_to_c(src, &out); break;
        case MICRO_LANG_ZIG:     micro_zig_to_c(src, &out); break;
        case MICRO_LANG_NIM:     micro_nim_to_c(src, &out); break;
        case MICRO_LANG_MATLAB:  micro_matlab_to_c(src, &out); break;
        case MICRO_LANG_CHAPEL:  micro_chapel_to_c(src, &out); break;
        case MICRO_LANG_ODIN:    micro_odin_to_c(src, &out); break;
        case MICRO_LANG_D:       micro_d_to_c(src, &out); break;
        case MICRO_LANG_ADA:     micro_ada_to_c(src, &out); break;
        case MICRO_LANG_MOJO:    micro_mojo_to_c(src, &out); break;
        case MICRO_LANG_V:       micro_v_to_c(src, &out); break;
        default:
            mb_free(&out);
            cf_compile_pipeline(src);
            return;
    }
    cf_compile_pipeline(out.data);
    mb_free(&out);
}
