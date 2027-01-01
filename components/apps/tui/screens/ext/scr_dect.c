/* DECT: the cordless phone bases around, on the LR2021's 2.4 GHz input, which
   hears 1880 to 1930 MHz. It only listens: nothing here can transmit.

   BASES is every base heard, one of them with what it broadcasts about
   itself: its identity, what it can do, its slots and whether a handset is
   talking to it. AIR is the 10 ms frame, 24 slots on every carrier, with who
   speaks in each, and one carrier's level over time.

   The part runs as a raw GFSK receiver at DECT's 1.152 Mbit/s and a task
   takes its bits, a millisecond at a time; ls_dect_watch finds the bursts and
   learns from them. Only the 64 bits of system information at the head of a
   burst are ever collected. The speech behind them is thrown away with the
   noise: it is not decoded, shown or kept anywhere.

   Nothing on the pages moves unless a burst or a level came in. */

#include "../../ls_tui_screen.h"

#include <math.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#include "esp_attr.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "../../ls_tui_ui.h"
#include "../../ls_drag_scroll.h"
#include "../../ls_braille.h"
#include "../../ls_dect_watch.h"
#include "../../ls_fieldkit.h"
#include "../../ls_map_ink.h"
#include "../../ls_motion.h"
#include "../../ls_options.h"
#include "../../ls_rfmap.h"
#include "ls_lora.h"
#ifdef ESP_PLATFORM
#include "ls_lora_lr20xx.h"
extern bool ls_mesh_radio_hold(bool on);
#else
#include "labs_sim_radio.h"
#endif

#define WHITE   FK_B(TUI_WHITE)
#define CYAN    FK_B(TUI_CYAN)
#define MAGENTA FK_B(TUI_MAGENTA)
#define YELLOW  FK_B(TUI_YELLOW)
#define GREEN   FK_B(TUI_GREEN)
#define RED     FK_B(TUI_RED)

enum { MODE_OFF, MODE_SCAN, MODE_LISTEN };
static int s_mode, s_last_mode = MODE_SCAN;
static bool s_eu, s_auto = true;
static int s_car;                       /* the picked carrier, LISTEN's */
#define DWELL_MS 200                    /* a base names itself at least once in 160 ms */
static int s_dwell = DWELL_MS;
#define SLICE_MS 500                    /* a longer stay is counted in visits of this */
#define LONG_MS 1500                    /* its slot numbers and abilities come about once in 1.3 s */

EXT_RAM_BSS_ATTR static ls_dect_watch_t s_w;
static ls_fresh_t s_new;
static uint64_t s_pick;                 /* the base marked; 0: the first */
static uint8_t s_long_n[LS_DECT_BASES]; /* longer stays spent on it */
static uint64_t s_newest;
static uint32_t s_newest_ms, s_rounds;
static char s_say[80];
static uint32_t s_say_ms;

enum { PG_BASES, PG_AIR, PG_N };
static const fk_tab_t TAB[PG_N] = { { "BASES", "((o))", TUI_GREEN }, { "AIR", "|=.:|", TUI_YELLOW } };
static int s_page;
static tui_rect s_tab[PG_N], s_list, s_cols;
static int s_top, s_fit, s_col_x0, s_col_pitch;
static ls_slide_pick_t s_drag;
static bool s_slid;                     /* chosen by a finger that is still down */
static bool s_across;                   /* the carriers run down the page, the slots across */

#ifndef LS_DECT_ROOT
#define LS_DECT_ROOT "/sdcard/lakeshark"
#endif
#define DECT_CFG LS_DECT_ROOT "/dect.cfg"

static uint32_t now_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000); }
static bool have_lr(void)
{
#ifndef ESP_PLATFORM
    return labs_sim_radio() || ls_lora_chip() == LS_LORA_CHIP_LR20XX;
#else
    return ls_lora_fitted() == LS_LORA_CHIP_LR20XX;     /* parked by the mesh or not */
#endif
}
static void say(const char *t) { snprintf(s_say, sizeof(s_say), "%s", t); s_say_ms = now_ms(); }
static int cars(void) { return ls_dect_cars(s_eu); }
static double mhz(int c) { return ls_dect_hz(s_eu, c) / 1e6; }
/* Left to right by frequency: Europe numbers its carriers down. */
static int car_at(int i) { return s_eu ? cars() - 1 - i : i; }

/* ------------------------------------------------------------ receiving */

/* What the receiver hands the page: bursts and finished visits, one writer,
   one reader. */
typedef struct {
    ls_dect_burst_t b;
    uint32_t ms;                        /* a visit's length; 0: a burst */
    int8_t top, mean;
} ev_t;
#define EVS 512
EXT_RAM_BSS_ATTR static ev_t s_ev[EVS];
static volatile uint32_t s_ev_w, s_ev_r;

static volatile bool s_stop, s_running;
static volatile int s_err;
static volatile int s_want = -1;        /* the one carrier to stay on; -1 goes round */
static volatile uint32_t s_long;        /* carriers worth a longer stay, a bit each */
static struct {
    ls_dect_rx_t rx;
    bool eu;
    int car, bad;
    int64_t came_us, from_us;           /* onto this carrier; the visit's start */
    float top, sum;
    uint32_t n, lost, cuts, drops;
    uint64_t bytes;
} X;

static void push(const ev_t *e)
{
    if (s_ev_w - s_ev_r >= EVS) { X.drops++; return; }
    s_ev[s_ev_w % EVS] = *e;
    __atomic_store_n(&s_ev_w, s_ev_w + 1, __ATOMIC_RELEASE);
}
static void on_burst(void *p, const ls_dect_burst_t *b) { (void)p; const ev_t e = { .b = *b }; push(&e); }

#ifdef ESP_PLATFORM
static int64_t radio_us(void) { return esp_timer_get_time(); }
static int radio_bits(uint8_t *d, size_t n, bool *cut) { return ls_lora_fsk_stream_read(d, n, cut); }
static bool radio_level(float *v) { return lr20xx_get_rssi_inst(v) == ESP_OK; }
static int radio_to(uint32_t hz) { return ls_lora_fsk_retune(hz); }
static void radio_until(int64_t us) { while (esp_timer_get_time() < us) {} }
static int radio_begin(uint32_t hz)
{
    /* Raw bits: a sync word of eight alternating bits is in any noise, and
       from there on the part hands over all it slices. */
    const ls_fsk_cfg_t cfg = {
        .freq_hz = hz, .bitrate = LS_DECT_BPS, .deviation_hz = LS_DECT_DEV, .bandwidth_hz = 1538462,
        .sync_word = 0xAA000000u, .sync_bits = 8, .stream = true,
    };
    return ls_lora_fsk_begin(&cfg);
}
#else
static int64_t s_sim_us;
static int64_t radio_us(void) { return s_sim_us; }
static int64_t s_sim_byte;
static int radio_bits(uint8_t *d, size_t n, bool *cut)
{
    const int64_t have = s_sim_us * 144 / 1000 - s_sim_byte;
    *cut = have > (int64_t)n;
    if (!*cut) n = (size_t)have; else s_sim_byte += have - (int64_t)n;
    labs_sim_dect_bits(ls_dect_hz(X.eu, X.car), s_sim_byte * 8, d, n);
    s_sim_byte += (int64_t)n;
    return (int)n;
}
static bool radio_level(float *v) { *v = labs_sim_dect_level(ls_dect_hz(X.eu, X.car), s_sim_us); return true; }
static int radio_to(uint32_t hz) { (void)hz; s_sim_byte = s_sim_us * 144 / 1000; return 0; }
static void radio_until(int64_t us) { s_sim_us = us; }
#endif

