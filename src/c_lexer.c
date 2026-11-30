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
#include <sys/stat.h>

#define MAX_MACRO_PARAMS 16

typedef struct {
    char     name[64];
    uint8_t  name_len;
    uint32_t body_off;  /* into s_macro_pool */
    uint32_t body_len;
    char     params[MAX_MACRO_PARAMS][32];
    int8_t   num_params; /* -1 = object-like, 0..16 = function-like */
} MacroDef;

/* Macro bodies live in one pool instead of a fixed 512-byte slot each: real
 * headers carry multi-line string tables (Doom's E3TEXT is ~650 bytes) and a
 * truncated body is a silent miscompile, not an error. */
#define MACRO_POOL_SIZE (512 * 1024)
static char     s_macro_pool[MACRO_POOL_SIZE];
static uint32_t s_macro_pool_used;
static MacroDef s_macros[MAX_MACROS];
static uint32_t s_macro_count;

/* Open hash index over s_macros.  `find_macro` is called for every identifier
 * in the source, so a linear scan is O(identifiers x macros): with Doom's ~1000
 * headers macros that was most of the compile time.  Chains are index+1 (0 =
 * empty) so the tables stay zero-initialised. */
#define MACRO_HASH_SIZE 4096u
static int32_t s_macro_head[MACRO_HASH_SIZE];
static int32_t s_macro_next[MAX_MACROS];

static uint32_t macro_hash(const char *name, size_t len) {
    uint32_t h = 2166136261u;                 /* FNV-1a */
    for (size_t i = 0; i < len; i++) {
        h ^= (uint8_t)name[i];
        h *= 16777619u;
    }
    return h & (MACRO_HASH_SIZE - 1u);
}

static void macro_index_insert(uint32_t idx) {
    uint32_t b = macro_hash(s_macros[idx].name, s_macros[idx].name_len);
    s_macro_next[idx] = s_macro_head[b];
    s_macro_head[b] = (int32_t)idx + 1;
}
static uint32_t s_pp_out_pos;
static uint8_t  s_vhdr_seen[24]; /* prevent duplicate virtual header injection */

/* ---- pp_buf line -> original source line ----------------------------------
 * The preprocessor inlines #include bodies and virtual <stdio.h>-style headers
 * straight into pp_buf, so counting newlines in pp_buf -- which is all the
 * tokenizer did -- drifts from the real source line by the length of everything
 * inlined ahead of it: an error on line 2 of a file that includes <stdio.h>
 * reported "line 31", and one after a 40-line local header reported "line 43".
 *
 * The mapping is piecewise slope-1 (inside one file both counters advance
 * together) with jumps only at include boundaries and directives that swallow
 * source lines without emitting matching newlines.  So a checkpoint is recorded
 * whenever `src_line - pp_line` changes, and the tokenizer -- which walks
 * pp_buf strictly forward -- advances an index through them in O(1).
 * If the table fills we stop recording and diagnostics fall back to the old
 * pp-relative number rather than truncating the map. */
#define LINE_MAP_MAX 65536
static struct { uint32_t pp_line; int32_t delta; } s_line_map[LINE_MAP_MAX];
static uint32_t s_line_map_n;
static uint32_t s_pp_line;   /* newlines written into pp_buf so far */

/* Temporary static include file buffers (12 * 256KB = 3MB) */
#define MAX_INC_DEPTH 12
#define INC_BUF_SIZE  262144
static char s_inc_bufs[MAX_INC_DEPTH][INC_BUF_SIZE];

/* ---- Included-file text cache ---------------------------------------------
 * Doom's 82 translation units include the same ~40 headers, so a link run reads
 * the same small file 3,608 times: 37 ms of the 80 ms lex phase, all of it
 * open()/read()/close().  The text is kept and revalidated against (mtime, size)
 * from stat(), so editing a header between compiles is still picked up even in a
 * long-lived process.  There is no eviction: once the arena is full, further
 * files are just read the old way -- slower, never wrong. */
#define INC_CACHE_FILES 192
#define INC_CACHE_ARENA (2u * 1024u * 1024u)

typedef struct {
    char     path[512];
    int64_t  mtime_ns;
    int64_t  size;
    uint32_t off;
} IncCacheFile;

static IncCacheFile s_inc_cache[INC_CACHE_FILES];
static uint32_t     s_inc_cache_count;
static char         s_inc_cache_arena[INC_CACHE_ARENA];
static uint32_t     s_inc_cache_used;

static int64_t inc_mtime_ns(const struct stat *st) {
#if defined(__APPLE__)
    return (int64_t)st->st_mtimespec.tv_sec * 1000000000 + st->st_mtimespec.tv_nsec;
#else
    return (int64_t)st->st_mtim.tv_sec * 1000000000 + st->st_mtim.tv_nsec;
#endif
}

static void pp_emit_char(char c) {
    if (s_pp_out_pos + 1 >= SRC_BUF_SIZE) {
        cf_die(0, "preprocessed source exceeds %d bytes", SRC_BUF_SIZE);
    }
    g_cf.pp_buf[s_pp_out_pos++] = c;
    if (c == '\n') s_pp_line++;
}

static void pp_emit_str(const char *s) {
    while (*s) {
        pp_emit_char(*s++);
    }
}

static int find_macro(const char *name, size_t len) {
    if (len == 0 || len >= sizeof(s_macros[0].name)) return -1;
    for (int32_t e = s_macro_head[macro_hash(name, len)]; e; e = s_macro_next[e - 1]) {
        const MacroDef *m = &s_macros[e - 1];
        if (m->name_len == len && memcmp(m->name, name, len) == 0) return e - 1;
    }
    return -1;
}

static void define_macro_fn(const char *name, const char *body,
                            const char params[][32], int nparams) {
    size_t nlen = strlen(name);
    if (nlen == 0) return;
    /* A name too long for the table used to make define_macro_fn() return
     * silently: the macro was simply never defined and every later use of it
     * surfaced as "undeclared identifier" far from the #define. */
    if (nlen >= sizeof(s_macros[0].name))
        cf_die(0, "macro name too long (%u bytes, max %u)",
               (unsigned)nlen, (unsigned)sizeof(s_macros[0].name) - 1);
    int idx = find_macro(name, nlen);
    if (idx < 0) {
        if (s_macro_count >= MAX_MACROS) {
            cf_die(0, "too many #define macros (max %d)", MAX_MACROS);
        }
        idx = (int)s_macro_count++;
        memcpy(s_macros[idx].name, name, nlen + 1);
        s_macros[idx].name_len = (uint8_t)nlen;
        macro_index_insert((uint32_t)idx);
    }
    size_t blen = strlen(body);
    if (s_macro_pool_used + blen + 1 >= MACRO_POOL_SIZE) {
        cf_die(0, "macro body pool overflow (%u bytes) while defining '%s'",
               (unsigned)MACRO_POOL_SIZE, name);
    }
    s_macros[idx].body_off = s_macro_pool_used;
    s_macros[idx].body_len = (uint32_t)blen;
    memcpy(s_macro_pool + s_macro_pool_used, body, blen);
    s_macro_pool[s_macro_pool_used + blen] = '\0';
    s_macro_pool_used += (uint32_t)blen + 1;
    s_macros[idx].num_params = (int8_t)nparams;
    for (int i = 0; i < nparams && i < MAX_MACRO_PARAMS; i++) {
        strncpy(s_macros[idx].params[i], params[i], 31);
        s_macros[idx].params[i][31] = '\0';
    }
}

