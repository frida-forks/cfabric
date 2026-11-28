/* ============================================================================
 * JUGGLER_CORE.C — scene state, the juggling simulation, and the pixel pump.
 *
 * Shared by the headless CLI (juggler_cli.c, used by the tests and benchmarks)
 * and the tigr cart (juggler_cart.c, used by the Cocoa/SDL window). Keeping the
 * render loop in one place is what makes the two agree bit for bit.
 *
 * The motion is simulated, not keyframed: each ball is either held (it rides the
 * hand) or in free flight under gravity, integrated with semi-implicit Euler at
 * 240 Hz. A throw sets the ball's velocity by solving the ballistic problem for
 * the other hand's position at the scheduled arrival time, so the arms decide
 * the rhythm and the trajectory follows from physics.
 *
 * Layout notes: CFabric does not support `m[i][j]` yet, so every 2-D table here
 * is flattened by hand.
 * ========================================================================== */
#ifndef JUGGLER_CORE_C
#define JUGGLER_CORE_C

#define JUG_W 320
#define JUG_H 200
#define JUG_MAX_SPHERES 512
#define JUG_MAX_LAMPS   8
#define JUG_PI          3.14159265358979323846

/* ---- simulation constants (scene units, seconds) ---- */
#define JUG_G        24.0    /* gravity; with T=1.0 s a throw peaks 3.0 above the hand */
#define JUG_SUBSTEPS 4       /* 240 Hz integration for a 60 Hz frame */
#define JUG_DT       (1.0 / (60.0 * JUG_SUBSTEPS))

#define JUG_SLOT     0.5     /* a throw every half second, alternating hands */
#define JUG_TLOW     0.35    /* right hand -> left hand: fast, flat, under the head */
#define JUG_THIGH    1.00    /* left hand -> right hand: slow, high, over the head */
#define JUG_ARM_PER  1.0     /* each hand throws once a second */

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
static int    jug_arm_hand[2];          /* hand (0 = right/A, 1 = left/B) of each arm */
static int    jug_hand_arm[2];          /* arm of each hand */
static double jug_arm_shoulder[6];      /* [a*3 + k] */
static double jug_arm_rest[2 * JUG_ARM_MAX * 3];
static double jug_arm_sign[2];

/* Hand geometry at rest and at the top of the swing. */
static double jug_hand_rest[6];
static double jug_hand_peak[6];

/* ---- ball state ---- */
static double jug_bp[12];       /* position  [b*3 + k] */
static double jug_bv[12];       /* velocity  [b*3 + k] */
static int    jug_bheld[4];     /* -1 flying, else hand 0/1 */
static int    jug_btarget[4];   /* hand the current flight is aimed at */
static double jug_bevt[4];      /* time of the ball's next event */
static double jug_t;            /* simulation clock, seconds */

static int jug_ready = 0;
static int jug_stage = 1;       /* 0 = robot.dat's exact still framing */

static void jug_sim_step(double dt);

static void jug_rotate_point(const double *pivot, const double *src,
                             double theta, double *out) {
    double c = cos(theta), s = sin(theta);
    double y = src[1] - pivot[1];
    double z = src[2] - pivot[2];
    out[0] = src[0];
    out[1] = pivot[1] + y * c - z * s;
    out[2] = pivot[2] + y * s + z * c;
}

/* Hand swing: a raised cosine per throw, peak at the throw. Hand 0 (right) peaks
 * at t = 0, 1, 2...; hand 1 (left) half a period later. */
static double jug_hand_theta(int h, double t) {
    double u = (t / JUG_ARM_PER) - (h == 0 ? 0.0 : 0.5);
    u -= floor(u);
    return jug_arm_sign[jug_hand_arm[h]] * JUG_ARM_ANGLE
         * (0.5 + 0.5 * cos(2.0 * JUG_PI * u));
}

static void jug_hand_pos(int h, double t, double *out) {
    int a = jug_hand_arm[h];
    jug_rotate_point(&jug_arm_shoulder[a * 3], &jug_hand_rest[h * 3],
                     jug_hand_theta(h, t), out);
    out[2] += 0.35;             /* the ball sits a radius above the hand */
}

/* Rotate one arm about its shoulder by theta (about the world x axis, which is
 * the camera's view axis, so the hand swings up and down on screen). */