static void visit_begin(void) { X.from_us = radio_us(); X.top = -127; X.sum = 0; X.n = 0; }
static void visit_end(void)
{
    const int64_t now = radio_us();
    const ev_t e = { .b = { .car = (uint8_t)X.car, .ms = (uint32_t)(now / 1000) }, .ms = (uint32_t)((now - X.from_us) / 1000) + 1,
                     .top = X.n ? (int8_t)lroundf(X.top) : LS_DECT_NO_DBM, .mean = X.n ? (int8_t)lroundf(X.sum / X.n) : LS_DECT_NO_DBM };
    push(&e);
    visit_begin();
}
static void come(int car)
{
    X.car = car;
    X.came_us = radio_us();
    ls_dect_rx_begin(&X.rx, car, on_burst, NULL);
    visit_begin();
}

#define READ_US 40
static void level(void)
{
    float v;
    const int64_t t = radio_us();
    if (!radio_level(&v) || v > 10 || v < -127) return;
    ls_dect_rx_level(&X.rx, v, t + READ_US / 2);
    if (v > X.top) X.top = v;
    X.sum += v;
    X.n++;
}
/* One look: the bits that came in, the level, and the next carrier when it is
   time. 1: look again at once, as a burst was waited for.
   What the bytes read held was in the part 40 us after the call at the
   latest: its status and count are read first. */
static int look(void)
{
    static uint8_t d[256];
    bool cut = false;
    int64_t t = radio_us();
    const int n = radio_bits(d, sizeof(d), &cut);
    if (n < 0) return ++X.bad > 200 ? -1 : 0;
    X.bad = 0;
    if (cut) X.cuts++;
    if (n >= 256) X.lost++;
    X.bytes += (unsigned)n;
    if (n) ls_dect_rx_bits(&X.rx, d, (size_t)n, cut, t + READ_US);
    level();
    t = radio_us();
    const int64_t at = ls_dect_rx_level_at(&X.rx) - READ_US / 2;
    if (at > t && at < t + 1100) { radio_until(at); level(); return 1; }
    const int want = s_want;
    const int64_t here = (t - X.came_us) / 1000, stay = (s_long >> X.car) & 1 ? LONG_MS : s_dwell;
    if (want >= 0 ? want != X.car : here >= stay) {
        const int next = want >= 0 ? want : (X.car + 1) % ls_dect_cars(X.eu);
        ls_dect_rx_end(&X.rx);
        visit_end();
        if (radio_to(ls_dect_hz(X.eu, next))) return -1;
        come(next);
    } else if (t - X.from_us >= SLICE_MS * 1000) visit_end();
    return 0;
}

#ifdef ESP_PLATFORM
static void rx_task(void *arg)
{
    (void)arg;
    bool held = false;
    for (int i = 0; i < 300 && !s_stop && !(held = ls_mesh_radio_hold(true)); i++) vTaskDelay(pdMS_TO_TICKS(10));
    int e = held ? 0 : s_stop ? 0 : -2;
    const int64_t t0 = esp_timer_get_time();
    if (held && !s_stop && !(e = radio_begin(ls_dect_hz(X.eu, X.car)))) {
        come(X.car);
        while (!s_stop && (e = look()) >= 0) if (!e) vTaskDelay(1);
        if (e > 0) e = 0;
        ls_dect_rx_end(&X.rx);
        visit_end();
        (void)ls_lora_fsk_end();
        ESP_LOGW("dect", "%lu s, %lu kbit/s, %lu runs, %lu late, %lu dropped, stack %u left", (unsigned long)((esp_timer_get_time() - t0) / 1000000),
                 (unsigned long)(X.bytes * 8000 / (uint64_t)(esp_timer_get_time() - t0 + 1)), (unsigned long)X.cuts, (unsigned long)X.lost,
                 (unsigned long)X.drops, (unsigned)uxTaskGetStackHighWaterMark(NULL));
    }
    ls_mesh_radio_hold(false);
    s_err = e;
    s_running = false;
    vTaskDelete(NULL);
}
#endif

static void stop_rx(void)
{
    s_mode = MODE_OFF;
    if (!s_running) return;
#ifdef ESP_PLATFORM
    s_stop = true;
    for (int i = 0; i < 150 && s_running; i++) vTaskDelay(pdMS_TO_TICKS(10));   /* it looks every millisecond */
#else
    s_running = false;
#endif
}

static void start(int mode)
{
    if (!have_lr()) return;             /* the page says so for as long as it is true */
    if (s_running && X.eu == s_eu) { s_want = mode == MODE_LISTEN ? s_car : -1; s_mode = mode; return; }
    stop_rx();
    if (s_running) { say("The radio is still letting go"); return; }
    memset(&X, 0, sizeof(X));
    X.eu = s_eu;
    X.car = mode == MODE_LISTEN ? s_car : 0;
    s_want = mode == MODE_LISTEN ? s_car : -1;
    s_ev_w = s_ev_r = 0;
    s_stop = false;
    s_err = 0;
    s_running = true;
    s_mode = mode;
#ifdef ESP_PLATFORM
    if (xTaskCreatePinnedToCore(rx_task, "dect", 6144, NULL, 5, NULL, tskNO_AFFINITY) != pdPASS) {
        s_running = false;
        s_mode = MODE_OFF;
        say("No memory for the receiver");
    }
#else
    s_sim_us = esp_timer_get_time();
    radio_to(0);
    come(X.car);
#endif
}

static void pump(void)
{
#ifndef ESP_PLATFORM
    for (const int64_t now = esp_timer_get_time(); s_running && s_sim_us + 1000 <= now;) { s_sim_us += 1000; look(); if (s_ev_w - s_ev_r > EVS / 2) break; }
#endif
    while (s_ev_r != __atomic_load_n(&s_ev_w, __ATOMIC_ACQUIRE)) {
        const ev_t *e = &s_ev[s_ev_r % EVS];
        if (e->ms) {
            ls_dect_visit(&s_w, e->b.car, e->ms, e->top, e->mean, e->b.ms);
            if (e->b.car == cars() - 1) s_rounds++;
            if (e->ms > SLICE_MS - 50)
                for (int i = 0; i < s_w.nbase; i++) if (s_w.base[i].car == e->b.car && s_long_n[i] < 250) s_long_n[i]++;
        } else {
            const int had = s_w.nbase;
            ls_dect_burst(&s_w, &e->b);
            if (e->b.ok) ls_fresh_bump(&s_new);
            if (s_w.nbase > had) { s_newest = s_w.base[had].rfpi; s_newest_ms = now_ms(); s_long_n[had] = 0; }
        }
        __atomic_store_n(&s_ev_r, s_ev_r + 1, __ATOMIC_RELEASE);
    }
    /* A base that has not told its slots or abilities yet: longer there, for a while. */
    uint32_t m = 0;
    for (int i = 0; i < s_w.nbase; i++) if ((!s_w.base[i].numbered || !s_w.base[i].has_caps) && s_long_n[i] < 16) m |= 1u << s_w.base[i].car;
    s_long = m;
    if (s_mode && !s_running) {
        s_mode = MODE_OFF;
        char t[80];
        if (s_err == -2) say("The mesh would not give up the radio");
        else { snprintf(t, sizeof(t), "The radio stopped answering (%d)", s_err); say(t); }
    }
}

static void clear_all(void)
{
    ls_dect_reset(&s_w);
    memset(s_long_n, 0, sizeof(s_long_n));
    s_pick = s_newest = 0;
    s_top = 0;
    s_rounds = 0;
    s_ev_r = s_ev_w;
}

/* ------------------------------------------------------------ the pages */

