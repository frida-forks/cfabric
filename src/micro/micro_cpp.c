#include "micro_common.h"
#include <ctype.h>
#include <string.h>

/* MicroC++ (.cpp / .cc / .cxx) -> C99 translator:
 * Supports: #include <iostream> / using namespace std; stripping,
 * auto -> int64_t, constexpr -> const, std::cout << expr << std::endl; -> printf,
 * standard C99 control flow & functions. */

void micro_cpp_to_c(const char *src, MicroBuf *out) {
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

        if (len == 0 || strncmp(lbuf, "#include <iostream>", 19) == 0 ||
            strncmp(lbuf, "using namespace ", 16) == 0) {
            p = eol ? eol + 1 : p + strlen(p);
            continue;
        }
        if (len > 5 && strncmp(lbuf, "auto ", 5) == 0) {
            mb_printf(out, "    long long %.*s\n", (int)(len - 5), line + 5);
        } else if (len > 10 && strncmp(lbuf, "constexpr ", 10) == 0) {
            mb_printf(out, "    const %.*s\n", (int)(len - 10), line + 10);
        } else if (strstr(lbuf, "cout") && strstr(lbuf, "<<")) {
            const char *s1 = strstr(lbuf, "<<");
            if (s1) {
                s1 += 2;
                while (*s1 && isspace((unsigned char)*s1)) s1++;
                const char *s2 = strstr(s1, "<<");
                const char *endp = s2 ? s2 : (lbuf + clen);
                while (endp > s1 && (endp[-1] == ';' || isspace((unsigned char)endp[-1]))) endp--;
                mb_printf(out, "    printf(\"%%lld\\n\", (long long)(%.*s));\n", (int)(endp - s1), s1);
            }
        } else {
            mb_printf(out, "%.*s\n", (int)len, line);
        }
        p = eol ? eol + 1 : p + strlen(p);
    }
}
