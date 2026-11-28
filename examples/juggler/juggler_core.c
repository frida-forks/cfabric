/* ============================================================================
 * JUGGLER_CORE.C — scene state, the juggling motion, and the pixel pump.
 *
 * Shared by the headless CLI (juggler_cli.c, used by the tests and benchmarks)
 * and the tigr cart (juggler_cart.c, used by the Cocoa/SDL window). Keeping the
 * render loop in one place is what makes the two agree bit for bit.
 * ========================================================================== */
#ifndef JUGGLER_CORE_C
#define JUGGLER_CORE_C

#define JUG_W 320
#define JUG_H 200
#define JUG_MAX_SPHERES 512
#define JUG_MAX_LAMPS   8

/* One throw every JUG_PERIOD/3 frames. At 60 Hz a 90-frame cycle is 1.5 s, i.e.
 * a new ball every 0.5 s and each ball airborne for two thirds of its cycle —
 * the classic 3-ball cascade ratio (flight = 2 x throw interval). */
#define JUG_PERIOD 90
/* Two throw heights, as the original's path shows: the ball crosses under the
 * head to the other hand, then returns over the head. The low pass tops out just
 * below the chin (head centre z = 6.1, radius 0.5); the high pass clears it. */
#define JUG_APEX_LOW  0.12   /* tops out just under the chin (ball top < 5.6) */
#define JUG_APEX_HIGH 3.00
#define JUG_PI     3.14159265358979323846

/* The two arms are interpolated sphere chains in the .dat, so they can be swung
 * as rigid bodies about the shoulder: the hand rides up for the throw and drops
 * to catch. That is what makes this a juggler rather than three balls floating
 * past a statue.
 *
 * Layout notes: CFabric does not support `m[i][j]` yet, so every 2-D table here
 * is flattened by hand. */
#define JUG_ARM_MAX   64
#define JUG_ARM_ANGLE 0.30      /* radians at the top of the swing */

static struct rt_sphere   jug_spheres[JUG_MAX_SPHERES];
static struct rt_lamp     jug_lamps[JUG_MAX_LAMPS];
static struct rt_world    jug_world;
static struct rt_observer jug_obs;

/* The chrome balls are the MIRROR spheres; remember where Graham put them. */
static int    jug_balls;
static int    jug_ball_index[4];
static double jug_ball_home[12];        /* flattened [b*3 + k] */

static int    jug_arm_n;
static int    jug_arm_first[2];
static int    jug_arm_count[2];
static int    jug_arm_hand[2];          /* which hand (0 = A, 1 = B) each arm is */
static double jug_arm_shoulder[6];      /* [a*3 + k] */
static double jug_arm_rest[2 * JUG_ARM_MAX * 3];
static double jug_arm_sign[2];          /* +1 if the hand is above the shoulder */

/* Hand geometry, precomputed once:
 *   rest[h]  hand centre with the arm hanging at its rest angle (the catch point)
 *   peak[h]  hand centre at the top of the swing (the release point)
 *   from[h]  where a ball leaves the hand: peak[h] plus a ball radius of lift */
static double jug_hand_rest[6];
static double jug_hand_peak[6];
static double jug_hand_from[6];
static double jug_hand_now[6];

static double jug_depth[4] = { -0.10, 0.10, 0.0, 0.0 };

static int jug_ready = 0;
static int jug_stage = 1;      /* 0 = robot.dat's exact still framing */

static void jug_rotate_point(const double *pivot, const double *src,
                             double theta, double *out) {
    double c = cos(theta), s = sin(theta);
    double y = src[1] - pivot[1];
    double z = src[2] - pivot[2];
    out[0] = src[0];
    out[1] = pivot[1] + y * c - z * s;
    out[2] = pivot[2] + y * s + z * c;
}

/* Rotate one arm about its shoulder by theta (about the world x axis, which is
 * the camera's view axis, so the hand swings up and down on screen). */
static void jug_arm_pose(int a, double theta) {
    int i;
    if (a < 0 || a >= jug_arm_n) return;
    for (i = 0; i < jug_arm_count[a]; i++) {
        int si = jug_arm_first[a] + i;
        double *pivot = &jug_arm_shoulder[a * 3];
        double *rest = &jug_arm_rest[(a * JUG_ARM_MAX + i) * 3];
        jug_rotate_point(pivot, rest, theta, jug_world.sp[si].pos);
    }
    jug_rotate_point(&jug_arm_shoulder[a * 3],
                     &jug_hand_rest[jug_arm_hand[a] * 3],
                     theta, &jug_hand_now[jug_arm_hand[a] * 3]);
}

