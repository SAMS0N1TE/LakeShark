/* ZIGBEE: what the 2.4 GHz 802.15.4 networks around are saying, on the
   LR2021's O-QPSK receiver.

   AIR is the sixteen channels: how much energy each holds, scan after scan,
   whatever makes it, with the Wi-Fi channels that lie over them, and which
   are clearest. NETWORKS is every network heard, one of them drawn: its hub,
   the routers that pass packets on, the devices that sleep, who talks to
   whom, and each one's level. FRAMES is every frame, the newest on top, one
   of them taken apart. What is learnt from the frames is ls_zb_watch's; the
   driver also writes each session to a .pcap on the card (link type 283: the
   channel, level and LQI go with every frame).

   Nothing here moves unless a frame was heard or a level was read. */

#include "../../ls_tui_screen.h"
#include "labs_modes.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <math.h>
#include <sys/stat.h>
#include <time.h>
#ifdef _WIN32
#include <direct.h>
#define localtime_r(t, m) (localtime_s((m), (t)) ? NULL : (m))
#endif

#include "esp_attr.h"
#include "esp_timer.h"

#include "../../ls_tui_ui.h"
#include "../../ls_drag_scroll.h"
#include "../../ls_braille.h"
#include "../../ls_fieldkit.h"
#include "../../ls_map_ink.h"
#include "../../ls_motion.h"
#include "../../ls_options.h"
#include "../../ls_rfmap.h"
#include "../../ls_zb_watch.h"
#include "../../ls_ble_names.h"
#include "../../ls_app.h"
#include "ls_lora.h"
#include "ls_gps.h"
#ifdef ESP_PLATFORM
#include "ls_lora_lr20xx.h"
#else
#include "labs_sim_radio.h"
#endif

#define WHITE   FK_B(TUI_WHITE)
#define CYAN    FK_B(TUI_CYAN)
#define MAGENTA FK_B(TUI_MAGENTA)
#define YELLOW  FK_B(TUI_YELLOW)
#define GREEN   FK_B(TUI_GREEN)
#define RED     FK_B(TUI_RED)
#define DIMW    FK_A(TUI_WHITE)

#define CH_LO LS_ZB_CH_LO
#define CH_HI LS_ZB_CH_HI
#define NCH LS_ZB_CHANS
#define DWELL_MS 600            /* SCAN: time on each channel */
#define MHZ(ch) (2405u + 5u * (unsigned)((ch) - CH_LO))

enum { MODE_OFF, MODE_SCAN, MODE_LISTEN };
static int s_mode;
static int s_ch = 15;            /* LISTEN's channel, and the picked one */
static int s_scan_ch = CH_LO;
static uint32_t s_hop_ms, s_seen_ms;
static char s_say[80];
static uint32_t s_say_ms;
EXT_RAM_BSS_ATTR static ls_zb_watch_t s_w;
static ls_fresh_t s_new;
static bool s_alone, s_auto = true;
static int s_dwell = DWELL_MS, s_last_mode = MODE_SCAN;

enum { PG_AIR, PG_NETS, PG_FRAMES, PG_N };
static const fk_tab_t TAB[PG_N] = {
    { "AIR", "|.:|", TUI_YELLOW }, { "NETWORKS", "o-@-o", TUI_GREEN }, { "FRAMES", "01 1A", TUI_CYAN },
};
static int s_page;
static tui_rect s_tab[PG_N];
static uint16_t s_pan = 0xffff;         /* the network drawn; 0xffff: the busiest */
static uint8_t s_pan_ch;                /* and its channel */
static bool s_only;                     /* FRAMES: that network's alone */
static bool s_held;                     /* FRAMES: one frame stays put */
EXT_RAM_BSS_ATTR static ls_zb_frame_t s_frame;
static tui_rect s_cols, s_nets, s_rows;
static int s_col_x0, s_col_pitch, s_net_top, s_net_fit;
static int s_row_back[48], s_nrow, s_row_top;
static ls_slide_pick_t s_net_drag, s_row_drag;
static bool s_mark;                     /* the frame held was only slid to: a narrow page keeps its list */

/* Energy: what the receiver reads on a channel whether or not a frame can be
   made of it. The strongest of each visit, scan after scan. */
#define ROUNDS 64
#define NO_LEVEL INT8_MIN
EXT_RAM_BSS_ATTR static int8_t s_eh[ROUNDS][NCH];
static int s_round, s_nround;
static struct { float sum; uint32_t n; int8_t hi, lo, last; } s_en[NCH];
static int8_t s_visit = NO_LEVEL;
#define LISTS 240
EXT_RAM_BSS_ATTR static int8_t s_lis[LISTS];   /* LISTEN: the strongest of each half second */
static int s_nlis, s_lis_at;
static uint32_t s_lis_ms;
static int8_t s_lis_hi = NO_LEVEL;

/* Where each network was strongest, when there was a fix: SAVE writes it. */
static struct { uint16_t pan; uint8_t ch; bool placed; int8_t dbm; double lat, lon; } s_place[LS_ZB_NETS];

#ifndef LS_ZB_ROOT
#define LS_ZB_ROOT "/sdcard/lakeshark"
#endif
#define ZB_DIR LS_ZB_ROOT "/zigbee"
#define ZB_CFG ZB_DIR "/zigbee.cfg"

static uint32_t now_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000); }
static bool have_lr(void)
{
#ifndef ESP_PLATFORM
    if (labs_sim_radio()) return true;
#endif
    return ls_lora_chip() == LS_LORA_CHIP_LR20XX;
}
static void put(tui_surface *sf, tui_rect c, int x, int y, const char *s, uint8_t at) { tui_put_str(sf, c, x, y, s, at); }
static void say(const char *t) { snprintf(s_say, sizeof(s_say), "%s", t); s_say_ms = now_ms(); }

/* ------------------------------------------------------------ receiving */

static void visit_end(void)
{
    if (s_mode == MODE_SCAN) s_eh[s_round][s_scan_ch - CH_LO] = s_visit;
    s_visit = NO_LEVEL;
}
static void round_next(void)
{
    s_round = (s_round + 1) % ROUNDS;
    if (s_nround < ROUNDS) s_nround++;
    memset(s_eh[s_round], NO_LEVEL, sizeof(s_eh[0]));
}
static void stop_rx(void)
{
    if (s_mode != MODE_OFF) { visit_end(); lr20xx_zb_stop(); }
    s_mode = MODE_OFF;
}

static void start(int mode)
{
    char t[80];
    if (!have_lr()) { say("ZIGBEE needs the LR2021 radio"); return; }
    stop_rx();
    const int ch = mode == MODE_SCAN ? CH_LO : s_ch;
    const int e = (int)lr20xx_zb_start((unsigned)ch);
    if (e) { snprintf(t, sizeof(t), "The radio would not start (%d): another app may hold it", e); say(t); return; }
    s_mode = mode;
    s_scan_ch = ch;
    s_hop_ms = s_seen_ms = now_ms();
    s_visit = NO_LEVEL;
    ls_zb_paused(&s_w);
    if (mode == MODE_SCAN) round_next();
    else { s_nlis = s_lis_at = 0; s_lis_ms = now_ms(); s_lis_hi = NO_LEVEL; }
}

static bool fix_now(double *lat, double *lon)
{
    EXT_RAM_BSS_ATTR static ls_gps_state_t g;
    static uint32_t at;
    const uint32_t ms = now_ms();
    if (!at || ms - at > 1000) { ls_gps_get(&g); at = ms; }
    if (!g.fix) return false;
    *lat = g.lat_deg;
    *lon = g.lon_deg;
    return true;
}
static bool place_of(int i, const ls_zb_net_t *n) { return s_place[i].placed && s_place[i].pan == n->pan && s_place[i].ch == n->ch; }
static void place(const ls_zb_net_t *n)
{
    int at = 0;
    for (int i = 0; i < LS_ZB_NETS; i++) {
        if (place_of(i, n)) { at = i; break; }
        if (!s_place[i].placed || ls_zb_net_find(&s_w, s_place[i].pan, s_place[i].ch) < 0) at = i;
    }
    if (n->best_dbm == -128 || (place_of(at, n) && s_place[at].dbm >= n->best_dbm)) return;
    double la, lo;
    if (!fix_now(&la, &lo)) return;
    s_place[at].pan = n->pan; s_place[at].ch = n->ch; s_place[at].placed = true; s_place[at].dbm = n->best_dbm; s_place[at].lat = la; s_place[at].lon = lo;
}

