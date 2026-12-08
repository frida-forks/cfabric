/* Native macOS host for the CFabric-linked Doom engine.
 *
 * Same shape as the Game Boy demo: a clang-compiled Cocoa host owns the window
 * and the keyboard; the cart (here: the whole Doom engine) is JIT-compiled and
 * linked by libcfabric.  Nothing here is a game port in the doomgeneric sense:
 * the engine's six DG_* hooks are host functions registered with
 * cf_add_symbol(), so the JIT'd code calls straight into AppKit-side code.
 *
 *   make doom-play DOOM_SRC=/path/to/doomgeneric
 *   ./doom_mac --doom /path/to/doomgeneric --iwad wads/doom1.wad
 *
 * Build (see the Makefile target):
 *   clang -O2 -fobjc-arc -Iinclude -I"$DOOM_SRC" -o doom_mac \
 *         examples/c/doom/doom_mac.m -L. -lcfabric -framework Cocoa \
 *         -Wl,-rpath,.
 */
#import <Cocoa/Cocoa.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "cfabric.h"
#include "doomkeys.h"
#include "doomdef.h"
#include "d_player.h"
#include "i_sound.h"

/* Provided by doom_audio.m, linked into the host binary. */
extern sound_module_t DG_sound_module;
extern music_module_t DG_music_module;
extern int   use_libsamplerate;
extern float libsamplerate_scale;
void doom_audio_bind(int (*getnum)(const char *), void *(*cache)(int, int), int (*len)(int));
void doom_audio_stats(long long *frames, long long *nonzero, int *peak);

#define RESX 640
#define RESY 400
#define WIN_SCALE 2

/* ------------------------------------------------------------------ */
/* Engine framebuffer: DG_ScreenBuffer is an engine global (uint32_t *).
 * The host reads it through the link symbol table, so no header coupling. */
static uint32_t **g_screenbuf_sym;
static player_t  *g_players;                 /* engine global, for --keytest */
static uint32_t  *g_pixels;                 /* RGBA bytes, top-down */

/* ------------------------------------------------------------------ */
/* Key queue (same contract as doomgeneric's SDL backend). */

#define KEYQUEUE_SIZE 64
static unsigned short g_keyq[KEYQUEUE_SIZE];
static unsigned int   g_keyq_w, g_keyq_r;

static void key_push(int pressed, int doom_key) {
    if (doom_key <= 0) return;
    unsigned short data = (unsigned short)((pressed ? 1u : 0u) << 8 | (unsigned char)doom_key);
    g_keyq[g_keyq_w] = data;
    g_keyq_w = (g_keyq_w + 1u) % KEYQUEUE_SIZE;
}

/* ------------------------------------------------------------------ */

@interface DoomView : NSView {
    CGImageRef _img;
    CGColorSpaceRef _cs;
    int _w, _h;
}
- (void)setFramePixels:(const void *)pix width:(int)w height:(int)h;
@end

@implementation DoomView
- (id)initWithFrame:(NSRect)r {
    if ((self = [super initWithFrame:r])) {
        _cs = CGColorSpaceCreateDeviceRGB();
        _img = NULL;
        _w = _h = 0;
    }
    return self;
}
- (void)dealloc {
    if (_img) CGImageRelease(_img);
    if (_cs) CGColorSpaceRelease(_cs);
}
- (BOOL)isOpaque { return YES; }
- (BOOL)acceptsFirstResponder { return YES; }

- (void)setFramePixels:(const void *)pix width:(int)w height:(int)h {
    if (_img) { CGImageRelease(_img); _img = NULL; }
    _w = w; _h = h;
    CGDataProviderRef src = CGDataProviderCreateWithData(NULL, pix, (size_t)w * h * 4, NULL);
    if (!src) return;
    /* R,G,B,A bytes in memory, exactly like the tigr host (verified there by
     * --dumpcolor); CGContextDrawImage puts row 0 at the top. */
    _img = CGImageCreate(w, h, 8, 32, (size_t)w * 4, _cs,
                         kCGBitmapByteOrder32Big | kCGImageAlphaNoneSkipLast,
                         src, NULL, false, kCGRenderingIntentDefault);
    CGDataProviderRelease(src);
    [self setNeedsDisplay:YES];
}

