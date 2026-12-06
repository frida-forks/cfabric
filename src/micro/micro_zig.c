#include "micro_common.h"
#include <ctype.h>
#include <string.h>

/* MicroZig (.zig) -> C99 translator:
 * Supports: const std = @import("std"); stripping, pub fn main() void -> int main(void),
 * var/const name: type = val; -> long long name = val;,
 * while (cond) : (step) { ... } -> for (; cond; step) { ... },
 * std.debug.print("{d}\n", .{expr}); -> printf("%lld\n", (long long)(expr)); */

void micro_zig_to_c(const char *src, MicroBuf *out) {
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

        char lbuf[1024];
        size_t clen = len < sizeof(lbuf) - 1 ? len : sizeof(lbuf) - 1;
        memcpy(lbuf, line, clen);
        lbuf[clen] = '\0';

        if (len == 0 || strstr(lbuf, "@import(") != NULL || strncmp(lbuf, "//", 2) == 0) {
            p = eol ? eol + 1 : p + strlen(p);
            continue;
        }
        if (strncmp(lbuf, "pub fn main()", 13) == 0 || strncmp(lbuf, "fn main()", 9) == 0) {
            mb_puts(out, "int main(void) {\n");
        } else if (strncmp(lbuf, "var ", 4) == 0 || strncmp(lbuf, "const ", 6) == 0) {
            const char *rest = (strncmp(lbuf, "var ", 4) == 0) ? lbuf + 4 : lbuf + 6;
            const char *colon = strchr(rest, ':');
            const char *eq = strchr(rest, '=');
            if (colon && eq && colon < eq) {
                const char *nend = colon;
                while (nend > rest && isspace((unsigned char)nend[-1])) nend--;
                const char *rhs = eq + 1;
                while (*rhs && isspace((unsigned char)*rhs)) rhs++;
                mb_printf(out, "    long long %.*s = %s\n", (int)(nend - rest), rest, rhs);
            } else {
                mb_printf(out, "    long long %s\n", rest);
            }
        } else if (strncmp(lbuf, "while (", 7) == 0 && strstr(lbuf, ") : (") != NULL) {
            const char *cond_start = lbuf + 7;
            const char *sep = strstr(cond_start, ") : (");
            const char *step_start = sep + 5;
            const char *step_end = strchr(step_start, ')');
            if (sep && step_end) {
                mb_printf(out, "    for (; %.*s; %.*s) {\n",
                          (int)(sep - cond_start), cond_start,
                          (int)(step_end - step_start), step_start);
            } else {
                mb_printf(out, "%s\n", lbuf);
            }
        } else if (strstr(lbuf, "std.debug.print(") != NULL) {
            const char *dot_brace = strstr(lbuf, ".{");
            if (dot_brace) {
                const char *arg = dot_brace + 2;
                while (*arg && isspace((unsigned char)*arg)) arg++;
                const char *endp = strchr(arg, '}');
                if (endp) {
                    while (endp > arg && isspace((unsigned char)endp[-1])) endp--;
                    mb_printf(out, "    printf(\"%%lld\\n\", (long long)(%.*s));\n", (int)(endp - arg), arg);
                }
            }
        } else {
            mb_printf(out, "%s\n", lbuf);
        }
        p = eol ? eol + 1 : p + strlen(p);
    }
}