static void pump(void)
{
    if (s_mode == MODE_OFF) return;
    const uint32_t ms = now_ms();
    static lr20xx_zb_frame_t f;
    for (int i = 0; i < 32 && lr20xx_zb_read(&f); i++) {
        ls_zb_feed(&s_w, ms, f.channel, (int)lroundf(f.rssi_half_dbm / 2.0f), f.fcs_ok, f.psdu, f.length);
        ls_fresh_bump(&s_new);
        const ls_zb_frame_t *k = ls_zb_back(&s_w, 0);
        const int n = k && k->pan != 0xffff ? ls_zb_net_find(&s_w, k->pan, k->ch) : -1;
        if (n >= 0) place(&s_w.net[n]);
    }
    const int ch = s_mode == MODE_SCAN ? s_scan_ch : s_ch, c = ch - CH_LO;
    ls_zb_listened(&s_w, (uint8_t)ch, ms - s_seen_ms);
    s_seen_ms = ms;
    /* The level is a command to the radio from the screen's task: twenty a
       second is plenty, and a radio that does not answer is asked once a second. */
    static uint32_t s_ask_ms;
    static bool s_mute;
    float v = NAN;
    if (ms - s_hop_ms > 40 && ms - s_ask_ms >= (s_mute ? 1000u : 50u)) {
        s_ask_ms = ms;
        s_mute = lr20xx_get_rssi_inst(&v) != 0;
        if (s_mute) v = NAN;
    }
    if (isfinite(v) && v < 10 && v > -127) {
        const int8_t d = (int8_t)lroundf(v);
        if (!s_en[c].n || d > s_en[c].hi) s_en[c].hi = d;
        if (!s_en[c].n || d < s_en[c].lo) s_en[c].lo = d;
        s_en[c].sum += v; s_en[c].n++; s_en[c].last = d;
        if (d > s_visit) s_visit = d;
        if (d > s_lis_hi) s_lis_hi = d;
        if (s_mode == MODE_SCAN) s_eh[s_round][c] = s_visit;
    }
    if (s_mode == MODE_LISTEN && ms - s_lis_ms >= 500) {
        s_lis[s_lis_at] = s_lis_hi;
        s_lis_at = (s_lis_at + 1) % LISTS;
        if (s_nlis < LISTS) s_nlis++;
        s_lis_hi = NO_LEVEL;
        s_lis_ms = ms;
    }
    if (s_mode == MODE_SCAN && ms - s_hop_ms >= (uint32_t)s_dwell) {
        visit_end();
        s_scan_ch = s_scan_ch >= CH_HI ? CH_LO : s_scan_ch + 1;
        if (s_scan_ch == CH_LO) round_next();
        ls_zb_paused(&s_w);
        if (lr20xx_zb_hop((unsigned)s_scan_ch)) { stop_rx(); say("The radio stopped answering"); }
        s_hop_ms = s_seen_ms = now_ms();
    }
}

/* ------------------------------------------------------------- drawing */

static int level_step(int dbm) { const int s = (dbm + 105) / 12; return s < 0 ? 0 : s > 4 ? 4 : s; }
static uint8_t level_ink(int dbm) { return FK_A(ls_rfmap_hue(level_step(dbm))); }
static float energy(int c) { return s_en[c].n ? s_en[c].sum / s_en[c].n : NAN; }

static void head(tui_surface *sf, tui_rect a)
{
    char t[64];
    const uint8_t lvl = ls_fresh_level(&s_new, 1200);
    int x = a.x + 1;
    if (s_mode == MODE_SCAN) x += fk_put(sf, a, x, a.y, YELLOW, "SCAN %d", s_scan_ch);
    else if (s_mode == MODE_LISTEN) x += fk_put(sf, a, x, a.y, YELLOW, "LISTEN %d", s_ch);
    else x += fk_put(sf, a, x, a.y, LS_ATTR_DIM, "%s", have_lr() ? "stopped" : "no LR2021");
    if (s_mode) x += fk_put(sf, a, x + 2, a.y, LS_ATTR_DIM, "%u MHz", MHZ(s_mode == MODE_SCAN ? s_scan_ch : s_ch)) + 2;
    if (s_mode) put(sf, a, x + 2, a.y, lvl > 170 ? "(((" : lvl > 85 ? "((" : lvl ? "(" : "", GREEN);
    snprintf(t, sizeof(t), a.w >= 50 ? "%lu frames  %d network%s" : "%lu fr  %d net%s", (unsigned long)s_w.total, s_w.nnet, s_w.nnet == 1 ? "" : "s");
    fk_right(sf, a, a.x + a.w - 1, a.y, CYAN, t);
}

/* Every channel a column: this scan's energy as a bar, the scans before it
   running down, its number and the Wi-Fi channel over it between them. */
static void air(tui_surface *sf, tui_rect a)
{
    const tui_rect in = fk_glass(sf, a, a.w < 32 ? " ENERGY " : " ENERGY ON EVERY CHANNEL ");
    const int pitch = in.w / NCH < 1 ? 1 : in.w / NCH > 6 ? 6 : in.w / NCH, w = pitch > 2 ? pitch - 1 : pitch;
    const int x0 = in.x + (in.w - pitch * NCH) / 2;
    s_cols = in; s_col_x0 = x0; s_col_pitch = pitch;
    const int bars = in.h >= 11 ? in.h / 2 - 1 : in.h >= 9 ? in.h / 2 : in.h - 2, y1 = in.y + bars, falls = in.h - bars - 2;
    ls_ink_keep(in);
    for (int i = 0; i < NCH; i++) {
        const int x = x0 + i * pitch, ch = CH_LO + i;
        const ls_zb_chan_t *c = &s_w.chan[i];
        int now = NO_LEVEL;                                  /* this scan's, else the one before */
        for (int k = 0; k < 2 && now == NO_LEVEL && k < s_nround; k++) now = s_eh[(s_round + ROUNDS - k) % ROUNDS][i];
        if (now == NO_LEVEL && s_en[i].n) now = s_en[i].last;
        if (now != NO_LEVEL) {
            int up = (now + 110) * bars * 4 / 80;
            up = up < 1 ? 1 : up > bars * 4 ? bars * 4 : up;
            for (int r = 0; r < bars; r++) {
                const int k = up - (bars - 1 - r) * 4;
                if (k <= 0) continue;
                const unsigned d = k > 4 ? 4u : (unsigned)k;
                const uint8_t at = FK_A(ls_rfmap_hue((bars - r) * 5 / (bars + 1)));
                for (int q = 0; q < w; q++) ls_braille_put(sf, in, x + q, in.y + r, (int16_t)(0x2800 | ls_braille_column(d, 0) | ls_braille_column(d, 1)), at);
            }
        }
        if (c->best_dbm != LS_ZB_NO_DBM && pitch >= 2) {                       /* frames were read here: how strong the best was */
            int y = in.y + bars - 1 - (c->best_dbm + 110) * bars / 80;
            if (y < in.y) y = in.y;
            tui_put_char(sf, in, x, y, '<', WHITE);
        }
        char n[4];
        const bool here = ch == (s_mode == MODE_SCAN ? s_scan_ch : s_ch);
        /* no gap between them at two cells each: every third number, and the one being heard */
        if (pitch == 2 && !here && (i % 3 || ch - 1 == (s_mode == MODE_SCAN ? s_scan_ch : s_ch))) snprintf(n, sizeof(n), " .");
        else snprintf(n, sizeof(n), "%d", pitch >= 2 ? ch : ch % 10);
        put(sf, in, x, y1, n, here ? TUI_ATTR(TUI_BLACK, TUI_YELLOW | TUI_BRIGHT) : ch == s_ch ? YELLOW : c->frames ? WHITE : LS_ATTR_DIM);
        const int wifi = ls_zb_wifi_over(ch);
        for (int q = 0; q < pitch && wifi; q++) tui_put_char(sf, in, x + q, y1 + 1, '~', FK_A(TUI_BLUE | TUI_BRIGHT));
        for (int r = 0; r < falls && r + 1 < s_nround; r++) {
            const int8_t v = s_eh[(s_round + 2 * ROUNDS - 1 - r) % ROUNDS][i];
            if (v == NO_LEVEL) continue;
            for (int q = 0; q < w; q++) tui_put_char(sf, in, x + q, y1 + 2 + r, ls_rfmap_glyph(level_step(v)), level_ink(v));
        }
    }
    static const struct { int ch, over; } WIFI[3] = {{1, 11}, {6, 16}, {11, 21}};
    for (int k = 0; k < 3 && pitch >= 2; k++) {
        char t[12];
        snprintf(t, sizeof(t), pitch >= 3 ? " Wi-Fi %d " : "WiFi%d", WIFI[k].ch);
        put(sf, in, x0 + (WIFI[k].over - CH_LO) * pitch + (4 * pitch - (int)strlen(t)) / 2, y1 + 1, t, FK_A(TUI_BLUE | TUI_BRIGHT));
    }
    if (!s_nround && !s_en[s_ch - CH_LO].n) fk_mid(sf, in, in.y + bars / 2, LS_ATTR_DIM, have_lr() ? "not scanned yet" : "no radio here for 802.15.4");
}

