/* ============================================================================
 * CFabric — Zero-Malloc C99 Preprocessor & Lexer
 * Handles:
 *   - Line and block comments, line continuations
 *   - #define (object-like macros), #undef, #ifdef/#ifndef/#if/#else/#endif
 *   - #include "local.h" and virtualized <stdint.h>/<math.h>/<stdio.h>/...
 *   - Full C99 tokenization into g_cf.tokens[MAX_TOKENS] with line tracking
 * ============================================================================ */
#include "cfabric_ir.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <fcntl.h>
#include <unistd.h>

typedef struct {
    char name[64];
    char body[256];
} MacroDef;

static MacroDef s_macros[MAX_MACROS];
static uint32_t s_macro_count;
static uint32_t s_pp_out_pos;
static uint8_t  s_vhdr_seen[16]; /* prevent duplicate virtual header injection */

/* Temporary static include file buffers (max depth 4 * 64KB = 256KB) */
#define MAX_INC_DEPTH 4
#define INC_BUF_SIZE  65536
static char s_inc_bufs[MAX_INC_DEPTH][INC_BUF_SIZE];

static void pp_emit_char(char c) {
    if (s_pp_out_pos + 1 >= SRC_BUF_SIZE) {
        cf_die(0, "preprocessed source exceeds %d bytes", SRC_BUF_SIZE);
    }
    g_cf.pp_buf[s_pp_out_pos++] = c;
}

static void pp_emit_str(const char *s) {
    while (*s) {
        pp_emit_char(*s++);
    }
}

static int find_macro(const char *name, size_t len) {
    for (uint32_t i = 0; i < s_macro_count; i++) {
        if (strlen(s_macros[i].name) == len && memcmp(s_macros[i].name, name, len) == 0) {
            return (int)i;
        }
    }
    return -1;
}

static void define_macro(const char *name, const char *body) {
    size_t nlen = strlen(name);
    if (nlen == 0 || nlen >= sizeof(s_macros[0].name)) return;
    int idx = find_macro(name, nlen);
    if (idx < 0) {
        if (s_macro_count >= MAX_MACROS) {
            cf_die(0, "too many #define macros (max %d)", MAX_MACROS);
        }
        idx = (int)s_macro_count++;
        memcpy(s_macros[idx].name, name, nlen + 1);
    }
    size_t blen = strlen(body);
    if (blen >= sizeof(s_macros[0].body)) blen = sizeof(s_macros[0].body) - 1;
    memcpy(s_macros[idx].body, body, blen);
    s_macros[idx].body[blen] = '\0';
}

static void undef_macro(const char *name) {
    int idx = find_macro(name, strlen(name));
    if (idx >= 0) {
        s_macros[idx] = s_macros[--s_macro_count];
    }
}

