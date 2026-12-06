#include "micro_common.h"
#include <ctype.h>
#include <string.h>

/* MicroR (.r / .R) -> C99 translator:
 * Supports: f <- function(a, b) { ... }, x <- expr, for (i in a:b) { ... },
 * if (cond) { ... } else { ... }, while (cond) { ... }, cat(...) / print(...), return(x). */

void micro_r_to_c(const char *src, MicroBuf *out) {
    mb_emit_prelude(out);
    char locals[128][64];
    int nlocals = 0;
    const char *p = src;
    while (*p) {
        const char *eol = strchr(p, '\n');
        size_t linelen = eol ? (size_t)(eol - p) : strlen(p);
        while (linelen > 0 && (p[linelen - 1] == '\r' || isspace((unsigned char)p[linelen - 1]))) linelen--;
        size_t pos = 0;
        while (pos < linelen && isspace((unsigned char)p[pos])) pos++;
        const char *line = p + pos;
        size_t len = linelen - pos;

        if (len == 0 || line[0] == '#') { p = eol ? eol + 1 : p + strlen(p); continue; }

        const char *fn_kw = strstr(line, "<- function(");
        if (fn_kw && fn_kw < line + len) {
            size_t fnlen = (size_t)(fn_kw - line);
            while (fnlen > 0 && isspace((unsigned char)line[fnlen - 1])) fnlen--;
            char fname[64];
            if (fnlen >= sizeof(fname)) fnlen = sizeof(fname) - 1;
            memcpy(fname, line, fnlen);
            fname[fnlen] = '\0';
            nlocals = 0;
            const char *lp = fn_kw + 11;
            const char *rp = memchr(lp + 1, ')', (size_t)(line + len - (lp + 1)));
            mb_printf(out, "%s %s(", (strcmp(fname, "main") == 0) ? "int" : "int64_t", fname);
            if (rp) {
                const char *ap = lp + 1;
                bool first = true;
                while (ap < rp) {
                    while (ap < rp && (isspace((unsigned char)*ap) || *ap == ',')) ap++;
                    if (ap >= rp) break;
                    const char *an = ap;
                    while (ap < rp && (isalnum((unsigned char)*ap) || *ap == '_')) ap++;
                    size_t alen = (size_t)(ap - an);
                    if (!first) mb_puts(out, ", ");
                    first = false;
                    mb_printf(out, "int64_t %.*s", (int)alen, an);
                    if (nlocals < 128 && alen < 64) {
                        memcpy(locals[nlocals], an, alen);
                        locals[nlocals][alen] = '\0';
                        nlocals++;
                    }
                    while (ap < rp && *ap != ',') ap++;
                }
                if (first) mb_puts(out, "void");
            }
            mb_puts(out, ") {\n");
        } else if (len > 4 && strncmp(line, "for ", 4) == 0) {
            const char *in_kw = strstr(line, " in ");
            const char *colon = in_kw ? memchr(in_kw + 4, ':', (size_t)(line + len - (in_kw + 4))) : NULL;
            const char *rp = colon ? memchr(colon + 1, ')', (size_t)(line + len - (colon + 1))) : NULL;
            const char *lp = memchr(line + 4, '(', len - 4);
            if (lp && in_kw && colon && rp) {
                const char *vn = lp + 1;
                size_t vlen = (size_t)(in_kw - vn);
                while (vlen > 0 && isspace((unsigned char)vn[vlen - 1])) vlen--;
                mb_printf(out, "    for (int64_t %.*s = %.*s; %.*s <= %.*s; %.*s++) {\n",
                          (int)vlen, vn, (int)(colon - (in_kw + 4)), in_kw + 4,
                          (int)vlen, vn, (int)(rp - (colon + 1)), colon + 1,
                          (int)vlen, vn);
            }
        } else if ((len > 6 && strncmp(line, "print(", 6) == 0) || (len > 4 && strncmp(line, "cat(", 4) == 0)) {
            const char *arg = (line[0] == 'p') ? line + 6 : line + 4;
            const char *rp = line + len;
            while (rp > arg && (rp[-1] == ';' || rp[-1] == ')' || isspace((unsigned char)rp[-1]))) rp--;
            mb_printf(out, "    printf(\"%%lld\\n\", (long long)(%.*s));\n", (int)(rp - arg), arg);
        } else {
            const char *arr = strstr(line, "<-");
            if (arr && arr < line + len) {
                size_t vlen = (size_t)(arr - line);
                while (vlen > 0 && isspace((unsigned char)line[vlen - 1])) vlen--;
                bool known = false;
                for (int l = 0; l < nlocals; l++) {
                    if (strlen(locals[l]) == vlen && strncmp(locals[l], line, vlen) == 0) { known = true; break; }
                }
                mb_puts(out, "    ");
                if (!known && vlen > 0 && vlen < 64) {
                    mb_puts(out, "int64_t ");
                    memcpy(locals[nlocals], line, vlen);
                    locals[nlocals][vlen] = '\0';
                    nlocals++;
                }
                mb_printf(out, "%.*s = %.*s;\n", (int)vlen, line, (int)(line + len - (arr + 2)), arr + 2);
            } else if (line[len - 1] == '{' || line[len - 1] == '}') {
                mb_printf(out, "    %.*s\n", (int)len, line);
            } else {
                mb_printf(out, "    %.*s;\n", (int)len, line);
            }
        }
        p = eol ? eol + 1 : p + strlen(p);
    }
}
