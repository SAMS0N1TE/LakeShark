/* BUG HUNT's screens, as an SD app (SDK.md). The pages are the ones the
 * firmware had until 0.9.0:
 *
 *   HOME      SWEEP, FINDINGS, HUNT, (STOP while a job runs), CONFIG
 *   SWEEP     the band timeline as LakeShark draws it: one row a band, one
 *             column a time slot, filled where something rose over its
 *             step's noise
 *   FINDINGS  the core's verdicts, most important first; OK opens one, OK
 *             there hunts it
 *   HUNT      the finder: level, a meter that steps its range as you close
 *             in, history, burst timing
 *   CONFIG    sweep kind and length, region, 2.4 GHz; kept with napp_prefs
 *
 * BACK (and a LEFT a page has no use for) goes up one page; on HOME the node
 * takes it back to its menu. Data: BV (bh_view.h), written by bughunt.c. */
#include "napp.h"
#include "bh_view.h"

/* bh_core.h's target kinds */
enum { T_FREQ = 1, T_BLE = 2, T_WIFI = 3 };
#define HNONE (-32768)

static const uint8_t ROOM_MIN[3] = {2, 4, 8}, CAR_MIN[3] = {10, 15, 30};
static const char *const REG[3] = {"US", "AR", "US+AR"};
static const char *const REG_CMD[3] = {"us", "ar", "both"};

/* the settings, kept across power-offs */
static struct { uint8_t mode, room, car, region, no24, pad[3]; } P = {0, 1, 0, 0, 0, {0}};
static bool p_dirty;

enum { PG_HOME, PG_SWEEP, PG_FIND, PG_INFO, PG_HUNT, PG_CFG };
static int pg;
static int h_cur, h_top, f_sel, f_top, fi_open, c_cur, c_top;
static int hunt_pick = -1;          /* the finding HUNT starts on; -1: SUB-GHZ's frequency */

int bh_cmd(int argc, char **argv);

static unsigned sweep_min(void) { return P.mode ? CAR_MIN[P.car % 3] : ROOM_MIN[P.room % 3]; }
static bool sweeping(void) { return napp_radio_running() && BV.state == BHV_SWEEP; }
static bool hunting(void) { return napp_radio_running() && BV.state == BHV_HUNT; }

static void mmss(char *b, size_t n, uint32_t ms)
{
    const unsigned s = ms / 1000u;
    snprintf(b, n, "%u:%02u", s / 60, s % 60);
}

/* a node command line, split on spaces, to bh_cmd */
static void run(const char *line)
{
    char b[80], *v[12];
    int n = 0;
    strlcpy(b, line, sizeof(b));
    for(char *p = b; *p && n < 12;) {
        while(*p == ' ') *p++ = 0;
        if(!*p) break;
        v[n++] = p;
        while(*p && *p != ' ') p++;
    }
    if(n) bh_cmd(n, v);
}

static void start_sweep(uint32_t now)
{
    char c[64];
    snprintf(c, sizeof(c), "bughunt %s %u %s%s", P.mode ? "car" : "room", sweep_min(), REG_CMD[P.region % 3], P.no24 ? " no24" : "");
    if(napp_radio_running()) napp_radio_stop();
    run(c);
    if(!sweeping() && !napp_radio_running()) toast("RADIO BUSY", now);
}

static void start_hunt(int fi, uint32_t now)
{
    char c[64];
    if(fi >= 0 && fi < BV.nfind && BV.find[fi].target == T_BLE) {
        const uint8_t *a = BV.find[fi].addr;
        snprintf(c, sizeof(c), "bughunt hunt ble %02x:%02x:%02x:%02x:%02x:%02x", a[5], a[4], a[3], a[2], a[1], a[0]);
    } else if(fi >= 0 && fi < BV.nfind && BV.find[fi].target == T_FREQ && BV.find[fi].khz)
        snprintf(c, sizeof(c), "bughunt hunt %.3f", BV.find[fi].khz / 1e3);
    else if(fi >= 0 && fi < BV.nfind) { toast("NO WIFI HUNT HERE", now); return; }
    else snprintf(c, sizeof(c), "bughunt hunt %.3f", napp_sub_hz() / 1e6);
    hunt_pick = fi;
    if(napp_radio_running()) napp_radio_stop();
    run(c);
}

