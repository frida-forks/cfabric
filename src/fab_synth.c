#include "fab.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    char name[64];
    char enum_name[64];
    int  nfields;
    char fnames[8][64];
    char ftypes[8][64];
} FabEnumVar;

typedef struct {
    char name[64];
    int  nfields;
    char fnames[16][64];
    char ftypes[16][64];
    char fdefs[16][128];
} FabStructDef;

typedef struct {
    char name[64];
    int  nparams;
    char pdefs[16][128];
} FabFnDef;

typedef struct {
    FabTok  *toks;
    uint32_t count;
    uint32_t pos;
    char    *buf;
    size_t   len;
    size_t   cap;
    int      tmp_id;
    char     loaded_mods[32][128];
    int      loaded_mod_count;
    FabEnumVar enum_vars[64];
    int        enum_var_count;
    FabStructDef structs[32];
    int          struct_count;
    FabFnDef     fns[64];
    int          fn_count;
} FabParser;

static void sb_append(FabParser *p, const char *s, size_t n) {
    if (p->len + n + 1 > p->cap) {
        p->cap = p->cap ? p->cap * 2 : 4096;
        while (p->len + n + 1 > p->cap) p->cap *= 2;
        p->buf = (char *)realloc(p->buf, p->cap);
        if (!p->buf) cf_die(0, "fab: out of memory");
    }
    memcpy(p->buf + p->len, s, n);
    p->len += n;
    p->buf[p->len] = '\0';
}

static void sb_printf(FabParser *p, const char *fmt, ...) {
    char tmp[1024];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(tmp, sizeof(tmp), fmt, ap);
    va_end(ap);
    if (n > 0) sb_append(p, tmp, (size_t)n);
}

static FabTok *peek(FabParser *p) { return &p->toks[p->pos]; }
static bool at(FabParser *p, FabTokKind k) { return peek(p)->kind == k; }
static bool at_ident(FabParser *p, const char *s) {
    FabTok *t = peek(p);
    return t->kind == FAB_IDENT && strlen(s) == t->len && memcmp(t->ptr, s, t->len) == 0;
}
static FabTok *advance(FabParser *p) { return &p->toks[p->pos++]; }
static void expect(FabParser *p, FabTokKind k, const char *msg) {
    if (!at(p, k)) cf_die((int)peek(p)->line, "fab: expected %s", msg);
    p->pos++;
}

static void map_type(FabParser *p, char *out, size_t out_sz) {
    if (at(p, FAB_STAR)) {
        advance(p);
        char inner[128];
        map_type(p, inner, sizeof(inner));
        snprintf(out, out_sz, "%s * restrict", inner);
        return;
    }
    if (at(p, FAB_LBRACK)) {
        advance(p);
        char inner[128];
        map_type(p, inner, sizeof(inner));
        expect(p, FAB_RBRACK, "']'");
        if (strcmp(inner, "int64_t") == 0) snprintf(out, out_sz, "_fab_list_int64_t");
        else if (strcmp(inner, "double") == 0) snprintf(out, out_sz, "_fab_list_double");
        else if (strcmp(inner, "const char *") == 0) snprintf(out, out_sz, "_fab_list_cstr");
        else snprintf(out, out_sz, "_fab_list_%s", inner);
        return;
    }
    FabTok *t = peek(p);
    if (t->kind != FAB_IDENT) cf_die((int)t->line, "fab: expected type");
    advance(p);
    if (t->len == 6 && !memcmp(t->ptr, "Result", 6) && at(p, FAB_LBRACK)) {
        advance(p);
        char ok_t[128], err_t[128] = "const char *";
        map_type(p, ok_t, sizeof(ok_t));
        if (at(p, FAB_COMMA)) {
            advance(p);
            map_type(p, err_t, sizeof(err_t));
        }
        expect(p, FAB_RBRACK, "']'");
        snprintf(out, out_sz, "_fab_res_int64_t_cstr");
        return;
    }
    if (t->len == 5 && !memcmp(t->ptr, "stack", 5)) {
        if (at(p, FAB_LBRACK)) {
            advance(p);
            char elem[128];
            map_type(p, elem, sizeof(elem));
            expect(p, FAB_RBRACK, "']'");
        }
        snprintf(out, out_sz, "_fab_stack_int64_t");
        return;
    }
    if (t->len == 3 && !memcmp(t->ptr, "int", 3))       snprintf(out, out_sz, "int64_t");
    else if (t->len == 5 && !memcmp(t->ptr, "float", 5)) snprintf(out, out_sz, "double");
    else if (t->len == 3 && !memcmp(t->ptr, "str", 3))   snprintf(out, out_sz, "const char *");
    else if (t->len == 4 && !memcmp(t->ptr, "cstr", 4))  snprintf(out, out_sz, "const char *");
    else if (t->len == 3 && !memcmp(t->ptr, "i32", 3))   snprintf(out, out_sz, "int32_t");
    else if (t->len == 3 && !memcmp(t->ptr, "i64", 3)) snprintf(out, out_sz, "int64_t");
    else if (t->len == 2 && !memcmp(t->ptr, "i8", 2))  snprintf(out, out_sz, "int8_t");
    else if (t->len == 3 && !memcmp(t->ptr, "i16", 3)) snprintf(out, out_sz, "int16_t");
    else if (t->len == 3 && !memcmp(t->ptr, "u32", 3)) snprintf(out, out_sz, "uint32_t");
    else if (t->len == 3 && !memcmp(t->ptr, "u64", 3)) snprintf(out, out_sz, "uint64_t");
    else if (t->len == 2 && !memcmp(t->ptr, "u8", 2))  snprintf(out, out_sz, "uint8_t");
    else if (t->len == 3 && !memcmp(t->ptr, "u16", 3)) snprintf(out, out_sz, "uint16_t");
    else if (t->len == 3 && !memcmp(t->ptr, "f32", 3)) snprintf(out, out_sz, "float");
    else if (t->len == 3 && !memcmp(t->ptr, "f64", 3)) snprintf(out, out_sz, "double");
    else if (t->len == 4 && !memcmp(t->ptr, "bool", 4)) snprintf(out, out_sz, "bool");
    else if (t->len == 4 && !memcmp(t->ptr, "void", 4)) snprintf(out, out_sz, "void");
    else snprintf(out, out_sz, "%.*s", (int)t->len, t->ptr);
    if (at(p, FAB_QMARK)) {
        advance(p);
        char opt[128];
        if (strcmp(out, "int64_t") == 0) snprintf(opt, sizeof(opt), "_fab_opt_int64_t");
        else if (strcmp(out, "double") == 0) snprintf(opt, sizeof(opt), "_fab_opt_double");
        else if (strcmp(out, "const char *") == 0) snprintf(opt, sizeof(opt), "_fab_opt_cstr");
        else snprintf(opt, sizeof(opt), "_fab_opt_%s", out);
        snprintf(out, out_sz, "%s", opt);
    }
}

