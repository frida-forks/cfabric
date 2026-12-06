/*
 * MicroV (Vlang) -> C99 lowering frontend.
 * Supports a static numeric & FPGA-HLS subset of V:
 *   - module main / import ... (ignored)
 *   - // and block comments
 *   - fn name(a int, b int) int { ... } and fn main() { ... }
 *   - mut x := expr, x := expr, mut arr := [1, 2, 3]
 *   - if cond { ... } else if cond { ... } else { ... }
 *   - for i in a..b { ... }, for cond { ... }, for { ... }, break, continue, return
 *   - println(expr)
 */
#include "micro_common.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *v_map_type(const char *t, size_t len) {
    if (len == 3 && strncmp(t, "f64", 3) == 0) return "double";
    if (len == 3 && strncmp(t, "f32", 3) == 0) return "float";
    return "int64_t";
}

static void v_emit_expr(MicroBuf *out, const char *s, size_t len) {
    while (len > 0 && isspace((unsigned char)*s)) { s++; len--; }
    while (len > 0 && isspace((unsigned char)s[len - 1])) len--;

    if (len >= 8 && strncmp(s, "println(", 8) == 0 && s[len - 1] == ')') {
        mb_puts(out, "printf(\"%lld\\n\", (long long)(");
        mb_printf(out, "%.*s", (int)(len - 9), s + 8);
        mb_puts(out, "))");
        return;
    }

    for (size_t i = 0; i < len; i++) {
        if (i + 4 <= len && strncmp(s + i, "true", 4) == 0 &&
            (i == 0 || (!isalnum((unsigned char)s[i - 1]) && s[i - 1] != '_')) &&
            (i + 4 == len || (!isalnum((unsigned char)s[i + 4]) && s[i + 4] != '_'))) {
            mb_puts(out, "1");
            i += 3;
            continue;
        }
        if (i + 5 <= len && strncmp(s + i, "false", 5) == 0 &&
            (i == 0 || (!isalnum((unsigned char)s[i - 1]) && s[i - 1] != '_')) &&
            (i + 5 == len || (!isalnum((unsigned char)s[i + 5]) && s[i + 5] != '_'))) {
            mb_puts(out, "0");
            i += 4;
            continue;
        }
        mb_putc(out, s[i]);
    }
}

static void v_emit_fn_sig(MicroBuf *out, const char *line) {
    const char *p = line + 2;
    while (*p && isspace((unsigned char)*p)) p++;
    const char *lp = strchr(p, '(');
    if (!lp) return;
    const char *rp = strchr(lp + 1, ')');
    if (!rp) return;

    const char *name_end = lp;
    while (name_end > p && isspace((unsigned char)name_end[-1])) name_end--;
    size_t name_len = (size_t)(name_end - p);
    int is_main = (name_len == 4 && strncmp(p, "main", 4) == 0);

    const char *after_rp = rp + 1;
    while (*after_rp && isspace((unsigned char)*after_rp)) after_rp++;
    const char *brace = strchr(after_rp, '{');
    const char *ret_end = brace ? brace : after_rp + strlen(after_rp);
    while (ret_end > after_rp && isspace((unsigned char)ret_end[-1])) ret_end--;

    if (is_main) {
        mb_puts(out, "int main(void) {\n");
        return;
    }

    if (ret_end > after_rp) {
        mb_puts(out, v_map_type(after_rp, (size_t)(ret_end - after_rp)));
    } else {
        mb_puts(out, "void");
    }
    mb_putc(out, ' ');
    mb_printf(out, "%.*s", (int)name_len, p);
    mb_putc(out, '(');

    const char *q = lp + 1;
    int first = 1;
    while (q < rp) {
        while (q < rp && isspace((unsigned char)*q)) q++;
        if (q >= rp) break;
        const char *comma = q;
        while (comma < rp && *comma != ',') comma++;

        const char *pe = comma;
        while (pe > q && isspace((unsigned char)pe[-1])) pe--;
        /* V param: `name type` */
        const char *sp = pe;
        while (sp > q && !isspace((unsigned char)sp[-1])) sp--;
        const char *tstart = sp;
        size_t tlen = (size_t)(pe - tstart);
        const char *nend = sp;
        while (nend > q && isspace((unsigned char)nend[-1])) nend--;
        if (!first) mb_puts(out, ", ");
        mb_puts(out, v_map_type(tstart, tlen));
        mb_putc(out, ' ');
        mb_printf(out, "%.*s", (int)(nend - q), q);
        first = 0;
        q = (comma < rp) ? comma + 1 : rp;
    }
    if (first) mb_puts(out, "void");
    mb_puts(out, ") {\n");
}