/* ------------------------------------------------------------ HOME */
enum { HR_SWEEP, HR_FIND, HR_HUNT, HR_STOP, HR_CFG };
static int home_rows(int *what)
{
    int n = 0;
    what[n++] = HR_SWEEP;
    what[n++] = HR_FIND;
    what[n++] = HR_HUNT;
    if(napp_radio_running()) what[n++] = HR_STOP;
    what[n++] = HR_CFG;
    return n;
}

static void draw_home(void)
{
    int what[5];
    const int n = home_rows(what);
    row_t r[5];
    memset(r, 0, sizeof(r));
    for(int i = 0; i < n; i++) {
        row_t *o = &r[i];
        switch(what[i]) {
        case HR_SWEEP:
            strlcpy(o->label, "SWEEP", sizeof(o->label)); o->ic = &IC_SPEC;
            if(sweeping()) { strlcpy(o->state, "RUN", sizeof(o->state)); snprintf(o->info, sizeof(o->info), "%s  %u PASSES  %d FOUND", BV.mode ? "CAR" : "ROOM", BV.passes, BV.nfind); }
            else snprintf(o->info, sizeof(o->info), "%s %u MIN  %s%s", P.mode ? "CAR" : "ROOM", sweep_min(), REG[P.region % 3], P.no24 ? "" : " +2.4");
            break;
        case HR_FIND:
            strlcpy(o->label, "FINDINGS", sizeof(o->label)); o->ic = &IC_EYE;
            snprintf(o->state, sizeof(o->state), "%d", BV.nfind);
            snprintf(o->info, sizeof(o->info), "%s", BV.state == BHV_IDLE && !BV.nfind ? "SWEEP FIRST" : "MOST LIKELY FIRST");
            break;
        case HR_HUNT:
            strlcpy(o->label, "HUNT", sizeof(o->label)); o->ic = &IC_RADAR;
            if(hunting()) { strlcpy(o->state, "RUN", sizeof(o->state)); snprintf(o->info, sizeof(o->info), "%.29s", upper(BV.h_title)); }
            else snprintf(o->info, sizeof(o->info), "LEVEL, RANGE, BURSTS");
            break;
        case HR_STOP:
            strlcpy(o->label, sweeping() ? "STOP SWEEP" : "STOP HUNT", sizeof(o->label)); o->ic = &IC_PAUSE;
            snprintf(o->info, sizeof(o->info), "THE RADIO JOB ENDS");
            break;
        default:
            strlcpy(o->label, "CONFIG", sizeof(o->label)); o->ic = &IC_GEAR; o->chevron = true;
            snprintf(o->info, sizeof(o->info), "SWEEP, TIMES, REGION, 2.4");
            break;
        }
    }
    list_draw("BUG HUNT", napp_radio_running() ? "RUN" : NULL, r, n, &h_cur, &h_top);
}

static bool key_home(int k, uint32_t now)
{
    int what[5];
    const int n = home_rows(what);
    if(k == UI_UP) { h_cur = (h_cur + n - 1) % n; return true; }
    if(k == UI_DOWN || k == UI_NEXT) { h_cur = (h_cur + 1) % n; return true; }
    if(k == UI_CFG) { pg = PG_CFG; return true; }
    if(k != UI_OK && k != UI_RIGHT) return false;
    if(h_cur >= n) h_cur = n - 1;
    switch(what[h_cur]) {
    case HR_SWEEP: pg = PG_SWEEP; if(k == UI_OK && !napp_radio_running() && BV.state == BHV_IDLE && !BV.nband) start_sweep(now); break;
    case HR_FIND: pg = PG_FIND; break;
    case HR_HUNT: pg = PG_HUNT; if(k == UI_OK && !hunting() && !sweeping()) start_hunt(hunt_pick, now); break;
    case HR_STOP: napp_radio_stop(); toast("STOPPED", now); if(h_cur > 0) h_cur--; break;
    default: pg = PG_CFG; break;
    }
    return true;
}

