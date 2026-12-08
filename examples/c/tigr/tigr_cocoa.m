/* macOS host for a CFabric-compiled TIGR cart — Cocoa only, no SDL, no GL.
 *
 * The cart (examples/c/tigr/tigr_cart.c) is JIT-compiled by CFabric and draws into
 * a Tigr framebuffer; this Objective-C host owns the window, the 60 Hz timer and
 * the presentation, and touches nothing but AppKit + CoreGraphics + ImageIO —
 * all system frameworks.
 *
 * Build (see `make demo-tigr-cocoa`):
 *   clang -O2 -fobjc-arc -Iinclude -Iexamples/c/tigr \
 *         -DTIGR_DIR='"<abs>/examples/c/tigr"' -o tigr_cocoa examples/c/tigr/tigr_cocoa.m \
 *         -L. -lcfabric -framework Cocoa -Wl,-rpath,<abs>
 *
 * Run:
 *   ./tigr_cocoa                       # window, 60 fps, ESC or Cmd-Q quits
 *   ./tigr_cocoa 3                     # headless: 3 frames, print a hash, exit
 *   ./tigr_cocoa --cart tigr_pong.c    # auto-playing Pong instead of the shapes
 */
#import <Cocoa/Cocoa.h>
#import <ImageIO/ImageIO.h>
#import <AudioToolbox/AudioToolbox.h>
#include <stdatomic.h>

#include "tigr_host.h"

#define TIGR_HEADLESS
#include "tigr.h"

typedef Tigr *(*frame_fn)(unsigned);

static frame_fn g_frame = NULL;

/* ------------------------------------------------------------------ */

@interface TigrView : NSView {
    CGImageRef _img;
    CGColorSpaceRef _cs;
    int _w, _h;
}
- (void)setFramePixels:(const void *)pix width:(int)w height:(int)h;
@end