static void emit_expr(FabParser *p, const char *it_name) {
    /* Emit expression tokens until newline, dedent, comma, rparen, rbrack, pipe, or '..' */
    int depth = 0;
    while (!at(p, FAB_EOF)) {
        FabTok *t = peek(p);
        if (depth == 0 && (t->kind == FAB_NEWLINE || t->kind == FAB_DEDENT ||
                           t->kind == FAB_COMMA || t->kind == FAB_RPAREN ||
                           t->kind == FAB_RBRACK || t->kind == FAB_PIPE ||
                           t->kind == FAB_DOTDOT || t->kind == FAB_DOTDOTEQ ||
                           t->kind == FAB_ARROW || t->kind == FAB_COLON)) {
            break;
        }
        advance(p);
        switch (t->kind) {
        case FAB_LPAREN: depth++; sb_append(p, "(", 1); break;
        case FAB_RPAREN: depth--; sb_append(p, ")", 1); break;
        case FAB_LBRACK: depth++; sb_append(p, "[", 1); break;
        case FAB_RBRACK: depth--; sb_append(p, "]", 1); break;
        case FAB_IDENT:
            if (it_name && t->len == 2 && !memcmp(t->ptr, "it", 2)) {
                sb_printf(p, "%s", it_name);
            } else if (t->len == 5 && !memcmp(t->ptr, "bitor", 5)) {
                sb_append(p, " | ", 3);
            } else if (t->len == 3 && !memcmp(t->ptr, "not", 3)) {
                sb_append(p, "!", 1);
            } else if (t->len == 3 && !memcmp(t->ptr, "and", 3)) {
                sb_append(p, " && ", 4);
            } else if (t->len == 2 && !memcmp(t->ptr, "or", 2)) {
                sb_append(p, " || ", 4);
            } else if ((t->len == 5 && !memcmp(t->ptr, "stack", 5)) && at(p, FAB_LPAREN)) {
                advance(p);
                expect(p, FAB_RPAREN, "')'");
                const char *st_lit = "(_fab_stack_int64_t){ {0}, 0 }";
                sb_append(p, st_lit, strlen(st_lit));
            } else if ((t->len == 2 && !memcmp(t->ptr, "ok", 2)) && at(p, FAB_LPAREN)) {
                advance(p);
                const char *ok_pre = "(_fab_res_int64_t_cstr){ .is_ok = true, .ok_val = (";
                sb_append(p, ok_pre, strlen(ok_pre));
                emit_expr(p, it_name);
                expect(p, FAB_RPAREN, "')'");
                sb_append(p, ") }", 3);
            } else if ((t->len == 3 && !memcmp(t->ptr, "err", 3)) && at(p, FAB_LPAREN)) {
                advance(p);
                const char *err_pre = "(_fab_res_int64_t_cstr){ .is_ok = false, .err_val = (";
                sb_append(p, err_pre, strlen(err_pre));
                emit_expr(p, it_name);
                expect(p, FAB_RPAREN, "')'");
                sb_append(p, ") }", 3);
            } else if (t->len == 8 && !memcmp(t->ptr, "comptime", 8)) {
                FabParser ct = *p;
                ct.buf = NULL; ct.len = 0; ct.cap = 0;
                emit_expr(&ct, it_name);
                p->pos = ct.pos;
                /* Fold simple integer constant expressions at compile time */
                if (ct.buf) {
                    const char *s = ct.buf;
                    char *endp = NULL;
                    long long v = strtoll(s, &endp, 0);
                    while (endp && *endp == ' ') endp++;
                    if (endp && (*endp == '+' || *endp == '-' || *endp == '*')) {
                        char op = *endp++;
                        long long rhs = strtoll(endp, &endp, 0);
                        while (endp && *endp == ' ') endp++;
                        if (endp && *endp == '\0') {
                            if (op == '+') v += rhs;
                            else if (op == '-') v -= rhs;
                            else if (op == '*') v *= rhs;
                            sb_printf(p, "%lld", v);
                            free(ct.buf);
                            continue;
                        }
                    }
                    sb_append(p, ct.buf, strlen(ct.buf));
                    free(ct.buf);
                }
            } else {
                FabStructDef *sd = NULL;
                for (int si = 0; si < p->struct_count; si++) {
                    if (strlen(p->structs[si].name) == t->len &&
                        memcmp(p->structs[si].name, t->ptr, t->len) == 0) {
                        sd = &p->structs[si];
                        break;
                    }
                }
                if (sd && at(p, FAB_LPAREN)) {
                    advance(p);
                    sb_printf(p, "(%s){ ", sd->name);
                    int arg_i = 0;
                    while (!at(p, FAB_RPAREN) && !at(p, FAB_EOF) && arg_i < sd->nfields) {
                        if (arg_i > 0) sb_append(p, ", ", 2);
                        emit_expr(p, it_name);
                        arg_i++;
                        if (at(p, FAB_COMMA)) advance(p);
                        else break;
                    }
                    expect(p, FAB_RPAREN, "')'");
                    for (; arg_i < sd->nfields; arg_i++) {
                        if (arg_i > 0) sb_append(p, ", ", 2);
                        sb_printf(p, "%s", sd->fdefs[arg_i][0] ? sd->fdefs[arg_i] : "0");
                    }
                    sb_append(p, " }", 2);
                } else {
                    FabFnDef *fd = NULL;
                    for (int fi = 0; fi < p->fn_count; fi++) {
                        if (strlen(p->fns[fi].name) == t->len &&
                            memcmp(p->fns[fi].name, t->ptr, t->len) == 0) {
                            fd = &p->fns[fi];
                            break;
                        }
                    }
                    if (fd && at(p, FAB_LPAREN)) {
                        advance(p);
                        sb_printf(p, "%s(", fd->name);
                        int arg_i = 0;
                        while (!at(p, FAB_RPAREN) && !at(p, FAB_EOF) && arg_i < fd->nparams) {
                            if (arg_i > 0) sb_append(p, ", ", 2);
                            emit_expr(p, it_name);
                            arg_i++;
                            if (at(p, FAB_COMMA)) advance(p);
                            else break;
                        }
                        expect(p, FAB_RPAREN, "')'");
                        for (; arg_i < fd->nparams; arg_i++) {
                            if (arg_i > 0) sb_append(p, ", ", 2);
                            sb_printf(p, "%s", fd->pdefs[arg_i][0] ? fd->pdefs[arg_i] : "0");
                        }
                        sb_append(p, ")", 1);
                    } else {
                        sb_append(p, t->ptr, t->len);
                    }
                }
            }
            break;
        case FAB_INT:   sb_printf(p, "%lld", (long long)t->ival); break;
        case FAB_FLOAT: sb_printf(p, "%g", t->fval); break;
        case FAB_STR:   sb_printf(p, "\"%.*s\"", (int)t->len, t->ptr); break;
        case FAB_COMMA: sb_append(p, ", ", 2); break;
        case FAB_PLUS:       sb_append(p, " + ", 3); break;
        case FAB_PLUSPLUS:   sb_append(p, "++", 2); break;
        case FAB_PLUSEQ:     sb_append(p, " += ", 4); break;
        case FAB_MINUS:      sb_append(p, " - ", 3); break;
        case FAB_MINUSMINUS: sb_append(p, "--", 2); break;
        case FAB_MINUSEQ:    sb_append(p, " -= ", 4); break;
        case FAB_STAR:       sb_append(p, " * ", 3); break;
        case FAB_STAREQ:     sb_append(p, " *= ", 4); break;
        case FAB_SLASH:      sb_append(p, " / ", 3); break;
        case FAB_SLASHEQ:    sb_append(p, " /= ", 4); break;
        case FAB_PERCENT: sb_append(p, " % ", 3); break;
        case FAB_EQEQ:  sb_append(p, " == ", 4); break;
        case FAB_NEQ:   sb_append(p, " != ", 4); break;
        case FAB_LT:    sb_append(p, " < ", 3); break;
        case FAB_LE:    sb_append(p, " <= ", 4); break;
        case FAB_GT:    sb_append(p, " > ", 3); break;
        case FAB_GE:    sb_append(p, " >= ", 4); break;
        case FAB_BANG:  sb_append(p, "!", 1); break;
        case FAB_DOT:   sb_append(p, ".", 1); break;
        case FAB_EQ:    sb_append(p, " = ", 3); break;
        default: break;
        }
    }
}