/* ------------------------------------------------------------ SWEEP */
static void draw_sweep(uint32_t now)
{
    clear();
    char t[32], b[16];
    if(BV.state == BHV_IDLE && !BV.nband) {
        header("BUG HUNT", NULL);
        card(4, 13, W - 6, 52);
        snprintf(t, sizeof(t), "%s %u MIN", P.mode ? "CAR" : "ROOM", sweep_min());
        text(10, 17, t, false);
        small(10, 29, "YOUR PHONE: AIRPLANE MODE", true);
        small(10, 37, P.mode ? "SIT OR DRIVE A WHILE" : "WALK THE ROOM SLOWLY", true);
        small(10, 45, "RECEIVE ONLY", true);
        hints(NULL, "SWEEP", P.mode ? "ROOM" : "CAR");
        return;
    }
    const bool run_now = sweeping();
    const uint32_t el = run_now ? now - BV.t0_ms : BV.end_ms > BV.t0_ms ? BV.end_ms - BV.t0_ms : BV.dur_ms;
    mmss(b, sizeof(b), run_now ? (BV.dur_ms > el ? BV.dur_ms - el : 0) : el);
    snprintf(t, sizeof(t), "%s %s", BV.mode ? "CAR" : "ROOM", b);
    snprintf(b, sizeof(b), "%d FOUND", BV.nfind);
    header(t, run_now ? b : "DONE");
    const int n = BV.nband;
    const int y0 = 11, y1 = 55;
    const int pitch = n ? ((y1 - y0) / n > 6 ? 6 : (y1 - y0) / n) : 5;
    const int x0 = 14;
    for(int i = 0; i < n; i++) {
        const bhv_band_t *bd = &BV.band[i];
        const int y = y0 + i * pitch;
        small(0, y, bd->name, true);
        if(bd->failed) { small(x0 + 2, y, "NOT HEARD BY THIS RADIO", true); continue; }
        const int base = y + pitch - 2;
        /* the band's baseline as a solid line, the hot slots as bars on it */
        const int last = run_now ? BV.slot : BHV_SLOTS - 1;
        hline(x0, x0 + last, base, true);
        for(int k = 0; k <= last && k < BHV_SLOTS; k++)
            if(bd->hot[k >> 3] >> (k & 7) & 1) vline(x0 + k, y, base, true);
        if(bd->peak != HNONE && bd->peak > -1250) {
            snprintf(t, sizeof(t), "%d", bd->peak / 10);
            const int tw = small_w(t);
            fill(W - tw - 2, y, W - 1, y + 4, false);
            small(W - tw, y, t, true);
        }
    }
    if(run_now && n) vline(x0 + BV.slot, y0, y0 + n * pitch - 2, true);
    if(run_now) {
        snprintf(t, sizeof(t), "PASS %u %uMS  TAGS %u", BV.passes, (unsigned)BV.pass_ms, BV.tags);
        strip(t, NULL);
    } else hints("AGAIN", "FINDINGS", NULL);
}

static bool key_sweep(int k, uint32_t now)
{
    if(k == UI_OK) {
        if(sweeping() || BV.state == BHV_DONE) pg = PG_FIND;
        else start_sweep(now);
        return true;
    }
    if(k == UI_RIGHT && !sweeping() && BV.state == BHV_IDLE && !BV.nband) {
        P.mode = !P.mode;
        p_dirty = true;
        return true;
    }
    if(k == UI_LEFT && BV.state == BHV_DONE && !sweeping()) { start_sweep(now); return true; }
    return k == UI_UP || k == UI_DOWN || k == UI_RIGHT;
}

