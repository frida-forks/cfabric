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

/* A scalar store can carry state between iterations, as in sum += a[i]. */
static bool indexed_store(const char *p, const char *end) {
    bool braced = *p == '{';
    if (braced) { p++; end--; }
    if (!skip_ws(p, end, &p) || !(isalpha((unsigned char)*p) || *p == '_')) return false;
    do { p++; } while (p < end && (isalnum((unsigned char)*p) || *p == '_'));
    if (!skip_ws(p, end, &p) || *p != '[') return false;
    do {
        while (p < end && *p != ']') p++;
        if (p == end || !skip_ws(p + 1, end, &p)) return false;
    } while (*p == '[');
    if (*p == '+' || *p == '-' || *p == '*' || *p == '&' || *p == '|' || *p == '^') p++;
    if (end - p < 2 || *p != '=') return false;
    /* A second statement or write can carry state even if the first store
     * writes an independent array element. */
    for (p++; p < end && *p != ';'; p++) {
        if (*p == '=' || (end - p >= 2 && (*p == '+' || *p == '-') && *p == p[1]))
            return false;
    }
    return p < end && !skip_ws(p + 1, end, &p);
}

/* Flatten `for (int y...; y < H; y++) { for (int x...; x < W; x++) { B } }`
 * into one thread index: p = tid, y = p / W, x = p % W. */
static bool flatten_nested(const char *src, size_t len, size_t *out, char *buf, size_t cap) {
    for (size_t pos = 0; pos < len; pos++) {
        const char *p = src + pos;
        if (strncmp(p, "for", 3) != 0) continue;
        const char *q;
        if (!skip_ws(p + 3, src + len, &q) || *q != '(') continue;
        const char *close1 = match_paren(q, src + len);
        if (!close1) continue;
        const char *body1 = close1;
        if (!skip_ws(body1, src + len, &body1) || *body1 != '{') continue;
        const char *end1 = match_brace(body1, src + len);
        if (!end1) continue;
        const char *inner = body1 + 1;
        while (inner < end1 && isspace((unsigned char)*inner)) inner++;
        if (inner + 3 > end1 || strncmp(inner, "for", 3) != 0) continue;
        const char *q2;
        if (!skip_ws(inner + 3, end1, &q2) || *q2 != '(') continue;
        const char *close2 = match_paren(q2, end1);
        if (!close2) continue;
        const char *body2 = close2;
        if (!skip_ws(body2, end1, &body2) || *body2 != '{') continue;
        const char *end2 = match_brace(body2, end1);
        if (!end2) continue;
        if (g_cf.target_arch == ARCH_METAL && !indexed_store(body2, end2)) return false;
        if (g_cf.target_arch == ARCH_METAL && skip_ws(end2, end1 - 1, &q2)) return false;

        /* Extract name and bound from `int n = 0; n < E; n++`. */
        const char *na = q + 1, *nb = q2 + 1;
        while (na < close1 && isspace((unsigned char)*na)) na++;
        while (nb < close2 && isspace((unsigned char)*nb)) nb++;
        if (na + 4 > close1 || strncmp(na, "int ", 4) != 0 ||
            nb + 4 > close2 || strncmp(nb, "int ", 4) != 0) continue;
        na += 4; nb += 4;
        while (na < close1 && isspace((unsigned char)*na)) na++;
        while (nb < close2 && isspace((unsigned char)*nb)) nb++;
        const char *na0 = na, *nb0 = nb;
        while (na < close1 && (isalnum((unsigned char)*na) || *na == '_')) na++;
        while (nb < close2 && (isalnum((unsigned char)*nb) || *nb == '_')) nb++;
        size_t lena = (size_t)(na - na0), lenb = (size_t)(nb - nb0);
        const char *ca = na, *cb = nb;
        while (ca < close1 && *ca != '<') ca++;
        while (cb < close2 && *cb != '<') cb++;
        if (ca >= close1 || cb >= close2) continue;
        ca++; cb++;
        while (ca < close1 && isspace((unsigned char)*ca)) ca++;
        while (cb < close2 && isspace((unsigned char)*cb)) cb++;
        const char *ea = ca, *eb = cb;
        while (ea < close1 && *ea != ';') ea++;
        while (eb < close2 && *eb != ';') eb++;
        size_t la = (size_t)(ea - ca), lb = (size_t)(eb - cb);
        while (la && isspace((unsigned char)ca[la - 1])) la--;
        while (lb && isspace((unsigned char)cb[lb - 1])) lb--;

        size_t o = *out;
        memcpy(buf + o, src, pos); o += pos;
        int n = snprintf(buf + o, cap - o,
                         "int cf_p = (int)__cf_tid(); "
                         "int %.*s = cf_p / (%.*s); int %.*s = cf_p %% (%.*s); "
                         "if (%.*s < %.*s && %.*s < %.*s) ",
                         (int)lena, na0, (int)lb, cb, (int)lenb, nb0, (int)lb, cb,
                         (int)lena, na0, (int)la, ca, (int)lenb, nb0, (int)lb, cb);
        if (n < 0 || (size_t)n >= cap - o) return false;
        o += (size_t)n;
        size_t body_len = (size_t)(end2 - body2);
        memcpy(buf + o, body2, body_len); o += body_len;
        size_t tail = len - (size_t)(end1 - src);
        memcpy(buf + o, end1, tail); o += tail;
        buf[o] = '\0';
        *out = o;
        return true;
    }
    return false;
}

const char *cf_gpu_autoloop(const char *src) {
    size_t len = strlen(src);
    if (len > AUTOLOOP_CAPACITY - 256u) return src;

    size_t flat_out = 0;
    if (flatten_nested(src, len, &flat_out, s_autoloop, AUTOLOOP_CAPACITY)) {
        if (!strstr(s_autoloop, "#include <stdlib.h>"))
            memmove(s_autoloop + 20, s_autoloop, flat_out + 1u),
            memcpy(s_autoloop, "#include <stdlib.h>\n", 20u), flat_out += 20u;
        return s_autoloop;
    }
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

        if (g_cf.target_arch == ARCH_METAL && !indexed_store(body, body_end)) return src;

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
        if ((size_t)(close - cond) < nlen || strncmp(cond, name, nlen) != 0) {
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