static void emit_pipeline_or_expr(FabParser *p, const char *ret_target) {
    /* Check for range `start..end | ...` */
    uint32_t save = p->pos;
    FabParser tmp = *p;
    tmp.buf = NULL; tmp.len = 0; tmp.cap = 0;
    emit_expr(&tmp, NULL);
    if (at(&tmp, FAB_DOTDOT)) {
        p->pos = tmp.pos + 1; /* skip '..' */
        char start_expr[256], end_expr[256];
        snprintf(start_expr, sizeof(start_expr), "%s", tmp.buf ? tmp.buf : "0");
        free(tmp.buf);

        FabParser tmp2 = *p;
        tmp2.buf = NULL; tmp2.len = 0; tmp2.cap = 0;
        emit_expr(&tmp2, NULL);
        p->pos = tmp2.pos;
        snprintf(end_expr, sizeof(end_expr), "%s", tmp2.buf ? tmp2.buf : "0");
        free(tmp2.buf);

        int id = p->tmp_id++;
        char acc[32], iv[32];
        snprintf(acc, sizeof(acc), "_fab_acc_%d", id);
        snprintf(iv, sizeof(iv), "_fab_i_%d", id);

        sb_printf(p, "int64_t %s = 0;\n", acc);
        sb_printf(p, "for (int64_t %s = (%s); %s < (%s); %s++) {\n", iv, start_expr, iv, end_expr, iv);
        int close_braces = 1;
        bool in_indent = false;
        while (at(p, FAB_NEWLINE) || at(p, FAB_INDENT)) {
            if (at(p, FAB_INDENT)) in_indent = true;
            advance(p);
        }
        while (at(p, FAB_PIPE)) {
            advance(p);
            if (at_ident(p, "keep")) {
                advance(p);
                if (at_ident(p, "where")) advance(p);
                sb_printf(p, "if (");
                emit_expr(p, iv);
                sb_printf(p, ") {\n");
                close_braces++;
            } else if (at_ident(p, "sum")) {
                advance(p);
                sb_printf(p, "%s += %s;\n", acc, iv);
            } else {
                cf_die((int)peek(p)->line, "fab: unknown pipeline stage");
            }
            while (at(p, FAB_NEWLINE)) advance(p);
        }
        if (in_indent && at(p, FAB_DEDENT)) advance(p);
        for (int b = 0; b < close_braces; b++) sb_append(p, "}\n", 2);
        if (ret_target) sb_printf(p, "%s %s;\n", ret_target, acc);
        return;
    }
    uint32_t pipe_scan = tmp.pos;
    while (pipe_scan < tmp.count &&
           (tmp.toks[pipe_scan].kind == FAB_NEWLINE || tmp.toks[pipe_scan].kind == FAB_INDENT)) {
        pipe_scan++;
    }
    if (pipe_scan < tmp.count && tmp.toks[pipe_scan].kind == FAB_PIPE && tmp.buf && tmp.buf[0]) {
        p->pos = pipe_scan;
        char list_expr[256];
        snprintf(list_expr, sizeof(list_expr), "%s", tmp.buf);
        free(tmp.buf);

        uint32_t st_pos = p->pos + 1;
        if (st_pos < p->count && p->toks[st_pos].kind == FAB_IDENT &&
            ((p->toks[st_pos].len == 4 && !memcmp(p->toks[st_pos].ptr, "push", 4)) ||
             (p->toks[st_pos].len == 4 && !memcmp(p->toks[st_pos].ptr, "swap", 4)) ||
             (p->toks[st_pos].len == 3 && !memcmp(p->toks[st_pos].ptr, "dup", 3)) ||
             (p->toks[st_pos].len == 4 && !memcmp(p->toks[st_pos].ptr, "drop", 4)))) {
            while (at(p, FAB_PIPE)) {
                advance(p);
                if (at_ident(p, "push")) {
                    advance(p);
                    expect(p, FAB_LPAREN, "'(' after push");
                    sb_printf(p, "_fab_spush(&(%s), ", list_expr);
                    emit_expr(p, NULL);
                    expect(p, FAB_RPAREN, "')'");
                    sb_append(p, ");\n", 3);
                } else if (at_ident(p, "swap") || at_ident(p, "dup") || at_ident(p, "drop")) {
                    FabTok *sop = advance(p);
                    if (at(p, FAB_LPAREN)) { advance(p); expect(p, FAB_RPAREN, "')'"); }
                    sb_printf(p, "_fab_s%.*s(&(%s));\n", (int)sop->len, sop->ptr, list_expr);
                } else {
                    cf_die((int)peek(p)->line, "fab: unknown stack stage");
                }
                while (at(p, FAB_NEWLINE)) advance(p);
            }
            return;
        }

        int id = p->tmp_id++;
        char acc[32], idx[32], iv[32];
        snprintf(acc, sizeof(acc), "_fab_acc_%d", id);
        snprintf(idx, sizeof(idx), "_fab_idx_%d", id);
        snprintf(iv, sizeof(iv), "_fab_it_%d", id);

        sb_printf(p, "int64_t %s = 0;\n", acc);
        sb_printf(p, "for (int64_t %s = 0; %s < (%s).len; %s++) {\n", idx, idx, list_expr, idx);
        sb_printf(p, "int64_t %s = (%s).data[%s];\n", iv, list_expr, idx);
        int close_braces = 1;
        bool in_indent = false;
        while (at(p, FAB_NEWLINE) || at(p, FAB_INDENT)) {
            if (at(p, FAB_INDENT)) in_indent = true;
            advance(p);
        }
        while (at(p, FAB_PIPE)) {
            advance(p);
            if (at_ident(p, "keep")) {
                advance(p);
                if (at_ident(p, "where")) advance(p);
                sb_printf(p, "if (");
                emit_expr(p, iv);
                sb_printf(p, ") {\n");
                close_braces++;
            } else if (at_ident(p, "map")) {
                advance(p);
                expect(p, FAB_LPAREN, "'(' after map");
                sb_printf(p, "%s = (", iv);
                emit_expr(p, iv);
                expect(p, FAB_RPAREN, "')'");
                sb_append(p, ");\n", 3);
            } else if (at_ident(p, "sum")) {
                advance(p);
                sb_printf(p, "%s += %s;\n", acc, iv);
            } else if (at_ident(p, "count")) {
                advance(p);
                sb_printf(p, "%s += 1;\n", acc);
            } else if (at_ident(p, "push")) {
                advance(p);
                expect(p, FAB_LPAREN, "'(' after push");
                sb_printf(p, "_fab_spush(&(%s), ", list_expr);
                emit_expr(p, iv);
                expect(p, FAB_RPAREN, "')'");
                sb_append(p, ");\n", 3);
            } else if (at_ident(p, "swap") || at_ident(p, "dup") || at_ident(p, "drop")) {
                FabTok *sop = advance(p);
                if (at(p, FAB_LPAREN)) { advance(p); expect(p, FAB_RPAREN, "')'"); }
                sb_printf(p, "_fab_s%.*s(&(%s));\n", (int)sop->len, sop->ptr, list_expr);
            } else {
                cf_die((int)peek(p)->line, "fab: unknown pipeline stage");
            }
            while (at(p, FAB_NEWLINE)) advance(p);
        }
        if (in_indent && at(p, FAB_DEDENT)) advance(p);
        for (int b = 0; b < close_braces; b++) sb_append(p, "}\n", 2);
        if (ret_target) sb_printf(p, "%s %s;\n", ret_target, acc);
        return;
    }
    free(tmp.buf);
    p->pos = save;
    if (ret_target) sb_printf(p, "%s ", ret_target);
    emit_expr(p, NULL);
    sb_append(p, ";\n", 2);
}

