#include "wd_place.h"
#include "wd_feed.h"
#include "../../../../app-sdk/lib/lap_spot.h"
#include "../ls_compass_art.h"
#include "../ls_dist.h"
#include "../ls_plate.h"
#include <math.h>
#include <stdio.h>
#include <string.h>
#ifdef ESP_PLATFORM
#include "esp_attr.h"
#else
#define EXT_RAM_BSS_ATTR
#endif

#define INK(c) ls_plate_at((uint8_t)(c))
#define LIT(c) INK((c) | TUI_BRIGHT)

static struct {
    uint8_t kind, addr[6];
    bool set, gone;
    uint32_t last_ms, at_ms;
    uint16_t tags;
    int n, heard, state;
    lap_spot_t spot;
    lap_spot_heard_t p[LAP_SPOT_MOST];
} s;
static EXT_RAM_BSS_ATTR float s_in[LAP_SPOT_MOST][3], s_work[LAP_SPOT_GRID * LAP_SPOT_GRID];
static EXT_RAM_BSS_ATTR ls_dot_t s_dots[160 * 120];
static int pw, ph;

static void dot(float x, float y, uint8_t hue)
{
    const int a = (int)lroundf(x), b = (int)lroundf(y);
    if (a >= 0 && b >= 0 && a < pw && b < ph) s_dots[b * pw + a] = (ls_dot_t){ hue, true };
}
static void put(tui_surface *sf, tui_rect a, int x, int y, const char *t, uint8_t at)
{
    if (y >= a.y && y < a.y + a.h) tui_put_str(sf, a, x, y, t, at);
}
static uint8_t loud(float dbm) { return dbm > -60 ? TUI_RED | TUI_BRIGHT : dbm > -72 ? TUI_YELLOW | TUI_BRIGHT : dbm > -82 ? TUI_GREEN | TUI_BRIGHT : TUI_BLUE | TUI_BRIGHT; }

/* Works the place out again when it was heard again, a second apart at most: it takes some ms. */
static void work(uint8_t kind, const uint8_t addr[6], uint32_t now, wd_stats_t *st)
{
    const bool other = !s.set || s.kind != kind || memcmp(s.addr, addr, 6);
    wd_lock();
    *st = *wd_stats();
    int i = 0; const int nd = wd_dev_count(); const wd_dev_t *e = NULL;
    for (; i < nd; i++) { e = wd_dev_at(i); if (e->kind == kind && !memcmp(e->addr, addr, 6)) break; }
    s.gone = i == nd;
    const bool again = !s.gone && (other || (e->last_ms != s.last_ms && now - s.at_ms >= 1000));
    if (again) {
        s.set = true; s.kind = kind; memcpy(s.addr, addr, 6);
        s.last_ms = e->last_ms; s.at_ms = now; s.tags = e->tags;
        s.n = wd_heard(i, s_in, LAP_SPOT_MOST, &s.heard);
    }
    wd_unlock();
    if (!again || s.n < 0) return;
    for (int k = 0; k < s.n; k++) s.p[k] = (lap_spot_heard_t){ s_in[k][0], s_in[k][1], s_in[k][2] };
    s.state = lap_spot_find(s.p, s.n, kind == WD_WIFI ? LAP_SPOT_WIFI : kind == WD_BLE ? LAP_SPOT_BLE : NAN, s_work, &s.spot);
}

/* "240 ft NE of you, ahead on the right": the way from the board, and against where it is headed when that is known. */
static void way_text(char *o, size_t n, const wd_stats_t *st, float e, float no)
{
    static const char *const P[8] = { "N", "NE", "E", "SE", "S", "SW", "W", "NW" };
    static const char *const SIDE[8] = { "ahead", "ahead on the right", "on the right", "behind on the right", "behind", "behind on the left", "on the left", "ahead on the left" };
    const float a = e - st->x, b = no + st->z, deg = fmodf(atan2f(a, b) * 57.29578f + 360, 360);
    char d[16];
    ls_dist_text(d, sizeof(d), hypotf(a, b));
    if (st->heading >= 0) snprintf(o, n, "%s %s of you, %s", d, P[(int)((deg + 22.5f) / 45) % 8], SIDE[(int)(fmodf(deg - st->heading + 382.5f, 360) / 45) % 8]);
    else snprintf(o, n, "%s %s of you", d, P[(int)((deg + 22.5f) / 45) % 8]);
}

