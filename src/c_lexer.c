/* ============================================================================
 * CFabric — C99 Preprocessor & Lexer
 * Handles:
 *   - Line and block comments, line continuations
 *   - #define (object-like macros), #undef, #ifdef/#ifndef/#if/#else/#endif
 *   - #include "local.h" and virtualized <stdint.h>/<math.h>/<stdio.h>/...
 *   - Tokenization with line tracking
 * ============================================================================ */
#include "cfabric_ir.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <arpa/inet.h>
#include <ctype.h>
#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <inttypes.h>
#include <limits.h>
#include <net/if.h>
#include <netdb.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <pthread.h>
#include <pwd.h>
#include <semaphore.h>
#include <signal.h>
#include <spawn.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/uio.h>
#include <sys/un.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#ifdef __linux__
#include <sys/ptrace.h>
#include <sys/syscall.h>
#if defined(__aarch64__) && defined(__has_include)
#if __has_include(<asm/ptrace.h>)
#include <asm/ptrace.h>
#define CF_HAS_ARM64_PTRACE 1
#endif
#endif
#endif

#define MAX_MACRO_PARAMS 127
#define MAX_MACRO_EXP_DEPTH 512
#define MAX_INC_DEPTH 128

/* Zero-malloc mode (the default): preprocessor text lives in one static arena
 * and each buffer gets a fixed slice on first use. Exhausting a slice is a
 * diagnostic, never an allocation. --grow-buffers keeps the realloc path. */
#define PP_STATIC_SLICE      (16u * 1024u)
#define PP_STATIC_OUTPUT     (4u * 1024u * 1024u)
#define PP_STATIC_MACRO_TEXT (256u * 1024u)
#define PP_STATIC_MACRO_PARAMS (256u * 1024u)
#define PP_STATIC_BUF_COUNT  (2u + MAX_INC_DEPTH + 2u * (MAX_INC_DEPTH + 1u) + \
                              MAX_MACRO_EXP_DEPTH + 3u)
#define PP_STATIC_ARENA_SIZE (PP_STATIC_OUTPUT + PP_STATIC_MACRO_TEXT + PP_STATIC_MACRO_PARAMS + \
                              PP_STATIC_BUF_COUNT * PP_STATIC_SLICE)
static char   s_pp_arena[PP_STATIC_ARENA_SIZE];
static size_t s_pp_arena_used;

typedef struct {
    char *data;
    size_t len;
    size_t cap;
    size_t static_size;  /* slice size in zero-malloc mode; 0 = PP_STATIC_SLICE */
    bool   on_heap;      /* data came from realloc; free when returning to static */
} PpBuffer;

static PpBuffer s_macro_text = { .static_size = PP_STATIC_MACRO_TEXT };
static PpBuffer s_macro_params = { .static_size = PP_STATIC_MACRO_PARAMS };
static PpBuffer s_pp_output  = { .static_size = PP_STATIC_OUTPUT };
static PpBuffer s_inc_text[MAX_INC_DEPTH];
static PpBuffer s_inc_paths[MAX_INC_DEPTH + 1];
static PpBuffer s_logical_lines[MAX_INC_DEPTH + 1];
static PpBuffer s_substitutions[MAX_MACRO_EXP_DEPTH];
static PpBuffer s_if_pre, s_if_exp;   /* #if condition rewriting / expansion */
static PpBuffer s_pthread_initializer;

static bool pp_is_static(const char *p) {
    uintptr_t v = (uintptr_t)p;
    uintptr_t lo = (uintptr_t)s_pp_arena;
    return v >= lo && v < lo + sizeof(s_pp_arena);
}

static void pp_detach_heap(PpBuffer *buf) {
    if (!buf->on_heap) return;
    free(buf->data);
    buf->data = NULL;
    buf->len = 0;
    buf->cap = 0;
    buf->on_heap = false;
}

/* Called at the start of each translation unit so a policy change back to
 * static mode really drops any buffers grown by an earlier compile. */
static void pp_apply_static_policy(void) {
    pp_detach_heap(&s_macro_text);
    pp_detach_heap(&s_macro_params);
    pp_detach_heap(&s_pp_output);
    pp_detach_heap(&s_if_pre);
    pp_detach_heap(&s_if_exp);
    pp_detach_heap(&s_pthread_initializer);
    for (int i = 0; i < MAX_INC_DEPTH; i++) pp_detach_heap(&s_inc_text[i]);
    for (int i = 0; i <= MAX_INC_DEPTH; i++) {
        pp_detach_heap(&s_inc_paths[i]);
        pp_detach_heap(&s_logical_lines[i]);
    }
    for (int i = 0; i < MAX_MACRO_EXP_DEPTH; i++) pp_detach_heap(&s_substitutions[i]);
}

static bool pp_try_reserve(PpBuffer *buf, size_t extra) {
    if (extra > SIZE_MAX - buf->len) return false;
    size_t need = buf->len + extra;
    if (!g_cf.allow_buffer_growth) {
        pp_detach_heap(buf);
        if (!buf->data) {
            size_t slice = buf->static_size ? buf->static_size : PP_STATIC_SLICE;
            if (slice > sizeof(s_pp_arena) - s_pp_arena_used) return false;
            buf->data = s_pp_arena + s_pp_arena_used;
            buf->cap = slice;
            s_pp_arena_used += slice;
        }
        return need <= buf->cap;
    }
    /* Switching to growth mode must not realloc a pointer into the arena. */
    if (buf->data && pp_is_static(buf->data)) {
        buf->data = NULL;
        buf->len = 0;
        buf->cap = 0;
        buf->on_heap = false;
    }
    size_t cap = buf->cap ? buf->cap : 256;
    while (cap < need && cap <= SIZE_MAX / 2) cap *= 2;
    if (cap < need) cap = need;
    char *data = realloc(buf->data, cap);
    if (!data) return false;
    buf->data = data;
    buf->cap = cap;
    buf->on_heap = true;
    return true;
}

static inline void pp_reserve(PpBuffer *buf, size_t extra) {
    if (extra > buf->cap - buf->len && !pp_try_reserve(buf, extra))
        cf_die(0, g_cf.allow_buffer_growth
                  ? "cannot grow preprocessor buffer"
                  : "preprocessor buffer exceeds the static capacity (use --grow-buffers)");
}

static inline void pp_append(PpBuffer *buf, CfStr text) {
    if (!text.len) return;
    pp_reserve(buf, text.len);
    char *dst = buf->data + buf->len;
    if (text.len == 1) *dst = *text.ptr;
    else memcpy(dst, text.ptr, text.len);
    buf->len += text.len;
}

typedef struct {
    char    text[31];
    uint8_t len;
} MacroParam;

typedef struct {
    char     name[63];
    uint8_t  name_len;
    CfStr    body;
    size_t   body_off;  /* into s_macro_text when body.ptr is NULL */
    size_t   params_off;
    int32_t  next;      /* hash chain index plus one */
    int8_t   num_params; /* -1 = object-like */
    bool     variadic;
} MacroDef;

#define PP_STATIC_MACROS 4096
static MacroDef s_static_macros[PP_STATIC_MACROS];
static MacroDef *s_macros = s_static_macros;
static size_t s_macro_capacity = PP_STATIC_MACROS;
static uint32_t s_macro_count;

/* Open hash index over s_macros.  `find_macro` is called for every identifier
 * in the source, so a linear scan is O(identifiers x macros): with Doom's ~1000
 * headers macros that was most of the compile time.  Chains are index+1 (0 =
 * empty) so the tables stay zero-initialised. */
#define MACRO_HASH_SIZE 4096u
static int32_t s_macro_head[MACRO_HASH_SIZE];

static uint32_t macro_bucket(CfStr name) {
    return cf_str_hash(name) & (MACRO_HASH_SIZE - 1u);
}

static uint32_t macro_def_bucket(const MacroDef *m) {
    return macro_bucket(cf_str(m->name, m->name_len));
}

static void macro_index_insert(uint32_t idx) {
    uint32_t b = macro_def_bucket(&s_macros[idx]);
    s_macros[idx].next = s_macro_head[b];
    s_macro_head[b] = (int32_t)idx + 1;
}
enum {
    VH_TERMIOS = 31, VH_RESOURCE, VH_SOCKET, VH_INET, VH_ARPA_INET, VH_UNIX, VH_IOCTL, VH_GRP,
    VH_NETDB, VH_NET_IF, VH_SIGSET, VH_POLL, VH_PTRACE, VH_UIO, VH_SHM, VH_XATTR, VH_MALLOC,
    VH_ATOMICS, VH_ARM64_PTRACE, VH_SPAWN, VH_COUNT
};
static uint8_t  s_vhdr_seen[VH_COUNT]; /* prevent duplicate virtual header injection */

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
static int s_source_line;

/* ---- Included-file text cache ---------------------------------------------
 * Doom's 82 translation units include the same ~40 headers, so a link run reads
 * the same small file 3,608 times: 37 ms of the 80 ms lex phase, all of it
 * open()/read()/close().  The text is kept and revalidated against (mtime, size)
 * from stat(), so editing a header between compiles is still picked up even in a
 * long-lived process.  There is no eviction: once the arena is full, further
 * files are just read the old way -- slower, never wrong. */
#define INC_CACHE_FILES 192
#define INC_CACHE_ARENA (2u * 1024u * 1024u)
#define INC_CACHE_MAX_FILE (256u * 1024u)

typedef struct {
    CfStr    path;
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
    pp_reserve(&s_pp_output, 1);
    s_pp_output.data[s_pp_output.len++] = c;
    if (c == '\n') s_pp_line++;
}

static void pp_emit_str(const char *s) {
    const char *end = s;
    while (*end) {
        if (*end++ == '\n') s_pp_line++;
    }
    pp_append(&s_pp_output, cf_str_between(s, end));
}

static int find_macro(CfStr name) {
    if (!name.len || name.len > sizeof(s_macros[0].name)) return -1;
    for (int32_t e = s_macro_head[macro_bucket(name)]; e; e = s_macros[e - 1].next) {
        const MacroDef *m = &s_macros[e - 1];
        if (cf_str_eq(cf_str(m->name, m->name_len), name)) return e - 1;
    }
    return -1;
}

static void define_macro(CfStr name, CfStr body, const CfStr *params, int nparams,
                         bool variadic, bool stable) {
    if (!name.len) return;
    if (name.len > sizeof(s_macros[0].name))
        cf_die(0, "macro name too long (%zu bytes, max %zu)", name.len, sizeof(s_macros[0].name));
    int idx = find_macro(name);
    if (idx < 0) {
        if (s_macro_count == s_macro_capacity) {
            if (!g_cf.allow_buffer_growth)
                cf_die(0, "too many #define macros (max %d, use --grow-buffers)", PP_STATIC_MACROS);
            size_t capacity = s_macro_capacity ? 2 * s_macro_capacity : 256;
            if (capacity > INT32_MAX || capacity > SIZE_MAX / sizeof(*s_macros))
                cf_die(0, "macro table overflow");
            MacroDef *macros = realloc(s_macros, capacity * sizeof(*macros));
            if (!macros) cf_die(0, "cannot grow macro table");
            s_macros = macros;
            s_macro_capacity = capacity;
        }
        idx = (int)s_macro_count++;
        memcpy(s_macros[idx].name, name.ptr, name.len);
        s_macros[idx].name_len = (uint8_t)name.len;
        macro_index_insert((uint32_t)idx);
    }
    MacroDef *m = &s_macros[idx];
    m->body = body.len ? body : CF_STR_LIT("");
    if (!stable && body.len) {
        m->body_off = s_macro_text.len;
        pp_append(&s_macro_text, body);
        m->body.ptr = NULL;
    }
    m->num_params = (int8_t)nparams;
    m->variadic = variadic;
    m->params_off = s_macro_params.len;
    if (nparams > 0) pp_reserve(&s_macro_params, (size_t)nparams * sizeof(MacroParam));
    for (int i = 0; i < nparams; i++) {
        MacroParam *p = (MacroParam *)(s_macro_params.data + s_macro_params.len);
        memcpy(p->text, params[i].ptr, params[i].len);
        p->len = (uint8_t)params[i].len;
        s_macro_params.len += sizeof(*p);
    }
}

