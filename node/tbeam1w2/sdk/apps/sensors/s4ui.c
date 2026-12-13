/* SPDX-License-Identifier: GPL-3.0-only
 * SENSORS' screens.
 *
 *   LIVE      the newest decode: its model on split flaps (they flip when a
 *             new message comes), its main reading in the big digits with
 *             its unit, ID, channel, level and age under it; at the bottom
 *             the plan's sessions by band (315, 315F, PMV, 433, 433F, 915,
 *             ERT: no letter is OOK), the one listening now lit.
 *   DEVICES   every device heard: model, main reading, ID, level, count, age
 *   SESSIONS  each session: MHz, OOK/FSK, bursts, decoded, unknown, level now
 *
 * Keys: OK starts or stops, UP / DOWN on LIVE pick the plan (ALL, TPMS, WX,
 * REMOTES, METERS; it starts again on the new one), LEFT / RIGHT switch the
 * view and move in a list. Readings follow the GPS app's UNITS (metric: kPa
 * and C, else PSI and F). */
#include "napp.h"
#include "s4_view.h"
#include "napp_flap.h"

volatile bool s4_animating;
static const char *const PLAN[S4_PLANS] = {"ALL", "TPMS", "WX", "REMOTES", "METERS"};
static const char *const CLS[] = {"TPMS", "SENSOR", "METER", "REMOTE"};
enum { V_LIVE, V_DEVS, V_SESS, NV };
static const char *const LBL[S4_SESSIONS] = {"315", "315F", "PMV", "433", "433F", "915", "ERT"};   /* no letter: OOK */
static uint8_t view;
static int cur[NV], top[NV];
#define NFL 14
static flap_t F[NFL];

void s4ui_open(void)
{
    for(int i = 0; i < NFL; i++) { F[i].kind = SMALL; F[i].x = (int16_t)(1 + i * 9); F[i].y = 12; F[i].cur = F[i].from = ' '; }
}
void s4ui_close(void) {}
void s4ui_tick(uint32_t now) { (void)now; }