static bool lis_get(void *p, int i, float *v)
{
    const int n = *(const int *)p, k = n - i;
    if (k < 1 || k > s_nlis) return false;
    const int8_t x = s_lis[(s_lis_at + 2 * LISTS - k) % LISTS];
    *v = x;
    return x != NO_LEVEL;
}
static bool scan_get(void *p, int i, float *v)
{
    const int n = *(const int *)p, k = n - i;                /* scans back, 1 the newest */
    if (k < 1 || k > s_nround) return false;
    const int8_t x = s_eh[(s_round + 2 * ROUNDS + 1 - k) % ROUNDS][s_ch - CH_LO];
    *v = x;
    return x != NO_LEVEL;
}
/* The picked channel in figures, and its level over time. */
static void channel(tui_surface *sf, tui_rect a)
{
    char t[64];
    const int c = s_ch - CH_LO, wifi = ls_zb_wifi_over(s_ch);
    const ls_zb_chan_t *k = &s_w.chan[c];
    snprintf(t, sizeof(t), a.w < 26 ? " CH %d " : " CHANNEL %d, %u MHz ", s_ch, MHZ(s_ch));
    const tui_rect in = fk_glass(sf, a, t);
    const float e = energy(c), busy = ls_zb_busy(k);
    const bool roomy = in.w >= 40;
    if (isfinite(e)) snprintf(t, sizeof(t), "%.0f", e); else snprintf(t, sizeof(t), "--");
    const int x = fk_big(sf, in, in.x, in.y, t, isfinite(e) ? level_ink((int)e) | TUI_BRIGHT : LS_ATTR_DIM) + 1;
    put(sf, in, x, in.y + 2, "dBm", LS_ATTR_DIM);
    const int col = roomy ? in.x + in.w * 2 / 5 : in.x;
    int y = roomy ? in.y : in.y + 3;
    if (s_en[c].n) fk_put(sf, in, col, y++, WHITE, "%d to %d", s_en[c].lo, s_en[c].hi);
    else fk_put(sf, in, col, y++, LS_ATTR_DIM, "not read yet");
    if (busy >= 0) fk_put(sf, in, col, y++, k->frames ? GREEN : LS_ATTR_DIM, roomy ? "%lu frames, %.2f%% of air" : "%lu fr %.1f%%", (unsigned long)k->frames, busy);
    fk_put(sf, in, col, y++, wifi ? FK_A(TUI_BLUE | TUI_BRIGHT) : GREEN, wifi ? roomy ? "under Wi-Fi channel %d" : "Wi-Fi %d" : roomy ? "clear of Wi-Fi 1, 6, 11" : "clear", wifi);
    int nets = 0;
    for (int i = 0; i < s_w.nnet; i++) nets += s_w.net[i].ch == s_ch;
    if (roomy && nets) { snprintf(t, sizeof(t), "%d network%s", nets, nets == 1 ? "" : "s"); fk_right(sf, in, in.x + in.w, in.y, CYAN, t); }
    y = roomy ? in.y + 4 : y;
    const int h = in.y + in.h - y - 1;
    if (h < 2) return;
    const bool lis = s_mode == MODE_LISTEN || (s_mode == MODE_OFF && s_nlis > s_nround);
    int n = lis ? in.w * 2 > LISTS ? LISTS : in.w * 2 : in.w > ROUNDS ? ROUNDS : in.w;
    fk_hills(sf, tui_rect_make(in.x, y, in.w, h), lis ? lis_get : scan_get, &n, n, -110, -30, 0);
    if (lis) { char s[16]; snprintf(t, sizeof(t), roomy ? "the last %s" : "%s", fk_span((uint32_t)n / 2, s, sizeof(s))); }
    else snprintf(t, sizeof(t), roomy ? "%d of the last %d scans" : "%d scans", s_nround < n ? s_nround : n, n);
    fk_put(sf, in, in.x, in.y + in.h - 1, LS_ATTR_DIM, "%s", t);
    if (roomy) fk_right(sf, in, in.x + in.w, in.y + in.h - 1, LS_ATTR_DIM, "-110 to -30 dBm");
}
static int read_so_far(void) { int n = 0; for (int i = 0; i < NCH; i++) n += s_en[i].n != 0; return n; }
/* Quietest first: energy, then the share of the air in use. Only channels that
   were read: with none there is no panel. */
static void clearest(tui_surface *sf, tui_rect a)
{
    char head[40];
    int o[NCH], n = 0;
    for (int i = 0; i < NCH; i++) if (s_en[i].n) o[n++] = i;
    if (n < NCH) snprintf(head, sizeof(head), a.w < 32 ? " CLEAREST %d/16 " : " CLEAREST OF THE %d READ ", n);
    else snprintf(head, sizeof(head), a.w < 32 ? " CLEAREST " : " CLEAREST CHANNELS ");
    const tui_rect in = fk_glass(sf, a, head);
    #define COST(i) (energy(i) + 2 * fmaxf(0, ls_zb_busy(&s_w.chan[i])))
    for (int i = 1; i < n; i++) for (int j = i; j > 0 && COST(o[j]) < COST(o[j - 1]); j--) { const int t = o[j]; o[j] = o[j - 1]; o[j - 1] = t; }
    #undef COST
    for (int r = 0; r < in.h && r < n; r++) {
        const int i = o[r], wifi = ls_zb_wifi_over(CH_LO + i);
        fk_put(sf, in, in.x, in.y + r, r < 3 ? GREEN : WHITE, "%2d", CH_LO + i);
        fk_put(sf, in, in.x + 4, in.y + r, level_ink((int)energy(i)), "%.0f", energy(i));
        const int mw = in.w - (in.w >= 40 ? 24 : 9);
        if (mw >= 4) for (int q = 0; q < mw; q++) { const bool on = q < (int)((energy(i) + 110) * mw / 80); tui_put_char(sf, in, in.x + 9 + q, in.y + r, on ? '=' : '-', on ? level_ink((int)energy(i)) : LS_ATTR_FAINT); }
        if (in.w >= 40) { char t[24]; if (wifi) snprintf(t, sizeof(t), "Wi-Fi %d", wifi); else snprintf(t, sizeof(t), "clear"); fk_right(sf, in, in.x + in.w, in.y + r, wifi ? FK_A(TUI_BLUE | TUI_BRIGHT) : GREEN, t); }
    }
}

/* ---- NETWORKS ----------------------------------------------------------- */

static int s_order[LS_ZB_NETS];
static void sort_nets(void)
{
    for (int i = 0; i < s_w.nnet; i++) s_order[i] = i;
    for (int i = 1; i < s_w.nnet; i++)
        for (int j = i; j > 0 && s_w.net[s_order[j]].frames > s_w.net[s_order[j - 1]].frames; j--) { const int t = s_order[j]; s_order[j] = s_order[j - 1]; s_order[j - 1] = t; }
}
static const ls_zb_net_t *shown_net(void)
{
    const int i = ls_zb_net_find(&s_w, s_pan, s_pan_ch);
    if (i >= 0) return &s_w.net[i];
    sort_nets();
    return s_w.nnet ? &s_w.net[s_order[0]] : NULL;
}
static void pick(const ls_zb_net_t *n) { s_pan = n->pan; s_pan_ch = n->ch; }
static bool in_net(const ls_zb_frame_t *f, const ls_zb_net_t *n) { return f->pan == n->pan && f->ch == n->ch; }
static void ago(uint32_t ms, char *out, size_t n) { const uint32_t s = (now_ms() - ms) / 1000; if (s < 3) snprintf(out, n, "now"); else fk_span(s, out, n); }

static void nets(tui_surface *sf, tui_rect a)
{
    char t[64], g[16];
    if (s_w.ngp) snprintf(t, sizeof(t), a.w >= 34 ? " HEARD, AND %d GREEN POWER " : " HEARD +%d GP ", s_w.ngp);
    else snprintf(t, sizeof(t), " HEARD ");
    const tui_rect in = fk_glass(sf, a, t);
    const ls_zb_net_t *on = shown_net();
    int at = -1;
    sort_nets();
    s_net_fit = in.h / 2;
    s_nets = tui_rect_make(in.x, in.y, in.w, s_net_fit * 2);
    for (int k = 0; k < s_w.nnet; k++) if (&s_w.net[s_order[k]] == on) at = k;
    if (ls_slide_view(&s_net_drag, s_nets, 2, &s_net_top, s_w.nnet, s_net_fit, &at)) pick(on = &s_w.net[s_order[at]]);
    if (!s_w.nnet) {
        int read = 0;
        uint32_t ms = 0;
        for (int i = 0; i < NCH; i++) { read += s_w.chan[i].listened_ms > 0; ms += s_w.chan[i].listened_ms; }
        fk_put(sf, in, in.x, in.y, WHITE, in.w < 20 ? "None heard yet" : "No network heard yet");
        fk_put(sf, in, in.x, in.y + 1, LS_ATTR_DIM, in.w >= 34 ? "%d of 16 channels, %s listened" : "%d channels, %s", read, fk_span(ms / 1000, g, sizeof(g)));
        return;
    }
    for (int r = 0; r < s_net_fit && s_net_top + r < s_w.nnet; r++) {
        const ls_zb_net_t *n = &s_w.net[s_order[s_net_top + r]];
        const tui_rect q = tui_rect_make(in.x, in.y + r * 2, in.w, 2);
        const bool sel = n == on;
        if (sel) tui_fill(sf, q, ' ', TUI_ATTR(TUI_BLACK, TUI_GREEN));
        const uint8_t hi = sel ? TUI_ATTR(TUI_BLACK, TUI_GREEN) : WHITE, lo = sel ? hi : LS_ATTR_DIM;
        int x = q.x + 1 + fk_put(sf, q, q.x + 1, q.y, hi, "%04X", n->pan) + 2;
        if (q.w >= 34) {
            x += fk_put(sf, q, x, q.y, sel ? hi : n->zigbee ? YELLOW : MAGENTA, "%s", ls_zb_stack_name(n)) + 2;
            if (n->joinable) fk_put(sf, q, x, q.y, sel ? hi : RED, q.w >= 40 ? "OPEN TO JOIN" : "OPEN");
        } else if (n->joinable) fk_put(sf, q, x - 1, q.y, sel ? hi : RED, "OPEN");
        else fk_put(sf, q, x - 1, q.y, lo, "%d dev", n->ndev);
        if (n->best_dbm == -128) snprintf(t, sizeof(t), "--");
        else snprintf(t, sizeof(t), q.w >= 34 ? "%d dBm" : "%d", n->best_dbm);
        fk_right(sf, q, q.x + q.w - 1, q.y, sel ? hi : level_ink(n->best_dbm), t);
        ago(n->last_ms, g, sizeof(g));
        if (q.w >= 40) fk_put(sf, q, q.x + 1, q.y + 1, lo, "ch %d  %d devices  %lu frames", n->ch, n->ndev, (unsigned long)n->frames);
        else fk_put(sf, q, q.x + 1, q.y + 1, lo, "ch %d", n->ch);
        fk_right(sf, q, q.x + q.w - 1, q.y + 1, lo, g);
    }
    if (s_net_top + s_net_fit < s_w.nnet) { snprintf(t, sizeof(t), " %d more v ", s_w.nnet - s_net_top - s_net_fit); fk_right(sf, a, a.x + a.w - 3, a.y + a.h - 1, GREEN, t); }
}

static uint8_t role_ink(const ls_zb_dev_t *d) { return d->role == LS_ZB_COORDINATOR ? YELLOW : d->role == LS_ZB_ROUTER ? CYAN : d->role == LS_ZB_END ? GREEN : WHITE; }
static void dev_text(const ls_zb_dev_t *d, char *out, size_t n)
{
    char a[20];
    if (d->addr > 0xffff) snprintf(a, sizeof(a), "..%04X", (unsigned)(d->addr & 0xffff));
    else snprintf(a, sizeof(a), "%04X", (unsigned)d->addr);
    snprintf(out, n, d->role == LS_ZB_COORDINATOR ? "[%s]" : d->role == LS_ZB_ROUTER ? "<%s>" : d->role == LS_ZB_END ? "(%s)" : "%s", a);
}