static int jug_init(const char *dat) {
    int i;
    if (!rt_scene_load(dat, &jug_world, &jug_obs, JUG_W, JUG_H,
                       jug_spheres, JUG_MAX_SPHERES,
                       jug_lamps, JUG_MAX_LAMPS))
        return 0;

    /* The still-life framing clips a ball thrown above the head; lift the camera
     * for the show. Position, azimuth and every object stay as Graham defined. */
    if (jug_stage) rt_camera_stage(&jug_obs, 5.0, 30.0);

    jug_balls = 0;
    for (i = 0; i < jug_world.numsp && jug_balls < 4; i++) {
        if (jug_world.sp[i].type == RT_MIRROR) {
            jug_ball_index[jug_balls] = i;
            jug_ball_home[jug_balls * 3 + 0] = jug_world.sp[i].pos[0];
            jug_ball_home[jug_balls * 3 + 1] = jug_world.sp[i].pos[1];
            jug_ball_home[jug_balls * 3 + 2] = jug_world.sp[i].pos[2];
            jug_balls++;
        }
    }

    /* Find the arms: objects that start at shoulder height (z > 5) and end in a
     * small hand sphere well above the ground. Legs start at z = 2.9, the torso
     * at 4.6, so the test is unambiguous for robot.dat. */
    jug_arm_n = 0;
    for (i = 0; i < rt_scene_objects() && jug_arm_n < 2; i++) {
        int first = rt_scene_obj_first(i);
        int n = rt_scene_obj_count(i);
        struct rt_sphere *s0, *sl;
        int b, k;
        if (n < 3 || n > JUG_ARM_MAX) continue;
        s0 = &jug_world.sp[first];
        sl = &jug_world.sp[first + n - 1];
        if (!(s0->pos[2] > 5.0 && sl->pos[2] > 3.5 && sl->radius < 0.15)) continue;
        b = jug_arm_n;
        jug_arm_first[b] = first;
        jug_arm_count[b] = n;
        jug_arm_hand[b] = (sl->pos[1] < 0.0) ? 0 : 1;
        for (k = 0; k < 3; k++) jug_arm_shoulder[b * 3 + k] = s0->pos[k];
        jug_arm_sign[b] = (sl->pos[1] > s0->pos[1]) ? 1.0 : -1.0;
        for (k = 0; k < n; k++) {
            int j;
            for (j = 0; j < 3; j++)
                jug_arm_rest[(b * JUG_ARM_MAX + k) * 3 + j] = jug_world.sp[first + k].pos[j];
        }
        jug_arm_n++;
    }

    /* Hand points: rest (catch) and peak (release), plus the release point. */
    for (i = 0; i < jug_arm_n; i++) {
        int h = jug_arm_hand[i];
        int last = jug_arm_first[i] + jug_arm_count[i] - 1;
        double *pivot = &jug_arm_shoulder[i * 3];
        jug_rotate_point(pivot, jug_world.sp[last].pos, 0.0, &jug_hand_rest[h * 3]);
        jug_rotate_point(pivot, jug_world.sp[last].pos,
                         jug_arm_sign[i] * JUG_ARM_ANGLE, &jug_hand_peak[h * 3]);
        jug_hand_from[h * 3 + 0] = jug_hand_peak[h * 3 + 0];
        jug_hand_from[h * 3 + 1] = jug_hand_peak[h * 3 + 1];
        jug_hand_from[h * 3 + 2] = jug_hand_peak[h * 3 + 2] + 0.35;
        jug_hand_now[h * 3 + 0] = jug_hand_rest[h * 3 + 0];
        jug_hand_now[h * 3 + 1] = jug_hand_rest[h * 3 + 1];
        jug_hand_now[h * 3 + 2] = jug_hand_rest[h * 3 + 2];
    }

    jug_ready = 1;
    return 1;
}

/* Restore Graham's exact pose (used for the reference-image comparison). */
static void jug_pose_reset(void) {
    int b, k;
    for (b = 0; b < jug_balls; b++) {
        struct rt_sphere *s = &jug_world.sp[jug_ball_index[b]];
        for (k = 0; k < 3; k++) s->pos[k] = jug_ball_home[b * 3 + k];
    }
    for (b = 0; b < jug_arm_n; b++) jug_arm_pose(b, 0.0);
}

/* Hand height over one throw cycle: peak at the throw, trough at the catch. */
static double jug_arm_theta(int a, unsigned f) {
    unsigned per = (unsigned)((JUG_PERIOD * 2) / 3);   /* 60 frames = one throw per arm */
    unsigned off = (a == 0) ? 0u : per / 2;            /* hands alternate */
    unsigned ph = (f + off) % per;
    double u = (double)ph / (double)per;
    double hump = 0.5 + 0.5 * cos(2.0 * JUG_PI * u);
    return jug_arm_sign[a] * JUG_ARM_ANGLE * hump;
}

