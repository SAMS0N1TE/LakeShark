#include "room.h"
#include "lakeshark_app.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC optimize("O3")
#endif

#define NEAR .06f
#define FACES 3000
#define VERTS 3072
#define SUNMAP 128
#define LATER 600
#define MATS 48
#define TOP 0x80                /* a dot put on the finished picture: it keeps its ink in room_show */
enum { L_LINE, L_POINT, L_BALL };

typedef struct { uint8_t ink[8]; int n; float spec; bool unlit; } room_mat;
typedef struct {
    float a, b, c;              /* 1/depth = a x + b y + c */
    float back;                 /* the plane from the eye along its normal: normal . ray = back / depth */
    float base, sun, diffuse;   /* light everywhere on it; the sun's part; the sun's slant */
    float lamp[4];              /* strength x the lamp's height over the plane */
    l3_vec n;
    uint8_t lamps[4], nlamps, mat, ink, tag;
    bool even;                  /* one light all over it */
} room_face;

static struct {
    int w, h;
    float *iz;                  /* 1/depth, 0 for nothing */
    uint16_t *id;               /* the face that shows, from 1 */
    uint8_t *dots;
    uint16_t *pix;              /* room_image's */
    float *left, *right;        /* a face's ends in each row */
    room_face *face;
    l3_vec *v;                  /* a mesh's corners from the eye: across, up, ahead */
    l3_vec *p;                  /* and where they are */
    uint16_t *shade;            /* the sun's map */
    int faces;
    room_mat mat[MATS];
    int mats;
    l3_vec eye, fwd, right_, up;
    float fx, fy, ix, iy, cx, cy;
    l3_vec sun;
    float strength, ambient;
    struct { l3_vec at, from_eye; float strength, range, inv, d2; } lamp[4];
    uint8_t tag, line, rim_tag, rim;        /* of the faces to come; the outline, 0xFF for none */
    uint8_t fog_ink;
    float fog_from, fog_inv;
    /* the sun's map: its own axes, dots a metre, depth to number */
    bool shaded;
    l3_vec su, sv, map_sun;
    float s_k, su0, sv0, sz0, sz_k, bias;
    uint32_t cast_hash;
    bool open;                  /* between room_begin and room_end: what lies on the picture waits */
    struct { l3_vec a, b; float size; uint8_t kind, ink; } *later;
    int nlater;
} rm;

static void let_go(void) {
    free(rm.iz); free(rm.id); free(rm.dots); free(rm.left); free(rm.right); free(rm.face); free(rm.v); free(rm.p); free(rm.shade); free(rm.later); free(rm.pix);
    rm.pix = NULL; rm.iz = NULL; rm.id = NULL; rm.dots = NULL; rm.left = rm.right = NULL; rm.face = NULL; rm.v = rm.p = NULL; rm.shade = NULL; rm.later = NULL;
    rm.w = rm.h = rm.faces = rm.nlater = 0;
    rm.open = rm.shaded = false;
}
void room_close(void) {
    let_go();
    memset(&rm, 0, sizeof rm);
}
bool room_open(int cols, int rows) { return room_open_dots(cols * 2, rows * 3); }
bool room_open_dots(int w, int h) {
    if (rm.dots && rm.w == w && rm.h == h) return true;
    let_go();                   /* the materials stay */
    rm.cast_hash = 0;
    const size_t all = (size_t)w * (size_t)h;
    rm.iz = malloc(all * sizeof *rm.iz); rm.id = malloc(all * sizeof *rm.id); rm.dots = malloc(all);
    rm.left = malloc((size_t)h * sizeof *rm.left); rm.right = malloc((size_t)h * sizeof *rm.right);
    rm.face = malloc(FACES * sizeof *rm.face);
    rm.v = malloc(VERTS * sizeof *rm.v); rm.p = malloc(VERTS * sizeof *rm.p);
    rm.shade = malloc(SUNMAP * SUNMAP * sizeof *rm.shade);
    rm.later = malloc(LATER * sizeof *rm.later);
    if (!rm.later || !rm.iz || !rm.id || !rm.dots || !rm.left || !rm.right || !rm.face || !rm.v || !rm.p || !rm.shade) { let_go(); return false; }
    rm.w = w; rm.h = h;
    return true;
}
void room_size(int *w, int *h) { *w = rm.w; *h = rm.h; }
uint8_t *room_dots(void) { return rm.dots; }
int room_faces(void) { return rm.faces; }
int room_material(const uint8_t *inks, int n, float spec, bool unlit) {
    if (rm.mats >= MATS || n < 1 || n > 8) return 0;
    room_mat *m = &rm.mat[rm.mats];
    memset(m, 0, sizeof *m);
    memcpy(m->ink, inks, (size_t)n);
    m->n = n; m->spec = spec; m->unlit = unlit;
    return rm.mats++;
}