- (void)drawRect:(NSRect)dirty {
    CGContextRef ctx = [[NSGraphicsContext currentContext] CGContext];
    if (!ctx) return;
    if (!_img) {
        [[NSColor blackColor] setFill];
        NSRectFill(dirty);
        return;
    }
    CGContextSetInterpolationQuality(ctx, kCGInterpolationNone);
    CGContextDrawImage(ctx, self.bounds, _img);
}

/* macOS virtual key codes -> Doom keys, then printable characters. */
static int doom_key_from_event(NSEvent *e) {
    switch ([e keyCode]) {
    case 36: case 52: return KEY_ENTER;
    case 53:          return KEY_ESCAPE;
    case 49:          return KEY_USE;
    case 51:          return KEY_BACKSPACE;
    case 48:          return KEY_TAB;
    case 123:         return KEY_LEFTARROW;
    case 124:         return KEY_RIGHTARROW;
    case 125:         return KEY_DOWNARROW;
    case 126:         return KEY_UPARROW;
    case 56: case 60: return KEY_RSHIFT;
    case 59: case 62: return KEY_FIRE;       /* Ctrl */
    case 58: case 61: return KEY_LALT;       /* Alt */
    case 27:          return KEY_MINUS;
    case 24:          return KEY_EQUALS;
    case 122:         return KEY_F1;
    case 120:         return KEY_F2;
    case 99:          return KEY_F3;
    case 118:         return KEY_F4;
    case 96:          return KEY_F5;
    case 97:          return KEY_F6;
    case 98:          return KEY_F7;
    case 100:         return KEY_F8;
    case 101:         return KEY_F9;
    case 109:         return KEY_F10;
    case 103:         return KEY_F11;
    }
    NSString *s = [e charactersIgnoringModifiers];
    if (s.length) {
        unichar c = [s characterAtIndex:0];
        if (c >= 'A' && c <= 'Z') c = (unichar)(c - 'A' + 'a');
        if (c > 0 && c < 256) return (int)c;
    }
    return 0;
}

- (void)keyDown:(NSEvent *)e   { key_push(1, doom_key_from_event(e)); }
- (void)keyUp:(NSEvent *)e     { key_push(0, doom_key_from_event(e)); }
- (void)mouseDown:(NSEvent *)e { [self.window makeFirstResponder:self]; }

/* Modifier keys never produce keyDown:/keyUp: macOS reports them only as
 * flagsChanged:.  Without this, Ctrl (fire), Shift (run) and Alt (strafe)
 * did nothing -- the game saw no events at all. */
- (void)flagsChanged:(NSEvent *)e {
    static NSUInteger prev;
    NSUInteger f = [e modifierFlags];
    NSUInteger changed = f ^ prev;
    if (changed & NSEventModifierFlagControl)
        key_push((f & NSEventModifierFlagControl) != 0, KEY_FIRE);
    if (changed & NSEventModifierFlagShift)
        key_push((f & NSEventModifierFlagShift) != 0, KEY_RSHIFT);
    if (changed & NSEventModifierFlagOption)
        key_push((f & NSEventModifierFlagOption) != 0, KEY_LALT);
    prev = f;
    [super flagsChanged:e];
}
@end

/* ------------------------------------------------------------------ */
/* Host-side DG_* implementation, registered into the JIT before linking. */

static NSWindow   *g_win;
static DoomView   *g_view;
static int         g_quit;
static double      g_t0;

static void pump_events(void) {
    for (;;) {
        NSEvent *e = [NSApp nextEventMatchingMask:NSEventMaskAny
                                         untilDate:[NSDate distantPast]
                                            inMode:NSDefaultRunLoopMode
                                          dequeue:YES];
        if (!e) break;
        [NSApp sendEvent:e];
    }
}

void DG_Init(void) {
    if (!g_win) return;
    [g_win makeKeyAndOrderFront:nil];
    [g_win makeFirstResponder:g_view];
}