static void parse_block(FabParser *p) {
    expect(p, FAB_INDENT, "indented block");
    char defers[16][256];
    int ndefer = 0;
    while (!at(p, FAB_DEDENT) && !at(p, FAB_EOF)) {
        if (at(p, FAB_NEWLINE)) { advance(p); continue; }
        if (at_ident(p, "defer")) {
            advance(p);
            FabParser df = *p;
            df.buf = NULL; df.len = 0; df.cap = 0;
            emit_expr(&df, NULL);
            p->pos = df.pos;
            if (ndefer < 16 && df.buf) snprintf(defers[ndefer++], 256, "%s;\n", df.buf);
            free(df.buf);
            while (at(p, FAB_NEWLINE)) advance(p);
            continue;
        }
        if (at_ident(p, "return")) {
            advance(p);
            for (int di = ndefer - 1; di >= 0; di--) sb_append(p, defers[di], strlen(defers[di]));
            emit_pipeline_or_expr(p, "return");
        } else if (at_ident(p, "break")) {
            advance(p);
            sb_append(p, "break;\n", 7);
        } else if (at_ident(p, "skip") || at_ident(p, "continue")) {
            advance(p);
            sb_append(p, "continue;\n", 10);
        } else if (at_ident(p, "while")) {
            advance(p);
            sb_append(p, "while (", 7);
            emit_expr(p, NULL);
            sb_append(p, ") {\n", 4);
            if (at(p, FAB_COLON)) advance(p);
            if (at(p, FAB_NEWLINE)) advance(p);
            parse_block(p);
            sb_append(p, "}\n", 2);
        } else if (at_ident(p, "for")) {
            advance(p);
            FabTok *var = peek(p);
            expect(p, FAB_IDENT, "loop variable");
            if (!at_ident(p, "in")) cf_die((int)peek(p)->line, "fab: expected 'in'");
            advance(p);
            FabParser tmp = *p;
            tmp.buf = NULL; tmp.len = 0; tmp.cap = 0;
            emit_expr(&tmp, NULL);
            bool inclusive = at(&tmp, FAB_DOTDOTEQ);
            if (!at(&tmp, FAB_DOTDOT) && !inclusive) cf_die((int)peek(p)->line, "fab: expected '..' or '..='");
            p->pos = tmp.pos + 1;
            char start_e[256];
            snprintf(start_e, sizeof(start_e), "%s", tmp.buf ? tmp.buf : "0");
            free(tmp.buf);
            FabParser tmp2 = *p;
            tmp2.buf = NULL; tmp2.len = 0; tmp2.cap = 0;
            emit_expr(&tmp2, NULL);
            p->pos = tmp2.pos;
            char end_e[256];
            snprintf(end_e, sizeof(end_e), "%s", tmp2.buf ? tmp2.buf : "0");
            free(tmp2.buf);
            sb_printf(p, "for (int64_t %.*s = (%s); %.*s %s (%s); %.*s++) {\n",
                      (int)var->len, var->ptr, start_e,
                      (int)var->len, var->ptr, inclusive ? "<=" : "<", end_e,
                      (int)var->len, var->ptr);
            if (at(p, FAB_COLON)) advance(p);
            if (at(p, FAB_NEWLINE)) advance(p);
            parse_block(p);
            sb_append(p, "}\n", 2);
        } else if (at_ident(p, "when")) {
            advance(p);
            FabTok *subj = peek(p);
            expect(p, FAB_IDENT, "when subject");
            while (at(p, FAB_NEWLINE)) advance(p);
            expect(p, FAB_INDENT, "indented when arms");
            int arm_idx = 0;
            bool has_wild = false, has_ok = false, has_err = false, has_some = false, has_none = false;
            while (!at(p, FAB_DEDENT) && !at(p, FAB_EOF)) {
                if (at(p, FAB_NEWLINE)) { advance(p); continue; }
                FabTok *pat = peek(p);
                expect(p, FAB_IDENT, "pattern");
                char pbuf[64];
                snprintf(pbuf, sizeof(pbuf), "%.*s", (int)pat->len, pat->ptr);
                FabEnumVar *ev = NULL;
                for (int ei = 0; ei < p->enum_var_count; ei++) {
                    if (strcmp(p->enum_vars[ei].name, pbuf) == 0) {
                        ev = &p->enum_vars[ei];
                        break;
                    }
                }
                FabTok *binds[8];
                int nbinds = 0;
                if (at(p, FAB_LPAREN)) {
                    advance(p);
                    while (!at(p, FAB_RPAREN) && !at(p, FAB_EOF) && nbinds < 8) {
                        binds[nbinds++] = peek(p);
                        expect(p, FAB_IDENT, "binding");
                        if (at(p, FAB_COMMA)) advance(p);
                        else break;
                    }
                    expect(p, FAB_RPAREN, "')'");
                }
                char guard_buf[256] = "";
                if (at_ident(p, "if")) {
                    advance(p);
                    FabParser g = *p;
                    g.buf = NULL; g.len = 0; g.cap = 0;
                    emit_expr(&g, NULL);
                    p->pos = g.pos;
                    if (g.buf) snprintf(guard_buf, sizeof(guard_buf), "%s", g.buf);
                    free(g.buf);
                }
                expect(p, FAB_ARROW, "'->'");
                if (strcmp(pbuf, "_") == 0) {
                    sb_printf(p, "%s{\n", arm_idx > 0 ? "else " : "");
                } else if (strcmp(pbuf, "ok") == 0) {
                    sb_printf(p, "%sif (%.*s.is_ok) {\n", arm_idx > 0 ? "else " : "", (int)subj->len, subj->ptr);
                    if (nbinds > 0 && !(binds[0]->len == 1 && binds[0]->ptr[0] == '_')) {
                        sb_printf(p, "int64_t %.*s = %.*s.ok_val;\n",
                                  (int)binds[0]->len, binds[0]->ptr, (int)subj->len, subj->ptr);
                    }
                } else if (strcmp(pbuf, "err") == 0) {
                    sb_printf(p, "%sif (!%.*s.is_ok) {\n", arm_idx > 0 ? "else " : "", (int)subj->len, subj->ptr);
                    if (nbinds > 0 && !(binds[0]->len == 1 && binds[0]->ptr[0] == '_')) {
                        sb_printf(p, "const char * %.*s = %.*s.err_val;\n",
                                  (int)binds[0]->len, binds[0]->ptr, (int)subj->len, subj->ptr);
                    }
                } else if (strcmp(pbuf, "some") == 0) {
                    sb_printf(p, "%sif (%.*s.has_val) {\n", arm_idx > 0 ? "else " : "", (int)subj->len, subj->ptr);
                    if (nbinds > 0 && !(binds[0]->len == 1 && binds[0]->ptr[0] == '_')) {
                        sb_printf(p, "int64_t %.*s = %.*s.val;\n",
                                  (int)binds[0]->len, binds[0]->ptr, (int)subj->len, subj->ptr);
                    }
                } else if (strcmp(pbuf, "none") == 0) {
                    sb_printf(p, "%sif (!%.*s.has_val) {\n", arm_idx > 0 ? "else " : "", (int)subj->len, subj->ptr);
                } else if (ev) {
                    sb_printf(p, "%sif (%.*s.tag == %s_TAG_%s) {\n",
                              arm_idx > 0 ? "else " : "",
                              (int)subj->len, subj->ptr, ev->enum_name, ev->name);
                    for (int bi = 0; bi < nbinds && bi < ev->nfields; bi++) {
                        if (binds[bi]->len == 1 && binds[bi]->ptr[0] == '_') continue;
                        sb_printf(p, "%s %.*s = %.*s.u.%s.%s;\n",
                                  ev->ftypes[bi], (int)binds[bi]->len, binds[bi]->ptr,
                                  (int)subj->len, subj->ptr, ev->name, ev->fnames[bi]);
                    }
            } else {
                    cf_die((int)pat->line, "fab: unknown enum variant '%s'", pbuf);
                }
                arm_idx++;
                if (has_wild) {
                    fprintf(stderr, "fab: line %u: warning: unreachable 'when' arm after '_'\n", pat->line);
                }
                if (!guard_buf[0]) {
                    if (strcmp(pbuf, "_") == 0) has_wild = true;
                    else if (strcmp(pbuf, "ok") == 0) has_ok = true;
                    else if (strcmp(pbuf, "err") == 0) has_err = true;
                    else if (strcmp(pbuf, "some") == 0) has_some = true;
                    else if (strcmp(pbuf, "none") == 0) has_none = true;
                }
                if (guard_buf[0]) sb_printf(p, "if (%s) {\n", guard_buf);
                if (at(p, FAB_NEWLINE)) {
                    while (at(p, FAB_NEWLINE)) advance(p);
                    parse_block(p);
                } else if (at_ident(p, "return")) {
                    advance(p);
                    emit_pipeline_or_expr(p, "return");
            } else {
                    emit_pipeline_or_expr(p, NULL);
                }
                if (guard_buf[0]) sb_append(p, "}\n", 2);
                sb_append(p, "}\n", 2);
                while (at(p, FAB_NEWLINE)) advance(p);
            }
            if (at(p, FAB_DEDENT)) advance(p);
            if (!has_wild) {
                if (has_ok && !has_err)
                    cf_die((int)subj->line, "fab: non-exhaustive when: missing unguarded 'err' arm");
                if (has_err && !has_ok)
                    cf_die((int)subj->line, "fab: non-exhaustive when: missing unguarded 'ok' arm");
                if (has_some && !has_none)
                    cf_die((int)subj->line, "fab: non-exhaustive when: missing unguarded 'none' arm");
                if (has_none && !has_some)
                    cf_die((int)subj->line, "fab: non-exhaustive when: missing unguarded 'some' arm");
            }
        } else if (at_ident(p, "cases")) {
            advance(p);
            while (at(p, FAB_NEWLINE)) advance(p);
            expect(p, FAB_INDENT, "indented cases table");
            FabTok *cols[16];
            int ncols = 0;
            while (!at(p, FAB_NEWLINE) && !at(p, FAB_EOF) && ncols < 16) {
                cols[ncols++] = peek(p);
                expect(p, FAB_IDENT, "column header");
                if (at(p, FAB_PIPE)) advance(p);
                else break;
            }
            while (at(p, FAB_NEWLINE)) advance(p);
            char rows[32][16][128];
            int nrows = 0;
            while (!at(p, FAB_DEDENT) && !at(p, FAB_EOF) && nrows < 32) {
                if (at(p, FAB_NEWLINE)) { advance(p); continue; }
                for (int c = 0; c < ncols; c++) {
                    FabParser cell = *p;
                    cell.buf = NULL; cell.len = 0; cell.cap = 0;
                    emit_expr(&cell, NULL);
                    p->pos = cell.pos;
                    snprintf(rows[nrows][c], 128, "%s", cell.buf ? cell.buf : "0");
                    free(cell.buf);
                    if (c + 1 < ncols) expect(p, FAB_PIPE, "'|'");
                }
                nrows++;
                while (at(p, FAB_NEWLINE)) advance(p);
            }
            if (at(p, FAB_DEDENT)) advance(p);
            advance(p);
            while (at(p, FAB_NEWLINE)) advance(p);
            uint32_t do_start = p->pos;
            uint32_t do_end = do_start;
            for (int r = 0; r < nrows; r++) {
                sb_append(p, "{\n", 2);
                for (int c = 0; c < ncols; c++) {
                    sb_printf(p, "int64_t %.*s = (%s);\n",
                              (int)cols[c]->len, cols[c]->ptr, rows[r][c]);
                }
                p->pos = do_start;
                parse_block(p);
                do_end = p->pos;
                sb_append(p, "}\n", 2);
            }
            if (nrows == 0) {
                parse_block(p);
                do_end = p->pos;
            }
            p->pos = do_end;
        } else if (at_ident(p, "assert")) {
            advance(p);
            uint32_t aline = peek(p)->line;
            sb_append(p, "if (!(", 6);
            emit_expr(p, NULL);
            sb_printf(p, ")) { printf(\"FAIL: line %u\\n\"); return 1; }\n", aline);
        } else if (p->pos + 1 < p->count && p->toks[p->pos + 1].kind == FAB_DOT &&
                   p->pos + 2 < p->count && p->toks[p->pos + 2].kind == FAB_IDENT &&
                   ((p->toks[p->pos + 2].len == 4 && !memcmp(p->toks[p->pos + 2].ptr, "push", 4)) ||
                    (p->toks[p->pos + 2].len == 3 && !memcmp(p->toks[p->pos + 2].ptr, "dup", 3)) ||
                    (p->toks[p->pos + 2].len == 4 && !memcmp(p->toks[p->pos + 2].ptr, "swap", 4)) ||
                    (p->toks[p->pos + 2].len == 4 && !memcmp(p->toks[p->pos + 2].ptr, "drop", 4)))) {
            FabTok *sv = advance(p);
            advance(p); /* . */
            FabTok *op = advance(p);
            expect(p, FAB_LPAREN, "'('");
            if (op->len == 4 && !memcmp(op->ptr, "push", 4)) {
                sb_printf(p, "_fab_spush(&%.*s, ", (int)sv->len, sv->ptr);
                emit_expr(p, NULL);
                sb_append(p, ");\n", 3);
            } else {
                sb_printf(p, "_fab_s%.*s(&%.*s);\n", (int)op->len, op->ptr, (int)sv->len, sv->ptr);
            }
            expect(p, FAB_RPAREN, "')'");
        } else if (at_ident(p, "if")) {
            advance(p);
            sb_append(p, "if (", 4);
            emit_expr(p, NULL);
            sb_append(p, ") {\n", 4);
            expect(p, FAB_COLON, "':' after if");
            if (at(p, FAB_NEWLINE)) advance(p);
            parse_block(p);
            sb_append(p, "}\n", 2);
        } else if (at(p, FAB_LBRACK)) {
            advance(p);
            FabTok *vars[16];
            int nvars = 0;
            while (!at(p, FAB_RBRACK) && !at(p, FAB_EOF) && nvars < 16) {
                vars[nvars++] = peek(p);
                expect(p, FAB_IDENT, "destructuring variable");
                if (at(p, FAB_COMMA)) advance(p);
                else break;
            }
            expect(p, FAB_RBRACK, "']'");
            if (at(p, FAB_COLONEQ) || at(p, FAB_EQ)) advance(p);
            int id = p->tmp_id++;
            if (at(p, FAB_LBRACK)) {
                advance(p);
                sb_printf(p, "int64_t _fab_d_%d[] = {", id);
                int idx = 0;
                while (!at(p, FAB_RBRACK) && !at(p, FAB_EOF)) {
                    if (idx > 0) sb_append(p, ", ", 2);
                    emit_expr(p, NULL);
                    idx++;
                    if (at(p, FAB_COMMA)) advance(p);
                    else break;
                }
                expect(p, FAB_RBRACK, "']'");
                sb_append(p, "};\n", 3);
                for (int vi = 0; vi < nvars; vi++) {
                    if (vars[vi]->len == 1 && vars[vi]->ptr[0] == '_') continue;
                    sb_printf(p, "int64_t %.*s = _fab_d_%d[%d];\n",
                              (int)vars[vi]->len, vars[vi]->ptr, id, vi);
                }
            } else {
                sb_printf(p, "_fab_list_int64_t _fab_d_%d = ", id);
                emit_expr(p, NULL);
                sb_append(p, ";\n", 2);
                for (int vi = 0; vi < nvars; vi++) {
                    if (vars[vi]->len == 1 && vars[vi]->ptr[0] == '_') continue;
                    sb_printf(p, "int64_t %.*s = _fab_d_%d.data[%d];\n",
                              (int)vars[vi]->len, vars[vi]->ptr, id, vi);
                }
            }
        } else if (p->pos + 1 < p->count && p->toks[p->pos + 1].kind == FAB_COLON &&
                   peek(p)->kind == FAB_IDENT) {
            FabTok *name = advance(p);
            advance(p); /* : */
            char vtype[128];
            map_type(p, vtype, sizeof(vtype));
            expect(p, FAB_EQ, "'='");
            sb_printf(p, "%s %.*s = ", vtype, (int)name->len, name->ptr);
            if (strncmp(vtype, "_fab_list_", 10) == 0 && at(p, FAB_LBRACK)) {
                advance(p);
                int id = p->tmp_id++;
                const char *elem_t = "int64_t";
                if (strcmp(vtype, "_fab_list_double") == 0) elem_t = "double";
                else if (strcmp(vtype, "_fab_list_cstr") == 0) elem_t = "const char *";
                else if (strcmp(vtype, "_fab_list_int64_t") != 0) elem_t = vtype + 10;
                sb_printf(p, "{ 0 };\n%s _fab_arr_%d[] = {", elem_t, id);
                int cnt = 0;
                while (!at(p, FAB_RBRACK) && !at(p, FAB_EOF)) {
                    if (cnt > 0) sb_append(p, ", ", 2);
                    emit_expr(p, NULL);
                    cnt++;
                    if (at(p, FAB_COMMA)) advance(p);
                    else break;
                }
                expect(p, FAB_RBRACK, "']'");
                sb_printf(p, "};\n%.*s.data = _fab_arr_%d;\n%.*s.len = %d;\n",
                          (int)name->len, name->ptr, id, (int)name->len, name->ptr, cnt);
                while (at(p, FAB_NEWLINE)) advance(p);
            } else if (peek(p)->kind == FAB_IDENT && p->pos + 1 < p->count &&
                p->toks[p->pos + 1].kind == FAB_IDENT &&
                p->toks[p->pos + 1].len == 4 && !memcmp(p->toks[p->pos + 1].ptr, "with", 4)) {
                FabTok *base = advance(p);
                advance(p); /* with */
                expect(p, FAB_LPAREN, "'(' after with");
                sb_printf(p, "%.*s;\n", (int)base->len, base->ptr);
                while (!at(p, FAB_RPAREN) && !at(p, FAB_EOF)) {
                    FabTok *fld = peek(p);
                    expect(p, FAB_IDENT, "field name");
                    expect(p, FAB_COLON, "':'");
                    sb_printf(p, "%.*s.%.*s = ", (int)name->len, name->ptr, (int)fld->len, fld->ptr);
                    emit_expr(p, NULL);
                    sb_append(p, ";\n", 2);
                    if (at(p, FAB_COMMA)) advance(p);
                    else break;
                }
                expect(p, FAB_RPAREN, "')'");
                while (at(p, FAB_NEWLINE)) advance(p);
            } else {
                emit_pipeline_or_expr(p, NULL);
            }
        } else if (p->pos + 1 < p->count && p->toks[p->pos + 1].kind == FAB_COLONEQ) {
            FabTok *name = advance(p);
            advance(p); /* := */
            sb_printf(p, "int64_t %.*s = ", (int)name->len, name->ptr);
            emit_expr(p, NULL);
            sb_append(p, ";\n", 2);
        } else {
            emit_pipeline_or_expr(p, NULL);
        }
        while (at(p, FAB_NEWLINE)) advance(p);
    }
    if (at(p, FAB_DEDENT)) advance(p);
    for (int di = ndefer - 1; di >= 0; di--) sb_append(p, defers[di], strlen(defers[di]));
}