static void inject_virtual_header(const char *hdr) {
    if (strcmp(hdr, "stdint.h") == 0 || strcmp(hdr, "stddef.h") == 0 ||
        strcmp(hdr, "stdbool.h") == 0 || strcmp(hdr, "limits.h") == 0 ||
        strcmp(hdr, "inttypes.h") == 0) {
        if (!s_vhdr_seen[0]) {
            s_vhdr_seen[0] = 1;
            define_macro("INT8_MIN",   "(-128)");
            define_macro("INT8_MAX",   "127");
            define_macro("UINT8_MAX",  "255");
            define_macro("INT16_MIN",  "(-32768)");
            define_macro("INT16_MAX",  "32767");
            define_macro("UINT16_MAX", "65535");
            define_macro("INT32_MIN",  "(-2147483647 - 1)");
            define_macro("INT32_MAX",  "2147483647");
            define_macro("UINT32_MAX", "4294967295U");
            define_macro("INT64_MAX",  "9223372036854775807LL");
            define_macro("UINT64_MAX", "18446744073709551615ULL");
            define_macro("INT_MAX",    "2147483647");
            define_macro("INT_MIN",    "(-2147483647 - 1)");
            define_macro("CHAR_BIT",   "8");
        }
    } else if (strcmp(hdr, "math.h") == 0) {
        if (!s_vhdr_seen[1]) {
            s_vhdr_seen[1] = 1;
            define_macro("M_PI", "3.14159265358979323846");
            define_macro("M_E",  "2.71828182845904523536");
            pp_emit_str(
                "extern double sqrt(double);\n"
                "extern double fabs(double);\n"
                "extern double floor(double);\n"
                "extern double ceil(double);\n"
                "extern double sin(double);\n"
                "extern double cos(double);\n"
                "extern double tan(double);\n"
                "extern double asin(double);\n"
                "extern double acos(double);\n"
                "extern double atan(double);\n"
                "extern double atan2(double, double);\n"
                "extern double pow(double, double);\n"
                "extern double exp(double);\n"
                "extern double log(double);\n"
                "extern double log2(double);\n"
                "extern double log10(double);\n"
                "extern double fmod(double, double);\n"
                "extern float sqrtf(float);\n"
                "extern float fabsf(float);\n"
                "extern float floorf(float);\n"
                "extern float sinf(float);\n"
                "extern float cosf(float);\n"
                "extern float powf(float, float);\n"
            );
        }
    } else if (strcmp(hdr, "stdio.h") == 0) {
        if (!s_vhdr_seen[2]) {
            s_vhdr_seen[2] = 1;
            define_macro("EOF", "(-1)");
            define_macro("SEEK_SET", "0");
            define_macro("SEEK_CUR", "1");
            define_macro("SEEK_END", "2");
            pp_emit_str(
                "typedef void FILE;\n"
                "extern int printf(const char *, ...);\n"
                "extern int fprintf(void *, const char *, ...);\n"
                "extern int snprintf(char *, size_t, const char *, ...);\n"
                "extern int sprintf(char *, const char *, ...);\n"
                "extern int puts(const char *);\n"
                "extern int putchar(int);\n"
                "extern int getchar(void);\n"
                "extern void *fopen(const char *, const char *);\n"
                "extern size_t fread(void *, size_t, size_t, void *);\n"
                "extern size_t fwrite(const void *, size_t, size_t, void *);\n"
                "extern int fclose(void *);\n"
                "extern int fflush(void *);\n"
                "extern int fseek(void *, long, int);\n"
                "extern long ftell(void *);\n"
            );
        }
    } else if (strcmp(hdr, "stdlib.h") == 0) {
        if (!s_vhdr_seen[3]) {
            s_vhdr_seen[3] = 1;
            define_macro("EXIT_SUCCESS", "0");
            define_macro("EXIT_FAILURE", "1");
            pp_emit_str(
                "extern void *malloc(size_t);\n"
                "extern void *calloc(size_t, size_t);\n"
                "extern void *realloc(void *, size_t);\n"
                "extern void free(void *);\n"
                "extern int atoi(const char *);\n"
                "extern long atol(const char *);\n"
                "extern long long atoll(const char *);\n"
                "extern double atof(const char *);\n"
                "extern void exit(int);\n"
                "extern void abort(void);\n"
                "extern int rand(void);\n"
                "extern void srand(unsigned int);\n"
                "extern int abs(int);\n"
                "extern long long llabs(long long);\n"
            );
        }
    } else if (strcmp(hdr, "string.h") == 0) {
        if (!s_vhdr_seen[4]) {
            s_vhdr_seen[4] = 1;
            pp_emit_str(
                "extern void *memcpy(void *, const void *, size_t);\n"
                "extern void *memmove(void *, const void *, size_t);\n"
                "extern void *memset(void *, int, size_t);\n"
                "extern int memcmp(const void *, const void *, size_t);\n"
                "extern size_t strlen(const char *);\n"
                "extern int strcmp(const char *, const char *);\n"
                "extern int strncmp(const char *, const char *, size_t);\n"
                "extern char *strcpy(char *, const char *);\n"
                "extern char *strncpy(char *, const char *, size_t);\n"
            );
        }
    } else if (strcmp(hdr, "cfabric/mmio.h") == 0 || strcmp(hdr, "mmio.h") == 0) {
        /* Intrinsics recognized natively by c_synth.c */
    }
}

static bool is_ident_start(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}

static bool is_ident_char(char c) {
    return is_ident_start(c) || (c >= '0' && c <= '9');
}

/* Forward declaration for recursive #include "file.h" */
static void preprocess_text(const char *src, int depth);

