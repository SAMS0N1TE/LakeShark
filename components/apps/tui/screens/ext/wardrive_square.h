#pragma once
/* WARDRIVE on a square face (480x480, a finger and nothing else). Part of
   scr_wardrive.c, which has the session, the list and the 3D view.

   Stopped: START under the road the last drive took, with what it found on
   it, and a key for each thing to listen for. Driving: the speed, what is
   being found and when, by kind, and the newest names. LIST: two lines each,
   the picked one in full under them. Sideways goes from page to page. */
#include "square_key.h"
#include "../../ls_wireless.h"

#define SQ_ROUTE_W 28
#define SQ_ROUTE_H 12
#define SQ_COLS 28              /* columns of the finds chart */
static const uint8_t SQ_HUE[WD_KINDS] = { TUI_GREEN, TUI_MAGENTA, TUI_WHITE, TUI_RED, TUI_YELLOW, TUI_CYAN, TUI_BLUE };
typedef struct {
    uint32_t at, step_ms;       /* when counted; one column's length */
    uint16_t col[SQ_COLS][WD_KINDS], top, targets;
    bool no_module, has[WD_KINDS], any;
    int trail, devs;            /* what the road was drawn from */
    uint32_t start;
    uint8_t bits[SQ_ROUTE_H][SQ_ROUTE_W], hue[SQ_ROUTE_H][SQ_ROUTE_W];
} sq_t;
static EXT_RAM_BSS_ATTR sq_t s_sq;
static square_bar_t s_sq_bar, s_sq_src[2];

/* ---- the saved drives: three rows each, the road it took beside it ---- */
#define SQ_SHAPE_W 10
#define SQ_SHAPE_H 3
typedef struct { char name[WD_REPLAY_NAME]; uint8_t bits[SQ_SHAPE_H][SQ_SHAPE_W]; } sq_shape_t;
static EXT_RAM_BSS_ATTR sq_shape_t s_shape[WD_REPLAY_LIST];
static int s_shape_job;                 /* 1 while the task below reads the card */
static tui_rect s_sq_drv;
static int s_drv_top;
static ls_drag_scroll_t s_drv_drag;

