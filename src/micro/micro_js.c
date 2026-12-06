#include "micro_common.h"
#include <ctype.h>
#include <string.h>

/* MicroJS (.js / .ts) -> C99 translator:
 * Supports: function name(a, b) {, let/const/var x = expr;, new Int32Array(N),
 * for/while/if/else, console.log(...), return. */

void micro_js_to_c(const char *src, MicroBuf *out) {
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

        if (len == 0) { p = eol ? eol + 1 : p + strlen(p); continue; }

        if (len > 9 && strncmp(line, "function ", 9) == 0) {
            const char *lp = memchr(line + 9, '(', len - 9);
            const char *rp = lp ? memchr(lp, ')', (size_t)(line + len - lp)) : NULL;
            if (lp && rp) {
                char fname[64];
                size_t fnlen = (size_t)(lp - (line + 9));
                if (fnlen >= sizeof(fname)) fnlen = sizeof(fname) - 1;
                memcpy(fname, line + 9, fnlen);
                fname[fnlen] = '\0';
                mb_printf(out, "%s %s(", (strcmp(fname, "main") == 0) ? "int" : "int64_t", fname);
                const char *ap = lp + 1;
                bool first = true;
                while (ap < rp) {
                    while (ap < rp && (isspace((unsigned char)*ap) || *ap == ',')) ap++;
                    if (ap >= rp) break;
                    const char *an = ap;
                    while (ap < rp && (isalnum((unsigned char)*ap) || *ap == '_')) ap++;
                    if (!first) mb_puts(out, ", ");
                    first = false;
                    mb_printf(out, "int64_t %.*s", (int)(ap - an), an);
                    while (ap < rp && *ap != ',') ap++;
                }
                if (first) mb_puts(out, "void");
                mb_puts(out, ") {\n");
            }
        } else if ((len > 4 && strncmp(line, "let ", 4) == 0) ||
                   (len > 6 && strncmp(line, "const ", 6) == 0) ||
                   (len > 4 && strncmp(line, "var ", 4) == 0)) {
            const char *rest = line + ((line[0] == 'c') ? 6 : 4);
            const char *arr = strstr(rest, "new Int32Array(");
            const char *eq = memchr(rest, '=', (size_t)(line + len - rest));
            if (arr && eq && eq < arr) {
                size_t vlen = (size_t)(eq - rest);
                while (vlen > 0 && isspace((unsigned char)rest[vlen - 1])) vlen--;
                const char *sz = arr + 15;
                const char *rp = memchr(sz, ')', (size_t)(line + len - sz));
                if (rp) mb_printf(out, "    int32_t %.*s[%.*s] = {0};\n", (int)vlen, rest, (int)(rp - sz), sz);
            } else {
                mb_printf(out, "    int64_t %.*s%s\n", (int)(line + len - rest), rest, (line[len - 1] == ';') ? "" : ";");
            }
        } else if (len > 9 && strncmp(line, "for (let ", 9) == 0) {
            mb_printf(out, "    for (int64_t %.*s\n", (int)(len - 9), line + 9);
        } else if (len > 12 && strncmp(line, "console.log(", 12) == 0) {
            const char *rp = line + len;
            while (rp > line && (rp[-1] == ';' || rp[-1] == ')' || isspace((unsigned char)rp[-1]))) rp--;
            mb_printf(out, "    printf(\"%%lld\\n\", (long long)(%.*s));\n", (int)(rp - (line + 12)), line + 12);
        } else {
            mb_printf(out, "    %.*s\n", (int)len, line);
        }
        p = eol ? eol + 1 : p + strlen(p);
    }
}