void DG_DrawFrame(void) {
    if (!g_screenbuf_sym) return;
    uint32_t *src = *g_screenbuf_sym;
    if (!src) return;
    if (!g_pixels) g_pixels = (uint32_t *)malloc((size_t)RESX * RESY * 4);
    if (!g_pixels) return;

    /* 0x00RRGGBB -> R,G,B,A bytes (the CGImage layout above). */
    unsigned char *d = (unsigned char *)g_pixels;
    for (int i = 0; i < RESX * RESY; i++) {
        uint32_t p = src[i];
        *d++ = (unsigned char)(p >> 16);
        *d++ = (unsigned char)(p >> 8);
        *d++ = (unsigned char)p;
        *d++ = 0xFF;
    }
    [g_view setFramePixels:g_pixels width:RESX height:RESY];
    [g_view display];
    pump_events();
}

void DG_SleepMs(uint32_t ms) {
    pump_events();
    if (ms) usleep(ms * 1000u);
    pump_events();
}

uint32_t DG_GetTicksMs(void) {
    double now = [NSDate timeIntervalSinceReferenceDate];
    return (uint32_t)((now - g_t0) * 1000.0);
}

int DG_GetKey(int *pressed, unsigned char *doomKey) {
    if (g_keyq_r == g_keyq_w) return 0;
    unsigned short data = g_keyq[g_keyq_r];
    g_keyq_r = (g_keyq_r + 1u) % KEYQUEUE_SIZE;
    *pressed = data >> 8;
    *doomKey = (unsigned char)(data & 0xFF);
    return 1;
}

void DG_SetWindowTitle(const char *title) {
    if (g_win && title) [g_win setTitle:[NSString stringWithUTF8String:title]];
}

/* --keytest: post the same flagsChanged event macOS sends for Ctrl, so the
 * whole path (NSApp -> view -> DG_GetKey -> engine) is exercised headlessly. */
static void post_modifier(NSUInteger flags, unsigned short code) {
    NSEvent *e = [NSEvent keyEventWithType:NSEventTypeFlagsChanged
                                  location:NSZeroPoint
                             modifierFlags:flags
                                 timestamp:[NSDate timeIntervalSinceReferenceDate]
                              windowNumber:[g_win windowNumber]
                                   context:nil
                                characters:@""
               charactersIgnoringModifiers:@""
                                 isARepeat:NO
                                   keyCode:code];
    [NSApp postEvent:e atStart:NO];
}

/* --shot: write the engine's last frame as a PPM, for automated checks. */
static int write_ppm(const char *path) {
    if (!g_screenbuf_sym || !*g_screenbuf_sym) return -1;
    uint32_t *src = *g_screenbuf_sym;
    FILE *fp = fopen(path, "wb");
    if (!fp) return -1;
    fprintf(fp, "P6\n%d %d\n255\n", RESX, RESY);
    for (int i = 0; i < RESX * RESY; i++) {
        unsigned char rgb[3] = { (unsigned char)(src[i] >> 16),
                                 (unsigned char)(src[i] >> 8),
                                 (unsigned char)src[i] };
        fwrite(rgb, 1, 3, fp);
    }
    fclose(fp);
    return 0;
}


/* ------------------------------------------------------------------ */
/* Translation-unit discovery: the same rule as tools/doom_link.py --
 * everything in Makefile.linuxvt's SRC_DOOM except platform backends. */

static int is_platform_backend(const char *name) {
    return strncmp(name, "doomgeneric_", 12) == 0 ||
           strncmp(name, "i_sdl", 5) == 0 ||
           strncmp(name, "i_allegro", 9) == 0 ||
           strncmp(name, "i_win", 5) == 0 ||
           strncmp(name, "i_xlib", 6) == 0;
}

