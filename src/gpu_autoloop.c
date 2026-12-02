/* ============================================================================
 * CFabric — automatic counted-loop → GPU thread transform (first stage)
 *
 * Rewrites simple C99 loops of the form
 *     for (int i = <expr>; i < <expr>; i++) { ... }
 * into a per-thread body
 *     int i = (int)__cf_tid(); if (i < <expr>) { ... }
 * so an ordinary kernel can run data-parallel on the GPU without the source
 * spelling out the thread index. Limited to one induction variable, a `<`
 * bound, and `i++`; anything else is left untouched (and the emitter will
 * diagnose unsupported IR rather than miscompile it).
 * ============================================================================ */
#include "cfabric_ir.h"

#include <stdio.h>
#include <string.h>
#include <ctype.h>

#define AUTOLOOP_CAPACITY (4u * 1024u * 1024u)
static char s_autoloop[AUTOLOOP_CAPACITY];

static bool skip_ws(const char *p, const char *end, const char **out) {
    while (p < end && isspace((unsigned char)*p)) p++;
    *out = p;
    return p < end;
}

/* Returns index just past the ')' of a matching parenthesised group. */
static const char *match_paren(const char *p, const char *end) {
    int depth = 0;
    while (p < end) {
        if (*p == '(') depth++;
        else if (*p == ')' && --depth == 0) return p + 1;
        p++;
    }
    return NULL;
}

/* Returns index just past the '}' matching the '{' at p. */
static const char *match_brace(const char *p, const char *end) {
    int depth = 0;
    while (p < end) {
        if (*p == '{') depth++;
        else if (*p == '}' && --depth == 0) return p + 1;
        p++;
    }
    return NULL;
}

const char *cf_gpu_autoloop(const char *src) {
    size_t len = strlen(src);
    if (len > AUTOLOOP_CAPACITY - 256u) return src;

    size_t out = 0, pos = 0;
    int rewritten = 0;
    while (pos < len) {
        const char *p = src + pos;
        if (strncmp(p, "for", 3) != 0 || (p + 3 < src + len &&
            (isalnum((unsigned char)p[3]) || p[3] == '_'))) {
            s_autoloop[out++] = src[pos++];
            continue;
        }
        const char *q;
        if (!skip_ws(p + 3, src + len, &q) || *q != '(') {
            s_autoloop[out++] = src[pos++];
            continue;
        }
        const char *close = match_paren(q, src + len);
        if (!close) { s_autoloop[out++] = src[pos++]; continue; }
        const char *body = close;
        if (!skip_ws(body, src + len, &body)) { s_autoloop[out++] = src[pos++]; continue; }
        bool braced = (*body == '{');
        const char *body_end;
        if (braced) {
            body_end = match_brace(body, src + len);
            if (!body_end) { s_autoloop[out++] = src[pos++]; continue; }
        } else {
            body_end = body;
            while (body_end < src + len && *body_end != ';') body_end++;
            if (body_end < src + len) body_end++;
            else { s_autoloop[out++] = src[pos++]; continue; }
        }

        /* Parse: int <name> = <init>; <name> < <bound>; <name>++ */
        const char *decl = q + 1;
        while (decl < close && isspace((unsigned char)*decl)) decl++;
        if (strncmp(decl, "int ", 4) != 0) { s_autoloop[out++] = src[pos++]; continue; }
        decl += 4;
        while (decl < close && isspace((unsigned char)*decl)) decl++;
        const char *name = decl;
        while (decl < close && (isalnum((unsigned char)*decl) || *decl == '_')) decl++;
        size_t nlen = (size_t)(decl - name);
        const char *eq = decl;
        while (eq < close && isspace((unsigned char)*eq)) eq++;
        if (eq >= close || *eq != '=') { s_autoloop[out++] = src[pos++]; continue; }
        eq++;
        const char *semi1 = eq;
        while (semi1 < close && *semi1 != ';') semi1++;
        if (semi1 >= close) { s_autoloop[out++] = src[pos++]; continue; }
        const char *cond = semi1 + 1;
        while (cond < close && isspace((unsigned char)*cond)) cond++;
        if ((size_t)(cond - close) < nlen || strncmp(cond, name, nlen) != 0) {
            s_autoloop[out++] = src[pos++]; continue;
        }
        cond += nlen;
        while (cond < close && isspace((unsigned char)*cond)) cond++;
        if (cond >= close || *cond != '<') { s_autoloop[out++] = src[pos++]; continue; }
        cond++;
        bool inclusive = false;
        if (cond < close && *cond == '=') { inclusive = true; cond++; }
        const char *bound = cond;
        while (bound < close && isspace((unsigned char)*bound)) bound++;
        const char *semi2 = bound;
        while (semi2 < close && *semi2 != ';') semi2++;
        if (semi2 >= close) { s_autoloop[out++] = src[pos++]; continue; }
        size_t blen = (size_t)(semi2 - bound);
        while (blen && isspace((unsigned char)bound[blen - 1])) blen--;

        /* Recognise i++ (stride 1) and i += K. */
        const char *inc = semi2 + 1;
        while (inc < close && isspace((unsigned char)*inc)) inc++;
        unsigned stride = 1u;
        if ((size_t)(close - inc) < nlen || strncmp(inc, name, nlen) != 0) {
            s_autoloop[out++] = src[pos++]; continue;
        }
        inc += nlen;
        while (inc < close && isspace((unsigned char)*inc)) inc++;
        if (close - inc >= 2 && inc[0] == '+' && inc[1] == '+') inc += 2;
        else if (close - inc >= 2 && inc[0] == '+' && inc[1] == '=') {
            inc += 2;
            while (inc < close && isspace((unsigned char)*inc)) inc++;
            const char *endnum = inc;
            while (endnum < close && isdigit((unsigned char)*endnum)) endnum++;
            if (endnum == inc || endnum != close) { s_autoloop[out++] = src[pos++]; continue; }
            stride = 0u;
            for (const char *d = inc; d < endnum; d++) stride = stride * 10u + (unsigned)(*d - '0');
            if (!stride) { s_autoloop[out++] = src[pos++]; continue; }
        } else { s_autoloop[out++] = src[pos++]; continue; }

        /* Emit the rewritten header and copy the original body verbatim. */
        int n = snprintf(s_autoloop + out, AUTOLOOP_CAPACITY - out,
                         "int %.*s = (int)__cf_tid() * %u; if (%.*s %s %.*s) ",
                         (int)nlen, name, stride, (int)nlen, name,
                         inclusive ? "<=" : "<", (int)blen, bound);
        if (n < 0 || (size_t)n >= AUTOLOOP_CAPACITY - out) return src;
        out += (size_t)n;
        size_t body_len = (size_t)(body_end - body);
        if (braced) {
            memcpy(s_autoloop + out, body, body_len);
            out += body_len;
        } else {
            s_autoloop[out++] = '{';
            memcpy(s_autoloop + out, body, body_len);
            out += body_len;
            s_autoloop[out++] = '}';
        }
        pos = (size_t)(body_end - src);
        rewritten++;
    }
    memcpy(s_autoloop + out, src + pos, len - pos);
    out += len - pos;
    s_autoloop[out] = '\0';

    if (!rewritten) return src;
    if (!strstr(s_autoloop, "#include <stdlib.h>")) {
        if (out + 20u < AUTOLOOP_CAPACITY) {
            memmove(s_autoloop + 20, s_autoloop, out + 1u);
            memcpy(s_autoloop, "#include <stdlib.h>\n", 20u);
            out += 20u;
        }
    }
    return s_autoloop;
}