@implementation TigrView
- (id)initWithFrame:(NSRect)r {
    if ((self = [super initWithFrame:r])) {
        _cs = CGColorSpaceCreateDeviceRGB();
        _w = _h = 0;
        _img = NULL;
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
    /* tigr's TPixel is 4 bytes: r,g,b,a in memory -> 32-bit BGRA little-endian. */
    CGDataProviderRef src = CGDataProviderCreateWithData(NULL, pix, (size_t)w * h * 4, NULL);
    if (!src) return;
    /* tigr's TPixel is four bytes R,G,B,A. With big-endian 32-bit components and
     * alpha skipped in the *last* byte, CoreGraphics reads exactly that layout.
     * (32Little/AlphaNoneSkipFirst swaps R and B - verified by --dumpcolor.) */
    _img = CGImageCreate(w, h, 8, 32, (size_t)w * 4, _cs,
                         kCGBitmapByteOrder32Big | kCGImageAlphaNoneSkipLast,
                         src, NULL, false, kCGRenderingIntentDefault);
    CGDataProviderRelease(src);
    [self setNeedsDisplay:YES];
}

/* Draw a top-down framebuffer image into `rect`.
 *
 * CGContextDrawImage() maps image row 0 to the *top* of the destination rect, so
 * a top-down buffer (tigr's TPixel rows are y=0 first, exactly like the SDL
 * host's SDL_UpdateTexture) must NOT be flipped. Adding a flip here inverts the
 * picture relative to the SDL window — verified by the --orient self-test. */
static void tigr_draw_image(CGContextRef ctx, CGRect rect, CGImageRef img) {
    CGContextSetInterpolationQuality(ctx, kCGInterpolationNone);   /* crisp pixels */
    CGContextDrawImage(ctx, rect, img);
}

- (void)drawRect:(NSRect)dirty {
    CGContextRef ctx = [[NSGraphicsContext currentContext] CGContext];
    if (!ctx) return;
    if (!_img) {
        [[NSColor blackColor] setFill];
        NSRectFill(dirty);
        return;
    }
    tigr_draw_image(ctx, self.bounds, _img);
}

void host_key_set(int key, int down);
static int host_tigr_key_from_event(NSEvent *e);

- (void)mouseDown:(NSEvent *)e { [self.window makeFirstResponder:self]; }

- (void)keyDown:(NSEvent *)e {
    NSString *s = [e charactersIgnoringModifiers];
    if (s.length && ([s characterAtIndex:0] == 27 /* ESC */)) [NSApp terminate:nil];
    host_key_set(host_tigr_key_from_event(e), 1);
}

- (void)keyUp:(NSEvent *)e {
    host_key_set(host_tigr_key_from_event(e), 0);
}

@end

/* ------------------------------------------------------------------ */
/* Keyboard state, exposed to JIT'd carts via tigrKeyDown/tigrKeyHeld. These
 * are host-side functions: the cart calls them through the FFI, and they are
 * registered into the JIT with cf_add_symbol before compilation. 256 tigr
 * keys (ASCII for characters, TK_* enumerators for specials). */
static int g_kdown[256], g_kprev[256];
static int g_keytest;                     /* --keytest: inject synthetic keys */

void host_key_set(int key, int down) {
    static int debug = -1;
    if (debug < 0) debug = getenv("GB_KEY_DEBUG") != NULL;
    if (debug && key > 0)
        fprintf(stderr, "key %d (%c) %s\n", key,
                (key >= 32 && key < 127) ? key : '?', down ? "down" : "up");
    if (key > 0 && key < 256) g_kdown[key] = down != 0;
}
static void host_keys_frame(void) { memcpy(g_kprev, g_kdown, sizeof(g_kprev)); }

/* Mac virtual-key codes -> tigr keys; characters fall through as ASCII. */
static int host_tigr_key_from_event(NSEvent *e) {
    NSString *s = [e charactersIgnoringModifiers];
    switch ([e keyCode]) {
    case 36: case 52: return  TK_RETURN;    /* Return / keypad Enter */
    case 49:          return  TK_SPACE;
    case 51:          return  TK_BACKSPACE;
    case 48:          return  TK_TAB;
    case 53:          return  TK_ESCAPE;
    case 123:         return  TK_LEFT;
    case 124:         return  TK_RIGHT;
    case 125:         return  TK_DOWN;    /* kVK_DownArrow */
    case 126:         return  TK_UP;      /* kVK_UpArrow */
    case 54:          return  0;            /* compose/menu key: unmapped */
    case 56: case 60: return  TK_SHIFT;
    case 59: case 62: return  TK_CONTROL;
    case 58: case 61: return  TK_ALT;
    }
    if (s.length) {
        unichar c = [s characterAtIndex:0];
        if (c > 0 && c < 256) return (int)c;   /* letters, digits, punctuation */
    }
    return 0;
}

int tigrKeyHeld(Tigr *bmp, int key) {
    (void)bmp;
    if (key <= 0 || key >= 256) return 0;
    return g_kdown[key];
}
int tigrKeyDown(Tigr *bmp, int key) {
    (void)bmp;
    if (key <= 0 || key >= 256) return 0;
    return g_kdown[key] && !g_kprev[key];
}

void host_audio_push(const int16_t *buf, int frames);

static int tigr_build_cart_register_keys(void) {
    if (cf_add_symbol("tigrKeyHeld", (void *)tigrKeyHeld) != 0) return -1;
    if (cf_add_symbol("tigrKeyDown", (void *)tigrKeyDown) != 0) return -1;
    if (cf_add_symbol("host_audio_push", (void *)host_audio_push) != 0) return -1;
    return 0;
}

/* ------------------------------------------------------------------ */
/* Audio: the cart mixes the emulated APU into a small lock-free ring and
 * calls host_audio_push() once per frame. An AudioQueue pulls 1024-frame
 * blocks on its own thread. All buffers are static; the CFabric cart only
 * sees the symbol, never these types. */

#define HA_RING_FRAMES 16384u            /* power of two, interleaved stereo */
#define HA_QBUF_FRAMES 1024

static int16_t ha_ring[HA_RING_FRAMES * 2];
static _Atomic uint32_t ha_w, ha_r;
static AudioQueueRef ha_q;
static AudioQueueBufferRef ha_bufs[3];
static int ha_started;

static void ha_fill(AudioQueueBufferRef b) {
    int16_t *dst = (int16_t *)b->mAudioData;
    int frames = (int)(b->mAudioDataBytesCapacity / 4);
    uint32_t r = atomic_load_explicit(&ha_r, memory_order_relaxed);
    uint32_t w = atomic_load_explicit(&ha_w, memory_order_acquire);
    int i;
    for (i = 0; i < frames; i++) {
        if (r != w) {
            uint32_t idx = (r & (HA_RING_FRAMES - 1u)) * 2u;
            dst[i * 2]     = ha_ring[idx];
            dst[i * 2 + 1] = ha_ring[idx + 1];
            r++;
        } else {
            dst[i * 2] = 0;
            dst[i * 2 + 1] = 0;
        }
    }
    atomic_store_explicit(&ha_r, r, memory_order_release);
    b->mAudioDataByteSize = (UInt32)(frames * 4);
    AudioQueueEnqueueBuffer(ha_q, b, 0, NULL);
}

static void ha_callback(void *ud, AudioQueueRef q, AudioQueueBufferRef b) {
    (void)ud; (void)q;
    ha_fill(b);
}

/* Called from the JIT'd cart once per emulated frame. */
void host_audio_push(const int16_t *buf, int frames) {
    static int dbg = -1;
    static unsigned long long dbg_hash;
    static unsigned ha_dbg_calls;
    int i;
    if (dbg < 0) {
        dbg = getenv("GB_AUDIO_DEBUG") != NULL;
        dbg_hash = 0xcbf29ce484222325ULL;
    }
    if (dbg) {
        /* Proves the JIT -> host call carries the right samples: the hash is
         * the same FNV-1a stream the core reports via gb_cli --audio-hash. */
        for (i = 0; i < frames; i++) {
            dbg_hash ^= (uint16_t)buf[i * 2];     dbg_hash *= 0x100000001b3ULL;
            dbg_hash ^= (uint16_t)buf[i * 2 + 1]; dbg_hash *= 0x100000001b3ULL;
        }
        if (++ha_dbg_calls % 60 == 0)
            printf("audio-cart frames=%u hash=0x%016llx\n",
                   ha_dbg_calls, dbg_hash);
    }
    if (!ha_started) return;
    for (i = 0; i < frames; i++) {
        uint32_t w = atomic_load_explicit(&ha_w, memory_order_relaxed);
        uint32_t r = atomic_load_explicit(&ha_r, memory_order_acquire);
        if (w - r >= HA_RING_FRAMES)          /* full: drop this new sample */
            continue;
        {
            uint32_t idx = (w & (HA_RING_FRAMES - 1u)) * 2u;
            ha_ring[idx]     = buf[i * 2];
            ha_ring[idx + 1] = buf[i * 2 + 1];
        }
        atomic_store_explicit(&ha_w, w + 1, memory_order_release);
    }
}

static int host_audio_start(void) {
    AudioStreamBasicDescription fmt;
    int i;
    if (ha_started) return 0;
    memset(&fmt, 0, sizeof fmt);
    fmt.mSampleRate = 44100.0;
    fmt.mFormatID = kAudioFormatLinearPCM;
    fmt.mFormatFlags = kAudioFormatFlagIsSignedInteger | kAudioFormatFlagIsPacked;
    fmt.mBytesPerPacket = 4;
    fmt.mFramesPerPacket = 1;
    fmt.mBytesPerFrame = 4;
    fmt.mChannelsPerFrame = 2;
    fmt.mBitsPerChannel = 16;
    if (AudioQueueNewOutput(&fmt, ha_callback, NULL, NULL, NULL, 0, &ha_q) != noErr)
        return -1;
    for (i = 0; i < 3; i++) {
        if (AudioQueueAllocateBuffer(ha_q, HA_QBUF_FRAMES * 4, &ha_bufs[i]) != noErr)
            return -1;
        ha_fill(ha_bufs[i]);                  /* pre-fill with silence */
    }
    ha_started = 1;
    if (AudioQueueStart(ha_q, NULL) != noErr) return -1;
    return 0;
}


/* ------------------------------------------------------------------ */

@interface TigrApp : NSObject <NSApplicationDelegate>
@property (strong) NSWindow *win;
@property (strong) TigrView *view;
@property (assign) NSUInteger tick;
@property (assign) NSTimeInterval lastTick;
@end

@implementation TigrApp

- (void)injectKey:(unsigned short)code down:(BOOL)down {
    char ch = (code == 88) ? 'x' : (code == 90) ? 'z' : '\r';
    NSString *chars = [NSString stringWithFormat:@"%c", ch];
    NSEvent *e = [NSEvent keyEventWithType:(down ? NSEventTypeKeyDown : NSEventTypeKeyUp)
                                  location:NSZeroPoint
                             modifierFlags:0
                                 timestamp:[NSDate timeIntervalSinceReferenceDate]
                              windowNumber:[self.win windowNumber]
                                   context:nil
                                characters:chars
               charactersIgnoringModifiers:chars
                                 isARepeat:NO
                                   keyCode:code];
    [NSApp postEvent:e atStart:NO];
}

- (void)tick:(NSTimer *)t {
    if (!g_frame) return;
    if (g_keytest) {
        unsigned tick = (unsigned)self.tick;
        /* A-button taps to page through the instructions, exactly like the
         * headless proof (press every 120 frames, 4-frame edges). */
        if (tick >= 700 && tick < 1300 && tick % 40 == 0) [self injectKey:88 down:YES];   /* X = A taps */
        if (tick >= 700 && tick < 1300 && tick % 40 == 4) [self injectKey:88 down:NO];
        /* then roll right for a while */
        if (tick == 1400) [self injectKey:124 down:YES];                    /* Right */
        if (tick == 1560) [self injectKey:124 down:NO];
    }
    NSTimeInterval t0 = [NSDate timeIntervalSinceReferenceDate];
    Tigr *screen = g_frame((unsigned)(self.tick++));
    NSTimeInterval cost = [NSDate timeIntervalSinceReferenceDate] - t0;
    if (!screen) return;
    host_keys_frame();
    [self.view setFramePixels:screen->pix width:screen->w height:screen->h];

    /* Live readout: fps is what the display achieves, "render" is what the
     * CFabric-compiled cart actually costs per frame. Showing both is how you
     * can tell a 60 fps budget from a 60 fps ceiling. */
    NSTimeInterval now = [NSDate timeIntervalSinceReferenceDate];
    NSTimeInterval dt = now - self.lastTick;
    self.lastTick = now;
    if (self.tick > 20 && dt > 0.0 && dt < 1.0 && (self.tick & 15) == 0) {
        [self.win setTitle:[NSString stringWithFormat:@"CFabric x tigr — %.1f fps, %.1f ms render",
                                                      1.0 / dt, cost * 1000.0]];
    }
}

- (void)applicationDidFinishLaunching:(NSNotification *)n {
    /* Size the window from what the cart actually rendered: the Juggler is
     * 320x200, Pong is 320x240, and neither should be letterboxed. */
    Tigr *first = g_frame ? g_frame(0) : NULL;
    int W = first ? first->w : 320, H = first ? first->h : 240, scale = 3;
    NSRect content = NSMakeRect(0, 0, W * scale, H * scale);
    self.win = [[NSWindow alloc]
        initWithContentRect:content
                  styleMask:(NSWindowStyleMaskTitled | NSWindowStyleMaskClosable |
                             NSWindowStyleMaskMiniaturizable)
                    backing:NSBackingStoreBuffered
                      defer:NO];
    [self.win setTitle:@"CFabric x tigr (Cocoa)"];
    [self.win center];

    self.view = [[TigrView alloc] initWithFrame:content];
    [self.win setContentView:self.view];
    [self.win makeKeyAndOrderFront:nil];
    [self.win makeFirstResponder:self.view];
    [NSApp activateIgnoringOtherApps:YES];

    self.tick = 1;                            /* frame 0 is already on screen */
    self.lastTick = [NSDate timeIntervalSinceReferenceDate];
    if (first) [self.view setFramePixels:first->pix width:first->w height:first->h];
    if (host_audio_start() != 0)
        fprintf(stderr, "audio: AudioQueue unavailable; running video only\n");

    /* 59.7275 Hz is the DMG's real frame rate. Matching it here keeps audio
     * production and consumption in step instead of slowly filling the ring. */
    [NSTimer scheduledTimerWithTimeInterval:1.0 / 59.7275
                                     target:self
                                   selector:@selector(tick:)
                                   userInfo:nil
                                    repeats:YES];
}

- (BOOL)applicationShouldTerminateAfterLastWindowClosed:(NSApplication *)a { return YES; }

@end

/* ------------------------------------------------------------------ */

/* Headless orientation check: render one cart frame, then draw it through the
 * exact same transform drawRect: uses into an offscreen bitmap and compare the
 * row order with the source. Catches Y-flip regressions (SDL and Cocoa must
 * present the same picture). */
static int orientation_selftest(void) {
    Tigr *t = g_frame(0);
    if (!t) { fprintf(stderr, "frame() returned NULL\n"); return 1; }
    int w = t->w, h = t->h;
    CGColorSpaceRef cs = CGColorSpaceCreateDeviceRGB();
    CGDataProviderRef prov = CGDataProviderCreateWithData(NULL, t->pix, (size_t)w * h * 4, NULL);
    CGImageRef img = CGImageCreate(w, h, 8, 32, (size_t)w * 4, cs,
                                   kCGBitmapByteOrder32Big | kCGImageAlphaNoneSkipLast,
                                   prov, NULL, false, kCGRenderingIntentDefault);
    unsigned char *dst = (unsigned char *)calloc((size_t)w * h * 4, 1);
    CGContextRef ctx = CGBitmapContextCreate(dst, w, h, 8, (size_t)w * 4, cs,
                                             kCGBitmapByteOrder32Big | kCGImageAlphaNoneSkipLast);
    if (!img || !ctx) return 1;
    tigr_draw_image(ctx, CGRectMake(0, 0, w, h), img);

    int rows_ok = 0;
    for (int y = 0; y < h; y++) {
        const unsigned char *a = (const unsigned char *)t->pix + (size_t)y * w * 4;
        const unsigned char *b = dst + (size_t)y * w * 4;
        if (memcmp(a, b, (size_t)w * 4) == 0) rows_ok++;
    }
    printf("tigr_cocoa orient %dx%d rows_matching=%d/%d %s\n",
           w, h, rows_ok, h, rows_ok == h ? "upright" : "INVERTED");
    CGContextRelease(ctx); CGImageRelease(img); CGDataProviderRelease(prov); CGColorSpaceRelease(cs);
    free(dst);
    return (rows_ok == h) ? 0 : 1;
}

/* Colour-channel check: encode a pixel with the same CGImage layout the view
 * uses and write it as a PNG. PNG byte order is defined by the file format, so
 * decoding it (in the test) is an independent oracle for R/B ordering. */
static int dumpcolor(const char *path) {
    unsigned char px[4] = {200, 40, 40, 255};   /* R,G,B,A exactly as tigr stores it */
    CGColorSpaceRef cs = CGColorSpaceCreateDeviceRGB();
    CGDataProviderRef prov = CGDataProviderCreateWithData(NULL, px, 4, NULL);
    CGImageRef img = CGImageCreate(1, 1, 8, 32, 4, cs,
                                   kCGBitmapByteOrder32Big | kCGImageAlphaNoneSkipLast,
                                   prov, NULL, false, kCGRenderingIntentDefault);
    NSURL *url = [NSURL fileURLWithPath:[NSString stringWithUTF8String:path]];
    CGImageDestinationRef dst = CGImageDestinationCreateWithURL((__bridge CFURLRef)url,
                                                               CFSTR("public.png"), 1, NULL);
    int ok = 0;
    if (dst) {
        CGImageDestinationAddImage(dst, img, NULL);
        ok = CGImageDestinationFinalize(dst) ? 1 : 0;
        CFRelease(dst);
    }
    CGImageRelease(img); CGDataProviderRelease(prov); CGColorSpaceRelease(cs);
    printf("tigr_cocoa dumpcolor %s %s\n", path, ok ? "ok" : "failed");
    return ok ? 0 : 1;
}

int main(int argc, char **argv) {
    int max_frames = (argc > 1) ? atoi(argv[1]) : 0;
    int do_orient  = (argc > 1) && strcmp(argv[1], "--orient") == 0;
    int do_color   = (argc > 2) && strcmp(argv[1], "--dumpcolor") == 0;
    const char *cart = NULL;
    const char *extra[TIGR_MAX_EXTRA];
    const char *defs[TIGR_MAX_DEFINES];
    int n_extra = 0, n_defs = 0;
    struct tigr_build_opts opts;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--cart") == 0 && i + 1 < argc) {
            cart = argv[++i];
        } else if (strcmp(argv[i], "--keytest") == 0) {
            g_keytest = 1;
        } else if (strcmp(argv[i], "--include") == 0 && i + 1 < argc) {
            if (n_extra < TIGR_MAX_EXTRA) extra[n_extra++] = argv[++i];
        } else if (strcmp(argv[i], "--define") == 0 && i + 1 < argc) {
            if (n_defs < TIGR_MAX_DEFINES) defs[n_defs++] = argv[++i];
        }
    }
    opts.dir = TIGR_DIR; opts.cart = cart;
    opts.extra = extra; opts.n_extra = n_extra;
    opts.defines = defs; opts.n_defines = n_defs;

    if (tigr_build_cart_register_keys() != 0) {
        fprintf(stderr, "cannot register keyboard symbols\n");
        return 1;
    }
    g_frame = (frame_fn)tigr_build_cart_opts(&opts);
    if (!g_frame) return 1;

    if (do_orient) return orientation_selftest();
    if (do_color)  return dumpcolor(argv[2]);

    if (max_frames > 0) {
        /* Headless: no NSApplication at all (works over SSH / in tests). */
        Tigr *t = NULL;
        for (int i = 0; i < max_frames; i++) t = g_frame((unsigned)i);
        if (!t) { fprintf(stderr, "frame() returned NULL\n"); return 1; }
        unsigned long long h = 0xcbf29ce484222325ULL;
        for (int i = 0; i < t->w * t->h; i++) {
            unsigned v = *(unsigned *)&t->pix[i];
            h ^= v; h *= 0x100000001b3ULL;
        }
        printf("tigr_cocoa headless frames=%d %dx%d hash=0x%016llx\n",
               max_frames, t->w, t->h, h);
        return 0;
    }

    @autoreleasepool {
        [NSApplication sharedApplication];
        [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
        TigrApp *app = [[TigrApp alloc] init];
        [NSApp setDelegate:app];
        [NSApp run];
    }
    return 0;
}