/* The network as its frames show it: the hub in the middle, routers round
   it, the rest outside near whoever they talk to. */
static void net_map(tui_surface *sf, tui_rect a, const ls_zb_net_t *n)
{
    static EXT_RAM_BSS_ATTR fk_spot_t at[LS_ZB_DEVS];
    static fk_tie_t tie[LS_ZB_LINKS];
    char t[64];
    snprintf(t, sizeof(t), n ? a.w >= 40 ? " %04X, WHO TALKS TO WHOM " : " %04X " : " WHO TALKS TO WHOM ", n ? n->pan : 0);
    const tui_rect in = fk_glass(sf, a, t);
    if (!n) { fk_mid(sf, in, in.y + in.h / 2, LS_ATTR_DIM, "nobody heard yet"); return; }
    ls_ink_keep(in);
    const uint32_t ms = now_ms();
    const int W = in.w * 2, H = in.h * 4;
    int hub = -1, inner[LS_ZB_DEVS], ni = 0, outer[LS_ZB_DEVS], no = 0;
    float ang[LS_ZB_DEVS] = {0};
    for (int i = 0; i < n->ndev; i++) if (hub < 0 && n->dev[i].role == LS_ZB_COORDINATOR) hub = i;
    for (int i = 0; i < n->ndev; i++) {
        if (i == hub) continue;
        if (n->dev[i].role == LS_ZB_ROUTER) inner[ni++] = i; else outer[no++] = i;
    }
    for (int i = 0; i < ni; i++) ang[inner[i]] = 6.2831853f * (i + 0.5f) / ni;
    for (int i = 0; i < no; i++) {                          /* where its partner is, else where it falls */
        ang[outer[i]] = 6.2831853f * i / no;
        uint32_t most = 0;
        for (int k = 0; k < n->nlink; k++) {
            const ls_zb_link_t *l = &n->link[k];
            const int o = l->to_all ? -1 : l->a == outer[i] ? l->b : l->b == outer[i] ? l->a : -1;
            if (o < 0 || o == hub || n->dev[o].role != LS_ZB_ROUTER || l->frames <= most) continue;
            most = l->frames;
            ang[outer[i]] = ang[o] + 0.01f * i;
        }
    }
    for (int i = 1; i < no; i++) for (int j = i; j > 0 && ang[outer[j]] < ang[outer[j - 1]]; j--) { const int q = outer[j]; outer[j] = outer[j - 1]; outer[j - 1] = q; }
    const float rx = W / 2.0f - 9, ry = H / 2.0f - 5, off = no ? ang[outer[0]] : 0;
    for (int i = 0; i < no; i++) ang[outer[i]] = off + 6.2831853f * i / no;
    for (int i = 0; i < n->ndev; i++) {
        const ls_zb_dev_t *d = &n->dev[i];
        const float r = i == hub ? 0 : d->role == LS_ZB_ROUTER ? no ? 0.52f : 0.85f : 1;
        at[i].x = W / 2 + (int)lroundf(r * rx * sinf(ang[i]));
        at[i].y = H / 2 - (int)lroundf(r * ry * cosf(ang[i]));
        at[i].ink = role_ink(d);
        at[i].hot = d->heard && ms - d->last_ms < FK_FLIGHT_MS;
        at[i].dim = !d->heard;
        dev_text(d, at[i].text, sizeof(at[i].text));
    }
    for (int k = 0; k < n->nlink; k++) tie[k] = (fk_tie_t){ n->link[k].a, n->link[k].to_all ? -1 : n->link[k].b, ms - n->link[k].last_ms };
    if (ls_ink_begin_braille(in)) { ls_ink_set_tint(0); fk_ties(at, tie, n->nlink); ls_ink_flush(sf, tui_rect_make(0, -1, 0, 0)); }
    fk_spots(sf, in, at, n->ndev);
}

/* Who made it, by its long address: the names pack on the card knows. */
static bool maker(uint64_t ext, char *out, size_t n)
{
    uint8_t mac[6];
    for (int i = 0; i < 6; i++) mac[i] = (uint8_t)(ext >> (56 - 8 * i));
    return ext && ls_ble_names_maker(mac, out, n);
}
static uint64_t long_of(const ls_zb_dev_t *d) { return d->addr > 0xffff ? d->addr : d->ext; }
/* Who is in it: what each does, how often it speaks and how loudly. */
static void devices(tui_surface *sf, tui_rect a, const ls_zb_net_t *n)
{
    char t[64], g[24];
    if (n) snprintf(t, sizeof(t), a.w < 30 ? " %d%s DEVICES " : " %d%s DEVICES, %s ", n->ndev, n->more_devs ? "+" : "", n->sealed ? n->open_seen ? "SOME FRAMES IN THE CLEAR" : "ENCRYPTED" : n->open_seen ? "IN THE CLEAR" : "NO DATA YET");
    else snprintf(t, sizeof(t), " DEVICES ");
    const tui_rect in = fk_glass(sf, a, t);
    if (!n) { fk_put(sf, in, in.x, in.y, LS_ATTR_DIM, "none yet"); return; }
    int o[LS_ZB_DEVS];
    for (int i = 0; i < n->ndev; i++) o[i] = i;
    for (int i = 1; i < n->ndev; i++) for (int j = i; j > 0 && n->dev[o[j]].frames > n->dev[o[j - 1]].frames; j--) { const int q = o[j]; o[j] = o[j - 1]; o[j - 1] = q; }
    int y = in.y;
    if (in.w >= 40 && in.h >= 6) {
        if (n->ext_pan) { ls_zb_addr(n->ext_pan, 8, g, sizeof(g)); fk_put(sf, in, in.x, y, LS_ATTR_DIM, "%s %s", n->name[0] ? n->name : "long name", g); }
        else fk_put(sf, in, in.x, y, LS_ATTR_DIM, "%s", in.w >= 48 ? "no beacon heard, so no long name" : "no beacon heard yet");
        snprintf(t, sizeof(t), n->air_us < 1000000 ? "%.0f ms on air" : "%.1f s on air", n->air_us < 1000000 ? n->air_us / 1e3 : n->air_us / 1e6);
        fk_right(sf, in, in.x + in.w, y++, LS_ATTR_DIM, t);
    }
    for (int i = 0; i < n->ndev && y < in.y + in.h; i++, y++) {
        const ls_zb_dev_t *d = &n->dev[o[i]];
        dev_text(d, t, sizeof(t));
        put(sf, in, in.x, y, t, role_ink(d));
        if (in.w >= 40) fk_put(sf, in, in.x + 9, y, LS_ATTR_DIM, "%s", ls_zb_role_name(d->role));
        if (!d->heard) { fk_right(sf, in, in.x + in.w, y, LS_ATTR_DIM, in.w >= 30 ? "only spoken to" : "--"); continue; }
        /* its last levels, one mark each */
        const int k = d->nsig < LS_ZB_SIG ? d->nsig : LS_ZB_SIG;
        int room = in.w >= 40 ? in.w - 38 : in.w - 20;
        char who[32];
        if (in.w >= 58 && maker(long_of(d), who, sizeof(who))) { fk_put(sf, in, in.x + 29, y, CYAN, "%.12s", who); room -= 11; }
        for (int q = 0; q < room && q < k; q++) {
            const int8_t v = d->sig[(d->nsig + LS_ZB_SIG - 1 - q) % LS_ZB_SIG];
            tui_put_char(sf, in, in.x + in.w - 6 - q, y, ls_rfmap_glyph(level_step(v)), level_ink(v));
        }
        if (in.w >= 40) { snprintf(t, sizeof(t), "%lu", (unsigned long)d->frames); fk_right(sf, in, in.x + 27, y, WHITE, t); }
        if (!d->nsig) { fk_right(sf, in, in.x + in.w, y, LS_ATTR_DIM, "--"); continue; }
        snprintf(t, sizeof(t), "%d", d->dbm);
        fk_right(sf, in, in.x + in.w, y, level_ink(d->dbm), t);
    }
}

/* ---- FRAMES --------------------------------------------------------------- */