void room_sun(l3_vec dir, float strength, float ambient) { rm.sun = l3_norm(dir); rm.strength = strength; rm.ambient = ambient; }
void room_lamp(int k, l3_vec at, float strength, float range) {
    rm.lamp[k].at = at; rm.lamp[k].strength = strength; rm.lamp[k].range = range; rm.lamp[k].inv = 1 / (range * range);
}
void room_fog(uint8_t ink, float from, float to) { rm.fog_ink = ink; rm.fog_from = from; rm.fog_inv = 1 / (to - from); }

/* The boxes seen from the sun, as whole boxes: the nearest one's depth at every place. */
void room_shadows(const l3_vec *box, int n) {
    rm.shaded = false;
    if (!rm.shade || n < 1) return;
    uint32_t h = 2166136261u ^ (uint32_t)n;
    const uint8_t *raw = (const uint8_t *)box;
    for (size_t i = 0; i < (size_t)n * 2 * sizeof *box; i++) h = (h ^ raw[i]) * 16777619u;
    rm.shaded = true;
    if (h == rm.cast_hash && !memcmp(&rm.map_sun, &rm.sun, sizeof rm.sun)) return;
    rm.cast_hash = h;
    rm.map_sun = rm.sun;
    rm.su = l3_norm(l3_cross(rm.sun, fabsf(rm.sun.y) < .95f ? l3v(0, 1, 0) : l3v(1, 0, 0)));
    rm.sv = l3_cross(rm.su, rm.sun);
    float lo[3] = {1e9f, 1e9f, 1e9f}, hi[3] = {-1e9f, -1e9f, -1e9f};
    for (int i = 0; i < n * 8; i++) {
        const l3_vec c = box[i / 8 * 2], q = box[i / 8 * 2 + 1];
        const l3_vec p = l3v(c.x + (i & 1 ? q.x : -q.x), c.y + (i & 2 ? q.y : -q.y), c.z + (i & 4 ? q.z : -q.z));
        const float s[3] = {l3_dot(p, rm.su), l3_dot(p, rm.sv), l3_dot(p, rm.sun)};
        for (int k = 0; k < 3; k++) { lo[k] = fminf(lo[k], s[k]); hi[k] = fmaxf(hi[k], s[k]); }
    }
    const float wide = fmaxf(fmaxf(hi[0] - lo[0], hi[1] - lo[1]), .5f), deep = fmaxf(hi[2] - lo[2], .1f);
    rm.s_k = (SUNMAP - 2) / wide;
    rm.su0 = 1 - lo[0] * rm.s_k; rm.sv0 = 1 - lo[1] * rm.s_k;
    rm.sz_k = 60000 / deep; rm.sz0 = 1 - lo[2] * rm.sz_k;
    rm.bias = .012f + 1.2f / rm.s_k;
    memset(rm.shade, 0xFF, SUNMAP * SUNMAP * sizeof *rm.shade);
    for (int i = 0; i < n; i++) {
        const l3_vec c = box[i * 2], q = box[i * 2 + 1];
        const float half[3] = {q.x, q.y, q.z}, d[3] = {rm.sun.x, rm.sun.y, rm.sun.z}, mid[3] = {c.x, c.y, c.z};
        const float ru = (fabsf(rm.su.x) * q.x + fabsf(rm.su.y) * q.y + fabsf(rm.su.z) * q.z) * rm.s_k, rv = (fabsf(rm.sv.x) * q.x + fabsf(rm.sv.y) * q.y + fabsf(rm.sv.z) * q.z) * rm.s_k;
        const float mu = l3_dot(c, rm.su) * rm.s_k + rm.su0, mv = l3_dot(c, rm.sv) * rm.s_k + rm.sv0;
        for (int y = (int)fmaxf(0, mv - rv); y <= (int)(mv + rv) + 1 && y < SUNMAP; y++)
            for (int x = (int)fmaxf(0, mu - ru); x <= (int)(mu + ru) + 1 && x < SUNMAP; x++) {
                const l3_vec o = l3_add(l3_scale(rm.su, (x - rm.su0) / rm.s_k), l3_scale(rm.sv, (y - rm.sv0) / rm.s_k));
                const float from[3] = {o.x, o.y, o.z};
                float in = -1e9f, out = 1e9f;       /* along the sun's ray through this place */
                for (int k = 0; k < 3; k++) {
                    if (fabsf(d[k]) < 1e-5f) { if (fabsf(from[k] - mid[k]) > half[k]) in = 1e9f; continue; }
                    const float a = (mid[k] - half[k] - from[k]) / d[k], b = (mid[k] + half[k] - from[k]) / d[k];
                    in = fmaxf(in, fminf(a, b)); out = fminf(out, fmaxf(a, b));
                }
                if (in > out) continue;
                const uint16_t z = (uint16_t)fmaxf(0, fminf(65534, in * rm.sz_k + rm.sz0));
                uint16_t *m = &rm.shade[y * SUNMAP + x];
                if (z < *m) *m = z;
            }
    }
}