static void define_macro(const char *name, const char *body) {
    define_macro_fn(name, body, NULL, -1);
}

static void macro_index_unlink(uint32_t idx) {
    uint32_t b = macro_hash(s_macros[idx].name, s_macros[idx].name_len);
    int32_t *p = &s_macro_head[b];
    while (*p && *p != (int32_t)idx + 1) p = &s_macro_next[*p - 1];
    if (*p) *p = s_macro_next[idx];
}

static void undef_macro(const char *name) {
    int idx = find_macro(name, strlen(name));
    if (idx < 0) return;
    uint32_t last = --s_macro_count;
    macro_index_unlink((uint32_t)idx);
    if ((uint32_t)idx != last) {
        /* swap-remove: move the last entry into the hole and re-index it */
        s_macros[idx] = s_macros[last];
        macro_index_unlink(last);
        macro_index_insert((uint32_t)idx);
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
            define_macro("INT64_MIN",  "(-9223372036854775807LL - 1)");
            define_macro("UINT64_MAX", "18446744073709551615ULL");
            define_macro("INT_MAX",    "2147483647");
            define_macro("INT_MIN",    "(-2147483647 - 1)");
            define_macro("CHAR_BIT",   "8");
            define_macro("CHAR_MIN",   "(-128)");
            define_macro("CHAR_MAX",   "127");
            define_macro("SCHAR_MIN",  "(-128)");
            define_macro("SCHAR_MAX",  "127");
            define_macro("UCHAR_MAX",  "255");
            define_macro("SHRT_MIN",   "(-32768)");
            define_macro("SHRT_MAX",   "32767");
            define_macro("USHRT_MAX",  "65535");
            define_macro("LONG_MIN",   "(-9223372036854775807L - 1)");
            define_macro("LONG_MAX",   "9223372036854775807L");
            define_macro("ULONG_MAX",  "18446744073709551615UL");
            define_macro("SIZE_MAX",   "18446744073709551615ULL");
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
                "extern int fputs(const char *, void *);\n"
                "extern int putchar(int);\n"
                "extern int getchar(void);\n"
                "extern int fputc(int, void *);\n"
                "extern int fgetc(void *);\n"
                "extern int feof(void *);\n"
                "extern int ungetc(int, void *);\n"
                "extern void *fopen(const char *, const char *);\n"
                "extern size_t fread(void *, size_t, size_t, void *);\n"
                "extern size_t fwrite(const void *, size_t, size_t, void *);\n"
                "extern int fclose(void *);\n"
                "extern int fflush(void *);\n"
                "extern int fseek(void *, long, int);\n"
                "extern long ftell(void *);\n"
                "extern int remove(const char *);\n"
                "extern int rename(const char *, const char *);\n"
                "extern int sscanf(const char *, const char *, ...);\n"
                "extern int vsnprintf(char *, size_t, const char *, va_list);\n"
                "extern int vsprintf(char *, const char *, va_list);\n"
                "extern int vfprintf(void *, const char *, va_list);\n"
                "extern int vprintf(const char *, va_list);\n"
                /* Resolved through dlsym as *variables*: the value loaded is
                 * the host's FILE*, which is what fprintf() wants. */
                "extern void *stdout;\n"
                "extern void *stderr;\n"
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
                "extern char *getenv(const char *);\n"
                "extern int atoi(const char *);\n"
                "extern long atol(const char *);\n"
                "extern long long atoll(const char *);\n"
                "extern double atof(const char *);\n"
                /* The strto* family: same job as ato*, but they report where the
                   number ended and (for strtol/strtoull) take a base. */
                "extern long strtol(const char *, char **, int);\n"
                "extern long long strtoll(const char *, char **, int);\n"
                "extern unsigned long long strtoull(const char *, char **, int);\n"
                "extern double strtod(const char *, char **);\n"
                "extern void exit(int);\n"
                "extern void abort(void);\n"
                "extern int rand(void);\n"
                "extern void srand(unsigned int);\n"
                "extern int abs(int);\n"
                "extern long long llabs(long long);\n"
                "extern void qsort(void *, size_t, size_t, int (*)(const void *, const void *));\n"
                "extern int system(const char *);\n"
                "extern int mkdir(const char *, unsigned int);\n"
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
                "extern void *memchr(const void *, int, size_t);\n"
                "extern size_t strlen(const char *);\n"
                "extern int strcmp(const char *, const char *);\n"
                "extern int strncmp(const char *, const char *, size_t);\n"
                "extern char *strcpy(char *, const char *);\n"
                "extern char *strncpy(char *, const char *, size_t);\n"
                "extern char *strcat(char *, const char *);\n"
                "extern char *strchr(const char *, int);\n"
                "extern char *strrchr(const char *, int);\n"
                "extern char *strstr(const char *, const char *);\n"
                "extern size_t strcspn(const char *, const char *);\n"
                "extern size_t strspn(const char *, const char *);\n"
                "extern char *strpbrk(const char *, const char *);\n"
                "extern char *strncat(char *, const char *, size_t);\n"
                "extern char *strdup(const char *);\n"
                "extern int strcasecmp(const char *, const char *);\n"
                "extern int strncasecmp(const char *, const char *, size_t);\n"
            );
        }
    } else if (strcmp(hdr, "errno.h") == 0) {
        if (!s_vhdr_seen[7]) {
            s_vhdr_seen[7] = 1;
            define_macro("ENOENT", "2");
            define_macro("EINTR",  "4");
            define_macro("EACCES", "13");
            define_macro("EEXIST", "17");
            define_macro("ENOTDIR","20");
            define_macro("EISDIR", "21");
            define_macro("ENOSPC", "28");
#ifdef __APPLE__
            /* errno is (*__error()) on Darwin: the accessor is the portable
             * thing to declare, and the symbol itself is not linkable there. */
            pp_emit_str(
                "extern int errno;\n"
                "extern int *__error(void);\n"
            );
#else
            pp_emit_str("extern int errno;\n");
#endif
        }
    } else if (strcmp(hdr, "ctype.h") == 0) {
        if (!s_vhdr_seen[6]) {
            s_vhdr_seen[6] = 1;
            pp_emit_str(
                "extern int isalnum(int);\n"
                "extern int isalpha(int);\n"
                "extern int iscntrl(int);\n"
                "extern int isdigit(int);\n"
                "extern int isgraph(int);\n"
                "extern int islower(int);\n"
                "extern int isprint(int);\n"
                "extern int ispunct(int);\n"
                "extern int isspace(int);\n"
                "extern int isupper(int);\n"
                "extern int isxdigit(int);\n"
                "extern int tolower(int);\n"
                "extern int toupper(int);\n"
            );
        }
    } else if (strcmp(hdr, "time.h") == 0) {
        if (!s_vhdr_seen[5]) {
            s_vhdr_seen[5] = 1;
#ifdef __APPLE__
            define_macro("CLOCK_REALTIME",  "0");
            define_macro("CLOCK_MONOTONIC", "6");
#else
            define_macro("CLOCK_REALTIME",  "0");
            define_macro("CLOCK_MONOTONIC", "1");
#endif
            pp_emit_str(
                "typedef long time_t;\n"
                "struct timespec { long tv_sec; long tv_nsec; };\n"
                "extern int clock_gettime(int, struct timespec *);\n"
                "extern time_t time(time_t *);\n"
            );
        }
    } else if (strcmp(hdr, "cfabric/mmio.h") == 0 || strcmp(hdr, "mmio.h") == 0) {
        /* Intrinsics recognized natively by c_synth.c */

    /* ---- Hosted / POSIX surface ------------------------------------------
     * Only real host symbols are declared, and every constant is taken from the
     * platform headers rather than remembered: these files describe an ABI, and
     * a wrong `struct stat` layout or mutex initialiser is silent corruption,
     * not a compile error.  Measured on macOS/ARM64: sizeof(jmp_buf)=192,
     * sizeof(pthread_mutex_t)=64, sizeof(struct stat)=144, st_size at 96.
     *
     * On a target with no host libc (wasm, --bare-metal, Verilog) these resolve
     * to nothing, and the emit stage reports
     * `unresolved external symbol 'X' (not available for this target)`. */
    } else if (strcmp(hdr, "unistd.h") == 0) {
        if (!s_vhdr_seen[8]) {
            s_vhdr_seen[8] = 1;
            define_macro("STDIN_FILENO",  "0");
            define_macro("STDOUT_FILENO", "1");
            define_macro("STDERR_FILENO", "2");
#ifdef __APPLE__
            define_macro("_SC_NPROCESSORS_ONLN", "58");
#else
            define_macro("_SC_NPROCESSORS_ONLN", "84");
#endif
            pp_emit_str(
                "typedef long ssize_t;\n"
                "typedef long off_t;\n"
                "extern ssize_t read(int, void *, size_t);\n"
                "extern ssize_t write(int, const void *, size_t);\n"
                "extern int close(int);\n"
                "extern long sysconf(int);\n"
                "extern int isatty(int);\n"
                "extern int unlink(const char *);\n"
                "extern int usleep(unsigned int);\n"
                "extern int getpid(void);\n"
            );
#ifdef __APPLE__
            /* Reached by a CFabric-compiled runtime.c, which has no <__APPLE__>
             * and so cannot include <libkern/OSCacheControl.h> itself.  Darwin's
             * symbol, declared only when CFabric was built there. */
            pp_emit_str("extern void sys_icache_invalidate(void *, size_t);\n");
#endif
        }
    } else if (strcmp(hdr, "fcntl.h") == 0) {
        if (!s_vhdr_seen[9]) {
            s_vhdr_seen[9] = 1;
            define_macro("O_RDONLY", "0");
            define_macro("O_WRONLY", "1");
            define_macro("O_RDWR",   "2");
#ifdef __APPLE__
            define_macro("O_CREAT",  "512");
            define_macro("O_TRUNC",  "1024");
            define_macro("O_APPEND", "8");
            define_macro("O_EXCL",   "2048");
#else
            define_macro("O_CREAT",  "64");
            define_macro("O_TRUNC",  "512");
            define_macro("O_APPEND", "1024");
            define_macro("O_EXCL",   "128");
#endif
            pp_emit_str("extern int open(const char *, int, ...);\n");
        }
    } else if (strcmp(hdr, "sys/stat.h") == 0) {
        if (!s_vhdr_seen[10]) {
            s_vhdr_seen[10] = 1;
#ifdef __APPLE__
            /* Darwin's layout field for field: st_size must land on byte 96.
             * timespec is declared here because <sys/stat.h> uses it and a file
             * may include this header without <time.h> first (an undeclared tag
             * is auto-created empty, which then has no tv_sec). */
            pp_emit_str(
                "struct timespec { long tv_sec; long tv_nsec; };\n"
                "struct stat {\n"
                "    int            st_dev;\n"
                "    unsigned short st_mode;\n"
                "    unsigned short st_nlink;\n"
                "    unsigned long long st_ino;\n"
                "    unsigned int   st_uid;\n"
                "    unsigned int   st_gid;\n"
                "    int            st_rdev;\n"
                "    struct timespec st_atimespec;\n"
                "    struct timespec st_mtimespec;\n"
                "    struct timespec st_ctimespec;\n"
                "    struct timespec st_birthtimespec;\n"
                "    long long      st_size;\n"
                "    long long      st_blocks;\n"
                "    int            st_blksize;\n"
                "    unsigned int   st_flags;\n"
                "    unsigned int   st_gen;\n"
                "    int            st_lspare;\n"
                "    long long      st_qspare[2];\n"
                "};\n"
            );
            /* Darwin spells these st_*timespec; accept the POSIX.1-2008 names
             * too.  This has to be define_macro(): pp_emit_str() writes raw text
             * into the preprocessed stream, where a '#' is not a directive but a
             * tokenisation error.  It is also what a self-hosted CFabric needs,
             * since it has no __APPLE__ to pick the other branch of the ifdef. */
            define_macro("st_atim", "st_atimespec");
            define_macro("st_mtim", "st_mtimespec");
            define_macro("st_ctim", "st_ctimespec");
#endif
            pp_emit_str(
                "extern int stat(const char *, struct stat *);\n"
                "extern int fstat(int, struct stat *);\n"
                "extern int mkdir(const char *, unsigned short);\n"
            );
        }
    } else if (strcmp(hdr, "sys/mman.h") == 0) {
        if (!s_vhdr_seen[11]) {
            s_vhdr_seen[11] = 1;
            define_macro("PROT_NONE",   "0");
            define_macro("PROT_READ",   "1");
            define_macro("PROT_WRITE",  "2");
            define_macro("PROT_EXEC",   "4");
            define_macro("MAP_SHARED",  "1");
            define_macro("MAP_PRIVATE", "2");
            define_macro("MAP_FAILED",  "((void *)-1)");
#ifdef __APPLE__
            define_macro("MAP_ANON", "4096");   /* 0x1000 */
            define_macro("MAP_JIT",  "2048");   /* 0x800 */
#else
            define_macro("MAP_ANON", "32");     /* 0x20 */
#endif
            pp_emit_str(
                "extern void *mmap(void *, size_t, int, int, int, long);\n"
                "extern int munmap(void *, size_t);\n"
                "extern int mprotect(void *, size_t, int);\n"
            );
        }
    } else if (strcmp(hdr, "dlfcn.h") == 0) {
        if (!s_vhdr_seen[12]) {
            s_vhdr_seen[12] = 1;
            define_macro("RTLD_LAZY", "1");
            define_macro("RTLD_NOW",  "2");
#ifdef __APPLE__
            define_macro("RTLD_DEFAULT", "((void *)-2)");
#else
            define_macro("RTLD_DEFAULT", "((void *)0)");
#endif
            define_macro("RTLD_NEXT", "((void *)-1)");
            pp_emit_str(
                "typedef struct {\n"
                "    const char *dli_fname;\n"
                "    void       *dli_fbase;\n"
                "    const char *dli_sname;\n"
                "    void       *dli_saddr;\n"
                "} Dl_info;\n"
                "extern void *dlopen(const char *, int);\n"
                "extern void *dlsym(void *, const char *);\n"
                "extern char *dlerror(void);\n"
                "extern int dlclose(void *);\n"
                "extern int dladdr(const void *, Dl_info *);\n"
            );
        }
    } else if (strcmp(hdr, "pthread.h") == 0) {
        if (!s_vhdr_seen[13]) {
            s_vhdr_seen[13] = 1;
            pp_emit_str("typedef unsigned long pthread_t;\n");
            /* Opaque, but size and initialiser signature are the ABI: Darwin's
             * mutex is 64 bytes and must start with 0x32AAABA7, or
             * pthread_mutex_lock() rejects it at run time. */
#ifdef __APPLE__
            pp_emit_str(
                "typedef struct { long __sig; char __opaque[56]; } pthread_mutex_t;\n"
                "typedef struct { long __sig; char __opaque[56]; } pthread_cond_t;\n"
            );
            define_macro("PTHREAD_MUTEX_INITIALIZER", "{ 0x32AAABA7, { 0 } }");
#else
            pp_emit_str(
                "typedef struct { char __opaque[40]; } pthread_mutex_t;\n"
                "typedef struct { char __opaque[48]; } pthread_cond_t;\n"
            );
            define_macro("PTHREAD_MUTEX_INITIALIZER", "{ { 0 } }");
#endif
            pp_emit_str(
                "extern int pthread_create(pthread_t *, void *, void *(*)(void *), void *);\n"
                "extern int pthread_join(pthread_t, void **);\n"
                "extern int pthread_mutex_init(pthread_mutex_t *, void *);\n"
                "extern int pthread_mutex_destroy(pthread_mutex_t *);\n"
                "extern int pthread_mutex_lock(pthread_mutex_t *);\n"
                "extern int pthread_mutex_unlock(pthread_mutex_t *);\n"
                "extern int pthread_mutex_trylock(pthread_mutex_t *);\n"
            );
#ifdef __APPLE__
            /* The JIT write-protect toggle is part of the platform.  Declared in
             * its own call: a #ifdef inside a parenthesised argument list is
             * swallowed by the line-joining rule (the '#' then reaches the
             * tokenizer). */
            pp_emit_str("extern int pthread_jit_write_protect_np(int);\n");
#endif
        }
    } else if (strcmp(hdr, "setjmp.h") == 0) {
        if (!s_vhdr_seen[14]) {
            s_vhdr_seen[14] = 1;
            /* sizeof(jmp_buf) is 192 on Darwin/ARM64; oversized is safe on other
             * hosts because setjmp writes and longjmp reads the same bytes. */
#ifdef __APPLE__
            pp_emit_str("typedef struct { long long __d[24]; } jmp_buf;\n");
#else
            pp_emit_str("typedef struct { long long __d[32]; } jmp_buf;\n");
#endif
            pp_emit_str(
                "extern int setjmp(jmp_buf);\n"
                "extern void longjmp(jmp_buf, int);\n"
            );
        }
    } else if (strcmp(hdr, "mach/mach_time.h") == 0) {
        if (!s_vhdr_seen[15]) {
            s_vhdr_seen[15] = 1;
            pp_emit_str(
                "struct mach_timebase_info { unsigned int numer; unsigned int denom; };\n"
                "typedef struct mach_timebase_info mach_timebase_info_data_t;\n"
                "extern unsigned long long mach_absolute_time(void);\n"
                "extern int mach_timebase_info(mach_timebase_info_data_t *);\n"
            );
        }
    } else if (strcmp(hdr, "libkern/OSCacheControl.h") == 0) {
        if (!s_vhdr_seen[16]) {
            s_vhdr_seen[16] = 1;
            pp_emit_str("extern void sys_icache_invalidate(void *, size_t);\n");
        }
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

static void expand_to_buf(const char *p, const char *end, int exp_depth,
                          char *out, size_t *out_len, size_t out_cap) {
    while (p < end) {
        if (*p == '"' || *p == '\'') {
            char q = *p;
            if (*out_len + 1 < out_cap) out[(*out_len)++] = *p;
            p++;
            while (p < end && *p != q) {
                if (*p == '\\' && p + 1 < end) {
                    if (*out_len + 1 < out_cap) out[(*out_len)++] = *p;
                    p++;
                }
                if (*out_len + 1 < out_cap) out[(*out_len)++] = *p;
                p++;
            }
            if (p < end) {
                if (*out_len + 1 < out_cap) out[(*out_len)++] = *p;
                p++;
            }
            continue;
        }
        if (is_ident_start(*p)) {
            const char *st = p;
            while (p < end && is_ident_char(*p)) p++;
            size_t len = (size_t)(p - st);
            int midx = (exp_depth < 12) ? find_macro(st, len) : -1;
            if (midx >= 0) {
                const MacroDef *m = &s_macros[midx];
                if (m->num_params < 0) {
                    expand_to_buf(s_macro_pool + m->body_off,
                                  s_macro_pool + m->body_off + m->body_len,
                                  exp_depth + 1, out, out_len, out_cap);
                    continue;
                }
                /* Function-like macro: must be followed by '(' */
                const char *q = p;
                while (q < end && (*q == ' ' || *q == '\t')) q++;
                if (q < end && *q == '(') {
                    q++;
                    char args[MAX_MACRO_PARAMS][256];
                    int nargs = 0;
                    int paren = 0;
                    const char *arg_s = q;
                    while (q < end) {
                        if (*q == '"' || *q == '\'') {
                            char qc = *q++;
                            while (q < end && *q != qc) { if (*q == '\\' && q + 1 < end) q++; q++; }
                            if (q < end) q++;
                            continue;
                        }
                        if (*q == '(') { paren++; q++; continue; }
                        if (*q == ')') {
                            if (paren == 0) {
                                const char *ae = q;
                                while (arg_s < ae && (*arg_s == ' ' || *arg_s == '\t')) arg_s++;
                                while (ae > arg_s && (ae[-1] == ' ' || ae[-1] == '\t')) ae--;
                                if (nargs > 0 || ae > arg_s || m->num_params > 0) {
                                    if (nargs >= MAX_MACRO_PARAMS)
                                        cf_die(0, "too many macro arguments (max %d)",
                                               MAX_MACRO_PARAMS);
                                    size_t al = (size_t)(ae - arg_s);
                                    if (al >= sizeof(args[0]))
                                        cf_die(0, "macro argument too long (%u bytes, max %u)",
                                               (unsigned)al,
                                               (unsigned)sizeof(args[0]) - 1);
                                    memcpy(args[nargs], arg_s, al);
                                    args[nargs][al] = '\0';
                                    nargs++;
                                }
                                q++;
                                break;
                            }
                            paren--; q++; continue;
                        }
                        if (*q == ',' && paren == 0) {
                            const char *ae = q;
                            while (arg_s < ae && (*arg_s == ' ' || *arg_s == '\t')) arg_s++;
                            while (ae > arg_s && (ae[-1] == ' ' || ae[-1] == '\t')) ae--;
                            if (nargs >= MAX_MACRO_PARAMS)
                                cf_die(0, "too many macro arguments (max %d)",
                                       MAX_MACRO_PARAMS);
                            size_t al = (size_t)(ae - arg_s);
                            if (al >= sizeof(args[0]))
                                cf_die(0, "macro argument too long (%u bytes, max %u)",
                                       (unsigned)al, (unsigned)sizeof(args[0]) - 1);
                            memcpy(args[nargs], arg_s, al);
                            args[nargs][al] = '\0';
                            nargs++;
                            q++;
                            arg_s = q;
                            continue;
                        }
                        q++;
                    }
                    p = q;
                    /* Substitute parameters into temporary buffer (supporting # and ##) */
                    char sub[4096];
                    size_t slen = 0;
                    const char *b = s_macro_pool + m->body_off;
                    const char *b_end = b + m->body_len;
                    while (b < b_end) {
                        if (*b == '"' || *b == '\'') {
                            char qc = *b;
                            if (slen + 1 >= sizeof(sub)) cf_die(0, "macro expansion too long");
                    sub[slen++] = *b;
                            b++;
                            while (*b && *b != qc) {
                                if (*b == '\\' && b[1]) {
                                    if (slen + 1 >= sizeof(sub)) cf_die(0, "macro expansion too long");
                    sub[slen++] = *b;
                                    b++;
                                }
                                if (slen + 1 >= sizeof(sub)) cf_die(0, "macro expansion too long");
                    sub[slen++] = *b;
                                b++;
                            }
                            if (*b) { if (slen + 1 < sizeof(sub)) sub[slen++] = *b; b++; }
                            continue;
                        }
                        if (b[0] == '#' && b[1] == '#') {
                            while (slen > 0 && (sub[slen - 1] == ' ' || sub[slen - 1] == '\t')) slen--;
                            b += 2;
                            while (*b == ' ' || *b == '\t') b++;
                            continue;
                        }
                        if (b[0] == '#') {
                            b++;
                            while (*b == ' ' || *b == '\t') b++;
                            const char *ps = b;
                            while (is_ident_char(*b)) b++;
                            int pidx = -1;
                            for (int pi = 0; pi < m->num_params; pi++) {
                                if (strlen(m->params[pi]) == (size_t)(b - ps) &&
                                    memcmp(m->params[pi], ps, (size_t)(b - ps)) == 0) { pidx = pi; break; }
                            }
                            if (pidx >= 0 && pidx < nargs) {
                                if (slen + 1 < sizeof(sub)) sub[slen++] = '"';
                                for (const char *ap = args[pidx]; *ap; ap++) {
                                    if ((*ap == '"' || *ap == '\\') && slen + 1 < sizeof(sub)) sub[slen++] = '\\';
                                    if (slen + 1 < sizeof(sub)) sub[slen++] = *ap;
                                }
                                if (slen + 1 < sizeof(sub)) sub[slen++] = '"';
                            }
                            continue;
                        }
                        if (is_ident_start(*b)) {
                            const char *ps = b;
                            while (is_ident_char(*b)) b++;
                            size_t pl = (size_t)(b - ps);
                            int pidx = -1;
                            for (int pi = 0; pi < m->num_params; pi++) {
                                if (strlen(m->params[pi]) == pl && memcmp(m->params[pi], ps, pl) == 0) {
                                    pidx = pi; break;
                                }
                            }
                            if (pidx >= 0 && pidx < nargs) {
                                const char *ap = args[pidx];
                                while (*ap && slen + 1 < sizeof(sub)) sub[slen++] = *ap++;
                            } else {
                                for (size_t k = 0; k < pl && slen + 1 < sizeof(sub); k++) sub[slen++] = ps[k];
                            }
                            continue;
                        }
                        if (slen + 1 >= sizeof(sub)) cf_die(0, "macro expansion too long");
                    sub[slen++] = *b;
                        b++;
                    }
                    sub[slen] = '\0';
                    expand_to_buf(sub, sub + slen, exp_depth + 1, out, out_len, out_cap);
                    continue;
                }
            }
            for (size_t k = 0; k < len && *out_len + 1 < out_cap; k++) out[(*out_len)++] = st[k];
            continue;
        }
        if (*out_len + 1 < out_cap) out[(*out_len)++] = *p;
        p++;
    }
    out[*out_len] = '\0';
}

/* Expand straight into pp_buf.  pp_buf is not scratch: an identifier token's
 * `val` is an offset into it, so the spelling has to live there anyway --
 * assembling the line in a separate buffer first only added a copy of the whole
 * stream plus one pp_emit_char() call per byte. */
static void expand_line_with_macros(const char *p, const char *end, int exp_depth) {
    size_t out_len = s_pp_out_pos;
    size_t before  = out_len;
    expand_to_buf(p, end, exp_depth, g_cf.pp_buf, &out_len, SRC_BUF_SIZE);
    if (out_len + 1 >= SRC_BUF_SIZE) {
        cf_die(0, "preprocessed source exceeds %d bytes", SRC_BUF_SIZE);
    }
    /* This path writes pp_buf without going through pp_emit_char, so the
     * newline counter (and therefore the source-line map) has to be kept in
     * step over exactly the bytes it appended. */
    for (size_t i = before; i < out_len; i++)
        if (g_cf.pp_buf[i] == '\n') s_pp_line++;
    s_pp_out_pos = (uint32_t)out_len;
}

/* Full ISO C99 #if / #elif constant-expression evaluator */
static const char *s_pe;
static void pe_skip(void) { while (*s_pe == ' ' || *s_pe == '\t' || *s_pe == '\r') s_pe++; }
static int64_t pe_expr(void);

static int64_t pe_primary(void) {
    pe_skip();
    if (*s_pe == '(') {
        s_pe++;
        int64_t v = pe_expr();
        pe_skip();
        if (*s_pe == ')') s_pe++;
        return v;
    }
    if (*s_pe == '\'') {
        s_pe++;
        int64_t v = 0;
        if (*s_pe == '\\') {
            s_pe++;
            if (*s_pe == 'n') v = '\n';
            else if (*s_pe == 't') v = '\t';
            else if (*s_pe == '0') v = 0;
            else v = (unsigned char)*s_pe;
            if (*s_pe) s_pe++;
        } else if (*s_pe) {
            v = (unsigned char)*s_pe++;
        }
        if (*s_pe == '\'') s_pe++;
        return v;
    }
    if (isdigit((unsigned char)*s_pe)) {
        char *endp = NULL;
        int64_t v = (int64_t)strtoull(s_pe, &endp, 0);
        s_pe = endp;
        while (*s_pe == 'u' || *s_pe == 'U' || *s_pe == 'l' || *s_pe == 'L') s_pe++;
        return v;
    }
    if (is_ident_start(*s_pe)) {
        while (is_ident_char(*s_pe)) s_pe++;
        return 0; /* C99 §6.10.1: undefined identifiers in #if evaluate to 0 */
    }
    return 0;
}
static int64_t pe_unary(void) {
    pe_skip();
    if (*s_pe == '!') { s_pe++; return !pe_unary(); }
    if (*s_pe == '~') { s_pe++; return ~pe_unary(); }
    if (*s_pe == '-') { s_pe++; return -pe_unary(); }
    if (*s_pe == '+') { s_pe++; return +pe_unary(); }
    return pe_primary();
}
static int64_t pe_mul(void) {
    int64_t v = pe_unary();
    for (;;) {
        pe_skip();
        if (*s_pe == '*')      { s_pe++; v *= pe_unary(); }
        else if (*s_pe == '/') { s_pe++; int64_t r = pe_unary(); v = r ? (v / r) : 0; }
        else if (*s_pe == '%') { s_pe++; int64_t r = pe_unary(); v = r ? (v % r) : 0; }
        else break;
    }
    return v;
}
static int64_t pe_add(void) {
    int64_t v = pe_mul();
    for (;;) {
        pe_skip();
        if (*s_pe == '+')      { s_pe++; v += pe_mul(); }
        else if (*s_pe == '-') { s_pe++; v -= pe_mul(); }
        else break;
    }
    return v;
}
static int64_t pe_shift(void) {
    int64_t v = pe_add();
    for (;;) {
        pe_skip();
        if (s_pe[0] == '<' && s_pe[1] == '<')      { s_pe += 2; v <<= pe_add(); }
        else if (s_pe[0] == '>' && s_pe[1] == '>') { s_pe += 2; v >>= pe_add(); }
        else break;
    }
    return v;
}
static int64_t pe_rel(void) {
    int64_t v = pe_shift();
    for (;;) {
        pe_skip();
        if (s_pe[0] == '<' && s_pe[1] == '=')      { s_pe += 2; v = (v <= pe_shift()); }
        else if (s_pe[0] == '>' && s_pe[1] == '=') { s_pe += 2; v = (v >= pe_shift()); }
        else if (s_pe[0] == '<' && s_pe[1] != '<') { s_pe += 1; v = (v <  pe_shift()); }
        else if (s_pe[0] == '>' && s_pe[1] != '>') { s_pe += 1; v = (v >  pe_shift()); }
        else break;
    }
    return v;
}
static int64_t pe_eq(void) {
    int64_t v = pe_rel();
    for (;;) {
        pe_skip();
        if (s_pe[0] == '=' && s_pe[1] == '=')      { s_pe += 2; v = (v == pe_rel()); }
        else if (s_pe[0] == '!' && s_pe[1] == '=') { s_pe += 2; v = (v != pe_rel()); }
        else break;
    }
    return v;
}
static int64_t pe_band(void) {
    int64_t v = pe_eq();
    for (;;) { pe_skip(); if (s_pe[0] == '&' && s_pe[1] != '&') { s_pe++; v &= pe_eq(); } else break; }
    return v;
}
static int64_t pe_bxor(void) {
    int64_t v = pe_band();
    for (;;) { pe_skip(); if (*s_pe == '^') { s_pe++; v ^= pe_band(); } else break; }
    return v;
}
static int64_t pe_bor(void) {
    int64_t v = pe_bxor();
    for (;;) { pe_skip(); if (s_pe[0] == '|' && s_pe[1] != '|') { s_pe++; v |= pe_bxor(); } else break; }
    return v;
}
static int64_t pe_land(void) {
    int64_t v = pe_bor();
    for (;;) { pe_skip(); if (s_pe[0] == '&' && s_pe[1] == '&') { s_pe += 2; int64_t r = pe_bor(); v = (v && r); } else break; }
    return v;
}
static int64_t pe_lor(void) {
    int64_t v = pe_land();
    for (;;) { pe_skip(); if (s_pe[0] == '|' && s_pe[1] == '|') { s_pe += 2; int64_t r = pe_land(); v = (v || r); } else break; }
    return v;
}
static int64_t pe_expr(void) {
    int64_t c = pe_lor();
    pe_skip();
    if (*s_pe == '?') {
        s_pe++;
        int64_t tv = pe_expr();
        pe_skip();
        if (*s_pe == ':') s_pe++;
        int64_t fv = pe_expr();
        return c ? tv : fv;
    }
    return c;
}

static bool eval_pp_if_cond(const char *p, int line) {
    /* Step 1: resolve defined(X) / defined X before macro expansion */
    char pre[2048];
    size_t plen = 0;
    while (*p && plen + 2 < sizeof(pre)) {
        if (strncmp(p, "defined", 7) == 0 && !is_ident_char(p[7])) {
            p += 7;
            while (*p == ' ' || *p == '\t') p++;
            bool has_p = (*p == '(');
            if (has_p) { p++; while (*p == ' ' || *p == '\t') p++; }
            const char *st = p;
            while (is_ident_char(*p)) p++;
            bool is_def = (find_macro(st, (size_t)(p - st)) >= 0);
            if (has_p) { while (*p == ' ' || *p == '\t') p++; if (*p == ')') p++; }
            pre[plen++] = is_def ? '1' : '0';
        } else {
            pre[plen++] = *p++;
        }
    }
    pre[plen] = '\0';
    /* The copy above is clamped by sizeof(pre): without this check the tail of
     * the condition silently vanished and `#if A && <long B>` was evaluated as
     * `#if A`, toggling whole regions of the file the wrong way. */
    if (*p)
        cf_die(line, "#if condition exceeds %u characters",
               (unsigned)sizeof(pre) - 1);
    /* Step 2: expand macros */
    char exp[4096];
    size_t elen = 0;
    expand_to_buf(pre, pre + plen, 0, exp, &elen, sizeof(exp));
    if (elen >= sizeof(exp) - 1)
        cf_die(line, "#if condition expands past %u bytes",
               (unsigned)sizeof(exp) - 1);
    /* Step 3: evaluate constant integer expression */
    s_pe = exp;
    return pe_expr() != 0;
}

static void include_local_file(const char *fname, int depth, int line) {
    if (depth >= MAX_INC_DEPTH) {
        cf_die(line, "#include nesting depth exceeded (%d)", MAX_INC_DEPTH);
    }
    char path[512];
    struct stat st;
    bool found = false;

    if (g_cf.base_dir[0] != '\0') {
        snprintf(path, sizeof(path), "%s/%s", g_cf.base_dir, fname);
        found = (stat(path, &st) == 0);
    }
    if (!found && stat(fname, &st) == 0) {
        snprintf(path, sizeof(path), "%s", fname);
        found = true;
    }
    for (uint32_t i = 0; !found && i < g_cf.inc_dir_count; i++) {
        snprintf(path, sizeof(path), "%s/%s", g_cf.inc_dirs[i], fname);
        found = (stat(path, &st) == 0);
    }
    if (!found) {
        cf_die(line, "cannot open included file \"%s\"", fname);
    }

    /* A cached file is only trusted at the (mtime, size) it was read at. */
    int64_t mt   = inc_mtime_ns(&st);
    int64_t size = (int64_t)st.st_size;
    for (uint32_t i = 0; i < s_inc_cache_count; i++) {
        const IncCacheFile *e = &s_inc_cache[i];
        if (e->mtime_ns == mt && e->size == size && strcmp(e->path, path) == 0) {
            preprocess_text(s_inc_cache_arena + e->off, depth + 1);
            return;
        }
    }

    int fd = open(path, O_RDONLY);
    if (fd < 0) {
        cf_die(line, "cannot open included file \"%s\"", fname);
    }
    char *dst = s_inc_bufs[depth];
    bool cached = size >= 0 && size < (int64_t)INC_BUF_SIZE &&
                  s_inc_cache_count < INC_CACHE_FILES &&
                  s_inc_cache_used + (uint32_t)size + 1u <= INC_CACHE_ARENA;
    if (cached) dst = s_inc_cache_arena + s_inc_cache_used;

    /* Never read more than the slot reserved for `size` bytes: if the file grew
     * between stat() and read() that would spill into the next cache entry. */
    ssize_t n = read(fd, dst, cached ? (size_t)size : INC_BUF_SIZE - 1);
    if (!cached && n == INC_BUF_SIZE - 1) {
        char extra;
        if (read(fd, &extra, 1) > 0) {
            close(fd);
            cf_die(line, "included file \"%s\" exceeds %d bytes", fname, INC_BUF_SIZE - 1);
        }
    }
    close(fd);
    if (n < 0) n = 0;
    dst[n] = '\0';
    if (cached && n != (ssize_t)size) cached = false;   /* changed under us */

    if (cached) {
        IncCacheFile *e = &s_inc_cache[s_inc_cache_count++];
        snprintf(e->path, sizeof(e->path), "%s", path);
        e->mtime_ns = mt;
        e->size     = size;
        e->off      = s_inc_cache_used;
        s_inc_cache_used += (uint32_t)n + 1u;
    }
    preprocess_text(dst, depth + 1);
}

static void preprocess_text(const char *src, int depth) {
    const char *p = src;
    int line = 1;
    int cond_stack[32];
    int cond_sp = 0;
    bool active = true;
    bool in_block_comment = false;

    while (*p) {
        /* Anchor the pp-line -> source-line map.  At this point every source
         * line consumed so far has already had all of its pp output emitted, so
         * (s_pp_line, line) is an exact correspondence point.  Recording only
         * on a delta change is sound because the mapping between anchors is
         * linear: src = pp_line + delta. */
        {
            int32_t d = (int32_t)line - (int32_t)s_pp_line;
            if (s_line_map_n == 0 || s_line_map[s_line_map_n - 1].delta != d) {
                if (s_line_map_n < LINE_MAP_MAX) {
                    s_line_map[s_line_map_n].pp_line = s_pp_line;
                    s_line_map[s_line_map_n].delta   = d;
                    s_line_map_n++;
                }
            }
        }
        /* Collect one logical line, stripping comments & preserving newlines */
        char line_buf[4096];
        size_t llen = 0;
        int paren_depth = 0;   /* a macro call may continue onto the next line */

        /* Dead-region fast path.  While !active the only thing emitted is the
         * newline that keeps line numbers stable, so a line that cannot start a
         * directive, open or close a comment, splice the next line, or leave a
         * parenthesis open (the line collector joins those, and emits a single
         * newline for the pair -- even here, so that line numbers do not drift
         * differently in dead code than in live code) can be skipped whole
         * instead of being walked by the comment/string state machine. */
        if (!active && !in_block_comment) {
            const char *s = p;
            while (*s == ' ' || *s == '\t' || *s == '\r') s++;
            if (*s != '#') {
                const char *q = p;
                int depth = 0;
                for (;;) {
                    size_t n = strcspn(q, "\n/\\()");
                    q += n;
                    if (*q == '(') { depth++; q++; continue; }
                    if (*q == ')') { if (depth > 0) depth--; q++; continue; }
                    break;
                }
                if (depth == 0 && *q == '\n') {
                    p = q + 1;
                    line++;
                    pp_emit_char('\n');
                    continue;
                }
            }
        }

        while (*p && (*p != '\n' || paren_depth > 0)) {
            /* Bulk-copy the run of characters that the state machine below would
             * copy verbatim: none of them can start a comment, string, splice or
             * parenthesis.  A line of ordinary code is one memcpy instead of one
             * branch chain per character. */
            if (!in_block_comment) {
                size_t run = strcspn(p, "\n\"'\\/()");
                if (run > 0) {
                    size_t room = (llen + 1 < sizeof(line_buf))
                                ? sizeof(line_buf) - 1 - llen : 0;
                    size_t n = (run < room) ? run : room;
                    if (n < run)
                        /* The copy is clamped but p still advanced by the full
                         * run, so the tail of the line used to vanish and the
                         * line was compiled as if it ended there -- a silent
                         * truncation of whatever came after. */
                        cf_die(line, "logical line exceeds %u characters",
                               (unsigned)sizeof(line_buf) - 1);
                    memcpy(line_buf + llen, p, n);
                    llen += n;
                    p += run;
                    continue;
                }
            }
            if (*p == '\n' && paren_depth > 0) {
                /* keep collecting: the invocation is not closed yet.  Emit a
                 * space so tokens on either side stay separated. */
                p++;
                line++;
                if (llen + 1 < sizeof(line_buf)) line_buf[llen++] = ' ';
                if (paren_depth > 64) break;   /* runaway guard */
                continue;
            }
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
            if (*p == '(') paren_depth++;
            else if (*p == ')' && paren_depth > 0) paren_depth--;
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
                if (cond_sp >= 32)
                    cf_die(line, "nested #if exceeds %d (conditional stack full)", 32);
                cond_stack[cond_sp++] = (active ? 2 : 0) | (ok ? 1 : 0);
                active = ok;
            } else if (klen == 6 && memcmp(kw, "ifndef", 6) == 0) {
                const char *id = q;
                while (is_ident_char(*q)) q++;
                bool ok = active && (find_macro(id, (size_t)(q - id)) < 0);
                if (cond_sp >= 32)
                    cf_die(line, "nested #if exceeds %d (conditional stack full)", 32);
                cond_stack[cond_sp++] = (active ? 2 : 0) | (ok ? 1 : 0);
                active = ok;
            } else if (klen == 2 && memcmp(kw, "if", 2) == 0) {
                bool ok = active && eval_pp_if_cond(q, line);
                if (cond_sp >= 32)
                    cf_die(line, "nested #if exceeds %d (conditional stack full)", 32);
                cond_stack[cond_sp++] = (active ? 2 : 0) | (ok ? 1 : 0);
                active = ok;
            } else if (klen == 4 && memcmp(kw, "elif", 4) == 0) {
                if (cond_sp > 0) {
                    int prev = cond_stack[cond_sp - 1];
                    bool parent_active = (prev & 2) != 0;
                    bool was_taken = (prev & 1) != 0;
                    bool ok = parent_active && !was_taken && eval_pp_if_cond(q, line);
                    active = ok;
                    if (ok) cond_stack[cond_sp - 1] |= 1;
                }
            } else if (klen == 4 && memcmp(kw, "else", 4) == 0) {
                if (cond_sp > 0) {
                    int prev = cond_stack[cond_sp - 1];
                    bool parent_active = (prev & 2) != 0;
                    bool was_taken = (prev & 1) != 0;
                    active = parent_active && !was_taken;
                    cond_stack[cond_sp - 1] = (prev & 2) | 1;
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
                char params[MAX_MACRO_PARAMS][32];
                int nparams = -1;
                if (*q == '(') {
                    nparams = 0;
                    q++;
                    while (*q && *q != ')') {
                        while (*q == ' ' || *q == '\t' || *q == ',') q++;
                        if (*q == ')') break;
                        const char *ps = q;
                        while (is_ident_char(*q)) q++;
                        size_t pl = (size_t)(q - ps);
                        if (pl > 0 && nparams < MAX_MACRO_PARAMS) {
                            if (pl >= 32) pl = 31;
                            memcpy(params[nparams], ps, pl);
                            params[nparams][pl] = '\0';
                            nparams++;
                        }
                        while (*q && *q != ',' && *q != ')') q++;
                    }
                    if (*q == ')') q++;
                }
                while (*q == ' ' || *q == '\t') q++;
                char mbody[4096];
                size_t bl = strlen(q);
                while (bl > 0 && (q[bl - 1] == ' ' || q[bl - 1] == '\t' || q[bl - 1] == '\r')) bl--;
                if (bl >= sizeof(mbody)) {
                    /* Silent truncation here corrupts the macro body (a cut
                     * string literal becomes an unterminated one). */
                    cf_die(line, "#define body too long (%u bytes, max %u)",
                           (unsigned)bl, (unsigned)sizeof(mbody) - 1);
                }
                memcpy(mbody, q, bl);
                mbody[bl] = '\0';
                define_macro_fn(mname, mbody, params, nparams);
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
                } else {
                    cf_die(line, "#include expects \"file\" or <file> "
                                 "(computed includes are not supported)");
                }
            } else if (active && klen == 5 && memcmp(kw, "error", 5) == 0) {
                /* C99 6.10.1 requires #error to issue a diagnostic.  It used to
                 * fall through to the blank-line emit below, so a translation
                 * unit that was *required* to fail compiled cleanly.  Guarded by
                 * `active` so a #error in a dead #if branch stays dead. */
                while (*q == ' ' || *q == '\t') q++;
                cf_die(line, "#error %s", *q ? q : "(no message)");
            } else if (active && klen == 4 && memcmp(kw, "line", 4) == 0) {
                /* accepted and ignored: we have no #line support */
            } else if (active && klen == 6 && memcmp(kw, "pragma", 6) == 0) {
                /* accepted and ignored (tigr.h uses #pragma once) */
            } else if (active && klen == 7 && memcmp(kw, "warning", 7) == 0) {
                /* accepted and ignored (no warning infrastructure) */
            } else if (active && klen > 0) {
                char dname[32];
                size_t dl = (klen < sizeof(dname) - 1) ? klen : sizeof(dname) - 1;
                memcpy(dname, kw, dl);
                dname[dl] = '\0';
                cf_die(line, "unknown preprocessing directive '#%s'", dname);
            }
            /* klen == 0 is the legal null directive: a bare '#'. */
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
        if (memcmp(s, "goto", 4) == 0) return TOK_KW_GOTO;
        if (memcmp(s, "true", 4) == 0) return TOK_KW_TRUE;
        if (memcmp(s, "NULL", 4) == 0) return TOK_KW_NULL;
        break;
    case 5:
        if (memcmp(s, "short", 5) == 0) return TOK_KW_SHORT;
        if (memcmp(s, "float", 5) == 0) return TOK_KW_FLOAT;
        if (memcmp(s, "const", 5) == 0) return TOK_KW_CONST;
        if (memcmp(s, "while", 5) == 0) return TOK_KW_WHILE;
        if (memcmp(s, "break", 5) == 0) return TOK_KW_BREAK;
        if (memcmp(s, "union", 5) == 0) return TOK_KW_UNION;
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
        if (memcmp(s, "register", 8) == 0) return TOK_KW_REGISTER;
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
    s_macro_pool_used = 0;
    memset(s_macro_head, 0, sizeof(s_macro_head));
    s_pp_out_pos  = 0;
    s_pp_line     = 0;
    s_line_map_n  = 0;
    memset(s_vhdr_seen, 0, sizeof(s_vhdr_seen));
    g_cf.tok_count = 0;
    g_cf.str_used  = 0;

    /* Built-in target identification macros */
    define_macro("__CFABRIC__", "1");
    if (g_cf.target_arch == ARCH_ARM64) {
        define_macro("__aarch64__", "1");
    } else if (g_cf.target_arch == ARCH_RV64) {
        define_macro("__riscv", "1");
        define_macro("__riscv_xlen", "64");
        if (g_cf.cli_flags & CLI_ZBB) define_macro("__riscv_zbb", "1");
    } else {
        define_macro("__x86_64__", "1");
    }

    /* Host OS macros are deliberately NOT defined: doing so makes third-party
     * code take its Apple/Windows paths and then fail on headers CFabric does
     * not virtualise (TIGR wants "TargetConditionals.h").  Nothing here needs
     * them -- the virtual headers pick their platform values at CFabric build
     * time, from the compiler's own __APPLE__.  The remaining consequence is
     * that a *self-hosted* CFabric would take the non-Darwin branches of its own
     * #ifdefs; the virtual <sys/stat.h> therefore aliases the Linux field names
     * onto Darwin's (see st_mtim below). */
    for (uint32_t i = 0; i < g_cf.cli_def_count; i++) {
        define_macro(g_cf.cli_defs_name[i], g_cf.cli_defs_val[i]);
    }

    if (getenv("CF_JIT_TRACE")) fprintf(stderr, "[step] pp start\n");
    preprocess_text(src, 0);
    if (getenv("CF_JIT_TRACE")) {
        fprintf(stderr, "[step] pp done, pp_len=%u\n", (unsigned)s_pp_out_pos);
    }
    g_cf.pp_buf[s_pp_out_pos] = '\0';
    g_cf.pp_len = s_pp_out_pos;

    if (getenv("CF_DUMP_PP")) {   /* debugging aid: text exactly as tokenized */
        FILE *df = fopen("/tmp/pp.txt", "w");
        if (df) { fputs(g_cf.pp_buf, df); fclose(df); }
    }

    /* Tokenize g_cf.pp_buf */
    const char *base = g_cf.pp_buf;
    const char *p    = base;
    /* `nl` counts newlines consumed from pp_buf; `line` is the ORIGINAL source
     * line the token sits on, recovered from the map the preprocessor built.
     * Without it every diagnostic in a file that uses #include is off by the
     * length of everything inlined before it. */
    uint32_t nl   = 0;
    uint32_t mi   = 0;
    uint32_t line = (s_line_map_n > 0) ? s_line_map[0].delta : 1u;

    while (*p) {
        if (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\v' || *p == '\f') {
            p++;
            continue;
        }
        if (*p == '\n') {
            nl++;
            while (mi + 1 < s_line_map_n && s_line_map[mi + 1].pp_line <= nl) mi++;
            line = (s_line_map_n > 0) ? (uint32_t)((int32_t)nl + s_line_map[mi].delta)
                                      : nl + 1u;
            p++;
            continue;
        }

        /* Identifiers & Keywords */
        if (is_ident_start(*p)) {
            const char *st = p;
            while (is_ident_char(*p)) p++;
            size_t len = (size_t)(p - st);
            /* C99 predefined identifiers.  __FILE__ is only ever used in
             * diagnostics here, so a single '?' keeps it usable without
             * threading a file name through the preprocessor. */
            if (len == 8 && memcmp(st, "__FILE__", 8) == 0) {
                uint32_t off = g_cf.str_used;
                g_cf.str_pool[g_cf.str_used++] = '?';
                g_cf.str_pool[g_cf.str_used++] = '\0';
                emit_tok(TOK_STR, 1, line, (int64_t)off);
                continue;
            }
            if (len == 8 && memcmp(st, "__LINE__", 8) == 0) {
                emit_tok(TOK_INT, 0, line, (int64_t)line);
                continue;
            }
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
                        /* A backslash-newline inside a literal is line splicing
                         * (C99 5.1.1.2): it contributes no character. */
                        if (p[1] == '\n') { p += 2; line++; continue; }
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