static void expand_line_with_macros(const char *p, const char *end, int exp_depth) {
    while (p < end) {
        if (*p == '"' || *p == '\'') {
            char q = *p;
            pp_emit_char(*p++);
            while (p < end && *p != q) {
                if (*p == '\\' && p + 1 < end) {
                    pp_emit_char(*p++);
                }
                pp_emit_char(*p++);
            }
            if (p < end) pp_emit_char(*p++);
            continue;
        }
        if (is_ident_start(*p)) {
            const char *st = p;
            while (p < end && is_ident_char(*p)) p++;
            size_t len = (size_t)(p - st);
            int midx = (exp_depth < 8) ? find_macro(st, len) : -1;
            if (midx >= 0) {
                const char *body = s_macros[midx].body;
                expand_line_with_macros(body, body + strlen(body), exp_depth + 1);
            } else {
                for (size_t k = 0; k < len; k++) pp_emit_char(st[k]);
            }
            continue;
        }
        pp_emit_char(*p++);
    }
}

static bool eval_pp_if_cond(const char *p) {
    while (*p == ' ' || *p == '\t') p++;
    if (strncmp(p, "defined", 7) == 0 && !is_ident_char(p[7])) {
        p += 7;
        while (*p == ' ' || *p == '\t' || *p == '(') p++;
        const char *st = p;
        while (is_ident_char(*p)) p++;
        return find_macro(st, (size_t)(p - st)) >= 0;
    }
    if (*p == '!') {
        return !eval_pp_if_cond(p + 1);
    }
    if (is_ident_start(*p)) {
        const char *st = p;
        while (is_ident_char(*p)) p++;
        int idx = find_macro(st, (size_t)(p - st));
        if (idx < 0) return false;
        return strtoll(s_macros[idx].body, NULL, 0) != 0;
    }
    return strtoll(p, NULL, 0) != 0;
}

static void include_local_file(const char *fname, int depth, int line) {
    if (depth >= MAX_INC_DEPTH) {
        cf_die(line, "#include nesting depth exceeded (%d)", MAX_INC_DEPTH);
    }
    char path[512];
    int fd = -1;

    if (g_cf.base_dir[0] != '\0') {
        snprintf(path, sizeof(path), "%s/%s", g_cf.base_dir, fname);
        fd = open(path, O_RDONLY);
    }
    if (fd < 0) {
        fd = open(fname, O_RDONLY);
    }
    for (uint32_t i = 0; fd < 0 && i < g_cf.inc_dir_count; i++) {
        snprintf(path, sizeof(path), "%s/%s", g_cf.inc_dirs[i], fname);
        fd = open(path, O_RDONLY);
    }
    if (fd < 0) {
        cf_die(line, "cannot open included file \"%s\"", fname);
    }
    ssize_t n = read(fd, s_inc_bufs[depth], INC_BUF_SIZE - 1);
    close(fd);
    if (n < 0) n = 0;
    s_inc_bufs[depth][n] = '\0';
    preprocess_text(s_inc_bufs[depth], depth + 1);
}