void room_tag(int tag) { rm.tag = (uint8_t)tag; }
void room_outline(int ink, int tag, int rim) { rm.line = ink < 0 ? 0xFF : (uint8_t)ink; rm.rim_tag = (uint8_t)tag; rm.rim = (uint8_t)rim; }

void room_begin(l3_vec eye, l3_vec fwd, float fov) {
    rm.eye = eye; rm.fwd = fwd;
    rm.right_ = l3_norm(l3_cross(fwd, l3v(0, 1, 0)));
    rm.up = l3_cross(rm.right_, fwd);
    int cw, ch;
    lap_cell_px(&cw, &ch);
    rm.fy = .5f * rm.h / tanf(fov * 3.14159265f / 360);
    rm.fx = rm.fy / (cw > 0 && ch > 0 ? cw * 1.5f / ch : 1);
    rm.ix = 1 / rm.fx; rm.iy = 1 / rm.fy;
    rm.cx = rm.w * .5f - .5f; rm.cy = rm.h * .5f - .5f;
    rm.faces = rm.nlater = 0;
    rm.open = true;
    rm.tag = 0;
    rm.line = 0xFF;
    memset(rm.iz, 0, (size_t)rm.w * (size_t)rm.h * sizeof *rm.iz);
    memset(rm.id, 0, (size_t)rm.w * (size_t)rm.h * sizeof *rm.id);
    for (int k = 0; k < 4; k++) { rm.lamp[k].from_eye = l3_sub(rm.lamp[k].at, eye); rm.lamp[k].d2 = l3_dot(rm.lamp[k].from_eye, rm.lamp[k].from_eye); }
}

