/* ============================================================================
 * SCENE.C — reader for Eric Graham's .dat scene format.
 *
 * The 1987 distribution ships robot.dat / ele.dat / dragon.dat but not the code
 * that reads them: the parser lived inside the `ssg` Amiga binary. This is a
 * fresh implementation of the documented grammar
 * (https://github.com/AlphaPixel/Eric-Graham-1987-Juggler-Raytracer-1.0/blob/main/datformat-README.md):
 *
 *   scene ::= observer angles focal object_list lamps environment
 *   object ::= <r,g,b> material point segment* ";"
 *   segment ::= count point               (count+1 interpolated spheres)
 *
 * No allocation, no libc number parsing, and it reports the byte offset of a
 * syntax error instead of guessing. The exposure normalisation ("lampfac" in
 * Graham's setup) is reimplemented here because the published rt2.c is licensed
 * more restrictively than rt1.c; it is a closed-form brightness fit, not code.
 * ========================================================================== */
#ifndef JUGGLER_SCENE_C
#define JUGGLER_SCENE_C

#define RT_SCENE_MAX_BYTES 65536
#define RT_SCENE_MAX_OBJECTS 128
#define RT_DEG2RAD 0.017453292519943295

static char rt_scene_text[RT_SCENE_MAX_BYTES];
static int  rt_scene_len;
static int  rt_scene_pos;

static int rt_is_digit(char c) { return c >= '0' && c <= '9'; }

static void rt_skip_ws(void) {
    for (;;) {
        char c = rt_scene_text[rt_scene_pos];
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r') rt_scene_pos++;
        else break;
    }
}

static int rt_accept(char c) {
    rt_skip_ws();
    if (rt_scene_text[rt_scene_pos] == c) { rt_scene_pos++; return 1; }
    return 0;
}

static int rt_number(double *out) {
    double v = 0.0;
    double scale = 0.1;
    int sign = 1, any = 0, e, esign, i;

    rt_skip_ws();
    if (rt_scene_text[rt_scene_pos] == '-') { sign = -1; rt_scene_pos++; }
    else if (rt_scene_text[rt_scene_pos] == '+') rt_scene_pos++;

    while (rt_is_digit(rt_scene_text[rt_scene_pos])) {
        v = v * 10.0 + (double)(rt_scene_text[rt_scene_pos] - '0');
        rt_scene_pos++; any = 1;
    }
    if (rt_scene_text[rt_scene_pos] == '.') {
        rt_scene_pos++;
        while (rt_is_digit(rt_scene_text[rt_scene_pos])) {
            v += (double)(rt_scene_text[rt_scene_pos] - '0') * scale;
            scale *= 0.1;
            rt_scene_pos++; any = 1;
        }
    }
    if (rt_scene_text[rt_scene_pos] == 'e' || rt_scene_text[rt_scene_pos] == 'E') {
        rt_scene_pos++;
        esign = 1;
        if (rt_scene_text[rt_scene_pos] == '-') { esign = -1; rt_scene_pos++; }
        else if (rt_scene_text[rt_scene_pos] == '+') rt_scene_pos++;
        e = 0;
        while (rt_is_digit(rt_scene_text[rt_scene_pos])) {
            e = e * 10 + (rt_scene_text[rt_scene_pos] - '0');
            rt_scene_pos++;
        }
        for (i = 0; i < e; i++) { if (esign > 0) v *= 10.0; else v *= 0.1; }
    }
    if (!any) return 0;
    *out = (sign < 0) ? -v : v;
    return 1;
}

static int rt_integer(int *out) {
    double v;
    if (!rt_number(&v)) return 0;
    *out = (int)v;
    return 1;
}

static int rt_vector(double *v) {
    if (!rt_accept('(')) return 0;
    if (!rt_number(&v[0])) return 0;
    if (!rt_accept(',')) return 0;
    if (!rt_number(&v[1])) return 0;
    if (!rt_accept(',')) return 0;
    if (!rt_number(&v[2])) return 0;
    return rt_accept(')');
}

static int rt_color(double *c) {
    if (!rt_accept('<')) return 0;
    if (!rt_number(&c[0])) return 0;
    if (!rt_accept(',')) return 0;
    if (!rt_number(&c[1])) return 0;
    if (!rt_accept(',')) return 0;
    if (!rt_number(&c[2])) return 0;
    return rt_accept('>');
}

/* (x,y,z):radius */
static int rt_scene_point(double *pos, double *radius) {
    if (!rt_vector(pos)) return 0;
    if (!rt_accept(':')) return 0;
    return rt_number(radius);
}

/* ---- state owned by the loader ---- */
/* Object grouping, so the animation can find Graham's limbs: every sphere keeps
 * the index of the object (line of the .dat) that generated it, and each object
 * keeps its sphere range. */
static int rt_scene_obj_of[512];
static int rt_scene_obj_begin[RT_SCENE_MAX_OBJECTS];
static int rt_scene_obj_len[RT_SCENE_MAX_OBJECTS];
static int rt_scene_nobj;
static int rt_scene_cur_obj;

