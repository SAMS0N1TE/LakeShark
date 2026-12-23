/* See wd_route.h. */
#include "wd_route.h"

#if LS_TUI_HAS_COMPACT
#include "wd_core.h"
#include "wd_feed.h"
#include "../ls_deskui.h"
#include "../ls_map_ink.h"
#include "esp_attr.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define INK(c) TUI_ATTR((c), TUI_BLACK)
#define LIT(c) TUI_ATTR((c) | TUI_BRIGHT, TUI_BLACK)
#define DIM    TUI_ATTR(TUI_BLACK | TUI_BRIGHT, TUI_BLACK)

/* Metres east and south to dots: one scale both ways, a braille dot being as
   wide as it is tall. */
typedef struct { float x0, z0, k; int ox, oy, w, h; } view_t;
static view_t s_v;
static tui_rect s_r;                    /* where the last live route stands, for a click */

static void fit(view_t *v, tui_rect r, float lx, float hx, float lz, float hz)
{
    const float w = r.w * 2.f - 16, h = r.h * 4.f - 20;     /* room for the beads and the names */
    float dx = hx - lx, dz = hz - lz;
    if (dx < 120) { lx -= (120 - dx) / 2; dx = 120; }       /* standing still: a street's width, not a point */
    if (dz < 120) { lz -= (120 - dz) / 2; dz = 120; }
    v->k = w / dx < h / dz ? w / dx : h / dz;
    v->x0 = lx; v->z0 = lz;
    v->w = r.w * 2; v->h = r.h * 4;
    v->ox = (int)((v->w - dx * v->k) / 2);
    v->oy = (int)((v->h - dz * v->k) / 2);
}
static inline int dot_x(const view_t *v, float x) { return v->ox + (int)lrintf((x - v->x0) * v->k); }
static inline int dot_y(const view_t *v, float z) { return v->oy + (int)lrintf((z - v->z0) * v->k); }

/* The scale: the largest round distance under a quarter of the width. */
static void scale(tui_surface *sf, tui_rect r, const view_t *v, bool imperial)
{
    static const float MI[] = { 100 * .3048f, 250 * .3048f, 500 * .3048f, 1000 * .3048f, 804.67f, 1609.34f, 3218.7f, 8046.7f, 16093.4f, 32186.9f, 80467.f };
    static const char *const MIN[] = { "100 ft", "250 ft", "500 ft", "1000 ft", "1/2 mi", "1 mi", "2 mi", "5 mi", "10 mi", "20 mi", "50 mi" };
    static const float KM[] = { 25, 50, 100, 250, 500, 1000, 2000, 5000, 10000, 20000, 50000 };
    static const char *const KMN[] = { "25 m", "50 m", "100 m", "250 m", "500 m", "1 km", "2 km", "5 km", "10 km", "20 km", "50 km" };
    const float *d = imperial ? MI : KM;
    int i = 0;
    while (i < 10 && d[i + 1] * v->k / 2 <= r.w / 4.f) i++;
    int w = (int)lrintf(d[i] * v->k / 2);
    if (w < 2 || w > r.w - 12) return;
    const int y = r.y + r.h - 1, x = r.x + 1;
    tui_put_char(sf, r, x, y, '|', LIT(TUI_WHITE));
    for (int c = 1; c < w; c++) tui_put_char(sf, r, x + c, y, '-', INK(TUI_WHITE));
    tui_put_char(sf, r, x + w, y, '|', LIT(TUI_WHITE));
    tui_put_str(sf, r, x + w + 2, y, (imperial ? MIN : KMN)[i], INK(TUI_WHITE));
    tui_put_str(sf, r, r.x + r.w - 2, r.y, "N", LIT(TUI_WHITE));
    tui_put_str(sf, r, r.x + r.w - 2, r.y + 1, "^", INK(TUI_WHITE));
}

/* A name beside a dot, turned to the side with room. */
static void tag(tui_surface *sf, tui_rect r, int dx, int dy, const char *s, uint8_t at)
{
    const int n = (int)strlen(s), c = r.x + dx / 2;
    int x = c + 2, y = r.y + dy / 4;
    if (x + n > r.x + r.w) x = c - 1 - n;
    if (x < r.x) x = r.x;
    if (y < r.y) y = r.y;
    if (y >= r.y + r.h) y = r.y + r.h - 1;
    tui_put_str(sf, r, x, y, s, at);
}

/* What was heard strongest in each cell of the picture. */
#define BEADS (200 * 60)
typedef struct { uint8_t n, kind, sec, hit; } bead_t;
static EXT_RAM_BSS_ATTR bead_t s_bead[BEADS];

static void bead(int cx, int cy, int n, uint8_t at)
{
    const int rad = n >= 40 ? 4 : n >= 16 ? 3 : n >= 5 ? 2 : n >= 2 ? 1 : 0;
    for (int y = -rad; y <= rad; y++)
        for (int x = -rad; x <= rad; x++)
            if (x * x + y * y <= rad * rad) ls_ink_dot(cx + x, cy + y, at, 3);
}

