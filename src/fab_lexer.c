#include "fab.h"
#include <ctype.h>
#include <stdlib.h>
#include <string.h>

static void push_tok(FabTok **toks, uint32_t *cnt, uint32_t *cap, FabTok t) {
    if (*cnt >= *cap) {
        *cap = *cap ? *cap * 2 : 512;
        *toks = (FabTok *)realloc(*toks, (*cap) * sizeof(FabTok));
        if (!*toks) cf_die((int)t.line, "fab: out of memory in lexer");
    }
    (*toks)[(*cnt)++] = t;
}

void fab_lex(const char *src, FabTok **out_toks, uint32_t *out_count) {
    FabTok *toks = NULL;
    uint32_t cnt = 0, cap = 0;
    int indent_stack[64];
    int indent_sp = 0;
    indent_stack[0] = 0;

    const char *p = src;
    uint32_t line = 1;
    bool at_line_start = true;
    int paren_depth = 0;

    while (*p) {
        if (at_line_start) {
            int indent = 0;
            while (*p == ' ' || *p == '\t') {
                indent += (*p == '\t') ? 4 : 1;
                p++;
            }
            if (*p == '\n') { p++; line++; continue; }
            if (*p == '\r') { p++; continue; }
            if ((p[0] == '/' && p[1] == '/') || *p == '#') {
                while (*p && *p != '\n') p++;
                continue;
            }
            if (*p == '\0') break;
            if (paren_depth == 0) {
                if (indent > indent_stack[indent_sp]) {
                    if (indent_sp + 1 >= 64) cf_die((int)line, "fab: indentation too deep");
                    indent_stack[++indent_sp] = indent;
                    push_tok(&toks, &cnt, &cap, (FabTok){FAB_INDENT, line, p, 0, 0, 0});
                } else {
                    while (indent < indent_stack[indent_sp]) {
                        indent_sp--;
                        push_tok(&toks, &cnt, &cap, (FabTok){FAB_DEDENT, line, p, 0, 0, 0});
                    }
                    if (indent != indent_stack[indent_sp]) {
                        cf_die((int)line, "fab: inconsistent indentation");
                    }
                }
            }
            at_line_start = false;
        }

        if (*p == ' ' || *p == '\t' || *p == '\r') { p++; continue; }
        if (*p == '\n') {
            if (paren_depth == 0 && cnt > 0 && toks[cnt - 1].kind != FAB_NEWLINE &&
                toks[cnt - 1].kind != FAB_INDENT && toks[cnt - 1].kind != FAB_DEDENT) {
                push_tok(&toks, &cnt, &cap, (FabTok){FAB_NEWLINE, line, p, 1, 0, 0});
            }
            p++;
            line++;
            at_line_start = true;
            continue;
        }
        if ((p[0] == '/' && p[1] == '/') || *p == '#') {
            while (*p && *p != '\n') p++;
            continue;
        }

        if (isalpha((unsigned char)*p) || *p == '_') {
            const char *st = p;
            while (isalnum((unsigned char)*p) || *p == '_') p++;
            push_tok(&toks, &cnt, &cap, (FabTok){FAB_IDENT, line, st, (uint32_t)(p - st), 0, 0});
            continue;
        }

        if (isdigit((unsigned char)*p)) {
            const char *st = p;
            bool is_float = false;
            if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) {
                p += 2;
                while (isxdigit((unsigned char)*p) || *p == '_') p++;
            } else {
                while (isdigit((unsigned char)*p) || *p == '_') p++;
                if (*p == '.' && isdigit((unsigned char)p[1])) {
                    is_float = true;
                    p++;
                    while (isdigit((unsigned char)*p) || *p == '_') p++;
                }
            }
            char buf[128];
            size_t bi = 0;
            for (const char *q = st; q < p && bi + 1 < sizeof(buf); q++) {
                if (*q != '_') buf[bi++] = *q;
            }
            buf[bi] = '\0';
            if (is_float) {
                push_tok(&toks, &cnt, &cap, (FabTok){FAB_FLOAT, line, st, (uint32_t)(p - st), 0, strtod(buf, NULL)});
            } else {
                push_tok(&toks, &cnt, &cap, (FabTok){FAB_INT, line, st, (uint32_t)(p - st), (int64_t)strtoull(buf, NULL, 0), 0});
            }
            continue;
        }

        if (*p == '"') {
            p++;
            const char *st = p;
            while (*p && *p != '"') {
                if (*p == '\\' && p[1]) p++;
                p++;
            }
            uint32_t len = (uint32_t)(p - st);
            if (*p == '"') p++;
            push_tok(&toks, &cnt, &cap, (FabTok){FAB_STR, line, st, len, 0, 0});
            continue;
        }

        if (p[0] == '?' && p[1] == '?') {
            push_tok(&toks, &cnt, &cap, (FabTok){FAB_QMARKQMARK, line, p, 2, 0, 0}); p += 2; continue;
        }
        if (p[0] == '.' && p[1] == '.' && p[2] == '.') {
            push_tok(&toks, &cnt, &cap, (FabTok){FAB_ELLIPSIS, line, p, 3, 0, 0}); p += 3; continue;
        }
        if (p[0] == '.' && p[1] == '.' && p[2] == '=') {
            push_tok(&toks, &cnt, &cap, (FabTok){FAB_DOTDOTEQ, line, p, 3, 0, 0}); p += 3; continue;
        }
        if (p[0] == '.' && p[1] == '.') {
            push_tok(&toks, &cnt, &cap, (FabTok){FAB_DOTDOT, line, p, 2, 0, 0}); p += 2; continue;
        }
        if (p[0] == '-' && p[1] == '>') {
            push_tok(&toks, &cnt, &cap, (FabTok){FAB_ARROW, line, p, 2, 0, 0}); p += 2; continue;
        }
        if (p[0] == ':' && p[1] == '=') {
            push_tok(&toks, &cnt, &cap, (FabTok){FAB_COLONEQ, line, p, 2, 0, 0}); p += 2; continue;
        }
        if (p[0] == '=' && p[1] == '=') {
            push_tok(&toks, &cnt, &cap, (FabTok){FAB_EQEQ, line, p, 2, 0, 0}); p += 2; continue;
        }
        if (p[0] == '!' && p[1] == '=') {
            push_tok(&toks, &cnt, &cap, (FabTok){FAB_NEQ, line, p, 2, 0, 0}); p += 2; continue;
        }
        if (p[0] == '<' && p[1] == '=') {
            push_tok(&toks, &cnt, &cap, (FabTok){FAB_LE, line, p, 2, 0, 0}); p += 2; continue;
        }
        if (p[0] == '+' && p[1] == '+') { push_tok(&toks, &cnt, &cap, (FabTok){FAB_PLUSPLUS, line, p, 2, 0, 0}); p += 2; continue; }
        if (p[0] == '+' && p[1] == '=') { push_tok(&toks, &cnt, &cap, (FabTok){FAB_PLUSEQ, line, p, 2, 0, 0}); p += 2; continue; }
        if (p[0] == '-' && p[1] == '-') { push_tok(&toks, &cnt, &cap, (FabTok){FAB_MINUSMINUS, line, p, 2, 0, 0}); p += 2; continue; }
        if (p[0] == '-' && p[1] == '=') { push_tok(&toks, &cnt, &cap, (FabTok){FAB_MINUSEQ, line, p, 2, 0, 0}); p += 2; continue; }
        if (p[0] == '*' && p[1] == '=') { push_tok(&toks, &cnt, &cap, (FabTok){FAB_STAREQ, line, p, 2, 0, 0}); p += 2; continue; }
        if (p[0] == '/' && p[1] == '=') { push_tok(&toks, &cnt, &cap, (FabTok){FAB_SLASHEQ, line, p, 2, 0, 0}); p += 2; continue; }
        if (p[0] == '>' && p[1] == '=') {
            push_tok(&toks, &cnt, &cap, (FabTok){FAB_GE, line, p, 2, 0, 0}); p += 2; continue;
        }

        FabTokKind k = FAB_EOF;
        switch (*p) {
        case '(': k = FAB_LPAREN; paren_depth++; break;
        case ')': k = FAB_RPAREN; if (paren_depth > 0) paren_depth--; break;
        case '[': k = FAB_LBRACK; paren_depth++; break;
        case ']': k = FAB_RBRACK; if (paren_depth > 0) paren_depth--; break;
        case ',': k = FAB_COMMA; break;
        case ':': k = FAB_COLON; break;
        case '|': k = FAB_PIPE; break;
        case '+': k = FAB_PLUS; break;
        case '-': k = FAB_MINUS; break;
        case '*': k = FAB_STAR; break;
        case '/': k = FAB_SLASH; break;
        case '%': k = FAB_PERCENT; break;
        case '=': k = FAB_EQ; break;
        case '<': k = FAB_LT; break;
        case '>': k = FAB_GT; break;
        case '!': k = FAB_BANG; break;
        case '.': k = FAB_DOT; break;
        case '?': k = FAB_QMARK; break;
        default: cf_die((int)line, "fab: unexpected character '%c'", *p);
        }
        push_tok(&toks, &cnt, &cap, (FabTok){k, line, p, 1, 0, 0});
        p++;
    }

    while (indent_sp > 0) {
        indent_sp--;
        push_tok(&toks, &cnt, &cap, (FabTok){FAB_DEDENT, line, p, 0, 0, 0});
    }
    push_tok(&toks, &cnt, &cap, (FabTok){FAB_EOF, line, p, 0, 0, 0});
    *out_toks = toks;
    *out_count = cnt;
}