/* One road from its track file: up to 48 places read evenly along it. */
static void sq_shape_read(sq_shape_t *o)
{
    static EXT_RAM_BSS_ATTR char buf[512];
    static EXT_RAM_BSS_ATTR double la[48], lo[48];
    char p[160];
    FILE *f = wd_drive_path(p, sizeof(p), o->name, "gpx", false) ? fopen(p, "rb") : NULL;
    if (!f) return;
    int n = 0;
    fseek(f, 0, SEEK_END);
    const long size = ftell(f);
    for (int i = 0; i < 48; i++) {
        if (fseek(f, size / 48 * i, SEEK_SET)) break;
        buf[fread(buf, 1, sizeof(buf) - 1, f)] = 0;
        const char *t = strstr(buf, "<trkpt lat=\""), *u = t ? strstr(t, "lon=\"") : NULL;
        if (!u) continue;
        la[n] = strtod(t + 12, NULL);
        lo[n++] = strtod(u + 5, NULL);
    }
    fclose(f);
    if (n < 2) return;
    double a0 = la[0], a1 = a0, o0 = lo[0], o1 = o0;
    for (int i = 1; i < n; i++) { a0 = fmin(a0, la[i]); a1 = fmax(a1, la[i]); o0 = fmin(o0, lo[i]); o1 = fmax(o1, lo[i]); }
    const double k = cos(a0 * 3.14159265 / 180);
    const double span = fmax(fmax((o1 - o0) * k / (SQ_SHAPE_W * 2 - 2), (a1 - a0) / (SQ_SHAPE_H * 4 - 1)), 1e-6);
    int lx = 0, ly = 0;
    for (int i = 0; i < n; i++) {
        const int x = SQ_SHAPE_W + (int)lround((lo[i] - (o0 + o1) / 2) * k / span), y = SQ_SHAPE_H * 2 - (int)lround((la[i] - (a0 + a1) / 2) / span);
        const int dx = i ? abs(x - lx) : 0, dy = i ? abs(y - ly) : 0, m = dx > dy ? dx : dy;
        for (int j = 0; j <= m; j++) {
            const int px = m ? lx + (x - lx) * j / m : x, py = m ? ly + (y - ly) * j / m : y;
            if (px >= 0 && px < SQ_SHAPE_W * 2 && py >= 0 && py < SQ_SHAPE_H * 4)
                o->bits[py / 4][px / 2] |= ls_braille_dot((unsigned)(3 - py % 4), px % 2);
        }
        lx = x; ly = y;
    }
}
static void sq_shape_job(void)
{
    for (int i = 0; i < WD_REPLAY_LIST; i++) if (s_shape[i].name[0]) sq_shape_read(&s_shape[i]);
    __atomic_store_n(&s_shape_job, 0, __ATOMIC_RELEASE);
}
static void sq_shapes_start(void)
{
    s_drv_top = 0;
    if (__atomic_load_n(&s_shape_job, __ATOMIC_ACQUIRE)) return;      /* still reading the last list */
    memset(s_shape, 0, sizeof(s_shape));
    for (int i = 0; i < s_nlogs; i++) memcpy(s_shape[i].name, s_logs[i], WD_REPLAY_NAME);
    s_shape_job = 1;
    if (!wd_feed_run(sq_shape_job)) sq_shape_job();
}
static void sq_drives(tui_surface *sf, tui_rect a)
{
    char t[48];
    const int fit = (a.h - 2) / 3;
    ls_rframe(sf, a, a, '-', INK(TUI_CYAN));
    square_edge(sf, a, a.y, false, "SAVED DRIVES", LIT(TUI_CYAN));
    s_sq_drv = tui_rect_make(a.x + 1, a.y + 1, a.w - 2, fit * 3);
    if (!s_nlogs) { put(sf, a, a.x + 3, a.y + 2, wd_feed_card() ? "none yet" : "NO CARD", a_dim()); return; }
    ls_drag_scroll(&s_drv_drag, s_sq_drv, 3, &s_drv_top, s_nlogs, fit);
    if (s_drv_top > s_nlogs - fit) s_drv_top = s_nlogs > fit ? s_nlogs - fit : 0;
    snprintf(t, sizeof(t), "%d-%d of %d", s_drv_top + 1, s_drv_top + fit < s_nlogs ? s_drv_top + fit : s_nlogs, s_nlogs);
    square_edge(sf, a, a.y, true, t, a_text());
    for (int k = 0; k < fit && s_drv_top + k < s_nlogs; k++) {
        const wd_drive_info_t *d = &s_drive[s_drv_top + k];
        const int y = s_sq_drv.y + k * 3, x = a.x + 14;
        const sq_shape_t *o = NULL;
        for (int i = 0; i < WD_REPLAY_LIST && !o; i++) if (!strcmp(s_shape[i].name, s_logs[s_drv_top + k])) o = &s_shape[i];
        for (int r = 0; o && r < SQ_SHAPE_H; r++)
            for (int c = 0; c < SQ_SHAPE_W; c++)
                if (o->bits[r][c]) ls_braille_put(sf, a, a.x + 2 + c, y + r, (int16_t)(0x2800 | o->bits[r][c]), LIT(TUI_YELLOW));
        put(sf, a, x, y, square_when(t, sizeof(t), (time_t)d->start_utc), a_strong());
        if (d->secs >= 3600) snprintf(t, sizeof(t), "%u h %02u", (unsigned)(d->secs / 3600), (unsigned)(d->secs / 60 % 60));
        else if (d->secs) snprintf(t, sizeof(t), "%u min", (unsigned)((d->secs + 30) / 60));
        else snprintf(t, sizeof(t), d->summary ? "" : "reading");
        put(sf, a, a.x + a.w - 2 - (int)strlen(t), y, t, a_text());
        if (d->km > 0) { snprintf(t, sizeof(t), "%.1f %s", (double)dist_shown(d->km * 1000.0f), dist_unit()); put(sf, a, x, y + 1, t, LIT(TUI_CYAN)); }
        if (d->finds) { snprintf(t, sizeof(t), "%u found", d->finds); put(sf, a, x + 9, y + 1, t, LIT(TUI_GREEN)); }
        if (d->targets) { snprintf(t, sizeof(t), "%u targets", d->targets); put(sf, a, a.x + a.w - 2 - (int)strlen(t), y + 1, t, LIT(TUI_RED)); }
    }
}
static bool key(ls_tk_t k, char ch);
static bool s_sq_more;          /* 3D: the second set of keys */
static tui_rect s_sq_list, s_sq_new, s_sq_find;

/* A dot of the road picture; a find covers the road. */
static void sq_dot(int px, int py, uint8_t hue)
{
    if (px < 0 || py < 0 || px >= SQ_ROUTE_W * 2 || py >= SQ_ROUTE_H * 4) return;
    s_sq.bits[py / 4][px / 2] |= ls_braille_dot((unsigned)(3 - py % 4), px % 2);
    if (hue != TUI_WHITE || !s_sq.hue[py / 4][px / 2]) s_sq.hue[py / 4][px / 2] = hue;
}
static void sq_line(int x0, int y0, int x1, int y1)
{
    const int dx = abs(x1 - x0), dy = abs(y1 - y0), n = dx > dy ? dx : dy;
    for (int i = 0; i <= n; i++) sq_dot(x0 + (n ? (x1 - x0) * i / n : 0), y0 + (n ? (y1 - y0) * i / n : 0), TUI_WHITE);
}
/* The road and the finds beside it, fitted to the picture (a dot is as wide
   as it is tall, near enough). Under wd_lock. */
