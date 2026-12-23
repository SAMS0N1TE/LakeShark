#include "ls_trip.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif
#define CLIMB_STEP 4.0f          /* metres a height must pass before it counts */

double ls_trip_metres(double lat0, double lon0, double lat1, double lon1)
{
    const double r = M_PI / 180, a = (lat1 - lat0) * r, b = (lon1 - lon0) * r;
    const double h = sin(a / 2) * sin(a / 2) + cos(lat0 * r) * cos(lat1 * r) * sin(b / 2) * sin(b / 2);
    return 2 * 6371008.8 * asin(sqrt(h > 1 ? 1 : h));
}

void ls_trip_reset(ls_trip_t *t)
{
    memset(t, 0, sizeof(*t));
    t->path_step_m = 5;
    t->fine.every_ms = 1000;
    t->coarse.every_ms = 15000;
}

static void hist_push(ls_trip_hist_t *h)
{
    ls_trip_sample_t *v = &h->v[h->at];
    if (h->sum_n) {
        const float a = h->sum_alt / h->sum_n * 10;
        v->alt_dm = (int16_t)(a > 32000 ? 32000 : a < -32000 ? -32000 : a);
        const float s = h->top_speed * 100;
        v->speed_cms = (uint16_t)(s > 65000 ? 65000 : s < 0 ? 0 : s);
    } else { v->alt_dm = INT16_MIN; v->speed_cms = 0; }
    h->at = (uint16_t)((h->at + 1) % LS_TRIP_HIST);
    if (h->n < LS_TRIP_HIST) h->n++;
    h->sum_n = 0; h->sum_alt = h->top_speed = 0;
}
static void hist_clock(ls_trip_hist_t *h, uint32_t ms)
{
    if (!h->any) { h->any = true; h->due_ms = ms + h->every_ms; return; }
    int guard = LS_TRIP_HIST;
    while ((int32_t)(ms - h->due_ms) >= 0 && guard--) { hist_push(h); h->due_ms += h->every_ms; }
    if ((int32_t)(ms - h->due_ms) >= 0) h->due_ms = ms + h->every_ms;
}
static void hist_add(ls_trip_hist_t *h, float alt, float mps)
{
    h->sum_alt += alt; h->sum_n++;
    if (mps > h->top_speed) h->top_speed = mps;
}
bool ls_trip_hist_at(const ls_trip_hist_t *h, int i, float *alt_m, float *mps)
{
    if (i < 0 || i >= h->n) return false;
    const ls_trip_sample_t *v = &h->v[(h->at + LS_TRIP_HIST - 1 - i) % LS_TRIP_HIST];
    if (v->alt_dm == INT16_MIN) return false;
    if (alt_m) *alt_m = v->alt_dm / 10.0f;
    if (mps) *mps = v->speed_cms / 100.0f;
    return true;
}

void ls_trip_blank(ls_trip_t *t, uint32_t ms) { hist_clock(&t->fine, ms); hist_clock(&t->coarse, ms); }

/* A path point, and every second one dropped when there is no more room: a
   long trip keeps its shape and loses only its smallest corners. */
static void path_add(ls_trip_t *t, double lat, double lon, bool start)
{
    if (t->npath && !start) {
        const ls_trip_pt_t *p = &t->path[t->npath - 1];
        if (ls_trip_metres(p->lat_e7 / 1e7, p->lon_e7 / 1e7, lat, lon) < t->path_step_m) return;
    }
    if (t->npath == LS_TRIP_PATH) {
        int k = 1;
        for (int i = 1; i < LS_TRIP_PATH; i++)
            if (!(i & 1) || t->path[i].start) t->path[k++] = t->path[i];
        if (k >= LS_TRIP_PATH) return;
        t->npath = (uint16_t)k;
        t->path_step_m *= 2;
    }
    t->path[t->npath++] = (ls_trip_pt_t){ (int32_t)lround(lat * 1e7), (int32_t)lround(lon * 1e7), start };
}

static float middle(float a, float b, float c)
{
    return a > b ? (b > c ? b : a > c ? c : a) : (a > c ? a : b > c ? c : b);
}