#define DEFINE_MACRO(name, body) define_macro(CF_STR_LIT(name), CF_STR_LIT(body), NULL, -1, false, true)
#define DEFINE_PRI(name) DEFINE_MACRO(#name, "\"" name "\"")
#define DEFINE_PRI_WIDTH(width) \
    DEFINE_PRI(PRId ## width); DEFINE_PRI(PRIi ## width); DEFINE_PRI(PRIo ## width); \
    DEFINE_PRI(PRIu ## width); DEFINE_PRI(PRIx ## width); DEFINE_PRI(PRIX ## width)

static void define_host_int(CfStr name, int value) {
    char text[24];
    snprintf(text, sizeof(text), "%d", value);
    define_macro(name, cf_str_cstr(text), NULL, -1, false, false);
}

#define DEFINE_HOST_INT(name) define_host_int(CF_STR_LIT(#name), name)
#define STRINGIFY_HOST_BODY(...) #__VA_ARGS__
#define STRINGIFY_HOST(...) STRINGIFY_HOST_BODY(__VA_ARGS__)
#define DEFINE_WAIT_MACRO(name) \
    define_macro(CF_STR_LIT(#name), CF_STR_LIT(STRINGIFY_HOST(name(status))), \
                 (CfStr[]){CF_STR_LIT("status")}, 1, false, true)
#define DEFINE_TYPED_IOCTL(name, args) \
    define_macro(CF_STR_LIT(#name), CF_STR_LIT(STRINGIFY_HOST(name(type, number, payload))), \
                 args, 3, false, true)

static void define_signal_handler(CfStr name, uintptr_t address) {
    char text[64];
    snprintf(text, sizeof(text), "((__cf_sighandler)0x%" PRIxPTR "ULL)", address);
    define_macro(name, cf_str_cstr(text), NULL, -1, false, false);
}

static void define_uint_macro(CfStr name, unsigned value) {
    char body[16];
    snprintf(body, sizeof(body), "%u", value);
    define_macro(name, cf_str_cstr(body), NULL, -1, false, false);
}

#define DEFINE_UINT_MACRO(name) define_uint_macro(CF_STR_LIT(#name), name)

static void macro_index_unlink(uint32_t idx) {
    uint32_t b = macro_def_bucket(&s_macros[idx]);
    int32_t *p = &s_macro_head[b];
    while (*p && *p != (int32_t)idx + 1) p = &s_macros[*p - 1].next;
    if (*p) *p = s_macros[idx].next;
}

static void undef_macro(CfStr name) {
    int idx = find_macro(name);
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

typedef struct {
    const char *name;
    size_t off, size, align;
    const char *type;
    bool is_unsigned;
    size_t count;
} HostField;

#define HOST_ALIGN(type) offsetof(struct { char prefix; type value; }, value)
#define EMIT_HOST_OPAQUE(type) emit_host_opaque(#type, sizeof(type), HOST_ALIGN(type))

static void emit_host_opaque(const char *name, size_t size, size_t alignment) {
    char text[128];
    snprintf(text, sizeof(text),
             "typedef struct __attribute__((aligned(%zu))) { unsigned char __data[%zu]; } %s;\n",
             alignment, size, name);
    pp_emit_str(text);
}

static void define_pthread_initializer(CfStr name, const void *value, size_t size) {
    const unsigned char *bytes = value;
    while (size > 1 && bytes[size - 1] == 0) size--;
    PpBuffer *body = &s_pthread_initializer;
    body->len = 0;
    pp_append(body, CF_STR_LIT("{{"));
    for (size_t i = 0; i < size; i++) {
        char number[8];
        snprintf(number, sizeof(number), "%u,", bytes[i]);
        pp_append(body, cf_str_cstr(number));
    }
    pp_append(body, CF_STR_LIT("}}"));
    define_macro(name, cf_str(body->data, body->len), NULL, -1, false, false);
}
#define HOST_FIELD_SIZE(tag, member) sizeof(((struct tag *)0)->member)
#define HOST_FIELD(tag, member) \
    {#member, offsetof(struct tag, member), HOST_FIELD_SIZE(tag, member), \
     HOST_FIELD_SIZE(tag, member), NULL, ((struct tag){.member = -1}).member > 0, 0}
#define HOST_TYPED(tag, member, type) \
    {#member, offsetof(struct tag, member), HOST_FIELD_SIZE(tag, member), \
     HOST_ALIGN(type), #type, false, 0}
#define HOST_NESTED(tag, member, type) HOST_TYPED(tag, member, struct type)
#define HOST_ARRAY(tag, member, type) \
    {#member, offsetof(struct tag, member), HOST_FIELD_SIZE(tag, member), \
     HOST_ALIGN(type), #type, false, HOST_FIELD_SIZE(tag, member) / sizeof(type)}
#define EMIT_HOST_STRUCT(tag, fields) \
    emit_host_struct(#tag, fields, sizeof(fields) / sizeof((fields)[0]), \
                     sizeof(struct tag), HOST_ALIGN(struct tag))

static int compare_host_fields(const void *p, const void *q) {
    size_t a = ((const HostField *)p)->off, b = ((const HostField *)q)->off;
    return (a > b) - (a < b);
}

/* The libc headers select the ABI of the calls we make. Reconstruct that
 * layout with named fields and explicit gaps, including libc's reserved space. */
static void emit_host_struct(const char *tag, HostField *fields, size_t count,
                             size_t size, size_t alignment) {
    qsort(fields, count, sizeof(*fields), compare_host_fields);
    char text[96];
    snprintf(text, sizeof(text), "struct %s {\n", tag);
    pp_emit_str(text);
    size_t end = 0, emitted_align = 1;
    for (size_t i = 0; i <= count; i++) {
        const HostField *f = i < count ? &fields[i] : NULL;
        size_t off = f ? f->off : size;
        if (off < end || (f && (off % f->align || (!f->type && f->size > 8))))
            cf_die(0, "cannot represent host struct %s layout", tag);
        if (off > end) {
            snprintf(text, sizeof(text), "unsigned char __cf_pad%zu[%zu];\n", i, off - end);
            pp_emit_str(text);
        }
        if (!f) break;
        if (f->count) snprintf(text, sizeof(text), "%s %s[%zu];\n", f->type, f->name, f->count);
        else if (f->type) snprintf(text, sizeof(text), "%s %s;\n", f->type, f->name);
        else snprintf(text, sizeof(text), "%sint%zu_t %s;\n",
                      f->is_unsigned ? "u" : "", f->size * 8, f->name);
        pp_emit_str(text);
        if (f->align > emitted_align) emitted_align = f->align;
        end = off + f->size;
    }
    if (emitted_align > alignment || size % alignment)
        cf_die(0, "cannot represent host struct %s alignment", tag);
    if (emitted_align < alignment) {
        snprintf(text, sizeof(text), "} __attribute__((aligned(%zu)));\n", alignment);
        pp_emit_str(text);
    } else {
        pp_emit_str("};\n");
    }
}

static void inject_timespec(void) {
    if (s_vhdr_seen[19]) return;
    s_vhdr_seen[19] = 1;
    HostField fields[] = { HOST_FIELD(timespec, tv_sec), HOST_FIELD(timespec, tv_nsec) };
    EMIT_HOST_STRUCT(timespec, fields);
}

static void inject_sys_types(void) {
    if (s_vhdr_seen[28]) return;
    s_vhdr_seen[28] = 1;
    char text[128];
    snprintf(text, sizeof(text),
             "typedef uint%zu_t uid_t;\ntypedef uint%zu_t gid_t;\ntypedef %sint%zu_t id_t;\n",
             8 * sizeof(uid_t), 8 * sizeof(gid_t), (id_t)-1 > 0 ? "u" : "", 8 * sizeof(id_t));
    pp_emit_str(text);
    pp_emit_str("typedef long ssize_t;\ntypedef long off_t;\ntypedef int pid_t;\n");
}

static void inject_termios(void) {
    if (s_vhdr_seen[VH_TERMIOS]) return;
    s_vhdr_seen[VH_TERMIOS] = 1;
    char text[128];
    snprintf(text, sizeof(text),
             "typedef uint%zu_t cc_t;\ntypedef uint%zu_t speed_t;\ntypedef uint%zu_t tcflag_t;\n",
             8 * sizeof(cc_t), 8 * sizeof(speed_t), 8 * sizeof(tcflag_t));
    pp_emit_str(text);
    HostField fields[] = {
        HOST_TYPED(termios, c_iflag, tcflag_t), HOST_TYPED(termios, c_oflag, tcflag_t),
        HOST_TYPED(termios, c_cflag, tcflag_t), HOST_TYPED(termios, c_lflag, tcflag_t),
        HOST_ARRAY(termios, c_cc, cc_t),
    };
    EMIT_HOST_STRUCT(termios, fields);
    DEFINE_HOST_INT(NCCS);
    DEFINE_HOST_INT(IGNBRK);
    DEFINE_HOST_INT(BRKINT);
    DEFINE_HOST_INT(PARMRK);
    DEFINE_HOST_INT(ISTRIP);
    DEFINE_HOST_INT(INLCR);
    DEFINE_HOST_INT(IGNCR);
    DEFINE_HOST_INT(ICRNL);
    DEFINE_HOST_INT(IMAXBEL);
    DEFINE_HOST_INT(IXON);
    DEFINE_HOST_INT(IXOFF);
    DEFINE_HOST_INT(IXANY);
    DEFINE_HOST_INT(CSIZE);
    DEFINE_HOST_INT(CS8);
    DEFINE_HOST_INT(CLOCAL);
    DEFINE_HOST_INT(CREAD);
    DEFINE_HOST_INT(PARENB);
    DEFINE_HOST_INT(PARODD);
    DEFINE_HOST_INT(CSTOPB);
    DEFINE_HOST_INT(OPOST);
    DEFINE_HOST_INT(ECHO);
    DEFINE_HOST_INT(ECHONL);
    DEFINE_HOST_INT(ICANON);
    DEFINE_HOST_INT(ISIG);
    DEFINE_HOST_INT(IEXTEN);
    DEFINE_HOST_INT(VMIN);
    DEFINE_HOST_INT(VTIME);
    DEFINE_HOST_INT(TCSANOW);
    DEFINE_HOST_INT(TCSADRAIN);
    DEFINE_HOST_INT(TCSAFLUSH);
    DEFINE_HOST_INT(TCIFLUSH);
    DEFINE_HOST_INT(TCOFLUSH);
    DEFINE_HOST_INT(TCIOFLUSH);
    DEFINE_HOST_INT(B9600);
#ifdef CRTSCTS
    DEFINE_MACRO("CRTSCTS", STRINGIFY_HOST(CRTSCTS));
#endif
    pp_emit_str(
        "extern int tcgetattr(int, struct termios *);\n"
        "extern int tcsetattr(int, int, const struct termios *);\n"
        "extern int tcflush(int, int);\n"
        "extern int tcdrain(int);\n"
        "extern speed_t cfgetispeed(const struct termios *);\n"
        "extern speed_t cfgetospeed(const struct termios *);\n"
        "extern int cfsetispeed(struct termios *, speed_t);\n"
        "extern int cfsetospeed(struct termios *, speed_t);\n"
        "extern void cfmakeraw(struct termios *);\n"
    );
}

static void inject_sigset(void) {
    if (s_vhdr_seen[VH_SIGSET]) return;
    s_vhdr_seen[VH_SIGSET] = 1;
#ifdef __APPLE__
    pp_emit_str("typedef uint32_t sigset_t;\n");
#else
    EMIT_HOST_OPAQUE(sigset_t);
#endif
}

static void inject_siginfo(void) {
    inject_sys_types();
    pp_emit_str("typedef struct __cf_siginfo siginfo_t;\n");
#define SIGINFO_FIELD(name, type) \
    {#name, offsetof(siginfo_t, name), sizeof(((siginfo_t *)0)->name), HOST_ALIGN(type), #type, false, 0}
    HostField fields[] = {
        SIGINFO_FIELD(si_signo, int), SIGINFO_FIELD(si_errno, int), SIGINFO_FIELD(si_code, int),
#ifdef __linux__
        {"", offsetof(siginfo_t, si_addr), sizeof(void *), HOST_ALIGN(void *),
         "union { void *si_addr; pid_t si_pid; }", false, 0},
#else
        SIGINFO_FIELD(si_addr, void *), SIGINFO_FIELD(si_pid, pid_t),
#endif
    };
#undef SIGINFO_FIELD
#ifdef __linux__
    if (offsetof(siginfo_t, si_addr) != offsetof(siginfo_t, si_pid))
        cf_die(0, "cannot represent host siginfo_t layout");
#endif
    emit_host_struct("__cf_siginfo", fields, sizeof(fields) / sizeof(fields[0]),
                     sizeof(siginfo_t), HOST_ALIGN(siginfo_t));
#ifdef TRAP_TRACE
    DEFINE_HOST_INT(TRAP_TRACE);
#endif
#ifdef TRAP_BRKPT
    DEFINE_HOST_INT(TRAP_BRKPT);
#endif
}

static void inject_sigaction(void) {
    pp_emit_str("typedef void (*__cf_sigaction_handler)(int, siginfo_t *, void *);\n");
    HostField fields[] = {
        {"", offsetof(struct sigaction, sa_handler), sizeof(void (*)(int)), HOST_ALIGN(void *),
         "union { __cf_sighandler sa_handler; __cf_sigaction_handler sa_sigaction; }", false, 0},
        HOST_TYPED(sigaction, sa_mask, sigset_t), HOST_FIELD(sigaction, sa_flags),
    };
    if (offsetof(struct sigaction, sa_sigaction) != offsetof(struct sigaction, sa_handler))
        cf_die(0, "cannot represent host sigaction handlers");
    EMIT_HOST_STRUCT(sigaction, fields);
    DEFINE_HOST_INT(SA_RESTART);
    DEFINE_HOST_INT(SA_SIGINFO);
    pp_emit_str("extern int sigaction(int, const struct sigaction *, struct sigaction *);\n");
}

static void inject_stdatomic(void) {
    if (s_vhdr_seen[VH_ATOMICS]) return;
    s_vhdr_seen[VH_ATOMICS] = 1;
    pp_emit_str(
        "typedef enum { memory_order_relaxed = 0, memory_order_consume = 1,\n"
        "    memory_order_acquire = 2, memory_order_release = 3,\n"
        "    memory_order_acq_rel = 4, memory_order_seq_cst = 5 } memory_order;\n"
        "typedef _Atomic(_Bool) atomic_bool;\n"
        "typedef _Atomic(char) atomic_char;\n"
        "typedef _Atomic(signed char) atomic_schar;\n"
        "typedef _Atomic(unsigned char) atomic_uchar;\n"
        "typedef _Atomic(short) atomic_short;\n"
        "typedef _Atomic(unsigned short) atomic_ushort;\n"
        "typedef _Atomic(int) atomic_int;\n"
        "typedef _Atomic(unsigned int) atomic_uint;\n"
        "typedef _Atomic(long) atomic_long;\n"
        "typedef _Atomic(unsigned long) atomic_ulong;\n"
        "typedef _Atomic(long long) atomic_llong;\n"
        "typedef _Atomic(unsigned long long) atomic_ullong;\n"
        "typedef _Atomic(size_t) atomic_size_t;\n"
    );
#define ATOMIC_FUNCTION(name, body, ...) \
    define_macro(CF_STR_LIT(name), CF_STR_LIT(body), (CfStr[]){__VA_ARGS__}, \
                 sizeof((CfStr[]){__VA_ARGS__}) / sizeof(CfStr), false, true)
#define ATOMIC_BINARY(name, builtin) \
    ATOMIC_FUNCTION(#name "_explicit", #builtin "(o, v, m)", CF_STR_LIT("o"), CF_STR_LIT("v"), CF_STR_LIT("m")); \
    ATOMIC_FUNCTION(#name, #builtin "(o, v, memory_order_seq_cst)", CF_STR_LIT("o"), CF_STR_LIT("v"))
#define ATOMIC_COMPARE(name, weak) \
    ATOMIC_FUNCTION(#name "_explicit", "__atomic_compare_exchange_n(o, e, v, " #weak ", s, f)", \
                    CF_STR_LIT("o"), CF_STR_LIT("e"), CF_STR_LIT("v"), CF_STR_LIT("s"), CF_STR_LIT("f")); \
    ATOMIC_FUNCTION(#name, #name "_explicit(o, e, v, memory_order_seq_cst, memory_order_seq_cst)", \
                    CF_STR_LIT("o"), CF_STR_LIT("e"), CF_STR_LIT("v"))
    ATOMIC_FUNCTION("atomic_load_explicit", "__atomic_load_n(o, m)", CF_STR_LIT("o"), CF_STR_LIT("m"));
    ATOMIC_FUNCTION("atomic_load", "__atomic_load_n(o, memory_order_seq_cst)", CF_STR_LIT("o"));
    ATOMIC_FUNCTION("atomic_init", "__atomic_store_n(o, v, memory_order_relaxed)", CF_STR_LIT("o"), CF_STR_LIT("v"));
    ATOMIC_FUNCTION("ATOMIC_VAR_INIT", "(v)", CF_STR_LIT("v"));
    ATOMIC_BINARY(atomic_store, __atomic_store_n);
    ATOMIC_BINARY(atomic_exchange, __atomic_exchange_n);
    ATOMIC_BINARY(atomic_fetch_add, __cf_atomic_fetch_add);
    ATOMIC_BINARY(atomic_fetch_sub, __cf_atomic_fetch_sub);
    ATOMIC_BINARY(atomic_fetch_and, __atomic_fetch_and);
    ATOMIC_BINARY(atomic_fetch_or, __atomic_fetch_or);
    ATOMIC_BINARY(atomic_fetch_xor, __atomic_fetch_xor);
    ATOMIC_COMPARE(atomic_compare_exchange_strong, 0);
    ATOMIC_COMPARE(atomic_compare_exchange_weak, 1);
#undef ATOMIC_COMPARE
#undef ATOMIC_BINARY
#undef ATOMIC_FUNCTION
}

#ifdef CF_HAS_ARM64_PTRACE
static void inject_arm64_ptrace(void) {
    if (s_vhdr_seen[VH_ARM64_PTRACE]) return;
    s_vhdr_seen[VH_ARM64_PTRACE] = 1;
    HostField regs[] = {
        HOST_ARRAY(user_pt_regs, regs, uint64_t), HOST_FIELD(user_pt_regs, sp),
        HOST_FIELD(user_pt_regs, pc), HOST_FIELD(user_pt_regs, pstate),
    };
    EMIT_HOST_STRUCT(user_pt_regs, regs);

    pp_emit_str("struct __cf_hwdebug_reg { uint64_t addr; uint32_t ctrl; uint32_t pad; };\n");
    HostField hwdebug[] = {
        HOST_FIELD(user_hwdebug_state, dbg_info), HOST_FIELD(user_hwdebug_state, pad),
        {"dbg_regs", offsetof(struct user_hwdebug_state, dbg_regs),
         HOST_FIELD_SIZE(user_hwdebug_state, dbg_regs), HOST_ALIGN(uint64_t), "struct __cf_hwdebug_reg", false,
         HOST_FIELD_SIZE(user_hwdebug_state, dbg_regs) / HOST_FIELD_SIZE(user_hwdebug_state, dbg_regs[0])},
    };
    EMIT_HOST_STRUCT(user_hwdebug_state, hwdebug);

#ifdef SVE_PT_SIZE
    emit_host_opaque("__cf_fpsimd_reg", sizeof(__uint128_t), HOST_ALIGN(__uint128_t));
    HostField fpsimd[] = {
        {"vregs", offsetof(struct user_fpsimd_state, vregs), HOST_FIELD_SIZE(user_fpsimd_state, vregs),
         HOST_ALIGN(__uint128_t), "__cf_fpsimd_reg", false, HOST_FIELD_SIZE(user_fpsimd_state, vregs) / sizeof(__uint128_t)},
        HOST_FIELD(user_fpsimd_state, fpsr), HOST_FIELD(user_fpsimd_state, fpcr),
        HOST_ARRAY(user_fpsimd_state, __reserved, uint32_t),
    };
    EMIT_HOST_STRUCT(user_fpsimd_state, fpsimd);
    HostField sve[] = {
        HOST_FIELD(user_sve_header, size), HOST_FIELD(user_sve_header, max_size),
        HOST_FIELD(user_sve_header, vl), HOST_FIELD(user_sve_header, max_vl),
        HOST_FIELD(user_sve_header, flags), HOST_FIELD(user_sve_header, __reserved),
    };
    EMIT_HOST_STRUCT(user_sve_header, sve);
    pp_emit_str("typedef uint32_t __u32;\n");
    DEFINE_HOST_INT(SVE_PT_REGS_MASK);
    DEFINE_HOST_INT(SVE_PT_REGS_FPSIMD);
    DEFINE_HOST_INT(SVE_PT_REGS_SVE);
    DEFINE_HOST_INT(SVE_PT_FPSIMD_OFFSET);
    define_macro(CF_STR_LIT("SVE_PT_SIZE"), CF_STR_LIT(STRINGIFY_HOST(SVE_PT_SIZE(vq, flags))),
                 (CfStr[]){CF_STR_LIT("vq"), CF_STR_LIT("flags")}, 2, false, true);
#endif
}
#endif

static void inject_select(void) {
    if (s_vhdr_seen[27]) return;
    s_vhdr_seen[27] = 1;
    fd_set probe;
    FD_ZERO(&probe);
    FD_SET(0, &probe);
    FD_SET(FD_SETSIZE - 1, &probe);
    const unsigned char *bytes = (const unsigned char *)&probe;
    if (FD_SETSIZE % 8 || FD_SETSIZE / 8 > sizeof(probe) ||
        bytes[0] != 1 || bytes[FD_SETSIZE / 8 - 1] != 128)
        cf_die(0, "cannot represent host fd_set bit order");

    EMIT_HOST_OPAQUE(fd_set);
    HostField fields[] = { HOST_FIELD(timeval, tv_sec), HOST_FIELD(timeval, tv_usec) };
    EMIT_HOST_STRUCT(timeval, fields);
    inject_timespec();
    inject_sigset();
    DEFINE_HOST_INT(FD_SETSIZE);
    CfStr args[] = {CF_STR_LIT("fd"), CF_STR_LIT("set")};
    define_macro(CF_STR_LIT("FD_SET"),
                 CF_STR_LIT("((void)((set)->__data[(fd) >> 3] |= 1U << ((fd) & 7)))"),
                 args, 2, false, true);
    define_macro(CF_STR_LIT("FD_CLR"),
                 CF_STR_LIT("((void)((set)->__data[(fd) >> 3] &= ~(1U << ((fd) & 7))))"),
                 args, 2, false, true);
    define_macro(CF_STR_LIT("FD_ISSET"),
                 CF_STR_LIT("(((set)->__data[(fd) >> 3] & (1U << ((fd) & 7))) != 0)"),
                 args, 2, false, true);
    define_macro(CF_STR_LIT("FD_ZERO"), CF_STR_LIT("((void)memset((set), 0, sizeof(fd_set)))"),
                 args + 1, 1, false, true);
    pp_emit_str(
        "extern void *memset(void *, int, size_t);\n"
        "extern int select(int, fd_set *, fd_set *, fd_set *, struct timeval *);\n"
        "extern int pselect(int, fd_set *, fd_set *, fd_set *, const struct timespec *, const sigset_t *);\n"
    );
}

static void inject_socket(void) {
    if (s_vhdr_seen[VH_SOCKET]) return;
    s_vhdr_seen[VH_SOCKET] = 1;
    inject_sys_types();
    char text[96];
    snprintf(text, sizeof(text), "typedef %sint%zu_t socklen_t;\ntypedef uint%zu_t sa_family_t;\n",
             (socklen_t)-1 > 0 ? "u" : "", 8 * sizeof(socklen_t), 8 * sizeof(sa_family_t));
    pp_emit_str(text);
    HostField address[] = {
#ifdef __APPLE__
        HOST_FIELD(sockaddr, sa_len),
#endif
        HOST_TYPED(sockaddr, sa_family, sa_family_t), HOST_ARRAY(sockaddr, sa_data, char),
    };
    EMIT_HOST_STRUCT(sockaddr, address);
    HostField linger[] = { HOST_FIELD(linger, l_onoff), HOST_FIELD(linger, l_linger) };
    EMIT_HOST_STRUCT(linger, linger);
    DEFINE_HOST_INT(AF_UNSPEC);
    DEFINE_HOST_INT(AF_UNIX);
    DEFINE_HOST_INT(AF_INET);
    DEFINE_HOST_INT(AF_INET6);
    DEFINE_HOST_INT(PF_UNIX);
#ifdef AF_CAN
    DEFINE_HOST_INT(AF_CAN);
    DEFINE_HOST_INT(PF_CAN);
#endif
    DEFINE_HOST_INT(SOCK_STREAM);
    DEFINE_HOST_INT(SOCK_DGRAM);
    DEFINE_HOST_INT(SOCK_RAW);
    DEFINE_HOST_INT(SOCK_SEQPACKET);
    DEFINE_HOST_INT(SOL_SOCKET);
    DEFINE_HOST_INT(SO_ERROR);
    DEFINE_HOST_INT(SO_LINGER);
    DEFINE_HOST_INT(SO_RCVTIMEO);
    DEFINE_HOST_INT(SO_REUSEADDR);
    DEFINE_HOST_INT(SO_SNDBUF);
    DEFINE_HOST_INT(SHUT_RD);
    DEFINE_HOST_INT(SHUT_WR);
    DEFINE_HOST_INT(SHUT_RDWR);
    DEFINE_HOST_INT(MSG_PEEK);
    DEFINE_HOST_INT(MSG_DONTWAIT);
#ifdef MSG_NOSIGNAL
    DEFINE_HOST_INT(MSG_NOSIGNAL);
#endif
    pp_emit_str(
        "extern int socket(int, int, int);\n"
        "extern int socketpair(int, int, int, int *);\n"
        "extern int bind(int, const struct sockaddr *, socklen_t);\n"
        "extern int connect(int, const struct sockaddr *, socklen_t);\n"
        "extern int listen(int, int);\n"
        "extern int accept(int, struct sockaddr *, socklen_t *);\n"
        "extern int getsockname(int, struct sockaddr *, socklen_t *);\n"
        "extern int getpeername(int, struct sockaddr *, socklen_t *);\n"
        "extern int getsockopt(int, int, int, void *, socklen_t *);\n"
        "extern int setsockopt(int, int, int, const void *, socklen_t);\n"
        "extern int shutdown(int, int);\n"
        "extern ssize_t send(int, const void *, size_t, int);\n"
        "extern ssize_t recv(int, void *, size_t, int);\n"
        "extern ssize_t sendto(int, const void *, size_t, int, const struct sockaddr *, socklen_t);\n"
        "extern ssize_t recvfrom(int, void *, size_t, int, struct sockaddr *, socklen_t *);\n"
    );
}

static void inject_inet(void) {
    if (s_vhdr_seen[VH_INET]) return;
    s_vhdr_seen[VH_INET] = 1;
    inject_socket();
    pp_emit_str("typedef uint16_t in_port_t;\ntypedef uint32_t in_addr_t;\n");
    HostField address[] = { HOST_TYPED(in_addr, s_addr, in_addr_t) };
    EMIT_HOST_STRUCT(in_addr, address);
    HostField endpoint[] = {
#ifdef __APPLE__
        HOST_FIELD(sockaddr_in, sin_len),
#endif
        HOST_TYPED(sockaddr_in, sin_family, sa_family_t),
        HOST_TYPED(sockaddr_in, sin_port, in_port_t), HOST_NESTED(sockaddr_in, sin_addr, in_addr),
    };
    EMIT_HOST_STRUCT(sockaddr_in, endpoint);
    DEFINE_HOST_INT(IPPROTO_IP);
    DEFINE_HOST_INT(IPPROTO_TCP);
    DEFINE_HOST_INT(IPPROTO_UDP);
    DEFINE_HOST_INT(IPPROTO_IPV6);
    DEFINE_MACRO("INADDR_ANY", STRINGIFY_HOST(INADDR_ANY));
    DEFINE_MACRO("INADDR_LOOPBACK", STRINGIFY_HOST(INADDR_LOOPBACK));
    DEFINE_MACRO("INADDR_BROADCAST", STRINGIFY_HOST(INADDR_BROADCAST));
    DEFINE_MACRO("INADDR_NONE", STRINGIFY_HOST(INADDR_NONE));
    pp_emit_str(
        "extern uint32_t htonl(uint32_t);\n"
        "extern uint16_t htons(uint16_t);\n"
        "extern uint32_t ntohl(uint32_t);\n"
        "extern uint16_t ntohs(uint16_t);\n"
    );
}

static void inject_tm(void) {
    HostField fields[] = {
        HOST_FIELD(tm, tm_sec), HOST_FIELD(tm, tm_min), HOST_FIELD(tm, tm_hour),
        HOST_FIELD(tm, tm_mday), HOST_FIELD(tm, tm_mon), HOST_FIELD(tm, tm_year),
        HOST_FIELD(tm, tm_wday), HOST_FIELD(tm, tm_yday), HOST_FIELD(tm, tm_isdst),
        HOST_FIELD(tm, tm_gmtoff), HOST_TYPED(tm, tm_zone, const char *),
    };
    EMIT_HOST_STRUCT(tm, fields);
}

static void inject_stat(void) {
    inject_timespec();
    HostField fields[] = {
        HOST_FIELD(stat, st_dev), HOST_FIELD(stat, st_ino), HOST_FIELD(stat, st_mode),
        HOST_FIELD(stat, st_nlink), HOST_FIELD(stat, st_uid), HOST_FIELD(stat, st_gid),
        HOST_FIELD(stat, st_rdev), HOST_FIELD(stat, st_size), HOST_FIELD(stat, st_blocks),
        HOST_FIELD(stat, st_blksize),
#ifdef __APPLE__
        HOST_NESTED(stat, st_atimespec, timespec), HOST_NESTED(stat, st_mtimespec, timespec),
        HOST_NESTED(stat, st_ctimespec, timespec), HOST_NESTED(stat, st_birthtimespec, timespec),
        HOST_FIELD(stat, st_flags), HOST_FIELD(stat, st_gen), HOST_FIELD(stat, st_lspare),
        HOST_ARRAY(stat, st_qspare, int64_t),
#else
        HOST_NESTED(stat, st_atim, timespec), HOST_NESTED(stat, st_mtim, timespec),
        HOST_NESTED(stat, st_ctim, timespec),
#endif
    };
    EMIT_HOST_STRUCT(stat, fields);
#ifdef __APPLE__
    DEFINE_MACRO("st_atim", "st_atimespec");
    DEFINE_MACRO("st_mtim", "st_mtimespec");
    DEFINE_MACRO("st_ctim", "st_ctimespec");
#endif
    DEFINE_MACRO("st_atime", "st_atim.tv_sec");
    DEFINE_MACRO("st_mtime", "st_mtim.tv_sec");
    DEFINE_MACRO("st_ctime", "st_ctim.tv_sec");
    DEFINE_UINT_MACRO(S_IFMT);
    DEFINE_UINT_MACRO(S_IFREG);
    DEFINE_UINT_MACRO(S_IFDIR);
    DEFINE_UINT_MACRO(S_IFCHR);
    DEFINE_UINT_MACRO(S_IFBLK);
    DEFINE_UINT_MACRO(S_IFIFO);
    DEFINE_UINT_MACRO(S_IFLNK);
    DEFINE_UINT_MACRO(S_IFSOCK);
    DEFINE_UINT_MACRO(S_IRUSR);
    DEFINE_UINT_MACRO(S_IWUSR);
    DEFINE_UINT_MACRO(S_IXUSR);
    DEFINE_UINT_MACRO(S_IRWXU);
    DEFINE_UINT_MACRO(S_IRGRP);
    DEFINE_UINT_MACRO(S_IWGRP);
    DEFINE_UINT_MACRO(S_IXGRP);
    DEFINE_UINT_MACRO(S_IRWXG);
    DEFINE_UINT_MACRO(S_IROTH);
    DEFINE_UINT_MACRO(S_IWOTH);
    DEFINE_UINT_MACRO(S_IXOTH);
    DEFINE_UINT_MACRO(S_IRWXO);
    DEFINE_UINT_MACRO(S_ISUID);
    DEFINE_UINT_MACRO(S_ISGID);
    DEFINE_UINT_MACRO(S_ISVTX);
    const CfStr mode = CF_STR_LIT("m");
#define DEFINE_MODE_TEST(name, kind) \
    define_macro(CF_STR_LIT(#name), CF_STR_LIT("(((m) & S_IFMT) == " #kind ")"), &mode, 1, false, true)
    DEFINE_MODE_TEST(S_ISREG, S_IFREG);
    DEFINE_MODE_TEST(S_ISDIR, S_IFDIR);
    DEFINE_MODE_TEST(S_ISCHR, S_IFCHR);
    DEFINE_MODE_TEST(S_ISBLK, S_IFBLK);
    DEFINE_MODE_TEST(S_ISFIFO, S_IFIFO);
    DEFINE_MODE_TEST(S_ISLNK, S_IFLNK);
    DEFINE_MODE_TEST(S_ISSOCK, S_IFSOCK);
#undef DEFINE_MODE_TEST
}

static void inject_dirent(void) {
    HostField fields[] = {
        HOST_FIELD(dirent, d_ino), HOST_ARRAY(dirent, d_name, char),
#if defined(__APPLE__)
        HOST_FIELD(dirent, d_namlen),
#if __DARWIN_64_BIT_INO_T
        HOST_FIELD(dirent, d_seekoff),
#endif
#elif defined(_DIRENT_HAVE_D_OFF)
        HOST_FIELD(dirent, d_off),
#endif
#if defined(__APPLE__) || defined(_DIRENT_HAVE_D_RECLEN)
        HOST_FIELD(dirent, d_reclen),
#endif
#if defined(__APPLE__) || defined(_DIRENT_HAVE_D_TYPE)
        HOST_FIELD(dirent, d_type),
#endif
    };
    EMIT_HOST_STRUCT(dirent, fields);
    pp_emit_str(
        "typedef struct __cf_dir DIR;\n"
        "extern DIR *opendir(const char *);\n"
        "extern struct dirent *readdir(DIR *);\n"
        "extern int closedir(DIR *);\n"
    );
}

static void inject_integer_literals(void) {
    const CfStr value = CF_STR_LIT("n");
#define DEFINE_LITERAL(name, suffix) \
    define_macro(CF_STR_LIT(name), CF_STR_LIT("n" suffix), &value, 1, false, true)
    DEFINE_LITERAL("INT8_C", "");
    DEFINE_LITERAL("UINT8_C", "");
    DEFINE_LITERAL("INT16_C", "");
    DEFINE_LITERAL("UINT16_C", "");
    DEFINE_LITERAL("INT32_C", "");
    DEFINE_LITERAL("UINT32_C", " ## U");
    DEFINE_LITERAL("INT64_C", " ## L");
    DEFINE_LITERAL("UINT64_C", " ## UL");
    DEFINE_LITERAL("INTMAX_C", " ## L");
    DEFINE_LITERAL("UINTMAX_C", " ## UL");
#undef DEFINE_LITERAL
}

static bool inject_virtual_header(CfStr hdr) {
    if (cf_str_eq(hdr, CF_STR_LIT("assert.h"))) {
        const CfStr expr = CF_STR_LIT("condition");
        if (find_macro(CF_STR_LIT("NDEBUG")) >= 0) {
            define_macro(CF_STR_LIT("assert"), CF_STR_LIT("((void)0)"), &expr, 1, false, true);
        } else {
            inject_virtual_header(CF_STR_LIT("stdio.h"));
            inject_virtual_header(CF_STR_LIT("stdlib.h"));
            define_macro(CF_STR_LIT("assert"),
                CF_STR_LIT("((void)((condition) || (fprintf(stderr, "
                           "\"%s:%d: %s: Assertion '%s' failed.\\n\", "
                           "__FILE__, __LINE__, __func__, #condition), abort(), 0)))"),
                &expr, 1, false, true);
        }
    } else if (cf_str_eq(hdr, CF_STR_LIT("stdint.h")) || cf_str_eq(hdr, CF_STR_LIT("stddef.h")) ||
        cf_str_eq(hdr, CF_STR_LIT("stdbool.h")) || cf_str_eq(hdr, CF_STR_LIT("limits.h"))) {
        if (!s_vhdr_seen[0]) {
            s_vhdr_seen[0] = 1;
            inject_integer_literals();
            pp_emit_str("typedef int64_t intmax_t;\ntypedef uint64_t uintmax_t;\n");
#ifdef PATH_MAX
            DEFINE_HOST_INT(PATH_MAX);
#endif
            DEFINE_MACRO("offsetof", "__builtin_offsetof");
            DEFINE_MACRO("INT8_MIN",   "(-128)");
            DEFINE_MACRO("INT8_MAX",   "127");
            DEFINE_MACRO("UINT8_MAX",  "255");
            DEFINE_MACRO("INT16_MIN",  "(-32768)");
            DEFINE_MACRO("INT16_MAX",  "32767");
            DEFINE_MACRO("UINT16_MAX", "65535");
            DEFINE_MACRO("INT32_MIN",  "(-2147483647 - 1)");
            DEFINE_MACRO("INT32_MAX",  "2147483647");
            DEFINE_MACRO("UINT32_MAX", "4294967295U");
            DEFINE_MACRO("INT64_MAX",  "9223372036854775807LL");
            DEFINE_MACRO("INT64_MIN",  "(-9223372036854775807LL - 1)");
            DEFINE_MACRO("UINT64_MAX", "18446744073709551615ULL");
            DEFINE_MACRO("INTPTR_MIN", "INT64_MIN");
            DEFINE_MACRO("INTPTR_MAX", "INT64_MAX");
            DEFINE_MACRO("UINTPTR_MAX", "UINT64_MAX");
            DEFINE_MACRO("INTMAX_MIN", "INT64_MIN");
            DEFINE_MACRO("INTMAX_MAX", "INT64_MAX");
            DEFINE_MACRO("UINTMAX_MAX", "UINT64_MAX");
            DEFINE_MACRO("INT_MAX",    "2147483647");
            DEFINE_MACRO("INT_MIN",    "(-2147483647 - 1)");
            DEFINE_MACRO("UINT_MAX",   "4294967295U");
            DEFINE_MACRO("CHAR_BIT",   "8");
            DEFINE_MACRO("CHAR_MIN",   "(-128)");
            DEFINE_MACRO("CHAR_MAX",   "127");
            DEFINE_MACRO("SCHAR_MIN",  "(-128)");
            DEFINE_MACRO("SCHAR_MAX",  "127");
            DEFINE_MACRO("UCHAR_MAX",  "255");
            DEFINE_MACRO("SHRT_MIN",   "(-32768)");
            DEFINE_MACRO("SHRT_MAX",   "32767");
            DEFINE_MACRO("USHRT_MAX",  "65535");
            DEFINE_MACRO("LONG_MIN",   "(-9223372036854775807L - 1)");
            DEFINE_MACRO("LONG_MAX",   "9223372036854775807L");
            DEFINE_MACRO("ULONG_MAX",  "18446744073709551615UL");
            DEFINE_MACRO("SIZE_MAX",   "18446744073709551615ULL");
        }
    } else if (cf_str_eq(hdr, CF_STR_LIT("inttypes.h"))) {
        if (!s_vhdr_seen[21]) {
            s_vhdr_seen[21] = 1;
            inject_virtual_header(CF_STR_LIT("stdint.h"));
            DEFINE_PRI_WIDTH(8);
            DEFINE_PRI_WIDTH(16);
            DEFINE_PRI_WIDTH(32);
            DEFINE_PRI_WIDTH(64);
            DEFINE_PRI_WIDTH(MAX);
            DEFINE_PRI_WIDTH(PTR);
        }
    } else if (cf_str_eq(hdr, CF_STR_LIT("stdatomic.h"))) {
        if (g_cf.target_arch == ARCH_ARM64 && !(g_cf.cli_flags & CLI_VERILOG))
            inject_stdatomic();
    } else if (cf_str_eq(hdr, CF_STR_LIT("stdalign.h"))) {
        if (!s_vhdr_seen[18]) {
            s_vhdr_seen[18] = 1;
            DEFINE_MACRO("alignof", "_Alignof");
            DEFINE_MACRO("__alignof_is_defined", "1");
            DEFINE_MACRO("alignas", "_Alignas");
            DEFINE_MACRO("__alignas_is_defined", "1");
        }
    } else if (cf_str_eq(hdr, CF_STR_LIT("math.h"))) {
        if (!s_vhdr_seen[1]) {
            s_vhdr_seen[1] = 1;
            DEFINE_MACRO("M_PI", "3.14159265358979323846");
            DEFINE_MACRO("M_E",  "2.71828182845904523536");
            DEFINE_MACRO("INFINITY", "__cf_float_infinity");
            DEFINE_MACRO("NAN", "__cf_float_nan");
            define_macro(CF_STR_LIT("isinf"), CF_STR_LIT("__builtin_isinf(x)"),
                         (CfStr[]){CF_STR_LIT("x")}, 1, false, true);
            define_macro(CF_STR_LIT("isnan"), CF_STR_LIT("__builtin_isnan(x)"),
                         (CfStr[]){CF_STR_LIT("x")}, 1, false, true);
            define_macro(CF_STR_LIT("isfinite"), CF_STR_LIT("__builtin_isfinite(x)"),
                         (CfStr[]){CF_STR_LIT("x")}, 1, false, true);
            define_macro(CF_STR_LIT("signbit"), CF_STR_LIT("__builtin_signbit(x)"),
                         (CfStr[]){CF_STR_LIT("x")}, 1, false, true);
            pp_emit_str(
                "extern double sqrt(double);\n"
                "extern double cbrt(double);\n"
                "extern double hypot(double, double);\n"
                "extern double fabs(double);\n"
                "extern double copysign(double, double);\n"
                "extern double floor(double);\n"
                "extern double ceil(double);\n"
                "extern double round(double);\n"
                "extern double trunc(double);\n"
                "extern long lrint(double);\n"
                "extern double sin(double);\n"
                "extern double cos(double);\n"
                "extern double tan(double);\n"
                "extern double asin(double);\n"
                "extern double acos(double);\n"
                "extern double atan(double);\n"
                "extern double atan2(double, double);\n"
                "extern double sinh(double);\n"
                "extern double cosh(double);\n"
                "extern double tanh(double);\n"
                "extern double asinh(double);\n"
                "extern double acosh(double);\n"
                "extern double atanh(double);\n"
                "extern double pow(double, double);\n"
                "extern double exp(double);\n"
                "extern double exp2(double);\n"
                "extern double expm1(double);\n"
                "extern double log(double);\n"
                "extern double log1p(double);\n"
                "extern double log2(double);\n"
                "extern double log10(double);\n"
                "extern double fmod(double, double);\n"
                "extern double modf(double, double *);\n"
                "extern double fma(double, double, double);\n"
                "extern double scalbn(double, int);\n"
                "extern double ldexp(double, int);\n"
                "extern double frexp(double, int *);\n"
                "extern float sqrtf(float);\n"
                "extern float fabsf(float);\n"
                "extern float floorf(float);\n"
                "extern float roundf(float);\n"
                "extern float sinf(float);\n"
                "extern float cosf(float);\n"
                "extern float powf(float, float);\n"
                "extern float fmaf(float, float, float);\n"
            );
            if (cf_uses_arm_quad() || (CF_ABI_DARWIN && g_cf.target_arch == ARCH_ARM64)) {
                pp_emit_str(
                    "extern long double ldexpl(long double, int);\n"
                    "extern long double frexpl(long double, int *);\n"
                    "extern long double fabsl(long double);\n"
                );
            }
        }
    } else if (cf_str_eq(hdr, CF_STR_LIT("stdio.h"))) {
        if (!s_vhdr_seen[2]) {
            s_vhdr_seen[2] = 1;
            DEFINE_MACRO("EOF", "(-1)");
            DEFINE_HOST_INT(BUFSIZ);
            DEFINE_HOST_INT(_IOFBF);
            DEFINE_HOST_INT(_IOLBF);
            DEFINE_HOST_INT(_IONBF);
            DEFINE_MACRO("SEEK_SET", "0");
            DEFINE_MACRO("SEEK_CUR", "1");
            DEFINE_MACRO("SEEK_END", "2");
            pp_emit_str(
                "typedef void FILE;\n"
                "extern int printf(const char *, ...);\n"
                "extern int fprintf(void *, const char *, ...);\n"
                "extern int snprintf(char *, size_t, const char *, ...);\n"
                "extern int sprintf(char *, const char *, ...);\n"
                "extern int puts(const char *);\n"
                "extern void perror(const char *);\n"
                "extern int fputs(const char *, void *);\n"
                "extern int putchar(int);\n"
                "extern int getchar(void);\n"
                "extern int fputc(int, void *);\n"
                "extern int fgetc(void *);\n"
                "extern int getc(void *);\n"
                "extern void rewind(void *);\n"
                "extern char *fgets(char *, int, void *);\n"
                "extern int fileno(void *);\n"
                "extern int feof(void *);\n"
                "extern int ferror(void *);\n"
                "extern void clearerr(void *);\n"
                "extern int ungetc(int, void *);\n"
                "extern void *fopen(const char *, const char *);\n"
                "extern FILE *freopen(const char *, const char *, FILE *);\n"
                "extern void *popen(const char *, const char *);\n"
                "extern int pclose(void *);\n"
                "extern size_t fread(void *, size_t, size_t, void *);\n"
                "extern size_t fwrite(const void *, size_t, size_t, void *);\n"
                "extern int fclose(void *);\n"
                "extern int fflush(void *);\n"
                "extern int setvbuf(FILE *, char *, int, size_t);\n"
                "extern int fseek(void *, long, int);\n"
                "extern long ftell(void *);\n"
                "extern int remove(const char *);\n"
                "extern int rename(const char *, const char *);\n"
                "extern int sscanf(const char *, const char *, ...);\n"
                "extern int fscanf(void *, const char *, ...);\n"
                "extern int vsnprintf(char *, size_t, const char *, va_list);\n"
                "extern int vsprintf(char *, const char *, va_list);\n"
                "extern int vfprintf(void *, const char *, va_list);\n"
                "extern int vprintf(const char *, va_list);\n"
                "extern void *stdin;\n"
                "extern void *stdout;\n"
                "extern void *stderr;\n"
            );
        }
    } else if (cf_str_eq(hdr, CF_STR_LIT("wchar.h"))) {
        if (!s_vhdr_seen[25]) {
            s_vhdr_seen[25] = 1;
            pp_emit_str(
                "extern size_t wcslen(const wchar_t *);\n"
                "extern int wcscmp(const wchar_t *, const wchar_t *);\n"
            );
        }
    } else if (cf_str_eq(hdr, CF_STR_LIT("alloca.h"))) {
        DEFINE_MACRO("alloca", "__builtin_alloca");
#ifdef __linux__
    } else if (cf_str_eq(hdr, CF_STR_LIT("malloc.h"))) {
        if (!s_vhdr_seen[VH_MALLOC]) {
            s_vhdr_seen[VH_MALLOC] = 1;
            inject_virtual_header(CF_STR_LIT("stdlib.h"));
            pp_emit_str("extern size_t malloc_usable_size(void *);\n");
        }
#endif
    } else if (cf_str_eq(hdr, CF_STR_LIT("stdlib.h"))) {
        if (!s_vhdr_seen[3]) {
            s_vhdr_seen[3] = 1;
#ifdef __linux__
            inject_virtual_header(CF_STR_LIT("alloca.h"));
#endif
            DEFINE_MACRO("EXIT_SUCCESS", "0");
            DEFINE_MACRO("EXIT_FAILURE", "1");
            pp_emit_str(
                "extern void *malloc(size_t);\n"
                "extern void *calloc(size_t, size_t);\n"
                "extern void *realloc(void *, size_t);\n"
                "extern void free(void *);\n"
                "extern char *getenv(const char *);\n"
                "extern int setenv(const char *, const char *, int);\n"
                "extern int unsetenv(const char *);\n"
                "extern char *realpath(const char *, char *);\n"
                "extern int mkstemp(char *);\n"
                "extern char *mkdtemp(char *);\n"
                "extern size_t mbstowcs(wchar_t *, const char *, size_t);\n"
                "extern size_t wcstombs(char *, const wchar_t *, size_t);\n"
                "extern int atoi(const char *);\n"
                "extern long atol(const char *);\n"
                "extern long long atoll(const char *);\n"
                "extern double atof(const char *);\n"
                /* The strto* family: same job as ato*, but they report where the
                   number ended and (for strtol/strtoull) take a base. */
                "extern long strtol(const char *, char **, int);\n"
                "extern unsigned long strtoul(const char *, char **, int);\n"
                "extern long long strtoll(const char *, char **, int);\n"
                "extern unsigned long long strtoull(const char *, char **, int);\n"
                "extern float strtof(const char *, char **);\n"
                "extern double strtod(const char *, char **);\n"
                "extern void exit(int);\n"
                "extern int atexit(void (*)(void));\n"
                "extern void abort(void);\n"
                "extern int rand(void);\n"
                "extern void srand(unsigned int);\n"
                "extern long random(void);\n"
                "extern void srandom(unsigned int);\n"
                "extern int abs(int);\n"
                "extern long long llabs(long long);\n"
                "extern void qsort(void *, size_t, size_t, int (*)(const void *, const void *));\n"
                "extern void *bsearch(const void *, const void *, size_t, size_t, int (*)(const void *, const void *));\n"
                "extern int system(const char *);\n"
                "extern int mkdir(const char *, unsigned int);\n"
            );
#if defined(__APPLE__) || __GLIBC__ > 2 || (__GLIBC__ == 2 && __GLIBC_MINOR__ >= 36)
            pp_emit_str("extern uint32_t arc4random_uniform(uint32_t);\n");
#endif
        }
    } else if (cf_str_eq(hdr, CF_STR_LIT("string.h"))) {
        if (!s_vhdr_seen[4]) {
            s_vhdr_seen[4] = 1;
            pp_emit_str(
                "extern void *memcpy(void *, const void *, size_t);\n"
                "extern void *memmove(void *, const void *, size_t);\n"
                "extern void *memset(void *, int, size_t);\n"
                "extern int memcmp(const void *, const void *, size_t);\n"
                "extern void *memchr(const void *, int, size_t);\n"
                "extern void *memmem(const void *, size_t, const void *, size_t);\n"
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
                "extern size_t strnlen(const char *, size_t);\n"
                "extern char *strerror(int);\n"
                "extern int strcasecmp(const char *, const char *);\n"
                "extern int strncasecmp(const char *, const char *, size_t);\n"
            );
#ifdef __linux__
            pp_emit_str("extern void explicit_bzero(void *, size_t);\n");
#endif
        }
    } else if (cf_str_eq(hdr, CF_STR_LIT("errno.h"))) {
        if (!s_vhdr_seen[7]) {
            s_vhdr_seen[7] = 1;
            DEFINE_HOST_INT(ENOENT);
            DEFINE_HOST_INT(ENOEXEC);
            DEFINE_HOST_INT(ENOSYS);
            DEFINE_HOST_INT(ENAMETOOLONG);
            DEFINE_HOST_INT(EPERM);
            DEFINE_HOST_INT(ESRCH);
            DEFINE_HOST_INT(ECHILD);
            DEFINE_HOST_INT(EINTR);
            DEFINE_HOST_INT(EIO);
            DEFINE_HOST_INT(EAGAIN);
            DEFINE_HOST_INT(EWOULDBLOCK);
            DEFINE_HOST_INT(EBADF);
            DEFINE_HOST_INT(EINPROGRESS);
            DEFINE_HOST_INT(ETIMEDOUT);
            DEFINE_HOST_INT(EADDRINUSE);
            DEFINE_HOST_INT(EACCES);
            DEFINE_HOST_INT(EEXIST);
            DEFINE_HOST_INT(ENOTDIR);
            DEFINE_HOST_INT(ENOTTY);
            DEFINE_HOST_INT(EISDIR);
            DEFINE_HOST_INT(EINVAL);
            DEFINE_HOST_INT(EPIPE);
            DEFINE_HOST_INT(ESPIPE);
            DEFINE_HOST_INT(ENOSPC);
            DEFINE_HOST_INT(EDOM);
            DEFINE_HOST_INT(EILSEQ);
            DEFINE_HOST_INT(ERANGE);
#ifdef ELIBACC
            DEFINE_HOST_INT(ELIBACC);
            DEFINE_HOST_INT(ELIBBAD);
            DEFINE_HOST_INT(ELIBSCN);
            DEFINE_HOST_INT(ELIBMAX);
            DEFINE_HOST_INT(ELIBEXEC);
#endif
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
    } else if (cf_str_eq(hdr, CF_STR_LIT("ctype.h"))) {
        if (!s_vhdr_seen[6]) {
            s_vhdr_seen[6] = 1;
            pp_emit_str(
                "extern int isalnum(int);\n"
                "extern int isalpha(int);\n"
                "extern int isascii(int);\n"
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
    } else if (cf_str_eq(hdr, CF_STR_LIT("time.h"))) {
        if (!s_vhdr_seen[5]) {
            s_vhdr_seen[5] = 1;
#ifdef __APPLE__
            DEFINE_MACRO("CLOCK_REALTIME",  "0");
            DEFINE_MACRO("CLOCK_MONOTONIC", "6");
#else
            DEFINE_MACRO("CLOCK_REALTIME",  "0");
            DEFINE_MACRO("CLOCK_MONOTONIC", "1");
#endif
            inject_timespec();
            inject_tm();
            pp_emit_str(
                "typedef long time_t;\n"
                "extern int clock_gettime(int, struct timespec *);\n"
                "extern time_t time(time_t *);\n"
                "extern time_t mktime(struct tm *);\n"
                "extern struct tm *gmtime(const time_t *);\n"
                "extern struct tm *localtime(const time_t *);\n"
                "extern struct tm *localtime_r(const time_t *, struct tm *);\n"
                "extern struct tm *gmtime_r(const time_t *, struct tm *);\n"
                "extern size_t strftime(char *, size_t, const char *, const struct tm *);\n"
                "extern char *asctime_r(const struct tm *, char *);\n"
                "extern char *ctime_r(const time_t *, char *);\n"
            );
#ifdef __linux__
            DEFINE_HOST_INT(TIMER_ABSTIME);
            pp_emit_str("extern int clock_nanosleep(int, int, const struct timespec *, struct timespec *);\n");
#endif
        }
    } else if (cf_str_eq(hdr, CF_STR_LIT("cfabric/mmio.h")) || cf_str_eq(hdr, CF_STR_LIT("mmio.h"))) {
        /* Intrinsics recognized natively by c_synth.c */

    /* ---- Hosted / POSIX surface ------------------------------------------
     * Only real host symbols are declared, and every constant is taken from the
     * platform headers rather than remembered: these files describe an ABI, and
     * a wrong layout or mutex initialiser can corrupt memory at run time.
     *
     * On a target with no host libc (wasm, --bare-metal, Verilog) these resolve
     * to nothing, and the emit stage reports
     * `unresolved external symbol 'X' (not available for this target)`. */
    } else if (cf_str_eq(hdr, CF_STR_LIT("sys/types.h"))) {
        inject_sys_types();
    } else if (cf_str_eq(hdr, CF_STR_LIT("termios.h"))) {
        inject_termios();
    } else if (cf_str_eq(hdr, CF_STR_LIT("sys/socket.h"))) {
        inject_socket();
    } else if (cf_str_eq(hdr, CF_STR_LIT("net/if.h"))) {
        if (!s_vhdr_seen[VH_NET_IF]) {
            s_vhdr_seen[VH_NET_IF] = 1;
            DEFINE_HOST_INT(IF_NAMESIZE);
#ifdef IFNAMSIZ
            DEFINE_HOST_INT(IFNAMSIZ);
#endif
#ifdef __linux__
            HostField fields[] = { HOST_ARRAY(ifreq, ifr_name, char), HOST_FIELD(ifreq, ifr_ifindex) };
            EMIT_HOST_STRUCT(ifreq, fields);
#endif
            pp_emit_str("extern unsigned int if_nametoindex(const char *);\n"
                        "extern char *if_indextoname(unsigned int, char *);\n");
        }
    } else if (cf_str_eq(hdr, CF_STR_LIT("sys/un.h"))) {
        if (!s_vhdr_seen[VH_UNIX]) {
            s_vhdr_seen[VH_UNIX] = 1;
            inject_socket();
            HostField fields[] = {
#ifdef __APPLE__
                HOST_FIELD(sockaddr_un, sun_len),
#endif
                HOST_TYPED(sockaddr_un, sun_family, sa_family_t), HOST_ARRAY(sockaddr_un, sun_path, char),
            };
            EMIT_HOST_STRUCT(sockaddr_un, fields);
        }
    } else if (cf_str_eq(hdr, CF_STR_LIT("netinet/in.h"))) {
        inject_inet();
    } else if (cf_str_eq(hdr, CF_STR_LIT("netinet/tcp.h"))) {
        inject_inet();
        DEFINE_HOST_INT(TCP_NODELAY);
    } else if (cf_str_eq(hdr, CF_STR_LIT("arpa/inet.h"))) {
        if (!s_vhdr_seen[VH_ARPA_INET]) {
            s_vhdr_seen[VH_ARPA_INET] = 1;
            inject_inet();
            pp_emit_str(
                "extern in_addr_t inet_addr(const char *);\n"
                "extern int inet_pton(int, const char *, void *);\n"
                "extern const char *inet_ntop(int, const void *, char *, socklen_t);\n"
            );
        }
    } else if (cf_str_eq(hdr, CF_STR_LIT("netdb.h"))) {
        if (!s_vhdr_seen[VH_NETDB]) {
            s_vhdr_seen[VH_NETDB] = 1;
            inject_inet();
            HostField addresses[] = {
                HOST_FIELD(addrinfo, ai_flags), HOST_FIELD(addrinfo, ai_family),
                HOST_FIELD(addrinfo, ai_socktype), HOST_FIELD(addrinfo, ai_protocol),
                HOST_TYPED(addrinfo, ai_addrlen, socklen_t), HOST_TYPED(addrinfo, ai_addr, struct sockaddr *),
                HOST_TYPED(addrinfo, ai_canonname, char *), HOST_TYPED(addrinfo, ai_next, struct addrinfo *),
            };
            EMIT_HOST_STRUCT(addrinfo, addresses);
            HostField services[] = {
                HOST_TYPED(servent, s_name, char *), HOST_TYPED(servent, s_aliases, char **),
                HOST_FIELD(servent, s_port), HOST_TYPED(servent, s_proto, char *),
            };
            EMIT_HOST_STRUCT(servent, services);
            DEFINE_HOST_INT(AI_PASSIVE);
            DEFINE_HOST_INT(AI_CANONNAME);
            DEFINE_HOST_INT(AI_NUMERICHOST);
            DEFINE_HOST_INT(AI_NUMERICSERV);
            pp_emit_str(
                "extern int getaddrinfo(const char *, const char *, const struct addrinfo *, struct addrinfo **);\n"
                "extern void freeaddrinfo(struct addrinfo *);\n"
                "extern const char *gai_strerror(int);\n"
                "extern struct servent *getservbyname(const char *, const char *);\n"
                "extern struct servent *getservbyport(int, const char *);\n"
            );
        }
    } else if (cf_str_eq(hdr, CF_STR_LIT("unistd.h"))) {
        if (!s_vhdr_seen[8]) {
            s_vhdr_seen[8] = 1;
            inject_sys_types();
            DEFINE_MACRO("STDIN_FILENO",  "0");
            DEFINE_MACRO("STDOUT_FILENO", "1");
            DEFINE_MACRO("STDERR_FILENO", "2");
            DEFINE_HOST_INT(F_OK);
            DEFINE_HOST_INT(R_OK);
            DEFINE_HOST_INT(W_OK);
            DEFINE_HOST_INT(X_OK);
            DEFINE_HOST_INT(_SC_NPROCESSORS_ONLN);
            DEFINE_HOST_INT(_SC_PAGESIZE);
            pp_emit_str(
                "extern ssize_t read(int, void *, size_t);\n"
                "extern ssize_t write(int, const void *, size_t);\n"
                "extern ssize_t pread(int, void *, size_t, off_t);\n"
                "extern ssize_t pwrite(int, const void *, size_t, off_t);\n"
                "extern off_t lseek(int, off_t, int);\n"
                "extern int truncate(const char *, off_t);\n"
                "extern int ftruncate(int, off_t);\n"
                "extern int fsync(int);\n"
                "extern void sync(void);\n"
                "extern int close(int);\n"
                "extern int dup(int);\n"
                "extern int pipe(int *);\n"
                "extern long sysconf(int);\n"
                "extern int getpagesize(void);\n"
                "extern int isatty(int);\n"
                "extern char *ttyname(int);\n"
                "extern int ttyname_r(int, char *, size_t);\n"
                "extern int chdir(const char *);\n"
                "extern int chroot(const char *);\n"
                "extern char *getcwd(char *, size_t);\n"
                "extern int access(const char *, int);\n"
                "extern int rmdir(const char *);\n"
                "extern ssize_t readlink(const char *, char *, size_t);\n"
                "extern int unlink(const char *);\n"
                "extern unsigned int sleep(unsigned int);\n"
                "extern unsigned int alarm(unsigned int);\n"
                "extern int usleep(unsigned int);\n"
                "extern int pause(void);\n"
                "extern int nice(int);\n"
                "extern int getpid(void);\n"
                "extern pid_t getpgid(pid_t);\n"
                "extern uid_t getuid(void);\n"
                "extern uid_t geteuid(void);\n"
                "extern gid_t getgid(void);\n"
                "extern gid_t getegid(void);\n"
                "extern int setuid(uid_t);\n"
                "extern int seteuid(uid_t);\n"
                "extern int setgid(gid_t);\n"
                "extern int setegid(gid_t);\n"
                "extern pid_t setsid(void);\n"
                /* Used by the parallel --link workers. */
                "extern int fork(void);\n"
                "extern int dup2(int, int);\n"
                "extern int execl(const char *, const char *, ...);\n"
                "extern int execlp(const char *, const char *, ...);\n"
                "extern int execv(const char *, char *const *);\n"
                "extern void _exit(int);\n"
            );
#ifdef __linux__
            pp_emit_str("extern long syscall(long, ...);\n");
#endif
#ifdef __APPLE__
            /* Reached by a CFabric-compiled runtime.c, which has no <__APPLE__>
             * and so cannot include <libkern/OSCacheControl.h> itself.  Darwin's
             * symbol, declared only when CFabric was built there. */
            pp_emit_str("extern void sys_icache_invalidate(void *, size_t);\n");
#endif
        }
    } else if (cf_str_eq(hdr, CF_STR_LIT("pwd.h"))) {
        if (!s_vhdr_seen[29]) {
            s_vhdr_seen[29] = 1;
            inject_sys_types();
            HostField fields[] = {
                HOST_TYPED(passwd, pw_name, char *), HOST_TYPED(passwd, pw_passwd, char *),
                HOST_FIELD(passwd, pw_uid), HOST_FIELD(passwd, pw_gid),
                HOST_TYPED(passwd, pw_gecos, char *), HOST_TYPED(passwd, pw_dir, char *),
                HOST_TYPED(passwd, pw_shell, char *),
            };
            EMIT_HOST_STRUCT(passwd, fields);
            pp_emit_str("extern struct passwd *getpwuid(uid_t);\n"
                        "extern struct passwd *getpwnam(const char *);\n");
        }
    } else if (cf_str_eq(hdr, CF_STR_LIT("grp.h"))) {
        if (!s_vhdr_seen[VH_GRP]) {
            s_vhdr_seen[VH_GRP] = 1;
            inject_sys_types();
#ifdef __linux__
            pp_emit_str("extern int setgroups(size_t, const gid_t *);\n");
#else
            pp_emit_str("extern int setgroups(int, const gid_t *);\n");
#endif
        }
    } else if (cf_str_eq(hdr, CF_STR_LIT("dirent.h"))) {
        if (!s_vhdr_seen[22]) {
            s_vhdr_seen[22] = 1;
            inject_dirent();
        }
    } else if (cf_str_eq(hdr, CF_STR_LIT("semaphore.h"))) {
        if (!s_vhdr_seen[24]) {
            s_vhdr_seen[24] = 1;
            char failed[48];
            snprintf(failed, sizeof(failed), "((sem_t *)0x%" PRIxPTR "ULL)", (uintptr_t)SEM_FAILED);
            define_macro(CF_STR_LIT("SEM_FAILED"), cf_str_cstr(failed), NULL, -1, false, false);
            EMIT_HOST_OPAQUE(sem_t);
            pp_emit_str(
                "extern sem_t *sem_open(const char *, int, ...);\n"
                "extern int sem_close(sem_t *);\n"
                "extern int sem_unlink(const char *);\n"
                "extern int sem_init(sem_t *, int, unsigned int);\n"
                "extern int sem_destroy(sem_t *);\n"
                "extern int sem_post(sem_t *);\n"
                "extern int sem_wait(sem_t *);\n"
                "extern int sem_trywait(sem_t *);\n"
            );
        }
    } else if (cf_str_eq(hdr, CF_STR_LIT("signal.h"))) {
        if (!s_vhdr_seen[23]) {
            s_vhdr_seen[23] = 1;
            char text[64];
            snprintf(text, sizeof(text), "typedef %sint%zu_t sig_atomic_t;\n",
                     (sig_atomic_t)-1 > 0 ? "u" : "", sizeof(sig_atomic_t) * 8);
            pp_emit_str(text);
            DEFINE_HOST_INT(SIGHUP);
            DEFINE_HOST_INT(SIGINT);
            DEFINE_HOST_INT(SIGILL);
            DEFINE_HOST_INT(SIGABRT);
            DEFINE_HOST_INT(SIGFPE);
            DEFINE_HOST_INT(SIGSEGV);
            DEFINE_HOST_INT(SIGTERM);
            DEFINE_HOST_INT(SIGQUIT);
            DEFINE_HOST_INT(SIGTRAP);
            DEFINE_HOST_INT(SIGBUS);
            DEFINE_HOST_INT(SIGKILL);
            DEFINE_HOST_INT(SIGUSR1);
            DEFINE_HOST_INT(SIGUSR2);
            DEFINE_HOST_INT(SIGPIPE);
            DEFINE_HOST_INT(SIGALRM);
            DEFINE_HOST_INT(SIGCHLD);
            DEFINE_HOST_INT(SIGCONT);
            DEFINE_HOST_INT(SIGSTOP);
            DEFINE_HOST_INT(SIGTSTP);
            DEFINE_HOST_INT(SIGTTIN);
            DEFINE_HOST_INT(SIGTTOU);
            DEFINE_HOST_INT(SIGURG);
            DEFINE_HOST_INT(SIGXCPU);
            DEFINE_HOST_INT(SIGXFSZ);
            DEFINE_HOST_INT(SIGVTALRM);
            DEFINE_HOST_INT(SIGPROF);
            DEFINE_HOST_INT(SIGSYS);
            DEFINE_HOST_INT(SIGWINCH);
            DEFINE_HOST_INT(SIGIO);
#ifdef SIGPWR
            DEFINE_HOST_INT(SIGPWR);
#endif
#ifdef SIGPOLL
            DEFINE_HOST_INT(SIGPOLL);
#endif
            define_signal_handler(CF_STR_LIT("SIG_DFL"), (uintptr_t)SIG_DFL);
            define_signal_handler(CF_STR_LIT("SIG_IGN"), (uintptr_t)SIG_IGN);
            define_signal_handler(CF_STR_LIT("SIG_ERR"), (uintptr_t)SIG_ERR);
            DEFINE_HOST_INT(SIG_BLOCK);
            DEFINE_HOST_INT(SIG_SETMASK);
            DEFINE_HOST_INT(SIG_UNBLOCK);
            inject_sigset();
            inject_siginfo();
            pp_emit_str(
                "typedef void (*__cf_sighandler)(int);\n"
                "extern __cf_sighandler signal(int, __cf_sighandler);\n"
                "extern int raise(int);\n"
                "extern int kill(int, int);\n"
                "extern int sigemptyset(sigset_t *);\n"
                "extern int sigfillset(sigset_t *);\n"
                "extern int sigaddset(sigset_t *, int);\n"
                "extern int sigdelset(sigset_t *, int);\n"
                "extern int sigismember(const sigset_t *, int);\n"
                "extern int sigpending(sigset_t *);\n"
                "extern int sigwait(const sigset_t *, int *);\n"
                "extern int sigprocmask(int, const sigset_t *, sigset_t *);\n"
                "extern int pthread_sigmask(int, const sigset_t *, sigset_t *);\n"
            );
            inject_sigaction();
        }
#ifdef __linux__
    } else if (cf_str_eq(hdr, CF_STR_LIT("sys/syscall.h"))) {
#ifdef SYS_tkill
        DEFINE_HOST_INT(SYS_tkill);
        DEFINE_HOST_INT(__NR_tkill);
#endif
#ifdef SYS_process_vm_readv
        DEFINE_HOST_INT(SYS_process_vm_readv);
        DEFINE_HOST_INT(SYS_process_vm_writev);
        DEFINE_HOST_INT(__NR_process_vm_readv);
        DEFINE_HOST_INT(__NR_process_vm_writev);
#endif
    } else if (cf_str_eq(hdr, CF_STR_LIT("sys/ptrace.h"))) {
        if (!s_vhdr_seen[VH_PTRACE]) {
            s_vhdr_seen[VH_PTRACE] = 1;
            inject_sys_types();
            DEFINE_HOST_INT(PTRACE_TRACEME);
            DEFINE_HOST_INT(PTRACE_PEEKTEXT);
            DEFINE_HOST_INT(PTRACE_PEEKDATA);
            DEFINE_HOST_INT(PTRACE_PEEKUSER);
            DEFINE_HOST_INT(PTRACE_POKETEXT);
            DEFINE_HOST_INT(PTRACE_POKEDATA);
            DEFINE_HOST_INT(PTRACE_POKEUSER);
            DEFINE_HOST_INT(PTRACE_CONT);
            DEFINE_HOST_INT(PTRACE_KILL);
            DEFINE_HOST_INT(PTRACE_SINGLESTEP);
            DEFINE_HOST_INT(PTRACE_ATTACH);
            DEFINE_HOST_INT(PTRACE_DETACH);
            DEFINE_HOST_INT(PTRACE_SYSCALL);
#ifdef PT_GETREGS
            DEFINE_HOST_INT(PTRACE_GETREGS);
            DEFINE_HOST_INT(PTRACE_SETREGS);
#endif
#ifdef PT_GETFPREGS
            DEFINE_HOST_INT(PTRACE_GETFPREGS);
            DEFINE_HOST_INT(PTRACE_SETFPREGS);
#endif
            DEFINE_HOST_INT(PTRACE_GETREGSET);
            DEFINE_HOST_INT(PTRACE_SETREGSET);
            DEFINE_HOST_INT(PTRACE_SETOPTIONS);
            DEFINE_HOST_INT(PTRACE_GETEVENTMSG);
#ifdef PT_GETEVENTMSG
            DEFINE_MACRO("PT_GETEVENTMSG", "PTRACE_GETEVENTMSG");
#endif
            DEFINE_HOST_INT(PTRACE_GETSIGINFO);
            DEFINE_HOST_INT(PTRACE_SETSIGINFO);
            DEFINE_HOST_INT(PTRACE_O_TRACESYSGOOD);
            DEFINE_HOST_INT(PTRACE_O_TRACEFORK);
            DEFINE_HOST_INT(PTRACE_O_TRACEVFORK);
            DEFINE_HOST_INT(PTRACE_O_TRACECLONE);
            DEFINE_HOST_INT(PTRACE_O_TRACEEXEC);
            DEFINE_HOST_INT(PTRACE_O_TRACEVFORKDONE);
            DEFINE_HOST_INT(PTRACE_O_TRACEEXIT);
            DEFINE_HOST_INT(PTRACE_EVENT_FORK);
            DEFINE_HOST_INT(PTRACE_EVENT_VFORK);
            DEFINE_HOST_INT(PTRACE_EVENT_CLONE);
            DEFINE_HOST_INT(PTRACE_EVENT_EXEC);
            DEFINE_HOST_INT(PTRACE_EVENT_VFORK_DONE);
            DEFINE_HOST_INT(PTRACE_EVENT_EXIT);
            pp_emit_str("extern long ptrace(int, ...);\n");
        }
#ifdef CF_HAS_ARM64_PTRACE
    } else if (cf_str_eq(hdr, CF_STR_LIT("asm/ptrace.h"))) {
        if (g_cf.target_arch == ARCH_ARM64) inject_arm64_ptrace();
#endif
#endif
    } else if (cf_str_eq(hdr, CF_STR_LIT("sys/wait.h"))) {
        if (!s_vhdr_seen[17]) {
            s_vhdr_seen[17] = 1;
            inject_sys_types();
            DEFINE_HOST_INT(WNOHANG);
            DEFINE_HOST_INT(WUNTRACED);
#ifdef __WALL
            DEFINE_HOST_INT(__WALL);
#endif
#ifdef WCONTINUED
            DEFINE_HOST_INT(WCONTINUED);
            DEFINE_WAIT_MACRO(WIFCONTINUED);
#endif
            DEFINE_WAIT_MACRO(WIFEXITED);
            DEFINE_WAIT_MACRO(WEXITSTATUS);
            DEFINE_WAIT_MACRO(WIFSIGNALED);
            DEFINE_WAIT_MACRO(WTERMSIG);
            DEFINE_WAIT_MACRO(WIFSTOPPED);
            DEFINE_WAIT_MACRO(WSTOPSIG);
            pp_emit_str("extern pid_t wait(int *);\n"
                        "extern pid_t waitpid(pid_t, int *, int);\n");
        }
    } else if (cf_str_eq(hdr, CF_STR_LIT("spawn.h"))) {
        if (!s_vhdr_seen[VH_SPAWN]) {
            s_vhdr_seen[VH_SPAWN] = 1;
            inject_sys_types();
            EMIT_HOST_OPAQUE(posix_spawn_file_actions_t);
            EMIT_HOST_OPAQUE(posix_spawnattr_t);
            DEFINE_HOST_INT(POSIX_SPAWN_SETPGROUP);
            pp_emit_str(
                "extern int posix_spawn(pid_t *, const char *, const posix_spawn_file_actions_t *, "
                "const posix_spawnattr_t *, char *const *, char *const *);\n"
                "extern int posix_spawnp(pid_t *, const char *, const posix_spawn_file_actions_t *, "
                "const posix_spawnattr_t *, char *const *, char *const *);\n"
                "extern int posix_spawn_file_actions_init(posix_spawn_file_actions_t *);\n"
                "extern int posix_spawn_file_actions_destroy(posix_spawn_file_actions_t *);\n"
                "extern int posix_spawn_file_actions_adddup2(posix_spawn_file_actions_t *, int, int);\n"
                "extern int posix_spawn_file_actions_addclose(posix_spawn_file_actions_t *, int);\n"
                "extern int posix_spawnattr_init(posix_spawnattr_t *);\n"
                "extern int posix_spawnattr_destroy(posix_spawnattr_t *);\n"
                "extern int posix_spawnattr_setpgroup(posix_spawnattr_t *, pid_t);\n"
                "extern int posix_spawnattr_setflags(posix_spawnattr_t *, short);\n"
            );
        }
    } else if (cf_str_eq(hdr, CF_STR_LIT("fcntl.h"))) {
        if (!s_vhdr_seen[9]) {
            s_vhdr_seen[9] = 1;
            DEFINE_MACRO("O_RDONLY", "0");
            DEFINE_MACRO("O_WRONLY", "1");
            DEFINE_MACRO("O_RDWR",   "2");
            DEFINE_HOST_INT(O_SYNC);
            DEFINE_HOST_INT(O_NONBLOCK);
            DEFINE_HOST_INT(O_NOCTTY);
#ifdef O_NOFOLLOW
            DEFINE_HOST_INT(O_NOFOLLOW);
#endif
#ifdef O_CLOEXEC
            DEFINE_HOST_INT(O_CLOEXEC);
#endif
            DEFINE_HOST_INT(F_GETFL);
            DEFINE_HOST_INT(F_SETFL);
            DEFINE_HOST_INT(F_GETFD);
            DEFINE_HOST_INT(F_SETFD);
            DEFINE_HOST_INT(FD_CLOEXEC);
#ifdef __APPLE__
            DEFINE_MACRO("O_CREAT",  "512");
            DEFINE_MACRO("O_TRUNC",  "1024");
            DEFINE_MACRO("O_APPEND", "8");
            DEFINE_MACRO("O_EXCL",   "2048");
#else
            DEFINE_MACRO("O_CREAT",  "64");
            DEFINE_MACRO("O_TRUNC",  "512");
            DEFINE_MACRO("O_APPEND", "1024");
            DEFINE_MACRO("O_EXCL",   "128");
#endif
            pp_emit_str("extern int open(const char *, int, ...);\n"
                        "extern int fcntl(int, int, ...);\n");
        }
    } else if (cf_str_eq(hdr, CF_STR_LIT("sys/stat.h"))) {
        if (!s_vhdr_seen[10]) {
            s_vhdr_seen[10] = 1;
            inject_stat();
            char mode_type[48];
            snprintf(mode_type, sizeof(mode_type), "typedef uint%zu_t mode_t;\n", sizeof(mode_t) * 8);
            pp_emit_str(mode_type);
            pp_emit_str(
                "extern int stat(const char *, struct stat *);\n"
                "extern int lstat(const char *, struct stat *);\n"
                "extern int fstat(int, struct stat *);\n"
                "extern int chmod(const char *, mode_t);\n"
                "extern int fchmod(int, mode_t);\n"
                "extern int mkdir(const char *, mode_t);\n"
                "extern int mkfifo(const char *, mode_t);\n"
                "extern mode_t umask(mode_t);\n"
            );
        }
    } else if (cf_str_eq(hdr, CF_STR_LIT("poll.h")) || cf_str_eq(hdr, CF_STR_LIT("sys/poll.h"))) {
        if (!s_vhdr_seen[VH_POLL]) {
            s_vhdr_seen[VH_POLL] = 1;
            char text[64];
            snprintf(text, sizeof(text), "typedef uint%zu_t nfds_t;\n", sizeof(nfds_t) * 8);
            pp_emit_str(text);
            HostField fields[] = {
                HOST_FIELD(pollfd, fd), HOST_FIELD(pollfd, events), HOST_FIELD(pollfd, revents),
            };
            EMIT_HOST_STRUCT(pollfd, fields);
            DEFINE_HOST_INT(POLLIN);
            DEFINE_HOST_INT(POLLPRI);
            DEFINE_HOST_INT(POLLOUT);
            DEFINE_HOST_INT(POLLERR);
            DEFINE_HOST_INT(POLLHUP);
            DEFINE_HOST_INT(POLLNVAL);
            pp_emit_str("extern int poll(struct pollfd *, nfds_t, int);\n");
        }
    } else if (cf_str_eq(hdr, CF_STR_LIT("sys/select.h"))) {
        inject_select();
    } else if (cf_str_eq(hdr, CF_STR_LIT("sys/time.h"))) {
        if (!s_vhdr_seen[20]) {
            s_vhdr_seen[20] = 1;
            inject_select();
            HostField zone[] = { HOST_FIELD(timezone, tz_minuteswest), HOST_FIELD(timezone, tz_dsttime) };
            EMIT_HOST_STRUCT(timezone, zone);
            HostField timer[] = {
                HOST_NESTED(itimerval, it_interval, timeval), HOST_NESTED(itimerval, it_value, timeval),
            };
            EMIT_HOST_STRUCT(itimerval, timer);
            DEFINE_HOST_INT(ITIMER_REAL);
            DEFINE_HOST_INT(ITIMER_VIRTUAL);
            DEFINE_HOST_INT(ITIMER_PROF);
            pp_emit_str("extern int gettimeofday(struct timeval *, void *);\n"
                        "extern int getitimer(int, struct itimerval *);\n"
                        "extern int setitimer(int, const struct itimerval *, struct itimerval *);\n");
        }
    } else if (cf_str_eq(hdr, CF_STR_LIT("sys/uio.h"))) {
        if (!s_vhdr_seen[VH_UIO]) {
            s_vhdr_seen[VH_UIO] = 1;
            inject_sys_types();
            HostField fields[] = { HOST_TYPED(iovec, iov_base, void *), HOST_TYPED(iovec, iov_len, size_t) };
            EMIT_HOST_STRUCT(iovec, fields);
            pp_emit_str("extern ssize_t readv(int, const struct iovec *, int);\n"
                        "extern ssize_t writev(int, const struct iovec *, int);\n");
        }
    } else if (cf_str_eq(hdr, CF_STR_LIT("sys/shm.h"))) {
        if (!s_vhdr_seen[VH_SHM]) {
            s_vhdr_seen[VH_SHM] = 1;
            pp_emit_str("extern void *shmat(int, const void *, int);\n"
                        "extern int shmdt(const void *);\n");
        }
    } else if (cf_str_eq(hdr, CF_STR_LIT("sys/xattr.h"))) {
        if (!s_vhdr_seen[VH_XATTR]) {
            s_vhdr_seen[VH_XATTR] = 1;
            inject_sys_types();
#ifdef __APPLE__
            pp_emit_str("extern ssize_t listxattr(const char *, char *, size_t, int);\n"
                        "extern ssize_t getxattr(const char *, const char *, void *, size_t, uint32_t, int);\n"
                        "extern int setxattr(const char *, const char *, const void *, size_t, uint32_t, int);\n");
#else
            pp_emit_str("extern ssize_t listxattr(const char *, char *, size_t);\n"
                        "extern ssize_t getxattr(const char *, const char *, void *, size_t);\n"
                        "extern int setxattr(const char *, const char *, const void *, size_t, int);\n");
#endif
        }
    } else if (cf_str_eq(hdr, CF_STR_LIT("sys/ioctl.h"))) {
        if (!s_vhdr_seen[VH_IOCTL]) {
            s_vhdr_seen[VH_IOCTL] = 1;
            HostField fields[] = {
                HOST_FIELD(winsize, ws_row), HOST_FIELD(winsize, ws_col),
                HOST_FIELD(winsize, ws_xpixel), HOST_FIELD(winsize, ws_ypixel),
            };
            EMIT_HOST_STRUCT(winsize, fields);
            DEFINE_MACRO("FIONREAD", STRINGIFY_HOST(FIONREAD));
            DEFINE_MACRO("FIONBIO", STRINGIFY_HOST(FIONBIO));
            DEFINE_MACRO("TIOCGWINSZ", STRINGIFY_HOST(TIOCGWINSZ));
            DEFINE_MACRO("TIOCSWINSZ", STRINGIFY_HOST(TIOCSWINSZ));
            CfStr args[] = {CF_STR_LIT("type"), CF_STR_LIT("number"), CF_STR_LIT("payload")};
            define_macro(CF_STR_LIT("_IO"), CF_STR_LIT(STRINGIFY_HOST(_IO(type, number))),
                         args, 2, false, true);
            DEFINE_TYPED_IOCTL(_IOR, args);
            DEFINE_TYPED_IOCTL(_IOW, args);
            DEFINE_TYPED_IOCTL(_IOWR, args);
#ifdef SIOCGIFINDEX
            DEFINE_HOST_INT(SIOCGIFINDEX);
#endif
#if defined(__linux__) && !defined(__GLIBC__)
            pp_emit_str("extern int ioctl(int, int, ...);\n");
#else
            pp_emit_str("extern int ioctl(int, unsigned long, ...);\n");
#endif
        }
    } else if (cf_str_eq(hdr, CF_STR_LIT("sys/resource.h"))) {
        if (!s_vhdr_seen[VH_RESOURCE]) {
            s_vhdr_seen[VH_RESOURCE] = 1;
            char text[64];
            snprintf(text, sizeof(text), "typedef uint%zu_t rlim_t;\n", 8 * sizeof(rlim_t));
            pp_emit_str(text);
            HostField fields[] = {
                HOST_TYPED(rlimit, rlim_cur, rlim_t), HOST_TYPED(rlimit, rlim_max, rlim_t),
            };
            EMIT_HOST_STRUCT(rlimit, fields);
            DEFINE_HOST_INT(RLIMIT_CORE);
            DEFINE_HOST_INT(RLIMIT_NOFILE);
            DEFINE_HOST_INT(RLIMIT_STACK);
#ifdef RLIMIT_NPROC
            DEFINE_HOST_INT(RLIMIT_NPROC);
#endif
            snprintf(text, sizeof(text), "((rlim_t)%" PRIuMAX "ULL)", (uintmax_t)RLIM_INFINITY);
            define_macro(CF_STR_LIT("RLIM_INFINITY"), cf_str_cstr(text), NULL, -1, false, false);
            pp_emit_str("extern int getrlimit(int, struct rlimit *);\n"
                        "extern int setrlimit(int, const struct rlimit *);\n");
        }
    } else if (cf_str_eq(hdr, CF_STR_LIT("sys/file.h"))) {
        if (!s_vhdr_seen[26]) {
            s_vhdr_seen[26] = 1;
            DEFINE_HOST_INT(LOCK_SH);
            DEFINE_HOST_INT(LOCK_EX);
            DEFINE_HOST_INT(LOCK_NB);
            DEFINE_HOST_INT(LOCK_UN);
            pp_emit_str("extern int flock(int, int);\n");
        }
    } else if (cf_str_eq(hdr, CF_STR_LIT("sys/utsname.h"))) {
        if (!s_vhdr_seen[30]) {
            s_vhdr_seen[30] = 1;
            HostField fields[] = {
                HOST_ARRAY(utsname, sysname, char), HOST_ARRAY(utsname, nodename, char),
                HOST_ARRAY(utsname, release, char), HOST_ARRAY(utsname, version, char),
                HOST_ARRAY(utsname, machine, char),
            };
            EMIT_HOST_STRUCT(utsname, fields);
            pp_emit_str("extern int uname(struct utsname *);\n");
        }
    } else if (cf_str_eq(hdr, CF_STR_LIT("sys/mman.h"))) {
        if (!s_vhdr_seen[11]) {
            s_vhdr_seen[11] = 1;
            DEFINE_MACRO("PROT_NONE",   "0");
            DEFINE_MACRO("PROT_READ",   "1");
            DEFINE_MACRO("PROT_WRITE",  "2");
            DEFINE_MACRO("PROT_EXEC",   "4");
            DEFINE_MACRO("MAP_SHARED",  "1");
            DEFINE_MACRO("MAP_PRIVATE", "2");
            DEFINE_MACRO("MAP_FAILED",  "((void *)-1)");
            DEFINE_HOST_INT(MS_SYNC);
            DEFINE_HOST_INT(MS_ASYNC);
            DEFINE_HOST_INT(MS_INVALIDATE);
#ifdef __APPLE__
            DEFINE_MACRO("MAP_ANON", "4096");   /* 0x1000 */
            DEFINE_MACRO("MAP_JIT",  "2048");   /* 0x800 */
#else
            DEFINE_MACRO("MAP_ANON", "32");     /* 0x20 */
#endif
            pp_emit_str(
                "extern void *mmap(void *, size_t, int, int, int, long);\n"
                "extern int munmap(void *, size_t);\n"
                "extern int mprotect(void *, size_t, int);\n"
                "extern int msync(void *, size_t, int);\n"
            );
        }
    } else if (cf_str_eq(hdr, CF_STR_LIT("dlfcn.h"))) {
        if (!s_vhdr_seen[12]) {
            s_vhdr_seen[12] = 1;
            DEFINE_HOST_INT(RTLD_LAZY);
            DEFINE_HOST_INT(RTLD_NOW);
            DEFINE_HOST_INT(RTLD_LOCAL);
            DEFINE_HOST_INT(RTLD_GLOBAL);
#ifdef RTLD_NOLOAD
            DEFINE_HOST_INT(RTLD_NOLOAD);
#endif
#ifdef __APPLE__
            DEFINE_MACRO("RTLD_DEFAULT", "((void *)-2)");
#else
            DEFINE_MACRO("RTLD_DEFAULT", "((void *)0)");
#endif
            DEFINE_MACRO("RTLD_NEXT", "((void *)-1)");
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
    } else if (cf_str_eq(hdr, CF_STR_LIT("pthread.h"))) {
        if (!s_vhdr_seen[13]) {
            s_vhdr_seen[13] = 1;
            pp_emit_str("typedef unsigned long pthread_t;\n");
            EMIT_HOST_OPAQUE(pthread_attr_t);
            EMIT_HOST_OPAQUE(pthread_mutex_t);
            EMIT_HOST_OPAQUE(pthread_mutexattr_t);
            EMIT_HOST_OPAQUE(pthread_cond_t);
            EMIT_HOST_OPAQUE(pthread_condattr_t);
            char key_type[64];
            snprintf(key_type, sizeof(key_type), "typedef %sint%zu_t pthread_key_t;\n",
                     (pthread_key_t)-1 > 0 ? "u" : "", 8 * sizeof(pthread_key_t));
            pp_emit_str(key_type);
#ifdef __APPLE__
            EMIT_HOST_OPAQUE(pthread_once_t);
            static const pthread_once_t once = PTHREAD_ONCE_INIT;
            define_pthread_initializer(CF_STR_LIT("PTHREAD_ONCE_INIT"), &once, sizeof(once));
#else
            pp_emit_str("typedef int pthread_once_t;\n");
            DEFINE_HOST_INT(PTHREAD_ONCE_INIT);
#endif
            DEFINE_HOST_INT(PTHREAD_MUTEX_RECURSIVE);
            DEFINE_HOST_INT(PTHREAD_CREATE_DETACHED);
            DEFINE_HOST_INT(PTHREAD_CREATE_JOINABLE);
            static const pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
            static const pthread_cond_t cond = PTHREAD_COND_INITIALIZER;
            define_pthread_initializer(CF_STR_LIT("PTHREAD_MUTEX_INITIALIZER"), &lock, sizeof(lock));
            define_pthread_initializer(CF_STR_LIT("PTHREAD_COND_INITIALIZER"), &cond, sizeof(cond));
            inject_timespec();
            pp_emit_str(
                "extern int pthread_attr_init(pthread_attr_t *);\n"
                "extern int pthread_attr_destroy(pthread_attr_t *);\n"
                "extern int pthread_attr_setstacksize(pthread_attr_t *, size_t);\n"
                "extern int pthread_attr_getdetachstate(const pthread_attr_t *, int *);\n"
                "extern int pthread_attr_setdetachstate(pthread_attr_t *, int);\n"
                "extern int pthread_create(pthread_t *, const pthread_attr_t *, void *(*)(void *), void *);\n"
                "extern pthread_t pthread_self(void);\n"
                "extern int pthread_equal(pthread_t, pthread_t);\n"
                "extern void pthread_exit(void *);\n"
                "extern int pthread_cancel(pthread_t);\n"
                "extern int pthread_join(pthread_t, void **);\n"
                "extern int pthread_once(pthread_once_t *, void (*)(void));\n"
                "extern int pthread_key_create(pthread_key_t *, void (*)(void *));\n"
                "extern int pthread_key_delete(pthread_key_t);\n"
                "extern void *pthread_getspecific(pthread_key_t);\n"
                "extern int pthread_setspecific(pthread_key_t, const void *);\n"
                "extern int pthread_mutexattr_init(pthread_mutexattr_t *);\n"
                "extern int pthread_mutexattr_destroy(pthread_mutexattr_t *);\n"
                "extern int pthread_mutexattr_settype(pthread_mutexattr_t *, int);\n"
                "extern int pthread_mutex_init(pthread_mutex_t *, const pthread_mutexattr_t *);\n"
                "extern int pthread_mutex_destroy(pthread_mutex_t *);\n"
                "extern int pthread_mutex_lock(pthread_mutex_t *);\n"
                "extern int pthread_mutex_unlock(pthread_mutex_t *);\n"
                "extern int pthread_mutex_trylock(pthread_mutex_t *);\n"
                "extern int pthread_condattr_init(pthread_condattr_t *);\n"
                "extern int pthread_condattr_destroy(pthread_condattr_t *);\n"
                "extern int pthread_cond_init(pthread_cond_t *, const pthread_condattr_t *);\n"
                "extern int pthread_cond_destroy(pthread_cond_t *);\n"
                "extern int pthread_cond_signal(pthread_cond_t *);\n"
                "extern int pthread_cond_broadcast(pthread_cond_t *);\n"
                "extern int pthread_cond_wait(pthread_cond_t *, pthread_mutex_t *);\n"
                "extern int pthread_cond_timedwait(pthread_cond_t *, pthread_mutex_t *, const struct timespec *);\n"
            );
#ifdef __linux__
            pp_emit_str("extern int pthread_condattr_setclock(pthread_condattr_t *, int);\n");
#endif
#ifdef __APPLE__
            /* The JIT write-protect toggle is part of the platform.  Declared in
             * its own call: a #ifdef inside a parenthesised argument list is
             * swallowed by the line-joining rule (the '#' then reaches the
             * tokenizer). */
            pp_emit_str("extern int pthread_jit_write_protect_np(int);\n");
#endif
        }
    } else if (cf_str_eq(hdr, CF_STR_LIT("setjmp.h"))) {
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
            emit_host_opaque("__cf_sigjmp_storage", sizeof(sigjmp_buf), HOST_ALIGN(sigjmp_buf));
#ifdef __GLIBC__
            DEFINE_MACRO("sigsetjmp", "__sigsetjmp");
            pp_emit_str("extern int __sigsetjmp(__cf_sigjmp_storage *, int);\n");
#else
            pp_emit_str("extern int sigsetjmp(__cf_sigjmp_storage *, int);\n");
#endif
            pp_emit_str(
                "typedef __cf_sigjmp_storage sigjmp_buf[1];\n"
                "extern void siglongjmp(sigjmp_buf, int);\n"
            );
        }
    } else if (cf_str_eq(hdr, CF_STR_LIT("mach/mach_time.h"))) {
        if (!s_vhdr_seen[15]) {
            s_vhdr_seen[15] = 1;
            pp_emit_str(
                "struct mach_timebase_info { unsigned int numer; unsigned int denom; };\n"
                "typedef struct mach_timebase_info mach_timebase_info_data_t;\n"
                "extern unsigned long long mach_absolute_time(void);\n"
                "extern int mach_timebase_info(mach_timebase_info_data_t *);\n"
            );
        }
    } else if (cf_str_eq(hdr, CF_STR_LIT("libkern/OSCacheControl.h"))) {
        if (!s_vhdr_seen[16]) {
            s_vhdr_seen[16] = 1;
            pp_emit_str("extern void sys_icache_invalidate(void *, size_t);\n");
        }
    } else {
        return false;
    }
    return true;
}

static bool is_ident_start(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}

static bool is_ident_char(char c) {
    return is_ident_start(c) || (c >= '0' && c <= '9');
}

static void preprocess_text(const char *src, int depth, CfStr dir, bool stable);

static const char *skip_quoted(const char *p, const char *end) {
    char quote = *p++;
    while (p < end && *p != quote) {
        if (*p == '\\' && p + 1 < end) p++;
        p++;
    }
    return p < end ? p + 1 : p;
}

static const char *pp_number_end(const char *p, const char *end) {
    const char *digit = p + (*p == '.');
    if (digit == end || *digit < '0' || *digit > '9') return p;
    p = digit + 1;
    while (p < end) {
        if (is_ident_char(*p) || *p == '.') p++;
        else if ((*p == '+' || *p == '-') && strchr("eEpP", p[-1])) p++;
        else break;
    }
    return p;
}

static bool is_pp_space(char c) {
    return c == ' ' || c == '\t';
}

static void append_macro_chunk(PpBuffer *out, CfStr text, bool separate) {
    if (separate && out->len && text.len) {
        char left = out->data[out->len - 1], right = text.ptr[0];
        if ((is_ident_char(left) && is_ident_char(right)) ||
            (left == '.' && (right == '.' || (right >= '0' && right <= '9'))) ||
            (right == '.' && left >= '0' && left <= '9') ||
            (right == '=' && strchr("+-*/%&|^!=<>", left)) ||
            (left == right && strchr("+-&|<>#", left)) ||
            (left == '-' && right == '>') || (left == '/' && (right == '/' || right == '*')) ||
            (left == '<' && (right == ':' || right == '%')) ||
            (left == '%' && (right == ':' || right == '>')) || (left == ':' && right == '>'))
            pp_append(out, CF_STR_LIT(" "));
    }
    pp_append(out, text);
}

static int macro_param_index(const MacroDef *m, CfStr name) {
    if (m->variadic && cf_str_eq(name, CF_STR_LIT("__VA_ARGS__"))) return m->num_params;
    for (int i = 0; i < m->num_params; i++) {
        const MacroParam *p = (const MacroParam *)(s_macro_params.data + m->params_off) + i;
        if (cf_str_eq(cf_str(p->text, p->len), name)) return i;
    }
    return -1;
}

static const char *macro_args(const char *p, const char *end, const MacroDef *m,
                              CfStr *args, int *nargs) {
    const char *start = p;
    int depth = 0;
    while (p < end) {
        if (*p == '"' || *p == '\'') {
            p = skip_quoted(p, end);
            continue;
        }
        if (depth == 0 && (*p == ')' || (*p == ',' && (!m->variadic || *nargs < m->num_params)))) {
            const char *tail = p;
            while (start < tail && is_pp_space(*start)) start++;
            while (tail > start && is_pp_space(tail[-1])) tail--;
            CfStr arg = cf_str_between(start, tail);
            if (*p == ',' || *nargs || arg.len || m->num_params > 0) {
                if (*nargs >= MAX_MACRO_PARAMS + m->variadic)
                    cf_die(0, "too many macro arguments (max %d)", MAX_MACRO_PARAMS);
                args[(*nargs)++] = arg;
            }
            if (*p == ')') return p + 1;
            start = p + 1;
        } else if (*p == '(') {
            depth++;
        } else if (*p == ')') {
            depth--;
        }
        p++;
    }
    return p;
}

static void stringify_arg(PpBuffer *out, CfStr arg) {
    pp_append(out, CF_STR_LIT("\""));
    const char *segment = arg.ptr;
    const char *end = arg.ptr + arg.len;
    for (const char *p = segment; p < end; p++) {
        if (*p == '"' || *p == '\\') {
            pp_append(out, cf_str_between(segment, p));
            pp_append(out, CF_STR_LIT("\\"));
            segment = p;
        }
    }
    pp_append(out, cf_str_between(segment, end));
    pp_append(out, CF_STR_LIT("\""));
}

typedef struct MacroTail {
    const char *pos, *end;
    struct MacroTail *outer;
} MacroTail;

typedef struct MacroExpansion {
    int index;
    const struct MacroExpansion *outer;
} MacroExpansion;

static void expand_to_buf(CfStr input, int depth, PpBuffer *out, MacroTail *tail,
                          const MacroExpansion *active, bool separate);

static bool next_to_paste(const char *start, const char *end, const char *left, const char *right) {
    while (left > start && is_pp_space(left[-1])) left--;
    while (right < end && is_pp_space(*right)) right++;
    return (left - start >= 2 && left[-2] == '#' && left[-1] == '#') ||
           (end - right >= 2 && right[0] == '#' && right[1] == '#');
}

static CfStr substitute_macro(const MacroDef *m, CfStr body, const CfStr *args, int nargs,
                              int depth, const MacroExpansion *active) {
    const char *p = body.ptr;
    const char *end = p + body.len;
    const char *segment = p;
    PpBuffer *out = &s_substitutions[depth];
    out->len = 0;
    bool separate = false;
    bool empty_operand = false;
    enum { NO_PASTE, PASTE_TOKEN, PASTE_EMPTY } pending = NO_PASTE;
    while (p < end) {
        if (is_pp_space(*p)) { p++; continue; }
        bool placemarker = false;
        const char *start = p;
        const char *number_end = pp_number_end(p, end);
        if (*p == '"' || *p == '\'') {
            p = skip_quoted(p, end);
        } else if (number_end != p) {
            p = number_end;
        } else if (*p == '#' && p + 1 < end && p[1] == '#') {
            append_macro_chunk(out, cf_str_between(segment, start), separate);
            /* An empty left operand never pastes with an earlier source token. */
            if (!empty_operand)
                while (out->len && is_pp_space(out->data[out->len - 1])) out->len--;
            p += 2;
            while (p < end && is_pp_space(*p)) p++;
            /* GNU , ## __VA_ARGS__ elides the comma only for an omitted pack. */
            CfStr pack = CF_STR_LIT("__VA_ARGS__");
            if (!empty_operand && m->variadic && out->len && out->data[out->len - 1] == ',' &&
                (size_t)(end - p) >= pack.len && !memcmp(p, pack.ptr, pack.len) &&
                (p + pack.len == end || !is_ident_char(p[pack.len]))) {
                if (nargs == m->num_params) out->len--;
                else pp_append(out, CF_STR_LIT(" "));
            }
            segment = p;
            separate = empty_operand;
            pending = empty_operand ? PASTE_EMPTY : PASTE_TOKEN;
            continue;
        } else if (*p == '#' || is_ident_start(*p)) {
            bool stringify = *p == '#';
            if (stringify) {
                p++;
                while (p < end && is_pp_space(*p)) p++;
            }
            const char *id = p;
            while (p < end && is_ident_char(*p)) p++;
            int idx = macro_param_index(m, cf_str_between(id, p));
            if (idx >= 0 && (idx < nargs || (m->variadic && idx == m->num_params))) {
                CfStr arg = idx < nargs ? args[idx] : CF_STR_LIT("");
                append_macro_chunk(out, cf_str_between(segment, start), separate);
                bool paste = next_to_paste(body.ptr, end, start, p);
                if (stringify) stringify_arg(out, arg);
                else if (paste) {
                    append_macro_chunk(out, arg, pending == PASTE_EMPTY);
                    placemarker = !arg.len && pending != PASTE_TOKEN;
                } else expand_to_buf(arg, depth + 1, out, NULL, active, true);
                segment = p;
                separate = !paste;
            } else if (stringify) {
                append_macro_chunk(out, cf_str_between(segment, start), separate);
                segment = p;
            }
        } else {
            p++;
        }
        empty_operand = placemarker;
        pending = NO_PASTE;
    }
    if (segment == body.ptr) return body;
    append_macro_chunk(out, cf_str_between(segment, end), separate);
    return out->len ? cf_str(out->data, out->len) : CF_STR_LIT("");
}

static bool macro_is_active(int index, const MacroExpansion *active) {
    for (; active; active = active->outer) {
        if (index == active->index) return true;
    }
    return false;
}

static void expand_to_buf(CfStr input, int exp_depth, PpBuffer *out, MacroTail *tail,
                          const MacroExpansion *active, bool separate) {
    if (exp_depth == MAX_MACRO_EXP_DEPTH) cf_die(0, "macro expansion is too deep");
    const char *p = input.ptr;
    const char *end = p + input.len;
    const char *segment = p;
    while (p < end) {
        const char *start = p;
        const char *number_end = pp_number_end(p, end);
        if (*p == '"' || *p == '\'') {
            p = skip_quoted(p, end);
        } else if (number_end != p) {
            p = number_end;
        } else if (is_ident_start(*p)) {
            do { p++; } while (p < end && is_ident_char(*p));
            CfStr name = cf_str_between(start, p);
            int idx = find_macro(name);
            if (idx >= 0 && !macro_is_active(idx, active)) {
                if (cf_str_eq(name, CF_STR_LIT("__LINE__"))) {
                    char number[16];
                    snprintf(number, sizeof(number), "%d", s_source_line);
                    append_macro_chunk(out, cf_str_between(segment, start), separate);
                    append_macro_chunk(out, cf_str_cstr(number), true);
                    segment = p;
                    separate = true;
                    continue;
                }
                const MacroDef *m = &s_macros[idx];
                CfStr text = m->body;
                if (!text.ptr) text.ptr = s_macro_text.data + m->body_off;
                if (m->num_params >= 0) {
                    const char *q = p;
                    const char *args_end = end;
                    MacroTail *caller = NULL;
                    for (;;) {
                        while (q < args_end && is_pp_space(*q)) q++;
                        if (q < args_end) break;
                        caller = caller ? caller->outer : tail;
                        if (!caller) break;
                        q = caller->pos;
                        args_end = caller->end;
                    }
                    if (q == args_end || *q != '(') continue;
                    CfStr args[MAX_MACRO_PARAMS + 1];
                    int nargs = 0;
                    q = macro_args(q + 1, args_end, m, args, &nargs);
                    if (caller) caller->pos = q;
                    else p = q;
                    text = substitute_macro(m, text, args, nargs, exp_depth, active);
                }
                append_macro_chunk(out, cf_str_between(segment, start), separate);
                MacroTail next = {p, end, tail};
                MacroExpansion expansion = {idx, active};
                expand_to_buf(text, exp_depth + 1, out, &next, &expansion, true);
                segment = p = next.pos;
                separate = true;
            }
        } else {
            p++;
        }
    }
    append_macro_chunk(out, cf_str_between(segment, end), separate);
}

/* Expand straight into pp_buf, which backs identifier tokens. */
static void expand_line_with_macros(CfStr line) {
    size_t start = s_pp_output.len;
    expand_to_buf(line, 0, &s_pp_output, NULL, NULL, false);
    for (size_t i = start; i < s_pp_output.len; i++)
        if (s_pp_output.data[i] == '\n') s_pp_line++;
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

static bool eval_pp_if_cond(CfStr condition) {
    const char *p = condition.ptr;
    const char *end = p + condition.len;
    const char *segment = p;
    PpBuffer *pre = &s_if_pre, *exp = &s_if_exp;
    pre->len = 0;
    while (p < end) {
        if (end - p >= 7 && memcmp(p, "defined", 7) == 0 &&
            (end - p == 7 || !is_ident_char(p[7]))) {
            pp_append(pre, cf_str_between(segment, p));
            p += 7;
            while (p < end && is_pp_space(*p)) p++;
            bool has_p = p < end && *p == '(';
            if (has_p) { p++; while (p < end && is_pp_space(*p)) p++; }
            const char *st = p;
            while (p < end && is_ident_char(*p)) p++;
            bool is_def = (find_macro(cf_str_between(st, p)) >= 0);
            if (has_p) { while (p < end && is_pp_space(*p)) p++; if (p < end && *p == ')') p++; }
            pp_append(pre, is_def ? CF_STR_LIT("1") : CF_STR_LIT("0"));
            segment = p;
        } else {
            p++;
        }
    }
    if (segment != condition.ptr) {
        pp_append(pre, cf_str_between(segment, end));
        condition = cf_str(pre->data, pre->len);
    }
    exp->len = 0;
    expand_to_buf(condition, 0, exp, NULL, NULL, false);
    pp_reserve(exp, 1);
    exp->data[exp->len] = '\0';
    s_pe = exp->data;
    return pe_expr() != 0;
}

static bool include_candidate(PpBuffer *path, CfStr dir, CfStr name, struct stat *st) {
    path->len = 0;
    pp_append(path, dir);
    if (dir.len && dir.ptr[dir.len - 1] != '/') pp_append(path, CF_STR_LIT("/"));
    pp_append(path, name);
    pp_reserve(path, 1);
    path->data[path->len] = '\0';
    return stat(path->data, st) == 0 && S_ISREG(st->st_mode);
}

static ssize_t read_include_bytes(int fd, char *dst, size_t size) {
    size_t len = 0;
    while (len < size) {
        ssize_t n = read(fd, dst + len, size - len);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) return -1;
        if (!n) break;
        len += (size_t)n;
    }
    return (ssize_t)len;
}

static bool read_include_text(int fd, PpBuffer *buf, CfStr prefix) {
    buf->len = 0;
    if (buf->cap <= prefix.len) pp_reserve(buf, prefix.len + 1);
    pp_append(buf, prefix);
    for (;;) {
        if (buf->len == buf->cap) pp_reserve(buf, 1);
        size_t room = buf->cap - buf->len;
        size_t chunk = room < 65536 ? room : 65536;
        ssize_t n = read_include_bytes(fd, buf->data + buf->len, chunk);
        if (n < 0) return false;
        buf->len += (size_t)n;
        if ((size_t)n < chunk) {
            buf->data[buf->len] = '\0';
            return true;
        }
    }
}

static bool include_file(CfStr name, CfStr dir, bool quoted, int depth, int line) {
    PpBuffer *path_buf = &s_inc_paths[depth];
    struct stat st;
    bool absolute = name.ptr[0] == '/';
    bool found = false;
    if (quoted && !absolute) {
        CfStr root = cf_str_cstr(g_cf.base_dir);
        found = dir.len && include_candidate(path_buf, dir, name, &st);
        if (!found && root.len && !cf_str_eq(dir, root))
            found = include_candidate(path_buf, root, name, &st);
    }
    if (!found && (quoted || absolute))
        found = include_candidate(path_buf, CF_STR_LIT(""), name, &st);
    for (uint32_t i = 0; !absolute && !found && i < g_cf.inc_dir_count; i++)
        found = include_candidate(path_buf, cf_str_cstr(g_cf.inc_dirs[i]), name, &st);
    if (!found) return false;
    if (depth >= MAX_INC_DEPTH)
        cf_die(line, "#include nesting depth exceeded (%d)", MAX_INC_DEPTH);
    const char *path = path_buf->data;
    CfStr path_text = cf_str(path, path_buf->len);
    const char *slash = strrchr(path, '/');
    CfStr child_dir = slash ? cf_str_between(path, slash == path ? slash + 1 : slash) : CF_STR_LIT("");

    /* A cached file is only trusted at the (mtime, size) it was read at. */
    int64_t mt   = inc_mtime_ns(&st);
    int64_t size = (int64_t)st.st_size;
    for (uint32_t i = 0; i < s_inc_cache_count; i++) {
        const IncCacheFile *e = &s_inc_cache[i];
        if (e->mtime_ns == mt && e->size == size && cf_str_eq(e->path, path_text)) {
            preprocess_text(s_inc_cache_arena + e->off, depth + 1, child_dir, true);
            return true;
        }
    }

    int fd = open(path, O_RDONLY);
    if (fd < 0) {
        cf_die(line, "cannot open included file \"%.*s\"", CF_STR_FMT(name));
    }
    size_t cache_room = INC_CACHE_ARENA - s_inc_cache_used;
    CfStr prefix = CF_STR_LIT("");
    if (size >= 0 && (uint64_t)size < INC_CACHE_MAX_FILE && s_inc_cache_count < INC_CACHE_FILES &&
        path_text.len < cache_room && (uint64_t)size < cache_room - path_text.len) {
        char *dst = s_inc_cache_arena + s_inc_cache_used;
        ssize_t n = read_include_bytes(fd, dst, (size_t)size + 1);
        if (n < 0) {
            close(fd);
            cf_die(line, "cannot read included file \"%.*s\"", CF_STR_FMT(name));
        }
        if (n == size) {
            close(fd);
            dst[n] = '\0';
            IncCacheFile *e = &s_inc_cache[s_inc_cache_count++];
            e->mtime_ns = mt;
            e->size = size;
            e->off = s_inc_cache_used;
            s_inc_cache_used += (uint32_t)n + 1u;
            char *key = s_inc_cache_arena + s_inc_cache_used;
            memcpy(key, path, path_text.len);
            e->path = cf_str(key, path_text.len);
            s_inc_cache_used += (uint32_t)path_text.len;
            preprocess_text(dst, depth + 1, child_dir, true);
            return true;
        }
        prefix = cf_str(dst, (size_t)n);
    }
    PpBuffer *input = &s_inc_text[depth];
    bool ok = read_include_text(fd, input, prefix);
    close(fd);
    if (!ok) cf_die(line, "cannot read included file \"%.*s\"", CF_STR_FMT(name));
    preprocess_text(input->data, depth + 1, child_dir, false);
    return true;
}

static bool starts_pp_directive(const char *p) {
    while (is_pp_space(*p) || *p == '\r') p++;
    return *p == '#';
}

static bool macro_continues_on_next_line(const char *begin, const char *newline) {
    const char *next = newline + 1;
    while (isspace((unsigned char)*next)) next++;
    if (*next != '(') return false;
    const char *end = newline;
    while (end > begin && isspace((unsigned char)end[-1])) end--;
    const char *start = end;
    while (start > begin && is_ident_char(start[-1])) start--;
    return find_macro(cf_str_between(start, end)) >= 0;
}

static bool consume_splice(const char **cursor, const char **segment, int *line, PpBuffer *buf) {
    const char *p = *cursor;
    if (*p != '\\' || (p[1] != '\n' && (p[1] != '\r' || p[2] != '\n'))) return false;
    pp_append(buf, cf_str_between(*segment, p));
    *cursor = *segment = p + (p[1] == '\r' ? 3 : 2);
    (*line)++;
    return true;
}

/* Borrow unchanged lines. Copy only when comments or splices split the text. */
static CfStr collect_line(const char **src, int *line, bool *in_comment, PpBuffer *buf) {
    const char *p = *src;
    const char *segment = p;
    const char *comment = NULL;
    buf->len = 0;
    bool directive = !*in_comment && starts_pp_directive(p);
    int depth = 0;
    while (*p) {
        if (!*in_comment) {
            size_t run = strcspn(p, "\n\"'\\/()");
            if (run) {
                p += run;
                continue;
            }
        }

        if (*p == '\n') {
            if (*in_comment) {
                segment = ++p;
                (*line)++;
                continue;
            }
            if (starts_pp_directive(p + 1) ||
                (!depth && (directive || !macro_continues_on_next_line(*src, p)))) break;
            pp_append(buf, cf_str_between(segment, p));
            pp_append(buf, CF_STR_LIT(" "));
            segment = ++p;
            (*line)++;
            if (depth > 64) break;
            continue;
        }
        if (*in_comment) {
            if (p[0] == '*' && p[1] == '/') {
                pp_append(buf, CF_STR_LIT(" "));
                *in_comment = false;
                p += 2;
            } else {
                p++;
            }
            segment = p;
            continue;
        }
        if (consume_splice(&p, &segment, line, buf)) continue;
        if (*p == '"' || *p == '\'') {
            char quote = *p++;
            while (*p && *p != '\n' && *p != quote) {
                if (*p == '\\') {
                    if (consume_splice(&p, &segment, line, buf)) continue;
                    if (p[1]) p++;
                }
                p++;
            }
            if (*p == quote) p++;
            continue;
        }
        if (p[0] == '/' && p[1] == '/') {
            comment = p;
            p += strcspn(p, "\n");
            if (!depth) break;
            pp_append(buf, cf_str_between(segment, comment));
            segment = p;
            comment = NULL;
            continue;
        }
        if (p[0] == '/' && p[1] == '*') {
            pp_append(buf, cf_str_between(segment, p));
            pp_append(buf, CF_STR_LIT(" "));
            *in_comment = true;
            p += 2;
            segment = p;
            continue;
        }
        if (*p == '(' && !directive) depth++;
        else if (*p == ')' && depth > 0) depth--;
        p++;
    }

    CfStr text = cf_str_between(segment, comment ? comment : p);
    if (buf->len) {
        pp_append(buf, text);
        text = cf_str(buf->data, buf->len);
    }

    if (*p == '\n') {
        p++;
        (*line)++;
    }
    *src = p;
    return text;
}

static void preprocess_text(const char *src, int depth, CfStr dir, bool stable) {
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

        PpBuffer *scratch = &s_logical_lines[depth];
        s_source_line = line;
        CfStr text = collect_line(&p, &line, &in_block_comment, scratch);
        const char *q = text.ptr;
        const char *end = q + text.len;
        while (q < end && (is_pp_space(*q) || *q == '\r')) q++;

        if (q < end && *q == '#') {
            q++;
            while (q < end && is_pp_space(*q)) q++;
            const char *kw = q;
            while (q < end && is_ident_char(*q)) q++;
            CfStr directive = cf_str_between(kw, q);
            while (q < end && is_pp_space(*q)) q++;

            if (cf_str_eq(directive, CF_STR_LIT("ifdef"))) {
                const char *id = q;
                while (q < end && is_ident_char(*q)) q++;
                bool ok = active && (find_macro(cf_str_between(id, q)) >= 0);
                if (cond_sp >= 32)
                    cf_die(line, "nested #if exceeds %d (conditional stack full)", 32);
                cond_stack[cond_sp++] = (active ? 2 : 0) | (ok ? 1 : 0);
                active = ok;
            } else if (cf_str_eq(directive, CF_STR_LIT("ifndef"))) {
                const char *id = q;
                while (q < end && is_ident_char(*q)) q++;
                bool ok = active && (find_macro(cf_str_between(id, q)) < 0);
                if (cond_sp >= 32)
                    cf_die(line, "nested #if exceeds %d (conditional stack full)", 32);
                cond_stack[cond_sp++] = (active ? 2 : 0) | (ok ? 1 : 0);
                active = ok;
            } else if (cf_str_eq(directive, CF_STR_LIT("if"))) {
                bool ok = active && eval_pp_if_cond(cf_str_between(q, end));
                if (cond_sp >= 32)
                    cf_die(line, "nested #if exceeds %d (conditional stack full)", 32);
                cond_stack[cond_sp++] = (active ? 2 : 0) | (ok ? 1 : 0);
                active = ok;
            } else if (cf_str_eq(directive, CF_STR_LIT("elif"))) {
                if (cond_sp > 0) {
                    int prev = cond_stack[cond_sp - 1];
                    bool parent_active = (prev & 2) != 0;
                    bool was_taken = (prev & 1) != 0;
                    bool ok = parent_active && !was_taken && eval_pp_if_cond(cf_str_between(q, end));
                    active = ok;
                    if (ok) cond_stack[cond_sp - 1] |= 1;
                }
            } else if (cf_str_eq(directive, CF_STR_LIT("else"))) {
                if (cond_sp > 0) {
                    int prev = cond_stack[cond_sp - 1];
                    bool parent_active = (prev & 2) != 0;
                    bool was_taken = (prev & 1) != 0;
                    active = parent_active && !was_taken;
                    cond_stack[cond_sp - 1] = (prev & 2) | 1;
                }
            } else if (cf_str_eq(directive, CF_STR_LIT("endif"))) {
                if (cond_sp > 0) {
                    int prev = cond_stack[--cond_sp];
                    active = (prev & 2) != 0;
                }
            } else if (active && cf_str_eq(directive, CF_STR_LIT("define"))) {
                const char *id = q;
                while (q < end && is_ident_char(*q)) q++;
                CfStr name = cf_str_clip(cf_str_between(id, q), sizeof(s_macros[0].name));
                CfStr params[MAX_MACRO_PARAMS];
                int nparams = -1;
                bool variadic = false;
                if (q < end && *q == '(') {
                    nparams = 0;
                    q++;
                    while (q < end && *q != ')') {
                        while (q < end && (is_pp_space(*q) || *q == ',')) q++;
                        if (q == end || *q == ')') break;
                        if (end - q >= 3 && !memcmp(q, "...", 3)) {
                            q += 3;
                            while (q < end && is_pp_space(*q)) q++;
                            if (q == end || *q != ')')
                                cf_die(line, "expected ')' after variadic macro parameter");
                            variadic = true;
                            break;
                        }
                        const char *ps = q;
                        while (q < end && is_ident_char(*q)) q++;
                        if (q == ps || nparams == MAX_MACRO_PARAMS)
                            cf_die(line, "invalid or too many macro parameters (max %d)", MAX_MACRO_PARAMS);
                        params[nparams++] = cf_str_clip(cf_str_between(ps, q),
                                                        sizeof(((MacroParam *)0)->text));
                        while (q < end && *q != ',' && *q != ')') q++;
                    }
                    if (q < end && *q == ')') q++;
                }
                while (q < end && is_pp_space(*q)) q++;
                const char *tail = end;
                while (tail > q && (is_pp_space(tail[-1]) || tail[-1] == '\r')) tail--;
                define_macro(name, cf_str_between(q, tail), params, nparams, variadic, stable && !scratch->len);
            } else if (active && cf_str_eq(directive, CF_STR_LIT("undef"))) {
                const char *id = q;
                while (q < end && is_ident_char(*q)) q++;
                undef_macro(cf_str_clip(cf_str_between(id, q), sizeof(s_macros[0].name)));
            } else if (active && cf_str_eq(directive, CF_STR_LIT("include"))) {
                bool quoted = q < end && *q == '"';
                if (!quoted && (q == end || *q != '<'))
                    cf_die(line, "#include expects \"file\" or <file> "
                                 "(computed includes are not supported)");
                char delimiter = quoted ? '"' : '>';
                const char *start = ++q;
                while (q < end && *q != delimiter) q++;
                if (q == start || q == end) cf_die(line - 1, "invalid #include header name");
                CfStr name = cf_str_between(start, q);
                if (!include_file(name, dir, quoted, depth, line - 1) &&
                    !inject_virtual_header(name) && quoted)
                    cf_die(line - 1, "cannot open included file \"%.*s\"", CF_STR_FMT(name));
            } else if (active && cf_str_eq(directive, CF_STR_LIT("error"))) {
                /* C99 6.10.1 requires #error to issue a diagnostic.  It used to
                 * fall through to the blank-line emit below, so a translation
                 * unit that was *required* to fail compiled cleanly.  Guarded by
                 * `active` so a #error in a dead #if branch stays dead. */
                CfStr message = q < end ? cf_str_between(q, end) : CF_STR_LIT("(no message)");
                cf_die(line, "#error %.*s", CF_STR_FMT(message));
            } else if (active && cf_str_eq(directive, CF_STR_LIT("line"))) {
                /* accepted and ignored: we have no #line support */
            } else if (active && cf_str_eq(directive, CF_STR_LIT("pragma"))) {
                /* accepted and ignored (tigr.h uses #pragma once) */
            } else if (active && cf_str_eq(directive, CF_STR_LIT("warning"))) {
                /* accepted and ignored (no warning infrastructure) */
            } else if (active && directive.len) {
                directive = cf_str_clip(directive, 31);
                cf_die(line, "unknown preprocessing directive '#%.*s'", CF_STR_FMT(directive));
            }
            /* A bare '#' is a legal null directive. */
            /* Emit blank line to preserve line numbers */
            pp_emit_char('\n');
            continue;
        }

        if (active) {
            expand_line_with_macros(text);
        }
        pp_emit_char('\n');
    }
}

/* ============================================================================
 * C99 Tokenizer
 * ============================================================================ */
uint32_t cf_store_literal(const void *data, size_t length) {
    static size_t capacity;
    uint32_t offset = g_cf.str_used;
    if (length > INT32_MAX - offset) cf_die(0, "literal pool overflow");
    size_t required = offset + length;
    if (required > capacity) {
        size_t next = capacity ? capacity * 2 : 4096;
        if (next < required || next > INT32_MAX) next = required;
        char *pool = realloc(g_cf.str_pool, next);
        if (!pool) cf_die(0, "cannot grow literal pool");
        g_cf.str_pool = pool;
        capacity = next;
    }
    memcpy(g_cf.str_pool + offset, data, length);
    g_cf.str_used = (uint32_t)required;
    return offset;
}

#define TOKEN_INITIAL_CAPACITY 4096u
#define TOKEN_RESERVE_LIMIT 131072u
static size_t s_token_capacity;

static bool try_reserve_tokens(size_t capacity) {
    Token *tokens = realloc(g_cf.tokens, capacity * sizeof(*tokens));
    if (!tokens) return false;
    g_cf.tokens = tokens;
    s_token_capacity = capacity;
    return true;
}

static void emit_tok(uint16_t kind, uint16_t len, uint32_t line, int64_t val) {
    if (g_cf.tok_count == s_token_capacity) {
        size_t next = s_token_capacity ? s_token_capacity * 2 : TOKEN_INITIAL_CAPACITY;
        if (next < s_token_capacity || next > UINT32_MAX || next > SIZE_MAX / sizeof(Token))
            cf_die((int)line, "token table overflow");
        if (!try_reserve_tokens(next)) cf_die((int)line, "cannot grow token table");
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
        if (memcmp(s, "_Atomic", 7) == 0) return TOK_KW_ATOMIC;
        if (memcmp(s, "typedef", 7) == 0) return TOK_KW_TYPEDEF;
        if (memcmp(s, "default", 7) == 0) return TOK_KW_DEFAULT;
        break;
    case 8:
        if (memcmp(s, "__inline", 8) == 0) return TOK_KW_INLINE;
        if (memcmp(s, "_Alignof", 8) == 0) return TOK_KW_ALIGNOF;
        if (memcmp(s, "_Alignas", 8) == 0) return TOK_KW_ALIGNAS;
        if (memcmp(s, "unsigned", 8) == 0) return TOK_KW_UNSIGNED;
        if (memcmp(s, "continue", 8) == 0) return TOK_KW_CONTINUE;
        if (memcmp(s, "restrict", 8) == 0) return TOK_KW_RESTRICT;
        if (memcmp(s, "register", 8) == 0) return TOK_KW_REGISTER;
        if (memcmp(s, "volatile", 8) == 0) return TOK_KW_VOLATILE;
        break;
    case 9:
        if (memcmp(s, "__alignof", 9) == 0) return TOK_KW_ALIGNOF;
        break;
    case 10:
        if (memcmp(s, "__inline__", 10) == 0) return TOK_KW_INLINE;
        break;
    case 11:
        if (memcmp(s, "__alignof__", 11) == 0) return TOK_KW_ALIGNOF;
        break;
    }
    return TOK_IDENT;
}

static unsigned hex_digit(unsigned char c) {
    return c <= '9' ? c - '0' : (c | 32) - 'a' + 10;
}

static int parse_escape(const char **pp, uint32_t line) {
    const char *p = *pp;
    char c = *p++;
    int val = 0;
    switch (c) {
    case 'n':  val = '\n'; break;
    case 'r':  val = '\r'; break;
    case 't':  val = '\t'; break;
    case '\\': val = '\\'; break;
    case '\'': val = '\''; break;
    case '"':  val = '"';  break;
    case '?':  val = '?';  break;
    case 'a':  val = '\a'; break;
    case 'b':  val = '\b'; break;
    case 'f':  val = '\f'; break;
    case 'v':  val = '\v'; break;
    case 'x': {
        while (isxdigit((unsigned char)*p)) {
            val = ((unsigned)val << 4) | hex_digit(*p);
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

static size_t string_escape(const char **pp, uint32_t line, char bytes[4]) {
    const char *p = *pp;
    if (*p != 'u' && *p != 'U') {
        bytes[0] = (char)parse_escape(pp, line);
        return 1;
    }

    unsigned digits = *p++ == 'u' ? 4 : 8;
    uint32_t code = 0;
    for (unsigned i = 0; i < digits; i++, p++) {
        if (!isxdigit((unsigned char)*p))
            cf_die((int)line, "incomplete universal character escape");
        code = (code << 4) | hex_digit(*p);
    }
    if (code > 0x10ffff || (code >= 0xd800 && code <= 0xdfff) ||
        (code < 0xa0 && code != '$' && code != '@' && code != 0x60))
        cf_die((int)line, "invalid universal character U+%04X", code);
    *pp = p;

    size_t len = code < 0x80 ? 1 : code < 0x800 ? 2 : code < 0x10000 ? 3 : 4;
    static const unsigned lead[] = { 0, 0, 0xc0, 0xe0, 0xf0 };
    for (size_t i = len - 1; i > 0; i--) {
        bytes[i] = (char)(0x80 | (code & 0x3f));
        code >>= 6;
    }
    bytes[0] = (char)(lead[len] | code);
    return len;
}

void cf_lex_and_preprocess(const char *src) {
    if (!g_cf.allow_buffer_growth) {
        pp_apply_static_policy();
        if (s_macros != s_static_macros) free(s_macros);
        s_macros = s_static_macros;
        s_macro_capacity = PP_STATIC_MACROS;
    } else if (s_macros == s_static_macros) {
        s_macros = NULL;
        s_macro_capacity = 0;
    }
    s_macro_count = 0;
    s_macro_text.len = 0;
    s_macro_params.len = 0;
    memset(s_macro_head, 0, sizeof(s_macro_head));
    g_cf.pp_buf = NULL;
    s_pp_output.len = 0;
    s_pp_line     = 0;
    s_line_map_n  = 0;
    memset(s_vhdr_seen, 0, sizeof(s_vhdr_seen));
    g_cf.tok_count = 0;
    g_cf.str_used  = 0;

    DEFINE_MACRO("__STDC__", "1");
    DEFINE_MACRO("__LINE__", "__LINE__");

    /* Built-in target identification macros */
    DEFINE_MACRO("__CFABRIC__", "1");
    if (g_cf.cli_flags & CLI_PIC) {
        DEFINE_MACRO("__PIC__", "2");
        DEFINE_MACRO("__pic__", "2");
    }
    if (g_cf.target_arch == ARCH_ARM64) {
        DEFINE_MACRO("__aarch64__", "1");
        DEFINE_MACRO("__ATOMIC_RELAXED", "0");
        DEFINE_MACRO("__ATOMIC_CONSUME", "1");
        DEFINE_MACRO("__ATOMIC_ACQUIRE", "2");
        DEFINE_MACRO("__ATOMIC_RELEASE", "3");
        DEFINE_MACRO("__ATOMIC_ACQ_REL", "4");
        DEFINE_MACRO("__ATOMIC_SEQ_CST", "5");
    } else if (g_cf.target_arch == ARCH_RV64) {
        DEFINE_MACRO("__riscv", "1");
        DEFINE_MACRO("__riscv_xlen", "64");
        if (g_cf.cli_flags & CLI_ZBB) DEFINE_MACRO("__riscv_zbb", "1");
    } else {
        DEFINE_MACRO("__x86_64__", "1");
    }

#ifdef __linux__
    /* Native ELF builds use Linux headers and libc. Cross targets and the
     * standalone JIT keep their existing platform selection. */
    if ((g_cf.cli_flags & CLI_HOSTED) && g_cf.target_arch == HOST_ARCH)
        DEFINE_MACRO("__linux__", "1");
#endif
    for (uint32_t i = 0; i < g_cf.cli_def_count; i++) {
        define_macro(cf_str_cstr(g_cf.cli_defs_name[i]),
                     cf_str_cstr(g_cf.cli_defs_val[i]), NULL, -1, false, true);
    }

    if (getenv("CF_JIT_TRACE")) fprintf(stderr, "[step] pp start\n");
    preprocess_text(src, 0, cf_str_cstr(g_cf.base_dir), true);
    if (getenv("CF_JIT_TRACE")) {
        fprintf(stderr, "[step] pp done, pp_len=%zu\n", s_pp_output.len);
    }
    pp_reserve(&s_pp_output, 1);
    s_pp_output.data[s_pp_output.len] = '\0';
    g_cf.pp_buf = s_pp_output.data;

    if (getenv("CF_DUMP_PP")) {   /* debugging aid: text exactly as tokenized */
        FILE *df = fopen("/tmp/pp.txt", "w");
        if (df) { fputs(g_cf.pp_buf, df); fclose(df); }
    }

    /* Tokenize g_cf.pp_buf */
    /* Estimate from the text already in memory. The cap bounds over-reservation
     * for sparse input, and dense input can still grow as tokens are emitted. */
    size_t estimated_tokens = s_pp_output.len / 2;
    if (estimated_tokens > TOKEN_RESERVE_LIMIT) estimated_tokens = TOKEN_RESERVE_LIMIT;
    if (estimated_tokens >= TOKEN_INITIAL_CAPACITY && estimated_tokens > s_token_capacity)
        try_reserve_tokens(estimated_tokens);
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
            if (len > UINT16_MAX) cf_die((int)line, "identifier exceeds %u bytes", (unsigned)UINT16_MAX);
            /* C99 predefined identifiers.  __FILE__ is only ever used in
             * diagnostics here, so a single '?' keeps it usable without
             * threading a file name through the preprocessor. */
            if (len == 8 && memcmp(st, "__FILE__", 8) == 0) {
                uint32_t off = cf_store_literal("?", 2);
                emit_tok(TOK_STR, 1, line, (int64_t)off);
                continue;
            }
            if (len == 8 && memcmp(st, "__LINE__", 8) == 0) {
                emit_tok(TOK_INT, 0, line, (int64_t)line);
                continue;
            }
            CfStr name = cf_str(st, len);
            if (cf_str_eq(name, CF_STR_LIT("__cf_float_infinity")) ||
                cf_str_eq(name, CF_STR_LIT("__cf_float_nan"))) {
                int64_t bits = cf_str_eq(name, CF_STR_LIT("__cf_float_nan"))
                             ? INT64_C(0x7ff8000000000000) : INT64_C(0x7ff0000000000000);
                emit_tok(TOK_FLOAT, 1, line, bits);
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
            bool hex = p[0] == '0' && (p[1] == 'x' || p[1] == 'X');
            if (p[0] == '0' && (p[1] == 'b' || p[1] == 'B')) {
                p += 2;
                while (*p == '0' || *p == '1') p++;
            } else {
                if (hex) p += 2;
                while (hex ? isxdigit((unsigned char)*p) : isdigit((unsigned char)*p)) p++;
                if (*p == '.') {
                    is_float = true;
                    p++;
                    while (hex ? isxdigit((unsigned char)*p) : isdigit((unsigned char)*p)) p++;
                }
                if (hex ? (*p == 'p' || *p == 'P') : (*p == 'e' || *p == 'E')) {
                    is_float = true;
                    p++;
                    if (*p == '+' || *p == '-') p++;
                    if (!isdigit((unsigned char)*p)) cf_die((int)line, "expected digits in floating exponent");
                    while (isdigit((unsigned char)*p)) p++;
                } else if (hex && is_float) {
                    cf_die((int)line, "hexadecimal floating literal requires a binary exponent");
                }
            }
            if (is_float) {
                if ((*p == 'l' || *p == 'L') && cf_uses_arm_quad()) {
                    long double value = strtold(st, NULL);
                    uint32_t offset = cf_store_literal(&value, sizeof(value));
                    emit_tok(TOK_FLOAT, TOKEN_FLOAT128, line, offset);
                    p++;
                    continue;
                }
                uint16_t is_f32 = *p == 'f' || *p == 'F';
                double dv = is_f32 ? (double)strtof(st, NULL) : strtod(st, NULL);
                if (is_f32 || *p == 'l' || *p == 'L') p++;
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
                    char bytes[4];
                    size_t len = 1;
                    if (*p == '\\') {
                        /* A backslash-newline inside a literal is line splicing
                         * (C99 5.1.1.2): it contributes no character. */
                        if (p[1] == '\n') { p += 2; line++; continue; }
                        p++;
                        len = string_escape(&p, line, bytes);
                    } else {
                        if (*p == '\n') line++;
                        bytes[0] = *p++;
                    }
                    cf_store_literal(bytes, len);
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
            if (slen > UINT16_MAX) cf_die((int)line, "string literal exceeds %u bytes", (unsigned)UINT16_MAX);
            cf_store_literal("", 1);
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