void micro_v_to_c(const char *src, MicroBuf *out) {
    size_t len = strlen(src);
    mb_puts(out, "#include <stdio.h>\n#include <stdint.h>\n\n");

    int in_block_comment = 0;
    size_t i = 0;
    while (i < len) {
        size_t line_start = i;
        while (i < len && src[i] != '\n') i++;
        size_t line_len = i - line_start;
        if (i < len && src[i] == '\n') i++;

        char buf[2048];
        if (line_len >= sizeof(buf)) line_len = sizeof(buf) - 1;
        size_t b = 0;
        for (size_t k = 0; k < line_len; k++) {
            char c = src[line_start + k];
            if (in_block_comment) {
                if (c == '*' && k + 1 < line_len && src[line_start + k + 1] == '/') {
                    in_block_comment = 0;
                    k++;
                }
                continue;
            }
            if (c == '/' && k + 1 < line_len && src[line_start + k + 1] == '*') {
                in_block_comment = 1;
                k++;
                continue;
            }
            if (c == '/' && k + 1 < line_len && src[line_start + k + 1] == '/') {
                break;
            }
            buf[b++] = c;
        }
        buf[b] = '\0';

        char *t = buf;
        while (*t && isspace((unsigned char)*t)) t++;
        size_t tlen = strlen(t);
        while (tlen > 0 && isspace((unsigned char)t[tlen - 1])) t[--tlen] = '\0';
        if (tlen == 0) continue;

        if (strncmp(t, "module ", 7) == 0 || strncmp(t, "import ", 7) == 0) {
            continue;
        }

        if (strncmp(t, "fn ", 3) == 0) {
            v_emit_fn_sig(out, t);
            continue;
        }

        if (strcmp(t, "}") == 0) {
            mb_puts(out, "}\n");
            continue;
        }

        if (strncmp(t, "} else if ", 10) == 0) {
            size_t clen = tlen - 10;
            if (clen > 0 && t[tlen - 1] == '{') clen--;
            mb_puts(out, "} else if (");
            v_emit_expr(out, t + 10, clen);
            mb_puts(out, ") {\n");
            continue;
        }

        if (strcmp(t, "} else {") == 0) {
            mb_puts(out, "} else {\n");
            continue;
        }

        if (strncmp(t, "if ", 3) == 0 && t[tlen - 1] == '{') {
            mb_puts(out, "if (");
            v_emit_expr(out, t + 3, tlen - 4);
            mb_puts(out, ") {\n");
            continue;
        }

        if (strcmp(t, "for {") == 0) {
            mb_puts(out, "while (1) {\n");
            continue;
        }

        if (strncmp(t, "for ", 4) == 0 && t[tlen - 1] == '{') {
            const char *in_kw = strstr(t + 4, " in ");
            const char *dots = in_kw ? strstr(in_kw + 4, "..") : NULL;
            if (in_kw && dots) {
                const char *var = t + 4;
                while (*var && isspace((unsigned char)*var)) var++;
                size_t vlen = (size_t)(in_kw - var);
                while (vlen > 0 && isspace((unsigned char)var[vlen - 1])) vlen--;
                const char *start = in_kw + 4;
                size_t slen = (size_t)(dots - start);
                const char *end = dots + 2;
                size_t elen = (size_t)((t + tlen - 1) - end);
                mb_printf(out, "for (int64_t %.*s = ", (int)vlen, var);
                v_emit_expr(out, start, slen);
                mb_printf(out, "; %.*s < ", (int)vlen, var);
                v_emit_expr(out, end, elen);
                mb_printf(out, "; %.*s++) {\n", (int)vlen, var);
            } else {
                mb_puts(out, "while (");
                v_emit_expr(out, t + 4, tlen - 5);
                mb_puts(out, ") {\n");
            }
            continue;
        }

        if (strcmp(t, "break") == 0 || strcmp(t, "continue") == 0) {
            mb_printf(out, "%s;\n", t);
            continue;
        }

        if (strncmp(t, "return", 6) == 0 && (tlen == 6 || isspace((unsigned char)t[6]))) {
            if (tlen == 6) {
                mb_puts(out, "return;\n");
            } else {
                mb_puts(out, "return ");
                v_emit_expr(out, t + 7, tlen - 7);
                mb_puts(out, ";\n");
            }
            continue;
        }

        /* `mut x := expr` or `x := expr` */
        const char *assign = strstr(t, ":=");
        if (assign) {
            const char *lhs = t;
            if (strncmp(lhs, "mut ", 4) == 0) lhs += 4;
            while (*lhs && isspace((unsigned char)*lhs)) lhs++;
            size_t lhs_len = (size_t)(assign - lhs);
            while (lhs_len > 0 && isspace((unsigned char)lhs[lhs_len - 1])) lhs_len--;

            const char *rhs = assign + 2;
            while (*rhs && isspace((unsigned char)*rhs)) rhs++;
            size_t rhs_len = strlen(rhs);

            if (rhs_len >= 2 && rhs[0] == '[' && rhs[rhs_len - 1] == ']') {
                mb_printf(out, "int64_t %.*s[] = {", (int)lhs_len, lhs);
                v_emit_expr(out, rhs + 1, rhs_len - 2);
                mb_puts(out, "};\n");
            } else {
                mb_printf(out, "int64_t %.*s = ", (int)lhs_len, lhs);
                v_emit_expr(out, rhs, rhs_len);
                mb_puts(out, ";\n");
            }
            continue;
        }

        v_emit_expr(out, t, tlen);
        mb_puts(out, ";\n");
    }
}
