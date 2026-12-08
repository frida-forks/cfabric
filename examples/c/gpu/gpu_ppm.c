/* Host harness: launch the generated kernel on Apple Metal and
 * write the device globals buffer out as a PPM image.
 * Usage: gpu_ppm <kernel.metal> <W> <H> <out.ppm> */
#include "cfabric.h"
#include "cf_gpu_probe.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(int argc, char **argv) {
    if (argc != 5) return 2;
    int w = atoi(argv[2]), h = atoi(argv[3]);
    size_t bytes = (size_t)w * (size_t)h * 3u;
    FILE *f = fopen(argv[1], "rb");
    if (!f) return 2;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *src = malloc((size_t)n + 1);
    if (!src || fread(src, 1, (size_t)n, f) != (size_t)n) return 2;
    src[n] = '\0';
    fclose(f);

    unsigned char *globals = calloc(bytes, 1);
    uint64_t args[256] = {0};
    int rc = gpu_probe_launch(src, args, 256, globals, bytes, 1, (unsigned)(w * h));
    if (rc != 0) { fprintf(stderr, "%s\n", cf_last_error()); return 1; }

    FILE *out = fopen(argv[4], "wb");
    if (!out) return 2;
    fprintf(out, "P6\n%d %d\n255\n", w, h);
    fwrite(globals, 1, bytes, out);
    fclose(out);
    free(globals);
    free(src);
    return 0;
}