static int collect_units(const char *dir, char paths[][1024], int max) {
    char mk[1024];
    snprintf(mk, sizeof(mk), "%s/Makefile.linuxvt", dir);
    FILE *f = fopen(mk, "r");
    if (!f) { fprintf(stderr, "doom_mac: cannot open %s\n", mk); return -1; }

    char line[65536];
    char *list = NULL;
    while (fgets(line, sizeof(line), f)) {
        if (strncmp(line, "SRC_DOOM", 8) == 0) {
            char *eq = strchr(line, '=');
            if (eq) { list = strdup(eq + 1); break; }
        }
    }
    fclose(f);
    if (!list) { fprintf(stderr, "doom_mac: no SRC_DOOM in %s\n", mk); return -1; }

    int n = 0;
    for (char *tok = strtok(list, " \t\r\n"); tok && n < max;
         tok = strtok(NULL, " \t\r\n")) {
        size_t len = strlen(tok);
        if (len < 3 || strcmp(tok + len - 2, ".o") != 0) continue;
        tok[len - 2] = '\0';
        char base[256];
        snprintf(base, sizeof(base), "%s.c", tok);
        if (is_platform_backend(base)) continue;
        snprintf(paths[n], 1024, "%s/%s", dir, base);
        FILE *tf = fopen(paths[n], "r");
        if (!tf) continue;
        fclose(tf);
        n++;
    }
    free(list);
    return n;
}

/* ------------------------------------------------------------------ */