static void preprocess_text(const char *src, int depth) {
    const char *p = src;
    int line = 1;
    int cond_stack[32];
    int cond_sp = 0;
    bool active = true;
    bool in_block_comment = false;

    while (*p) {
        /* Collect one logical line, stripping comments & preserving newlines */
        char line_buf[4096];
        size_t llen = 0;

        while (*p && *p != '\n') {
            if (in_block_comment) {
                if (p[0] == '*' && p[1] == '/') {
                    in_block_comment = false;
                    p += 2;
                    if (llen + 1 < sizeof(line_buf)) line_buf[llen++] = ' ';
                } else {
                    p++;
                }
                continue;
            }
            if (p[0] == '\\' && p[1] == '\n') {
                p += 2;
                line++;
                continue;
            }
            if (p[0] == '\\' && p[1] == '\r' && p[2] == '\n') {
                p += 3;
                line++;
                continue;
            }
            if (p[0] == '"' || p[0] == '\'') {
                char q = *p;
                if (llen + 1 < sizeof(line_buf)) line_buf[llen++] = *p++;
                while (*p && *p != '\n' && *p != q) {
                    if (*p == '\\' && p[1] && p[1] != '\n') {
                        if (llen + 1 < sizeof(line_buf)) line_buf[llen++] = *p++;
                    }
                    if (llen + 1 < sizeof(line_buf)) line_buf[llen++] = *p++;
                }
                if (*p == q) {
                    if (llen + 1 < sizeof(line_buf)) line_buf[llen++] = *p++;
                }
                continue;
            }
            if (p[0] == '/' && p[1] == '/') {
                while (*p && *p != '\n') p++;
                break;
            }
            if (p[0] == '/' && p[1] == '*') {
                in_block_comment = true;
                p += 2;
                if (llen + 1 < sizeof(line_buf)) line_buf[llen++] = ' ';
                continue;
            }
            if (llen + 1 < sizeof(line_buf)) line_buf[llen++] = *p;
            p++;
        }
        if (*p == '\n') {
            p++;
            line++;
        }
        line_buf[llen] = '\0';

        /* Trim leading whitespace to check for '#' directive */
        const char *q = line_buf;
        while (*q == ' ' || *q == '\t' || *q == '\r') q++;

        if (*q == '#') {
            q++;
            while (*q == ' ' || *q == '\t') q++;
            const char *kw = q;
            while (is_ident_char(*q)) q++;
            size_t klen = (size_t)(q - kw);
            while (*q == ' ' || *q == '\t') q++;

            if (klen == 5 && memcmp(kw, "ifdef", 5) == 0) {
                const char *id = q;
                while (is_ident_char(*q)) q++;
                bool ok = active && (find_macro(id, (size_t)(q - id)) >= 0);
                if (cond_sp < 32) cond_stack[cond_sp++] = (active ? 2 : 0) | (ok ? 1 : 0);
                active = ok;
            } else if (klen == 6 && memcmp(kw, "ifndef", 6) == 0) {
                const char *id = q;
                while (is_ident_char(*q)) q++;
                bool ok = active && (find_macro(id, (size_t)(q - id)) < 0);
                if (cond_sp < 32) cond_stack[cond_sp++] = (active ? 2 : 0) | (ok ? 1 : 0);
                active = ok;
            } else if (klen == 2 && memcmp(kw, "if", 2) == 0) {
                bool ok = active && eval_pp_if_cond(q);
                if (cond_sp < 32) cond_stack[cond_sp++] = (active ? 2 : 0) | (ok ? 1 : 0);
                active = ok;
            } else if (klen == 4 && memcmp(kw, "else", 4) == 0) {
                if (cond_sp > 0) {
                    int prev = cond_stack[cond_sp - 1];
                    bool parent_active = (prev & 2) != 0;
                    bool was_taken = (prev & 1) != 0;
                    active = parent_active && !was_taken;
                    cond_stack[cond_sp - 1] = (prev & 2) | (active ? 1 : 0);
                }
            } else if (klen == 5 && memcmp(kw, "endif", 5) == 0) {
                if (cond_sp > 0) {
                    int prev = cond_stack[--cond_sp];
                    active = (prev & 2) != 0;
                }
            } else if (active && klen == 6 && memcmp(kw, "define", 6) == 0) {
                const char *id = q;
                while (is_ident_char(*q)) q++;
                char mname[64];
                size_t ml = (size_t)(q - id);
                if (ml >= sizeof(mname)) ml = sizeof(mname) - 1;
                memcpy(mname, id, ml);
                mname[ml] = '\0';
                /* Skip function-like macro params unsupported warning cleanly */
                if (*q != '(') {
                    while (*q == ' ' || *q == '\t') q++;
                    /* Trim trailing whitespace */
                    char mbody[256];
                    size_t bl = strlen(q);
                    while (bl > 0 && (q[bl - 1] == ' ' || q[bl - 1] == '\t' || q[bl - 1] == '\r')) bl--;
                    if (bl >= sizeof(mbody)) bl = sizeof(mbody) - 1;
                    memcpy(mbody, q, bl);
                    mbody[bl] = '\0';
                    define_macro(mname, mbody);
                }
            } else if (active && klen == 5 && memcmp(kw, "undef", 5) == 0) {
                const char *id = q;
                while (is_ident_char(*q)) q++;
                char mname[64];
                size_t ml = (size_t)(q - id);
                if (ml >= sizeof(mname)) ml = sizeof(mname) - 1;
                memcpy(mname, id, ml);
                mname[ml] = '\0';
                undef_macro(mname);
            } else if (active && klen == 7 && memcmp(kw, "include", 7) == 0) {
                if (*q == '<') {
                    q++;
                    const char *st = q;
                    while (*q && *q != '>') q++;
                    char hdr[128];
                    size_t hl = (size_t)(q - st);
                    if (hl >= sizeof(hdr)) hl = sizeof(hdr) - 1;
                    memcpy(hdr, st, hl);
                    hdr[hl] = '\0';
                    inject_virtual_header(hdr);
                } else if (*q == '"') {
                    q++;
                    const char *st = q;
                    while (*q && *q != '"') q++;
                    char fname[256];
                    size_t fl = (size_t)(q - st);
                    if (fl >= sizeof(fname)) fl = sizeof(fname) - 1;
                    memcpy(fname, st, fl);
                    fname[fl] = '\0';
                    include_local_file(fname, depth, line - 1);
                }
            }
            /* Emit blank line to preserve line numbers */
            pp_emit_char('\n');
            continue;
        }

        if (active) {
            expand_line_with_macros(line_buf, line_buf + llen, 0);
        }
        pp_emit_char('\n');
    }
}