void wd_route_live(tui_surface *sf, tui_rect r, const uint16_t *order, int n, int sel, const char *sel_name, bool imperial, uint8_t (*hue)(int, int))
{
    ls_dui_art_begin(sf, r, true);
    r = ls_dui_art_ground(sf, r);
    s_r = r;
    if (r.w < 20 || r.h < 6 || r.w * r.h > BEADS) { ls_dui_art_end(); s_r.w = 0; return; }
    wd_lock();
    const wd_stats_t *st = wd_stats();
    const int nt = wd_trail_count();
    float lx = st->x, hx = st->x, lz = st->z, hz = st->z;
    for (int i = 0; i < nt; i++) {
        const wd_pt_t *p = wd_trail_at(i);
        if (p->x < lx) lx = p->x;
        if (p->x > hx) hx = p->x;
        if (p->z < lz) lz = p->z;
        if (p->z > hz) hz = p->z;
    }
    if (!st->origin) {
        wd_unlock();
        s_r.w = 0;
        ls_dui_empty(sf, r, "The route starts at the first GPS fix.", NULL);
        ls_dui_art_end();
        return;
    }
    fit(&s_v, r, lx, hx, lz, hz);
    memset(s_bead, 0, (size_t)(r.w * r.h) * sizeof(s_bead[0]));
    int sx = 0, sy = 0;
    bool picked = false;
    char name[24] = "";
    for (int i = 0; i < n; i++) {
        const wd_dev_t *e = wd_dev_at(order[i]);
        if (!e || !(e->flags & WD_F_PLACED)) continue;
        const int dx = dot_x(&s_v, e->x), dy = dot_y(&s_v, e->z);
        if (dx < 0 || dy < 0 || dx >= s_v.w || dy >= s_v.h) continue;
        if (order[i] == sel) {
            picked = true; sx = dx; sy = dy;
            snprintf(name, sizeof(name), "%.23s", sel_name && *sel_name ? sel_name : wd_kind_name(e->kind));
        }
        bead_t *b = &s_bead[dy / 4 * r.w + dx / 2];
        if (b->n < 255) b->n++;
        const uint8_t hit = (e->tags & WD_HIT_TAGS) != 0;
        /* the bead takes the colour of the rarest thing in it */
        if (b->n == 1 || hit > b->hit || (hit == b->hit && e->kind > b->kind)) {
            b->kind = e->kind; b->sec = (uint8_t)(e->kind == WD_WIFI ? wd_sec_class(e->auth) : 0); b->hit = hit;
        }
    }
    if (ls_ink_begin_braille(r)) {
        int px = 0, py = 0;
        for (int i = 0; i < nt; i++) {
            const wd_pt_t *p = wd_trail_at(i);
            const int x = dot_x(&s_v, p->x), y = dot_y(&s_v, p->z);
            if (i && x == px && y == py) continue;
            if (i) ls_ink_line(px, py, x, y, INK(TUI_YELLOW), 1, 0); else ls_ink_dot(x, y, INK(TUI_YELLOW), 1);
            px = x; py = y;
        }
        if (nt) ls_ink_line(px, py, dot_x(&s_v, st->x), dot_y(&s_v, st->z), INK(TUI_YELLOW), 1, 0);
        for (int cy = 0; cy < r.h; cy++)
            for (int cx = 0; cx < r.w; cx++) {
                const bead_t *b = &s_bead[cy * r.w + cx];
                if (b->n) bead(cx * 2 + 1, cy * 4 + 2, b->n, b->hit ? LIT(TUI_RED) : LIT(hue(b->kind, b->sec)));
            }
        if (picked) {
            ls_ink_ellipse(sx, sy, 8, 8, LIT(TUI_WHITE), 6, 0);
            ls_ink_ellipse(sx, sy, 9, 9, LIT(TUI_WHITE), 6, 0);
        }
        ls_ink_flush(sf, tui_rect_make(0, 0, 0, 0));
    }
    const int cx = dot_x(&s_v, st->x), cy = dot_y(&s_v, st->z);
    if (nt) { const wd_pt_t *p = wd_trail_at(0); tag(sf, r, dot_x(&s_v, p->x), dot_y(&s_v, p->z), "START", INK(TUI_GREEN)); }
    static const char ARROW[8] = { '^', '/', '>', '\\', 'v', '/', '<', '\\' };
    const char car = st->heading < 0 ? '@' : ARROW[(int)(st->heading / 45.f + .5f) & 7];
    tui_put_char(sf, r, r.x + cx / 2, r.y + cy / 4, car, TUI_ATTR(TUI_BLACK, TUI_YELLOW | TUI_BRIGHT));
    if (picked) tag(sf, r, sx + 10, sy, name, LIT(TUI_WHITE));
    wd_unlock();
    scale(sf, r, &s_v, imperial);
    ls_dui_art_end();
}

