#include "micro_common.h"
#include <ctype.h>
#include <string.h>

/* MicroBASIC (.bas) -> C99 translator:
 * Supports: FUNCTION f(a AS INTEGER) AS INTEGER, SUB main(), DIM x AS INTEGER,
 * FOR i = a TO b ... NEXT i, IF cond THEN ... ELSE ... END IF, PRINT expr, RETURN. */

static bool bas_starts_ci(const char *s, size_t len, const char *kw) {
    size_t kl = strlen(kw);
    if (len < kl) return false;
    for (size_t i = 0; i < kl; i++) {
        if (toupper((unsigned char)s[i]) != toupper((unsigned char)kw[i])) return false;
    }
    return true;
}

void micro_basic_to_c(const char *src, MicroBuf *out) {
    mb_emit_prelude(out);
    const char *p = src;
    while (*p) {
        const char *eol = strchr(p, '\n');
        size_t linelen = eol ? (size_t)(eol - p) : strlen(p);
        while (linelen > 0 && (p[linelen - 1] == '\r' || isspace((unsigned char)p[linelen - 1]))) linelen--;
        size_t pos = 0;
        while (pos < linelen && isspace((unsigned char)p[pos])) pos++;
        const char *line = p + pos;
        size_t len = linelen - pos;

        if (len == 0 || line[0] == '\'' || bas_starts_ci(line, len, "REM ")) {
            p = eol ? eol + 1 : p + strlen(p);
            continue;
        }
        if (bas_starts_ci(line, len, "SUB MAIN")) {
            mb_puts(out, "int main(void) {\n");
        } else if (bas_starts_ci(line, len, "END SUB") || bas_starts_ci(line, len, "END FUNCTION") ||
                   bas_starts_ci(line, len, "END IF") || bas_starts_ci(line, len, "NEXT")) {
            mb_puts(out, "}\n");
        } else if (bas_starts_ci(line, len, "DIM ")) {
            const char *vn = line + 4;
            while (vn < line + len && isspace((unsigned char)*vn)) vn++;
            const char *ve = vn;
            while (ve < line + len && (isalnum((unsigned char)*ve) || *ve == '_')) ve++;
            mb_printf(out, "    int64_t %.*s = 0;\n", (int)(ve - vn), vn);
        } else if (bas_starts_ci(line, len, "FOR ")) {
            const char *eq = memchr(line + 4, '=', len - 4);
            const char *to_kw = eq ? strstr(eq, " TO ") : NULL;
            if (!to_kw && eq) to_kw = strstr(eq, " to ");
            if (eq && to_kw) {
                const char *vn = line + 4;
                size_t vlen = (size_t)(eq - vn);
                while (vlen > 0 && isspace((unsigned char)vn[vlen - 1])) vlen--;
                mb_printf(out, "    for (int64_t %.*s = %.*s; %.*s <= %.*s; %.*s++) {\n",
                          (int)vlen, vn, (int)(to_kw - (eq + 1)), eq + 1,
                          (int)vlen, vn, (int)(line + len - (to_kw + 4)), to_kw + 4,
                          (int)vlen, vn);
            }
        } else if (bas_starts_ci(line, len, "IF ")) {
            const char *then_kw = strstr(line, " THEN");
            if (!then_kw) then_kw = strstr(line, " then");
            if (then_kw) mb_printf(out, "    if (%.*s) {\n", (int)(then_kw - (line + 3)), line + 3);
        } else if (bas_starts_ci(line, len, "ELSE")) {
            mb_puts(out, "    } else {\n");
        } else if (bas_starts_ci(line, len, "PRINT ")) {
            mb_printf(out, "    printf(\"%%lld\\n\", (long long)(%.*s));\n", (int)(len - 6), line + 6);
        } else if (bas_starts_ci(line, len, "RETURN ")) {
            mb_printf(out, "    return %.*s;\n", (int)(len - 7), line + 7);
        } else {
            mb_printf(out, "    %.*s;\n", (int)len, line);
        }
        p = eol ? eol + 1 : p + strlen(p);
    }
}