static uint8_t kind_ink(const ls_zb_frame_t *f)
{
    static const uint8_t I[4] = { TUI_YELLOW, TUI_GREEN, TUI_BLUE, TUI_MAGENTA };
    return !f->ok ? RED : !f->parsed ? LS_ATTR_DIM : FK_B(I[f->h.type & 3]);
}
static void kinds(tui_surface *sf, tui_rect r)
{
    uint32_t k[LS_ZB_KINDS] = {0}, all = 0;
    for (int i = 0; i < s_w.nframe; i++) { const ls_zb_frame_t *f = ls_zb_back(&s_w, i); k[!f->ok || !f->parsed ? LS_ZB_BAD : f->h.type & 3]++; all++; }
    static const char *const N[LS_ZB_KINDS] = { "beacon", "data", "answer", "command", "damaged" };
    static const uint8_t I[LS_ZB_KINDS] = { TUI_YELLOW, TUI_GREEN, TUI_BLUE, TUI_MAGENTA, TUI_RED };
    int x = r.x, word = r.x;
    for (int i = 0; i < LS_ZB_KINDS && all; i++) {
        if (!k[i]) continue;
        int w = (int)((k[i] * (uint32_t)r.w + all / 2) / all);
        if (w < 1) w = 1;
        for (int q = 0; q < w && x < r.x + r.w; q++) tui_put_char(sf, r, x++, r.y, '=', FK_B(I[i]));
        if (r.h > 1 && word < r.x + r.w - 8) word += fk_put(sf, r, word, r.y + 1, FK_B(I[i]), r.w >= 40 ? "%lu %s" : "%lu %.3s", (unsigned long)k[i], N[i]) + 2;
    }
}
static void hold(int back);
static void frame_list(tui_surface *sf, tui_rect a)
{
    char t[96], g[16];
    const ls_zb_net_t *net = s_only ? shown_net() : NULL;
    if (net) snprintf(t, sizeof(t), " ONLY %04X ", net->pan); else snprintf(t, sizeof(t), a.w < 32 ? " FRAMES " : " EVERY FRAME, NEWEST FIRST ");
    const tui_rect in = fk_glass(sf, a, t);
    s_rows = tui_rect_make(in.x, in.y + 2, in.w, in.h - 2);
    s_nrow = 0;
    if (!s_w.nframe) { fk_put(sf, in, in.x, in.y, WHITE, "No frame heard yet"); return; }
    kinds(sf, tui_rect_make(in.x, in.y, in.w, 2));
    int n = 0, sel = -1;
    for (int k = 0; k < s_w.nframe; k++) {
        const ls_zb_frame_t *f = ls_zb_back(&s_w, k);
        if (net && !in_net(f, net)) continue;
        if (s_held && f->ms == s_frame.ms && f->len == s_frame.len && !memcmp(f->psdu, s_frame.psdu, f->len)) sel = n;
        n++;
    }
    if (ls_slide_view(&s_row_drag, s_rows, 2, &s_row_top, n, s_rows.h / 2, &sel))
        for (int k = 0, i = 0; k < s_w.nframe; k++) if ((!net || in_net(ls_zb_back(&s_w, k), net)) && i++ == sel) { hold(k); s_mark = true; }
    int skip = s_row_top;
    for (int k = 0; k < s_w.nframe && (s_nrow + 1) * 2 <= s_rows.h && s_nrow < 48; k++) {
        const ls_zb_frame_t *f = ls_zb_back(&s_w, k);
        if ((net && !in_net(f, net)) || skip-- > 0) continue;
        const int y = s_rows.y + s_nrow * 2;
        const bool on = s_held && f->ms == s_frame.ms && f->len == s_frame.len && !memcmp(f->psdu, s_frame.psdu, f->len);
        const tui_rect q = tui_rect_make(in.x, y, in.w, 2);
        if (on) tui_fill(sf, q, ' ', TUI_ATTR(TUI_BLACK, TUI_CYAN));
        const uint8_t hi = on ? TUI_ATTR(TUI_BLACK, TUI_CYAN) : kind_ink(f), lo = on ? hi : LS_ATTR_DIM;
        ls_zb_line(f, t, sizeof(t));
        put(sf, q, q.x + 1, y, t, hi);
        ago(f->ms, g, sizeof(g));
        if (f->pan != 0xffff) fk_put(sf, q, q.x + 1, y + 1, lo, q.w >= 46 ? "%04X  ch %d  %u bytes  %.1f ms" : q.w >= 40 ? "%04X  ch %d  %u B  %.1f ms" : "%04X ch %d", f->pan, f->ch, f->len, ls_zb_air_us(f->len) / 1000.0);
        else fk_put(sf, q, q.x + 1, y + 1, lo, q.w >= 46 ? "      ch %d  %u bytes  %.1f ms" : q.w >= 40 ? "      ch %d  %u B  %.1f ms" : "ch %d %u B", f->ch, f->len, ls_zb_air_us(f->len) / 1000.0);
        if (f->dbm == LS_ZB_NO_DBM) snprintf(t, sizeof(t), q.w >= 40 ? "--  %s" : "--", g);
        else snprintf(t, sizeof(t), q.w >= 40 ? "%d dBm  %s" : "%d", f->dbm, g);
        fk_right(sf, q, q.x + q.w - 1, y + 1, on ? hi : f->dbm == LS_ZB_NO_DBM ? LS_ATTR_DIM : level_ink(f->dbm), t);
        s_row_back[s_nrow++] = k;
    }
}
/* How strong the sender's frames came in, oldest first. */
static int8_t s_from[LS_ZB_FRAMES];
static bool from_get(void *p, int i, float *v) { if (i < 0 || i >= *(const int *)p) return false; *v = s_from[i]; return true; }
static void sender_levels(tui_surface *sf, tui_rect r, const ls_zb_frame_t *f)
{
    char t[24];
    int n = 0, lo = 0, hi = -127;
    if (!f->ok || !f->parsed || !f->h.src.addr_len) return;
    for (int k = s_w.nframe - 1; k >= 0; k--) {
        const ls_zb_frame_t *q = ls_zb_back(&s_w, k);
        if (!q->ok || !q->parsed || q->h.src.addr_len != f->h.src.addr_len || q->h.src.addr != f->h.src.addr || q->pan != f->pan || q->ch != f->ch || q->dbm == LS_ZB_NO_DBM) continue;
        s_from[n++] = (int8_t)q->dbm;
        if (q->dbm < lo) lo = q->dbm;
        if (q->dbm > hi) hi = q->dbm;
    }
    if (n < 1) return;
    int from = n > r.w ? n - r.w : 0;
    if (from) memmove(s_from, s_from + from, (size_t)(n - from));
    n -= from;
    ls_zb_addr(f->h.src.addr, f->h.src.addr_len, t, sizeof(t));
    if (r.w >= 40) fk_put(sf, r, r.x, r.y, LS_ATTR_DIM, n == 1 ? "%s heard once, %d dBm" : "%s, last %d frames, %d to %d dBm", t, n == 1 ? hi : n, lo, hi);
    else {
        fk_put(sf, r, r.x, r.y++, LS_ATTR_DIM, "ITS LEVEL");
        r.h--;
        if (n == 1) fk_put(sf, r, r.x, r.y, WHITE, "heard once, %d dBm", hi);
        else fk_put(sf, r, r.x, r.y, WHITE, "last %d, %d to %d", n, lo, hi);
    }
    const int w = n * 2 > r.w ? n : n * 2;
    fk_hills(sf, tui_rect_make(r.x, r.y + 1, w, r.h - 1), from_get, &n, n, -110, -30, 0);
}
/* One frame taken apart: its fields in words, then its bytes, coloured by
   what they are: addresses, the network's header, the rest, the checksum. */
static void frame_one(tui_surface *sf, tui_rect a)
{
    char t[64], g[16];
    const ls_zb_frame_t *f = s_held ? &s_frame : NULL;
    const ls_zb_net_t *net = s_only ? shown_net() : NULL;
    for (int k = 0; !f && k < s_w.nframe; k++) { const ls_zb_frame_t *q = ls_zb_back(&s_w, k); if (!net || in_net(q, net)) f = q; }
    if (f) ago(f->ms, g, sizeof(g));
    snprintf(t, sizeof(t), !f ? " ONE FRAME " : s_held ? " HELD, FROM %s AGO " : " THE NEWEST ", g);
    if (f && s_held && !strcmp(g, "now")) snprintf(t, sizeof(t), " HELD ");
    const tui_rect in = fk_glass(sf, a, t);
    if (!f) { fk_put(sf, in, in.x, in.y, LS_ATTR_DIM, "nothing to take apart yet"); return; }
    ls_zb_field_t r[24];
    int n = ls_zb_explain(f, r, 22);
    const int at_net = f->parsed && f->pan != 0xffff && f->h.src.addr_len ? ls_zb_net_find(&s_w, f->pan, f->ch) : -1;
    const int by = at_net >= 0 ? ls_zb_dev_find(&s_w.net[at_net], f->h.src.addr) : -1;
    if (by >= 0) {                                       /* what is known of the one that sent it */
        const ls_zb_dev_t *d = &s_w.net[at_net].dev[by];
        const int each = ls_zb_per_min(d), of = ls_zb_heard(d);
        char who[32];
        if (maker(long_of(d), who, sizeof(who))) { snprintf(r[n].name, sizeof(r[n].name), "MAKER"); snprintf(r[n++].value, sizeof(r[0].value), "%s", who); }
        if (each >= 0) {
            snprintf(r[n].name, sizeof(r[n].name), "SENDS");
            if (of >= 0) snprintf(r[n].value, sizeof(r[n].value), "%d a minute, %d%% heard here", each, of);
            else snprintf(r[n].value, sizeof(r[n].value), "%d a minute", each);
            n++;
        }
    }
    const int per = in.w >= 40 ? 16 : 8, hex = (f->len + per - 1) / per, two = in.w >= 76 ? 2 : 1;
    int rows = in.h - (hex + 1 > in.h / 2 ? in.h / 2 : hex + 1);
    if (rows * two < n && in.h < 14) rows = in.h;                     /* no room for both: the words */
    for (int i = 0; i < n && i < rows * two; i++) {
        const int x = in.x + i / rows * (in.w / two), y = in.y + i % rows;
        fk_put(sf, in, x, y, LS_ATTR_DIM, "%s", r[i].name);
        fk_put(sf, in, x + 11, y, i ? WHITE : kind_ink(f), "%.*s", in.w / two - 12, r[i].value);
    }
    int y = in.y + (n < rows ? n : rows) + 1;
    for (int at = 0; at < f->len && y < in.y + in.h; at += per, y++) {
        fk_put(sf, in, in.x, y, LS_ATTR_FAINT, "%02X", at);
        for (int i = 0; i < per && at + i < f->len; i++) {
            const int b = at + i;
            const uint8_t ink = b >= f->len - 2 ? LS_ATTR_DIM : !f->parsed ? WHITE : b < 3 ? MAGENTA : b < f->h.body ? CYAN : f->h.has_nwk && b < f->h.body + 8 ? YELLOW : GREEN;
            fk_put(sf, in, in.x + 3 + i * (per == 16 && in.w < 51 ? 2 : 3), y, per == 16 && in.w < 51 && (i & 1) ? (ink & ~TUI_BRIGHT) : ink, "%02X", f->psdu[b]);
        }
    }
    if (in.y + in.h - ++y >= 4) sender_levels(sf, tui_rect_make(in.x, y, in.w, in.y + in.h - y), f);
    else if (in.w >= 66 && two == 1) sender_levels(sf, tui_rect_make(in.x + in.w - 20, in.y, 20, 8), f);
}

