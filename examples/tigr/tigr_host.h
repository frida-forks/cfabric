/* Shared host helper: concatenate the vendored tigr sources plus a cart into a
 * single translation unit and hand it to CFabric's JIT.
 *
 * Quoted #include lines are dropped (the files are already inlined in order) but
 * <system.h> includes are kept so CFabric still injects its virtual headers.
 * TIGR_HEADLESS is prepended because the JIT'd unit has no platform backend —
 * the windowing lives in the host (SDL2 or Cocoa), not in the cart.
 */
#ifndef TIGR_HOST_H
#define TIGR_HOST_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cfabric.h"

#ifndef TIGR_DIR
#define TIGR_DIR "examples/tigr"
#endif

static const char *TIGR_PARTS[] = {
    "tigr.h", "tigr_internal.h", "tigr_bitmaps.c", "tigr_utils.c", "tigr_cart.c"
};

static char *tigr_build_source(const char *dir) {
    size_t cap = 1 << 20, len = 0;
    char *buf = (char *)malloc(cap);
    if (!buf) return NULL;
    memcpy(buf, "#define TIGR_HEADLESS\n", 22);
    len = 22;
    for (size_t p = 0; p < sizeof(TIGR_PARTS) / sizeof(TIGR_PARTS[0]); p++) {
        char path[1024];
        snprintf(path, sizeof(path), "%s/%s", dir, TIGR_PARTS[p]);
        FILE *f = fopen(path, "rb");
        if (!f) { fprintf(stderr, "cannot open %s\n", path); free(buf); return NULL; }
        char line[8192];
        while (fgets(line, sizeof(line), f)) {
            if (strncmp(line, "#include \"", 10) == 0) continue;   /* already inlined */
            size_t n = strlen(line);
            if (len + n + 1 >= cap) break;
            memcpy(buf + len, line, n);
            len += n;
        }
        fclose(f);
        if (len + 1 < cap) buf[len++] = '\n';
    }
    buf[len] = '\0';
    return buf;
}

/* Compile the cart and return its frame() entry point. */
static void *tigr_build_cart(const char *dir) {
    char *src = tigr_build_source(dir);
    if (!src) return NULL;
    int rc = cf_compile(src);
    free(src);
    if (rc != 0) {
        fprintf(stderr, "CFabric compile failed: %s\n", cf_last_error());
        return NULL;
    }
    return cf_get_fn("frame");
}

#endif /* TIGR_HOST_H */