void ls_trip_fix(ls_trip_t *t, uint32_t ms, double lat, double lon, float alt, float mps, float hdop)
{
    ls_trip_blank(t, ms);
    if (!isfinite(lat) || !isfinite(lon) || !(hdop <= 8)) return;
    if (!isfinite(mps) || mps < 0) mps = 0;
    if (!isfinite(alt)) alt = t->alt_now;
    hist_add(&t->fine, alt, mps);
    hist_add(&t->coarse, alt, mps);
    if (!t->started) {
        t->started = true;
        t->start_ms = t->last_ms = t->at_ms = ms;
        t->at_lat = t->from_lat = lat; t->at_lon = t->from_lon = lon;
        t->alt_lo = t->alt_hi = t->alt_now = t->alt_low = t->alt_ref = alt;
        t->sp[0] = t->sp[1] = t->sp[2] = 0;
        t->fixes = 1;
        path_add(t, lat, lon, true);
        return;
    }
    const uint32_t dt = ms - t->last_ms;
    t->last_ms = ms;
    t->fixes++;
    /* One wild speed is not the fastest: the middle of three. */
    t->sp[0] = t->sp[1]; t->sp[1] = t->sp[2]; t->sp[2] = mps;
    const float sp = middle(t->sp[0], t->sp[1], t->sp[2]);
    if (sp > t->max_mps) t->max_mps = sp;
    /* The height, eased over some seconds, then in steps. */
    t->alt_low += (alt - t->alt_low) * (dt >= 6000 ? 1 : dt / 6000.0f);
    t->alt_now = alt;
    if (t->alt_low < t->alt_lo) t->alt_lo = t->alt_low;
    if (t->alt_low > t->alt_hi) t->alt_hi = t->alt_low;
    if (t->alt_low - t->alt_ref >= CLIMB_STEP) { t->climb_m += t->alt_low - t->alt_ref; t->alt_ref = t->alt_low; }
    else if (t->alt_ref - t->alt_low >= CLIMB_STEP) { t->drop_m += t->alt_ref - t->alt_low; t->alt_ref = t->alt_low; }
    /* Distance goes from anchor to anchor, further apart when the fix is poor. */
    const double gate = fmax(4.0, 3.0 * hdop), moved = ls_trip_metres(t->at_lat, t->at_lon, lat, lon);
    const bool gap = dt > 15000;
    if (moved >= gate) {
        t->dist_m += moved;
        t->at_lat = lat; t->at_lon = lon; t->at_ms = ms;
        path_add(t, lat, lon, gap && moved > 200);
        t->moving = true;
    } else if (ms - t->at_ms > 8000 && mps < 0.5f) t->moving = false;
    if (gap) return;                    /* no one knows how the time went */
    if (t->moving) t->moving_ms += dt; else t->still_ms += dt;
}

float ls_trip_average(const ls_trip_t *t) { return t->moving_ms ? (float)(t->dist_m * 1000.0 / t->moving_ms) : 0; }

/* ---- a GPX file ---- */

void ls_trip_sum_begin(ls_trip_sum_t *s) { memset(s, 0, sizeof(*s)); s->every = 1; }

