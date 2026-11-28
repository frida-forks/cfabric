/* macOS host for a CFabric-compiled TIGR cart — Cocoa only, no SDL, no GL.
 *
 * The cart (examples/tigr/tigr_cart.c) is JIT-compiled by CFabric and draws into
 * a Tigr framebuffer; this Objective-C host owns the window, the 60 Hz timer and
 * the presentation, and touches nothing but AppKit + CoreGraphics + ImageIO —
 * all system frameworks.
 *
 * Build (see `make demo-tigr-cocoa`):
 *   clang -O2 -fobjc-arc -Iinclude -Iexamples/tigr \
 *         -DTIGR_DIR='"<abs>/examples/tigr"' -o tigr_cocoa examples/tigr/tigr_cocoa.m \
 *         -L. -lcfabric -framework Cocoa -Wl,-rpath,<abs>
 *
 * Run:
 *   ./tigr_cocoa            # window, 60 fps, ESC or Cmd-Q quits
 *   ./tigr_cocoa 3          # headless: render 3 frames, print a hash, exit
 */
#import <Cocoa/Cocoa.h>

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
    _img = CGImageCreate(w, h, 8, 32, (size_t)w * 4, _cs,
                         kCGBitmapByteOrder32Little | kCGImageAlphaNoneSkipFirst,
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
    CGContextSetInterpolationQuality(ctx, kCGInterpolationNone);   /* crisp pixels */
    /* NSView is bottom-left origin; our bitmap is top-down. */
    CGContextSaveGState(ctx);
    CGContextTranslateCTM(ctx, 0, self.bounds.size.height);
    CGContextScaleCTM(ctx, 1, -1);
    CGContextDrawImage(ctx, self.bounds, _img);
    CGContextRestoreGState(ctx);
}

- (void)keyDown:(NSEvent *)e {
    NSString *s = [e charactersIgnoringModifiers];
    if (s.length && ([s characterAtIndex:0] == 27 /* ESC */)) [NSApp terminate:nil];
}

@end

/* ------------------------------------------------------------------ */

@interface TigrApp : NSObject <NSApplicationDelegate>
@property (strong) NSWindow *win;
@property (strong) TigrView *view;
@property (assign) NSUInteger tick;
@end

@implementation TigrApp

- (void)tick:(NSTimer *)t {
    if (!g_frame) return;
    Tigr *screen = g_frame((unsigned)(self.tick++));
    if (!screen) return;
    [self.view setFramePixels:screen->pix width:screen->w height:screen->h];
}

- (void)applicationDidFinishLaunching:(NSNotification *)n {
    int W = 320, H = 240, scale = 3;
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

    [NSTimer scheduledTimerWithTimeInterval:1.0 / 60.0
                                     target:self
                                   selector:@selector(tick:)
                                   userInfo:nil
                                    repeats:YES];
}

- (BOOL)applicationShouldTerminateAfterLastWindowClosed:(NSApplication *)a { return YES; }

@end

/* ------------------------------------------------------------------ */

int main(int argc, char **argv) {
    int max_frames = (argc > 1) ? atoi(argv[1]) : 0;

    g_frame = (frame_fn)tigr_build_cart(TIGR_DIR);
    if (!g_frame) return 1;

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
