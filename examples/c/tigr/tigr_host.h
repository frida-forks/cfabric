/* Shared host helper: concatenate the vendored tigr sources plus a cart into a
 * single translation unit and hand it to CFabric's JIT.
 *
 * Quoted #include lines are dropped (the files are already inlined in order) but
 * <system.h> includes are kept so CFabric still injects its virtual headers.
 * TIGR_HEADLESS is prepended because the JIT'd unit has no platform backend —
 * the windowing lives in the host (SDL2 or Cocoa), not in the cart.
 *
 * A cart may need more than one file (the Juggler is a renderer, a scene parser
 * and a BVH as well as its glue). Those are passed as `extra` translation units
 * and inlined after tigr and before the cart, in the order given. `defines`
 * become #defines at the top of the unit, so a host flag can select a cart
 * variant without editing the source:
 *
 *   ./tigr_cocoa --define JUGGLER_HAM=1 \
 *                --include examples/c/juggler/graham_rt1.c \
 *                --include examples/c/juggler/bvh.c \
 *                --include examples/c/juggler/scene.c \
 *                --include examples/c/juggler/juggler_core.c \
 *                --cart examples/c/juggler/juggler_cart.c
 */
#ifndef TIGR_HOST_H
#define TIGR_HOST_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cfabric.h"

#ifndef TIGR_DIR
#define TIGR_DIR "examples/c/tigr"
#endif

#define TIGR_MAX_EXTRA   16
#define TIGR_MAX_DEFINES 8

static const char *TIGR_PARTS[] = {
    "tigr.h", "tigr_internal.h", "tigr_bitmaps.c", "tigr_utils.c"
};

#ifndef TIGR_DEFAULT_CART
#define TIGR_DEFAULT_CART "tigr_cart.c"
#endif

struct tigr_build_opts {
    const char *dir;
    const char *cart;
    const char *const *extra;     /* extra translation units, in order */
    int n_extra;
    const char *const *defines;   /* "NAME" or "NAME=VALUE" */
    int n_defines;
};

/* Append one file to the JIT source buffer, dropping quoted includes. */
static int tigr_append_file(char *buf, size_t cap, size_t *len, const char *path) {
    FILE *f = fopen(path, "rb");
    char line[8192];
    if (!f) { fprintf(stderr, "cannot open %s\n", path); return 0; }
    while (fgets(line, sizeof(line), f)) {
        if (strncmp(line, "#include \"", 10) == 0) continue;   /* already inlined */
        size_t n = strlen(line);
        if (*len + n + 1 >= cap) break;
        memcpy(buf + *len, line, n);
        *len += n;
    }
    fclose(f);
    if (*len + 1 < cap) buf[(*len)++] = '\n';
    return 1;
}

static char *tigr_build_source_opts(const struct tigr_build_opts *o) {
    size_t cap = 1 << 20, len = 0;
    char *buf = (char *)malloc(cap);
    size_t n_parts = sizeof(TIGR_PARTS) / sizeof(TIGR_PARTS[0]);
    size_t p;
    char path[1024];
    if (!buf) return NULL;
    memcpy(buf, "#define TIGR_HEADLESS\n", 22);
    len = 22;

    for (p = 0; p < (size_t)o->n_defines; p++) {
        /* "NAME=1" becomes "#define NAME 1"; a bare "NAME" becomes "#define NAME 1" */
        const char *d = o->defines[p];
        const char *eq = strchr(d, '=');
        int n;
        if (eq)
            n = snprintf(buf + len, cap - len, "#define %.*s %s\n",
                         (int)(eq - d), d, eq + 1);
        else
            n = snprintf(buf + len, cap - len, "#define %s 1\n", d);
        if (n > 0 && len + (size_t)n < cap) len += (size_t)n;
    }
    for (p = 0; p < n_parts; p++) {
        snprintf(path, sizeof(path), "%s/%s", o->dir, TIGR_PARTS[p]);
        if (!tigr_append_file(buf, cap, &len, path)) { free(buf); return NULL; }
    }
    for (p = 0; p < (size_t)o->n_extra; p++) {
        if (!tigr_append_file(buf, cap, &len, o->extra[p])) { free(buf); return NULL; }
    }
    /* a bare file name is looked up in the tigr dir (--cart tigr_pong.c);
     * a path with a slash is taken as-is (--cart examples/c/juggler/...). */
    if (o->cart && strchr(o->cart, '/')) {
        snprintf(path, sizeof(path), "%s", o->cart);
    } else {
        snprintf(path, sizeof(path), "%s/%s", o->dir,
                 o->cart ? o->cart : TIGR_DEFAULT_CART);
    }
    if (!tigr_append_file(buf, cap, &len, path)) { free(buf); return NULL; }
    buf[len] = '\0';
    return buf;
}

static char *tigr_build_source(const char *dir, const char *cart) {
    struct tigr_build_opts o;
    o.dir = dir; o.cart = cart;
    o.extra = NULL; o.n_extra = 0;
    o.defines = NULL; o.n_defines = 0;
    return tigr_build_source_opts(&o);
}

/* Hosts that implement keyboard state register these two functions with the
 * JIT (cf_add_symbol) so carts can call tigrKeyHeld/KeyDown through the FFI.
 * A host without keyboard support leaves them unresolved and the compile
 * fails loudly instead of silently mis-branching. */
static void *tigr_build_cart_opts(const struct tigr_build_opts *o) {
    char *src = tigr_build_source_opts(o);
    int rc;
    if (!src) return NULL;
    rc = cf_compile(src);
    free(src);
    if (rc != 0) {
        fprintf(stderr, "CFabric compile failed: %s\n", cf_last_error());
        return NULL;
    }
    return cf_get_fn("frame");
}

static void *tigr_build_cart(const char *dir, const char *cart) {
    struct tigr_build_opts o;
    o.dir = dir; o.cart = cart;
    o.extra = NULL; o.n_extra = 0;
    o.defines = NULL; o.n_defines = 0;
    return tigr_build_cart_opts(&o);
}

#endif /* TIGR_HOST_H */