static void sq_road(int nd)
{
    const int nt = wd_trail_count();
    if (nt == s_sq.trail && nd == s_sq.devs && st.start_ms == s_sq.start) return;
    s_sq.trail = nt; s_sq.devs = nd; s_sq.start = st.start_ms;
    memset(s_sq.bits, 0, sizeof(s_sq.bits));
    memset(s_sq.hue, 0, sizeof(s_sq.hue));
    if (nt < 2) return;
    float x0 = 1e9f, x1 = -1e9f, z0 = 1e9f, z1 = -1e9f;
    for (int i = 0; i < nt; i++) {
        const wd_pt_t *p = wd_trail_at(i);
        if (p->x < x0) x0 = p->x;
        if (p->x > x1) x1 = p->x;
        if (p->z < z0) z0 = p->z;
        if (p->z > z1) z1 = p->z;
    }
    const float span = fmaxf(fmaxf((x1 - x0) / (SQ_ROUTE_W * 2 - 6), (z1 - z0) / (SQ_ROUTE_H * 4 - 6)), 0.5f);
    const float mx = (x0 + x1) / 2, mz = (z0 + z1) / 2;
#define SQ_PX(v) (SQ_ROUTE_W + (int)lroundf(((v) - mx) / span))
#define SQ_PY(v) (SQ_ROUTE_H * 2 + (int)lroundf(((v) - mz) / span))
    int lx = 0, ly = 0;
    for (int i = 0; i < nt; i++) {
        const wd_pt_t *p = wd_trail_at(i);
        const int px = SQ_PX(p->x), py = SQ_PY(p->z);
        if (i) sq_line(lx, ly, px, py);
        lx = px; ly = py;
    }
    for (int i = 0; i < nd; i++) {
        const wd_dev_t *e = wd_dev_at(i);
        if (e->flags & WD_F_PLACED) sq_dot(SQ_PX(e->x), SQ_PY(e->z), (e->tags & WD_HIT_TAGS) ? TUI_RED : SQ_HUE[e->kind]);
    }
#undef SQ_PX
#undef SQ_PY
}
/* The counts behind the pictures, once a second: finds by kind over the
   whole drive, the columns longer as it goes on so they fill the chart. */
static void sq_count(uint32_t now)
{
    if (s_sq.at && real_ms() - s_sq.at < 1000) return;
    s_sq.at = real_ms() | 1;
    static EXT_RAM_BSS_ATTR ls_wireless_snapshot_t air;
    ls_wireless_get(&air);
    s_sq.no_module = air.no_module;
    s_sq.any = false;
    for (int k = 0; k < WD_KINDS; k++) {
        s_sq.has[k] = wd_feed_has(k) && !(s_sq.no_module && (k == WD_WIFI || k == WD_BLE || k == WD_DRONE));
        s_sq.any |= s_sq.has[k];
    }
    static const uint16_t STEP[] = { 5, 6, 8, 10, 12, 15, 20, 25, 30, 40, 50, 60, 80, 100, 120, 150, 180, 240, 300, 400, 600, 900, 1200, 1800, 3600 };
    const uint32_t end = st.running ? now : st.stop_ms, len = (end - st.start_ms) / 1000;
    size_t s = 0;
    while (s + 1 < sizeof(STEP) / sizeof(STEP[0]) && len >= (uint32_t)STEP[s] * SQ_COLS) s++;
    s_sq.step_ms = STEP[s] * 1000u;
    memset(s_sq.col, 0, sizeof(s_sq.col));
    s_sq.targets = 0; s_sq.top = 1;
    wd_lock();
    const int nd = wd_dev_count();
    for (int i = 0; i < nd; i++) {
        const wd_dev_t *e = wd_dev_at(i);
        if (e->tags & WD_HIT_TAGS) s_sq.targets++;
        const uint32_t c = (e->first_ms - st.start_ms) / s_sq.step_ms;
        if (c < SQ_COLS && e->kind < WD_KINDS) s_sq.col[c][e->kind]++;
    }
    sq_road(nd);
    wd_unlock();
    for (int c = 0; c < SQ_COLS; c++) {
        unsigned n = 0;
        for (int k = 0; k < WD_KINDS; k++) n += s_sq.col[c][k];
        if (n > s_sq.top) s_sq.top = (uint16_t)n;
    }
}
static unsigned sq_total(void)
{
    unsigned n = 0;
    for (int k = 0; k < WD_KINDS; k++) n += st.total[k];
    return n;
}
static void sq_kinds(tui_surface *sf, tui_rect r, int x, int y)
{
    char t[24];
    for (int k = 0; k < WD_KINDS; k++, y++) {
        const bool can = s_sq.has[k] || st.total[k];
        if (can) snprintf(t, sizeof(t), "%-6s%6u", wd_kind_short(k), st.total[k]);
        else snprintf(t, sizeof(t), "%-6s     -", wd_kind_short(k));
        put(sf, r, x, y, t, can && st.total[k] ? LIT(SQ_HUE[k]) : can ? INK(SQ_HUE[k]) : a_dim());
    }
}
/* Finds over the drive, each column stacked by kind in the kind's colour. */
static void sq_chart(tui_surface *sf, tui_rect r)
{
    for (int c = 0; c < SQ_COLS && c < r.w; c++) {
        int from = 0;           /* in dots, from the bottom */
        unsigned sum = 0;
        uint8_t bits[16] = { 0 }, hue[16] = { 0 };
        for (int k = 0; k < WD_KINDS; k++) {
            if (!s_sq.col[c][k]) continue;
            sum += s_sq.col[c][k];
            int to = (int)((sum * (unsigned)(r.h * 4) + s_sq.top - 1) / s_sq.top);
            if (to <= from) to = from + 1;
            for (; from < to && from < r.h * 4; from++) {
                bits[from / 4] |= ls_braille_dot((unsigned)(from % 4), 0) | ls_braille_dot((unsigned)(from % 4), 1);
                hue[from / 4] = SQ_HUE[k];
            }
        }
        for (int y = 0; y < r.h; y++)
            if (bits[y]) ls_braille_put(sf, r, r.x + c, r.y + r.h - 1 - y, (int16_t)(0x2800 | bits[y]), LIT(hue[y]));
    }
}