/* One flat face of up to eight corners. v: from the eye, p: where they are, n: toward the eye, one long. */
__attribute__((noinline)) static void face(const l3_vec *v, const l3_vec *p, int n, l3_vec normal, int mat) {
    l3_vec cut[12];
    /* off one side of the glass with every corner: nothing to draw */
    const float ex = (rm.cx + 1) * rm.ix, ey = (rm.cy + 1) * rm.iy;
    int out = 31, front = 0;
    for (int i = 0; i < n; i++) {
        const l3_vec q = v[i];
        int o = q.z < NEAR ? 16 : 0;
        front += !o;
        if (q.x > ex * q.z) o |= 1; else if (-q.x > ex * q.z) o |= 2;
        if (q.y > ey * q.z) o |= 4; else if (-q.y > ey * q.z) o |= 8;
        out &= o;
    }
    if (out || rm.faces >= FACES) return;
    if (front < n) {
        int k = 0;
        for (int i = 0; i < n; i++) {
            const l3_vec a = v[i], b = v[(i + 1) % n];
            if (a.z >= NEAR) cut[k++] = a;
            if ((a.z >= NEAR) != (b.z >= NEAR)) cut[k++] = l3_add(a, l3_scale(l3_sub(b, a), (NEAR - a.z) / (b.z - a.z)));
        }
        if (k < 3) return;
        v = cut; n = k;
    }
    float top = 1e9f, low = -1e9f, x[12], y[12];
    for (int i = 0; i < n; i++) {
        const float k = 1 / v[i].z;
        x[i] = rm.cx + v[i].x * rm.fx * k; y[i] = rm.cy - v[i].y * rm.fy * k;
        top = fminf(top, y[i]); low = fmaxf(low, y[i]);
    }
    int y0 = (int)ceilf(fmaxf(top, 0)), y1 = (int)floorf(fminf(low, rm.h - 1));
    if (y0 > y1) return;
    for (int r = y0; r <= y1; r++) { rm.left[r] = 1e9f; rm.right[r] = -1e9f; }
    for (int i = 0; i < n; i++) {
        const int j = i + 1 < n ? i + 1 : 0;
        const bool down = y[i] < y[j];
        const float ax = down ? x[i] : x[j], ay = down ? y[i] : y[j], bx = down ? x[j] : x[i], by = down ? y[j] : y[i];
        int a = (int)ceilf(fmaxf(ay, 0)), b = (int)floorf(fminf(by, rm.h - 1));
        if (a > b) continue;
        const float step = by > ay ? (bx - ax) / (by - ay) : 0;
        float at = ax + (a - ay) * step;
        for (int r = a; r <= b; r++, at += step) {
            if (at < rm.left[r]) rm.left[r] = at;
            if (at > rm.right[r]) rm.right[r] = at;
        }
    }
    room_face *f = &rm.face[rm.faces];
    const room_mat *m = &rm.mat[mat];
    f->back = l3_dot(normal, l3_sub(p[0], rm.eye));
    if (f->back > -1e-5f) return;
    const float k = 1 / f->back;
    f->a = l3_dot(normal, rm.right_) * rm.ix * k;
    f->b = -l3_dot(normal, rm.up) * rm.iy * k;
    f->c = l3_dot(normal, rm.fwd) * k - f->a * rm.cx - f->b * rm.cy;
    const uint16_t id = (uint16_t)(rm.faces + 1);
    bool any = false;
    for (int r = y0; r <= y1; r++) {
        int a = (int)ceilf(fmaxf(rm.left[r], 0)), b = (int)floorf(fminf(rm.right[r], rm.w - 1));
        if (a > b) continue;
        float *z = &rm.iz[r * rm.w];
        uint16_t *own = &rm.id[r * rm.w];
        const float step = f->a, row = f->b * r + f->c;
        for (int i = a; i <= b; i++) {
            const float iz = step * i + row;
            if (iz > z[i] * 1.00002f) { z[i] = iz; own[i] = id; any = true; }      /* a hair: of two faces in one plane the first stays */
        }
    }
    if (!any) return;
    rm.faces++;
    /* what the light needs that is the same all over it */
    f->n = normal; f->mat = (uint8_t)mat; f->tag = rm.tag; f->nlamps = 0;
    f->ink = m->ink[m->n - 1];
    f->diffuse = fmaxf(0, -l3_dot(normal, rm.sun));
    f->sun = rm.strength * f->diffuse;
    f->base = rm.ambient;
    if (m->unlit || m->n == 1) { f->even = true; f->base = 1; f->sun = 0; return; }
    l3_vec lo = p[0], hi = p[0];
    for (int i = 1; i < (front < n ? 3 : n); i++) {
        lo = l3v(fminf(lo.x, p[i].x), fminf(lo.y, p[i].y), fminf(lo.z, p[i].z));
        hi = l3v(fmaxf(hi.x, p[i].x), fmaxf(hi.y, p[i].y), fmaxf(hi.z, p[i].z));
    }
    for (int i = 0; i < 4; i++) {
        if (!(rm.lamp[i].strength > 0)) continue;
        const l3_vec at = rm.lamp[i].at;
        const float over = l3_dot(normal, l3_sub(at, p[0])), range = rm.lamp[i].range;
        if (over <= 0 || over >= range) continue;
        const float dx = fmaxf(0, fmaxf(lo.x - at.x, at.x - hi.x)), dy = fmaxf(0, fmaxf(lo.y - at.y, at.y - hi.y)), dz = fmaxf(0, fmaxf(lo.z - at.z, at.z - hi.z));
        if (dx * dx + dy * dy + dz * dz >= range * range) continue;
        f->lamp[f->nlamps] = rm.lamp[i].strength * over;
        f->lamps[f->nlamps++] = (uint8_t)i;
    }
    if (!rm.shaded) { f->base += f->sun; if (!(m->spec > 0)) f->sun = 0; }
    f->even = !f->nlamps && !(f->sun > 0);
}