/* ------------------------------------------------------------ FINDINGS */
static void draw_find(void)
{
    const int n = BV.nfind;
    if(!n) {
        clear();
        header("FINDINGS", "0");
        if(sweeping()) empty_note("nothing yet", "STILL LISTENING");
        else if(BV.state == BHV_DONE) empty_note("nothing found", "NO TRACKER OR BUG HEARD");
        else empty_note("no sweep yet", "OK: SWEEP");
        return;
    }
    static row_t r[BHV_FIND];
    memset(r, 0, sizeof(r));
    for(int k = 0; k < n; k++) {
        const bhv_find_t *f = &BV.find[k];
        snprintf(r[k].label, sizeof(r[k].label), "%.15s", f->kind == BHV_BLE_SIGNATURE ? f->title : bh_kind_word(f->kind));
        if(f->kind == BHV_BLE_SIGNATURE) snprintf(r[k].state, sizeof(r[k].state), "%d", f->level / 10);
        else snprintf(r[k].state, sizeof(r[k].state), "%u%%", f->conf);
        if(f->target == T_FREQ) snprintf(r[k].info, sizeof(r[k].info), "%.3f MHZ  %d DBM", f->khz / 1e3, f->level / 10);
        else snprintf(r[k].info, sizeof(r[k].info), "%.29s", upper(f->title));
        r[k].ic = f->conf >= 60 ? &IC_EYE : NULL;
    }
    list_draw("FINDINGS", sweeping() ? "LIVE" : NULL, r, n, &f_sel, &f_top);
}

static bool key_find(int k, uint32_t now)
{
    const int n = BV.nfind;
    if(!n) {
        if(k == UI_OK && !sweeping()) { start_sweep(now); pg = PG_SWEEP; return true; }
        return k != UI_LEFT;
    }
    if(k == UI_UP) { f_sel = (f_sel + n - 1) % n; return true; }
    if(k == UI_DOWN || k == UI_NEXT) { f_sel = (f_sel + 1) % n; return true; }
    if(k == UI_OK || k == UI_RIGHT) { fi_open = f_sel < n ? f_sel : 0; pg = PG_INFO; return true; }
    return false;
}

/* the words of s in lines at most w pixels wide (small font), from y down */
static void wrap(const char *s, int x, int y, int w, int ymax)
{
    char ln[48] = "";
    while(*s && y <= ymax) {
        while(*s == ' ') s++;
        const char *e = s;
        while(*e && *e != ' ') e++;
        char word[32];
        const int wl = (int)(e - s) < 31 ? (int)(e - s) : 31;
        memcpy(word, s, (size_t)wl);
        word[wl] = 0;
        char trial[96];
        snprintf(trial, sizeof(trial), "%s%s%s", ln, ln[0] ? " " : "", word);
        if(ln[0] && small_w(trial) > w) {
            small(x, y, ln, true);
            y += 7;
            snprintf(ln, sizeof(ln), "%s", word);
        } else snprintf(ln, sizeof(ln), "%.47s", trial);
        s = e;
    }
    if(ln[0] && y <= ymax) small(x, y, ln, true);
}

static void draw_info(void)
{
    if(fi_open < 0 || fi_open >= BV.nfind) { pg = PG_FIND; draw_find(); return; }
    const bhv_find_t *f = &BV.find[fi_open];
    clear();
    char b[16];
    if(f->kind == BHV_BLE_SIGNATURE) snprintf(b, sizeof(b), "%d DBM", f->level / 10);
    else snprintf(b, sizeof(b), "%u%%", f->conf);
    header(bh_kind_word(f->kind), b);
    char t[48];
    snprintf(t, sizeof(t), "%.21s", f->title);
    text(0, 11, t, false);
    wrap(f->detail, 0, 21, W - 1, 48);
    hints(NULL, f->target == T_WIFI ? NULL : "HUNT", NULL);
}

static bool key_info(int k, uint32_t now)
{
    const int n = BV.nfind;
    if(!n) return false;
    if(k == UI_UP) { fi_open = (fi_open + n - 1) % n; f_sel = fi_open; return true; }
    if(k == UI_DOWN || k == UI_NEXT) { fi_open = (fi_open + 1) % n; f_sel = fi_open; return true; }
    if(k == UI_OK) {
        if(sweeping()) { toast("SWEEP STILL RUNS", now); return true; }
        start_hunt(fi_open, now);
        pg = PG_HUNT;
        return true;
    }
    return false;
}

