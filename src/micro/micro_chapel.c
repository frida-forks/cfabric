#include "micro_common.h"
#include <ctype.h>
#include <string.h>

/* MicroChapel (.chpl) -> C99 translator:
 * Supports: proc main() { ... }, var/const declarations,
 * for i in a..b do / { ... }, while cond { ... },
 * writeln(expr); -> printf("%lld\n", (long long)(expr)); */

void micro_chapel_to_c(const char *src, MicroBuf *out) {
    mb_emit_prelude(out);
    int has_main = strstr(src, "proc main") != NULL;
    if (!has_main) mb_puts(out, "int main(void) {\n");

    const char *p = src;
    while (*p) {
        const char *eol = strchr(p, '\n');
        size_t linelen = eol ? (size_t)(eol - p) : strlen(p);
        while (linelen > 0 && (p[linelen - 1] == '\r' || isspace((unsigned char)p[linelen - 1]))) linelen--;
        size_t pos = 0;
        while (pos < linelen && isspace((unsigned char)p[pos])) pos++;
        const char *line = p + pos;
        size_t len = linelen - pos;

        char lbuf[1024];
        size_t clen = len < sizeof(lbuf) - 1 ? len : sizeof(lbuf) - 1;
        memcpy(lbuf, line, clen);
        lbuf[clen] = '\0';

        if (len == 0 || strncmp(lbuf, "//", 2) == 0) {
            p = eol ? eol + 1 : p + strlen(p);
            continue;
        }
        if (strncmp(lbuf, "proc main()", 11) == 0) {
            mb_puts(out, "int main(void) {\n");
        } else if (strncmp(lbuf, "var ", 4) == 0 || strncmp(lbuf, "const ", 6) == 0) {
            const char *rest = (strncmp(lbuf, "var ", 4) == 0) ? lbuf + 4 : lbuf + 6;
            mb_printf(out, "    long long %s\n", rest);
        } else if (strncmp(lbuf, "for ", 4) == 0) {
            const char *in_kw = strstr(lbuf + 4, " in ");
            const char *dots = in_kw ? strstr(in_kw + 4, "..") : NULL;
            const char *brace = strchr(lbuf, '{');
            if (in_kw && dots && brace) {
                const char *var = lbuf + 4;
                const char *start = in_kw + 4;
                const char *end = dots + 2;
                const char *eend = brace;
                while (eend > end && isspace((unsigned char)eend[-1])) eend--;
                mb_printf(out, "    for (long long %.*s = %.*s; %.*s <= %.*s; %.*s++) {\n",
                          (int)(in_kw - var), var,
                          (int)(dots - start), start,
                          (int)(in_kw - var), var,
                          (int)(eend - end), end,
                          (int)(in_kw - var), var);
            } else {
                mb_printf(out, "%s\n", lbuf);
            }
        } else if (strncmp(lbuf, "writeln(", 8) == 0) {
            const char *arg = lbuf + 8;
            const char *endp = strrchr(arg, ')');
            if (endp) {
                mb_printf(out, "    printf(\"%%lld\\n\", (long long)(%.*s));\n", (int)(endp - arg), arg);
            }
        } else {
            mb_printf(out, "%s\n", lbuf);
        }
        p = eol ? eol + 1 : p + strlen(p);
    }
    if (!has_main) mb_puts(out, "    return 0;\n}\n");
}
