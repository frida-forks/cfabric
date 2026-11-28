/* ============================================================================
 * JUGGLER_CLI.C — headless renderer: hashes frames, writes a PPM, no window.
 *
 * This is the binary the test suite and the benchmark use, so it must agree
 * with the cart pixel for pixel. Build it with CFabric (single JIT) or clang:
 *
 *   ./cfabric -I examples/juggler examples/juggler/juggler_cli.c -- --frames 24
 *   clang -O2 -I examples/juggler -o juggler_cli examples/juggler/juggler_cli.c -lm
 *
 * Options: --frames N  --static  --ham  --brute  --ppm PATH  --dat PATH
 *          --dat-camera   (robot.dat's exact -10 degree still framing)
 * ========================================================================== */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#include "graham_rt1.c"
#include "bvh.c"
#include "scene.c"
#include "juggler_core.c"

static unsigned char g_img[JUG_W * JUG_H * 3];

static int jug_write_ppm(const char *path, const unsigned char *img) {
    FILE *f = fopen(path, "wb");
    if (!f) return 0;
    fprintf(f, "P6\n%d %d\n255\n", JUG_W, JUG_H);
    fwrite(img, 1, (size_t)JUG_W * JUG_H * 3, f);
    fclose(f);
    return 1;
}

int main(int argc, char **argv) {
    const char *dat = "examples/juggler/juggler.dat";
    const char *ppm = 0;
    int frames = 1, animate = 1, ham = 0, i;
    unsigned long long h;
    int rc = 0;

    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--frames") == 0 && i + 1 < argc) frames = atoi(argv[++i]);
        else if (strcmp(argv[i], "--static") == 0) animate = 0;
        else if (strcmp(argv[i], "--ham") == 0) ham = 1;
        else if (strcmp(argv[i], "--brute") == 0) rt_bvh_enabled = 0;
        else if (strcmp(argv[i], "--dat-camera") == 0) jug_stage = 0;
        else if (strcmp(argv[i], "--ppm") == 0 && i + 1 < argc) ppm = argv[++i];
        else if (strcmp(argv[i], "--dat") == 0 && i + 1 < argc) dat = argv[++i];
    }
    if (frames < 1) frames = 1;

    if (!jug_init(dat)) {
        printf("juggler: cannot parse scene '%s'\n", dat);
        return 1;
    }

    for (i = 0; i < frames; i++)
        jug_frame((unsigned)i, animate, ham, g_img);

    h = jug_hash(g_img, JUG_W * JUG_H * 3);
    if (ppm && !jug_write_ppm(ppm, g_img)) rc = 2;
    printf("juggler %dx%d frames=%d spheres=%d balls=%d depth=%d hash=0x%016llx\n",
           JUG_W, JUG_H, frames, jug_world.numsp, jug_balls, rt_depth_max, h);
    return rc;
}