static struct rt_sphere *rt_scene_sp;
static struct rt_lamp   *rt_scene_lmp;
static int rt_scene_maxsp;
static int rt_scene_maxlmp;
static int rt_scene_nsp;

static int rt_scene_add(double *color, int type, double *pos, double radius) {
    struct rt_sphere *s;
    int k;
    if (rt_scene_nsp >= rt_scene_maxsp) return 0;
    s = &rt_scene_sp[rt_scene_nsp++];
    for (k = 0; k < 3; k++) {
        s->pos[k] = pos[k];
        s->color[k] = color[k];
    }
    s->radius = radius;
    s->type = type;
    rt_scene_obj_of[rt_scene_nsp - 1] = rt_scene_cur_obj;
    return 1;
}

static int rt_scene_objects(void) { return rt_scene_nobj; }
static int rt_scene_obj_first(int o) { return rt_scene_obj_begin[o]; }
static int rt_scene_obj_count(int o) { return rt_scene_obj_len[o]; }

/* Graham's exposure fit: scale the lamps so the brightest lit point reaches 1.0.
 * Equivalent to lampfac in the original setup(), recomputed here. */
static void rt_scene_expose(struct rt_world *w) {
    double lampfac = RT_BIG;
    double tp[3], r, t;
    int i, j, k, wrote = 0;

    for (i = 0; i < w->numsp; ++i) {
        for (j = 0; j < w->numlmp; ++j) {
            rt_vecsub(tp, w->sp[i].pos, w->lmp[j].pos);
            r = sqrt(rt_dot(tp, tp));
            r -= w->sp[i].radius;
            for (k = 0; k < 3; ++k) {
                t = w->sp[i].color[k] * w->lmp[j].color[k] / (r * r);
                if (t == 0.0) continue;
                t = (1.0 - w->sp[i].color[k] * w->illum[k]) / t;
                if (t < lampfac) { lampfac = t; wrote = 1; }
            }
        }
    }
    if (!wrote) return;
    for (j = 0; j < w->numlmp; ++j)
        for (k = 0; k < 3; ++k)
            w->lmp[j].color[k] *= lampfac;
}

/* Camera basis from the .dat observer record. Kept in one place so the demo can
 * borrow the same construction with a different framing (rt_camera_stage). */
static double rt_camera_alt_deg;
static double rt_camera_az_deg;
static double rt_camera_focal;

static void rt_camera_basis(struct rt_observer *o, int nx, int ny) {
    double alt = rt_camera_alt_deg * RT_DEG2RAD;
    double az  = rt_camera_az_deg * RT_DEG2RAD;
    double ca = cos(alt), sa = sin(alt);
    double cz = cos(az), sz = sin(az);
    o->nx = nx; o->ny = ny;
    o->px = 1.0 / (double)nx;
    o->py = 0.75 / (double)ny;
    o->fl = 0.028 * rt_camera_focal;
    o->viewdir[0] = cz * ca; o->viewdir[1] = sz * ca; o->viewdir[2] = sa;
    o->uhat[0] = sz;         o->uhat[1] = -cz;       o->uhat[2] = 0.0;
    o->vhat[0] = -cz * sa;   o->vhat[1] = -sz * sa;  o->vhat[2] = ca;
}

/* Reframe vertical: robot.dat's -10 degrees is a still-life composition that
 * clips anything thrown above the head. The animated demo needs headroom for the
 * balls, so it lifts the horizon and pulls in slightly. Purely a camera change:
 * position, azimuth and every object stay exactly as Graham defined them. */
static void rt_camera_stage(struct rt_observer *o, double alt_delta, double focal,
                            double z_delta) {
    rt_camera_alt_deg += alt_delta;
    rt_camera_focal = focal;
    o->obspos[2] += z_delta;
    rt_camera_basis(o, o->nx, o->ny);
}

/* Point the observer at `target` from `pos`, keeping the focal length and pixel
 * scale already set up. Used by the orbiting animation camera. */
static void rt_camera_lookat(struct rt_observer *o,
                             double px, double py, double pz,
                             double tx, double ty, double tz) {
    double dx = tx - px, dy = ty - py, dz = tz - pz;
    double len = sqrt(dx * dx + dy * dy + dz * dz);
    double h;
    if (len < 1e-9) return;
    dx /= len; dy /= len; dz /= len;
    h = sqrt(dx * dx + dy * dy);
    o->obspos[0] = px; o->obspos[1] = py; o->obspos[2] = pz;
    o->viewdir[0] = dx; o->viewdir[1] = dy; o->viewdir[2] = dz;
    o->uhat[0] = dy / h; o->uhat[1] = -dx / h; o->uhat[2] = 0.0;
    o->vhat[0] = -dx * dz / h; o->vhat[1] = -dy * dz / h; o->vhat[2] = h;
}