static int level_step(int dbm) { const int s = (dbm + 105) / 12; return s < 0 ? 0 : s > 4 ? 4 : s; }
static uint8_t level_ink(int dbm) { return FK_A(ls_rfmap_hue(level_step(dbm))); }
static const char *dbm_text(int v, const char *unit, char *t, size_t n) { if (v == LS_DECT_NO_DBM) snprintf(t, n, "--"); else snprintf(t, n, "%d%s", v, unit); return t; }
static void ago(uint32_t ms, char *out, size_t n) { const uint32_t s = (now_ms() - ms) / 1000; if (s < 3) snprintf(out, n, "now"); else fk_span(s, out, n); }
static int calls(void) { int n = 0; for (int i = 0; i < s_w.nbase; i++) n += ls_dect_in_call(&s_w.base[i], now_ms()); return n; }
static int picked(void)
{
    const int i = s_pick ? ls_dect_find(&s_w, s_pick) : -1;
    return i >= 0 ? i : s_w.nbase ? 0 : -1;
}
static uint32_t listened(void) { uint32_t ms = 0; for (int i = 0; i < cars(); i++) ms += s_w.car[i].heard_ms; return ms / 1000; }

static void head(tui_surface *sf, tui_rect a)
{
    char t[64];
    if (!have_lr()) return;             /* the page says it */
    const uint8_t lvl = ls_fresh_level(&s_new, 1200);
    int x = a.x + 1;
    x += fk_put(sf, a, x, a.y, s_mode ? YELLOW : LS_ATTR_DIM, "%s", s_mode == MODE_SCAN ? "SCAN" : s_mode ? "LISTEN" : "stopped");
    if (s_mode) {
        if (s_page == PG_BASES && s_w.nbase) x += fk_put(sf, a, x + 2, a.y, LS_ATTR_DIM, "%.3f MHz", mhz(X.car)) + 2;
        fk_put(sf, a, x + 2, a.y, GREEN, "%s", lvl > 170 ? "(((" : lvl > 85 ? "((" : lvl ? "(" : "");
    }
    const int c = calls();
    snprintf(t, sizeof(t), "%d base%s", s_w.nbase, s_w.nbase == 1 ? "" : "s");
    if (c) { char k[24]; snprintf(k, sizeof(k), "  %d call%s", c, c == 1 ? "" : "s"); fk_right(sf, a, a.x + a.w - 1, a.y, RED, k); fk_right(sf, a, a.x + a.w - 1 - (int)strlen(k), a.y, CYAN, t); }
    else fk_right(sf, a, a.x + a.w - 1, a.y, CYAN, t);
}

static void state_text(const ls_dect_base_t *b, char *t, size_t n)
{
    char g[16];
    const uint32_t now = now_ms();
    if (!ls_dect_in_call(b, now)) { snprintf(t, n, "%s", now - b->last_ms > 60000 ? "not heard now" : "idle"); return; }
    snprintf(t, n, "CALL %s", fk_span((b->pp_ms - b->pp_first_ms) / 1000, g, sizeof(g)));
}

static void base_step(int by);
static void bases(tui_surface *sf, tui_rect a)
{
    char t[64], g[16];
    const tui_rect in = fk_glass(sf, a, s_w.more ? " HEARD, AND MORE THAN FIT " : " HEARD ");
    s_fit = in.h / 2;
    s_list = tui_rect_make(in.x, in.y, in.w, s_fit * 2);
    int on = picked();
    if (ls_slide_view(&s_drag, s_list, 2, &s_top, s_w.nbase, s_fit, &on)) { s_slid = true; s_pick = s_w.base[on].rfpi; }
    else if (s_slid && !s_drag.drag.held) { s_slid = false; base_step(0); }     /* the radio goes to it once */
    for (int r = 0; r < s_fit && s_top + r < s_w.nbase; r++) {
        const ls_dect_base_t *b = &s_w.base[s_top + r];
        const tui_rect q = tui_rect_make(in.x, in.y + r * 2, in.w, 2);
        const bool sel = s_top + r == on, call = ls_dect_in_call(b, now_ms());
        const uint8_t inv = TUI_ATTR(TUI_BLACK, TUI_GREEN), lo = sel ? inv : LS_ATTR_DIM;
        if (sel) tui_fill(sf, q, ' ', inv);
        const int x = q.x + 1 + fk_put(sf, q, q.x + 1, q.y, sel ? inv : WHITE, "%02X%08lX", (unsigned)(b->rfpi >> 32) & 255u, (unsigned long)(uint32_t)b->rfpi) + 3;
        state_text(b, t, sizeof(t));
        fk_put(sf, q, x, q.y, call ? sel ? TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_RED) : RED : lo, "%s", t);
        fk_right(sf, q, q.x + q.w - 1, q.y, sel ? inv : b->dbm == LS_DECT_NO_DBM ? LS_ATTR_DIM : level_ink(b->dbm), dbm_text(b->dbm, " dBm", t, sizeof(t)));
        ago(b->last_ms, g, sizeof(g));
        if (q.w >= 40) fk_put(sf, q, q.x + 1, q.y + 1, lo, "%.3f MHz  best %s  %lu bursts", mhz(b->car), dbm_text(b->best, "", t, sizeof(t)), (unsigned long)b->bursts);
        else fk_put(sf, q, q.x + 1, q.y + 1, lo, "%.3f  best %s", mhz(b->car), dbm_text(b->best, "", t, sizeof(t)));
        fk_right(sf, q, q.x + q.w - 1, q.y + 1, lo, g);
    }
    if (s_top + s_fit < s_w.nbase) { snprintf(t, sizeof(t), " %d more v ", s_w.nbase - s_top - s_fit); fk_right(sf, a, a.x + a.w - 3, a.y + a.h - 1, GREEN, t); }
}

/* No base yet: what each carrier holds instead. A level with its dots over the
   last visits says the receiver hears, and whether something else is there. */
static bool car_get(void *p, int i, float *v);
static void quiet(tui_surface *sf, tui_rect a)
{
    char t[64], g[16];
    const tui_rect in = fk_glass(sf, a, " NO BASE HEARD YET ");
    const int n = cars(), each = in.h / n < 1 ? 1 : in.h / n > 8 ? 8 : in.h / n, x = in.x + 12;
    for (int i = 0; i < n; i++) {
        const int c = car_at(i), y = in.y + i * each;
        ls_dect_car_t *k = &s_w.car[c];
        const bool read = k->visits && k->top != LS_DECT_NO_DBM;
        fk_put(sf, in, in.x, y, s_mode && c == X.car ? TUI_ATTR(TUI_BLACK, TUI_YELLOW | TUI_BRIGHT) : WHITE, "%.3f", mhz(c));
        fk_right(sf, in, in.x + in.w, y, read ? level_ink(k->top) : LS_ATTR_DIM, dbm_text(read ? k->top : LS_DECT_NO_DBM, " dBm", t, sizeof(t)));
        if (each > 2) {
            fk_put(sf, in, in.x, y + 1, LS_ATTR_DIM, "%s", fk_span(k->heard_ms / 1000, g, sizeof(g)));
            if (k->bad) fk_put(sf, in, in.x, y + 2, YELLOW, "%lu damaged", (unsigned long)k->bad);
        }
        const int m = k->visits < LS_DECT_HIST ? (int)k->visits : LS_DECT_HIST, w = in.w - 12 - 9;
        if (m > 1 && w > 4) fk_hills(sf, tui_rect_make(x + (k->bad && each > 2 ? 2 : 0), y, m < w ? m : w, each > 2 ? each - 1 : 1), car_get, k, m, -110, -50, (uint8_t)ls_rfmap_hue(level_step(k->top)));
    }
}