/* ------------------------------------------------------------- the card */

static int make_dir(const char *p)
{
#ifdef _WIN32
    return _mkdir(p);
#else
    return mkdir(p, 0775);
#endif
}
static bool zb_dir(void)
{
    make_dir(LS_ZB_ROOT);
    return make_dir(ZB_DIR) == 0 || errno == EEXIST;
}
static void cfg_save(void)
{
    if (!s_alone || !zb_dir()) return;
    FILE *f = fopen(ZB_CFG, "w");
    if (!f) return;
    fprintf(f, "ch=%d\ndwell=%d\nauto=%d\nmode=%d\npage=%d\n", s_ch, s_dwell, s_auto ? 1 : 0, s_last_mode, s_page);
    fclose(f);
}
static void cfg_load(void)
{
    FILE *f = fopen(ZB_CFG, "r");
    if (!f) return;
    char line[32];
    while (fgets(line, sizeof(line), f)) {
        int v;
        if (sscanf(line, "ch=%d", &v) == 1 && v >= CH_LO && v <= CH_HI) s_ch = v;
        else if (sscanf(line, "dwell=%d", &v) == 1 && v >= 200 && v <= 3000) s_dwell = v;
        else if (sscanf(line, "auto=%d", &v) == 1) s_auto = v != 0;
        else if (sscanf(line, "mode=%d", &v) == 1 && (v == MODE_SCAN || v == MODE_LISTEN)) s_last_mode = v;
        else if (sscanf(line, "page=%d", &v) == 1 && v >= 0 && v < PG_N) s_page = v;
    }
    fclose(f);
}

/* Quoted when it has to be, and never the start of a formula. */
static void csv_text(FILE *f, const char *t)
{
    const bool formula = *t && strchr("=+-@", *t), quote = formula || strpbrk(t, ",\"\r\n");
    if (quote) fputc('"', f);
    if (formula) fputc('\'', f);
    for (; *t; t++) { if (*t == '"') fputc('"', f); fputc(*t, f); }
    if (quote) fputc('"', f);
}
static void save_nets(void)
{
    char name[40], path[96], t[80];
    if (!s_w.nnet) { say("No network heard yet"); return; }
    if (!zb_dir()) { say("SAVE needs the SD card"); return; }
    const time_t now = time(NULL);
    struct tm tm_buf;
    const struct tm *tm = now > 1600000000 ? localtime_r(&now, &tm_buf) : NULL;
    if (tm) strftime(name, sizeof(name), "zigbee-%Y%m%d-%H%M%S.csv", tm);
    else snprintf(name, sizeof(name), "zigbee-up%lu.csv", (unsigned long)(esp_timer_get_time() / 1000000));
    snprintf(path, sizeof(path), ZB_DIR "/%s", name);
    FILE *f = fopen(path, "w");
    if (!f) { snprintf(t, sizeof(t), "The card would not take %s", name); say(t); return; }
    fputs("pan,channel,kind,secured,frames,best_dbm,last_heard_s,lat,lon,device,role,device_frames,device_best_dbm,long_address,maker,sends_per_min,heard_pct,ext_pan,joining,name\n", f);
    const uint32_t ms = now_ms();
    for (int i = 0; i < s_w.nnet; i++) {
        const ls_zb_net_t *n = &s_w.net[i];
        int at = -1;
        for (int k = 0; k < LS_ZB_NETS; k++) if (place_of(k, n)) at = k;
        for (int k = 0; k < (n->ndev ? n->ndev : 1); k++) {
            char a[20] = "";
            const ls_zb_dev_t *d = n->ndev ? &n->dev[k] : NULL;
            if (d) ls_zb_addr(d->addr, d->addr > 0xffff ? 8 : 2, a, sizeof(a));
            fprintf(f, "%04X,%u,%s,%d,%lu,", n->pan, n->ch, n->zigbee ? "zigbee" : n->stack == LS_154_THREAD ? "thread" : n->stack == LS_154_6LOWPAN ? "6lowpan" : "802.15.4",
                    n->sealed ? 1 : 0, (unsigned long)n->frames);
            if (n->best_dbm != -128) fprintf(f, "%d", n->best_dbm);
            fprintf(f, ",%lu,", (unsigned long)((ms - n->last_ms) / 1000));
            if (at >= 0) fprintf(f, "%.6f,%.6f,", s_place[at].lat, s_place[at].lon);
            else fputs(",,", f);
            fprintf(f, "%s,%s,%lu,", a, d ? ls_zb_role_name(d->role) : "", d ? (unsigned long)d->frames : 0ul);
            if (d && d->nsig) fprintf(f, "%d", d->best_dbm);
            fputc(',', f);
            if (d && long_of(d)) { ls_zb_addr(long_of(d), 8, a, sizeof(a)); fputs(a, f); }
            fputc(',', f);
            char who[32];
            if (d && maker(long_of(d), who, sizeof(who))) csv_text(f, who);
            fputc(',', f);
            if (d && ls_zb_per_min(d) >= 0) fprintf(f, "%d", ls_zb_per_min(d));
            fputc(',', f);
            if (d && ls_zb_heard(d) >= 0) fprintf(f, "%d", ls_zb_heard(d));
            fputc(',', f);
            if (n->ext_pan) { ls_zb_addr(n->ext_pan, 8, a, sizeof(a)); fputs(a, f); }
            fprintf(f, ",%s,", !n->beacon ? "" : n->joinable ? "open" : "closed");
            csv_text(f, n->name);
            fputc('\n', f);
        }
    }
    const bool ok = !ferror(f);
    if (fclose(f) || !ok) { say("SD write failed"); return; }
    snprintf(t, sizeof(t), "Saved %d network%s to %s", s_w.nnet, s_w.nnet == 1 ? "" : "s", name);
    say(t);
}

/* ------------------------------------------------------------ the page */

static void body(tui_surface *sf, tui_rect r)
{
    const bool wide = r.w >= 90, tight = !wide && r.h < 30;
    s_cols = s_nets = s_rows = tui_rect_make(0, 0, 0, 0);
    s_nrow = 0;
    if (s_page == PG_AIR) {
        if (tight) {
            air(sf, tui_rect_make(r.x, r.y, r.w, r.h - 5));
            channel(sf, tui_rect_make(r.x, r.y + r.h - 5, r.w, 5));
        } else if (wide) {
            const int l = r.w * 3 / 5, h = r.h >= 20 && read_so_far() ? r.h / 2 : r.h;
            air(sf, tui_rect_make(r.x, r.y, l, r.h));
            channel(sf, tui_rect_make(r.x + l, r.y, r.w - l, h));
            if (h < r.h) clearest(sf, tui_rect_make(r.x + l, r.y + h, r.w - l, r.h - h));
        } else {
            const int low = 18, mid = r.h >= 56 ? 14 : 12, rest = r.h - mid;
            const int c = !read_so_far() ? 0 : rest / 3 > low ? low : rest / 3;
            air(sf, tui_rect_make(r.x, r.y, r.w, rest - c));
            channel(sf, tui_rect_make(r.x, r.y + rest - c, r.w, mid));
            if (c) clearest(sf, tui_rect_make(r.x, r.y + r.h - c, r.w, c));
        }
    } else if (s_page == PG_NETS) {
        const ls_zb_net_t *n = shown_net();
        int nh = 2 + 2 * (s_w.nnet < 1 ? 1 : s_w.nnet);
        if (wide || tight) {
            const int l = wide ? r.w * 2 / 5 : 20;
            if (nh > r.h / 2) nh = r.h / 2;
            nets(sf, tui_rect_make(r.x, r.y, l, nh));
            devices(sf, tui_rect_make(r.x, r.y + nh, l, r.h - nh), n);
            net_map(sf, tui_rect_make(r.x + l, r.y, r.w - l, r.h), n);
        } else {
            if (nh > r.h / 4) nh = (r.h / 4 | 1) - 1;
            int dh = n ? n->ndev + 3 : 5;
            if (dh > r.h / 3) dh = r.h / 3;
            nets(sf, tui_rect_make(r.x, r.y, r.w, nh));
            net_map(sf, tui_rect_make(r.x, r.y + nh, r.w, r.h - nh - dh), n);
            devices(sf, tui_rect_make(r.x, r.y + r.h - dh, r.w, dh), n);
        }
    } else if (tight) {
        if (s_held && !s_mark) frame_one(sf, r);
        else { if (s_w.nframe) ls_open_key(sf, &r, "OPEN", TUI_CYAN); frame_list(sf, r); }
    } else if (wide) {
        const int l = r.w * 2 / 5;
        frame_list(sf, tui_rect_make(r.x, r.y, l, r.h));
        frame_one(sf, tui_rect_make(r.x + l, r.y, r.w - l, r.h));
    } else {
        const int h = 26 > r.h / 2 ? r.h / 2 : 26;
        frame_list(sf, tui_rect_make(r.x, r.y, r.w, r.h - h));
        frame_one(sf, tui_rect_make(r.x, r.y + r.h - h, r.w, h));
    }
}

/* One line of what is going on: an answer to a key, a network that lets
   strangers in, the newest frame, or how long the air has been quiet. */