static l3_vec seen(l3_vec p) { p = l3_sub(p, rm.eye); return l3v(l3_dot(p, rm.right_), l3_dot(p, rm.up), l3_dot(p, rm.fwd)); }
void room_mesh(const l3_mesh *m, const l3_xform *at, int mat, bool both) {
    if (!m || m->nv > VERTS) return;
    for (int i = 0; i < m->nv; i++) { rm.p[i] = at ? l3_apply(at, m->v[i]) : m->v[i]; rm.v[i] = seen(rm.p[i]); }
    for (int i = 0; i < m->ntri; i++) {
        const uint16_t *t = &m->idx[i * 3];
        const l3_vec a = rm.p[t[0]], b = rm.p[t[1]], c = rm.p[t[2]];
        l3_vec n = l3_cross(l3_sub(b, a), l3_sub(c, a));
        const float facing = l3_dot(n, l3_sub(a, rm.eye)), len = l3_dot(n, n);
        const int own = m->mats && m->mats[i] < rm.mats ? m->mats[i] : mat;
        /* two halves of one flat piece go as one */
        const bool pair = i + 1 < m->ntri && t[3] == t[0] && t[4] == t[2] && (!m->mats || m->mats[i + 1] == m->mats[i]);
        if (len < 1e-14f) continue;
        n = l3_scale(n, 1 / sqrtf(len));
        if (pair) {
            const l3_vec d = rm.p[t[5]];
            if (fabsf(l3_dot(n, l3_sub(d, a))) < 1e-4f && l3_dot(n, l3_cross(l3_sub(c, a), l3_sub(d, a))) > 0 &&
                l3_dot(n, l3_cross(l3_sub(b, a), l3_sub(d, a))) > 0 && l3_dot(n, l3_cross(l3_sub(c, b), l3_sub(d, c))) > 0) {
                i++;
                if (facing >= 0 && !both) continue;
                const l3_vec v[4] = {rm.v[t[0]], rm.v[t[1]], rm.v[t[2]], rm.v[t[5]]}, p[4] = {a, b, c, d};
                face(v, p, 4, facing > 0 ? l3_scale(n, -1) : n, own);
                continue;
            }
        }
        if (facing >= 0 && !both) continue;
        const l3_vec v[3] = {rm.v[t[0]], rm.v[t[1]], rm.v[t[2]]}, p[3] = {a, b, c};
        face(v, p, 3, facing > 0 ? l3_scale(n, -1) : n, own);
    }
}
void room_disc(l3_vec c, l3_vec n, float r, int mat) {
    if (l3_dot(n, l3_sub(c, rm.eye)) >= 0) return;
    const l3_vec u = l3_norm(l3_cross(n, fabsf(n.y) < .9f ? l3v(0, 1, 0) : l3v(1, 0, 0))), w = l3_cross(n, u);
    l3_vec v[12], p[12];
    for (int half = 0; half < 2; half++) {      /* a face has at most eight corners: two halves of seven */
        for (int k = 0; k < 7; k++) {
            const float a = (half * 6 + k) * 3.14159265f / 6;
            p[k] = l3_add(c, l3_add(l3_scale(u, r * cosf(a)), l3_scale(w, r * sinf(a))));
            v[k] = seen(p[k]);
        }
        face(v, p, 7, n, mat);
    }
}