/* Deterministic three-ball cascade.
 *
 * One throw every JUG_PERIOD/3 frames, alternating hands; each ball is held for
 * a third of its cycle and flies for the other two thirds along a parabola that
 * clears the head. That is the path the original shows: hand -> over the head ->
 * other hand, with two balls airborne and one in a hand at all times (so no two
 * balls ever share a point on the arc).
 *
 * Hand assignment: ball b's throw in window w is global slot 3w+1-b, so the hand
 * is that slot's parity; successive flights of the same ball therefore alternate
 * hands, which is exactly a cascade.
 *
 * While a ball is held it rides the hand: its position is the release point plus
 * however far the hand has dropped from its peak. */
static void jug_animate(unsigned f) {
    int b, k, a;
    if (jug_balls <= 0) return;

    /* Arms first: the held ball needs the hand's current position. */
    for (a = 0; a < jug_arm_n; a++) jug_arm_pose(a, jug_arm_theta(a, f));

    for (b = 0; b < jug_balls; b++) {
        unsigned base = (unsigned)((b * JUG_PERIOD) / jug_balls);
        unsigned g = f + base;
        unsigned w = g / (unsigned)JUG_PERIOD;
        unsigned ph = g % (unsigned)JUG_PERIOD;
        double t = (double)ph / (double)JUG_PERIOD;
        int dir = ((int)w + 1 - b) & 1;          /* 0 = A->B, 1 = B->A */
        int hfrom = dir ? 1 : 0;
        int hto = 1 - hfrom;
        struct rt_sphere *sp = &jug_world.sp[jug_ball_index[b]];

        if (t < 1.0 / 3.0) {
            /* held: release point + (hand_now - hand_peak) */
            for (k = 0; k < 3; k++)
                sp->pos[k] = jug_hand_from[hfrom * 3 + k]
                           + (jug_hand_now[hfrom * 3 + k] - jug_hand_peak[hfrom * 3 + k]);
        } else {
            double s = (t - 1.0 / 3.0) * 1.5;    /* 0..1 over the flight */
            double apex = (dir == 0) ? JUG_APEX_LOW : JUG_APEX_HIGH;
            for (k = 0; k < 3; k++) {
                double from = jug_hand_from[hfrom * 3 + k];
                double to = jug_hand_rest[hto * 3 + k] + (k == 2 ? 0.35 : 0.0);
                sp->pos[k] = from + (to - from) * s;
            }
            sp->pos[2] += apex * 4.0 * s * (1.0 - s);
            sp->pos[1] += jug_depth[b % 4] * 4.0 * s * (1.0 - s);
        }
    }
}

/* Linear brightness -> 8-bit.
 *
 * clean: clamp and scale. The scene's colours are tuned for Graham's 4-bit DAC,
 *        so 1.0 really means white.
 * ham:   quantise to the 15 levels a 4-bit DAC can show, with a 2x2 ordered
 *        dither. This is HAM-6-*style*, not HAM-6: the real mode's per-scanline
 *        modify-one-channel encoding lived in Denise, not in this program.
 * NaN -> 0 so a degenerate reflection can never paint the frame. */
static int jug_tone(double v, int ham, int x, int y) {
    if (!(v == v)) v = 0.0;
    if (v < 0.0) v = 0.0;
    if (ham) {
        double d = ((y & 1) ? 0.75 : 0.25) + ((x & 1) ? 0.5 : 0.0);
        int q = (int)(v * 16.0 + 0.5 + (d - 0.75));
        if (q < 0) q = 0;
        if (q > 15) q = 15;
        return q * 17;
    }
    if (v > 1.0) v = 1.0;
    return (int)(v * 255.0 + 0.5);
}

static void jug_render(unsigned char *rgb, int ham) {
    double line[6], brite[3];
    int i, j, k;
    for (j = 0; j < JUG_H; j++) {
        for (i = 0; i < JUG_W; i++) {
            rt_pixline(line, &jug_obs, i, j);
            rt_raytrace(brite, line, &jug_world);
            for (k = 0; k < 3; k++)
                rgb[((j * JUG_W + i) * 3) + k] = (unsigned char)jug_tone(brite[k], ham, i, j);
        }
    }
}

/* Render frame `f`. animate=0 leaves the scene exactly as robot.dat defines it. */
static void jug_frame(unsigned f, int animate, int ham, unsigned char *rgb) {
    if (animate) {
        jug_animate(f);
        rt_accel_build(jug_world.sp, jug_world.numsp);
    } else {
        jug_pose_reset();
        rt_accel_build(jug_world.sp, jug_world.numsp);
    }
    jug_render(rgb, ham);
}

static unsigned long long jug_hash(const unsigned char *rgb, int n) {
    unsigned long long h = 0xcbf29ce484222325ULL;
    int i;
    for (i = 0; i < n; i++) {
        h ^= (unsigned long long)rgb[i];
        h *= 0x100000001b3ULL;
    }
    return h;
}

#endif /* JUGGLER_CORE_C */