/* ============================================================================
 * C99 Tokenizer
 * ============================================================================ */
static void emit_tok(uint16_t kind, uint16_t len, uint32_t line, int64_t val) {
    if (g_cf.tok_count >= MAX_TOKENS) {
        cf_die((int)line, "token table overflow (max %d)", MAX_TOKENS);
    }
    Token *t = &g_cf.tokens[g_cf.tok_count++];
    t->kind = kind;
    t->len  = len;
    t->line = line;
    t->val  = val;
}

static uint16_t lookup_keyword(const char *s, size_t len) {
    switch (len) {
    case 2:
        if (memcmp(s, "if", 2) == 0) return TOK_KW_IF;
        if (memcmp(s, "do", 2) == 0) return TOK_KW_DO;
        break;
    case 3:
        if (memcmp(s, "int", 3) == 0) return TOK_KW_INT;
        if (memcmp(s, "for", 3) == 0) return TOK_KW_FOR;
        break;
    case 4:
        if (memcmp(s, "void", 4) == 0) return TOK_KW_VOID;
        if (memcmp(s, "char", 4) == 0) return TOK_KW_CHAR;
        if (memcmp(s, "long", 4) == 0) return TOK_KW_LONG;
        if (memcmp(s, "bool", 4) == 0) return TOK_KW_BOOL;
        if (memcmp(s, "else", 4) == 0) return TOK_KW_ELSE;
        if (memcmp(s, "case", 4) == 0) return TOK_KW_CASE;
        if (memcmp(s, "enum", 4) == 0) return TOK_KW_ENUM;
        if (memcmp(s, "true", 4) == 0) return TOK_KW_TRUE;
        if (memcmp(s, "NULL", 4) == 0) return TOK_KW_NULL;
        break;
    case 5:
        if (memcmp(s, "short", 5) == 0) return TOK_KW_SHORT;
        if (memcmp(s, "float", 5) == 0) return TOK_KW_FLOAT;
        if (memcmp(s, "const", 5) == 0) return TOK_KW_CONST;
        if (memcmp(s, "while", 5) == 0) return TOK_KW_WHILE;
        if (memcmp(s, "break", 5) == 0) return TOK_KW_BREAK;
        if (memcmp(s, "false", 5) == 0) return TOK_KW_FALSE;
        if (memcmp(s, "_Bool", 5) == 0) return TOK_KW_BOOL;
        break;
    case 6:
        if (memcmp(s, "double", 6) == 0) return TOK_KW_DOUBLE;
        if (memcmp(s, "signed", 6) == 0) return TOK_KW_SIGNED;
        if (memcmp(s, "struct", 6) == 0) return TOK_KW_STRUCT;
        if (memcmp(s, "static", 6) == 0) return TOK_KW_STATIC;
        if (memcmp(s, "extern", 6) == 0) return TOK_KW_EXTERN;
        if (memcmp(s, "inline", 6) == 0) return TOK_KW_INLINE;
        if (memcmp(s, "return", 6) == 0) return TOK_KW_RETURN;
        if (memcmp(s, "switch", 6) == 0) return TOK_KW_SWITCH;
        if (memcmp(s, "sizeof", 6) == 0) return TOK_KW_SIZEOF;
        break;
    case 7:
        if (memcmp(s, "typedef", 7) == 0) return TOK_KW_TYPEDEF;
        if (memcmp(s, "default", 7) == 0) return TOK_KW_DEFAULT;
        break;
    case 8:
        if (memcmp(s, "unsigned", 8) == 0) return TOK_KW_UNSIGNED;
        if (memcmp(s, "continue", 8) == 0) return TOK_KW_CONTINUE;
        if (memcmp(s, "restrict", 8) == 0) return TOK_KW_RESTRICT;
        if (memcmp(s, "volatile", 8) == 0) return TOK_KW_VOLATILE;
        break;
    }
    return TOK_IDENT;
}

