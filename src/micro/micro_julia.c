#include "micro_common.h"
#include <ctype.h>
#include <string.h>

/* MicroJulia (.jl) -> C99 translator:
 * Supports: function f(x::Int64)::Int64 ... end, for i in a:b ... end,
 * while cond ... end, if cond ... elseif cond ... else ... end, println(...). */

void micro_julia_to_c(const char *src, MicroBuf *out) {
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

        if (len > 9 && strncmp(line, "function ", 9) == 0) {
            const char *lp = memchr(line + 9, '(', len - 9);
            const char *rp = lp ? memchr(lp, ')', (size_t)(line + len - lp)) : NULL;
            if (lp && rp) {
                char fname[64];
                size_t fnlen = (size_t)(lp - (line + 9));
                if (fnlen >= sizeof(fname)) fnlen = sizeof(fname) - 1;
                memcpy(fname, line + 9, fnlen);
                fname[fnlen] = '\0';
                nlocals = 0;
                mb_printf(out, "%s %s(", (strcmp(fname, "main") == 0) ? "int" : "int64_t", fname);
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
                mb_puts(out, ") {\n");
            }
        } else if (len == 3 && strncmp(line, "end", 3) == 0) {
            mb_puts(out, "}\n");
        } else if (len > 4 && strncmp(line, "for ", 4) == 0) {
            const char *in_kw = strstr(line, " in ");
            const char *colon = in_kw ? memchr(in_kw + 4, ':', (size_t)(line + len - (in_kw + 4))) : NULL;
            if (in_kw && colon) {
                const char *vn = line + 4;
                size_t vlen = (size_t)(in_kw - vn);
                while (vlen > 0 && isspace((unsigned char)vn[vlen - 1])) vlen--;
                mb_printf(out, "    for (int64_t %.*s = %.*s; %.*s <= %.*s; %.*s++) {\n",
                          (int)vlen, vn, (int)(colon - (in_kw + 4)), in_kw + 4,
                          (int)vlen, vn, (int)(line + len - (colon + 1)), colon + 1,
                          (int)vlen, vn);
            }
        } else if (len > 3 && strncmp(line, "if ", 3) == 0) {
            mb_printf(out, "    if (%.*s) {\n", (int)(len - 3), line + 3);
        } else if (len > 7 && strncmp(line, "elseif ", 7) == 0) {
            mb_printf(out, "    } else if (%.*s) {\n", (int)(len - 7), line + 7);
        } else if (len == 4 && strncmp(line, "else", 4) == 0) {
            mb_puts(out, "    } else {\n");
        } else if (len > 6 && strncmp(line, "while ", 6) == 0) {
            mb_printf(out, "    while (%.*s) {\n", (int)(len - 6), line + 6);
        } else if (len > 8 && strncmp(line, "println(", 8) == 0 && line[len - 1] == ')') {
            mb_printf(out, "    printf(\"%%lld\\n\", (long long)(%.*s));\n", (int)(len - 9), line + 8);
        } else {
            const char *eq = memchr(line, '=', len);
            if (eq && eq > line && eq[1] != '=' && eq[-1] != '!' && eq[-1] != '<' && eq[-1] != '>' && eq[-1] != '+' && eq[-1] != '-') {
                size_t vlen = (size_t)(eq - line);
                while (vlen > 0 && isspace((unsigned char)line[vlen - 1])) vlen--;
                bool known = false;
                for (int l = 0; l < nlocals; l++) {
                    if (strlen(locals[l]) == vlen && strncmp(locals[l], line, vlen) == 0) { known = true; break; }
                }
                if (!known && vlen > 0 && vlen < 64) {
                    mb_puts(out, "    int64_t ");
                    memcpy(locals[nlocals], line, vlen);
                    locals[nlocals][vlen] = '\0';
                    nlocals++;
                } else {
                    mb_puts(out, "    ");
                }
                mb_printf(out, "%.*s;\n", (int)len, line);
            } else {
                mb_printf(out, "    %.*s;\n", (int)len, line);
            }
        }
        p = eol ? eol + 1 : p + strlen(p);
    }
}
