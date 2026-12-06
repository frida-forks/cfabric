#include "micro_common.h"
#include <ctype.h>
#include <string.h>

/* MicroNim (.nim) -> C99 translator:
 * Supports: indentation-based blocks, var/let declarations,
 * for i in a..b:, while cond:, if/elif/else, echo expr -> printf,
 * bitwise ops (and/or/xor/shl/shr). */

static void nim_emit_expr(MicroBuf *out, const char *s, size_t n) {
    for (size_t i = 0; i < n; ) {
        if (i + 3 <= n && memcmp(s + i, "and", 3) == 0 &&
            (i == 0 || !isalnum((unsigned char)s[i - 1])) &&
            (i + 3 == n || !isalnum((unsigned char)s[i + 3]))) {
            mb_puts(out, "&"); i += 3;
        } else if (i + 2 <= n && memcmp(s + i, "or", 2) == 0 &&
                   (i == 0 || !isalnum((unsigned char)s[i - 1])) &&
                   (i + 2 == n || !isalnum((unsigned char)s[i + 2]))) {
            mb_puts(out, "|"); i += 2;
        } else if (i + 3 <= n && memcmp(s + i, "xor", 3) == 0 &&
                   (i == 0 || !isalnum((unsigned char)s[i - 1])) &&
                   (i + 3 == n || !isalnum((unsigned char)s[i + 3]))) {
            mb_puts(out, "^"); i += 3;
        } else if (i + 3 <= n && memcmp(s + i, "shl", 3) == 0 &&
                   (i == 0 || !isalnum((unsigned char)s[i - 1])) &&
                   (i + 3 == n || !isalnum((unsigned char)s[i + 3]))) {
            mb_puts(out, "<<"); i += 3;
        } else if (i + 3 <= n && memcmp(s + i, "shr", 3) == 0 &&
                   (i == 0 || !isalnum((unsigned char)s[i - 1])) &&
                   (i + 3 == n || !isalnum((unsigned char)s[i + 3]))) {
            mb_puts(out, ">>"); i += 3;
        } else {
            mb_putc(out, s[i++]);
        }
    }
}

void micro_nim_to_c(const char *src, MicroBuf *out) {
    mb_emit_prelude(out);
    mb_puts(out, "int main(void) {\n");
    int indent_stack[32] = {0};
    int sp = 0;

    const char *p = src;
    while (*p) {
        const char *eol = strchr(p, '\n');
        size_t linelen = eol ? (size_t)(eol - p) : strlen(p);
        while (linelen > 0 && (p[linelen - 1] == '\r' || isspace((unsigned char)p[linelen - 1]))) linelen--;
        size_t pos = 0;
        while (pos < linelen && (p[pos] == ' ' || p[pos] == '\t')) pos++;
        const char *line = p + pos;
        size_t len = linelen - pos;

        char lbuf[1024];
        size_t clen = len < sizeof(lbuf) - 1 ? len : sizeof(lbuf) - 1;
        memcpy(lbuf, line, clen);
        lbuf[clen] = '\0';

        if (len == 0 || lbuf[0] == '#') {
            p = eol ? eol + 1 : p + strlen(p);
            continue;
        }

        int ind = (int)pos;
        while (sp > 0 && ind < indent_stack[sp]) {
            sp--;
            mb_puts(out, "    }\n");
        }

        if (strncmp(lbuf, "for ", 4) == 0) {
            const char *in_kw = strstr(lbuf + 4, " in ");
            const char *dots = in_kw ? strstr(in_kw + 4, "..") : NULL;
            const char *colon = strrchr(lbuf, ':');
            if (in_kw && dots && colon) {
                const char *var = lbuf + 4;
                const char *start = in_kw + 4;
                const char *end = dots + 2;
                mb_printf(out, "    for (long long %.*s = %.*s; %.*s <= %.*s; %.*s++) {\n",
                          (int)(in_kw - var), var,
                          (int)(dots - start), start,
                          (int)(in_kw - var), var,
                          (int)(colon - end), end,
                          (int)(in_kw - var), var);
                indent_stack[++sp] = ind + 2;
            }
        } else if (strncmp(lbuf, "while ", 6) == 0 && lbuf[clen - 1] == ':') {
            mb_puts(out, "    while (");
            nim_emit_expr(out, lbuf + 6, clen - 7);
            mb_puts(out, ") {\n");
            indent_stack[++sp] = ind + 2;
        } else if (strncmp(lbuf, "if ", 3) == 0 && lbuf[clen - 1] == ':') {
            mb_puts(out, "    if (");
            nim_emit_expr(out, lbuf + 3, clen - 4);
            mb_puts(out, ") {\n");
            indent_stack[++sp] = ind + 2;
        } else if (strncmp(lbuf, "elif ", 5) == 0 && lbuf[clen - 1] == ':') {
            mb_puts(out, "    } else if (");
            nim_emit_expr(out, lbuf + 5, clen - 6);
            mb_puts(out, ") {\n");
            indent_stack[++sp] = ind + 2;
        } else if (strcmp(lbuf, "else:") == 0) {
            mb_puts(out, "    } else {\n");
            indent_stack[++sp] = ind + 2;
        } else if (strncmp(lbuf, "var ", 4) == 0 || strncmp(lbuf, "let ", 4) == 0) {
            mb_puts(out, "    long long ");
            nim_emit_expr(out, lbuf + 4, strlen(lbuf + 4));
            mb_puts(out, ";\n");
        } else if (strncmp(lbuf, "echo ", 5) == 0) {
            mb_puts(out, "    printf(\"%lld\\n\", (long long)(");
            nim_emit_expr(out, lbuf + 5, strlen(lbuf + 5));
            mb_puts(out, "));\n");
        } else {
            mb_puts(out, "    ");
            nim_emit_expr(out, lbuf, clen);
            mb_puts(out, ";\n");
        }
        p = eol ? eol + 1 : p + strlen(p);
    }
    while (sp > 0) {
        sp--;
        mb_puts(out, "    }\n");
    }
    mb_puts(out, "    return 0;\n}\n");
}