/* ------------------------------------------------------------ HUNT */
static void draw_hunt(uint32_t now)
{
    clear();
    char t[40], b[16];
    if(!hunting()) {
        header("HUNT", NULL);
        card(4, 13, W - 6, 52);
        if(hunt_pick >= 0 && hunt_pick < BV.nfind) {
            const bhv_find_t *f = &BV.find[hunt_pick];
            snprintf(t, sizeof(t), "%.15s", bh_kind_word(f->kind));
            text(10, 17, t, false);
            if(f->target == T_FREQ) snprintf(t, sizeof(t), "%.3f MHZ", f->khz / 1e3);
            else snprintf(t, sizeof(t), "%.24s", upper(f->title));
            small(10, 29, t, true);
        } else {
            text(10, 17, "A FREQUENCY", false);
            snprintf(t, sizeof(t), "%.3f MHZ (SUB-GHZ FREQ)", napp_sub_hz() / 1e6);
            small(10, 29, t, true);
        }
        small(10, 37, "OR OK A FINDING TO HUNT IT", true);
        hints(NULL, "HUNT", NULL);
        return;
    }
    const bool fresh_lv = BV.h_now != HNONE;
    snprintf(b, sizeof(b), "%s", BV.h_trend > 0 ? "HOTTER" : BV.h_trend < 0 ? "COLDER" : "");
    header(BV.h_target == BHV_HT_BLE ? "HUNT BLE" : "HUNT", b);
    small(0, 11, upper(BV.h_title), true);
    /* the level, big */
    if(fresh_lv) snprintf(t, sizeof(t), "%d", BV.h_now / 10);
    else snprintf(t, sizeof(t), "--");
    const int x = big(0, 18, t, NULL, 1.0f);
    small(x + 4, 18, "DBM", true);
    if(BV.h_peak != HNONE) { snprintf(t, sizeof(t), "PK %d", BV.h_peak / 10); small(x + 4, 26, t, true); }
    /* the meter: the range now, the level in it */
    const int mx0 = 62, mx1 = W - 1, my0 = 12, my1 = 20;
    rframe(mx0, my0, mx1, my1, true);
    if(fresh_lv && BV.h_hi > BV.h_lo) {
        const int v = BV.h_now < BV.h_lo ? BV.h_lo : BV.h_now > BV.h_hi ? BV.h_hi : BV.h_now;
        const int fx = mx0 + 2 + (v - BV.h_lo) * (mx1 - mx0 - 4) / (BV.h_hi - BV.h_lo);
        if(fx > mx0 + 2) fill(mx0 + 2, my0 + 2, fx, my1 - 2, true);
    }
    snprintf(t, sizeof(t), "%d", BV.h_lo / 10);
    small(mx0, my1 + 2, t, true);
    snprintf(t, sizeof(t), "%d", BV.h_hi / 10);
    small(mx1 - small_w(t), my1 + 2, t, true);
    /* history: dB over the floor, 4 a second */
    int8_t h[BHV_HIST];
    int nh = 0;
    for(int i = 0; i < BHV_HIST; i++) if(BV.h_hist[i] != -128) h[nh++] = BV.h_hist[i];
    hline(0, W - 1, 54, true);
    if(nh > 1) spark(0, 36, W - 1, 53, h, nh, 0, 50);
    if(BV.h_target == BHV_HT_FREQ) {
        if(BV.h_period_ms) snprintf(t, sizeof(t), "BURSTS %u  EVERY %lus", BV.h_bursts, (unsigned long)(BV.h_period_ms / 1000));
        else snprintf(t, sizeof(t), "BURSTS %u  FLOOR %d", BV.h_bursts, BV.h_floor / 10);
    } else {
        char a[8];
        age_str(a, sizeof(a), BV.h_last_ms ? now - BV.h_last_ms : 0);
        snprintf(t, sizeof(t), BV.h_last_ms ? "LAST HEARD %s AGO" : "NOT HEARD YET", a);
    }
    strip(t, NULL);
}

static bool key_hunt(int k, uint32_t now)
{
    if(k == UI_OK) { if(!hunting()) start_hunt(hunt_pick, now); return true; }
    return k == UI_UP || k == UI_DOWN || k == UI_RIGHT;
}