/* Parse rt_scene_text into w. Returns 1 on success. */
static int rt_scene_parse(struct rt_world *w, struct rt_observer *o,
                          int nx, int ny) {
    double angles[2], focal, pos[3], radius, color[3];
    double prevpos[3], prevrad;
    int material, count, i, k, nlamps;

    if (!rt_vector(o->obspos)) return 0;
    if (!rt_accept('[')) return 0;
    if (!rt_number(&angles[0])) return 0;
    if (!rt_accept(',')) return 0;
    if (!rt_number(&angles[1])) return 0;
    if (!rt_accept(']')) return 0;
    if (!rt_number(&focal)) return 0;

    /* camera basis — identical construction to the original setup() */
    rt_camera_alt_deg = angles[0];
    rt_camera_az_deg  = angles[1];
    rt_camera_focal   = focal;
    rt_camera_basis(o, nx, ny);

    rt_scene_nsp = 0;
    rt_scene_nobj = 0;
    w->numsp = 0;
    for (;;) {
        rt_skip_ws();
        if (rt_scene_text[rt_scene_pos] == ';') { rt_scene_pos++; break; }
        if (rt_scene_text[rt_scene_pos] == 0) return 0;
        if (rt_scene_nobj >= RT_SCENE_MAX_OBJECTS) return 0;
        rt_scene_cur_obj = rt_scene_nobj;
        rt_scene_obj_begin[rt_scene_cur_obj] = rt_scene_nsp;

        if (!rt_color(color)) return 0;
        if (!rt_integer(&material)) return 0;
        if (!rt_scene_point(prevpos, &prevrad)) return 0;
        if (!rt_scene_add(color, material, prevpos, prevrad)) return 0;

        for (;;) {
            rt_skip_ws();
            if (rt_scene_text[rt_scene_pos] == ';') { rt_scene_pos++; break; }
            if (!rt_is_digit(rt_scene_text[rt_scene_pos])) return 0;
            if (!rt_integer(&count)) return 0;
            if (!rt_scene_point(pos, &radius)) return 0;
            for (i = 1; i <= count + 1; i++) {
                double t = (double)i / (double)(count + 1);
                double ip[3];
                for (k = 0; k < 3; k++)
                    ip[k] = prevpos[k] + (pos[k] - prevpos[k]) * t;
                if (!rt_scene_add(color, material, ip,
                                  prevrad + (radius - prevrad) * t))
                    return 0;
            }
            for (k = 0; k < 3; k++) prevpos[k] = pos[k];
            prevrad = radius;
        }
        rt_scene_obj_len[rt_scene_cur_obj] = rt_scene_nsp - rt_scene_obj_begin[rt_scene_cur_obj];
        rt_scene_nobj++;
    }

    w->numsp = rt_scene_nsp;
    w->sp = rt_scene_sp;

    if (!rt_integer(&nlamps)) return 0;
    if (nlamps < 0 || nlamps > rt_scene_maxlmp) return 0;
    w->numlmp = nlamps;
    w->lmp = rt_scene_lmp;
    for (i = 0; i < nlamps; i++) {
        if (!rt_scene_point(w->lmp[i].pos, &w->lmp[i].radius)) return 0;
        if (!rt_color(w->lmp[i].color)) return 0;
    }

    /* environment: <ground_0> <ground_1> <ambient> <sky_zenith> <sky_horizon> */
    if (!rt_color(w->horizon[0].color)) return 0;
    if (!rt_color(w->horizon[1].color)) return 0;
    if (!rt_color(w->illum)) return 0;
    if (!rt_color(w->skyzen)) return 0;
    if (!rt_color(w->skyhor)) return 0;

    for (i = 0; i < 2; i++) {
        w->horizon[i].normal[0] = 0.0;
        w->horizon[i].normal[1] = 0.0;
        w->horizon[i].normal[2] = 1.0;
    }

    rt_scene_expose(w);
    return 1;
}

/* Load `<path>` and parse it. Returns 1 on success. */
static int rt_scene_load(const char *path, struct rt_world *w,
                         struct rt_observer *o, int nx, int ny,
                         struct rt_sphere *sp, int maxsp,
                         struct rt_lamp *lmp, int maxlmp) {
    FILE *f = fopen(path, "rb");
    int n;
    if (!f) return 0;
    n = (int)fread(rt_scene_text, 1, RT_SCENE_MAX_BYTES - 1, f);
    fclose(f);
    if (n <= 0) return 0;
    rt_scene_text[n] = 0;
    rt_scene_len = n;
    rt_scene_pos = 0;
    rt_scene_sp = sp; rt_scene_maxsp = maxsp;
    rt_scene_lmp = lmp; rt_scene_maxlmp = maxlmp;
    rt_scene_nsp = 0;
    w->sp = sp; w->lmp = lmp; w->numsp = 0; w->numlmp = 0;
    return rt_scene_parse(w, o, nx, ny);
}

#endif /* JUGGLER_SCENE_C */
