/* Visually verifiable compute-bound kernel: one thread per pixel.
 * CPU: serial loop + PPM writer. GPU: __cf_tid() selects the pixel.
 * The image is a static global so both paths share the same data layout. */
#include <stdlib.h>

#define W 256
#define H 256
#define MAX_ITER 64
static unsigned char image[W * H * 3];

/* Inlined via a macro: the GPU backend cannot lower device-side calls yet. */
#define PIXEL(X, Y) do {                                                      \
    float c_re = (X - W / 2.0f) * 4.0f / W - 0.5f;                              \
    float c_im = (Y - H / 2.0f) * 4.0f / W;                                    \
    float zr = 0.0f, zi = 0.0f;                                                \
    int iter = 0;                                                             \
    while (zr * zr + zi * zi <= 4.0f && iter < MAX_ITER) {                     \
        float nzr = zr * zr - zi * zi + c_re;                                \
        zi = 2.0f * zr * zi + c_im;                                            \
        zr = nzr;                                                             \
        iter++;                                                               \
    }                                                                         \
    int idx = ((Y) * W + (X)) * 3;                                            \
    if (iter == MAX_ITER) { image[idx] = 0; image[idx + 1] = 0; image[idx + 2] = 0; } \
    else { image[idx] = (iter * 9) & 255; image[idx + 1] = (iter * 2) & 255;  \
           image[idx + 2] = (iter * 15) & 255; }                              \
} while (0)

int k(void) {
#ifdef __CF_GPU__
    int p = (int)__cf_tid();
    if (p < W * H) PIXEL(p % W, p / W);
#else
    for (int p = 0; p < W * H; p++) PIXEL(p % W, p / W);
#endif
    return image[0];
}

#ifndef __CF_GPU__
#include <stdio.h>
int main(void) {
    k();
    FILE *fp = fopen("mandelbrot.ppm", "wb");
    if (!fp) return 1;
    fprintf(fp, "P6\n%d %d\n255\n", W, H);
    fwrite(image, 1, sizeof(image), fp);
    fclose(fp);
    printf("Saved mandelbrot.ppm\n");
    return 0;
}
#endif