static const char *news(uint8_t *at)
{
    static char t[96];
    char g[16], l[64];
    if (s_say[0] && now_ms() - s_say_ms < 6000) { *at = YELLOW; return s_say; }
    if (!have_lr()) { *at = RED; return "ZIGBEE needs the LR2021 radio"; }
    for (int i = 0; i < s_w.nnet; i++)
        if (s_w.net[i].joinable && s_page != PG_NETS) { *at = RED; snprintf(t, sizeof(t), "%04X on channel %d lets new devices join", s_w.net[i].pan, s_w.net[i].ch); return t; }
    const ls_zb_frame_t *f = ls_zb_back(&s_w, 0);
    if (f && now_ms() - f->ms < 5000) {
        ls_zb_line(f, l, sizeof(l));
        *at = kind_ink(f);
        if (f->dbm == LS_ZB_NO_DBM) snprintf(t, sizeof(t), "ch %d  %s", f->ch, l);
        else snprintf(t, sizeof(t), "ch %d  %s  %d dBm", f->ch, l, f->dbm);
        return t;
    }
    *at = LS_ATTR_DIM;
    if (!s_mode) snprintf(t, sizeof(t), "Stopped, %lu frames kept", (unsigned long)s_w.total);
    else if (f) snprintf(t, sizeof(t), "Quiet for %s", fk_span((now_ms() - f->ms) / 1000, g, sizeof(g)));
    else if (s_mode == MODE_SCAN) snprintf(t, sizeof(t), "Scan %d, %.1f s for all 16 channels", s_nround, s_dwell * NCH / 1000.0);
    else snprintf(t, sizeof(t), "Channel %d has said nothing yet", s_ch);
    return t;
}

static const ls_opt_ctx_t CTX_ZB;
#define KEYS 6
static char s_keys[KEYS + 1];

static bool s_broad;                    /* room for a sixth key */
static int page_keys(ls_btn_t *b)
{
    static char ch[8], count[12], pan[12];
    const ls_zb_net_t *n = shown_net();
    snprintf(ch, sizeof(ch), "ch %d", s_ch);
    snprintf(count, sizeof(count), "%d net%s", s_w.nnet, s_w.nnet == 1 ? "" : "s");
    snprintf(pan, sizeof(pan), n ? "%04X" : "none yet", n ? n->pan : 0);
    int k = 0;
    b[k++] = (ls_btn_t){ s_mode == MODE_SCAN ? "STOP" : "SCAN", s_mode == MODE_SCAN ? "scanning" : "11 to 26", 's', s_mode == MODE_SCAN, !have_lr(), false };
    b[k++] = (ls_btn_t){ s_mode == MODE_LISTEN ? "STOP" : "LISTEN", ch, 'l', s_mode == MODE_LISTEN, !have_lr(), false };
    if (s_page == PG_AIR) {
        b[k++] = (ls_btn_t){ "< CH", NULL, ',', false, false, false };
        b[k++] = (ls_btn_t){ "CH >", NULL, '.', false, false, false };
    } else if (s_page == PG_NETS) {
        b[k++] = (ls_btn_t){ "NEXT", pan, '.', false, s_w.nnet < 2, false };
        b[k++] = (ls_btn_t){ s_broad ? "ITS FRAMES" : "FRAMES", pan, 'f', false, !n, false };
    } else {
        b[k++] = (ls_btn_t){ s_held ? "LET GO" : "HOLD", s_held ? "to live" : "newest", 'h', s_held, !s_held && !s_w.nframe, false };
        b[k++] = (ls_btn_t){ s_only ? "ALL" : "ONLY", s_only ? "nets" : pan, 'f', s_only, !n && !s_only, false };
    }
    if (s_alone && s_broad) b[k++] = (ls_btn_t){ "SAVE", count, 'w', false, !s_w.nnet, false };
    if (!s_alone) b[k++] = (ls_btn_t){ "CLEAR", count, 'c', false, !s_w.total, false };
    b[k++] = s_alone ? ls_opt_button(&CTX_ZB) : (ls_btn_t){ "LABS", "all", 'm', false, false, false };
    for (int i = 0; i < k; i++) s_keys[i] = b[i].key;
    s_keys[k] = 0;
    return k;
}

void labs_zb_draw(tui_surface *sf, tui_rect area)
{
    pump();
    s_broad = area.w >= 90;
    ls_btn_t b[KEYS];
    uint8_t hues[KEYS], at;
    const int nb = page_keys(b);
    const bool low = area.w >= 90 || area.h < 34;
    const int th = low ? 3 : 5, kh = ls_btn_page_height(low ? 4 : 6);
    const char *t = news(&at);
    if (ls_tui_compact()) {             /* a desk window: the keys are the toolbar, the news the status bar */
        const int bh = ls_btn_raised_height(area, nb);
        ls_btn_bar_raised(sf, tui_rect_make(area.x, area.y, area.w, bh), b, nb, -1);
        area.y += bh; area.h -= bh;
        fk_tabs(sf, tui_rect_make(area.x, area.y, area.w, 3), TAB, PG_N, s_page, s_tab);
        head(sf, tui_rect_make(area.x, area.y + 3, area.w, 1));
        body(sf, tui_rect_make(area.x, area.y + 4, area.w, area.h - 4));
        ls_tui_status_set(t, NULL);
        return;
    }
    fk_tabs(sf, tui_rect_make(area.x, area.y, area.w, th), TAB, PG_N, s_page, s_tab);
    head(sf, tui_rect_make(area.x, area.y + th, area.w, 1));
    body(sf, tui_rect_make(area.x, area.y + th + 1, area.w, area.h - th - kh - 2));
    ls_safe_line(sf, area, area.y + area.h - kh - 1, t, at);
    for (int i = 0; i < nb; i++) hues[i] = i == nb - 1 ? TUI_CYAN : b[i].on && i < 2 ? TUI_RED : i < 2 ? TUI_GREEN : TAB[s_page].hue;
    if (kh) ls_btn_bar_grid_slot(sf, tui_rect_make(area.x, area.y + area.h - kh, area.w, kh), b, nb, -1, 0, 1, hues);
    else ls_btn_bar_raised_slot(sf, tui_rect_make(area.x, area.y, area.w, 0), b, nb, -1, LS_BTN_SLOT_SCREEN);
}

/* ------------------------------------------------------------ input */

static void pick_channel(int ch)
{
    s_ch = ch < CH_LO ? CH_HI : ch > CH_HI ? CH_LO : ch;
    if (s_mode == MODE_LISTEN) {
        if (lr20xx_zb_hop((unsigned)s_ch)) { stop_rx(); say("The radio stopped answering"); }
        s_hop_ms = s_seen_ms = now_ms();
        s_nlis = s_lis_at = 0;
        s_lis_hi = NO_LEVEL;
    }
    cfg_save();
}
static void net_step(int by)
{
    if (!s_w.nnet) return;
    const ls_zb_net_t *n = shown_net();
    sort_nets();
    int i = 0;
    for (int k = 0; k < s_w.nnet; k++) if (&s_w.net[s_order[k]] == n) i = k;
    i = ((i + by) % s_w.nnet + s_w.nnet) % s_w.nnet;
    pick(&s_w.net[s_order[i]]);
    if (i < s_net_top) s_net_top = i;
    if (s_net_fit > 0 && i >= s_net_top + s_net_fit) s_net_top = i - s_net_fit + 1;
}
static void hold(int back)
{
    const ls_zb_net_t *net = s_only ? shown_net() : NULL;
    const ls_zb_frame_t *f = back >= 0 ? ls_zb_back(&s_w, back) : NULL;
    for (int k = 0; back < 0 && k < s_w.nframe; k++) { f = ls_zb_back(&s_w, k); if (!net || in_net(f, net)) break; f = NULL; }
    if (!f) return;
    s_held = true;
    s_mark = false;
    s_frame = *f;
}
/* The frame before or after the one held. */
static void hold_step(int by)
{
    const ls_zb_net_t *net = s_only ? shown_net() : NULL;
    int at = -1;
    for (int k = 0; k < s_w.nframe && at < 0; k++) { const ls_zb_frame_t *f = ls_zb_back(&s_w, k); if (f->ms == s_frame.ms && f->len == s_frame.len && !memcmp(f->psdu, s_frame.psdu, f->len)) at = k; }
    for (int k = at + by; k >= 0 && k < s_w.nframe; k += by) if (!net || in_net(ls_zb_back(&s_w, k), net)) { hold(k); return; }
}
static void clear_all(void)
{
    ls_zb_reset(&s_w);
    memset(s_en, 0, sizeof(s_en));
    memset(s_place, 0, sizeof(s_place));
    s_nround = s_round = s_nlis = s_lis_at = s_net_top = 0;
    s_pan = 0xffff;
    s_only = s_held = false;
}
static void start_mode(int mode)
{
    start(mode);
    if (s_mode == mode) { s_last_mode = mode; cfg_save(); }
}
static void page(int p) { s_page = (p + PG_N) % PG_N; cfg_save(); }

bool labs_zb_key(ls_tk_t k, char ch)
{
    if (ch >= 'A' && ch <= 'Z') ch += 'a' - 'A';
    if ((k == LS_TK_ESC || k == LS_TK_BACKSPACE) && s_page == PG_FRAMES && (s_held || s_only)) { if (s_held) s_held = false; else s_only = false; return true; }
    if (k == LS_TK_UP || k == LS_TK_DOWN) {
        const int by = k == LS_TK_UP ? -1 : 1;
        if (s_page == PG_NETS) net_step(by);
        else if (s_page == PG_FRAMES) { if (s_held) hold_step(by); else hold(-1); }
        else pick_channel(s_ch - by);
        return true;
    }
    if (k == LS_TK_ENTER) { if (s_page == PG_NETS && shown_net()) { pick(shown_net()); s_only = true; s_held = false; page(PG_FRAMES); } else if (s_page == PG_FRAMES) { if (s_held) s_held = false; else hold(-1); } return true; }
    if (k == LS_TK_LEFT || k == LS_TK_RIGHT) { page(s_page + (k == LS_TK_LEFT ? -1 : 1)); return true; }
    if (k != LS_TK_CHAR) return false;
    switch (ch) {
    case '1': case '2': case '3': page(ch - '1'); return true;
    case 's': if (s_mode == MODE_SCAN) { stop_rx(); s_say[0] = 0; } else start_mode(MODE_SCAN); return true;
    case 'l': if (s_mode == MODE_LISTEN) { stop_rx(); s_say[0] = 0; } else start_mode(MODE_LISTEN); return true;
    case ',': case '<': if (s_page == PG_NETS) net_step(-1); else pick_channel(s_ch - 1); return true;
    case '.': case '>': if (s_page == PG_NETS) net_step(1); else pick_channel(s_ch + 1); return true;
    case 'h': if (s_page != PG_FRAMES) return false; if (s_held) s_held = false; else hold(-1); return true;
    case 'f':
        if (s_page == PG_AIR) return false;
        if (s_page == PG_FRAMES && s_only) s_only = false;
        else if (shown_net()) { pick(shown_net()); s_only = true; s_held = false; page(PG_FRAMES); }
        return true;
    case 'c': clear_all(); return true;
    case 'w': save_nets(); return true;
    default: return false;
    }
}