/* What it sent, by the kind of its A-field's tail, as shares of a line. */
static void sends(tui_surface *sf, tui_rect r, const ls_dect_base_t *b)
{
    static const struct { const char *name; uint8_t ta, tb, hue; } K[] = {
        { "identity", LS_DECT_NT, LS_DECT_NT_FREE, TUI_GREEN }, { "system", LS_DECT_QT, LS_DECT_QT, TUI_YELLOW },
        { "paging", LS_DECT_PT, LS_DECT_PT, TUI_CYAN }, { "link", LS_DECT_MT, LS_DECT_MT, TUI_MAGENTA }, { "signalling", LS_DECT_CT0, LS_DECT_CT1, TUI_BLUE },
    };
    uint32_t v[5], all = 0;
    for (int i = 0; i < 5; i++) all += v[i] = b->kind[K[i].ta] + (K[i].tb != K[i].ta ? b->kind[K[i].tb] : 0);
    int x = r.x, word = r.x;
    for (int i = 0; i < 5 && all; i++) {
        if (!v[i]) continue;
        int w = (int)(((uint64_t)v[i] * (uint32_t)r.w + all / 2) / all);
        if (w < 1) w = 1;
        for (; w && x < r.x + r.w; w--) tui_put_char(sf, r, x++, r.y, '=', FK_B(K[i].hue));
        char t[32];
        const int n = snprintf(t, sizeof(t), "%u%% %s", (unsigned)(((uint64_t)v[i] * 100 + all / 2) / all), K[i].name);
        if (word + n > r.x + r.w) continue;
        tui_put_str(sf, r, word, r.y + 1, t, FK_B(K[i].hue));
        word += n + 2;
    }
}

static bool hist_get(void *p, int i, float *v)
{
    const ls_dect_base_t *b = p;
    const int n = b->nhist < LS_DECT_HIST ? (int)b->nhist : LS_DECT_HIST;
    if (i >= n) return false;
    *v = b->hist[(b->nhist - (uint32_t)n + (uint32_t)i) % LS_DECT_HIST];
    return true;
}

static void one(tui_surface *sf, tui_rect a)
{
    char t[80], g[16];
    const tui_rect in = fk_glass(sf, a, a.w < 30 ? " MARKED " : " WHAT THE MARKED ONE SAYS ");
    const int at = picked();
    if (at < 0) return;
    ls_dect_base_t *b = &s_w.base[at];
    const ls_dect_id_t id = ls_dect_id(b->rfpi);
    const int col = in.x + 11;
    int y = in.y;
    #define ROW(name, ink, ...) do { if (y < in.y + in.h) { fk_put(sf, in, in.x, y, LS_ATTR_DIM, "%s", name); fk_put(sf, in, col, y++, ink, __VA_ARGS__); } } while (0)
    ROW("TYPE", GREEN, "%s", id.cls == 'A' ? "home phone" : id.cls == 'B' ? "office system" : id.cls == 'C' ? "public system" : id.cls == 'D' ? "GSM operator" : id.cls == 'E' ? "handset as base" : "unknown class");
    if (id.maker) ROW("MAKER", WHITE, "code %04X", id.maker);
    ROW("UNIT", WHITE, id.part ? "%lu, radio %u" : "%lu", (unsigned long)id.number, id.part);
    int hs = LS_DECT_NO_DBM, n = 0;
    t[0] = 0;
    for (int i = 0; i < LS_DECT_BEARERS; i++) {
        const ls_dect_bearer_t *q = &s_w.bearer[i];
        if (!q->used || q->base != at || !q->full) continue;
        if (q->pp && q->level > hs) hs = q->level;
        const int s = ls_dect_base_slot(b, q->phase);
        if (s >= 0 && n < 40) n += snprintf(t + n, sizeof(t) - (size_t)n, "%s%d", n ? ", " : "", s);
    }
    ROW("SLOTS", b->numbered ? WHITE : LS_ATTR_DIM, "%s", !b->numbered ? "not told yet" : n ? t : "none just now");
    if (b->has_caps) {
        const unsigned h = b->hlc;
        ROW("SPEECH", WHITE, "%s%s%s", h & LS_DECT_HLC_GAP ? "GAP" : "its own way", h & LS_DECT_HLC_ADPCM ? ", ADPCM" : "", h & LS_DECT_HLC_LOCREG ? ", roaming" : "");
        ROW("CIPHER", h & LS_DECT_HLC_CIPHER ? GREEN : YELLOW, "%s%s", h & LS_DECT_HLC_CIPHER ? "can encrypt" : "none offered", h & LS_DECT_HLC_AUTH ? ", handsets sign in" : "");
        if (h & LS_DECT_HLC_PAIRING) ROW("PAIRING", RED, "open: it takes new handsets");
    } else ROW("ABILITIES", LS_ATTR_DIM, "not told yet");
    if (s_eu && b->has_cars) { int k = 0; for (int i = 0; i < 10; i++) k += (b->cars >> i) & 1; ROW("CARRIERS", WHITE, "uses %d of 10", k); }
    if (b->handset) ROW("HANDSETS", MAGENTA, hs != LS_DECT_NO_DBM ? "%lu bursts, %d dBm" : "%lu bursts", (unsigned long)b->handset, hs);
    ROW("KNOWN FOR", WHITE, "%s", fk_span((now_ms() - b->first_ms) / 1000, g, sizeof(g)));
    #undef ROW
    if (in.y + in.h - y >= 3) { sends(sf, tui_rect_make(in.x, y + 1, in.w, 2), b); y += 3; }
    if (in.y + in.h - y >= 4 && b->nhist > 1) {
        const int k = b->nhist < LS_DECT_HIST ? (int)b->nhist : LS_DECT_HIST, w = k > in.w / 2 ? in.w : k * 2, hi = b->best / 10 * 10 + 10, lo = hi - 50;
        fk_hills(sf, tui_rect_make(in.x, y + 1, w, in.y + in.h - y - 2), hist_get, b, k, lo, hi, (uint8_t)ls_rfmap_hue(level_step(b->dbm)));
        fk_put(sf, in, in.x, in.y + in.h - 1, LS_ATTR_DIM, "the last %d visits", k);
        snprintf(t, sizeof(t), "%d to %d dBm", lo, hi);
        if (in.w >= 40) fk_right(sf, in, in.x + in.w, in.y + in.h - 1, LS_ATTR_DIM, t);
    }
}

/* ---- AIR ------------------------------------------------------------------ */

static uint8_t who_ink(const ls_dect_bearer_t *q) { const int h = q->pp ? TUI_MAGENTA : q->base < 0 ? TUI_YELLOW : TUI_GREEN; return q->full >= 50 ? FK_B(h) : FK_A(h); }
/* A slot in use, `w` cells of it: its base's last digits, as many as fit, or
   its level as a texture before it said its name. */