int main(int argc, char **argv) {
    const char *doom_dir = NULL;
    const char *iwad = NULL;
    const char *shot = NULL;
    long frames = 0;
    int keytest = 0;
    char *engine_args[64];
    int n_engine = 0;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--doom") == 0 && i + 1 < argc) {
            doom_dir = argv[++i];
        } else if (strcmp(argv[i], "--iwad") == 0 && i + 1 < argc) {
            iwad = argv[++i];
        } else if (strcmp(argv[i], "--frames") == 0 && i + 1 < argc) {
            frames = atol(argv[++i]);
        } else if (strcmp(argv[i], "--shot") == 0 && i + 1 < argc) {
            shot = argv[++i];
        } else if (strcmp(argv[i], "--keytest") == 0) {
            keytest = 1;
        } else if (n_engine < 63) {
            engine_args[n_engine++] = argv[i];
        }
    }
    if (!doom_dir) {
        fprintf(stderr, "usage: doom_mac --doom <dir> [--iwad <wad>] [--frames N] [--shot f.ppm] [doom args]\n");
        return 2;
    }

    static char paths[128][1024];
    int n_units = collect_units(doom_dir, paths, 128);
    if (n_units <= 0) { fprintf(stderr, "doom_mac: no translation units found\n"); return 2; }

    /* cf_link_files wants an array of pointers, not a 2-D char array. */
    const char *pathp[128];
    for (int i = 0; i < n_units; i++) pathp[i] = paths[i];

    @autoreleasepool {
        [NSApplication sharedApplication];
        [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
        [NSApp activateIgnoringOtherApps:YES];

        NSRect content = NSMakeRect(0, 0, RESX * WIN_SCALE, RESY * WIN_SCALE);
        [NSApp finishLaunching];
        g_win = [[NSWindow alloc] initWithContentRect:content
                                           styleMask:(NSWindowStyleMaskTitled |
                                                      NSWindowStyleMaskClosable |
                                                      NSWindowStyleMaskMiniaturizable)
                                             backing:NSBackingStoreBuffered
                                               defer:NO];
        [g_win setTitle:@"CFabric x Doom"];
        [g_win center];
        g_view = [[DoomView alloc] initWithFrame:content];
        [g_win setContentView:g_view];
        [g_win makeKeyAndOrderFront:nil];
        [g_win makeFirstResponder:g_view];

        /* The engine's platform hooks are host functions. */
        cf_add_symbol("DG_Init",           (void *)DG_Init);
        cf_add_symbol("DG_DrawFrame",      (void *)DG_DrawFrame);
        cf_add_symbol("DG_SleepMs",        (void *)DG_SleepMs);
        cf_add_symbol("DG_GetTicksMs",     (void *)DG_GetTicksMs);
        cf_add_symbol("DG_GetKey",         (void *)DG_GetKey);
        cf_add_symbol("DG_SetWindowTitle", (void *)DG_SetWindowTitle);
        cf_add_symbol("DG_sound_module",      (void *)&DG_sound_module);
        cf_add_symbol("DG_music_module",      (void *)&DG_music_module);
        cf_add_symbol("use_libsamplerate",    (void *)&use_libsamplerate);
        cf_add_symbol("libsamplerate_scale",  (void *)&libsamplerate_scale);

        const char *inc[] = { doom_dir };
        const char *defs[] = { "NORMALUNIX", "LINUX", "FEATURE_SOUND" };
        fprintf(stderr, "doom_mac: linking %d translation units...\n", n_units);
        if (cf_link_files(pathp, n_units, inc, 1, defs, 3, 0) != 0) {
            fprintf(stderr, "%s\n", cf_last_error());
            return 1;
        }
        fprintf(stderr, "doom_mac: linked %u B code, %u B data, %u relocations\n",
                cf_link_code_size(), cf_link_data_size(), cf_link_relocation_count());

        g_screenbuf_sym = (uint32_t **)cf_link_get_fn("DG_ScreenBuffer");
        g_players = (player_t *)cf_link_get_fn("players");
        doom_audio_bind((int (*)(const char *))cf_link_get_fn("W_GetNumForName"),
                        (void *(*)(int, int))cf_link_get_fn("W_CacheLumpNum"),
                        (int (*)(int))cf_link_get_fn("W_LumpLength"));
        if (!g_screenbuf_sym) {
            fprintf(stderr, "doom_mac: DG_ScreenBuffer not found\n");
            return 1;
        }

        void (*create)(int, char **) = (void (*)(int, char **))cf_link_get_fn("doomgeneric_Create");
        void (*tick)(void) = (void (*)(void))cf_link_get_fn("doomgeneric_Tick");
        if (!create || !tick) {
            fprintf(stderr, "doom_mac: doomgeneric_Create/Tick not found\n");
            return 1;
        }

        /* argv for the engine: program name, -iwad, then the caller's flags. */
        char *eargv[80];
        int eargc = 0;
        eargv[eargc++] = (char *)"doom";
        if (iwad) { eargv[eargc++] = (char *)"-iwad"; eargv[eargc++] = (char *)iwad; }
        for (int i = 0; i < n_engine && eargc < 78; i++) eargv[eargc++] = engine_args[i];
        eargv[eargc] = NULL;

        g_t0 = [NSDate timeIntervalSinceReferenceDate];
        create(eargc, eargv);          /* engine init, up to one tick */

        long n = 0;
        int  ammo_before = -1, kt_ok = 0;
        while (!g_quit) {
            tick();
            pump_events();

            if (keytest) {
                if (n == 20 && g_players) {
                    ammo_before = g_players[0].ammo[am_clip];
                    post_modifier(NSEventModifierFlagControl, 59);   /* Ctrl down */
                    fprintf(stderr, "doom_mac: keytest Ctrl down, ammo=%d\n", ammo_before);
                } else if (n == 60 && g_players) {
                    int after = g_players[0].ammo[am_clip];
                    post_modifier(0, 59);                            /* Ctrl up */
                    kt_ok = (ammo_before >= 0 && after < ammo_before);
                    fprintf(stderr, "doom_mac: keytest Ctrl up, ammo=%d -> %d: %s\n",
                            ammo_before, after, kt_ok ? "FIRED" : "NO FIRE");
                    break;
                }
            }

            if (frames && ++n >= frames) break;
            if (keytest) n++;
        }
        {
            long long af = 0, an = 0;
            int ap = 0;
            doom_audio_stats(&af, &an, &ap);
            fprintf(stderr, "doom_audio: mixed %lld frames, %lld non-silent samples, peak=%d\n",
                    af, an, ap);
        }
        if (keytest) return kt_ok ? 0 : 1;
        if (shot) {
            if (write_ppm(shot) == 0) fprintf(stderr, "doom_mac: wrote %s\n", shot);
            else fprintf(stderr, "doom_mac: could not write %s\n", shot);
        }
    }
    return 0;
}
