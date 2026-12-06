#include "micro_common.h"
#include <ctype.h>
#include <string.h>

/* MicroLua (.lua) -> C99 translator:
 * Supports: [local] function f(a, b) ... end, local x = expr,
 * for i = a, b do ... end, if cond then ... elseif cond then ... else ... end,
 * while cond do ... end, print(...), return. */

void micro_lua_to_c(const char *src, MicroBuf *out) {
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

        if (len == 0 || (len >= 2 && line[0] == '-' && line[1] == '-')) {
            p = eol ? eol + 1 : p + strlen(p);
            continue;
        }
        const char *fkw = line;
        size_t flen = len;
        if (flen > 6 && strncmp(fkw, "local ", 6) == 0 && strncmp(fkw + 6, "function ", 9) == 0) {
            fkw += 6; flen -= 6;
        }
        if (flen > 9 && strncmp(fkw, "function ", 9) == 0) {
            const char *lp = memchr(fkw + 9, '(', flen - 9);
            const char *rp = lp ? memchr(lp, ')', (size_t)(fkw + flen - lp)) : NULL;
            if (lp && rp) {
                char fname[64];
                size_t fnlen = (size_t)(lp - (fkw + 9));
                if (fnlen >= sizeof(fname)) fnlen = sizeof(fname) - 1;
                memcpy(fname, fkw + 9, fnlen);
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
        } else if (len == 3 && strncmp(line, "end", 3) == 0) {
            mb_puts(out, "}\n");
        } else if (len > 6 && strncmp(line, "local ", 6) == 0) {
            mb_printf(out, "    int64_t %.*s;\n", (int)(len - 6), line + 6);
        } else if (len > 4 && strncmp(line, "for ", 4) == 0) {
            const char *eq = memchr(line + 4, '=', len - 4);
            const char *comma = eq ? memchr(eq + 1, ',', (size_t)(line + len - (eq + 1))) : NULL;
            const char *do_kw = comma ? strstr(comma, " do") : NULL;
            if (eq && comma && do_kw) {
                const char *vn = line + 4;
                size_t vlen = (size_t)(eq - vn);
                while (vlen > 0 && isspace((unsigned char)vn[vlen - 1])) vlen--;
                mb_printf(out, "    for (int64_t %.*s = %.*s; %.*s <= %.*s; %.*s++) {\n",
                          (int)vlen, vn, (int)(comma - (eq + 1)), eq + 1,
                          (int)vlen, vn, (int)(do_kw - (comma + 1)), comma + 1,
                          (int)vlen, vn);
            }
        } else if (len > 3 && strncmp(line, "if ", 3) == 0) {
            const char *th = strstr(line, " then");
            if (th) mb_printf(out, "    if (%.*s) {\n", (int)(th - (line + 3)), line + 3);
        } else if (len > 7 && strncmp(line, "elseif ", 7) == 0) {
            const char *th = strstr(line, " then");
            if (th) mb_printf(out, "    } else if (%.*s) {\n", (int)(th - (line + 7)), line + 7);
        } else if (len == 4 && strncmp(line, "else", 4) == 0) {
            mb_puts(out, "    } else {\n");
        } else if (len > 6 && strncmp(line, "while ", 6) == 0) {
            const char *do_kw = strstr(line, " do");
            if (do_kw) mb_printf(out, "    while (%.*s) {\n", (int)(do_kw - (line + 6)), line + 6);
        } else if (len > 6 && strncmp(line, "print(", 6) == 0 && line[len - 1] == ')') {
            mb_printf(out, "    printf(\"%%lld\\n\", (long long)(%.*s));\n", (int)(len - 7), line + 6);
        } else {
            mb_printf(out, "    %.*s;\n", (int)len, line);
        }
        p = eol ? eol + 1 : p + strlen(p);
    }
}