static void slot_put(tui_surface *sf, tui_rect c, int x, int y, int w, const ls_dect_bearer_t *q)
{
    char t[12];
    if (w >= 6 && q->base >= 0) {
        snprintf(t, sizeof(t), q->pp ? "(%04X)" : "[%04X]", (unsigned)(s_w.base[q->base].rfpi & 0xFFFF));
        tui_put_str(sf, c, x + (w - 6) / 2, y, t, q->base == picked() ? TUI_ATTR(TUI_BLACK, q->pp ? TUI_MAGENTA : TUI_GREEN) : who_ink(q));
        return;
    }
    if (w >= 3 && q->base >= 0) {
        snprintf(t, sizeof(t), "%03X", (unsigned)(s_w.base[q->base].rfpi & 0xFFF));
        tui_put_str(sf, c, x + (w - 3) / 2, y, t, q->base == picked() ? TUI_ATTR(TUI_BLACK, q->pp ? TUI_MAGENTA : TUI_GREEN) : who_ink(q));
        return;
    }
    const char g = ls_rfmap_glyph(q->level == LS_DECT_NO_DBM ? 0 : level_step(q->level));
    for (int i = 0; i < w; i++) tui_put_char(sf, c, x + i, y, g, who_ink(q));
}
static bool speaks(const ls_dect_bearer_t *q) { return q->used && q->full && q->car < cars() && now_ms() - q->last_ms < 2 * LS_DECT_KEEP_MS; }
static void frame_title(char *t, size_t n, int w, bool numbered, int by)
{
    if (numbered && w >= 48) snprintf(t, n, " 10 ms, SLOTS AS %04X COUNTS THEM ", (unsigned)(s_w.base[by].rfpi & 0xFFFF));
    else if (!numbered && s_w.nbase && w >= 48) snprintf(t, n, " 10 ms, SLOT NUMBERS NOT TOLD YET ");
    else snprintf(t, n, w >= 34 ? " 10 ms IN 24 SLOTS " : " 24 SLOTS ");
}
static uint8_t car_ink(int c) { return s_mode && c == X.car ? TUI_ATTR(TUI_BLACK, TUI_YELLOW | TUI_BRIGHT) : c == s_car ? YELLOW : s_w.car[c].bursts ? WHITE : LS_ATTR_DIM; }

static void legend(tui_surface *sf, tui_rect c, int xe, int y) { fk_right(sf, c, xe, y, FK_B(TUI_MAGENTA), " handset "); fk_right(sf, c, xe - 9, y, FK_B(TUI_GREEN), " base "); }

/* The carriers side by side, the slots running down, then each one's level. */
#define TALL_ROWS 34
static void frame_down(tui_surface *sf, tui_rect a)
{
    char t[64];
    uint16_t f0;
    int by;
    const bool num = ls_dect_frame(&s_w, &f0, &by);
    frame_title(t, sizeof(t), a.w, num, by);
    const tui_rect in = fk_glass(sf, a, t);
    const int n = cars(), lab = 3, pitch = (in.w - lab) / n > 9 ? 9 : (in.w - lab) / n, w = pitch > 2 ? pitch - 1 : pitch;
    const int x0 = in.x + lab + (in.w - lab - pitch * n + 1) / 2, top = pitch >= 8 ? 1 : 2;
    const int gap = in.h >= top + 25 ? 1 : 0, bars = in.h - top - 24 - gap - 1;
    s_cols = in; s_col_x0 = x0; s_col_pitch = pitch; s_across = false;
    ls_ink_keep(in);
    for (int i = 0; i < n; i++) {
        const int c = car_at(i), x = x0 + i * pitch;
        const ls_dect_car_t *k = &s_w.car[c];
        if (pitch >= 4) { snprintf(t, sizeof(t), pitch >= 9 ? "%.3f" : "%.1f", mhz(c)); tui_put_str(sf, in, x + (top == 1 ? (w - (int)strlen(t)) / 2 : 0), in.y + (top == 2 ? i & 1 : 0), t, car_ink(c)); }
        for (int s = 0; s < 24; s++) {
            const int y = in.y + top + s + (s >= 12 ? gap : 0);
            if (!i) fk_put(sf, in, in.x, y, LS_ATTR_DIM, "%2d", s);
            if (k->visits) for (int q = 0; q < w; q++) tui_put_char(sf, in, x + q, y, '.', LS_ATTR_FAINT);
        }
        if (bars < 2) continue;
        const int y1 = in.y + in.h - 1;
        if (!k->visits || k->top == LS_DECT_NO_DBM) { fk_put(sf, in, x + (w - 2) / 2, y1, LS_ATTR_DIM, "--"); continue; }
        snprintf(t, sizeof(t), "%d", k->top);
        tui_put_str(sf, in, x + (w - (int)strlen(t)) / 2, y1, t, level_ink(k->top));
        int up = (k->top + 110) * (bars - 1) * 4 / 80;
        up = up < 1 ? 1 : up > (bars - 1) * 4 ? (bars - 1) * 4 : up;
        for (int r = 0; r < bars - 1; r++) {
            const int d = up - (bars - 2 - r) * 4;
            if (d <= 0) continue;
            const unsigned m = d > 4 ? 4u : (unsigned)d;
            for (int q = 0; q < w; q++) ls_braille_put(sf, in, x + q, in.y + in.h - bars + r, (int16_t)(0x2800 | ls_braille_column(m, 0) | ls_braille_column(m, 1)), FK_A(ls_rfmap_hue((bars - 1 - r) * 5 / bars)));
        }
    }
    if (gap) {
        const int y = in.y + top + 12;
        tui_hline(sf, in, in.x, y, in.w, '-', LS_ATTR_FAINT);
        legend(sf, in, in.x + in.w - 1, y);
    }
    for (int k = 0; k < LS_DECT_BEARERS; k++) {
        const ls_dect_bearer_t *q = &s_w.bearer[k];
        if (!speaks(q)) continue;
        const int s = ls_dect_slot_at(q->phase, f0);
        slot_put(sf, in, x0 + (s_eu ? n - 1 - q->car : q->car) * pitch, in.y + top + s + (s >= 12 ? gap : 0), w, q);
    }
    if (!s_w.car[0].visits && !s_mode) fk_mid(sf, in, in.y + top + 6, LS_ATTR_DIM, have_lr() ? "not listened yet" : "no radio here for 1.9 GHz");
}

/* The carriers under each other, the slots across. */
static void frame_across(tui_surface *sf, tui_rect a)
{
    char t[64];
    uint16_t f0;
    int by;
    const bool num = ls_dect_frame(&s_w, &f0, &by);
    frame_title(t, sizeof(t), a.w, num, by);
    const tui_rect in = fk_glass(sf, a, t);
    const int n = cars(), lab = 9, tail = 5, pitch = (in.w - lab - tail - 1) / 24, w = pitch > 2 ? pitch - 1 : pitch, each = (in.h - 1) / n < 1 ? 1 : (in.h - 1) / n > 3 ? 3 : (in.h - 1) / n;
    const int x0 = in.x + lab + (in.w - lab - tail - 1 - pitch * 24) / 2;
    s_cols = tui_rect_make(in.x, in.y + 1, in.w, n * each); s_col_x0 = in.y + 1; s_col_pitch = each; s_across = true;
    #define SX(s) (x0 + (s) * pitch + ((s) >= 12))
    for (int s = 0; s < 24; s++) fk_put(sf, in, SX(s) + (w - 2) / 2, in.y, LS_ATTR_DIM, "%2d", s);
    legend(sf, a, a.x + a.w - 3, a.y);
    for (int i = 0; i < n && 1 + i * each < in.h; i++) {
        const int c = car_at(i), y = in.y + 1 + i * each;
        const ls_dect_car_t *k = &s_w.car[c];
        fk_put(sf, in, in.x, y, car_ink(c), "%.3f", mhz(c));
        for (int r = 0; r < (each > 1 ? each - 1 : 1); r++) {
            for (int s = 0; s < 24 && k->visits; s++) for (int q = 0; q < w; q++) tui_put_char(sf, in, SX(s) + q, y + r, '.', LS_ATTR_FAINT);
            tui_put_char(sf, in, SX(12) - 1 - (w < pitch), y + r, '|', LS_ATTR_FAINT);
        }
        fk_right(sf, in, in.x + in.w, y, k->top == LS_DECT_NO_DBM ? LS_ATTR_DIM : level_ink(k->top), dbm_text(k->visits ? k->top : LS_DECT_NO_DBM, "", t, sizeof(t)));
    }
    for (int k = 0; k < LS_DECT_BEARERS; k++) {
        const ls_dect_bearer_t *q = &s_w.bearer[k];
        if (!speaks(q)) continue;
        const int s = ls_dect_slot_at(q->phase, f0), y = in.y + 1 + (s_eu ? n - 1 - q->car : q->car) * each;
        for (int r = 0; r < (each > 1 ? each - 1 : 1); r++) slot_put(sf, in, SX(s), y + r, w, q);
    }
    #undef SX
    if (!s_w.car[0].visits && !s_mode) fk_mid(sf, in, in.y + in.h / 2, LS_ATTR_DIM, have_lr() ? "not listened yet" : "no radio here for 1.9 GHz");
}

