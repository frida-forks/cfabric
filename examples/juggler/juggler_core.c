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

/* One toss per 90 frames at 60 Hz = 1.5 s; a three-ball cascade. */
#define JUG_PERIOD 90
#define JUG_APEX   2.30   /* needs the stage camera's headroom (see jug_init) */

static struct rt_sphere  jug_spheres[JUG_MAX_SPHERES];
static struct rt_lamp    jug_lamps[JUG_MAX_LAMPS];
static struct rt_world   jug_world;
static struct rt_observer jug_obs;

/* The chrome balls are the MIRROR spheres; remember where Graham put them. */
static int    jug_balls;
static int    jug_ball_index[4];
/* flattened: CFabric does not support `m[i][j]` yet, so index by hand */
static double jug_ball_home[12];

/* The two arms are interpolated sphere chains in the .dat, so they can be swung
 * as rigid bodies about the shoulder. That is what makes this a juggler rather
 * than three balls floating past a statue: each throw lands on a hand at the top
 * of its swing (see jug_animate below).
 *
 * Layout notes: CFabric does not support `m[i][j]` yet, so every 2-D table here
 * is flattened by hand. */
#define JUG_PI        3.14159265358979323846
#define JUG_ARM_MAX   64
#define JUG_ARM_ANGLE 0.30      /* radians at the top of the swing */

static int    jug_arm_n;
static int    jug_arm_first[2];
static int    jug_arm_count[2];
static double jug_arm_shoulder[6];                    /* [a*3 + k] */
static double jug_arm_rest[2 * JUG_ARM_MAX * 3];      /* [(a*MAX + i)*3 + k] */
static double jug_arm_sign[2];                        /* +1 if the hand is above the shoulder */

/* Release / catch points: just above the tips of the two raised arms
 * (robot.dat's arm chains end at (-1.1,-2.0,4.1) and (-1.0,1.9,4.8)). */
static double jug_hand_a[3] = { -1.05, -2.00, 4.85 };
static double jug_hand_b[3] = { -1.05,  1.90, 5.55 };
static double jug_depth[4]  = { -0.14, 0.14, 0.0, 0.0 };

static int jug_ready = 0;
static int jug_stage = 1;      /* set to 0 for robot.dat's exact still framing */

static int jug_init(const char *dat) {
    int i;
    if (!rt_scene_load(dat, &jug_world, &jug_obs, JUG_W, JUG_H,
                       jug_spheres, JUG_MAX_SPHERES,
                       jug_lamps, JUG_MAX_LAMPS))
        return 0;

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
    /* The still-life framing clips a thrown ball; lift the camera for the show. */
    if (jug_stage) rt_camera_stage(&jug_obs, 5.0, 30.0);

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
        for (k = 0; k < 3; k++) jug_arm_shoulder[b * 3 + k] = s0->pos[k];
        jug_arm_sign[b] = (sl->pos[1] > s0->pos[1]) ? 1.0 : -1.0;
        for (k = 0; k < n; k++) {
            int j;
            for (j = 0; j < 3; j++)
                jug_arm_rest[(b * JUG_ARM_MAX + k) * 3 + j] = jug_world.sp[first + k].pos[j];
        }
        jug_arm_n++;
    }

    jug_ready = 1;
    return 1;
}

/* Rotate one arm about its shoulder by `theta` (about the world x axis, which is
 * the camera's view axis, so the hand swings up and down on screen). */
static void jug_arm_pose(int a, double theta) {
    double shy, shz, c, s;
    int i;
    if (a < 0 || a >= jug_arm_n) return;
    c = cos(theta);
    s = sin(theta);
    shy = jug_arm_shoulder[a * 3 + 1];
    shz = jug_arm_shoulder[a * 3 + 2];
    for (i = 0; i < jug_arm_count[a]; i++) {
        int si = jug_arm_first[a] + i;
        double ry = jug_arm_rest[(a * JUG_ARM_MAX + i) * 3 + 1] - shy;
        double rz = jug_arm_rest[(a * JUG_ARM_MAX + i) * 3 + 2] - shz;
        jug_world.sp[si].pos[0] = jug_arm_rest[(a * JUG_ARM_MAX + i) * 3 + 0];
        jug_world.sp[si].pos[1] = shy + ry * c - rz * s;
        jug_world.sp[si].pos[2] = shz + ry * s + rz * c;
    }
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

/* Deterministic three-ball cascade: ball b is at phase (f/PERIOD + b/3) mod 1,
 * travels A->B over the first half of its phase and back over the second, and
 * follows a parabola (z rises by APEX*4s(1-s)) while doing it. */
static void jug_animate(unsigned f) {
    int b, k;
    if (jug_balls <= 0) return;
    for (b = 0; b < jug_balls; b++) {
        unsigned step = (unsigned)((f + (unsigned)((b * JUG_PERIOD) / jug_balls))
                                   % (unsigned)JUG_PERIOD);
        double t = (double)step / (double)JUG_PERIOD;
        double s, *from, *to;
        struct rt_sphere *sp = &jug_world.sp[jug_ball_index[b]];

        if (t < 0.5) { s = t * 2.0; from = jug_hand_a; to = jug_hand_b; }
        else         { s = (t - 0.5) * 2.0; from = jug_hand_b; to = jug_hand_a; }

        for (k = 0; k < 3; k++)
            sp->pos[k] = from[k] + (to[k] - from[k]) * s;
        sp->pos[2] += JUG_APEX * 4.0 * s * (1.0 - s);
        sp->pos[1] += jug_depth[b % 4];
    }

    /* Hands: one swing per throw. A throw happens every JUG_PERIOD/3 frames and
     * alternates hands, so arm A peaks at f = 0 (mod 30) and arm B at f = 15.
     * Every ball leaves a hand exactly on one of those peaks, which is why the
     * motion reads as catching and throwing rather than as a floating statue. */
    for (b = 0; b < jug_arm_n; b++) {
        unsigned per = (unsigned)(JUG_PERIOD / 3);
        unsigned off = (b == 0) ? 0u : per / 2;
        unsigned ph = (f + off) % per;
        double u = (double)ph / (double)per;
        double hump = 0.5 + 0.5 * cos(2.0 * JUG_PI * u);
        jug_arm_pose(b, jug_arm_sign[b] * JUG_ARM_ANGLE * hump);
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