static char fl(char c)
{
    if(c >= 'a' && c <= 'z') c = (char)(c - 32);
    if((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '.') return c;
    return ' ';
}
/* the main reading in the units the GPS app is set to */
static void value_str(const s4_device_t *d, bool metric, char *v, size_t vn, char *u, size_t un)
{
    v[0] = u[0] = 0;
    if(isnan(d->value)) return;
    double x = d->value;
    const char *unit = d->unit;
    int dec = 1;
    if(!strcmp(unit, "kPa") && !metric) { x *= 0.1450377; unit = "PSI"; }
    else if(!strcmp(unit, "C") && !metric) { x = x * 1.8 + 32.0; unit = "F"; }
    else if(!strcmp(unit, "%") || !strcmp(unit, "count") || !strcmp(unit, "button")) dec = 0;
    if(!strcmp(unit, "button")) unit = "BTN";
    else if(!strcmp(unit, "count")) unit = "CNT";
    snprintf(v, vn, "%.*f", dec, x);
    snprintf(u, un, "%s", upper(unit));
}
static bool running_now(void) { return S4.running; }

static void draw_live(uint32_t now)
{
    clear();
    napp_gps_t g;
    napp_gps_info(&g);
    s4_lock();
    header("SENSORS", PLAN[S4.plan < S4_PLANS ? S4.plan : 0]);
    const bool any = S4.count > 0;
    s4_device_t d;
    if(any) d = S4.devices[S4.recent[(S4.head + S4_RECENT - 1) % S4_RECENT].device];
    const int curs = S4.current;
    s4_session_t ss[S4_SESSIONS];
    memcpy(ss, S4.sessions, sizeof(ss));
    const bool run = S4.running;
    const s4_plan_t plan = S4.plan;
    s4_unlock();
    bool moving = false;
    char nm[NFL + 1];
    for(int i = 0; i < NFL; i++) nm[i] = any && i < (int)strlen(d.model) ? fl(d.model[i]) : ' ';
    for(int i = 0; i < NFL; i++) { flap_set(&F[i], nm[i], now, (uint32_t)i * 30); moving |= flap_draw(&F[i], now); }
    if(any) {
        char v[16], u[8];
        value_str(&d, g.metric, v, sizeof(v), u, sizeof(u));
        if(v[0]) {
            const int e = big(1, 26, v, NULL, 1.0f);
            text(e + 3, 26, u, false);
            small(e + 3, 36, CLS[d.cls <= LR433_REMOTE ? d.cls : 0], true);
        } else text(1, 28, CLS[d.cls <= LR433_REMOTE ? d.cls : 0], false);
        char age[8], lv[10] = "";
        age_str(age, sizeof(age), now - d.last_ms);
        if(d.rssi != S4_NO_RSSI) snprintf(lv, sizeof(lv), " %d", d.rssi / 10);
        if(d.channel >= 'A') smallf(1, 44, "ID %s CH %c%s %s", d.id, d.channel, lv, age);
        else if(d.channel >= 0) smallf(1, 44, "ID %s CH %d%s %s", d.id, d.channel, lv, age);
        else smallf(1, 44, "ID %s%s %s", d.id, lv, age);
    } else {
        small(1, 28, run ? "LISTENING" : "OK LISTENS  UP/DOWN PLAN", true);
        small(1, 36, run && curs >= 0 ? ss[curs].tag : PLAN[plan], true);
    }
    /* the plan's sessions, the one listening lit */
    int n = 0, idx[S4_SESSIONS];
    for(int i = 0; i < S4_SESSIONS; i++) {
        const bool in = plan == S4_ALL || (plan == S4_TPMS && (i == 0 || i == 1 || i == 2 || i == 4)) ||
                        (plan == S4_WX && (i == 3 || i == 5)) || (plan == S4_REMOTES && i == 3) || (plan == S4_METERS && i == 6);
        if(in) idx[n++] = i;
    }
    const int cw = n ? 126 / n : 126;
    for(int k = 0; k < n; k++) {
        const s4_session_t *s = &ss[idx[k]];
        const int x0 = 1 + k * cw, x1 = x0 + cw - 3;
        const char *t = LBL[idx[k]];
        (void)s;
        if(run && curs == idx[k]) { fill(x0, 49, x1, 55, true); small(x0 + (cw - 2 - small_w(t)) / 2, 50, t, false); }
        else small(x0 + (cw - 2 - small_w(t)) / 2, 50, t, true);
    }
    char st[40];
    unsigned b = 0, dc = 0;
    for(int i = 0; i < S4_SESSIONS; i++) { b += ss[i].bursts; dc += ss[i].decoded; }
    snprintf(st, sizeof(st), "BURSTS %u  DECODED %u", b, dc);
    char lvl[10] = "";
    if(run && curs >= 0 && ss[curs].rssi_now != S4_NO_RSSI) snprintf(lvl, sizeof(lvl), "%d", ss[curs].rssi_now / 10);
    strip(st, lvl[0] ? lvl : NULL);
    s4_animating = moving;
    napp_next_frame(moving ? 25 : 1000);
}

static row_t ROWS[S4_DEVICES];
static uint8_t ORD[S4_DEVICES];
static void draw_devs(uint32_t now)
{
    napp_gps_t g;
    napp_gps_info(&g);
    s4_lock();
    const int n = (int)S4.device_count;
    for(int i = 0; i < n; i++) ORD[i] = (uint8_t)i;
    for(int i = 1; i < n; i++)
        for(int k = i; k > 0 && S4.devices[ORD[k]].last_ms > S4.devices[ORD[k - 1]].last_ms; k--) { const uint8_t t = ORD[k]; ORD[k] = ORD[k - 1]; ORD[k - 1] = t; }
    for(int i = 0; i < n; i++) {
        const s4_device_t *d = &S4.devices[ORD[i]];
        row_t *r = &ROWS[i];
        memset(r, 0, sizeof(*r));
        strlcpy(r->label, d->model, sizeof(r->label));
        char v[16], u[8];
        value_str(d, g.metric, v, sizeof(v), u, sizeof(u));
        snprintf(r->state, sizeof(r->state), "%.7s", v[0] ? v : CLS[d->cls <= LR433_REMOTE ? d->cls : 0]);
        char age[8];
        age_str(age, sizeof(age), now - d->last_ms);
        snprintf(r->info, sizeof(r->info), "%s %s %d %lux %s", d->id, u, d->rssi == S4_NO_RSSI ? 0 : d->rssi / 10, (unsigned long)d->count, age);
        r->ic = d->cls == LR433_TPMS ? &IC_STAR : d->cls == LR433_REMOTE ? &IC_ANT : &IC_CHIP;
    }
    char badge[12];
    snprintf(badge, sizeof(badge), "%d", n);
    s4_unlock();
    if(!n) { clear(); header("DEVICES", "0"); empty_note(running_now() ? "LISTENING" : "NOT LISTENING", "OK LISTENS"); return; }
    list_draw("DEVICES", badge, ROWS, n, &cur[V_DEVS], &top[V_DEVS]);
}
static void draw_sess(uint32_t now)
{
    s4_lock();
    int n = 0;
    for(int i = 0; i < S4_SESSIONS; i++) {
        const s4_session_t *s = &S4.sessions[i];
        row_t *r = &ROWS[n++];
        memset(r, 0, sizeof(*r));
        snprintf(r->label, sizeof(r->label), "%-4s %lu.%03lu", LBL[i], (unsigned long)(s->hz / 1000000u), (unsigned long)(s->hz / 1000u % 1000u));
        snprintf(r->state, sizeof(r->state), "%lu", (unsigned long)s->decoded);
        char age[8] = "-";
        if(s->last_burst_ms) age_str(age, sizeof(age), now - s->last_burst_ms);
        snprintf(r->info, sizeof(r->info), "B%lu ?%lu NOW %d %s", (unsigned long)s->bursts, (unsigned long)s->undecoded,
                 s->rssi_now == S4_NO_RSSI ? 0 : s->rssi_now / 10, age);
        r->ic = S4.running && S4.current == i ? &IC_PLAY : &IC_SPEC;
    }
    s4_unlock();
    list_draw("SESSIONS", PLAN[S4.plan < S4_PLANS ? S4.plan : 0], ROWS, n, &cur[V_SESS], &top[V_SESS]);
}

void s4ui_draw(uint32_t now)
{
    if(view == V_DEVS) draw_devs(now);
    else if(view == V_SESS) draw_sess(now);
    else { draw_live(now); return; }
    s4_animating = false;
    napp_next_frame(1000);
}

static void run_cmd(const char *a, const char *b)
{
    char x[16], y[16];
    char *argv[2] = {x, y};
    strlcpy(x, a, sizeof(x));
    strlcpy(y, b ? b : "", sizeof(y));
    s4_cmd(b ? 2 : 1, argv);
}
bool s4ui_key(int k, uint32_t now)
{
    if(k == UI_LEFT) { if(view == V_LIVE) return false; view--; return true; }
    if(k == UI_RIGHT) { view = (uint8_t)((view + 1) % NV); return true; }
    if(k == UI_OK) {
        const bool on = running_now() || napp_radio_running();
        if(on) run_cmd("stop", NULL);
        else run_cmd("start", NULL);
        toast(on ? "STOPPED" : "LISTENING", now);
        return true;
    }
    if(k == UI_UP || k == UI_DOWN) {
        if(view == V_LIVE) {
            int p = (int)S4.plan + (k == UI_UP ? S4_PLANS - 1 : 1);
            p %= S4_PLANS;
            char t[12];
            snprintf(t, sizeof(t), "%s", PLAN[p]);
            for(char *c = t; *c; c++) if(*c >= 'A' && *c <= 'Z') *c = (char)(*c + 32);
            run_cmd(napp_radio_running() ? "start" : "use", t);
            toast(PLAN[p], now);
            return true;
        }
        const int n = view == V_DEVS ? (int)S4.device_count : S4_SESSIONS;
        int *c = &cur[view];
        *c += k == UI_UP ? -1 : 1;
        if(*c < 0) *c = 0;
        if(*c >= n) *c = n ? n - 1 : 0;
        return true;
    }
    return false;
}