static bool car_get(void *p, int i, float *v)
{
    const ls_dect_car_t *k = p;
    const int n = k->visits < LS_DECT_HIST ? (int)k->visits : LS_DECT_HIST;
    if (i >= n) return false;
    const int8_t x = k->hist[(k->visits - (uint32_t)n + (uint32_t)i) % LS_DECT_HIST];
    *v = x;
    return x != LS_DECT_NO_DBM;
}
/* The picked carrier: its level, who speaks on it and how it went. */
static void carrier(tui_surface *sf, tui_rect a)
{
    char t[64], g[16];
    ls_dect_car_t *k = &s_w.car[s_car];
    snprintf(t, sizeof(t), a.w < 30 ? " %.3f " : " %.3f MHz, CARRIER %d ", mhz(s_car), s_car);
    const tui_rect in = fk_glass(sf, a, t);
    const bool read = k->visits && k->top != LS_DECT_NO_DBM, wide = in.w >= 90;
    const int x = fk_big(sf, in, in.x, in.y, dbm_text(read ? k->top : LS_DECT_NO_DBM, "", t, sizeof(t)), read ? level_ink(k->top) | TUI_BRIGHT : LS_ATTR_DIM) + 1;
    fk_put(sf, in, x, in.y + 2, LS_ATTR_DIM, "dBm");
    const int col = wide ? in.x + 18 : in.x + in.w * 2 / 5, w = wide ? in.w * 2 / 5 - 18 : in.w;
    int y = in.y;
    if (read) fk_put(sf, in, col, y++, WHITE, "%d on average", k->mean); else fk_put(sf, in, col, y++, LS_ATTR_DIM, "not read yet");
    fk_put(sf, in, col, y++, k->bursts + k->handset ? GREEN : LS_ATTR_DIM, "%lu base, %lu handset", (unsigned long)k->bursts, (unsigned long)k->handset);
    fk_put(sf, in, col, y++, k->bad ? YELLOW : LS_ATTR_DIM, "%lu damaged", (unsigned long)k->bad);
    fk_put(sf, in, col, y++, LS_ATTR_DIM, "%s listened", fk_span(k->heard_ms / 1000, g, sizeof(g)));
    /* who, strongest first */
    int o[LS_DECT_BEARERS], n = 0;
    for (int i = 0; i < LS_DECT_BEARERS; i++) if (speaks(&s_w.bearer[i]) && s_w.bearer[i].car == s_car) o[n++] = i;
    for (int i = 1; i < n; i++) for (int j = i; j > 0 && s_w.bearer[o[j]].level > s_w.bearer[o[j - 1]].level; j--) { const int q = o[j]; o[j] = o[j - 1]; o[j - 1] = q; }
    uint16_t f0;
    const bool num = ls_dect_frame(&s_w, &f0, NULL);
    const tui_rect l = wide ? tui_rect_make(in.x + in.w * 2 / 5 + 1, in.y, 32, in.h) : tui_rect_make(in.x, y + 1, w, in.h - 5);
    const int room = wide ? l.h : l.h / 2;
    for (int i = 0; i < n && i < room; i++) {
        const ls_dect_bearer_t *q = &s_w.bearer[o[i]];
        const int yy = l.y + i;
        if (num) fk_put(sf, l, l.x, yy, LS_ATTR_DIM, "slot %2d", ls_dect_slot_at(q->phase, f0));
        if (q->base >= 0) fk_put(sf, l, l.x + 9, yy, who_ink(q) | TUI_BRIGHT, q->pp ? "(%04X)" : "[%04X]", (unsigned)(s_w.base[q->base].rfpi & 0xFFFF));
        else fk_put(sf, l, l.x + 9, yy, who_ink(q) | TUI_BRIGHT, "%s", q->pp ? "handset" : "no name");
        snprintf(t, sizeof(t), "%d%%", q->full);
        fk_right(sf, l, l.x + 23, yy, LS_ATTR_DIM, t);
        if (l.w >= 40) fk_put(sf, l, l.x + 24, yy, LS_ATTR_DIM, "of frames");
        fk_right(sf, l, l.x + l.w, yy, q->level == LS_DECT_NO_DBM ? LS_ATTR_DIM : level_ink(q->level), dbm_text(q->level, l.w >= 40 ? " dBm" : "", t, sizeof(t)));
    }
    if (!n) fk_put(sf, l, l.x, l.y, LS_ATTR_DIM, k->visits ? "nobody speaks here" : "");
    const int used = n < room ? n ? n : 1 : room;
    const tui_rect h = wide ? tui_rect_make(l.x + l.w + 2, in.y, in.x + in.w - l.x - l.w - 2, in.h) : tui_rect_make(in.x, l.y + used + 1, in.w, in.y + in.h - l.y - used - 1);
    if (h.h < 3 || h.w < 10 || k->visits < 2) return;
    const int m = k->visits < LS_DECT_HIST ? (int)k->visits : LS_DECT_HIST;
    fk_hills(sf, tui_rect_make(h.x, h.y, m * 2 < h.w ? m * 2 : h.w, h.h - 1), car_get, k, m, -110, -30, 0);
    fk_put(sf, h, h.x, h.y + h.h - 1, LS_ATTR_DIM, "the last %d visits", m);
    if (h.w >= 40) fk_right(sf, h, h.x + h.w, h.y + h.h - 1, LS_ATTR_DIM, "-110 to -30 dBm");
}

/* The radio in the socket cannot hear it: said once, over the whole page. */
static void cannot(tui_surface *sf, tui_rect r)
{
    char t[80];
    const tui_rect in = fk_glass(sf, r, " DECT NEEDS THE LR2021 ");
    const ls_lora_chip_t c = ls_lora_fitted();
    int y = in.y + in.h / 2 - 4;
    if (y < in.y) y = in.y;
    snprintf(t, sizeof(t), c == LS_LORA_CHIP_NONE ? "No LoRa radio answers on this board." : "The radio on this board is an SX1262.");
    fk_mid(sf, in, y, WHITE, t);
    if (c != LS_LORA_CHIP_NONE) fk_mid(sf, in, y + 1, LS_ATTR_DIM, "It hears up to 960 MHz.");
    fk_mid(sf, in, y + 3, YELLOW, "Cordless phones are at 1.88 to 1.93 GHz.");
    fk_mid(sf, in, y + 4, LS_ATTR_DIM, in.w >= 44 ? "Boards with an LR2021 radio reach them." : "An LR2021 reaches them.");
    s_list = s_cols = tui_rect_make(0, 0, 0, 0);
}