static void parse_top(FabParser *p) {
    while (!at(p, FAB_EOF)) {
        if (at(p, FAB_NEWLINE)) { advance(p); continue; }
        if (at_ident(p, "use")) {
            advance(p);
            char mod_path[128];
            size_t mlen = 0;
            FabTok *seg = peek(p);
            expect(p, FAB_IDENT, "module name");
            mlen += (size_t)snprintf(mod_path + mlen, sizeof(mod_path) - mlen, "%.*s", (int)seg->len, seg->ptr);
            while (at(p, FAB_DOT)) {
                advance(p);
                seg = peek(p);
                expect(p, FAB_IDENT, "module segment");
                mlen += (size_t)snprintf(mod_path + mlen, sizeof(mod_path) - mlen, "/%.*s", (int)seg->len, seg->ptr);
            }
            snprintf(mod_path + mlen, sizeof(mod_path) - mlen, ".fab");
            if (at(p, FAB_LPAREN)) {
                advance(p);
                while (!at(p, FAB_RPAREN) && !at(p, FAB_EOF)) {
                    FabTok *item = peek(p);
                    expect(p, FAB_IDENT, "import item");
                    if (at_ident(p, "as")) {
                        advance(p);
                        FabTok *alias = peek(p);
                        expect(p, FAB_IDENT, "import alias");
                        sb_printf(p, "#define %.*s %.*s\n",
                                  (int)alias->len, alias->ptr,
                                  (int)item->len, item->ptr);
                    }
                    if (at(p, FAB_COMMA)) advance(p);
                    else break;
                }
                expect(p, FAB_RPAREN, "')'");
            }
            bool already = false;
            for (int mi = 0; mi < p->loaded_mod_count; mi++) {
                if (strcmp(p->loaded_mods[mi], mod_path) == 0) { already = true; break; }
            }
            if (!already && p->loaded_mod_count < 32) {
                snprintf(p->loaded_mods[p->loaded_mod_count++], 128, "%s", mod_path);
                FILE *mf = fopen(mod_path, "rb");
                if (!mf) cf_die((int)seg->line, "fab: cannot open module '%s'", mod_path);
                fseek(mf, 0, SEEK_END);
                long msz = ftell(mf);
                fseek(mf, 0, SEEK_SET);
                char *msrc = (char *)malloc((size_t)msz + 1);
                if (!msrc) cf_die((int)seg->line, "fab: out of memory");
                size_t nread = fread(msrc, 1, (size_t)msz, mf);
                msrc[nread] = '\0';
                fclose(mf);
                FabTok *saved_toks = p->toks;
                uint32_t saved_cnt = p->count;
                uint32_t saved_pos = p->pos;
                fab_lex(msrc, &p->toks, &p->count);
                p->pos = 0;
                parse_top(p);
                free(p->toks);
                free(msrc);
                p->toks = saved_toks;
                p->count = saved_cnt;
                p->pos = saved_pos;
            }
            while (at(p, FAB_NEWLINE)) advance(p);
            continue;
        }
        if (at_ident(p, "test")) {
            advance(p);
            FabTok *tname = peek(p);
            expect(p, FAB_STR, "test name string");
            while (at(p, FAB_NEWLINE)) advance(p);
            int tid = p->tmp_id++;
            sb_printf(p, "static int _fab_test_%d(void) {\n", tid);
            parse_block(p);
            sb_printf(p, "printf(\"[PASS] %.*s\\n\");\nreturn 0;\n}\n\n", (int)tname->len, tname->ptr);
            continue;
        }
        if (at_ident(p, "pub")) advance(p);
        if (at_ident(p, "enum")) {
            advance(p);
            FabTok *ename = peek(p);
            expect(p, FAB_IDENT, "enum name");
            while (at(p, FAB_NEWLINE)) advance(p);
            expect(p, FAB_INDENT, "indented enum variants");
            char enum_name[64];
            snprintf(enum_name, sizeof(enum_name), "%.*s", (int)ename->len, ename->ptr);

            typedef struct {
                char name[64];
                int nfields;
                char fnames[8][64];
                char ftypes[8][64];
            } EnumVar;
            EnumVar vars[32];
            int nvars = 0;

            while (!at(p, FAB_DEDENT) && !at(p, FAB_EOF) && nvars < 32) {
                if (at(p, FAB_NEWLINE)) { advance(p); continue; }
                FabTok *vname = peek(p);
                expect(p, FAB_IDENT, "variant name");
                EnumVar *v = &vars[nvars++];
                memset(v, 0, sizeof(*v));
                snprintf(v->name, sizeof(v->name), "%.*s", (int)vname->len, vname->ptr);
                if (at(p, FAB_LPAREN)) {
                    advance(p);
                    while (!at(p, FAB_RPAREN) && !at(p, FAB_EOF) && v->nfields < 8) {
                        FabTok *fn = peek(p);
                        expect(p, FAB_IDENT, "variant field name");
                        if (at(p, FAB_COLON)) {
                            advance(p);
                            map_type(p, v->ftypes[v->nfields], sizeof(v->ftypes[0]));
                            snprintf(v->fnames[v->nfields], sizeof(v->fnames[0]), "%.*s", (int)fn->len, fn->ptr);
            } else {
                            snprintf(v->ftypes[v->nfields], sizeof(v->ftypes[0]), "int64_t");
                            snprintf(v->fnames[v->nfields], sizeof(v->fnames[0]), "f%d", v->nfields);
                        }
                        v->nfields++;
                        if (at(p, FAB_COMMA)) advance(p);
                        else break;
                    }
                    expect(p, FAB_RPAREN, "')'");
                }
                while (at(p, FAB_NEWLINE)) advance(p);
            }
            if (at(p, FAB_DEDENT)) advance(p);
            for (int i = 0; i < nvars; i++) {
                if (p->enum_var_count < 64) {
                    FabEnumVar *dst = &p->enum_vars[p->enum_var_count++];
                    memset(dst, 0, sizeof(*dst));
                    snprintf(dst->name, sizeof(dst->name), "%s", vars[i].name);
                    snprintf(dst->enum_name, sizeof(dst->enum_name), "%s", enum_name);
                    dst->nfields = vars[i].nfields;
                    for (int j = 0; j < vars[i].nfields; j++) {
                        snprintf(dst->fnames[j], 64, "%s", vars[i].fnames[j]);
                        snprintf(dst->ftypes[j], 64, "%s", vars[i].ftypes[j]);
                    }
                }
            }
            sb_printf(p, "typedef enum {\n");
            for (int i = 0; i < nvars; i++) {
                sb_printf(p, "    %s_TAG_%s,\n", enum_name, vars[i].name);
            }
            sb_printf(p, "} %s_Tag;\n", enum_name);
            sb_printf(p, "typedef struct {\n    %s_Tag tag;\n    union {\n", enum_name);
            bool has_payload = false;
            for (int i = 0; i < nvars; i++) {
                if (vars[i].nfields > 0) {
                    has_payload = true;
                    sb_printf(p, "        struct { ");
                    for (int j = 0; j < vars[i].nfields; j++) {
                        sb_printf(p, "%s %s; ", vars[i].ftypes[j], vars[i].fnames[j]);
                    }
                    sb_printf(p, "} %s;\n", vars[i].name);
                }
            }
            if (!has_payload) sb_printf(p, "        int _unused;\n");
            sb_printf(p, "    } u;\n} %s;\n", enum_name);

            for (int i = 0; i < nvars; i++) {
                if (vars[i].nfields == 0) {
                    sb_printf(p, "#define %s ((%s){ .tag = %s_TAG_%s })\n",
                              vars[i].name, enum_name, enum_name, vars[i].name);
            } else {
                    sb_printf(p, "static inline %s %s(", enum_name, vars[i].name);
                    for (int j = 0; j < vars[i].nfields; j++) {
                        if (j > 0) sb_append(p, ", ", 2);
                        sb_printf(p, "%s _a%d", vars[i].ftypes[j], j);
                    }
                    sb_printf(p, ") { %s _r; _r.tag = %s_TAG_%s; ", enum_name, enum_name, vars[i].name);
                    for (int j = 0; j < vars[i].nfields; j++) {
                        sb_printf(p, "_r.u.%s.%s = _a%d; ", vars[i].name, vars[i].fnames[j], j);
                    }
                    sb_printf(p, "return _r; }\n");
                }
            }
            sb_append(p, "\n", 1);
            continue;
        }
        if (at_ident(p, "struct")) {
            advance(p);
            FabTok *sname = peek(p);
            expect(p, FAB_IDENT, "struct name");
            while (at(p, FAB_NEWLINE)) advance(p);
            expect(p, FAB_INDENT, "indented struct fields");
            sb_printf(p, "typedef struct {\n");
            FabStructDef *sd = (p->struct_count < 32) ? &p->structs[p->struct_count++] : NULL;
            if (sd) {
                memset(sd, 0, sizeof(*sd));
                snprintf(sd->name, sizeof(sd->name), "%.*s", (int)sname->len, sname->ptr);
            }
            while (!at(p, FAB_DEDENT) && !at(p, FAB_EOF)) {
                if (at(p, FAB_NEWLINE)) { advance(p); continue; }
                if (at_ident(p, "use")) {
            advance(p);
            char mod_path[128];
            size_t mlen = 0;
            FabTok *seg = peek(p);
            expect(p, FAB_IDENT, "module name");
            mlen += (size_t)snprintf(mod_path + mlen, sizeof(mod_path) - mlen, "%.*s", (int)seg->len, seg->ptr);
            while (at(p, FAB_DOT)) {
                advance(p);
                seg = peek(p);
                expect(p, FAB_IDENT, "module segment");
                mlen += (size_t)snprintf(mod_path + mlen, sizeof(mod_path) - mlen, "/%.*s", (int)seg->len, seg->ptr);
            }
            snprintf(mod_path + mlen, sizeof(mod_path) - mlen, ".fab");
            if (at(p, FAB_LPAREN)) {
                advance(p);
                while (!at(p, FAB_RPAREN) && !at(p, FAB_EOF)) {
                    FabTok *item = peek(p);
                    expect(p, FAB_IDENT, "import item");
                    if (at_ident(p, "as")) {
                        advance(p);
                        FabTok *alias = peek(p);
                        expect(p, FAB_IDENT, "import alias");
                        sb_printf(p, "#define %.*s %.*s\n",
                                  (int)alias->len, alias->ptr,
                                  (int)item->len, item->ptr);
                    }
                    if (at(p, FAB_COMMA)) advance(p);
                    else break;
                }
                expect(p, FAB_RPAREN, "')'");
            }
            bool already = false;
            for (int mi = 0; mi < p->loaded_mod_count; mi++) {
                if (strcmp(p->loaded_mods[mi], mod_path) == 0) { already = true; break; }
            }
            if (!already && p->loaded_mod_count < 32) {
                snprintf(p->loaded_mods[p->loaded_mod_count++], 128, "%s", mod_path);
                FILE *mf = fopen(mod_path, "rb");
                if (!mf) cf_die((int)seg->line, "fab: cannot open module '%s'", mod_path);
                fseek(mf, 0, SEEK_END);
                long msz = ftell(mf);
                fseek(mf, 0, SEEK_SET);
                char *msrc = (char *)malloc((size_t)msz + 1);
                if (!msrc) cf_die((int)seg->line, "fab: out of memory");
                size_t nread = fread(msrc, 1, (size_t)msz, mf);
                msrc[nread] = '\0';
                fclose(mf);
                FabTok *saved_toks = p->toks;
                uint32_t saved_cnt = p->count;
                uint32_t saved_pos = p->pos;
                fab_lex(msrc, &p->toks, &p->count);
                p->pos = 0;
                parse_top(p);
                free(p->toks);
                free(msrc);
                p->toks = saved_toks;
                p->count = saved_cnt;
                p->pos = saved_pos;
            }
            while (at(p, FAB_NEWLINE)) advance(p);
            continue;
        }
        if (at_ident(p, "test")) {
            advance(p);
            FabTok *tname = peek(p);
            expect(p, FAB_STR, "test name string");
            while (at(p, FAB_NEWLINE)) advance(p);
            int tid = p->tmp_id++;
            sb_printf(p, "static int _fab_test_%d(void) {\n", tid);
            parse_block(p);
            sb_printf(p, "printf(\"[PASS] %.*s\\n\");\nreturn 0;\n}\n\n", (int)tname->len, tname->ptr);
            continue;
        }
        if (at_ident(p, "pub")) advance(p);
                FabTok *fld = peek(p);
                expect(p, FAB_IDENT, "field name");
                expect(p, FAB_COLON, "':'");
                char ftype[128];
                map_type(p, ftype, sizeof(ftype));
                sb_printf(p, "    %s %.*s;\n", ftype, (int)fld->len, fld->ptr);
                int fi = (sd && sd->nfields < 16) ? sd->nfields++ : -1;
                if (fi >= 0) {
                    snprintf(sd->fnames[fi], 64, "%.*s", (int)fld->len, fld->ptr);
                    snprintf(sd->ftypes[fi], 64, "%s", ftype);
                }
                if (at(p, FAB_EQ)) {
                    advance(p);
                    FabParser skip = *p;
                    skip.buf = NULL; skip.len = 0; skip.cap = 0;
                    emit_expr(&skip, NULL);
                    p->pos = skip.pos;
                    free(skip.buf);
                }
                while (at(p, FAB_NEWLINE)) advance(p);
            }
            if (at(p, FAB_DEDENT)) advance(p);
            sb_printf(p, "} %.*s;\n", (int)sname->len, sname->ptr);
            sb_printf(p, "typedef struct { bool has_val; %.*s val; } _fab_opt_%.*s;\n",
                      (int)sname->len, sname->ptr, (int)sname->len, sname->ptr);
            sb_printf(p, "typedef struct { %.*s *data; int64_t len; } _fab_list_%.*s;\n\n",
                      (int)sname->len, sname->ptr, (int)sname->len, sname->ptr);
            continue;
        }
        bool is_extern = false;
        if (at_ident(p, "extern")) {
            is_extern = true;
            advance(p);
        }
        FabTok *fname = peek(p);
        if (fname->kind != FAB_IDENT) cf_die((int)fname->line, "fab: expected function name");
        advance(p);
        expect(p, FAB_LPAREN, "'('");

        char params[512];
        size_t plen = 0;
        params[0] = '\0';
        FabFnDef *fd = (!is_extern && p->fn_count < 64) ? &p->fns[p->fn_count++] : NULL;
        if (fd) {
            memset(fd, 0, sizeof(*fd));
            snprintf(fd->name, sizeof(fd->name), "%.*s", (int)fname->len, fname->ptr);
        }
        if (at(p, FAB_RPAREN)) {
            snprintf(params, sizeof(params), "void");
        } else {
            while (!at(p, FAB_RPAREN) && !at(p, FAB_EOF)) {
                if (plen > 0) plen += (size_t)snprintf(params + plen, sizeof(params) - plen, ", ");
                if (at(p, FAB_ELLIPSIS)) {
                    advance(p);
                    plen += (size_t)snprintf(params + plen, sizeof(params) - plen, "...");
                    break;
                }
                FabTok *pname = peek(p);
                expect(p, FAB_IDENT, "parameter name");
                char ptype[128] = "int64_t";
                if (at(p, FAB_COLON)) {
                    advance(p);
                    map_type(p, ptype, sizeof(ptype));
                }
                int pi = (fd && fd->nparams < 16) ? fd->nparams++ : -1;
                if (at(p, FAB_EQ)) {
                    advance(p);
                    FabParser def = *p;
                    def.buf = NULL; def.len = 0; def.cap = 0;
                    emit_expr(&def, NULL);
                    p->pos = def.pos;
                    if (pi >= 0 && def.buf) snprintf(fd->pdefs[pi], 128, "%s", def.buf);
                    free(def.buf);
                }
                plen += (size_t)snprintf(params + plen, sizeof(params) - plen, "%s %.*s",
                                         ptype, (int)pname->len, pname->ptr);
                if (at(p, FAB_COMMA)) advance(p);
            }
        }
        expect(p, FAB_RPAREN, "')'");

        char rtype[128] = "";
        if (at(p, FAB_ARROW)) {
            advance(p);
            map_type(p, rtype, sizeof(rtype));
        } else if (fname->len == 4 && !memcmp(fname->ptr, "main", 4)) {
            snprintf(rtype, sizeof(rtype), "int");
        } else if (at(p, FAB_EQ)) {
            snprintf(rtype, sizeof(rtype), "int64_t");
        } else {
            snprintf(rtype, sizeof(rtype), "void");
        }

        if (is_extern) {
            sb_printf(p, "extern %s %.*s(%s);\n", rtype, (int)fname->len, fname->ptr, params);
            while (at(p, FAB_NEWLINE)) advance(p);
            continue;
        }

        sb_printf(p, "%s %.*s(%s) {\n", rtype, (int)fname->len, fname->ptr, params);
        if (at(p, FAB_EQ)) {
            advance(p);
            bool fn_indent = false;
            while (at(p, FAB_NEWLINE) || at(p, FAB_INDENT)) {
                if (at(p, FAB_INDENT)) fn_indent = true;
                advance(p);
            }
            emit_pipeline_or_expr(p, strcmp(rtype, "void") == 0 ? NULL : "return");
            if (fn_indent && at(p, FAB_DEDENT)) advance(p);
        } else {
            expect(p, FAB_COLON, "':' or '='");
            while (at(p, FAB_NEWLINE)) advance(p);
            parse_block(p);
        }
        sb_append(p, "}\n\n", 2);
    }
}