/* 1/sqrt without the root and the division, good to a few in a million. */
static inline float rsq(float x) {
    uint32_t b;
    memcpy(&b, &x, 4);
    b = 0x5f375a86u - (b >> 1);
    float r;
    memcpy(&r, &b, 4);
    r *= 1.5f - .5f * x * r * r;
    return r * (1.5f - .5f * x * r * r);
}
/* The 4 x 4 pattern of lap3d and lap_dots, as what is added before the ink is cut to a whole number. */
static float threshold(int x, int y) {
    const int a = x ^ y;
    return 1 - (2 * (((a & 1) << 3) | ((y & 1) << 2) | (a & 2) | ((y & 2) >> 1)) + 1) / 32.f;
}
static bool wait(int kind, l3_vec a, l3_vec b, float size, int ink) {
    if (!rm.open) return false;
    if (rm.nlater < LATER) { rm.later[rm.nlater].kind = (uint8_t)kind; rm.later[rm.nlater].a = a; rm.later[rm.nlater].b = b; rm.later[rm.nlater].size = size; rm.later[rm.nlater++].ink = (uint8_t)ink; }
    return true;
}
/* Another thing, another material or a step in depth beside a dot: lap3d's outline, one dot on either side of it. */
static bool apart(const room_face *f, float z, float iz, int k) {
    const int own = rm.id[k];
    if (!own) return true;
    const room_face *g = &rm.face[own - 1];
    return g == f ? false : g->tag != f->tag || g->mat != f->mat || fabsf(1 / rm.iz[k] - z) * iz > fmaxf(.08f * iz, .045f);
}
static void outline(void) {
    const int w = rm.w;
    for (int y = 1; y < rm.h - 1; y++) {
        const uint16_t *id = &rm.id[y * w];
        for (int x = 1; x < w - 1; x++) {
            const int own = id[x], k = y * w + x;
            if (!own || (id[x - 1] == own && id[x + 1] == own && id[x - w] == own && id[x + w] == own)) continue;
            const room_face *f = &rm.face[own - 1];
            if (rm.mat[f->mat].unlit) continue;
            const float iz = rm.iz[k], z = 1 / iz;
            if (!apart(f, z, iz, k - 1) && !apart(f, z, iz, k + 1) && !apart(f, z, iz, k - w) && !apart(f, z, iz, k + w)) continue;
            const bool rim = rm.rim && f->tag == rm.rim_tag && ((id[x - 1] ? rm.face[id[x - 1] - 1].tag : 0) != rm.rim_tag || (id[x - w] ? rm.face[id[x - w] - 1].tag : 0) != rm.rim_tag);
            rm.dots[k] = rim ? rm.rim : rm.line;
        }
    }
}
void room_end(void) {
    const float fog_near = rm.fog_from > 0 ? 1 / rm.fog_from : 1e9f;       /* nothing nearer is in it */
    for (int y = 0; y < rm.h; y++) {
        const uint16_t *id = &rm.id[y * rm.w];
        const float *iz = &rm.iz[y * rm.w];
        uint8_t *out = &rm.dots[y * rm.w];
        float dither[4];
        for (int k = 0; k < 4; k++) dither[k] = threshold(k, y);
        const float Y = (rm.cy - y) * rm.iy, one = 1 + Y * Y;
        const l3_vec row = l3_add(rm.fwd, l3_add(l3_scale(rm.up, Y), l3_scale(rm.right_, -rm.cx * rm.ix))), across = l3_scale(rm.right_, rm.ix);
        float lamp0[4], lamp1[4];
        for (int k = 0; k < 4; k++) { lamp0[k] = 2 * l3_dot(rm.lamp[k].from_eye, row); lamp1[k] = 2 * l3_dot(rm.lamp[k].from_eye, across); }
        const float su0 = l3_dot(rm.su, row) * rm.s_k, su1 = l3_dot(rm.su, across) * rm.s_k, sue = l3_dot(rm.su, rm.eye) * rm.s_k + rm.su0 + .5f;
        const float sv0 = l3_dot(rm.sv, row) * rm.s_k, sv1 = l3_dot(rm.sv, across) * rm.s_k, sve = l3_dot(rm.sv, rm.eye) * rm.s_k + rm.sv0 + .5f;
        const float sz0 = l3_dot(rm.sun, row), sz1 = l3_dot(rm.sun, across), sze = (l3_dot(rm.sun, rm.eye) - rm.bias) * rm.sz_k + rm.sz0;
        for (int x = 0; x < rm.w;) {
            const int own = id[x];
            int end = x + 1;
            while (end < rm.w && id[end] == own) end++;
            if (!own) { memset(&out[x], LAP_BLACK, (size_t)(end - x)); x = end; continue; }
            const room_face *f = &rm.face[own - 1];
            const room_mat *m = &rm.mat[f->mat];
            const float top = (float)(m->n - 1);
            const int start = x;
            if (f->even) {
                uint8_t ink[4];
                for (int k = 0; k < 4; k++) { const int i = (int)(fminf(f->base, 1) * top + dither[k]); ink[k] = m->ink[i < m->n ? i : m->n - 1]; }
                for (; x < end; x++) out[x] = ink[x & 3];
            } else {
                const int lamps = f->nlamps;
                const bool spec = m->spec > 0 && f->diffuse > 0, sun = f->sun > 0;
                for (; x < end; x++) {
                    const float z = 1 / iz[x], X = (x - rm.cx) * rm.ix, rr = one + X * X;
                    float light = f->base;
                    if (sun) {
                        bool lit = true;
                        if (rm.shaded) {
                            const int u = (int)(sue + z * (su0 + su1 * x)), v = (int)(sve + z * (sv0 + sv1 * x));
                            if ((unsigned)u < SUNMAP && (unsigned)v < SUNMAP) lit = sze + z * (sz0 + sz1 * x) * rm.sz_k <= rm.shade[v * SUNMAP + u];
                            if (lit) light += f->sun;
                        }
                        if (lit && spec) {
                            const float r = rsq(rr), s = (sz0 + sz1 * x) * r, g = f->diffuse - f->back * iz[x] * r;     /* half way between the sun and you */
                            if (g > 0) {
                                float h = g * rsq(fmaxf(2 + 2 * s, 1e-4f));
                                if (h > .8f) { h *= h; h *= h; h *= h; h *= h; h *= h; light += m->spec * h; }
                            }
                        }
                    }
                    for (int k = 0; k < lamps; k++) {
                        const int l = f->lamps[k];
                        const float d2 = rm.lamp[l].d2 - z * (lamp0[l] + lamp1[l] * x - z * rr), fall = 1 - d2 * rm.lamp[l].inv;
                        if (fall > 0) light += f->lamp[k] * fall * fall * rsq(d2);
                    }
                    const int i = (int)((light < 1 ? light : 1) * top + dither[x & 3]);
                    out[x] = m->ink[i < m->n ? i : m->n - 1];
                }
            }
            for (int i = start; i < end; i++)
                if (iz[i] < fog_near && (1 / iz[i] - rm.fog_from) * rm.fog_inv > 1 - dither[i & 3]) out[i] = rm.fog_ink;
        }
    }
    if (rm.line != 0xFF) outline();
    rm.open = false;
    for (int k = 0; k < rm.nlater; k++) {
        if (rm.later[k].kind == L_BALL) room_ball(rm.later[k].a, rm.later[k].size, rm.later[k].ink);
        else if (rm.later[k].kind == L_POINT) room_point(rm.later[k].a, rm.later[k].size, rm.later[k].ink);
        else room_line(rm.later[k].a, rm.later[k].b, rm.later[k].ink);
    }
}

