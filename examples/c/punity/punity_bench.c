/*
 * Headless multi-workload runtime benchmark for martincohen/Punity (punity.h).
 *
 * Exercises ~31M+ pixel operations across Punity's 2D software rasterizer
 * (bitmap_draw with transparency/clipping, rect_draw, line_draw), 2,048 moving
 * entities with bounce physics, and a software PCM audio mixer.
 *
 * Prints: "<fnv1a_checksum> <elapsed_ms>"
 */
#define PUNITY_IMPLEMENTATION
#define PUNITY_LIB 1
#define PUNITY_SIMD 0
#define PUNITY_OPENGL 0
#define PUNITY_FEATURE_RECORDER 0
#define PUNITY_USE_STB_IMAGE 0
#define PUNITY_USE_STB_VORBIS 0
#define PUN_PLATFORM_WINDOWS 0
#define PUN_PLATFORM_OSX 1
#define PUN_RUNTIME_SDL 0
#define PUN_RUNTIME_WINDOWS 0

#include <assert.h>
#include <limits.h>
#include <math.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#ifndef MAP_FIXED
#define MAP_FIXED 0x0010
#endif
#include <time.h>

typedef int Recorder;
#define STBI_rgb_alpha 4
static unsigned char *stbi_load(const char *f, int *x, int *y, int *c, int r) {
    (void)f; (void)x; (void)y; (void)c; (void)r; return 0;
}
static unsigned char *stbi_load_from_memory(const unsigned char *b, int l, int *x, int *y, int *c, int r) {
    (void)b; (void)l; (void)x; (void)y; (void)c; (void)r; return 0;
}
static void stbi_image_free(void *p) { (void)p; }
extern float ceilf(float);
extern float floorf(float);
extern float roundf(float);

#include "punity.h"

#define FB_W 320
#define FB_H 240
#define NUM_ENTITIES 2048
#define NUM_FRAMES 60
#define AUDIO_SAMPLES 1024
#define NUM_VOICES 8

typedef struct {
    int32_t x, y;
    int32_t vx, vy;
    uint8_t flags;
} Entity;

static Core g_core;
static uint8_t g_fb_pixels[FB_W * FB_H];
static uint8_t g_sprite_pixels[16 * 16];
static Entity g_entities[NUM_ENTITIES];
static int16_t g_wave[256];
static int16_t g_audio_buf[AUDIO_SAMPLES];

static double now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec * 1e-6;
}

static void mix_audio_frame(int frame) {
    int32_t acc[AUDIO_SAMPLES];
    memset(acc, 0, sizeof(acc));
    for (int v = 0; v < NUM_VOICES; v++) {
        uint32_t phase = (uint32_t)(frame * 37 + v * 53) << 8;
        uint32_t step = (uint32_t)(180 + v * 47);
        int32_t vol = 28 - v * 2;
        for (int i = 0; i < AUDIO_SAMPLES; i++) {
            int32_t s = g_wave[(phase >> 8) & 255];
            acc[i] += (s * vol) >> 5;
            phase += step;
        }
    }
    for (int i = 0; i < AUDIO_SAMPLES; i++) {
        int32_t v = acc[i];
        if (v > 32767) v = 32767;
        else if (v < -32768) v = -32768;
        g_audio_buf[i] = (int16_t)v;
    }
}