static void jug_arm_pose(int a, double theta) {
    int i;
    if (a < 0 || a >= jug_arm_n) return;
    for (i = 0; i < jug_arm_count[a]; i++) {
        int si = jug_arm_first[a] + i;
        jug_rotate_point(&jug_arm_shoulder[a * 3],
                         &jug_arm_rest[(a * JUG_ARM_MAX + i) * 3],
                         theta, jug_world.sp[si].pos);
    }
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
        /* screen right is -y (uhat points along -y), so the right hand is y < 0 */
        jug_arm_hand[b] = (sl->pos[1] < 0.0) ? 0 : 1;
        jug_hand_arm[jug_arm_hand[b]] = b;
        for (k = 0; k < 3; k++) jug_arm_shoulder[b * 3 + k] = s0->pos[k];
        jug_arm_sign[b] = (sl->pos[1] > s0->pos[1]) ? 1.0 : -1.0;
        for (k = 0; k < n; k++) {
            int j;
            for (j = 0; j < 3; j++)
                jug_arm_rest[(b * JUG_ARM_MAX + k) * 3 + j] = jug_world.sp[first + k].pos[j];
        }
        jug_arm_n++;
    }
    if (jug_arm_n < 2) { jug_ready = 0; return 1; }

    for (i = 0; i < jug_arm_n; i++) {
        int h = jug_arm_hand[i];
        int last = jug_arm_first[i] + jug_arm_count[i] - 1;
        jug_rotate_point(&jug_arm_shoulder[i * 3], jug_world.sp[last].pos, 0.0,
                         &jug_hand_rest[h * 3]);
        jug_rotate_point(&jug_arm_shoulder[i * 3], jug_world.sp[last].pos,
                         jug_arm_sign[i] * JUG_ARM_ANGLE, &jug_hand_peak[h * 3]);
    }

    /* Seed the pattern: balls 0 and 2 start in the right hand, ball 1 in the
     * left, each about to be thrown at slot b. Three seconds of warm-up at init
     * brings the simulation to its steady state before the first frame. */
    jug_t = 0.0;
    for (i = 0; i < jug_balls; i++) {
        jug_bheld[i] = (i & 1) ? 1 : 0;
        jug_hand_pos(jug_bheld[i], 0.0, &jug_bp[i * 3]);
        jug_bevt[i] = (double)i * JUG_SLOT;
        jug_bv[i * 3 + 0] = jug_bv[i * 3 + 1] = jug_bv[i * 3 + 2] = 0.0;
    }
    for (i = 0; i < (int)(3.0 / JUG_DT); i++) jug_sim_step(JUG_DT);

    jug_ready = 1;
    return 1;
}

/* Restore Graham's exact pose (used for the still reference render). */
static void jug_pose_reset(void) {
    int b, k;
    for (b = 0; b < jug_balls; b++) {
        struct rt_sphere *s = &jug_world.sp[jug_ball_index[b]];
        for (k = 0; k < 3; k++) s->pos[k] = jug_ball_home[b * 3 + k];
    }
    for (b = 0; b < jug_arm_n; b++) jug_arm_pose(b, 0.0);
}

/* First slot strictly after t whose index is congruent to b mod 3: that ball's
 * next throw. Slots alternate hands (even = right), so the ball's next hand is
 * always the one that caught it. */
static double jug_next_slot(int b, double t) {
    double s = floor(t / JUG_SLOT) + 1.0;
    while (((long)s) % 3 != (long)b) s += 1.0;
    return s * JUG_SLOT;
}

static void jug_sim_step(double dt) {
    int b, k;

    jug_t += dt;

    /* ---- events ------------------------------------------------------- */
    for (b = 0; b < jug_balls; b++) {
        if (jug_bevt[b] > jug_t) continue;

        if (jug_bheld[b] >= 0) {
            /* THROW: solve for the velocity that reaches the other hand at the
             * scheduled arrival time. The right hand throws low, the left high. */
            int from = jug_bheld[b];
            int to = 1 - from;
            double T = (from == 0) ? JUG_TLOW : JUG_THIGH;
            double p0[3], pt[3];
            jug_hand_pos(from, jug_t, p0);
            jug_hand_pos(to, jug_t + T, pt);
            for (k = 0; k < 3; k++) {
                jug_bp[b * 3 + k] = p0[k];
                jug_bv[b * 3 + k] = (pt[k] - p0[k]) / T;
            }
            jug_bv[b * 3 + 2] += 0.5 * JUG_G * T;
            jug_bheld[b] = -1;
            jug_btarget[b] = to;
            jug_bevt[b] = jug_t + T;
        } else {
            /* CATCH: contact with the receiving hand, velocity absorbed. */
            int h = jug_btarget[b];
            jug_bheld[b] = h;
            jug_hand_pos(h, jug_t, &jug_bp[b * 3]);
            jug_bv[b * 3 + 0] = 0.0;
            jug_bv[b * 3 + 1] = 0.0;
            jug_bv[b * 3 + 2] = 0.0;
            jug_bevt[b] = jug_next_slot(b, jug_t);
        }
    }

    /* ---- integrate ---------------------------------------------------- */
    for (b = 0; b < jug_balls; b++) {
        if (jug_bheld[b] >= 0) {
            jug_hand_pos(jug_bheld[b], jug_t, &jug_bp[b * 3]);
        } else {
            jug_bv[b * 3 + 2] -= JUG_G * dt;
            for (k = 0; k < 3; k++)
                jug_bp[b * 3 + k] += jug_bv[b * 3 + k] * dt;
        }
    }
}

/* Advance one frame's worth of simulation, then place the arm spheres. */
static void jug_animate(void) {
    int b, i;
    if (jug_balls <= 0 || jug_arm_n < 2) return;
    for (i = 0; i < JUG_SUBSTEPS; i++) jug_sim_step(JUG_DT);
    for (b = 0; b < jug_arm_n; b++)
        jug_arm_pose(b, jug_hand_theta(jug_arm_hand[b], jug_t));
    for (b = 0; b < jug_balls; b++) {
        int k;
        for (k = 0; k < 3; k++)
            jug_world.sp[jug_ball_index[b]].pos[k] = jug_bp[b * 3 + k];
    }
}

/* Linear brightness -> 8-bit. (unchanged) */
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

static void jug_frame(unsigned f, int animate, int ham, unsigned char *rgb) {
    (void)f;                    /* the simulation owns the clock */
    if (animate) {
        jug_animate();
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
