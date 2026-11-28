/* ============================================================================
 * JUGGLER_CORE.C — scene state, the juggling simulation, and the pixel pump.
 *
 * Shared by the headless CLI (juggler_cli.c, used by the tests and benchmarks)
 * and the tigr cart (juggler_cart.c, used by the Cocoa/SDL window). Keeping the
 * render loop in one place is what makes the two agree bit for bit.
 *
 * The motion is simulated, not keyframed. Every contact is a catch-and-throw:
 * the ball arrives at a hand, the hand is at the top of its swing, and it leaves
 * again immediately. So all three balls are airborne at all times, staggered by
 * half a second, and a single ball's cycle repeats exactly every 1.5 s.
 *
 * Gravity is integrated with semi-implicit Euler at 240 Hz; the throw velocity
 * is solved so the ball meets the receiving hand at the scheduled time. Nothing
 * about the arc is chosen by hand: with T and g fixed, the apex follows.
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
/* A shower, which is the path the original shows: the right hand throws a fast
 * flat pass to the left (under the head), the left throws a high ball back over
 * the head. Every contact is a catch-and-throw, so no ball ever parks.
 *
 * One ball's cycle is TLOW + THIGH = 2.25 s; three balls staggered by TLOW cover
 * it, so a hand acts every 0.75 s and exactly three balls are airborne at all
 * times. The two arc heights are what keep the balls from crossing at the same
 * point: at mid-flight the low ball is 2.25 units below the high one. */
#define JUG_TLOW     0.52
#define JUG_THIGH    1.50
#define JUG_APEX     3.00    /* the high throw's rise; gravity follows from it */
#define JUG_G        (8.0 * JUG_APEX / (JUG_THIGH * JUG_THIGH))
#define JUG_SUBSTEPS 4       /* 240 Hz integration for a 60 Hz frame */
#define JUG_DT       (1.0 / (60.0 * JUG_SUBSTEPS))
#define JUG_ARM_PER  JUG_TLOW

#define JUG_ARM_MAX   64
#define JUG_ARM_ANGLE 0.22      /* radians: "a bit", not a windmill */
#define JUG_BODY_AMP  0.18      /* how far the body rises on each beat */

static struct rt_sphere   jug_spheres[JUG_MAX_SPHERES];
static struct rt_lamp     jug_lamps[JUG_MAX_LAMPS];
static struct rt_world    jug_world;
static struct rt_observer jug_obs;

/* The chrome balls are the MIRROR spheres; remember where Graham put them. */
static int    jug_balls;
static int    jug_ball_index[4];
static double jug_ball_home[12];        /* flattened [b*3 + k] */

/* Full rest pose of every sphere, so the body bob and the leg compression can be
 * re-applied from scratch each frame instead of accumulating. */
static double jug_rest[JUG_MAX_SPHERES * 3];
static int    jug_leg_first[4];
static int    jug_leg_count[4];
static int    jug_leg_n;
static double jug_leg_hip;              /* z of the top leg sphere (~2.9) */

static int    jug_arm_n;
static int    jug_arm_first[2];
static int    jug_arm_count[2];
static int    jug_arm_hand[2];          /* hand (0 = right/A, 1 = left/B) of each arm */
static int    jug_hand_arm[2];          /* arm of each hand */
static double jug_arm_shoulder[6];      /* [a*3 + k] */
static double jug_arm_rest[2 * JUG_ARM_MAX * 3];
static double jug_arm_sign[2];
static double jug_hand_rest[6];

/* ---- ball state ---- */
static double jug_bp[12];       /* position [b*3 + k] */
static double jug_bv[12];       /* velocity [b*3 + k] */
static double jug_bevt[4];      /* time of the ball's next contact */
static int    jug_bhand[4];     /* hand it will contact at that time */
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

/* Hand swing: a raised cosine per contact, peak at the throw. Both hands act on
 * the same beat in a shower, so both use the same phase. */
static double jug_hand_theta(int h, double t) {
    double u = (t / JUG_ARM_PER);
    (void)h;
    u -= floor(u);
    return jug_arm_sign[jug_hand_arm[h]] * JUG_ARM_ANGLE
         * (0.5 + 0.5 * cos(2.0 * JUG_PI * u));
}

/* The figure bobs on every beat: rises as the hands throw, settles between. */
static double jug_body_z(double t) {
    double u = t / (2.0 * JUG_ARM_PER);   /* one bob per two throws */
    u -= floor(u);
    return JUG_BODY_AMP * 0.5 * (1.0 + cos(2.0 * JUG_PI * u));
}