static void sq_live(tui_surface *sf, tui_rect a, uint32_t now)
{
    char t[64], c[16];
    /* the drive */
    const tui_rect d = tui_rect_make(a.x, a.y, a.w, 8);
    ls_rframe(sf, a, d, '-', INK(TUI_YELLOW));
    clock_text(c, sizeof(c), now - st.start_ms);
    snprintf(t, sizeof(t), "%s %s", st.replay ? "REPLAY" : "REC", c);
    square_edge(sf, d, d.y, false, t, LIT(st.replay ? TUI_CYAN : TUI_RED));
    const ls_loc_state_t ls = ls_location_key(t, sizeof(t));
    uint8_t at = ls == LS_LOC_FIX ? LIT(TUI_GREEN) : LIT(TUI_YELLOW);
    if (st.wifi_fix) { snprintf(t, sizeof(t), "PLACED BY WI-FI +-%s", square_dist(c, sizeof(c), (double)st.wifi_err_m)); at = LIT(TUI_CYAN); }
    else if (ls == LS_LOC_FIX && st.fix_weak) { snprintf(t, sizeof(t), "GPS WEAK"); at = LIT(TUI_YELLOW); }
    square_edge(sf, d, d.y, true, t, at);
    const bool fix = st.fix.fix && st.speed >= 0;
    if (fix) snprintf(t, sizeof(t), "%.0f", (double)speed_shown(st.speed));
    else snprintf(t, sizeof(t), "--");
    const int x = d.x + 2 + square_figures(sf, d, d.x + 2, d.y + 1, 5, 5, t, fix ? LIT(TUI_WHITE) : a_dim());
    put(sf, d, x, d.y + 5, speed_unit(), a_text());
    const int tx = d.x + 25;
    snprintf(t, sizeof(t), "%.2f %s", (double)dist_shown(st.dist_m), dist_unit());
    put(sf, d, tx, d.y + 1, t, a_strong());
    const uint32_t el = now - st.start_ms;
    snprintf(t, sizeof(t), "%.0f %s average", el > 60000 ? (double)speed_shown(st.dist_m * 1000.0f / (float)el) : 0.0, speed_unit());
    put(sf, d, tx, d.y + 2, t, a_text());
    static const char *const P[8] = { "N", "NE", "E", "SE", "S", "SW", "W", "NW" };
    if (st.heading >= 0) snprintf(t, sizeof(t), "%s %.0f", P[(int)((st.heading + 22.5f) / 45) & 7], (double)st.heading);
    else snprintf(t, sizeof(t), "no heading");
    put(sf, d, tx, d.y + 3, t, st.heading >= 0 ? LIT(TUI_YELLOW) : a_dim());
    if (st.replay) t[0] = 0;
    else if (st.card > 0) snprintf(t, sizeof(t), "%u saved", st.rows);
    else snprintf(t, sizeof(t), st.card ? "CARD NOT WRITTEN" : "NO CARD, NOT SAVED");
    put(sf, d, tx, d.y + 5, t, st.card > 0 ? LIT(TUI_GREEN) : LIT(TUI_YELLOW));
    if (st.heading >= 0) tape(sf, tui_rect_make(d.x + 1, d.y + 6, d.w - 2, 1), d.x + 2, d.y + 6, d.w - 4);
    /* what it found, when */
    const tui_rect f = tui_rect_make(a.x, d.y + 7, a.w, 10);
    ls_rframe(sf, a, f, '-', INK(TUI_GREEN));
    snprintf(t, sizeof(t), "%u FOUND", sq_total());
    square_edge(sf, f, f.y, false, t, LIT(TUI_GREEN));
    wd_lock();
    const unsigned pm = wd_new_last_minute(now);
    wd_unlock();
    if (s_sq.no_module && !st.replay) { square_edge(sf, f, f.y, true, "NO WI-FI ADD-ON", LIT(TUI_YELLOW)); }
    else { snprintf(t, sizeof(t), "%u NEW IN A MINUTE", pm); square_edge(sf, f, f.y, true, t, pm ? LIT(TUI_GREEN) : a_dim()); }
    sq_chart(sf, tui_rect_make(f.x + 2, f.y + 1, SQ_COLS, 7));
    clock_text(c, sizeof(c), s_sq.step_ms * SQ_COLS);
    snprintf(t, sizeof(t), "0:00%*s%s", SQ_COLS - 4 - (int)strlen(c), "", c);
    put(sf, f, f.x + 2, f.y + 8, t, a_dim());
    sq_kinds(sf, f, f.x + 31, f.y + 1);
    if (st.total[WD_WIFI] || wd_hears(WD_WIFI)) snprintf(t, sizeof(t), "OPEN  %6u", st.sec[WD_SEC_OPEN]);
    else snprintf(t, sizeof(t), "OPEN  %6s", "-");
    put(sf, f, f.x + 31, f.y + 8, t, st.sec[WD_SEC_OPEN] ? a_strong() : a_dim());
    s_sq_find = f;
    /* the newest */
    const tui_rect n = tui_rect_make(a.x, f.y + 9, a.w, a.y + a.h - f.y - 9);
    ls_rframe(sf, a, n, '-', INK(TUI_CYAN));
    square_edge(sf, n, n.y, false, "NEWEST", LIT(TUI_CYAN));
    if (ndrops) latest(sf, tui_rect_make(n.x + 1, n.y + 1, n.w - 2, n.h - 2), now);
    else { char h[48]; wd_hears_text(h, sizeof(h)); put(sf, n, n.x + 2, n.y + 2, h, a_dim()); }
    s_sq_new = n;
}

