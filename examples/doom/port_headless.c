/* Headless port for doomgeneric: renders into DG_ScreenBuffer (640x400,
 * 0x00RRGGBB), captures one frame as a PPM and exits.  No window, no input,
 * no sound -- enough to run the engine and see what it draws. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

extern uint32_t *DG_ScreenBuffer;

#define RESX 640
#define RESY 400
#ifndef DG_CAPTURE_FRAME
#define DG_CAPTURE_FRAME 90
#endif
#define DG_PPM_PATH "doom_frame.ppm"

static uint32_t g_ticks;
static int g_frames;

void DG_Init(void) { }
void DG_SleepMs(uint32_t ms) { (void)ms; }
void DG_SetWindowTitle(const char *t) { (void)t; }
int DG_GetKey(int *pressed, unsigned char *key) { (void)pressed; (void)key; return 0; }
uint32_t DG_GetTicksMs(void) { return (g_ticks += 16); }

static void write_frame(void) {
    FILE *fp = fopen(DG_PPM_PATH, "wb");
    if (!fp) return;
    fprintf(fp, "P6\n%d %d\n255\n", RESX, RESY);
    uint32_t hash = 2166136261u;
    for (int y = 0; y < RESY; y++) {
        for (int x = 0; x < RESX; x++) {
            uint32_t p = DG_ScreenBuffer[y * RESX + x];
            unsigned char rgb[3] = { (unsigned char)((p >> 16) & 0xFF),
                                     (unsigned char)((p >> 8) & 0xFF),
                                     (unsigned char)(p & 0xFF) };
            fwrite(rgb, 1, 3, fp);
            for (int k = 0; k < 3; k++) { hash ^= rgb[k]; hash *= 16777619u; }
        }
    }
    fclose(fp);
    fprintf(stderr, "[doom] frame %d -> %s (fnv=%08x)\n", g_frames, DG_PPM_PATH, hash);
}

void DG_DrawFrame(void) {
    if (++g_frames == DG_CAPTURE_FRAME) { write_frame(); exit(0); }
}