static void jug_hand_pos(int h, double t, double *out) {
    int a = jug_hand_arm[h];
    jug_rotate_point(&jug_arm_shoulder[a * 3], &jug_hand_rest[h * 3],
                     jug_hand_theta(h, t), out);
    out[2] += 0.18 + jug_body_z(t);   /* ball just above the hand, on the bob */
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

    /* Keep the rest pose of every sphere, for the body bob. */
    for (i = 0; i < jug_world.numsp; i++) {
        int k;
        for (k = 0; k < 3; k++) jug_rest[i * 3 + k] = jug_world.sp[i].pos[k];
    }

    /* Find the legs: objects that start near the hips and reach the floor. Their
     * z is compressed rather than translated, so the feet stay planted while the
     * body rises. */
    jug_leg_n = 0;
    jug_leg_hip = 0.0;
    for (i = 0; i < rt_scene_objects() && jug_leg_n < 4; i++) {
        int first = rt_scene_obj_first(i);
        int n = rt_scene_obj_count(i);
        struct rt_sphere *s0 = &jug_world.sp[first];
        struct rt_sphere *sl = &jug_world.sp[first + n - 1];
        if (n < 3) continue;
        if (s0->pos[2] > 1.5 && s0->pos[2] < 4.5 && sl->pos[2] < 0.6) {
            jug_leg_first[jug_leg_n] = first;
            jug_leg_count[jug_leg_n] = n;
            jug_leg_n++;
            if (s0->pos[2] > jug_leg_hip) jug_leg_hip = s0->pos[2];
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
    if (jug_arm_n < 2) return 1;

    for (i = 0; i < jug_arm_n; i++) {
        int h = jug_arm_hand[i];
        int last = jug_arm_first[i] + jug_arm_count[i] - 1;
        jug_rotate_point(&jug_arm_shoulder[i * 3], jug_world.sp[last].pos, 0.0,
                         &jug_hand_rest[h * 3]);
        jug_arm_pose(i, 0.0);
    }

    /* Seed: ball b leaves the right hand TLOW apart, then alternates hands every
     * time it is caught. Three seconds of warm-up at 240 Hz puts the first
     * rendered frame in steady state. */
    jug_t = 0.0;
    for (i = 0; i < jug_balls; i++) {
        jug_bhand[i] = 0;
        jug_bevt[i] = (double)i * JUG_TLOW;
        jug_hand_pos(jug_bhand[i], jug_bevt[i], &jug_bp[i * 3]);
        jug_bv[i * 3 + 0] = jug_bv[i * 3 + 1] = jug_bv[i * 3 + 2] = 0.0;
    }
    for (i = 0; i < (int)(3.0 / JUG_DT); i++) jug_sim_step(JUG_DT);

    jug_ready = 1;
    return 1;
}

/* Restore Graham's exact pose (used for the still reference render). */
static void jug_pose_reset(void) {
    int b, i, k;
    for (b = 0; b < jug_balls; b++) {
        struct rt_sphere *s = &jug_world.sp[jug_ball_index[b]];
        for (k = 0; k < 3; k++) s->pos[k] = jug_ball_home[b * 3 + k];
    }
    for (i = 0; i < jug_world.numsp; i++)
        for (k = 0; k < 3; k++) jug_world.sp[i].pos[k] = jug_rest[i * 3 + k];
}

/* Catch-and-throw, then integrate. A contact is not a stop: the hand is at the
 * top of its swing and the ball leaves immediately, so it is never parked. */
static void jug_sim_step(double dt) {
    int b, k;

    jug_t += dt;

    for (b = 0; b < jug_balls; b++) {
        double p0[3], pt[3], T;
        int from, to;
        if (jug_bevt[b] > jug_t) continue;

        from = jug_bhand[b];
        to = 1 - from;
        T = (from == 0) ? JUG_TLOW : JUG_THIGH;
        jug_hand_pos(from, jug_t, p0);
        jug_hand_pos(to, jug_t + T, pt);

        for (k = 0; k < 3; k++) {
            jug_bp[b * 3 + k] = p0[k];
            jug_bv[b * 3 + k] = (pt[k] - p0[k]) / T;
        }
        jug_bv[b * 3 + 2] += 0.5 * JUG_G * T;
        jug_bevt[b] = jug_t + T;
        jug_bhand[b] = to;
    }

    for (b = 0; b < jug_balls; b++) {
        jug_bv[b * 3 + 2] -= JUG_G * dt;
        for (k = 0; k < 3; k++)
            jug_bp[b * 3 + k] += jug_bv[b * 3 + k] * dt;
    }
}

/* Advance one frame's worth of simulation, then place the figure and the balls. */
static void jug_animate(void) {
    double dz;
    int b, i, k;

    if (jug_balls <= 0 || jug_arm_n < 2) return;
    for (i = 0; i < JUG_SUBSTEPS; i++) jug_sim_step(JUG_DT);

    dz = jug_body_z(jug_t);

    /* Body: everything except the balls and the legs rides the bob. The legs
     * stay planted and the torso's bottom sphere still overlaps their tops by
     * more than the bob, so the waist never opens up. */
    for (i = 0; i < jug_world.numsp; i++) {
        if (jug_world.sp[i].type == RT_MIRROR) continue;   /* balls below */
        for (k = 0; k < 3; k++) jug_world.sp[i].pos[k] = jug_rest[i * 3 + k];
        jug_world.sp[i].pos[2] += dz;
    }
    for (b = 0; b < jug_leg_n; b++) {
        for (i = jug_leg_first[b]; i < jug_leg_first[b] + jug_leg_count[b]; i++)
            jug_world.sp[i].pos[2] = jug_rest[i * 3 + 2];
    }

    /* Arms: swing about the shoulder, then ride the bob. */
    for (b = 0; b < jug_arm_n; b++) {
        jug_arm_pose(b, jug_hand_theta(jug_arm_hand[b], jug_t));
        for (i = jug_arm_first[b]; i < jug_arm_first[b] + jug_arm_count[b]; i++)
            jug_world.sp[i].pos[2] += dz;
    }

    for (b = 0; b < jug_balls; b++)
        for (k = 0; k < 3; k++)
            jug_world.sp[jug_ball_index[b]].pos[k] = jug_bp[b * 3 + k];
}

/* Linear brightness -> 8-bit. */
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