static bool attr(const char *tag, const char *name, double *v)
{
    const char *p = strstr(tag, name);
    if (!p) return false;
    p += strlen(name);
    while (*p == ' ' || *p == '=') p++;
    if (*p != '"' && *p != '\'') return false;
    char *e;
    *v = strtod(p + 1, &e);
    return e != p + 1 && isfinite(*v);
}
static int64_t iso(const char *p)
{
    int y, mo, d, h, mi, se;
    if (sscanf(p, "%d-%d-%dT%d:%d:%d", &y, &mo, &d, &h, &mi, &se) != 6 || y < 1970 || mo < 1 || mo > 12 || d < 1 || d > 31) return 0;
    y -= mo <= 2;
    const int64_t era = y / 400, yoe = y - era * 400, doy = (153 * (mo + (mo > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    return (era * 146097 + yoe * 365 + yoe / 4 - yoe / 100 + doy - 719468) * 86400 + h * 3600 + mi * 60 + se;
}
static void sum_point(ls_trip_sum_t *s)
{
    if (!s->has) return;
    s->has = false;
    const bool first = !s->points || s->brk;
    const int32_t la = (int32_t)lround(s->lat * 1e7), lo = (int32_t)lround(s->lon * 1e7);
    if (!s->points) {
        s->lat_lo = s->lat_hi = la; s->lon_lo = s->lon_hi = lo;
        s->alt_lo = s->alt_hi = s->alt_ref = s->alt;
        s->first = s->t;
    }
    if (la < s->lat_lo) s->lat_lo = la;
    if (la > s->lat_hi) s->lat_hi = la;
    if (lo < s->lon_lo) s->lon_lo = lo;
    if (lo > s->lon_hi) s->lon_hi = lo;
    if (s->alt < s->alt_lo) s->alt_lo = s->alt;
    if (s->alt > s->alt_hi) s->alt_hi = s->alt;
    if (s->alt - s->alt_ref >= CLIMB_STEP) { s->climb_m += s->alt - s->alt_ref; s->alt_ref = s->alt; }
    else if (s->alt_ref - s->alt >= CLIMB_STEP) { s->drop_m += s->alt_ref - s->alt; s->alt_ref = s->alt; }
    if (!first) {
        const double m = ls_trip_metres(s->plat, s->plon, s->lat, s->lon);
        const int64_t dt = s->t && s->pt_t ? s->t - s->pt_t : 0;
        s->dist_m += m;
        if (dt > 0 && dt < 3600) {
            const float v = (float)(m / dt);
            if (v > s->max_mps && v < 350) s->max_mps = v;
            if (v >= 0.3f) s->moving_s += (uint32_t)dt;
        }
    }
    if (s->t) s->last = s->t;
    s->plat = s->lat; s->plon = s->lon; s->pt_t = s->t;
    if (first || ++s->skip >= s->every) {
        if (s->npt == LS_TRIP_SUM_PTS) {
            int k = 0;
            for (int i = 0; i < s->npt; i++) if (!(i & 1) || s->pt[i].start) s->pt[k++] = s->pt[i];
            s->npt = k < LS_TRIP_SUM_PTS ? k : LS_TRIP_SUM_PTS - 1;
            s->every *= 2;
        }
        s->pt[s->npt].lat_e7 = la; s->pt[s->npt].lon_e7 = lo;
        s->pt[s->npt].alt = (int16_t)s->alt; s->pt[s->npt].start = first;
        s->npt++;
        s->skip = 0;
    }
    s->points++;
    s->brk = false;
}
static void sum_tag(ls_trip_sum_t *s)
{
    const char *t = s->tag;
    if (!strncmp(t, "trkpt", 5) || !strncmp(t, "rtept", 5)) {
        double la, lo;
        s->has = attr(t, "lat", &la) && attr(t, "lon", &lo) && fabs(la) <= 90 && fabs(lo) <= 180;
        if (s->has) { s->lat = la; s->lon = lo; s->t = 0; }
        if (s->tn && t[s->tn - 1] == '/') sum_point(s);      /* <trkpt .../> */
    } else if (!strncmp(t, "/trkpt", 6) || !strncmp(t, "/rtept", 6)) sum_point(s);
    else if (!strncmp(t, "/ele", 4)) { if (s->has) s->alt = strtof(s->text, NULL); }
    else if (!strncmp(t, "/time", 5)) { if (s->has) s->t = iso(s->text); }
    else if (!strncmp(t, "/name", 5)) { if (!s->name[0] && s->text[0]) snprintf(s->name, sizeof(s->name), "%.39s", s->text); }
    else if (!strncmp(t, "trkseg", 6)) s->brk = true;
    s->xn = 0; s->text[0] = 0;
}
void ls_trip_sum_feed(ls_trip_sum_t *s, const char *d, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        const char c = d[i];
        if (c == '<') { s->intag = true; s->tn = 0; continue; }
        if (s->intag) {
            if (c == '>') { s->tag[s->tn] = 0; s->intag = false; sum_tag(s); }
            else if (s->tn < sizeof(s->tag) - 1) s->tag[s->tn++] = c == '\n' || c == '\t' ? ' ' : c;
        } else if (s->xn < sizeof(s->text) - 1 && (s->xn || (unsigned char)c > ' ')) {
            s->text[s->xn++] = c;
            s->text[s->xn] = 0;
        }
    }
}
