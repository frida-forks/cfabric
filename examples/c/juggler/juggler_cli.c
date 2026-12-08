/* ============================================================================
 * JUGGLER_CLI.C — headless renderer: hashes frames, writes a PPM, no window.
 *
 * This is the binary the test suite and the benchmark use, so it must agree
 * with the cart pixel for pixel. Build it with CFabric (single JIT) or clang:
 *
 *   ./cfabric -I examples/c/juggler examples/c/juggler/juggler_cli.c -- --frames 24
 *   clang -O2 -I examples/c/juggler -o juggler_cli examples/c/juggler/juggler_cli.c -lm
 *
 * Options: --frames N  --static  --ham  --brute  --ppm PATH  --dat PATH
 *          --dat-camera   (robot.dat's exact -10 degree still framing)
 *          --cam-alt X  --cam-focal Y   (stage camera override, degrees / focal)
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
    const char *dat = "examples/c/juggler/juggler.dat";
    const char *ppm = 0;
    int frames = 1, animate = 1, ham = 0, i, trace = 0;
    unsigned long long h;
    int rc = 0;

    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--frames") == 0 && i + 1 < argc) frames = atoi(argv[++i]);
        else if (strcmp(argv[i], "--static") == 0) animate = 0;
        else if (strcmp(argv[i], "--ham") == 0) ham = 1;
        else if (strcmp(argv[i], "--brute") == 0) rt_bvh_enabled = 0;
        else if (strcmp(argv[i], "--dat-camera") == 0) jug_stage = 0;
        else if (strcmp(argv[i], "--cam-alt") == 0 && i + 1 < argc) jug_stage_alt = atof(argv[++i]);
        else if (strcmp(argv[i], "--cam-focal") == 0 && i + 1 < argc) jug_stage_focal = atof(argv[++i]);
        else if (strcmp(argv[i], "--cam-z") == 0 && i + 1 < argc) jug_stage_z = atof(argv[++i]);
        else if (strcmp(argv[i], "--no-orbit") == 0) jug_orbit = 0;
        else if (strcmp(argv[i], "--orbit-rate") == 0 && i + 1 < argc) jug_orbit_rate = atof(argv[++i]);
        else if (strcmp(argv[i], "--orbit-swing") == 0) {
            /* bare flag = 40 degrees; "--orbit-swing X" sets the amplitude */
            jug_orbit_swing = 40.0;
            if (i + 1 < argc) {
                const char *n = argv[i + 1];
                if ((n[0] >= '0' && n[0] <= '9') || n[0] == '.' ||
                    ((n[0] == '-' || n[0] == '+') && (n[1] == '.' ||
                     (n[1] >= '0' && n[1] <= '9'))))
                    jug_orbit_swing = atof(argv[++i]);
            }
        }
        else if (strcmp(argv[i], "--trace") == 0) trace = 1;
        else if (strcmp(argv[i], "--ppm") == 0 && i + 1 < argc) ppm = argv[++i];
        else if (strcmp(argv[i], "--dat") == 0 && i + 1 < argc) dat = argv[++i];
    }
    if (frames < 1) frames = 1;

    if (!jug_init(dat)) {
        printf("juggler: cannot parse scene '%s'\n", dat);
        return 1;
    }

    for (i = 0; i < frames; i++) {
        int b;
        jug_frame((unsigned)i, animate, ham, g_img);
        if (trace) {
            printf("body %d %.4f\n", i, jug_body_z(jug_t));
            for (b = 0; b < jug_balls; b++) {
                struct rt_sphere *s = &jug_world.sp[jug_ball_index[b]];
                printf("ball %d %d %.4f %.4f %.4f\n", i, b, s->pos[0], s->pos[1], s->pos[2]);
            }
        }
    }

    h = jug_hash(g_img, JUG_W * JUG_H * 3);
    if (ppm && !jug_write_ppm(ppm, g_img)) rc = 2;
    printf("juggler %dx%d frames=%d spheres=%d balls=%d depth=%d hash=0x%016llx\n",
           JUG_W, JUG_H, frames, jug_world.numsp, jug_balls, rt_depth_max, h);
    return rc;
}