static void sq_idle(tui_surface *sf, tui_rect a)
{
    char t[64], c[16];
    if (wd_feed_card()) card_poll();
    const tui_rect r = tui_rect_make(a.x, a.y, a.w, SQ_ROUTE_H + 2);
    ls_rframe(sf, a, r, '-', INK(TUI_YELLOW));
    if (st.ever) {
        clock_text(c, sizeof(c), st.stop_ms - st.start_ms);
        snprintf(t, sizeof(t), "LAST DRIVE  %s  %.1f %s", c, (double)dist_shown(st.dist_m), dist_unit());
        square_edge(sf, r, r.y, false, t, LIT(TUI_YELLOW));
        if (s_sq.trail > 1)
            for (int y = 0; y < SQ_ROUTE_H; y++)
                for (int x = 0; x < SQ_ROUTE_W; x++)
                    if (s_sq.bits[y][x]) ls_braille_put(sf, r, r.x + 2 + x, r.y + 1 + y, (int16_t)(0x2800 | s_sq.bits[y][x]),
                                                        s_sq.hue[y][x] == TUI_WHITE ? a_text() : LIT(s_sq.hue[y][x]));
        if (s_sq.trail < 2) sq_chart(sf, tui_rect_make(r.x + 2, r.y + 1, SQ_COLS, SQ_ROUTE_H - 1));     /* no road: when it was found */
        snprintf(t, sizeof(t), "%u", sq_total());
        if (sq_total() < 1000) square_figures(sf, r, r.x + 31, r.y + 1, 3, 3, t, LIT(TUI_WHITE));
        else put(sf, r, r.x + 31, r.y + 3, t, a_strong());
        put(sf, r, r.x + 31, r.y + 4, "found", a_text());
        sq_kinds(sf, r, r.x + 31, r.y + 6);
    } else {
        car_art(sf, r, r.x + 7, r.y + 2, 0, false);
        if (s_card.known && s_card.logs) {
            snprintf(t, sizeof(t), "%d drive%s on the card", s_card.logs, s_card.logs == 1 ? "" : "s");
            put(sf, r, r.x + (r.w - (int)strlen(t)) / 2, r.y + 10, t, a_strong());
            snprintf(t, sizeof(t), "newest %s", s_card.newest);
            if (s_card.newest[0]) put(sf, r, r.x + (r.w - (int)strlen(t)) / 2, r.y + 11, t, LIT(TUI_CYAN));
        }
    }
    if (s_sq.no_module) square_edge(sf, r, r.y + r.h - 1, true, "NO WI-FI ADD-ON", LIT(TUI_YELLOW));
    ls_location_key(t, sizeof(t));
    const uint8_t gps = !strncmp(t, "GPS ", 4) && strcmp(t, "GPS OFF") ? LIT(TUI_GREEN) : LIT(TUI_YELLOW);
    square_edge(sf, r, r.y + r.h - 1, false, t, gps);
    if (!wd_feed_card()) put(sf, r, r.x + 4 + (int)strlen(t), r.y + r.h - 1, " NO CARD ", LIT(TUI_YELLOW));
    /* what to listen for */
    for (int row = 0; row < 2; row++) {
        square_btn_t b[4];
        for (int i = 0; i < 4; i++) {
            const int k = row * 4 + i;
            if (k == WD_KINDS) { b[i] = (square_btn_t){ "GPS ONLY", s_only_fix ? "on" : "off", TUI_CYAN, 1, '0' + (char)k, s_only_fix }; continue; }
            const bool on = s_src[k] && s_sq.has[k];
            b[i] = (square_btn_t){ wd_kind_short(k), !s_sq.has[k] ? "no radio" : on ? "on" : "off", on ? SQ_HUE[k] : TUI_BLACK, 1,
                                   s_sq.has[k] ? (char)('0' + k) : 0, on };
        }
        square_bar(sf, tui_rect_make(a.x, r.y + r.h + row * 4, a.w, 4), b, 4, &s_sq_src[row]);
    }
}

/* Every kind that has been heard, and TARGETS: the next one after `f`. */
static int sq_next_filter(int f)
{
    static const int8_t KIND[F_N] = { -1, WD_WIFI, WD_WIFI, WD_BLE, WD_CELL, WD_DRONE, WD_RF, WD_AIR, WD_LORA, -1 };
    for (int i = 1; i < F_N; i++) {
        const int n = (f + i) % F_N;
        if (n == F_ALL || (n == F_HITS ? s_sq.targets > 0 : n == F_OPEN ? st.sec[WD_SEC_OPEN] > 0 : st.total[KIND[n]] > 0)) return n;
    }
    return F_ALL;
}
static const char *const SQ_FILTER[F_N] = { "ALL", "WI-FI", "OPEN WI-FI", "BLUETOOTH", "CELL", "DRONES", "SUB-GHZ", "AIRCRAFT", "LORA", "TARGETS" };