bool room_project(l3_vec p, float *x, float *y) {
    const l3_vec q = seen(p);
    if (!rm.dots || q.z < NEAR) return false;
    *x = rm.cx + q.x * rm.fx / q.z; *y = rm.cy - q.y * rm.fy / q.z;
    return true;
}
void room_point(l3_vec p, float size, uint8_t ink) {
    if (wait(L_POINT, p, p, size, ink)) return;
    const l3_vec q = seen(p);
    if (q.z < NEAR) return;
    const float iz = 1 / q.z, x = rm.cx + q.x * rm.fx * iz, y = rm.cy - q.y * rm.fy * iz, r = size * .5f;
    if (!(x > -9 && y > -9 && x < rm.w + 9 && y < rm.h + 9)) return;
    const int x0 = (int)fmaxf(0, ceilf(x - r)), x1 = (int)fminf(rm.w - 1, floorf(x + r)), y0 = (int)fmaxf(0, ceilf(y - r)), y1 = (int)fminf(rm.h - 1, floorf(y + r));
    for (int j = y0; j <= y1; j++)
        for (int i = x0; i <= x1; i++)
            if ((i - x) * (i - x) + (j - y) * (j - y) <= r * r && iz > rm.iz[j * rm.w + i]) rm.dots[j * rm.w + i] = ink | TOP;
}
/* A small knob: lit as one round thing by the sun and the light round it. */
void room_ball(l3_vec c, float r, int mat) {
    if (wait(L_BALL, c, c, r, mat)) return;
    const l3_vec q = seen(c);
    if (q.z - r < NEAR) return;
    const float iz = 1 / q.z, x = rm.cx + q.x * rm.fx * iz, y = rm.cy - q.y * rm.fy * iz, rx = r * rm.fx * iz, ry = r * rm.fy * iz;
    const room_mat *m = &rm.mat[mat];
    for (int j = (int)fmaxf(0, ceilf(y - ry)); j <= (int)fminf(rm.h - 1, floorf(y + ry)); j++)
        for (int i = (int)fmaxf(0, ceilf(x - rx)); i <= (int)fminf(rm.w - 1, floorf(x + rx)); i++) {
            const float u = (i - x) / rx, v = (y - j) / ry, k = 1 - u * u - v * v;
            if (k < 0) continue;
            const float up = sqrtf(k), near = 1 / (q.z - r * up);
            if (near <= rm.iz[j * rm.w + i]) continue;
            const l3_vec n = l3_add(l3_add(l3_scale(rm.right_, u), l3_scale(rm.up, v)), l3_scale(rm.fwd, -up)), at = l3_add(c, l3_scale(n, r));
            float light = rm.ambient + rm.strength * fmaxf(0, -l3_dot(n, rm.sun));
            for (int l = 0; l < 4; l++) {
                if (!(rm.lamp[l].strength > 0)) continue;
                const l3_vec d = l3_sub(rm.lamp[l].at, at);
                const float d2 = l3_dot(d, d), fall = 1 - d2 * rm.lamp[l].inv, nl = l3_dot(n, d);
                if (fall > 0 && nl > 0) light += rm.lamp[l].strength * fall * fall * nl * rsq(d2);
            }
            const int s = (int)(fminf(light, 1) * (m->n - 1) + threshold(i, j));
            rm.dots[j * rm.w + i] = m->ink[s < m->n ? s : m->n - 1];
            rm.iz[j * rm.w + i] = near;
        }
}
void room_line(l3_vec a, l3_vec b, uint8_t ink) {
    if (wait(L_LINE, a, b, 0, ink)) return;
    const bool air = ink & ROOM_AIR, wide = ink & ROOM_WIDE;
    ink &= 15;
    l3_vec p = seen(a), q = seen(b);
    const float near = .1f;
    if (p.z < near && q.z < near) return;
    if (p.z < near) p = l3_add(p, l3_scale(l3_sub(q, p), (near - p.z) / (q.z - p.z)));
    if (q.z < near) q = l3_add(q, l3_scale(l3_sub(p, q), (near - q.z) / (p.z - q.z)));
    const float za = 1 / p.z, zb = 1 / q.z;
    const float x0 = rm.cx + rm.fx * p.x * za + .5f, y0 = rm.cy - rm.fy * p.y * za + .5f, x1 = rm.cx + rm.fx * q.x * zb + .5f, y1 = rm.cy - rm.fy * q.y * zb + .5f;
    float t0 = 0, t1 = 1;               /* only the part inside the picture is walked */
    const float dx = x1 - x0, dy = y1 - y0, dir[4] = {-dx, dx, -dy, dy}, room[4] = {x0, rm.w - .01f - x0, y0, rm.h - .01f - y0};
    for (int k = 0; k < 4; k++) {
        if (fabsf(dir[k]) < 1e-6f) { if (room[k] < 0) return; continue; }
        const float t = room[k] / dir[k];
        if (dir[k] < 0) t0 = fmaxf(t0, t); else t1 = fminf(t1, t);
    }
    if (t0 >= t1) return;
    const int n = (int)(fmaxf(fabsf(dx), fabsf(dy)) * (t1 - t0)) + 1, beside = !wide ? 0 : fabsf(dx) > fabsf(dy) ? rm.w : 1, all = rm.w * rm.h;
    const float step = (t1 - t0) / n, sx = dx * step, sy = dy * step, sz = (zb - za) * step;
    float x = x0 + dx * t0, y = y0 + dy * t0, z = za + (zb - za) * t0;
    for (int i = 0; i <= n; i++, x += sx, y += sy, z += sz) {
        const int k = (int)y * rm.w + (int)x;
        if (x < 0 || y < 0 || x >= rm.w || y >= rm.h) continue;
        const float there = rm.iz[k];
        if (air ? there * .985f < z : fabsf(there - z) < (.035f + .02f * z) * there) {
            rm.dots[k] = ink | TOP;
            if (wide && k + beside < all && rm.iz[k + beside] * .985f < z) rm.dots[k + beside] = ink | TOP;
        }
    }
}

