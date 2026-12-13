/* CLOCK: the GPS's time on a split-flap board, and the same time as plain
 * data. A node app (SDK.md).
 *
 *   FLIP  hours and minutes on four big flaps, the date and the seconds on
 *         small ones. A flap moves only when its character really changes:
 *         the old top half falls onto the split, then the new bottom half
 *         lands (terminalbay.com's departures board, in one bit). With no
 *         GPS time yet every flap shows a dash, and they flip in when it
 *         comes.
 *   DATA  local and UTC time to the tenth, the date, where the time comes
 *         from (GPS line, or counted from the PPS edge), satellites, Unix time.
 *
 * Time: napp_utc, the GPS's RMC second counted on from its PPS edge. Keys:
 * LEFT / RIGHT switch the view, UP / DOWN show UTC or local on the flaps,
 * MENU (CONFIG) sets the zone, 12 / 24 hours and the view it opens on.
 * Console: app do (the time as a CK line) | zone <hours> | h12 on|off */
#include "napp.h"
#include "flapfont.h"

/* ------------------------------------------------------------ settings */
static struct { int8_t zone_q; uint8_t h12, view, utc; } P = {-20, 0, 0, 0};   /* UTC-5:00, 24 h, FLIP, local */
enum { V_FLIP, V_DATA };
static bool in_cfg;
static int c_cur, c_top;
static bool p_dirty;

/* ------------------------------------------------------------ time */
static void civil_from_days(int32_t z, int *y, int *m, int *d)
{
    z += 719468;
    const int era = (z >= 0 ? z : z - 146096) / 146097;
    const unsigned doe = (unsigned)(z - era * 146097);
    const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const unsigned mp = (5 * doy + 2) / 153;
    *d = (int)(doy - (153 * mp + 2) / 5 + 1);
    *m = (int)(mp < 10 ? mp + 3 : mp - 9);
    *y = (int)yoe + era * 400 + (*m <= 2);
}
typedef struct { int y, mo, d, h, mi, s, ms, wd; } tm_t;
static void split_time(uint32_t unix, int ms, int zone_q, tm_t *o)
{
    const int64_t sec = (int64_t)unix + zone_q * 900;
    const int32_t days = (int32_t)(sec / 86400);
    const int32_t sod = (int32_t)(sec % 86400);
    civil_from_days(days, &o->y, &o->mo, &o->d);
    o->h = sod / 3600; o->mi = sod / 60 % 60; o->s = sod % 60; o->ms = ms;
    o->wd = (days + 4) % 7;
}
static const char *const WD[7] = {"SUN", "MON", "TUE", "WED", "THU", "FRI", "SAT"};
static const char *const MO[12] = {"JAN", "FEB", "MAR", "APR", "MAY", "JUN", "JUL", "AUG", "SEP", "OCT", "NOV", "DEC"};
static void zone_str(char *b, size_t n, int q)
{
    if(!q) { snprintf(b, n, "UTC"); return; }
    const int a = q < 0 ? -q : q;
    if(a % 4) snprintf(b, n, "UTC%c%d:%02d", q < 0 ? '-' : '+', a / 4, a % 4 * 15);
    else snprintf(b, n, "UTC%c%d", q < 0 ? '-' : '+', a / 4);
}

#include "napp_flap.h"

static flap_t big_f[4], date_f[10], sec_f[2];
static const int BIG_X[4] = {9, 35, 69, 95};
#define BIG_Y 1
#define SM_Y 42
static void board_init(void)
{
    for(int i = 0; i < 4; i++) big_f[i] = (flap_t){BIG, (int16_t)BIG_X[i], BIG_Y, '-', '-', 0};
    for(int i = 0; i < 10; i++) date_f[i] = (flap_t){SMALL, (int16_t)(9 + i * 8), SM_Y, ' ', ' ', 0};
    for(int i = 0; i < 2; i++) sec_f[i] = (flap_t){SMALL, (int16_t)(104 + i * 8), SM_Y, '-', '-', 0};
    const char *d = "--- -- ---";
    for(int i = 0; i < 10; i++) date_f[i].cur = date_f[i].from = d[i];
}

/* ------------------------------------------------------------ views */
static napp_time_t T;
static bool have;
static tm_t L;          /* what the flaps show: local or UTC */

static void read_time(void)
{
    have = napp_utc(&T);
    if(have) split_time(T.unix, T.ms, P.utc ? 0 : P.zone_q, &L);
}

static void src_word(char *b, size_t n)
{
    if(!have) snprintf(b, n, "NO TIME");
    else if(T.age_ms > 5000) { char a[8]; age_str(a, sizeof(a), T.age_ms); snprintf(b, n, "HELD %s", a); }
    else snprintf(b, n, "%s", T.pps ? "GPS+PPS" : "GPS");
}