/* ------------------------------------------------------------ CONFIG */
static int cfg_rows(crow_t *r)
{
    int n = 0;
#define ROW(lbl, idv, hnt) do { r[n].label = (lbl); r[n].kind = RK_VAL; r[n].id = (idv); r[n].hint = (hnt); r[n].val[0] = 0; r[n].pending = false; n++; } while(0)
#define VAL(...) snprintf(r[n - 1].val, sizeof(r[n - 1].val), __VA_ARGS__)
    ROW("SWEEP", 0, "ROOM: BUGS TOO. CAR: TRACKERS"); VAL("%s", P.mode ? "CAR" : "ROOM");
    ROW("ROOM TIME", 1, "HOW LONG A ROOM SWEEP RUNS"); VAL("%u MIN", ROOM_MIN[P.room % 3]);
    ROW("CAR TIME", 2, "TRACKERS CHECK IN 1-10 MIN"); VAL("%u MIN", CAR_MIN[P.car % 3]);
    ROW("REGION", 3, "WHICH CELL UPLINK BANDS"); VAL("%s", REG[P.region % 3]);
    ROW("2.4 GHZ", 4, "ENERGY ON THE LR2021'S HF INPUT"); VAL("%s", P.no24 ? "OFF" : "ON");
#undef ROW
#undef VAL
    return n;
}

static void cyc3(uint8_t *v, int dir) { *v = (uint8_t)(((int)*v % 3 + 3 + dir) % 3); }
static void cfg_change(int id, int dir)
{
    if(id == 0) P.mode = !P.mode;
    else if(id == 1) cyc3(&P.room, dir);
    else if(id == 2) cyc3(&P.car, dir);
    else if(id == 3) cyc3(&P.region, dir);
    else if(id == 4) P.no24 = !P.no24;
    p_dirty = true;
}

static void draw_cfg(void)
{
    crow_t r[5];
    memset(r, 0, sizeof(r));
    const int n = cfg_rows(r);
    cfg_draw("BUG HUNT CONFIG", r, n, &c_cur, &c_top);
}

static bool key_cfg(int k, uint32_t now)
{
    (void)now;
    crow_t r[5];
    const int n = cfg_rows(r);
    if(k == UI_UP) { c_cur = (c_cur + n - 1) % n; return true; }
    if(k == UI_DOWN || k == UI_NEXT) { c_cur = (c_cur + 1) % n; return true; }
    if(k == UI_LEFT || k == UI_RIGHT || k == UI_OK) { cfg_change(r[c_cur].id, k == UI_LEFT ? -1 : 1); return true; }
    return false;
}

/* ------------------------------------------------------------ the app */
static void leave_cfg(void)
{
    /* NVS writes stall the cache: only between radio jobs, when it costs nothing */
    if(p_dirty && !napp_radio_running()) { napp_prefs_save(&P, sizeof(P)); p_dirty = false; }
}

void bhui_open(void)
{
    if(!napp_prefs_load(&P, sizeof(P))) memset(&P, 0, sizeof(P)), P.room = 1;
    pg = PG_HOME;
}

void bhui_close(void) { leave_cfg(); }

void bhui_draw(uint32_t now)
{
    /* a sweep or a hunt that starts (from a key or `app do`) brings its page up */
    static uint8_t last = BHV_IDLE;
    const uint8_t st = BV.state;
    if(st != last) {
        if(st == BHV_SWEEP) pg = PG_SWEEP;
        else if(st == BHV_HUNT) pg = PG_HUNT;
        last = st;
    }
    switch(pg) {
    case PG_SWEEP: draw_sweep(now); break;
    case PG_FIND: draw_find(); break;
    case PG_INFO: draw_info(); break;
    case PG_HUNT: draw_hunt(now); break;
    case PG_CFG: draw_cfg(); break;
    default: draw_home(); break;
    }
}

bool bhui_key(int k, uint32_t now)
{
    bool used;
    switch(pg) {
    case PG_SWEEP: used = key_sweep(k, now); break;
    case PG_FIND: used = key_find(k, now); break;
    case PG_INFO: used = key_info(k, now); break;
    case PG_HUNT: used = key_hunt(k, now); break;
    case PG_CFG: used = key_cfg(k, now); break;
    default: return key_home(k, now);
    }
    if(used) return true;
    /* up one page: the finding goes back to its list, the rest to HOME */
    if(k == UI_BACK || k == UI_LEFT || k == UI_CFG) {
        if(pg == PG_CFG) leave_cfg();
        pg = pg == PG_INFO ? PG_FIND : PG_HOME;
        return true;
    }
    return false;
}