static bool s_place_on;         /* the picked one's place in the list's room (the PLACE key) */
static void sq_list(tui_surface *sf, tui_rect a, uint32_t now)
{
    char t[96];
    order(now);
    if (s_place_on && s_norder) { s_sq_list = a; place(sf, a, now); return; }
    const tui_rect r = tui_rect_make(a.x, a.y, a.w, a.h - 4), d = tui_rect_make(a.x, r.y + r.h - 1, a.w, 5);
    const int shown = (r.h - 2) / 2;
    s_sq_list = tui_rect_make(r.x + 1, r.y + 1, r.w - 2, shown * 2);
    s_rows_shown = shown;
    ls_rframe(sf, a, r, '-', INK(TUI_CYAN));
    snprintf(t, sizeof(t), "%d %s", s_norder, s_filter == F_ALL ? "FOUND" : SQ_FILTER[s_filter]);
    square_edge(sf, r, r.y, false, t, LIT(TUI_CYAN));
    ls_rframe(sf, a, d, '-', INK(TUI_YELLOW));
    if (!s_norder) {
        put(sf, r, r.x + 3, r.y + 2, nobody(), a_dim());
        return;
    }
    const int last_top = s_norder > shown ? s_norder - shown : 0;
    if (!ls_drag_scroll(&s_drag, s_sq_list, 2, &s_top, s_norder, shown) && !s_drag.held) {
        if (s_sel_dev >= 0 && s_sel < s_top && s_sel + shown > s_top) s_top = s_sel;
    }
    if (s_top > last_top) s_top = last_top;
    if (s_top < 0) s_top = 0;
    snprintf(t, sizeof(t), "%d-%d", s_top + 1, s_top + shown < s_norder ? s_top + shown : s_norder);
    square_edge(sf, r, r.y, true, t, a_text());
    wd_lock();
    for (int i = 0; i < shown && s_top + i < s_norder; i++) {
        const wd_dev_t *e = wd_dev_at(s_order[s_top + i]);
        if (!e) continue;
        const int y = s_sq_list.y + i * 2;
        const bool sel = s_top + i == s_sel;
        const uint16_t hit = e->tags & WD_HIT_TAGS;
        const uint8_t hue = hit ? TUI_RED : SQ_HUE[e->kind];
        char lb[LS_BLE_NAMES_LEN];
        bool guess;
        const char *nm = WD_DEV_LABEL(e, lb, &guess);
        tui_put_char(sf, r, r.x + 1, y, sel ? '>' : ' ', LIT(TUI_YELLOW));
        tui_put_char(sf, r, r.x + 2, y, kind_glyph(e->kind), LIT(hue));
        snprintf(t, sizeof(t), "%.28s", nm ? nm : e->kind == WD_WIFI ? "<hidden>" : "(no name)");
        put(sf, r, r.x + 4, y, t, sel ? LIT(TUI_YELLOW) : guess ? INK(TUI_CYAN) : a_strong());
        snprintf(t, sizeof(t), "%4d", e->rssi);
        put(sf, r, r.x + r.w - 9, y, t, a_strong());
        meter(sf, r, r.x + r.w - 4, y, 2, e->rssi, LIT(hue));
        const char *what = hit ? wd_tag_word(hit) : e->kind == WD_WIFI ? wd_auth_short(e->auth) : wd_kind_name(e->kind);
        put(sf, r, r.x + 4, y + 1, what, INK(hue));
        if (e->kind == WD_WIFI && e->channel) snprintf(t, sizeof(t), "ch %u", (unsigned)e->channel);
        else if (e->freq_khz) snprintf(t, sizeof(t), "%.3f MHz", e->freq_khz / 1000.0);
        else t[0] = 0;
        put(sf, r, r.x + 16, y + 1, t, a_dim());
        const unsigned age = (now - e->last_ms) / 1000;
        if (age < 60) snprintf(t, sizeof(t), "%us ago", age);
        else if (age < 3600) snprintf(t, sizeof(t), "%um ago", age / 60);
        else snprintf(t, sizeof(t), "%uh ago", age / 3600);
        put(sf, r, r.x + r.w - 2 - (int)strlen(t), y + 1, t, a_dim());
    }
    const wd_dev_t *e = s_sel < s_norder ? wd_dev_at(s_order[s_sel]) : NULL;
    if (e) {
        names_t nl = { "", 0 };
        wd_names_detail(e, names_add, &nl);
        const wd_sig_info_t *si = e->sig ? wd_sig_at(e->sig - 1) : NULL;
        if (si && si->label) square_edge(sf, d, d.y, false, si->label, LIT(TUI_RED));
        snprintf(t, sizeof(t), "%02x:%02x:%02x:%02x:%02x:%02x", e->addr[0], e->addr[1], e->addr[2], e->addr[3], e->addr[4], e->addr[5]);
        put(sf, d, d.x + 2, d.y + 1, t, a_strong());
        snprintf(t, sizeof(t), "heard %lu time%s", (unsigned long)e->seen, e->seen == 1 ? "" : "s");
        put(sf, d, d.x + d.w - 2 - (int)strlen(t), d.y + 1, t, a_text());
        if (nl.n) snprintf(t, sizeof(t), "%.41s", nl.t);
        else snprintf(t, sizeof(t), "%s", e->kind == WD_WIFI ? (wd_sec_class(e->auth) == WD_SEC_OPEN ? "no password" : wd_auth_name(e->auth)) : wd_kind_name(e->kind));
        put(sf, d, d.x + 2, d.y + 2, t, LIT(TUI_CYAN));
        if (e->flags & WD_F_PLACED) snprintf(t, sizeof(t), "loudest at %.5f, %.5f", e->lat, e->lon);
        else snprintf(t, sizeof(t), "heard without a position");
        put(sf, d, d.x + 2, d.y + 3, t, e->flags & WD_F_PLACED ? LIT(TUI_GREEN) : a_dim());
    }
    wd_unlock();
}