static void draw_flip(uint32_t now)
{
    clear();
    char hh[3] = "--", mm[3] = "--", dl[11] = "--- -- ---", ss[3] = "--";
    if(have) {
        int h = L.h;
        if(P.h12) { h = h % 12; if(!h) h = 12; }
        snprintf(hh, sizeof(hh), P.h12 ? "%2d" : "%02d", h);
        if(hh[0] == ' ') hh[0] = ' ';
        snprintf(mm, sizeof(mm), "%02d", L.mi);
        snprintf(dl, sizeof(dl), "%s %2d %s", WD[L.wd], L.d, MO[(L.mo + 11) % 12]);
        snprintf(ss, sizeof(ss), "%02d", L.s);
    }
    const char big_c[4] = {hh[0], hh[1], mm[0], mm[1]};
    /* left to right, 40 ms apart, as a board cascades */
    unsigned lag = 0;
    for(int i = 0; i < 4; i++) if(big_f[i].cur != big_c[i]) { flap_set(&big_f[i], big_c[i], now, lag); lag += 40; }
    for(int i = 0; i < 10; i++) if(date_f[i].cur != dl[i]) { flap_set(&date_f[i], dl[i], now, lag); lag += 25; }
    for(int i = 0; i < 2; i++) if(sec_f[i].cur != ss[i]) { flap_set(&sec_f[i], ss[i], now, i ? 30 : 0); }
    bool moving = false;
    for(int i = 0; i < 4; i++) moving |= flap_draw(&big_f[i], now);
    for(int i = 0; i < 10; i++) moving |= flap_draw(&date_f[i], now);
    for(int i = 0; i < 2; i++) moving |= flap_draw(&sec_f[i], now);
    /* the colon: lit for the first half of every second (from the PPS edge when it runs) */
    if(!have || T.ms < 500) { fill(62, 12, 65, 15, true); fill(62, 24, 65, 27, true); }
    else { rframe(62, 12, 65, 15, true); rframe(62, 24, 65, 27, true); }
    char z[16], s[40], tag[12];
    zone_str(z, sizeof(z), P.utc ? 0 : P.zone_q);
    char src[16];
    src_word(src, sizeof(src));
    napp_gps_t g;
    napp_gps_info(&g);
    if(!have) snprintf(s, sizeof(s), "WAITING FOR GPS TIME");
    else snprintf(s, sizeof(s), "%s%s  %s", z, P.h12 ? (L.h < 12 ? " AM" : " PM") : "", src);
    if(g.fix) snprintf(tag, sizeof(tag), "%u SAT", g.sats);
    else snprintf(tag, sizeof(tag), "%u VIEW", g.view);
    strip(s, tag);
    /* the next frame: soon while a flap moves, else on the next half second */
    if(moving) napp_next_frame(25);
    else if(have) { const unsigned to = T.ms < 500 ? 500 - T.ms : 1000 - T.ms; napp_next_frame(to + 3); }
}

static void draw_data(uint32_t now)
{
    (void)now;
    clear();
    char src[16], b[40], z[16];
    src_word(src, sizeof(src));
    header("CLOCK", src);
    napp_gps_t g;
    napp_gps_info(&g);
    if(!have) {
        text(0, 12, "no GPS time yet", false);
        snprintf(b, sizeof(b), "SATELLITES IN VIEW %u", g.view);
        small(0, 25, b, true);
        small(0, 33, "THE GPS NEEDS SKY: ONE SATELLITE", true);
        small(0, 41, "GIVES THE TIME, BEFORE A FIX", true);
        snprintf(b, sizeof(b), "PPS EDGES %lu", (unsigned long)g.pps_n);
        strip(b, NULL);
        return;
    }
    tm_t lt, ut;
    split_time(T.unix, T.ms, P.zone_q, &lt);
    split_time(T.unix, T.ms, 0, &ut);
    zone_str(z, sizeof(z), P.zone_q);
    if(P.h12) snprintf(b, sizeof(b), "%2d:%02d:%02d %s", lt.h % 12 ? lt.h % 12 : 12, lt.mi, lt.s, lt.h < 12 ? "AM" : "PM");
    else snprintf(b, sizeof(b), "%02d:%02d:%02d", lt.h, lt.mi, lt.s);
    text(0, 11, b, false);
    small(W - 1 - small_w(z), 13, z, true);
    snprintf(b, sizeof(b), "%02d:%02d:%02d.%d", ut.h, ut.mi, ut.s, ut.ms / 100);
    text(0, 20, b, false);
    small(W - 1 - small_w("UTC"), 22, "UTC", true);
    snprintf(b, sizeof(b), "%04d-%02d-%02d %s", lt.y, lt.mo, lt.d, WD[lt.wd]);
    text(0, 29, b, false);
    snprintf(b, sizeof(b), "%s  LINE %u.%uS OLD", T.pps ? "PPS EDGE" : "NO PPS", (unsigned)(T.age_ms / 1000), (unsigned)(T.age_ms % 1000 / 100));
    small(0, 39, b, true);
    if(g.fix) snprintf(b, sizeof(b), "FIX  %u SATS  HDOP %.1f", g.sats, (double)g.hdop);
    else snprintf(b, sizeof(b), "NO FIX  %u IN VIEW", g.view);
    small(0, 47, b, true);
    snprintf(b, sizeof(b), "UNIX %lu", (unsigned long)T.unix);
    strip(b, NULL);
    napp_next_frame(100);
}