void fab_compile_pipeline(const char *src) {
    FabParser p = {0};
    fab_lex(src, &p.toks, &p.count);
    const char *prelude =
        "typedef signed char int8_t; typedef short int16_t; typedef int int32_t; typedef long long int64_t;\n"
        "typedef unsigned char uint8_t; typedef unsigned short uint16_t; typedef unsigned int uint32_t; typedef unsigned long long uint64_t;\n"
        "typedef _Bool bool;\n"
        "typedef struct { bool has_val; int64_t val; } _fab_opt_int64_t;\n"
        "typedef struct { bool has_val; double val; } _fab_opt_double;\n"
        "typedef struct { bool has_val; const char *val; } _fab_opt_cstr;\n"
        "typedef struct { bool is_ok; int64_t ok_val; const char *err_val; } _fab_res_int64_t_cstr;\n"
        "typedef struct { int64_t *data; int64_t len; } _fab_list_int64_t;\n"
        "typedef struct { int64_t data[256]; int64_t len; } _fab_stack_int64_t;\n"
        "static inline void _fab_spush(_fab_stack_int64_t *s, int64_t v) { s->data[s->len++] = v; }\n"
        "static inline int64_t _fab_spop(_fab_stack_int64_t *s) { return s->data[--s->len]; }\n"
        "static inline int64_t _fab_speek(_fab_stack_int64_t *s) { return s->data[s->len - 1]; }\n"
        "static inline void _fab_sdup(_fab_stack_int64_t *s) { s->data[s->len] = s->data[s->len - 1]; s->len++; }\n"
        "static inline void _fab_sswap(_fab_stack_int64_t *s) { int64_t t = s->data[s->len - 1]; s->data[s->len - 1] = s->data[s->len - 2]; s->data[s->len - 2] = t; }\n"
        "static inline void _fab_sdrop(_fab_stack_int64_t *s) { s->len--; }\n"
        "typedef struct { double *data; int64_t len; } _fab_list_double;\n"
        "typedef struct { const char **data; int64_t len; } _fab_list_cstr;\n"
        "extern int printf(const char *fmt, ...);\n"
        "static inline void print(const char *msg) { printf(\"%s\\n\", msg); }\n"
        "static inline void print_inline(const char *msg) { printf(\"%s\", msg); }\n\n";
    sb_append(&p, prelude, strlen(prelude));
    parse_top(&p);
    free(p.toks);
    cf_compile_pipeline(p.buf);
    free(p.buf);
}