/* The page, its keys under it. */
static void sq_frame(tui_surface *sf, tui_rect a, uint32_t now, bool say_on)
{
    char n[20], n2[20], lab[16], sh[16];
    const tui_rect all = a, bar = tui_rect_make(a.x, a.y + a.h - 4, a.w, 4);
    sq_count(now);
    s_sq_bar.n = 0;
    s_sq_src[0].n = s_sq_src[1].n = 0;
    s_sq_list.h = s_sq_new.h = s_sq_find.h = 0;
    if (s_page != PG_3D) wd3d_leave();
    replay_summarize_step();
    if (s_sq_drives) { tui_fill(sf, all, ' ', a_text()); sq_drives(sf, all); return; }
    a.h -= 4;
    tui_fill(sf, all, ' ', a_text());
    wd_replay_info_t ri;
    wd_replay_info(&ri);
    if (s_page == PG_3D) {
        if (ri.on && !s_sq_more) {
            snprintf(n, sizeof(n), "%dx", ri.speed);
            const square_btn_t b[] = {
                { "SLOWER", n, TUI_BLUE, 1, ri.speed > 1 ? ',' : 0, false },
                { ri.done ? "AGAIN" : ri.paused ? "PLAY" : "PAUSE", ri.done && confirm_armed(CF_AGAIN) ? "sure?" : ri.done ? "ended" : ri.paused ? "paused" : "on",
                  TUI_GREEN, 1, ' ', !ri.paused && !ri.done },
                { "FASTER", n, TUI_BLUE, 1, ri.speed < 32 ? '.' : 0, false },
                { "END", "replay", TUI_RED, 1, 's', false },
                { "VIEW", ">", TUI_WHITE, 1, 'k', false },
            };
            square_bar(sf, bar, b, 5, &s_sq_bar);
        } else if (!s_sq_more) {
            snprintf(sh, sizeof(sh), "%s", wd3d_label(WD3D_SHOW, lab, sizeof(lab)));
            const square_btn_t b[] = {
                { "ZOOM -", NULL, TUI_BLUE, 1, 'A' + WD3D_OUT, false },
                { "ZOOM +", NULL, TUI_BLUE, 1, 'A' + WD3D_IN, false },
                { "FOLLOW", wd3d_lit(WD3D_FOLLOW) ? "on" : "off", TUI_GREEN, 1, 'A' + WD3D_FOLLOW, wd3d_lit(WD3D_FOLLOW) },
                { "SHOW", sh, TUI_CYAN, 1, 'A' + WD3D_SHOW, false },
                { "VIEW", ">", TUI_WHITE, 1, 'k', false },
            };
            square_bar(sf, bar, b, 5, &s_sq_bar);
        } else {
            const square_btn_t b[] = {
                { ri.on ? "ZOOM -" : "< TURN", NULL, ri.on ? TUI_BLUE : TUI_YELLOW, 1, (char)('A' + (ri.on ? WD3D_OUT : WD3D_LEFT)), false },
                { ri.on ? "ZOOM +" : "TURN >", NULL, ri.on ? TUI_BLUE : TUI_YELLOW, 1, (char)('A' + (ri.on ? WD3D_IN : WD3D_RIGHT)), false },
                { "TILT", strncmp(wd3d_label(WD3D_TILT, lab, sizeof(lab)), "TILT ", 5) ? "top" : lab + 5, TUI_MAGENTA, 1, 'A' + WD3D_TILT, false },
                { ri.on ? "FOLLOW" : "FIT", ri.on ? (wd3d_lit(WD3D_FOLLOW) ? "on" : "off") : "all", TUI_GREEN, 1,
                  (char)('A' + (ri.on ? WD3D_FOLLOW : WD3D_FIT)), ri.on && wd3d_lit(WD3D_FOLLOW) },
                { ri.on ? "PLAY" : "ZOOM", "<", TUI_WHITE, 1, 'k', false },
            };
            square_bar(sf, bar, b, 5, &s_sq_bar);
        }
        if (ri.on) seek_bar(sf, &a, &ri);
        else s_rp_bar = tui_rect_make(0, -1, 0, 0);
        page_3d(sf, a, now);
    } else if (s_page == PG_LIST) {
        sq_list(sf, a, now);
        snprintf(n, sizeof(n), "%u", s_sq.targets);
        const square_btn_t b[] = {
            { "SHOW", SQ_FILTER[s_filter], TUI_CYAN, 1, sq_total() ? 'f' : 0, false },
            { "SORT", s_sort ? "NEWEST" : "LOUDEST", TUI_YELLOW, 1, sq_total() ? 'n' : 0, false },
            { "PLACE", s_place_on ? "list" : "of this", TUI_MAGENTA, 1, s_norder ? 'p' : 0, s_place_on },
            { "TARGETS", n, TUI_RED, 1, '4', false },
        };
        square_bar(sf, bar, b, 4, &s_sq_bar);
    } else if (s_page == PG_LIVE) {
        snprintf(n, sizeof(n), "%u", sq_total());
        snprintf(n2, sizeof(n2), "%u", s_sq.targets);
        if (st.running) {
            sq_live(sf, a, now);
            const square_btn_t b[] = {
                { st.replay ? "END" : "STOP", st.replay ? "replay" : "driving", TUI_RED, 4, 's', true },
                { "3D", "road", TUI_YELLOW, 3, '2', false },
                { "LIST", n, TUI_CYAN, 3, '3', false },
                { "TARGETS", n2, s_sq.targets ? TUI_RED : TUI_WHITE, 3, '4', false },
            };
            square_bar(sf, bar, b, 4, &s_sq_bar);
        } else {
            sq_idle(sf, a);
            if (s_card.logs) snprintf(n2, sizeof(n2), "%d drive%s", s_card.logs, s_card.logs == 1 ? "" : "s");
            else snprintf(n2, sizeof(n2), wd_feed_card() ? "none" : "no card");
            const square_btn_t b[] = {
                s_sq.any ? (square_btn_t){ "START", "a drive", TUI_GREEN, 5, 's', true }
                         : (square_btn_t){ "RADIOS", "none fitted", TUI_YELLOW, 5, '5', true },
                { "REPLAY", n2, s_card.logs ? TUI_CYAN : TUI_BLACK, 3, s_card.logs ? 'd' : 0, false },
                { "LIST", st.ever ? n : "empty", st.ever ? TUI_CYAN : TUI_BLACK, 3, st.ever ? '3' : 0, false },
                { "3D", st.ever ? "road" : "empty", st.ever ? TUI_YELLOW : TUI_BLACK, 3, st.ever ? '2' : 0, false },
            };
            square_bar(sf, bar, b, 4, &s_sq_bar);
        }
    } else {
        a.h += 4;               /* TARGETS, RADIOS and ROUTES have keys of their own */
        xpage(s_page)->draw(sf, a, now);
    }
    if (say_on) {
        /* the answer to the last key, over the page's bottom line */
        char t[70];
        snprintf(t, sizeof(t), " %.41s ", s_say);
        tui_put_str(sf, all, all.x + (all.w - (int)strlen(t)) / 2, bar.y - 1, t, TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, G));
    } else s_say[0] = 0;
}