/* ------------------------------------------------------------ config */
static int cfg_rows(crow_t *r)
{
    int n = 0;
    r[n] = (crow_t){"ZONE", "", "UTC OFFSET, 15 MIN STEPS", RK_VAL, 0, false}; zone_str(r[n].val, sizeof(r[n].val), P.zone_q); n++;
    r[n] = (crow_t){"HOURS", "", "12 OR 24 HOUR FLAPS", RK_VAL, 1, false}; snprintf(r[n].val, sizeof(r[n].val), "%s", P.h12 ? "12" : "24"); n++;
    r[n] = (crow_t){"FLAPS SHOW", "", "UP / DOWN ON THE BOARD TOO", RK_VAL, 2, false}; snprintf(r[n].val, sizeof(r[n].val), "%s", P.utc ? "UTC" : "LOCAL"); n++;
    r[n] = (crow_t){"OPENS ON", "", "LEFT / RIGHT SWITCH THERE", RK_VAL, 3, false}; snprintf(r[n].val, sizeof(r[n].val), "%s", P.view == V_DATA ? "DATA" : "FLIP"); n++;
    return n;
}
static void cfg_change(int id, int dir)
{
    if(id == 0) { int q = P.zone_q + dir; if(q < -48) q = 56; if(q > 56) q = -48; P.zone_q = (int8_t)q; }
    else if(id == 1) P.h12 = !P.h12;
    else if(id == 2) P.utc = !P.utc;
    else P.view = P.view == V_DATA ? V_FLIP : V_DATA;
    p_dirty = true;
}

/* ------------------------------------------------------------ the app */
static int view = V_FLIP;

static void draw(uint32_t now)
{
    FB = napp_fb();
    read_time();
    if(in_cfg) {
        crow_t r[4];
        const int n = cfg_rows(r);
        cfg_draw("CLOCK", r, n, &c_cur, &c_top);
        return;
    }
    if(view == V_DATA) draw_data(now);
    else draw_flip(now);
}

static void save_prefs(void) { if(p_dirty) { napp_prefs_save(&P, sizeof(P)); p_dirty = false; } }

static bool key(int k, uint32_t now)
{
    (void)now;
    if(in_cfg) {
        crow_t r[4];
        const int n = cfg_rows(r);
        if(k == UI_UP) { c_cur = (c_cur + n - 1) % n; return true; }
        if(k == UI_DOWN || k == UI_NEXT) { c_cur = (c_cur + 1) % n; return true; }
        if(k == UI_LEFT || k == UI_RIGHT || k == UI_OK) { cfg_change(r[c_cur].id, k == UI_LEFT ? -1 : 1); return true; }
        if(k == UI_BACK || k == UI_CFG) { in_cfg = false; save_prefs(); return true; }
        return false;
    }
    if(k == UI_LEFT || k == UI_RIGHT) { view = view == V_FLIP ? V_DATA : V_FLIP; return true; }
    if(k == UI_UP || k == UI_DOWN) { P.utc = !P.utc; p_dirty = true; return true; }
    if(k == UI_CFG) { in_cfg = true; return true; }
    if(k == UI_BACK) save_prefs();
    return false;
}

static int cmd(int argc, char **argv)
{
    if(argc >= 2 && !strcmp(argv[0], "zone")) {
        const float h = (float)atof(argv[1]);
        P.zone_q = (int8_t)lroundf(h * 4.0f);
        p_dirty = true;
        save_prefs();
    } else if(argc >= 2 && !strcmp(argv[0], "h12")) {
        P.h12 = !strcmp(argv[1], "on");
        p_dirty = true;
        save_prefs();
    }
    read_time();
    if(!have) { node_emit("CK none"); return 0; }
    char z[16];
    zone_str(z, sizeof(z), P.zone_q);
    tm_t lt;
    split_time(T.unix, T.ms, P.zone_q, &lt);
    node_emit("CK %04u-%02u-%02u %02u:%02u:%02u.%03u UTC local=%02d:%02d:%02d %s %s age=%lu", T.year, T.mon, T.day, T.hour, T.min,
              T.sec, T.ms, lt.h, lt.mi, lt.s, z, T.pps ? "pps" : "line", (unsigned long)T.age_ms);
    return 0;
}

static void close_app(void) { save_prefs(); }

static const napp_t APP = {NAPP_API, "CLOCK", draw, key, NULL, NULL, cmd, close_app};

int napp_main(int argc, char **argv)
{
    (void)argc; (void)argv;
    if(!napp_prefs_load(&P, sizeof(P))) { P.zone_q = -20; P.h12 = 0; P.view = V_FLIP; P.utc = 0; }
    view = P.view == V_DATA ? V_DATA : V_FLIP;
    board_init();
    napp_register(&APP);
    return 0;
}