/* A key's letter when a key was hit ('m' is LABS' own), 0 otherwise. */
char labs_zb_touch(int col, int row)
{
    const int b = ls_btn_hit(col, row);
    if (b >= 0 && b < (int)strlen(s_keys)) return s_keys[b];
    const int t = fk_tab_at(s_tab, PG_N, col, row);
    if (t >= 0) { page(t); return 0; }
    if (ls_open_key_hit(col, row)) { if (s_held) s_mark = false; else hold(-1); return 0; }
    if (ls_slide_pick_tap_is_lift(&s_net_drag) || ls_slide_pick_tap_is_lift(&s_row_drag)) return 0;
    if (tui_rect_contains(s_nets, col, row)) {
        const int i = s_net_top + (row - s_nets.y) / 2;
        sort_nets();
        if (i < s_w.nnet) pick(&s_w.net[s_order[i]]);
    } else if (tui_rect_contains(s_rows, col, row)) {
        const int i = (row - s_rows.y) / 2;
        if (i >= s_nrow) return 0;
        const ls_zb_frame_t *f = ls_zb_back(&s_w, s_row_back[i]);
        if (s_held && !s_mark && f && f->ms == s_frame.ms && !memcmp(f->psdu, s_frame.psdu, f->len)) s_held = false;
        else hold(s_row_back[i]);
    } else if (tui_rect_contains(s_cols, col, row) && s_col_pitch > 0 && col >= s_col_x0) {
        const int i = (col - s_col_x0) / s_col_pitch;
        if (i < NCH) pick_channel(CH_LO + i);
    }
    return 0;
}

void labs_zb_enter(void)
{
    s_say[0] = 0;
#ifndef ESP_PLATFORM
    if (labs_sim_radio() && s_mode == MODE_OFF && !s_alone) start(MODE_SCAN);
#endif
}

/* The receiver holds the LR2021: it ends with the mode, so the mesh and
   other apps get it back. */
void labs_zb_leave(void) { stop_rx(); }

/* One line for the LABS page: what ZIGBEE has found, or what it would do. */
void labs_zb_summary(char *out, size_t n)
{
    if (!have_lr()) { snprintf(out, n, "Needs the LR2021 radio"); return; }
    if (!s_w.total) { snprintf(out, n, "Channels 11-26, nothing heard yet"); return; }
    snprintf(out, n, "%d network%s, %lu frame%s", s_w.nnet, s_w.nnet == 1 ? "" : "s",
             (unsigned long)s_w.total, s_w.total == 1 ? "" : "s");
}

/* The sixteen channels as bars of what was measured on each. */
bool labs_zb_mini(tui_surface *sf, tui_rect r)
{
    if (r.w < NCH || r.h < 2) return false;
    const int w = r.w / NCH, h = r.h - 1;
    for (int c = 0; c < NCH; c++) {
        const float e = energy(c);
        if (s_en[c].n) {
            const float f = (e + 100) / 60;
            const int k = 1 + (int)((f < 0 ? 0 : f > 1 ? 1 : f) * (h - 1) + 0.5f);
            for (int y = 0; y < k; y++) for (int x = 0; x < w - (w > 1); x++)
                tui_put_char(sf, r, r.x + c * w + x, r.y + h - 1 - y, '|', TUI_ATTR((y > h / 2 ? TUI_YELLOW : TUI_CYAN) | TUI_BRIGHT, TUI_BLACK));
        } else for (int x = 0; x < w - (w > 1); x++) tui_put_char(sf, r, r.x + c * w + x, r.y + h - 1, '_', TUI_ATTR(TUI_BLUE, TUI_BLACK));
        if (!(c % 5)) { char t[4]; snprintf(t, sizeof(t), "%d", 11 + c); tui_put_str(sf, r, r.x + c * w, r.y + h, t, LS_ATTR_DIM); }
    }
    return true;
}

static const char *const ZB_MODES[3] = { "OFF", "SCAN", "LISTEN" };
static int o_mode(const ls_opt_t *o) { (void)o; return s_mode; }
static void o_mode_set(const ls_opt_t *o, int v) { (void)o; v = (v % 3 + 3) % 3; if (v == MODE_OFF) stop_rx(); else start_mode(v); }
static const char *o_lr_why(const ls_opt_t *o) { (void)o; return have_lr() ? NULL : "needs the LR2021 radio"; }
static double o_ch(const ls_opt_t *o) { (void)o; return s_ch; }
static void o_ch_set(const ls_opt_t *o, double v) { (void)o; pick_channel((int)v); }
static void o_ch_show(const ls_opt_t *o, char *out, size_t n)
{
    (void)o;
    snprintf(out, n, "%d %u MHz", s_ch, MHZ(s_ch));
}
static double o_dwell(const ls_opt_t *o) { (void)o; return s_dwell; }
static void o_dwell_set(const ls_opt_t *o, double v) { (void)o; s_dwell = (int)v; cfg_save(); }
static int o_auto(const ls_opt_t *o) { (void)o; return s_auto; }
static void o_auto_set(const ls_opt_t *o, int v) { (void)o; s_auto = v != 0; cfg_save(); }
static void o_save(const ls_opt_t *o) { (void)o; save_nets(); }
static void o_count(const ls_opt_t *o, char *out, size_t n) { (void)o; snprintf(out, n, "%d networks", s_w.nnet); }
static void o_clear(const ls_opt_t *o) { (void)o; clear_all(); }

static const ls_opt_t OPT_ZB[] = {
    { .label = "RECEIVER", .kind = LS_OPT_CYCLE, .page_key = 's', .names = ZB_MODES, .n = 3, .get = o_mode, .set = o_mode_set, .step = 1, .why_not = o_lr_why },
    { .label = "CHANNEL", .kind = LS_OPT_LEVEL, .page_key = ',', .num = o_ch, .set_num = o_ch_set, .lo = CH_LO, .hi = CH_HI, .step = 1,
      .unit = "802.15.4 channel, 11 to 26", .show = o_ch_show },
    { .label = "CH TIME", .kind = LS_OPT_LEVEL, .num = o_dwell, .set_num = o_dwell_set, .lo = 200, .hi = 3000, .step = 100,
      .unit = "ms on each channel" },
    { .label = "START ON OPEN", .kind = LS_OPT_TOGGLE, .get = o_auto, .set = o_auto_set },
    { .label = "SAVE NETWORKS", .kind = LS_OPT_ACTION, .page_key = 'w', .act = o_save, .show = o_count },
    { .label = "CLEAR", .kind = LS_OPT_ACTION, .mark = LS_OPT_ERASES, .page_key = 'c', .act = o_clear, .show = o_count },
};
static const ls_opt_ctx_t CTX_ZB = { .name = "ZIGBEE", .job = -1, .radio = LS_RSEL_LORA, LS_OPT_ROWS(OPT_ZB) };

static void zb_draw(tui_surface *sf, tui_rect a)
{
    if (a.h < 16 || a.w < 36) { ls_panel_notice(sf, a, NULL, "Enlarge the pane", NULL); return; }
    labs_zb_draw(sf, a);
}
static void zb_enter(void)
{
    s_alone = true;
    cfg_load();
    labs_zb_enter();
    /* A mark on a waterfall opens this on its channel (ls_tune_to.c). */
    char ask[24];
    int ch;
    if (ls_app_asked(ask, sizeof(ask)) && sscanf(ask, "ch %d", &ch) == 1 && ch >= CH_LO && ch <= CH_HI && have_lr()) {
        s_ch = ch;
        start(MODE_LISTEN);
        return;
    }
    if (s_auto && have_lr() && s_mode == MODE_OFF) start(s_last_mode == MODE_LISTEN ? MODE_LISTEN : MODE_SCAN);
}
static void zb_leave(void) { labs_zb_leave(); s_alone = false; }
static bool zb_key(ls_tk_t k, char ch)
{
    if (k == LS_TK_CHAR && ls_opt_key(&CTX_ZB, ch)) return true;
    return labs_zb_key(k, ch);
}
static bool zb_touch(int col, int row)
{
    const char c = labs_zb_touch(col, row);
    if (c == 'o') ls_opt_open(&CTX_ZB);
    else if (c) labs_zb_key(LS_TK_CHAR, c);
    return true;
}

/* Sideways on the square glass: the next page. */
static bool swipe(int dx, int dy, int col, int row) { (void)dy; (void)col; (void)row; return dx && zb_key(dx < 0 ? LS_TK_RIGHT : LS_TK_LEFT, 0); }

const ls_tui_screen_t ls_scr_zigbee = {
    .name = "ZIGBEE",
    .enter = zb_enter, .leave = zb_leave, .draw = zb_draw, .key = zb_key, .touch = zb_touch, .swipe = swipe,
};