static int parse_escape(const char **pp, uint32_t line) {
    const char *p = *pp;
    char c = *p++;
    int val = 0;
    switch (c) {
    case 'n':  val = '\n'; break;
    case 'r':  val = '\r'; break;
    case 't':  val = '\t'; break;
    case '0':  val = '\0'; break;
    case '\\': val = '\\'; break;
    case '\'': val = '\''; break;
    case '"':  val = '"';  break;
    case 'a':  val = '\a'; break;
    case 'b':  val = '\b'; break;
    case 'f':  val = '\f'; break;
    case 'v':  val = '\v'; break;
    case 'x': {
        while (isxdigit((unsigned char)*p)) {
            int d = (*p >= '0' && *p <= '9') ? (*p - '0') :
                    (*p >= 'a' && *p <= 'f') ? (*p - 'a' + 10) : (*p - 'A' + 10);
            val = (val << 4) | d;
            p++;
        }
        break;
    }
    default:
        if (c >= '0' && c <= '7') {
            val = c - '0';
            for (int k = 0; k < 2 && *p >= '0' && *p <= '7'; k++) {
                val = (val << 3) | (*p++ - '0');
            }
        } else {
            cf_die((int)line, "invalid escape sequence \\%c", c);
        }
        break;
    }
    *pp = p;
    return val;
}

