#include "micro_common.h"
#include <ctype.h>
#include <string.h>

/* MicroPHP (.php) -> C99 translator:
 * Supports: <?php, ?>, function f($a, $b) {, $var = expr;,
 * echo expr . "\n"; / echo expr;, for/while/if/else/return. */

static void php_emit_expr(MicroBuf *out, const char *s, size_t n) {
    for (size_t i = 0; i < n; i++) {
        if (s[i] == '$') continue; /* strip $ sigil */
        mb_putc(out, s[i]);
    }
}

void micro_php_to_c(const char *src, MicroBuf *out) {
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

        if (len == 0 || strncmp(line, "<?php", 5) == 0 || strncmp(line, "?>", 2) == 0) {
            p = eol ? eol + 1 : p + strlen(p);
            continue;
        }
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
                nlocals = 0;
                while (ap < rp) {
                    while (ap < rp && (isspace((unsigned char)*ap) || *ap == ',' || *ap == '$')) ap++;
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
        } else if (len > 5 && strncmp(line, "echo ", 5) == 0) {
            const char *expr = line + 5;
            size_t elen = len - 5;
            if (elen > 0 && expr[elen - 1] == ';') elen--;
            mb_puts(out, "    printf(\"%lld\\n\", (long long)(");
            php_emit_expr(out, expr, elen);
            mb_puts(out, "));\n");
        } else if (line[0] == '$') {
            const char *vn = line + 1;
            const char *ve = vn;
            while (ve < line + len && (isalnum((unsigned char)*ve) || *ve == '_')) ve++;
            size_t vlen = (size_t)(ve - vn);
            bool known = false;
            for (int l = 0; l < nlocals; l++) {
                if (strlen(locals[l]) == vlen && strncmp(locals[l], vn, vlen) == 0) { known = true; break; }
            }
            const char *eq = memchr(ve, '=', (size_t)(line + len - ve));
            mb_puts(out, "    ");
            if (!known && eq && eq[1] != '=') {
                mb_puts(out, "int64_t ");
                if (nlocals < 128 && vlen < 64) {
                    memcpy(locals[nlocals], vn, vlen);
                    locals[nlocals][vlen] = '\0';
                    nlocals++;
                }
            }
            php_emit_expr(out, line, len);
            mb_puts(out, "\n");
        } else {
            mb_puts(out, "    ");
            php_emit_expr(out, line, len);
            mb_puts(out, "\n");
        }
        p = eol ? eol + 1 : p + strlen(p);
    }
}
