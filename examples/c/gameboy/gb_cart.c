/* ============================================================================
 * GB_CART.C — tigr cart for the Game Boy emulator.
 *
 * Same contract as the juggler cart: owns no window, renders one 160x144
 * Tigr bitmap per frame, host presents it. Keyboard maps to the DMG joypad:
 *
 *   arrows      D-pad          X = A         Z = B
 *   Return      Start          Shift         Select
 *
 * GB_ROM env var (via the getenv FFI) selects the ROM; without it the vendored
 * copy of Libbet boots. The emulator runs frame-at-a-time: each call advances
 * to the next VBlank edge (~70224 cycles), then blits.
 * ========================================================================== */
#include "tigr.h"
#include "gb_core.c"

/* Host audio sink (registered with cf_add_symbol by tigr_cocoa). Headless
 * carts never call this. */
extern void host_audio_push(const int16_t *buf, int frames);

#ifndef GB_DEFAULT_ROM
#define GB_DEFAULT_ROM "examples/c/gameboy/roms/libbet.gb"
#endif

static Tigr *gb_screen;
static uint8_t gb_rombuf[1024 * 1024];
static int16_t gb_abuf[4096 * 2];
static int gb_cart_ready;

static void gb_cart_keys(Tigr *bmp) {
    int held;
    static int dbg = -1;
    static uint8_t last_btn, last_dpad;

    if (dbg < 0) dbg = getenv("GB_CART_DEBUG") != NULL;
    gb_keys_dpad = 0; gb_keys_btn = 0;
    if (tigrKeyHeld(bmp, TK_RIGHT)) gb_keys_dpad |= 0x01u;
    if (tigrKeyHeld(bmp, TK_LEFT))  gb_keys_dpad |= 0x02u;
    if (tigrKeyHeld(bmp, TK_UP))    gb_keys_dpad |= 0x04u;
    if (tigrKeyHeld(bmp, TK_DOWN))  gb_keys_dpad |= 0x08u;
    held = tigrKeyHeld(bmp, 'x') || tigrKeyHeld(bmp, 'X');
    if (held) gb_keys_btn |= 0x01u;                                     /* A */
    held = tigrKeyHeld(bmp, 'z') || tigrKeyHeld(bmp, 'Z');
    if (held) gb_keys_btn |= 0x02u;                                     /* B */
    held = tigrKeyHeld(bmp, TK_SHIFT); if (held) gb_keys_btn |= 0x04u; /* Select */
    held = tigrKeyHeld(bmp, TK_RETURN); if (held) gb_keys_btn |= 0x08u; /* Start */
    if (dbg) {
        static unsigned fc;
        fc++;
        if (gb_keys_btn != last_btn || gb_keys_dpad != last_dpad ||
            (fc % 60) == 0) {
            printf("[cart] f=%u btn=%02X dpad=%02X x=%d ret=%d\n",
                   fc, gb_keys_btn, gb_keys_dpad,
                   tigrKeyHeld(bmp, 'x'), tigrKeyHeld(bmp, TK_RETURN));
            fflush(0);
            last_btn = gb_keys_btn;
            last_dpad = gb_keys_dpad;
        }
    }
}

Tigr *frame(unsigned i) {
    int x, y;

    (void)i;
    if (!gb_cart_ready) {
        const char *path = getenv("GB_ROM");
        FILE *f;
        if (!path) path = GB_DEFAULT_ROM;
        f = fopen(path, "rb");
        if (!f) {
            printf("gb_cart: cannot open ROM '%s'\n", path);
            return NULL;
        }
        {
            size_t got = fread(gb_rombuf, 1, sizeof(gb_rombuf), f);
            fclose(f);
            gb_attach_rom(gb_rombuf, (uint32_t)got);
        }
        gb_reset();
        gb_screen = tigrBitmap(160, 144);
        tigrClear(gb_screen, tigrRGB(8, 8, 16));
        gb_cart_ready = 1;
    }

    gb_cart_keys(gb_screen);
    gb_run_frame();

    /* Hand this frame's APU samples to the host (no-op when headless). */
    {
        int n = gb_audio_render(gb_abuf, 4096);
        if (n > 0) host_audio_push(gb_abuf, n);
    }

    for (y = 0; y < 144; y++)
        for (x = 0; x < 160; x++) {
            TPixel *p = &gb_screen->pix[y * 160 + x];
            uint8_t s = gb_fb[y][x] & 3u;
            static const uint8_t pal[4][3] = {
                {0xE0, 0xF8, 0xD0}, {0x88, 0xC0, 0x70},
                {0x34, 0x68, 0x56}, {0x08, 0x18, 0x20}
            };
            p->r = pal[s][0];
            p->g = pal[s][1];
            p->b = pal[s][2];
            p->a = 255;
        }
    return gb_screen;
}