void cf_lex_and_preprocess(const char *src) {
    s_macro_count = 0;
    s_pp_out_pos  = 0;
    memset(s_vhdr_seen, 0, sizeof(s_vhdr_seen));
    g_cf.tok_count = 0;
    g_cf.str_used  = 0;

    /* Built-in target identification macros */
    define_macro("__CFABRIC__", "1");
    if (g_cf.target_arch == ARCH_ARM64) {
        define_macro("__aarch64__", "1");
    } else {
        define_macro("__x86_64__", "1");
    }
    for (uint32_t i = 0; i < g_cf.cli_def_count; i++) {
        define_macro(g_cf.cli_defs_name[i], g_cf.cli_defs_val[i]);
    }

    preprocess_text(src, 0);
    g_cf.pp_buf[s_pp_out_pos] = '\0';
    g_cf.pp_len = s_pp_out_pos;

    /* Tokenize g_cf.pp_buf */
    const char *base = g_cf.pp_buf;
    const char *p    = base;
    uint32_t line    = 1;

    while (*p) {
        if (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\v' || *p == '\f') {
            p++;
            continue;
        }
        if (*p == '\n') {
            line++;
            p++;
            continue;
        }

        /* Identifiers & Keywords */
        if (is_ident_start(*p)) {
            const char *st = p;
            while (is_ident_char(*p)) p++;
            size_t len = (size_t)(p - st);
            uint16_t kw = lookup_keyword(st, len);
            emit_tok(kw, (uint16_t)len, line, (int64_t)(st - base));
            continue;
        }

        /* Numeric literals (int or float) */
        if (isdigit((unsigned char)*p) || (*p == '.' && isdigit((unsigned char)p[1]))) {
            const char *st = p;
            bool is_float = false;
            if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) {
                p += 2;
                while (isxdigit((unsigned char)*p)) p++;
            } else if (p[0] == '0' && (p[1] == 'b' || p[1] == 'B')) {
                p += 2;
                while (*p == '0' || *p == '1') p++;
            } else {
                while (isdigit((unsigned char)*p)) p++;
                if (*p == '.') {
                    is_float = true;
                    p++;
                    while (isdigit((unsigned char)*p)) p++;
                }
                if (*p == 'e' || *p == 'E') {
                    is_float = true;
                    p++;
                    if (*p == '+' || *p == '-') p++;
                    while (isdigit((unsigned char)*p)) p++;
                }
            }
            if (is_float) {
                uint16_t is_f32 = 0;
                double dv = strtod(st, NULL);
                if (*p == 'f' || *p == 'F') {
                    is_f32 = 1;
                    p++;
                } else if (*p == 'l' || *p == 'L') {
                    p++;
                }
                int64_t bits = 0;
                memcpy(&bits, &dv, sizeof(double));
                emit_tok(TOK_FLOAT, is_f32, line, bits);
            } else {
                uint64_t uv = 0;
                if (st[0] == '0' && (st[1] == 'b' || st[1] == 'B')) {
                    for (const char *q = st + 2; q < p; q++) {
                        uv = (uv << 1) | (uint64_t)(*q - '0');
                    }
                } else {
                    uv = strtoull(st, NULL, 0);
                }
                uint16_t sfx = 0;
                while (*p == 'u' || *p == 'U' || *p == 'l' || *p == 'L') {
                    if (*p == 'u' || *p == 'U') sfx |= 1;
                    if (*p == 'l' || *p == 'L') sfx |= 2;
                    p++;
                }
                emit_tok(TOK_INT, sfx, line, (int64_t)uv);
            }
            continue;
        }

        /* Character literal */
        if (*p == '\'') {
            p++;
            int val = 0;
            if (*p == '\\') {
                p++;
                val = parse_escape(&p, line);
            } else if (*p) {
                val = (unsigned char)*p++;
            }
            if (*p != '\'') {
                cf_die((int)line, "unterminated character literal");
            }
            p++;
            emit_tok(TOK_CHAR, 1, line, (int64_t)val);
            continue;
        }

        /* String literal (automatically concatenates adjacent "..." "...") */
        if (*p == '"') {
            uint32_t off = g_cf.str_used;
            while (*p == '"') {
                p++;
                while (*p && *p != '"') {
                    int ch;
                    if (*p == '\\') {
                        p++;
                        ch = parse_escape(&p, line);
                    } else {
                        if (*p == '\n') line++;
                        ch = (unsigned char)*p++;
                    }
                    if (g_cf.str_used + 2 >= STR_POOL_SIZE) {
                        cf_die((int)line, "string literal pool overflow");
                    }
                    g_cf.str_pool[g_cf.str_used++] = (char)ch;
                }
                if (*p != '"') {
                    cf_die((int)line, "unterminated string literal");
                }
                p++;
                /* Skip whitespace to check for adjacent string literal */
                const char *look = p;
                uint32_t look_line = line;
                while (*look == ' ' || *look == '\t' || *look == '\r' || *look == '\n') {
                    if (*look == '\n') look_line++;
                    look++;
                }
                if (*look == '"') {
                    p = look;
                    line = look_line;
                }
            }
            uint32_t slen = g_cf.str_used - off;
            g_cf.str_pool[g_cf.str_used++] = '\0';
            emit_tok(TOK_STR, (uint16_t)slen, line, (int64_t)off);
            continue;
        }

        /* 3-char operators */
        if (p[0] == '.' && p[1] == '.' && p[2] == '.') { emit_tok(TOK_ELLIPSIS, 3, line, 0); p += 3; continue; }
        if (p[0] == '<' && p[1] == '<' && p[2] == '=') { emit_tok(TOK_LSHIFTEQ, 3, line, 0); p += 3; continue; }
        if (p[0] == '>' && p[1] == '>' && p[2] == '=') { emit_tok(TOK_RSHIFTEQ, 3, line, 0); p += 3; continue; }

        /* 2-char operators */
        if (p[0] == '-' && p[1] == '>') { emit_tok(TOK_ARROW,     2, line, 0); p += 2; continue; }
        if (p[0] == '+' && p[1] == '+') { emit_tok(TOK_INC,       2, line, 0); p += 2; continue; }
        if (p[0] == '-' && p[1] == '-') { emit_tok(TOK_DEC,       2, line, 0); p += 2; continue; }
        if (p[0] == '<' && p[1] == '<') { emit_tok(TOK_LSHIFT,    2, line, 0); p += 2; continue; }
        if (p[0] == '>' && p[1] == '>') { emit_tok(TOK_RSHIFT,    2, line, 0); p += 2; continue; }
        if (p[0] == '<' && p[1] == '=') { emit_tok(TOK_LE,        2, line, 0); p += 2; continue; }
        if (p[0] == '>' && p[1] == '=') { emit_tok(TOK_GE,        2, line, 0); p += 2; continue; }
        if (p[0] == '=' && p[1] == '=') { emit_tok(TOK_EQ,        2, line, 0); p += 2; continue; }
        if (p[0] == '!' && p[1] == '=') { emit_tok(TOK_NE,        2, line, 0); p += 2; continue; }
        if (p[0] == '&' && p[1] == '&') { emit_tok(TOK_LAND,      2, line, 0); p += 2; continue; }
        if (p[0] == '|' && p[1] == '|') { emit_tok(TOK_LOR,       2, line, 0); p += 2; continue; }
        if (p[0] == '+' && p[1] == '=') { emit_tok(TOK_PLUSEQ,    2, line, 0); p += 2; continue; }
        if (p[0] == '-' && p[1] == '=') { emit_tok(TOK_MINUSEQ,   2, line, 0); p += 2; continue; }
        if (p[0] == '*' && p[1] == '=') { emit_tok(TOK_STAREQ,    2, line, 0); p += 2; continue; }
        if (p[0] == '/' && p[1] == '=') { emit_tok(TOK_SLASHEQ,   2, line, 0); p += 2; continue; }
        if (p[0] == '%' && p[1] == '=') { emit_tok(TOK_PERCENTEQ, 2, line, 0); p += 2; continue; }
        if (p[0] == '&' && p[1] == '=') { emit_tok(TOK_AMPEQ,     2, line, 0); p += 2; continue; }
        if (p[0] == '|' && p[1] == '=') { emit_tok(TOK_PIPEEQ,    2, line, 0); p += 2; continue; }
        if (p[0] == '^' && p[1] == '=') { emit_tok(TOK_CARETEQ,   2, line, 0); p += 2; continue; }

        /* 1-char punctuation & operators */
        char c = *p++;
        switch (c) {
        case '(': emit_tok(TOK_LPAREN,  1, line, 0); break;
        case ')': emit_tok(TOK_RPAREN,  1, line, 0); break;
        case '{': emit_tok(TOK_LBRACE,  1, line, 0); break;
        case '}': emit_tok(TOK_RBRACE,  1, line, 0); break;
        case '[': emit_tok(TOK_LBRACK,  1, line, 0); break;
        case ']': emit_tok(TOK_RBRACK,  1, line, 0); break;
        case ';': emit_tok(TOK_SEMI,    1, line, 0); break;
        case ',': emit_tok(TOK_COMMA,   1, line, 0); break;
        case '.': emit_tok(TOK_DOT,     1, line, 0); break;
        case ':': emit_tok(TOK_COLON,   1, line, 0); break;
        case '?': emit_tok(TOK_QUEST,   1, line, 0); break;
        case '+': emit_tok(TOK_PLUS,    1, line, 0); break;
        case '-': emit_tok(TOK_MINUS,   1, line, 0); break;
        case '*': emit_tok(TOK_STAR,    1, line, 0); break;
        case '/': emit_tok(TOK_SLASH,   1, line, 0); break;
        case '%': emit_tok(TOK_PERCENT, 1, line, 0); break;
        case '&': emit_tok(TOK_AMP,     1, line, 0); break;
        case '|': emit_tok(TOK_PIPE,    1, line, 0); break;
        case '^': emit_tok(TOK_CARET,   1, line, 0); break;
        case '~': emit_tok(TOK_TILDE,   1, line, 0); break;
        case '!': emit_tok(TOK_BANG,    1, line, 0); break;
        case '=': emit_tok(TOK_ASSIGN,  1, line, 0); break;
        case '<': emit_tok(TOK_LT,      1, line, 0); break;
        case '>': emit_tok(TOK_GT,      1, line, 0); break;
        default:
            cf_die((int)line, "unexpected character '%c' (0x%02x)", c, (unsigned char)c);
        }
    }

    emit_tok(TOK_EOF, 0, line, 0);
}