static bool sq_press(char ch)
{
    if (!ch) return false;
    if (ch == 'k') { s_sq_more = !s_sq_more; return true; }
    if (ch == 'p' && s_page == PG_LIST) { s_place_on = !s_place_on; return true; }
    if (ch == 'f') {
        s_filter = sq_next_filter(s_filter);
        s_sel = s_top = 0; s_sel_dev = -1; s_order_ms = 0;
        return true;
    }
    if (s_page == PG_3D && ch >= 'A' && ch < 'A' + WD3D_N) { wd3d_act(ch - 'A'); return true; }
    return key(LS_TK_CHAR, ch);
}

static bool sq_touch(int x, int y)
{
    const uint32_t now = now_ms();
    if (s_sq_drives) {
        if (ls_drag_scroll_tap_is_lift(&s_drv_drag) || !tui_rect_contains(s_sq_drv, x, y)) return true;
        const int i = s_drv_top + (y - s_sq_drv.y) / 3;
        if (i < s_nlogs) { s_sq_drives = false; replay_picked(i); }
        return true;
    }
    if (sq_press(square_bar_hit(&s_sq_bar, x, y))) return true;
    if (s_page == PG_LIVE && !st.running) {
        for (int row = 0; row < 2; row++) {
            const char k = square_bar_hit(&s_sq_src[row], x, y);
            if (!k) continue;
            if (k == '0' + WD_KINDS) s_only_fix = !s_only_fix;
            else s_src[k - '0'] = !s_src[k - '0'];
            apply_sources();
            return true;
        }
        return true;
    }
    if (s_page == PG_LIVE) {
        if (tui_rect_contains(s_sq_find, x, y)) { page(PG_LIST); return true; }
        if (tui_rect_contains(s_sq_new, x, y)) { s_sort = 1; s_filter = F_ALL; s_sel = s_top = 0; s_sel_dev = -1; s_order_ms = 0; page(PG_LIST); }
        return true;
    }
    if (s_page == PG_LIST) {
        if (ls_drag_scroll_tap_is_lift(&s_drag)) return true;
        if (s_place_on) s_place_on = false;
        else if (tui_rect_contains(s_sq_list, x, y)) {
            const int i = s_top + (y - s_sq_list.y) / 2;
            if (i < s_norder) sel_set(i);
        }
        return true;
    }
    if (s_page == PG_3D) {
        if (s_rp_bar.h > 0 && y >= s_rp_bar.y - 1 && y <= s_rp_bar.y) {
            replay_bar((float)(x - s_rp_bar.x) / (float)(s_rp_bar.w > 1 ? s_rp_bar.w - 1 : 1), real_ms());
            return true;
        }
        return wd3d_tap(x, y, s_3d, now);
    }
    if (xpage(s_page)) (void)xpage(s_page)->touch(x, y, now);
    return true;
}

/* Sideways: LIVE, LIST, TARGETS, RADIOS, ROUTES. A finger on the 3D view
   moves the ground, so there it turns no page. */
static bool swipe(int dx, int dy, int col, int row)
{
    (void)dy; (void)col; (void)row;
    static const uint8_t ORDER[] = { PG_LIVE, PG_LIST, PG_HUNT, PG_RADIO, PG_ATLAS };
    if (!dx || s_page == PG_3D || s_sq_drives) return true;
    for (int i = 0; i < 5; i++)
        if (ORDER[i] == s_page) { page(ORDER[(i + (dx < 0 ? 1 : 4)) % 5]); break; }
    return true;
}
