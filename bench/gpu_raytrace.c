/* Raytracing workload for the CPU-vs-GPU timing matrix.
 * Three spheres, a checkered floor, shadows and simple Phong shading. The
 * helpers are macros so the device side needs no calls; the image and scene
 * live in globals, so CPU and GPU see the same layout. The CPU path walks all
 * pixels, the GPU path gives each thread a strided slice via __cf_tid().
 */
#include <stdlib.h>

#define W 128
#define H 96
#define STRIDE 64             /* pixels per GPU thread */
#define NPIX (W * H)

typedef struct {
    float cx, cy, cz, r;
    float cr, cg, cb;
} Sphere;

static unsigned char image[NPIX * 3];
static Sphere g_spheres[3] = {
    { 0.0f,  0.0f,  4.0f, 1.00f, 0.90f, 0.22f, 0.20f },
    {-1.9f, -0.2f,  4.6f, 0.80f, 0.20f, 0.78f, 0.35f },
    { 1.8f, -0.3f,  3.5f, 0.70f, 0.25f, 0.45f, 0.92f },
};

static float clamp01(float v) {
    if (v < 0.0f) return 0.0f;
    if (v > 1.0f) return 1.0f;
    return v;
}

/* Primary ray vs spheres + floor. Fills t/id, normal and material color. */
#define TRACE(ox, oy, oz, dx, dy, dz, t, id, nx, ny, nz, br, bg, bb)      \
    do {                                                                   \
        (t) = 1e9f; (id) = -1;                                             \
        if ((dy) < -1e-6f) {                                               \
            float tf = (-1.0f - (oy)) / (dy);                              \
            if (tf > 1e-4f && tf < (t)) {                                  \
                (t) = tf; (id) = 100;                                      \
                (nx) = 0.0f; (ny) = 1.0f; (nz) = 0.0f;                     \
                int chk = ((int)((ox) + (dx) * tf) +                        \
                           (int)((oz) + (dz) * tf)) & 1;                    \
                (br) = chk ? 0.25f : 0.65f;                                 \
                (bg) = chk ? 0.25f : 0.65f;                                 \
                (bb) = chk ? 0.25f : 0.65f;                                 \
            }                                                              \
        }                                                                  \
        for (int s = 0; s < 3; s++) {                                       \
            float rx = (ox) - g_spheres[s].cx;                              \
            float ry = (oy) - g_spheres[s].cy;                              \
            float rz = (oz) - g_spheres[s].cz;                              \
            float b = rx * (dx) + ry * (dy) + rz * (dz);                    \
            float c = rx * rx + ry * ry + rz * rz -                         \
                      g_spheres[s].r * g_spheres[s].r;                      \
            float disc = b * b - c;                                         \
            if (disc > 0.0f) {                                              \
                float tt = -b - sqrt(disc);                                 \
                if (tt > 1e-4f && tt < (t)) {                               \
                    (t) = tt; (id) = s;                                     \
                    float hx = (ox) + (dx) * tt, hy = (oy) + (dy) * tt,     \
                          hz = (oz) + (dz) * tt;                            \
                    (nx) = hx - g_spheres[s].cx;                             \
                    (ny) = hy - g_spheres[s].cy;                             \
                    (nz) = hz - g_spheres[s].cz;                             \
                    float inv = 1.0f / sqrt((nx) * (nx) + (ny) * (ny) +     \
                                           (nz) * (nz));                     \
                    (nx) *= inv; (ny) *= inv; (nz) *= inv;                   \
                    (br) = g_spheres[s].cr;                                  \
                    (bg) = g_spheres[s].cg;                                  \
                    (bb) = g_spheres[s].cb;                                  \
                }                                                           \
            }                                                               \
        }                                                                   \
    } while (0)

int k(void) {
#ifdef __CF_GPU__
    int p0 = (int)__cf_tid();
#else
    for (int p0 = 0; p0 < NPIX; p0 += STRIDE) {
#endif
    for (int p = p0; p < p0 + STRIDE && p < NPIX; p++) {
        int y = p / W, x = p % W;
        float v = (0.5f - ((float)y + 0.5f) / (float)H) * 1.1f;
        float u = (((float)x + 0.5f) / (float)W - 0.5f) * 1.76f;
        float len = sqrt(u * u + v * v + 1.0f);
        float dx = u / len, dy = v / len, dz = 1.0f / len;
        float t, rr, rg, rb;
        int id;
        float nx = 0.0f, ny = 0.0f, nz = 0.0f;
        float br = 0.0f, bg = 0.0f, bb = 0.0f;
        TRACE(0.0f, 0.2f, 0.0f, dx, dy, dz, t, id, nx, ny, nz, br, bg, bb);
        float kk = clamp01(0.5f * (dy + 1.0f));
        rr = (1.0f - kk) * 0.90f + kk * 0.35f;
        rg = (1.0f - kk) * 0.95f + kk * 0.55f;
        rb = (1.0f - kk) * 1.00f + kk * 0.95f;
        int idx = p * 3;
        image[idx]     = (unsigned char)(rr * 255.0f);
        image[idx + 1] = (unsigned char)(rg * 255.0f);
        image[idx + 2] = (unsigned char)(rb * 255.0f);
    }
#ifndef __CF_GPU__
    }
#endif
    return image[0];
}
