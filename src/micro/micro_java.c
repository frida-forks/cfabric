#include "micro_common.h"
#include <ctype.h>
#include <string.h>

/* MicroJava (.java) -> C99 translator:
 * Supports: public class X { ... }, public static int main(String[] args),
 * static methods, int/long/boolean/float/double, System.out.println(...),
 * for/while/if/else/return. */

void micro_java_to_c(const char *src, MicroBuf *out) {
    mb_emit_prelude(out);
    int brace_depth = 0;
    int class_depth = -1;
    const char *p = src;
    while (*p) {
        CfStr text = micro_next_trimmed_line(&p);
        const char *line = text.ptr;
        size_t len = text.len;

        if (len == 0) { continue; }

        if (strstr(line, "class ") && memchr(line, '{', len)) {
            class_depth = brace_depth;
            brace_depth++;
            continue;
        }
        if (len == 1 && line[0] == '}') {
            brace_depth--;
            if (brace_depth == class_depth) {
                class_depth = -1;
                continue;
            }
            mb_puts(out, "}\n");
            continue;
        }
        for (size_t k = 0; k < len; k++) {
            if (line[k] == '{') brace_depth++;
            else if (line[k] == '}') brace_depth--;
        }

        if (strstr(line, "main(String")) {
            mb_puts(out, "int main(void) {\n");
        } else if (len > 19 && strncmp(line, "System.out.println(", 19) == 0) {
            const char *rp = line + len;
            while (rp > line && (rp[-1] == ';' || rp[-1] == ')' || isspace((unsigned char)rp[-1]))) rp--;
            mb_printf(out, "    printf(\"%%lld\\n\", (long long)(%.*s));\n", (int)(rp - (line + 19)), line + 19);
        } else {
            /* Strip leading public / private / static */
            const char *s = line;
            size_t slen = len;
            if (slen > 7 && strncmp(s, "public ", 7) == 0) { s += 7; slen -= 7; }
            if (slen > 8 && strncmp(s, "private ", 8) == 0) { s += 8; slen -= 8; }
            if (slen > 7 && strncmp(s, "static ", 7) == 0) { s += 7; slen -= 7; }
            mb_printf(out, "    %.*s\n", (int)slen, s);
        }
    }
}