static uint64_t bench_kernel(void) {
    memset(&g_core, 0, sizeof(g_core));
    CORE = &g_core;
    Bitmap fb_bmp;
    memset(&fb_bmp, 0, sizeof(fb_bmp));
    fb_bmp.width = FB_W;
    fb_bmp.height = FB_H;
    fb_bmp.pixels = g_fb_pixels;
    CORE->canvas.bitmap = &fb_bmp;
    CORE->canvas.clip = rect_make(0, 0, FB_W, FB_H);

    Bitmap sprite;
    memset(&sprite, 0, sizeof(sprite));
    sprite.width = 16;
    sprite.height = 16;
    sprite.pixels = g_sprite_pixels;
    for (int y = 0; y < 16; y++) {
        for (int x = 0; x < 16; x++) {
            int dx = x - 8, dy = y - 8;
            int d2 = dx * dx + dy * dy;
            g_sprite_pixels[y * 16 + x] = (d2 <= 49) ? (uint8_t)(((x ^ y) & 14) + 1) : 0;
        }
    }

    uint32_t rng = 0x12345678u;
    for (int i = 0; i < NUM_ENTITIES; i++) {
        rng = rng * 1664525u + 1013904223u;
        g_entities[i].x = (int32_t)((rng >> 8) % (FB_W + 16)) - 8;
        rng = rng * 1664525u + 1013904223u;
        g_entities[i].y = (int32_t)((rng >> 8) % (FB_H + 16)) - 8;
        rng = rng * 1664525u + 1013904223u;
        g_entities[i].vx = (int32_t)((rng >> 16) % 7) - 3;
        if (g_entities[i].vx == 0) g_entities[i].vx = 1;
        rng = rng * 1664525u + 1013904223u;
        g_entities[i].vy = (int32_t)((rng >> 16) % 7) - 3;
        if (g_entities[i].vy == 0) g_entities[i].vy = -1;
        g_entities[i].flags = (uint8_t)(i & 3);
    }

    for (int i = 0; i < 256; i++) {
        g_wave[i] = (int16_t)(((i < 128) ? (i * 256 - 16384) : ((255 - i) * 256 - 16384)));
    }

    Rect srect = rect_make(0, 0, 16, 16);
    uint64_t hash = 14695981039346656037ULL;

    for (int f = 0; f < NUM_FRAMES; f++) {
        canvas_clear(1);

        /* 1. Filled rects (background grid + clipped rects) */
        for (int r = 0; r < 256; r++) {
            int x0 = ((r * 37 + f * 3) % (FB_W + 32)) - 16;
            int y0 = ((r * 53 + f * 5) % (FB_H + 32)) - 16;
            rect_draw(rect_make(x0, y0, x0 + 20, y0 + 14), (uint8_t)((r & 14) + 1));
        }

        /* 2. Entity physics + ~31M pixel ops via Punity bitmap_draw */
        for (int i = 0; i < NUM_ENTITIES; i++) {
            Entity *e = &g_entities[i];
            e->x += e->vx;
            e->y += e->vy;
            if (e->x < -8 || e->x > FB_W - 8) e->vx = -e->vx;
            if (e->y < -8 || e->y > FB_H - 8) e->vy = -e->vy;
            bitmap_draw(&sprite, e->x, e->y, 0, 0, &srect);
        }

        /* 3. Bresenham lines */
        for (int l = 0; l < 128; l++) {
            int x0 = (l * 13 + f) % FB_W;
            int y0 = (l * 29 + f * 2) % FB_H;
            int x1 = (l * 41 + f * 3) % FB_W;
            int y1 = (l * 17 + f) % FB_H;
            line_draw(x0, y0, x1, y1, (uint8_t)((l & 14) + 1));
        }

        /* 4. Software PCM audio mixer */
        mix_audio_frame(f);
        for (int i = 0; i < AUDIO_SAMPLES; i += 16) {
            hash ^= (uint64_t)(uint16_t)g_audio_buf[i];
            hash *= 1099511628211ULL;
        }
    }

    for (int i = 0; i < FB_W * FB_H; i++) {
        hash ^= (uint64_t)g_fb_pixels[i];
        hash *= 1099511628211ULL;
    }
    return hash;
}

int main(void) {
    double t0 = now_ms();
    uint64_t chk = bench_kernel();
    double t1 = now_ms();
    printf("%llu %.3f\n", (unsigned long long)chk, t1 - t0);
    return 0;
}
