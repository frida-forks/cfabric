/* Auto-playing PONG cart for the CFabric x tigr hosts.
 *
 * Two AI paddles rally forever; the score is drawn with 3x5 rect "digits"
 * because tigrPrint() needs variadic function definitions (not supported yet).
 * Everything is integer and deterministic: the same number of frame() calls
 * always produces the same picture, so the hosts' framebuffer hashes match.
 *
 * Select it with:  ./tigr_cocoa --cart tigr_pong.c
 *                  ./tigr_sdl   --cart tigr_pong.c
 * or:              make demo-tigr-pong
 */
#include "tigr.h"
#include "tigr_bitmaps.c"
#include "tigr_utils.c"

#define W 320
#define H 240

#define PW 6      /* paddle width  */
#define PH 40     /* paddle height */
#define BR 3      /* ball half-size */
#define PLX 10    /* left paddle x  */
#define PRX (W - PLX - PW)

static Tigr *g_screen;

/* game state */
static int bx, by, bvx, bvy;
static int p1y, p2y;
static int s1, s2;
static int frame_no;

/* 3x5 glyph rows, flattened: CFabric can declare and initialise a 2-D array
 * (row-major, verified against clang) but `digit_rows[d][row]` indexing is not
 * supported yet, so index it by hand. */
static const unsigned char digit_rows[50] = {
    7, 5, 5, 5, 7,   2, 6, 2, 2, 7,   7, 1, 7, 4, 7,   7, 1, 7, 1, 7,
    5, 5, 7, 1, 1,   7, 4, 7, 1, 7,   7, 4, 7, 5, 7,   7, 1, 1, 1, 1,
    7, 5, 7, 5, 7,   7, 5, 7, 1, 7
};

static void draw_digit(int x, int y, int d, int scale, TPixel c) {
    if (d < 0 || d > 9) return;
    for (int row = 0; row < 5; row++) {
        unsigned bits = digit_rows[d * 5 + row];
        for (int col = 0; col < 3; col++) {
            if (bits & (4u >> col))
                tigrFill(g_screen, x + col * scale, y + row * scale, scale, scale, c);
        }
    }
}

static void draw_number(int x, int y, int v, int scale, TPixel c) {
    if (v >= 100) draw_digit(x, y, v / 100, scale, c);
    if (v >= 10)  draw_digit(x + 4 * scale, y, (v / 10) % 10, scale, c);
    draw_digit(x + 8 * scale, y, v % 10, scale, c);
}

static void serve(int dir) {
    bx = W / 2;
    by = H / 2;
    bvx = 2 * dir;
    bvy = (frame_no & 2) ? 1 : -1;
}

static void reset(void) {
    p1y = p2y = H / 2 - PH / 2;
    s1 = s2 = 0;
    frame_no = 0;
    serve(1);
}

/* Where will the ball cross `target_x`? Mirror the real physics (wall bounces),
 * which makes the AI look competent without any floating point. */
static int predict_y(int target_x, int wobble) {
    int x = bx, y = by, vx = bvx, vy = bvy;
    int guard = 0;
    while (guard++ < 2000) {
        if (vx > 0 ? (x >= target_x) : (x <= target_x)) break;
        x += vx;
        y += vy;
        if (y < BR)          { y = BR + (BR - y);           vy = -vy; }
        if (y > H - 1 - BR)  { y = (H - 1 - BR) * 2 - y;    vy = -vy; }
    }
    return y + wobble;
}

static void ai_paddle(int *py, int target, int speed) {
    int center = *py + PH / 2;
    if (target < center - 3)      *py -= speed;
    else if (target > center + 3) *py += speed;
    if (*py < 0) *py = 0;
    if (*py > H - PH) *py = H - PH;
}

static void step(void) {
    frame_no++;

    /* paddle AI: left reacts a little slower and with more error than right,
     * so the rally eventually breaks and the score changes */
    int wob_l = ((frame_no * 7) % 17) - 8;
    int wob_r = ((frame_no * 5) % 11) - 5;
    ai_paddle(&p1y, predict_y(PLX + PW + BR, wob_l), 3);
    ai_paddle(&p2y, predict_y(PRX - BR, wob_r), 4);

    /* ball */
    bx += bvx;
    by += bvy;
    if (by < BR)          { by = BR + (BR - by);           bvy = -bvy; }
    if (by > H - 1 - BR)  { by = (H - 1 - BR) * 2 - by;    bvy = -bvy; }

    /* left paddle */
    if (bvx < 0 && bx - BR <= PLX + PW && bx - BR >= PLX - BR &&
        by + BR >= p1y && by - BR <= p1y + PH) {
        bx = PLX + PW + BR;
        bvx = -bvx;
        bvy += (by - (p1y + PH / 2)) / 6;
        if (bvy > 4) bvy = 4;
        if (bvy < -4) bvy = -4;
    }
    /* right paddle */
    if (bvx > 0 && bx + BR >= PRX && bx + BR <= PRX + PW + BR &&
        by + BR >= p2y && by - BR <= p2y + PH) {
        bx = PRX - BR;
        bvx = -bvx;
        bvy += (by - (p2y + PH / 2)) / 6;
        if (bvy > 4) bvy = 4;
        if (bvy < -4) bvy = -4;
    }

    /* scoring */
    if (bx < -BR)      { s2++; serve(1); }
    if (bx > W + BR)   { s1++; serve(-1); }

    /* keep the rally from getting too fast */
    if (bvx > 5) bvx = 5;
    if (bvx < -5) bvx = -5;
}

Tigr *frame(unsigned tick) {
    if (!g_screen) g_screen = tigrBitmap(W, H);
    if (tick == 0) reset();
    step();

    /* court. NB: tigrFillRect() insets by 1px on every side (it fills inside a
     * 1px border), so thin shapes must use tigrFill() instead. */
    tigrClear(g_screen, tigrRGB(0x10, 0x14, 0x1c));
    for (int y = 0; y < H; y += 14)
        tigrFill(g_screen, W / 2 - 1, y, 2, 7, tigrRGB(50, 60, 78));
    tigrRect(g_screen, 0, 0, W, H, tigrRGB(60, 72, 92));

    /* paddles + ball */
    tigrFill(g_screen, PLX, p1y, PW, PH, tigrRGB(230, 230, 240));
    tigrFill(g_screen, PRX, p2y, PW, PH, tigrRGB(230, 230, 240));
    tigrFillCircle(g_screen, bx, by, BR, tigrRGB(255, 220, 70));

    /* score */
    draw_number(W / 2 - 40, 16, s1, 4, tigrRGB(120, 200, 255));
    draw_number(W / 2 + 16, 16, s2, 4, tigrRGB(255, 130, 130));

    return g_screen;
}