void wd_place_draw(tui_surface *sf, tui_rect r, uint8_t kind, const uint8_t addr[6], uint32_t now)
{
    if (r.w < 24 || r.h < 7) return;
    static EXT_RAM_BSS_ATTR wd_stats_t st;
    work(kind, addr, now, &st);
    const bool follows = s.tags & WD_T_FOLLOW, two = s.state == LAP_SPOT_SIDES, one = s.state == LAP_SPOT_PLACE;
    char t[96], a[16], b[48];
    ls_plate(sf, r, r, TUI_YELLOW, "WHERE IT STANDS", s.gone || s.n < 0 || follows ? NULL : one ? "ONE PLACE" : two ? "EITHER SIDE" : "NOT SURE", one ? TUI_GREEN : TUI_YELLOW);
    const tui_rect in = tui_rect_make(r.x + 2, r.y + 1, r.w - 4, r.h - 2);
    if (s.gone) { put(sf, in, in.x, in.y, "left the session's table", LS_PLATE_LABEL); return; }
    if (s.n < 0) { put(sf, in, in.x, in.y, "only for Wi-Fi, Bluetooth, sensors and LoRa", LS_PLATE_LABEL); return; }
    if (follows) { put(sf, in, in.x, in.y, "it moves with you: no place of its own", LIT(TUI_RED)); return; }
    if (!s.heard) { put(sf, in, in.x, in.y, "heard without a position", LS_PLATE_LABEL); return; }
    int y = in.y;
    if (one || two) {
        ls_dist_text(a, sizeof(a), s.spot.err);
        way_text(b, sizeof(b), &st, s.spot.e, s.spot.n);
        snprintf(t, sizeof(t), "%s", b);
        put(sf, in, in.x, y++, t, LIT(TUI_YELLOW));
        if (two) {
            way_text(b, sizeof(b), &st, s.spot.e2, s.spot.n2);
            snprintf(t, sizeof(t), "or %s", b);
            put(sf, in, in.x, y++, t, LIT(TUI_YELLOW));
            snprintf(t, sizeof(t), "+-%s  heard at %d places, all on one line", a, s.heard);
        } else snprintf(t, sizeof(t), "+-%s  heard at %d places", a, s.heard);
        put(sf, in, in.x, y++, t, LS_PLATE_LABEL);
    } else {
        if (s.heard < LAP_SPOT_LEAST) snprintf(t, sizeof(t), "heard at %d places, %d wanted", s.heard, LAP_SPOT_LEAST);
        else if (s.state == LAP_SPOT_FEW) snprintf(t, sizeof(t), "heard on too short a piece of road");
        else if (!isfinite(s.spot.err)) snprintf(t, sizeof(t), "the levels fit no place");
        else { ls_dist_text(a, sizeof(a), s.spot.err); snprintf(t, sizeof(t), "the levels leave it open by %s", a); }
        put(sf, in, in.x, y++, t, LS_PLATE_LABEL);
    }
    const tui_rect pic = tui_rect_make(r.x + 1, y, r.w - 2, r.y + r.h - 1 - y);
    pw = pic.w * 2; ph = pic.h * 3;
    if (pic.h < 4 || pw * ph > 160 * 120) return;
    memset(s_dots, 0, (size_t)pw * ph * sizeof(*s_dots));
    /* what has to be in: where it was heard, the place and its ring, and the board while it is near */
    float e0 = 1e9f, e1 = -1e9f, n0 = 1e9f, n1 = -1e9f;
#define WITH(e, n, m) do { e0 = fminf(e0, (e) - (m)); e1 = fmaxf(e1, (e) + (m)); n0 = fminf(n0, (n) - (m)); n1 = fmaxf(n1, (n) + (m)); } while (0)
    for (int k = 0; k < s.heard; k++) WITH(s.p[k].e, s.p[k].n, 10);
    if (one || two) WITH(s.spot.e, s.spot.n, s.spot.err);
    if (two) WITH(s.spot.e2, s.spot.n2, s.spot.err2);
    const float me_e = st.x, me_n = -st.z, wide = fmaxf(e1 - e0, n1 - n0);
    const bool here = me_e > e0 - wide && me_e < e1 + wide && me_n > n0 - wide && me_n < n1 + wide;
    if (here) WITH(me_e, me_n, 5);
    int cw = 10, ch = 17;
    ls_tui_geometry(NULL, NULL, &cw, &ch);
    const float px = fminf((pic.w - 3) * cw / (e1 - e0), (pic.h - 1) * ch / (n1 - n0)), sx = px * 2 / cw, sy = px * 3 / ch;
    const float me = (e0 + e1) / 2, mn = (n0 + n1) / 2;
#define X(e) (pw / 2 + ((e) - me) * sx)
#define Y(n) (ph / 2 - ((n) - mn) * sy)
    /* the road as driven */
    wd_lock();
    const wd_pt_t *l = NULL;
    for (int k = 0, nt = wd_trail_count(); k < nt; k++) {
        const wd_pt_t *q = wd_trail_at(k);
        if (l && fabsf(X(q->x) - pw / 2) < pw && fabsf(Y(-q->z) - ph / 2) < ph) {
            const float dx = X(q->x) - X(l->x), dy = Y(-q->z) - Y(-l->z);
            const int m = (int)fminf(fmaxf(fabsf(dx), fabsf(dy)) + 1, 200);
            for (int j = 0; j < m; j++) dot(X(l->x) + dx * j / m, Y(-l->z) + dy * j / m, TUI_BLACK | TUI_BRIGHT);
        }
        l = q;
    }
    wd_unlock();
    for (int side = 0; side < (two ? 2 : one); side++) {
        const float e = side ? s.spot.e2 : s.spot.e, n = side ? s.spot.n2 : s.spot.n, m = side ? s.spot.err2 : s.spot.err;
        for (int g = 0; g < 360; g += 3) dot(X(e + m * sinf(g * .0174533f)), Y(n + m * cosf(g * .0174533f)), TUI_YELLOW);
    }
    for (int k = s.heard - 1; k >= 0; k--)
        for (int j = 0; j < 4; j++) dot(X(s.p[k].e) + (j & 1), Y(s.p[k].n) + (j >> 1), loud(s.p[k].dbm));
    ls_dots_blit(sf, pic, s_dots, pw);
    if (one || two) put(sf, pic, pic.x + (int)X(s.spot.e) / 2, pic.y + (int)Y(s.spot.n) / 3, two ? "?" : "X", LIT(TUI_WHITE));
    if (two) put(sf, pic, pic.x + (int)X(s.spot.e2) / 2, pic.y + (int)Y(s.spot.n2) / 3, "?", LIT(TUI_WHITE));
    if (here) put(sf, pic, pic.x + (int)X(me_e) / 2, pic.y + (int)Y(me_n) / 3, "@", LIT(TUI_WHITE));
    put(sf, pic, pic.x + pic.w - 2, pic.y, "N", LIT(TUI_RED));
    const float bar = (float)ls_dist_round(pic.w * cw / px / 4, a, sizeof(a));
    const int bw = (int)(bar * px / cw);
    t[0] = '|';
    int k = 1;
    for (; k < bw && k < 40; k++) t[k] = '-';
    snprintf(t + k, sizeof(t) - k, "| %s", a);
    put(sf, pic, pic.x + 1, pic.y + pic.h - 1, t, LS_PLATE_LABEL);
}