int wd_route_hit(const uint16_t *order, int n, int col, int row)
{
    if (s_r.w <= 0 || !tui_rect_contains(s_r, col, row)) return -1;
    const int mx = (col - s_r.x) * 2 + 1, my = (row - s_r.y) * 4 + 2;
    int best = -1, bd = 12 * 12 + 1, bs = -999;
    wd_lock();
    for (int i = 0; i < n; i++) {
        const wd_dev_t *e = wd_dev_at(order[i]);
        if (!e || !(e->flags & WD_F_PLACED)) continue;
        const int dx = dot_x(&s_v, e->x) - mx, dy = dot_y(&s_v, e->z) - my;
        int d = dx * dx + dy * dy;
        if (d < 10) d = 9;                      /* the same bead: the strongest of it */
        if (d < bd || (d == bd && e->rssi > bs)) { bd = d; bs = e->rssi; best = i; }
    }
    wd_unlock();
    return best;
}

/* ------------------------------------------------------ a saved drive -- */

#define PTS 2048
typedef struct { float x, z; } pt_t;
static EXT_RAM_BSS_ATTR pt_t s_pt[PTS];
static struct {
    char stem[WD_STEM];
    FILE *f;
    int n, skip, step;                      /* a full buffer keeps every other point */
    long at, size;
    double la0, lo0;
    float cosla, lx, hx, lz, hz;
    bool done;
} S;

void wd_route_leave(void)
{
    if (S.f) { fclose(S.f); S.f = NULL; S.stem[0] = 0; }
}

static void read_slice(size_t budget)
{
    char line[256];
    size_t used = 0;
    while (used < budget && S.f) {
        if (!fgets(line, sizeof(line), S.f)) { fclose(S.f); S.f = NULL; S.done = true; break; }
        used += strlen(line);
        const char *t = strstr(line, "<trkpt lat=\"");
        if (!t) continue;
        char *end;
        const double la = strtod(t + 12, &end);
        const char *l = strstr(end, "lon=\"");
        if (!l) continue;
        const double lo = strtod(l + 5, NULL);
        if (S.skip++ % S.step) continue;
        if (!S.n) { S.la0 = la; S.lo0 = lo; S.cosla = cosf((float)(la * 0.017453292519943295)); }
        const float x = (float)((lo - S.lo0) * 111320.0) * S.cosla, z = (float)((S.la0 - la) * 111320.0);
        if (S.n == PTS) {
            for (int i = 0; i < PTS / 2; i++) s_pt[i] = s_pt[2 * i];
            S.n = PTS / 2;
            S.step *= 2;
        }
        if (!S.n || x < S.lx) S.lx = x;
        if (!S.n || x > S.hx) S.hx = x;
        if (!S.n || z < S.lz) S.lz = z;
        if (!S.n || z > S.hz) S.hz = z;
        s_pt[S.n++] = (pt_t){ x, z };
    }
    S.at += (long)used;
}

void wd_route_saved(tui_surface *sf, tui_rect r, const char *stem, bool imperial)
{
    if (strcmp(S.stem, stem)) {
        char p[160];
        if (S.f) fclose(S.f);
        memset(&S, 0, sizeof(S));
        S.step = 1;
        snprintf(S.stem, sizeof(S.stem), "%s", stem);
        S.f = wd_drive_path(p, sizeof(p), stem, "gpx", false) ? fopen(p, "r") : NULL;
        if (S.f) { fseek(S.f, 0, SEEK_END); S.size = ftell(S.f); rewind(S.f); }
        else S.done = true;
    }
    read_slice(32 * 1024);
    ls_dui_art_begin(sf, r, true);
    r = ls_dui_art_ground(sf, r);
    if (S.n < 2) {
        ls_dui_empty(sf, r, S.done ? "This drive has no track." : "Reading the track", NULL);
        ls_dui_art_end();
        return;
    }
    view_t v;
    fit(&v, r, S.lx, S.hx, S.lz, S.hz);
    if (ls_ink_begin_braille(r)) {
        int px = dot_x(&v, s_pt[0].x), py = dot_y(&v, s_pt[0].z);
        for (int i = 1; i < S.n; i++) {
            const int x = dot_x(&v, s_pt[i].x), y = dot_y(&v, s_pt[i].z);
            if (x == px && y == py) continue;
            ls_ink_line(px, py, x, y, LIT(TUI_YELLOW), 1, 0);
            px = x; py = y;
        }
        ls_ink_flush(sf, tui_rect_make(0, 0, 0, 0));
    }
    const pt_t a = s_pt[0], b = s_pt[S.n - 1];
    tag(sf, r, dot_x(&v, a.x), dot_y(&v, a.z), "START", LIT(TUI_GREEN));
    if (S.done) tag(sf, r, dot_x(&v, b.x), dot_y(&v, b.z), "END", LIT(TUI_RED));
    else if (S.size > 0) {
        char t[32];
        snprintf(t, sizeof(t), "reading %d%%", (int)(S.at * 100LL / S.size));
        tui_put_str(sf, r, r.x + 1, r.y, t, DIM);
    }
    scale(sf, r, &v, imperial);
    ls_dui_art_end();
}
#endif