static void body(tui_surface *sf, tui_rect r)
{
    s_list = s_cols = tui_rect_make(0, 0, 0, 0);
    const bool wide = r.w >= 90, tight = !wide && r.h < 30;
    if (s_page == PG_BASES && !s_w.nbase) quiet(sf, r);
    else if (s_page == PG_BASES) {
        int h = 2 + 2 * (s_w.nbase < 1 ? 1 : s_w.nbase);
        if (wide) {
            const int l = r.w / 2;
            bases(sf, tui_rect_make(r.x, r.y, l, r.h));
            one(sf, tui_rect_make(r.x + l, r.y, r.w - l, r.h));
        } else if (tight) {
            if (h > r.h / 2) h = (r.h / 2) & ~1;
            bases(sf, tui_rect_make(r.x, r.y, r.w, h));
            one(sf, tui_rect_make(r.x, r.y + h, r.w, r.h - h));
        } else {
            const int low = r.h * 3 / 5 > 32 ? 32 : r.h * 3 / 5;
            if (h < r.h - low) h = r.h - low;
            if (h > r.h - low) h = r.h - low;
            bases(sf, tui_rect_make(r.x, r.y, r.w, h));
            one(sf, tui_rect_make(r.x, r.y + h, r.w, r.h - h));
        }
    } else if (wide) {
        const int n = cars(), each = (r.h - 3 - 7) / n < 1 ? 1 : (r.h - 3 - 7) / n > 3 ? 3 : (r.h - 3 - 7) / n, h = 3 + n * each;
        frame_across(sf, tui_rect_make(r.x, r.y, r.w, h));
        carrier(sf, tui_rect_make(r.x, r.y + h, r.w, r.h - h));
    } else if (tight) frame_down(sf, r);
    else {
        const int h = r.h - 14 < TALL_ROWS ? r.h - 14 : TALL_ROWS;
        frame_down(sf, tui_rect_make(r.x, r.y, r.w, h));
        carrier(sf, tui_rect_make(r.x, r.y + h, r.w, r.h - h));
    }
}

static const char *news(uint8_t *at)
{
    static char t[96];
    char g[16];
    const uint32_t now = now_ms();
    if (s_say[0] && now - s_say_ms < 6000) { *at = YELLOW; return s_say; }
    *at = LS_ATTR_DIM;
    if (!have_lr()) return "";
    if (s_newest && now - s_newest_ms < 6000) { *at = GREEN; snprintf(t, sizeof(t), "New: base %02X%08lX", (unsigned)(s_newest >> 32) & 255u, (unsigned long)(uint32_t)s_newest); return t; }
    *at = LS_ATTR_DIM;
    if (!s_mode) snprintf(t, sizeof(t), "Stopped, %lu bursts read", (unsigned long)(s_w.bursts + s_w.handset));
    else if (s_w.bursts + s_w.handset) snprintf(t, sizeof(t), "%lu bursts read, %lu of handsets", (unsigned long)(s_w.bursts + s_w.handset), (unsigned long)s_w.handset);
    else snprintf(t, sizeof(t), "%s so far, no DECT burst", fk_span(listened(), g, sizeof(g)));
    return t;
}

static const ls_opt_ctx_t CTX;
#define KEYS 6
static char s_keys[KEYS + 1];
static int page_keys(ls_btn_t *b)
{
    static char ch[12];
    snprintf(ch, sizeof(ch), "%.1f", mhz(s_car));
    const bool lr = have_lr();
    int k = 0;
    b[k++] = (ls_btn_t){ s_mode == MODE_SCAN ? "STOP" : "SCAN", s_mode == MODE_SCAN ? "scanning" : s_eu ? "all 10" : "all 5", 's', s_mode == MODE_SCAN, !lr, false };
    b[k++] = (ls_btn_t){ s_mode == MODE_LISTEN ? "STOP" : "LISTEN", ch, 'l', s_mode == MODE_LISTEN, !lr, false };
    b[k++] = (ls_btn_t){ "REGION", s_eu ? "EU" : "US", 'g', false, false, false };
    if (s_page == PG_AIR) {
        b[k++] = (ls_btn_t){ "< MHz", "carrier", ',', false, false, false };
        b[k++] = (ls_btn_t){ "MHz >", "carrier", '.', false, false, false };
    } else {
        b[k++] = (ls_btn_t){ "NEXT", "base", '.', false, s_w.nbase < 2, false };
        b[k++] = (ls_btn_t){ "CLEAR", "forget", 'c', false, !s_w.nbase, false };
    }
    b[k++] = ls_opt_button(&CTX);
    for (int i = 0; i < k; i++) s_keys[i] = b[i].key;
    s_keys[k] = 0;
    return k;
}

static void draw(tui_surface *sf, tui_rect area)
{
    if (area.h < 16 || area.w < 36) { ls_panel_notice(sf, area, NULL, "Enlarge the pane", NULL); return; }
    pump();
    ls_btn_t b[KEYS];
    uint8_t hues[KEYS], at;
    const int nb = page_keys(b);
    const bool low = area.w >= 90 || area.h < 34;
    const int th = low ? 3 : 5, rows = area.w < 60 && area.h >= 44 ? 2 : 1, kh = ls_btn_page_height(rows == 2 ? 8 : low ? 4 : 6);
    const char *t = news(&at);
    if (ls_tui_compact()) {             /* a desk window: the keys are the toolbar, the news the status bar */
        const int bh = ls_btn_raised_height(area, nb);
        ls_btn_bar_raised(sf, tui_rect_make(area.x, area.y, area.w, bh), b, nb, -1);
        area.y += bh; area.h -= bh;
        fk_tabs(sf, tui_rect_make(area.x, area.y, area.w, 3), TAB, PG_N, s_page, s_tab);
        head(sf, tui_rect_make(area.x, area.y + 3, area.w, 1));
        const tui_rect r = tui_rect_make(area.x, area.y + 4, area.w, area.h - 4);
        if (have_lr()) body(sf, r); else cannot(sf, r);
        ls_tui_status_set(t, NULL);
        return;
    }
    fk_tabs(sf, tui_rect_make(area.x, area.y, area.w, th), TAB, PG_N, s_page, s_tab);
    head(sf, tui_rect_make(area.x, area.y + th, area.w, 1));
    const tui_rect r = tui_rect_make(area.x, area.y + th + 1, area.w, area.h - th - kh - 2);
    if (have_lr()) body(sf, r); else cannot(sf, r);
    ls_safe_line(sf, area, area.y + area.h - kh - 1, t, at);
    for (int i = 0; i < nb; i++) hues[i] = i == nb - 1 ? TUI_CYAN : i < 2 ? b[i].on ? TUI_RED : TUI_GREEN : b[i].key == 'g' ? TUI_MAGENTA : b[i].key == 'c' ? TUI_RED : TUI_YELLOW;
    if (kh) ls_btn_bar_grid_slot(sf, tui_rect_make(area.x, area.y + area.h - kh, area.w, kh), b, nb, -1, 0, rows, hues);
    else ls_btn_bar_raised_slot(sf, tui_rect_make(area.x, area.y, area.w, 0), b, nb, -1, LS_BTN_SLOT_SCREEN);
}

/* ------------------------------------------------------------ input */

static void cfg_save(void)
{
    mkdir(LS_DECT_ROOT
#ifndef _WIN32
          , 0775
#endif
    );
    FILE *f = fopen(DECT_CFG, "w");
    if (!f) return;
    fprintf(f, "eu=%d\ncar=%d\ndwell=%d\nauto=%d\nmode=%d\npage=%d\n", s_eu ? 1 : 0, s_car, s_dwell, s_auto ? 1 : 0, s_last_mode, s_page);
    fclose(f);
}
static void cfg_load(void)
{
    FILE *f = fopen(DECT_CFG, "r");
    if (!f) return;
    char line[32];
    while (fgets(line, sizeof(line), f)) {
        int v;
        if (sscanf(line, "eu=%d", &v) == 1) s_eu = v != 0;
        else if (sscanf(line, "car=%d", &v) == 1 && v >= 0 && v < LS_DECT_CARS) s_car = v;
        else if (sscanf(line, "dwell=%d", &v) == 1 && v >= 200 && v <= 3000) s_dwell = v;
        else if (sscanf(line, "auto=%d", &v) == 1) s_auto = v != 0;
        else if (sscanf(line, "mode=%d", &v) == 1 && (v == MODE_SCAN || v == MODE_LISTEN)) s_last_mode = v;
        else if (sscanf(line, "page=%d", &v) == 1 && v >= 0 && v < PG_N) s_page = v;
    }
    fclose(f);
    if (s_car >= cars()) s_car = 0;
}