/* As a picture: finer dots than characters have, and a cell not held to two inks. */
void room_image(int x, int y, int cols, int rows) {
    static uint32_t serial;
    if (!rm.pix && !(rm.pix = malloc((size_t)rm.w * (size_t)rm.h * sizeof *rm.pix))) return;
    uint16_t ink[16];
    for (int i = 0; i < 16; i++) ink[i] = lap_palette(i);
    for (int i = 0, n = rm.w * rm.h; i < n; i++) rm.pix[i] = ink[rm.dots[i] & 15];
    lap_image(x, y, cols, rows, rm.pix, rm.w, rm.h, ++serial);
}

/* Six dots a cell, two inks a cell. Where a line crosses dither there are three: the line
   keeps its ink and the dither round it goes to the ink it has most of. */
void room_show(int x, int y) {
    static const uint8_t bright[16] = {0, 9, 13, 16, 10, 11, 13, 21, 8, 17, 23, 26, 20, 20, 25, 31};
    for (int r = 0; r < rm.h / 3; r++) {
        const uint8_t *d = &rm.dots[r * 3 * rm.w];
        for (int c = 0; c < rm.w / 2; c++, d += 2) {
            const uint8_t q[6] = {d[0], d[1], d[rm.w], d[rm.w + 1], d[rm.w * 2], d[rm.w * 2 + 1]};
            const int one = q[0] & 15;
            int two = one, more = 0, some = 0;
            for (int i = 1; i < 6; i++) {
                const int ink = q[i] & 15;
                if (ink == one) continue;
                if (two == one) two = ink;
                if (ink == two) some |= 1 << i; else more = 1;
            }
            if (!more) {        /* nearly every cell */
                lap_put_cell(x + c, y + r, LAP_SEXT(some ? some : 0x3F), some ? LAP_ATTR(two, one) : LAP_ATTR(one, 0));
                continue;
            }
            unsigned top = 0;
            for (int i = 0; i < 6; i++) if (q[i] & TOP) top |= 1u << (q[i] & 15);
            uint8_t n[16] = {0};
            for (int i = 0; i < 6; i++) n[q[i] & 15] += q[i] & TOP ? 9 : 2;
            int a = -1, b = -1;         /* most, brighter first where two are the same; then the next */
            for (int i = 15; i >= 0; i--) if (n[i] && (a < 0 || n[i] > n[a])) a = i;
            for (int i = 15; i >= 0; i--) if (n[i] && i != a && (b < 0 || n[i] > n[b])) b = i;
            int bits = 0;
            for (int i = 0; i < 6; i++) {
                const int ink = q[i] & 15;
                bool up = ink == a;
                if (!up && ink != b)        /* left out: never to a line, else to the one nearer in brightness */
                    up = top >> a & 1 ? false : top >> b & 1 ? true : abs(bright[ink] - bright[a]) <= abs(bright[ink] - bright[b]);
                bits |= up << i;
            }
            lap_put_cell(x + c, y + r, LAP_SEXT(bits), LAP_ATTR(a, b));
        }
    }
}
