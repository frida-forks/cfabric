#include "micro_common.h"
#include <ctype.h>
#include <string.h>

/* MicroPascal (.pas) -> C99 translator:
 * Supports: program name;, var x: integer;, begin ... end.,
 * x := expr;, for i := a to b do, if cond then, writeln(expr). */

static bool pas_starts_ci(const char *s, size_t len, const char *kw) {
    size_t kl = strlen(kw);
    if (len < kl) return false;
    for (size_t i = 0; i < kl; i++) {
        if (toupper((unsigned char)s[i]) != toupper((unsigned char)kw[i])) return false;
    }
    return true;
}

static void pas_emit_expr(MicroBuf *out, const char *s, size_t n) {
    for (size_t i = 0; i < n; i++) {
        if (i + 1 < n && s[i] == ':' && s[i+1] == '=') {
            mb_putc(out, '='); i++;
        } else {
            mb_putc(out, s[i]);
        }
    }
}

void micro_pascal_to_c(const char *src, MicroBuf *out) {
    mb_emit_prelude(out);
    bool in_var = false;
    const char *p = src;
    while (*p) {
        const char *eol = strchr(p, '\n');
        size_t linelen = eol ? (size_t)(eol - p) : strlen(p);
        while (linelen > 0 && (p[linelen - 1] == '\r' || isspace((unsigned char)p[linelen - 1]))) linelen--;
        size_t pos = 0;
        while (pos < linelen && isspace((unsigned char)p[pos])) pos++;
        const char *line = p + pos;
        size_t len = linelen - pos;

        if (len == 0 || line[0] == '{' || (len >= 2 && line[0] == '/' && line[1] == '/')) {
            p = eol ? eol + 1 : p + strlen(p);
            continue;
        }
        if (pas_starts_ci(line, len, "program ")) {
            p = eol ? eol + 1 : p + strlen(p);
            continue;
        }
        if (pas_starts_ci(line, len, "var")) {
            in_var = true;
            p = eol ? eol + 1 : p + strlen(p);
            continue;
        }
        if (pas_starts_ci(line, len, "begin")) {
            if (in_var) in_var = false;
            mb_puts(out, "int main(void) {\n");
            p = eol ? eol + 1 : p + strlen(p);
            continue;
        }
        if (pas_starts_ci(line, len, "end.")) {
            mb_puts(out, "    return 0;\n}\n");
            p = eol ? eol + 1 : p + strlen(p);
            continue;
        }
        if (pas_starts_ci(line, len, "end;") || (len == 3 && pas_starts_ci(line, len, "end"))) {
            mb_puts(out, "    }\n");
            p = eol ? eol + 1 : p + strlen(p);
            continue;
        }
        if (in_var) {
            const char *col = memchr(line, ':', len);
            if (col) {
                mb_printf(out, "    int64_t %.*s = 0;\n", (int)(col - line), line);
            }
        } else if (pas_starts_ci(line, len, "for ")) {
            const char *ce = strstr(line + 4, ":=");
            const char *to_kw = ce ? strstr(ce + 2, " to ") : NULL;
            const char *do_kw = to_kw ? strstr(to_kw + 4, " do") : NULL;
            if (ce && to_kw && do_kw) {
                const char *vn = line + 4;
                size_t vlen = (size_t)(ce - vn);
                while (vlen > 0 && isspace((unsigned char)vn[vlen - 1])) vlen--;
                mb_printf(out, "    for (int64_t %.*s = %.*s; %.*s <= %.*s; %.*s++) {\n",
                          (int)vlen, vn, (int)(to_kw - (ce + 2)), ce + 2,
                          (int)vlen, vn, (int)(do_kw - (to_kw + 4)), to_kw + 4,
                          (int)vlen, vn);
            }
        } else if (pas_starts_ci(line, len, "writeln(")) {
            const char *rp = line + len;
            while (rp > line && (rp[-1] == ';' || rp[-1] == ')' || isspace((unsigned char)rp[-1]))) rp--;
            mb_printf(out, "    printf(\"%%lld\\n\", (long long)(%.*s));\n", (int)(rp - (line + 8)), line + 8);
        } else {
            mb_puts(out, "    ");
            pas_emit_expr(out, line, len);
            mb_puts(out, "\n");
        }
        p = eol ? eol + 1 : p + strlen(p);
    }
}