static void to_mode(int mode)
{
    if (mode == MODE_OFF) { stop_rx(); s_say[0] = 0; return; }
    start(mode);
    if (s_mode == mode) { s_last_mode = mode; cfg_save(); }
}
static void pick_car(int c)
{
    s_car = c;
    if (s_mode == MODE_LISTEN) start(MODE_LISTEN);
    cfg_save();
}
static void car_step(int by)
{
    const int n = cars(), i = s_eu ? n - 1 - s_car : s_car;
    pick_car(car_at((i + by + n) % n));
}
static void base_step(int by)
{
    if (!s_w.nbase) return;
    const int i = (picked() + by + s_w.nbase) % s_w.nbase;
    s_pick = s_w.base[i].rfpi;
    s_car = s_w.base[i].car;
    if (s_mode == MODE_LISTEN) start(MODE_LISTEN);
    if (i < s_top) s_top = i;
    if (s_fit > 0 && i >= s_top + s_fit) s_top = i - s_fit + 1;
}
static void region(bool eu)
{
    if (eu == s_eu) return;
    const int mode = s_mode;
    stop_rx();
    if (s_running) { say("The radio is still letting go"); return; }
    s_eu = eu;
    s_car = 0;
    clear_all();
    cfg_save();
    if (mode) start(mode);
}
static void page(int p) { s_page = (p + PG_N) % PG_N; cfg_save(); }

static bool key(ls_tk_t k, char ch)
{
    if (k == LS_TK_CHAR && ls_opt_key(&CTX, ch)) return true;
    if (ch >= 'A' && ch <= 'Z') ch += 'a' - 'A';
    if (k == LS_TK_UP || k == LS_TK_DOWN) { const int by = k == LS_TK_UP ? -1 : 1; if (s_page == PG_BASES) base_step(by); else car_step(by); return true; }
    if (k == LS_TK_LEFT || k == LS_TK_RIGHT) { page(s_page + (k == LS_TK_LEFT ? -1 : 1)); return true; }
    if (k == LS_TK_ENTER) { to_mode(s_mode == MODE_LISTEN ? MODE_SCAN : MODE_LISTEN); return true; }
    if (k != LS_TK_CHAR) return false;
    switch (ch) {
    case '1': case '2': page(ch - '1'); return true;
    case 's': to_mode(s_mode == MODE_SCAN ? MODE_OFF : MODE_SCAN); return true;
    case 'l': to_mode(s_mode == MODE_LISTEN ? MODE_OFF : MODE_LISTEN); return true;
    case 'g': region(!s_eu); return true;
    case ',': case '<': if (s_page == PG_BASES) base_step(-1); else car_step(-1); return true;
    case '.': case '>': if (s_page == PG_BASES) base_step(1); else car_step(1); return true;
    case 'c': clear_all(); return true;
    default: return false;
    }
}

static bool touch(int col, int row)
{
    const int b = ls_btn_hit(col, row);
    if (b >= 0 && b < (int)strlen(s_keys)) { if (s_keys[b] == 'o') ls_opt_open(&CTX); else key(LS_TK_CHAR, s_keys[b]); return true; }
    const int t = fk_tab_at(s_tab, PG_N, col, row);
    if (t >= 0) { page(t); return true; }
    if (ls_slide_pick_tap_is_lift(&s_drag)) return true;
    if (tui_rect_contains(s_list, col, row)) {
        const int i = s_top + (row - s_list.y) / 2;
        if (i < s_w.nbase) base_step(i - picked());
    } else if (tui_rect_contains(s_cols, col, row) && s_col_pitch > 0) {
        const int at = s_across ? row : col, i = (at - s_col_x0) / s_col_pitch;
        if (at >= s_col_x0 && i < cars()) pick_car(car_at(i));
    }
    return true;
}

static const char *const MODES[3] = { "OFF", "SCAN", "LISTEN" }, *const REGIONS[2] = { "US", "EU" };
static const char *o_lr_why(const ls_opt_t *o) { (void)o; return have_lr() ? NULL : "needs the LR2021 radio"; }
static int o_mode(const ls_opt_t *o) { (void)o; return s_mode; }
static void o_mode_set(const ls_opt_t *o, int v) { (void)o; to_mode((v % 3 + 3) % 3); }
static int o_region(const ls_opt_t *o) { (void)o; return s_eu; }
static void o_region_set(const ls_opt_t *o, int v) { (void)o; region(v != 0); }
static double o_dwell(const ls_opt_t *o) { (void)o; return s_dwell; }
static void o_dwell_set(const ls_opt_t *o, double v) { (void)o; s_dwell = (int)v; cfg_save(); }
static void o_dwell_show(const ls_opt_t *o, char *out, size_t n) { (void)o; snprintf(out, n, "%d ms", s_dwell); }
static int o_auto(const ls_opt_t *o) { (void)o; return s_auto; }
static void o_auto_set(const ls_opt_t *o, int v) { (void)o; s_auto = v != 0; cfg_save(); }
static void o_count(const ls_opt_t *o, char *out, size_t n) { (void)o; snprintf(out, n, "%d bases", s_w.nbase); }
static void o_clear(const ls_opt_t *o) { (void)o; clear_all(); }

static const ls_opt_t OPT[] = {
    { .label = "RECEIVER", .kind = LS_OPT_CYCLE, .page_key = 's', .names = MODES, .n = 3, .get = o_mode, .set = o_mode_set, .step = 1, .why_not = o_lr_why },
    { .label = "REGION", .kind = LS_OPT_CYCLE, .page_key = 'g', .names = REGIONS, .n = 2, .get = o_region, .set = o_region_set, .step = 1 },
    { .label = "TIME ON EACH", .kind = LS_OPT_LEVEL, .num = o_dwell, .set_num = o_dwell_set, .lo = 200, .hi = 3000, .step = 100,
      .unit = "ms on each carrier", .show = o_dwell_show },
    { .label = "START ON OPEN", .kind = LS_OPT_TOGGLE, .get = o_auto, .set = o_auto_set },
    { .label = "CLEAR", .kind = LS_OPT_ACTION, .mark = LS_OPT_ERASES, .page_key = 'c', .act = o_clear, .show = o_count },
};
static const ls_opt_ctx_t CTX = { .name = "DECT", .job = -1, .radio = LS_RSEL_LORA, LS_OPT_ROWS(OPT) };

static void enter(void)
{
    if (!s_w.car[0].visits) ls_dect_reset(&s_w);
    s_say[0] = 0;
    cfg_load();
    if (s_auto) start(s_last_mode);
}
/* The mesh gets the radio back with the page. */
static void leave(void) { stop_rx(); }

static bool swipe(int dx, int dy, int col, int row) { (void)dy; (void)col; (void)row; return dx && key(dx < 0 ? LS_TK_RIGHT : LS_TK_LEFT, 0); }

const ls_tui_screen_t ls_scr_dect = {
    .name = "DECT",
    .enter = enter, .leave = leave, .draw = draw, .key = key, .touch = touch, .swipe = swipe,
};
