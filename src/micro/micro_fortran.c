#include "micro_common.h"
#include <ctype.h>
#include <string.h>

/* MicroFortran (.f90 / .f) -> C99 translator:
 * Supports: PROGRAM name ... END PROGRAM, INTEGER :: x, y = 0,
 * DO I = 1, N ... END DO, IF (cond) THEN ... ELSE ... END IF,
 * PRINT *, expr, ! comments. */

void micro_fortran_to_c(const char *src, MicroBuf *out) {
    mb_emit_prelude(out);
    const char *p = src;
    while (*p) {
        CfStr text = micro_next_trimmed_line(&p);
        const char *line = text.ptr;
        size_t len = text.len;

        if (len == 0 || line[0] == '!' || micro_starts_ci(line, len, "IMPLICIT NONE")) {
            continue;
        }
        if (micro_starts_ci(line, len, "PROGRAM ")) {
            mb_puts(out, "int main(void) {\n");
        } else if (micro_starts_ci(line, len, "END PROGRAM")) {
            mb_puts(out, "    return 0;\n}\n");
        } else if (micro_starts_ci(line, len, "END DO") || micro_starts_ci(line, len, "END IF")) {
            mb_puts(out, "    }\n");
        } else if (micro_starts_ci(line, len, "INTEGER")) {
            const char *dc = strstr(line, "::");
            if (dc && dc < line + len) {
                mb_printf(out, "    int64_t %.*s;\n", (int)(line + len - (dc + 2)), dc + 2);
            }
        } else if (micro_starts_ci(line, len, "DO ")) {
            const char *eq = memchr(line + 3, '=', len - 3);
            const char *comma = eq ? memchr(eq + 1, ',', (size_t)(line + len - (eq + 1))) : NULL;
            if (eq && comma) {
                const char *vn = line + 3;
                size_t vlen = (size_t)(eq - vn);
                while (vlen > 0 && isspace((unsigned char)vn[vlen - 1])) vlen--;
                mb_printf(out, "    for (int64_t %.*s = %.*s; %.*s <= %.*s; %.*s++) {\n",
                          (int)vlen, vn, (int)(comma - (eq + 1)), eq + 1,
                          (int)vlen, vn, (int)(line + len - (comma + 1)), comma + 1,
                          (int)vlen, vn);
            }
        } else if (micro_starts_ci(line, len, "IF ")) {
            const char *lp = memchr(line + 3, '(', len - 3);
            const char *th = lp ? strstr(lp, "THEN") : NULL;
            if (!th && lp) th = strstr(lp, "then");
            if (lp && th) {
                const char *rp = th;
                while (rp > lp && *rp != ')') rp--;
                mb_printf(out, "    if (%.*s) {\n", (int)(rp - (lp + 1)), lp + 1);
            }
        } else if (micro_starts_ci(line, len, "ELSE")) {
            mb_puts(out, "    } else {\n");
        } else if (micro_starts_ci(line, len, "PRINT")) {
            const char *comma = memchr(line, ',', len);
            if (comma && comma < line + len) {
                mb_printf(out, "    printf(\"%%lld\\n\", (long long)(%.*s));\n",
                          (int)(line + len - (comma + 1)), comma + 1);
            }
        } else {
            mb_printf(out, "    %.*s;\n", (int)len, line);
        }
    }
}
