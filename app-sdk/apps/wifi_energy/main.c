/* WIFI ENERGY: what fills 2.4 GHz, and which channel is left alone.

   A Wi-Fi scan counts networks. This one measures: the LR2021 goes round 33
   narrow frequencies and stays 2 ms on each, so everything that sends is in it,
   Wi-Fi or not. BAND shows how often which strength was there, how busy every
   channel is and what kind of sender it was; HOURS which channel is calm at
   which time of day. The sums are in energy.c. */
#define LAP_TARGET_API_26 1
#include "lakeshark_app.h"
#include "lakeshark_ui.h"
#include "lap_plot.h"
#include "lap_rules.h"
#include "energy.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

#define A(c) LAP_ATTR(c, LAP_BLACK)
#define HI(c) A((c) | LAP_BRIGHT)
#define LO_MHZ 2399.0f
#define HI_MHZ 2484.0f
#define SETTINGS 0x31324e45u
enum { BAND, TIME, HOURS, PAGES };
enum { OPT_OVER = 1, OPT_LAST, OPT_NETS, OPT_FORGET };

typedef struct { uint8_t busy, n; } hour_t;                     /* percent, and how many minutes are in it */

static energy_t E;
static lap_plot_t P;
static hour_t hours[24][EN_CHANNELS];
static struct { uint32_t magic; uint8_t over, last, spare[2]; } set;
static struct {
    int h, error, sel, page, kh, note_job;
    bool sim, held, timed, small, wide, hours_new;
    uint32_t tried_ms, dropped, lost, sweeps, nets_ms, minute, saved_s;
    bool scanning;
    int last;                                                   /* index of the reading before */
    lap_packet_meta_t pending[EN_CHANNELS], latest[EN_CHANNELS];
    unsigned have;                                              /* channel centres of this round */
    int nets, own;
    int bx, by, bw, bh;                                         /* the band picture, for taps */
    float lo, hi;                                               /* and the frequencies it runs between */
    lap_btn_t keys[4];
    lap_chip_t left[3], right[1];
    char chip[2][24], said[48], note[2600], path[64];
    uint32_t said_ms;
} s;

static void say(const char *t) { snprintf(s.said, sizeof(s.said), "%s", t); s.said_ms = lap_millis(); }
static int word(int x, int y, int end, const char *t, uint8_t attr)
{
    char b[128];
    if (x >= end) return x;
    snprintf(b, sizeof(b), "%.*s", end - x, t);
    lap_put_str(x, y, b, attr);
    return x + (int)strlen(b);
}
static uint8_t load_ink(float busy) { return busy < 0 ? LAP_UI_FAINT : busy < 0.1f ? HI(LAP_GREEN) : busy < 0.35f ? HI(LAP_CYAN) : busy < 0.7f ? HI(LAP_YELLOW) : HI(LAP_RED); }

/* ---- the receiver -------------------------------------------------------- */

static void close_scan(void)
{
    if (s.h > 0) lap_scan_stop(s.h);
    s.h = 0; s.last = -1; s.have = 0; s.lost = 0;
}
static void open_scan(void)
{
    lap_radio_info_t radios[LAP_RADIOS_MAX];
    const int count = lap_radio_list(radios, LAP_RADIOS_MAX);
    int radio = -1;
    s.error = LAP_RX_ENODEV; s.held = false; s.tried_ms = lap_millis();
    for (int i = 0; i < count; i++) {
        if (!radios[i].present) continue;
        if (radios[i].kind == LAP_RADIO_KIND_LR2021) { radio = i; break; }
        if (radios[i].kind == LAP_RADIO_KIND_SIM) radio = i;
    }
    if (radio < 0) return;
    s.sim = radios[radio].kind == LAP_RADIO_KIND_SIM;
    static lap_scan_config_t c;
    memset(&c, 0, sizeof(c));
    c.size = sizeof(c); c.version = LAP_SCAN_VERSION_TIMED_PEAKS;
    c.radio = radio; c.count = EN_BINS; c.dwell_ms = 2; c.squelch_tenths_dbm = INT16_MIN;
    c.receiver = (lap_packet_config_t){ .size = sizeof(c.receiver), .version = 1, .frequency_hz = 2412000000ull, .modulation = LAP_MOD_LORA,
        .bandwidth_hz = 62500, .sf = 7, .coding_rate = 5, .preamble = 8, .sync_word = 0x12 };
    for (int i = 0; i < EN_BINS; i++) c.frequencies[i] = (uint64_t)(uint32_t)(EN_MHZ[i] * 10) * 100000u;
    s.h = lap_scan_start(&c);
    if (s.h == LAP_RX_EINVAL) { c.version = LAP_SCAN_VERSION_PEAKS; s.h = lap_scan_start(&c); }
    s.error = s.h > 0 ? 0 : s.h;
    s.timed = c.version == LAP_SCAN_VERSION_TIMED_PEAKS;
    s.last = -1; s.have = 0; s.lost = 0;
}
/* The channel centres of one round, for the record a computer asks for. */
static void round_of(const lap_packet_meta_t *m, int bin)
{
    if (bin <= s.last) {
        if (s.have == (1u << EN_CHANNELS) - 1) { memcpy(s.latest, s.pending, sizeof(s.latest)); s.sweeps++; }
        s.have = 0;
    }
    s.last = bin;
    for (int c = 0; c < EN_CHANNELS; c++) if (EN_MHZ[bin] == 2412 + 5 * (float)c) { s.pending[c] = *m; s.have |= 1u << c; }
}
static void networks(void)
{
    static lap_wifi_ap_t ap[16];
    const uint32_t now = lap_millis();
    if (!s.nets_ms || now - s.nets_ms > 300000) { s.scanning = lap_wifi_scan(); s.nets_ms = now ? now : 1; return; }
    if (s.scanning && now - s.nets_ms < 4500) return;
    static uint32_t read_ms;
    if (!s.scanning && now - read_ms < 5000) return;
    s.scanning = false; read_ms = now;
    uint8_t ch[16];
    int8_t dbm[16];
    const int n = lap_wifi_aps(ap, 16);
    s.nets = 0;
    for (int i = 0; i < n && i < 16; i++) if (ap[i].channel >= 1 && ap[i].channel <= EN_CHANNELS) { dbm[s.nets] = ap[i].rssi; ch[s.nets++] = ap[i].channel; }
    en_networks(&E, ch, dbm, s.nets);
    lap_wifi_status_t w;
    memset(&w, 0, sizeof(w));
    s.own = lap_wifi_status(&w) >= 0 && w.connected && w.channel <= EN_CHANNELS ? w.channel : 0;
}
static void hear(void)
{
    const uint32_t now = lap_millis(), secs = now / 1000;
    if (s.h <= 0 && !s.held && now - s.tried_ms > 3000) open_scan();
    networks();
    if (s.h > 0) {
        lap_scan_status_t st;
        memset(&st, 0, sizeof(st));
        const int rc = lap_scan_status(s.h, &st);
        if (rc < 0 || st.state == LAP_IO_FAILED || st.state == LAP_IO_DONE) {
            s.error = rc < 0 ? rc : st.error ? st.error : LAP_RX_ENODEV;
            close_scan();
            s.tried_ms = now;
        } else {
            if (st.dropped != s.lost) { s.dropped += st.dropped - s.lost; s.lost = st.dropped; s.have = 0; }
            lap_packet_meta_t m;
            for (int k = 0; k < 32 && lap_scan_next(s.h, &m) == 1; k++) {
                if (m.sequence >= EN_BINS || !m.length || m.rssi_tenths_dbm == INT16_MIN || (m.flags & (LAP_DATA_REPLAY | LAP_DATA_GAP))) { s.have = 0; continue; }
                round_of(&m, (int)m.sequence);
                /* The board's own search for networks calls on every channel: not counted. */
                if (!s.scanning) en_look(&E, (int)m.sequence, m.rssi_tenths_dbm, (uint32_t)m.timestamp_us, secs);
            }
        }
    }
    en_tick(&E, secs);
    if (E.event) {
        const int k = E.event - 1;
        E.event = 0;
        if (k == EN_OVEN) lap_rule_says("oven", "A microwave oven is on");
        if (k == EN_CONSTANT) lap_rule_says("constant", "Something sends without a break on 2.4 GHz");
        if (k == EN_UNKNOWN) lap_rule_says("unknown", "Something new sends on 2.4 GHz");
    }
    if (s.h > 0 && now / 60000 != s.minute && E.now_s - E.started_s >= 30) {          /* a minute into its hour */
        lap_time_t t;
        memset(&t, 0, sizeof(t));
        lap_time(&t);
        s.minute = now / 60000;
        if (t.synced && t.hour >= 0 && t.hour < 24) for (int c = 0; c < EN_CHANNELS; c++) {
            const float b = en_busy(&E, c + 1);
            hour_t *q = &hours[t.hour][c];
            if (b < 0) continue;
            if (q->n < 200) q->n++;
            q->busy = (uint8_t)((float)q->busy + (b * 100 - (float)q->busy) / (float)q->n + 0.5f);
            s.hours_new = true;
        }
        if (s.hours_new && secs - s.saved_s > 600) { lap_save_write("hours", hours, sizeof(hours), 1); s.saved_s = secs; s.hours_new = false; }
    }
}
static const char *problem(void)
{
    switch (s.error) {
    case LAP_RX_ENODEV: return "LR2021 unavailable";
    case LAP_RX_EBUSY: return "LR2021 in use";
    case LAP_RX_EACCES: return "Radio access denied";
    default: return "Peak scan unavailable";
    }
}
/* What gets it going again: a stuck line always says where the way out is. */
static const char *way_out(void)
{
    switch (s.error) {
    case LAP_RX_ENODEV: return "Needs the LR2021 in the LoRa socket.";
    case LAP_RX_EBUSY: return "RADIOS on the top bar frees it.";
    case LAP_RX_EACCES: return "Reinstall WIFI ENERGY and allow RADIO RX.";
    default: return "RETRY tries again.";
    }
}

/* ---- the band ------------------------------------------------------------ */

static int bin_at(float mhz)
{
    int best = 0;
    for (int b = 1; b < EN_BINS; b++) if (b != 10 && fabsf(EN_MHZ[b] - mhz) < fabsf(EN_MHZ[best] - mhz)) best = b;
    return best;
}
/* How often which strength was read, over the last looks: bright is often. */
static void density(int x, int y, int w, int h)
{
    static uint16_t cell[EN_BINS][40];
    static int total[EN_BINS];
    if (h > 40) h = 40;
    const float top = -30, bottom = E.known ? E.band_quiet - 6 : -112, per = (top - bottom) / (float)h;
    memset(cell, 0, sizeof(cell)); memset(total, 0, sizeof(total));
    const int n = E.looks < EN_LOOKS ? (int)E.looks : EN_LOOKS;
    for (int i = 0; i < n; i++) {
        const en_look_t *v = &E.look[i];
        int r = (int)((top - (float)v->db10 / 10) / per);
        cell[v->bin][r < 0 ? 0 : r >= h ? h - 1 : r]++;
        total[v->bin]++;
    }
    for (int k = -40; k > bottom; k -= h > 12 ? 20 : 40) {
        const int r = (int)((top - (float)k) / per);
        char t[16];
        snprintf(t, sizeof(t), "%4d", k);
        lap_put_str(x - 5, y + r, t, LAP_UI_DIM);
        for (int c = 0; c < w; c += 2) lap_put_cell(x + c, y + r, '.', LAP_UI_FAINT);
    }
    const int line = (int)((top - (E.band_quiet + E.over)) / per);                   /* above it, it counts */
    if (E.known) for (int c = 0; c < w; c += 2) lap_put_cell(x + c, y + line, '-', LAP_UI_FAINT);
    for (int c = 0; c < w; c++) {
        const int b = bin_at(s.lo + ((float)c + 0.5f) * (s.hi - s.lo) / (float)w);
        if (!total[b]) continue;
        for (int r = 0; r < h; r++) {
            if (!cell[b][r]) continue;
            const float f = sqrtf((float)cell[b][r] / (float)total[b]);
            lap_put_cell(x + c, y + r, r >= line ? ':' : lap_plot_ink(0.15f + 0.85f * f), r >= line ? A(LAP_BLUE) : lap_plot_heat(0.2f + 0.8f * f));
        }
    }
}
/* Every channel has the same whole number of cells, never under three, so that
   all 13 keep their bar, number and percent. On a narrow page the band's two
   ends fall off for it. */
static int layout(int w)
{
    const int pitch = w * 5 / 85 > 3 ? w * 5 / 85 : 3;
    s.lo = 2442 - ((float)(w / 2) + 0.5f) / (float)pitch * 5;
    s.hi = s.lo + (float)w / (float)pitch * 5;
    return pitch;
}
static void band(int x, int y, int w, int h, int bars)
{
    static char title[40];
    snprintf(title, sizeof(title), " %s, LAST %d s ", E.known ? "2.4 GHz" : "LISTENING", E.looks ? (int)((E.look[(E.looks - 1) % EN_LOOKS].t_us - E.look[E.looks < EN_LOOKS ? 0 : E.looks % EN_LOOKS].t_us) / 1000000u) : 0);
    lap_ui_bezel(x, y, w, h, title);
    const int px = x + 5, pw = w - 6, dh = h - 4 - bars, pitch = layout(pw);     /* rules, channel numbers, percent */
    s.bx = px; s.by = y + 1; s.bw = pw; s.bh = h - 2;
    if (E.looks && dh > 1) density(px, y + 1, pw, dh);
    else if (s.h > 0) word(px, y + 1 + dh / 2, x + w - 1, "the first round is on its way", LAP_UI_DIM);
    int r = y + 1 + dh;
    const int best = en_freest(&E, set.last);
    lap_put_str(x + 1, r, "CH", LAP_UI_DIM);
    if (bars > 1) lap_put_str(x + 1, r + 1, "BUSY", LAP_UI_DIM);
    if (lap_plot_begin(&P, px, r + 1, pw, bars, s.lo, s.hi, 0, 1)) {
        for (int c = 1; c <= EN_CHANNELS; c++) {
            const float b = en_busy(&E, c);
            const int at = 2 * (pw / 2 + (c - 7) * pitch), cells = pitch - 1, high = (int)(b * (float)(bars * 4) + 0.5f);
            for (int k = 0; k < cells * 2; k++) for (int r = 0; r < (high > 0 ? high : 1); r++)
                lap_plot_px(&P, at - cells / 2 * 2 + k, bars * 4 - 1 - r, high > 0 ? load_ink(b) : LAP_UI_FAINT);
        }
        lap_plot_flush(&P);
    }
    for (int c = 1; c <= EN_CHANNELS; c++) {
        char t[16];
        const float b = en_busy(&E, c);
        const int at = px + pw / 2 + (c - 7) * pitch - 1;
        snprintf(t, sizeof(t), "%2d", c);
        lap_put_str(at, r, t, c == s.sel + 1 ? LAP_ATTR(LAP_BLACK, LAP_UI_VALUE) : c == best ? HI(LAP_GREEN) : c > set.last ? LAP_UI_FAINT : LAP_UI_DIM);
        if (b < 0) continue;
        const int p = (int)(b * 100 + 0.5f);
        snprintf(t, sizeof(t), "%2d", p > 99 ? 99 : p);
        lap_put_str(at, r + 1 + bars, t, load_ink(b));
    }
    lap_put_str(x + 1, r + 1 + bars, "%", LAP_UI_DIM);
}
/* No receiver to measure with: at least the names the board's own Wi-Fi heard. */
static void names(int x, int y, int w, int h)
{
    lap_ui_bezel(x, y, w, h, " NAMES, NOT MEASURED ");
    int most = 1;
    for (int c = 1; c <= EN_CHANNELS; c++) if (E.nets[c] > most) most = E.nets[c];
    const int px = x + 5, pw = w - 6, room = h - 5, pitch = layout(pw);
    if (!s.nets) word(x + 2, y + 1, x + w - 1, s.scanning ? "looking for networks" : "no network heard", LAP_UI_DIM);
    for (int c = 1; c <= EN_CHANNELS; c++) {
        const int at = px + pw / 2 + (c - 7) * pitch, tall = E.nets[c] ? 1 + E.nets[c] * (room - 1) / most : 0;
        char t[16];
        for (int r = 0; r < tall; r++) lap_put_str(at - 1, y + h - 3 - r, "##", HI(LAP_MAGENTA));
        snprintf(t, sizeof(t), "%2d", c);
        lap_put_str(at - 1, y + h - 2, t, LAP_UI_DIM);
        if (!tall) continue;
        snprintf(t, sizeof(t), "%2d", E.nets[c]);
        lap_put_str(at - 1, y + h - 3 - tall, t, LAP_UI_TEXT);
    }
    lap_put_str(x + 1, y + h - 2, "CH", LAP_UI_DIM);
}
static void detail(int x, int y, int w)
{
    char t[128];
    const int c = s.sel + 1, b = en_bin(c);
    int n = 0;
    int16_t top;
    en_share(&E, b, &n, &top);
    const float busy = en_busy(&E, c);
    int k = snprintf(t, sizeof(t), "CH %d  %d MHz", c, 2407 + 5 * c);
    if (busy >= 0 && top != EN_NONE) k += snprintf(t + k, sizeof(t) - (size_t)k, "  top %d dBm  quiet %.0f", top / 10, E.quiet[b]);
    snprintf(t + k, sizeof(t) - (size_t)k, w < 60 ? "  %d net%s" : "  %d network%s", E.nets[c], E.nets[c] == 1 ? "" : "s");
    word(x, y, x + w, t, HI(LAP_YELLOW));
}

/* ---- the answer ---------------------------------------------------------- */

static void answer(int x, int y, int w, bool one_row)
{
    char t[96];
    const int end = x + w, best = en_freest(&E, set.last);
    if (s.h <= 0 && !E.known) {
        word(x, y, end, s.held ? "PAUSED" : problem(), HI(LAP_YELLOW));
        word(x, y + 1, end, s.held ? "RESUME goes on" : way_out(), LAP_UI_DIM);
        return;
    }
    if (!best) {
        int n;
        en_share(&E, 0, &n, NULL);
        word(x, y, end, E.known ? "COUNTING" : "MEASURING THE QUIET", HI(LAP_CYAN));
        lap_ui_meter(x, y + 1, w < 40 ? w : 40, E.known ? (float)n / 20 : 0, LAP_CYAN | LAP_BRIGHT);
        return;
    }
    const float b = en_busy(&E, best), mine = s.own ? en_busy(&E, s.own) : -1;
    if (one_row) {
        snprintf(t, sizeof(t), "CHANNEL %d IS FREEST: %.0f%% BUSY", best, b * 100);
        word(x, y, end, t, HI(LAP_GREEN));
        if (s.own) snprintf(t, sizeof(t), s.own == best ? "yours too" : "you are on %d: %.0f%% busy", s.own, fmaxf(mine, 0) * 100);
        else snprintf(t, sizeof(t), "1: %.0f%%   6: %.0f%%   11: %.0f%%", en_busy(&E, 1) * 100, en_busy(&E, 6) * 100, en_busy(&E, 11) * 100);
        word(x, y + 1, end, t, LAP_UI_TEXT);
        return;
    }
    int at = x;
    snprintf(t, sizeof(t), "%d", best);
    for (const char *c = t; *c; c++) if (lap_big_char(at, y, *c, HI(LAP_GREEN))) at += 4;
    at = x + (best > 9 ? 9 : 5);
    word(at, y, end, b < 0.1f ? "IS FREE" : b < 0.35f ? "IS THE FREEST CHANNEL" : "IS THE LEAST BUSY, NONE IS FREE", HI(LAP_GREEN));
    for (int i = 0; i < 3; i++) {
        const int c = 1 + 5 * i;
        const float v = en_busy(&E, c);
        snprintf(t, sizeof(t), "%2d", c);
        lap_put_str(at, y + 1 + i, t, LAP_UI_TEXT);
        const int mw = end - at - 9 < 36 ? end - at - 9 : 36;
        lap_ui_meter(at + 3, y + 1 + i, mw, v, load_ink(v) & 15);
        snprintf(t, sizeof(t), "%3.0f%%", v * 100);
        lap_put_str(at + 4 + mw, y + 1 + i, t, load_ink(v));
    }
    if (!s.own) snprintf(t, sizeof(t), "of the looks in 20 s found something there");
    else if (s.own == best) snprintf(t, sizeof(t), "YOU ARE ON %d", s.own);
    else snprintf(t, sizeof(t), "YOU ARE ON %d: %.0f%% BUSY", s.own, fmaxf(mine, 0) * 100);
    word(at, y + 4, end, t, s.own && s.own != best && mine > b + 0.1f ? HI(LAP_YELLOW) : LAP_UI_DIM);
}

/* ---- who ----------------------------------------------------------------- */

static const char *who(const en_source_t *v, char *b, size_t cap)
{
    static const char *const NAME[EN_KINDS] = { "WI-FI", "BLUETOOTH LE", "HOPPING", "MICROWAVE", "CONSTANT", "UNKNOWN" };
    if (v->kind == EN_WIFI) snprintf(b, cap, "WI-FI %d", v->ch);
    else if (v->kind == EN_OVEN) snprintf(b, cap, "MICROWAVE %d", v->hz);
    else snprintf(b, cap, "%s", NAME[v->kind]);
    return b;
}
static uint8_t who_ink(const en_source_t *v)
{
    static const uint8_t INK[EN_KINDS] = { LAP_CYAN | LAP_BRIGHT, LAP_BLUE | LAP_BRIGHT, LAP_MAGENTA | LAP_BRIGHT, LAP_RED | LAP_BRIGHT, LAP_YELLOW | LAP_BRIGHT, LAP_WHITE | LAP_BRIGHT };
    return A(INK[v->kind]);
}
/* Rows of the past in one cell, so that what there is fills `cells` of them. */
static int spread(int cells) { const int n = E.row_n < EN_ROWS ? (int)E.row_n : EN_ROWS; return n <= cells ? 1 : (n + cells - 1) / cells; }
/* There now first, then by when it was last there. */
static int order(int idx[EN_LANES])
{
    int n = 0;
    for (int i = 0; i < EN_LANES; i++) {
        const en_source_t *v = &E.lane[i];
        if (!v->used) continue;
        int k = n++;
        for (; k > 0; k--) {
            const en_source_t *q = &E.lane[idx[k - 1]];
            if (q->now > v->now || (q->now == v->now && (v->now ? q->share >= v->share : q->last_s >= v->last_s))) break;
            idx[k] = idx[k - 1];
        }
        idx[k] = i;
    }
    return n;
}
static void sources(int x, int y, int w, int h)
{
    int idx[EN_LANES];
    const int n = order(idx), end = x + w - 1;
    char t[48];
    lap_ui_bezel(x, y, w, h, " WHAT IS THERE ");
    if (!n) {
        word(x + 2, y + 1, end, !E.known ? "listening" : E.now_s - E.started_s < 25 ? "nothing to name yet" : "nothing stands out of the noise", LAP_UI_DIM);
        return;
    }
    const bool where = w >= 54;
    const int tx = x + 16 + (where ? 10 : 0) + 9, tw = end - tx - 1;
    for (int i = 0; i < n && i < h - 2; i++) {
        const en_source_t *v = &E.lane[idx[i]];
        const int r = y + 1 + i;
        word(x + 2, r, x + 15, who(v, t, sizeof(t)), v->now ? who_ink(v) : LAP_UI_DIM);
        if (where) { snprintf(t, sizeof(t), v->lo_mhz == v->hi_mhz ? "%.0f" : "%.0f-%.0f", v->lo_mhz, v->hi_mhz); word(x + 16, r, x + 26, t, LAP_UI_DIM); }
        if (v->now && v->top != EN_NONE) snprintf(t, sizeof(t), "%2.0f%% %d", fminf(v->share * 100, 99), v->top / 10);
        else if (v->now) snprintf(t, sizeof(t), "%2.0f%%", fminf(v->share * 100, 99));
        else {
            const uint32_t ago = E.now_s - v->last_s;
            if (ago < 100) snprintf(t, sizeof(t), "%us ago", (unsigned)ago); else snprintf(t, sizeof(t), "%um ago", (unsigned)(ago / 60));
        }
        word(tx - 9, r, tx, t, v->now ? LAP_UI_TEXT : LAP_UI_DIM);
        if (tw < 6) continue;
        const int per = spread(tw);
        for (int c = 0; c < tw; c++) {
            int most = 0;
            bool was = false;
            for (int k = 0; k < per; k++) {
                const int ago = (tw - 1 - c) * per + k, l = en_lane(v, &E, ago);
                if (en_row(&E, ago)) was = true;
                if (l > most) most = l;
            }
            if (was) lap_put_cell(tx + c, r, !most ? '.' : most < 6 ? '-' : most < 26 ? '=' : '#', most ? A(who_ink(v) & 7) : LAP_UI_FAINT);
        }
    }
    if (tw >= 14 && w > 50) { snprintf(t, sizeof(t), " LAST %d MIN ", (spread(tw) * tw * EN_ROW_S + 30) / 60); lap_put_str(end - (int)strlen(t) - 1, y, t, LAP_UI_DIM); }
}

/* ---- time ---------------------------------------------------------------- */

static void fall(int x, int y, int w, int h)
{
    lap_ui_bezel(x, y, w, h, " BUSY, NEWEST ON TOP ");
    const int px = x + 7, pw = w - 8, rows = h - 2, per = rows < 1 ? 1 : spread(rows);
    if (rows < 1) return;
    for (int r = 0; r < rows; r++) {
        int busy[EN_BINS] = { 0 };
        bool seen = false;
        for (int k = 0; k < per; k++) {
            const en_cell_t *c = en_row(&E, r * per + k);
            if (!c) continue;
            for (int b = 0; b < EN_BINS; b++) if (c[b].seen) { seen = true; if (c[b].busy > busy[b]) busy[b] = c[b].busy; }
        }
        if (r % 4 == 0) {
            char t[24];
            snprintf(t, sizeof(t), "%2d:%02d", r * per * EN_ROW_S / 60, r * per * EN_ROW_S % 60);
            lap_put_str(x + 1, y + 1 + r, t, LAP_UI_DIM);
        }
        if (!seen) continue;
        for (int c = 0; c < pw; c++) {
            const int v = busy[bin_at(LO_MHZ + ((float)c + 0.5f) * (HI_MHZ - LO_MHZ) / (float)pw)];
            const float f = sqrtf((float)v / 100);
            lap_put_cell(px + c, y + 1 + r, v ? lap_plot_ink(f) : '.', v ? lap_plot_heat(0.15f + 0.85f * f) : LAP_UI_FAINT);
        }
    }
}
static void day(int x, int y, int w, int h)
{
    lap_time_t t;
    memset(&t, 0, sizeof(t));
    lap_time(&t);
    lap_ui_bezel(x, y, w, h, " BUSY BY HOUR ");
    const int px = x + 4, pw = w - 6, rh = (h - 5) / EN_CHANNELS > 0 ? (h - 5) / EN_CHANNELS : 1;
    char b[96];
    int kept = 0;
    for (int c = 0; c < EN_CHANNELS && 1 + (c + 1) * rh < h - 2; c++) {
        const int r = y + 1 + c * rh;
        snprintf(b, sizeof(b), "%2d", c + 1);
        lap_put_str(x + 1, r, b, c == s.sel ? HI(LAP_YELLOW) : LAP_UI_DIM);
        for (int i = 0; i < pw; i++) {
            const hour_t *q = &hours[i * 24 / pw][c];
            const float f = sqrtf((float)q->busy / 100);
            kept += q->n > 0;
            for (int j = 0; j < rh; j++)
                lap_put_cell(px + i, r + j, !q->n ? '.' : lap_plot_ink(0.12f + 0.88f * f), !q->n ? LAP_UI_FAINT : lap_plot_heat(0.15f + 0.85f * f));
        }
    }
    const int foot = y + 1 + (EN_CHANNELS * rh < h - 4 ? EN_CHANNELS * rh : h - 4);
    for (int k = 0; k < 24; k += 3) { snprintf(b, sizeof(b), "%02d", k); lap_put_str(px + (k * pw + 23) / 24, foot, b, t.synced && t.hour / 3 == k / 3 ? HI(LAP_YELLOW) : LAP_UI_DIM); }
    if (!t.synced) { word(x + 2, foot + 1, x + w - 1, "the clock is not set: GPS or Wi-Fi sets it", HI(LAP_YELLOW)); return; }
    int best = -1, least = 101;
    for (int c = 0; c < 11; c += 5) if (hours[t.hour][c].n && hours[t.hour][c].busy < least) { least = hours[t.hour][c].busy; best = c; }
    if (best >= 0) snprintf(b, sizeof(b), "%02d:00  USUALLY FREEST: %d, %d%% BUSY", t.hour, best + 1, least);
    else snprintf(b, sizeof(b), kept ? "nothing from this hour yet" : "the first minute is written here soon");
    word(x + 2, foot + 1, x + w - 1, b, best >= 0 ? HI(LAP_GREEN) : LAP_UI_DIM);
}

/* ---- what is kept, options ----------------------------------------------- */

static void note(void)
{
    lap_time_t t;
    memset(&t, 0, sizeof(t));
    lap_time(&t);
    const int best = en_freest(&E, set.last);
    int n = snprintf(s.note, sizeof(s.note), "# WIFI ENERGY %04d-%02d-%02d %02d:%02d\n%04d-%02d-%02dT%02d:%02d:%02d\n\n", t.year, t.month, t.day, t.hour, t.minute, t.year, t.month, t.day, t.hour, t.minute, t.second);
    if (best) n += snprintf(s.note + n, sizeof(s.note) - (size_t)n, "Freest channel: %d, something there in %.0f of 100 looks\n", best, en_busy(&E, best) * 100);
    n += snprintf(s.note + n, sizeof(s.note) - (size_t)n, "\n| channel | busy %% | networks |\n|---|---|---|\n");
    for (int c = 1; c <= EN_CHANNELS; c++) if (en_busy(&E, c) >= 0) n += snprintf(s.note + n, sizeof(s.note) - (size_t)n, "| %d | %.0f | %d |\n", c, en_busy(&E, c) * 100, E.nets[c]);
    n += snprintf(s.note + n, sizeof(s.note) - (size_t)n, "\n");
    int idx[EN_LANES];
    const int k = order(idx);
    for (int i = 0; i < k; i++) {
        const en_source_t *v = &E.lane[idx[i]];
        char a[24];
        n += snprintf(s.note + n, sizeof(s.note) - (size_t)n, "%s: %.0f to %.0f MHz, %.0f %% of looks%s\n", who(v, a, sizeof(a)), v->lo_mhz, v->hi_mhz, v->share * 100, v->now ? "" : ", gone now");
    }
    snprintf(s.path, sizeof(s.path), "/sdcard/notes/wifi-energy-%04d%02d%02d-%02d%02d%02d.md", t.year, t.month, t.day, t.hour, t.minute, t.second);
    lap_sd_mkdir("/sdcard/notes");
    s.note_job = lap_sd_write(s.path, 0, s.note, (uint32_t)n);
    say(s.note_job >= 0 ? "saving to NOTES" : "NOTES is busy, try again");
}
static double opt_get(int id) { return id == OPT_OVER ? set.over : id == OPT_LAST ? set.last == 13 : 0; }
static void opt_set(int id, double v)
{
    if (id == OPT_OVER) { set.over = (uint8_t)v; E.over = (float)set.over; }
    if (id == OPT_LAST) set.last = v > 0.5 ? 13 : 11;
    if (id == OPT_NETS) { s.nets_ms = 0; say("looking for networks"); }
    if (id == OPT_FORGET) { memset(hours, 0, sizeof(hours)); lap_save_write("hours", hours, sizeof(hours), 1); say("hours forgotten"); }
    lap_settings_set("energy", &set, sizeof(set));
}
static void options(void)
{
    static const char *const LAST[2] = { "1 TO 11", "1 TO 13" };
    static const lap_opt_t row[] = {
        { .label = "THRESHOLD", .kind = LAP_OPT_LEVEL, .id = OPT_OVER, .lo = 6, .hi = 24, .step = 1, .unit = "dB" },
        { .label = "CHANNELS ALLOWED HERE", .kind = LAP_OPT_CYCLE, .id = OPT_LAST, .names = LAST, .n = 2 },
        { .label = "LOOK FOR NETWORKS AGAIN", .kind = LAP_OPT_ACTION, .id = OPT_NETS },
        { .label = "FORGET THE HOURS", .kind = LAP_OPT_ACTION, .id = OPT_FORGET, .step = LAP_OPT_ERASES } };
    static const lap_opt_list_t all = { "WIFI ENERGY", row, 4, opt_get, opt_set };
    lap_options_open(&all);
}

/* One line for a computer: the chosen channel in the last whole round. */
static void report(void)
{
    const char *source = s.sim ? "SIM" : "LR2021", *state = s.error ? "OFF" : s.held ? "HOLD" : "LIVE";
    if (!s.sweeps) { lap_log("wifi_energy src=%s state=%s sweep=0 drops=%lu ch=%d", source, state, (unsigned long)s.dropped, s.sel + 1); return; }
    const lap_packet_meta_t *p = &s.latest[s.sel];
    lap_log("wifi_energy src=%s state=%s sweep=%u drops=%lu ch=%d db10=%d reads=%u t_us=%llu width_us=%u", source, state, (unsigned)s.sweeps, (unsigned long)s.dropped,
            s.sel + 1, p->rssi_tenths_dbm, (unsigned)p->length, (unsigned long long)p->timestamp_us, s.timed && p->peak_read_us != UINT16_MAX ? (unsigned)p->peak_read_us + 1 : 0);
}

/* ---- the page ------------------------------------------------------------ */

static void enter(void)
{
    memset(&s, 0, sizeof(s));
    s.last = -1; s.note_job = 0; s.sel = 5;
    if (lap_settings_get("energy", &set, sizeof(set)) != (int)sizeof(set) || set.magic != SETTINGS)
        set = (typeof(set)){ .magic = SETTINGS, .over = 10, .last = 11 };
    en_init(&E, (float)set.over);
    memset(hours, 0, sizeof(hours));
    uint32_t kind;
    lap_save_read("hours", hours, sizeof(hours), &kind);
    lap_rule_offer("oven", "A microwave oven is on", LAP_RULE_SAYS);
    lap_rule_offer("constant", "Something never stops sending", LAP_RULE_SAYS);
    lap_rule_offer("unknown", "Something new on 2.4 GHz", LAP_RULE_SAYS);
    open_scan();
}
static void leave(void)
{
    close_scan();
    if (s.hours_new) lap_save_write("hours", hours, sizeof(hours), 1);
}
static void draw(void)
{
    hear();
    if (s.note_job > 0) {
        const int r = lap_sd_poll(s.note_job);
        if (r != LAP_SD_PENDING) { say(r >= 0 ? "saved to NOTES" : "not saved: no SD card"); s.note_job = 0; }
    }
    const int W = lap_cols(), H = lap_rows();
    lap_clear(LAP_UI_DIM);
    s.wide = W >= 90;
    s.small = !s.wide && H < 40;
    if (s.page == TIME && !s.small) s.page = HOURS;             /* on the band's own page there */
    static const char *const PAGE[PAGES] = { "BAND", "TIME", "HOURS" };
    s.keys[0] = (lap_btn_t){ "VIEW", PAGE[s.page], 'v', false, false, false };
    s.keys[1] = (lap_btn_t){ s.error ? "RETRY" : s.held ? "RESUME" : "HOLD", NULL, 'h', s.held, false, s.error != 0 };
    s.keys[2] = (lap_btn_t){ "NOTE", "SAVE", 'n', s.note_job > 0, false, false };
    s.keys[3] = (lap_btn_t)LAP_BTN_OPTIONS;
    s.kh = lap_ui_keys_rows(4);
    const int bottom = H - s.kh, best = en_freest(&E, set.last);
    lap_ui_keys(0, bottom, W, s.kh, s.keys, 4, -1);

    s.left[0] = (lap_chip_t){ s.error ? "NO RADIO" : s.held ? "HOLD" : "LIVE", s.h > 0, s.error ? LAP_UI_WARN : LAP_UI_LIVE };
    if (s.error == LAP_RX_EBUSY) s.left[0].text = "BUSY";
    s.left[1] = (lap_chip_t){ s.sim ? "SIM" : "LR2021", s.h > 0, LAP_CYAN };
    snprintf(s.chip[0], sizeof(s.chip[0]), s.scanning ? "NETS ..." : "%d NETS", s.nets);
    s.left[2] = (lap_chip_t){ s.chip[0], s.nets > 0, LAP_MAGENTA };
    if (best) snprintf(s.chip[1], sizeof(s.chip[1]), "FREE: %d", best); else snprintf(s.chip[1], sizeof(s.chip[1]), "2.4 GHz");
    s.right[0] = (lap_chip_t){ s.chip[1], best > 0, LAP_YELLOW };
    lap_ui_rail(0, 0, W, s.left, 3, s.right, 1);

    const int y = 1, h = bottom - y;
    int idx[EN_LANES];
    const int n = order(idx);
    s.bw = 0;
    if (s.page == HOURS) {
        const int top = s.small ? 0 : 6, dh = h - top < 44 ? h - top : 44;          /* three rows a channel are enough */
        if (top) answer(1, y, W - 2, false);
        day(0, y + top, W, dh);
        if (h - top - dh > 4) fall(0, y + top + dh, W, h - top - dh);
    } else if (s.h <= 0 && !E.known) {
        answer(1, y, W - 2, s.small);
        names(0, y + 3, W, h - 3);
    } else if (s.wide) {
        const int lw = W * 3 / 5, rx = lw + 1, rw = W - rx, lh = (n ? n : 1) + 2;
        band(0, y, lw, h - 1, 4);
        detail(1, y + h - 1, lw - 2);
        answer(rx + 1, y, rw - 1, false);
        sources(rx, y + 6, rw, lh);
        if (h - 6 - lh > 3) fall(rx, y + 6 + lh, rw, h - 6 - lh);
    } else if (s.small) {
        if (s.page == TIME) { answer(1, y, W - 2, true); fall(0, y + 2, W, h - 2); }
        else {
            const int lh = (n < 1 ? 1 : n > 4 ? 4 : n) + 2;
            answer(1, y, W - 2, true);
            band(0, y + 2, W, h - 2 - lh, 1);
            sources(0, y + h - lh, W, lh);
        }
    } else {
        const int lh = (n < 1 ? 1 : n) + 2, bh = (h - 7 - lh) * 3 / 5;
        answer(1, y, W - 2, false);
        band(0, y + 6, W, bh, 3);
        detail(1, y + 6 + bh, W - 2);
        sources(0, y + 7 + bh, W, lh);
        fall(0, y + 7 + bh + lh, W, h - 7 - bh - lh);
    }
    if (s.said[0] && lap_millis() - s.said_ms < 4000) {
        const int k = (int)strlen(s.said) + 2;
        lap_fill(W - k, bottom - 1, k, 1, ' ', LAP_ATTR(LAP_BLACK, LAP_YELLOW));
        lap_put_str(W - k + 1, bottom - 1, s.said, LAP_ATTR(LAP_BLACK, LAP_YELLOW));
    }
}
static bool key(lap_key_t k, char ch)
{
    if (k == LAP_KEY_LEFT || (k == LAP_KEY_CHAR && ch == ',')) { s.sel = (s.sel + EN_CHANNELS - 1) % EN_CHANNELS; return true; }
    if (k == LAP_KEY_RIGHT || (k == LAP_KEY_CHAR && ch == '.')) { s.sel = (s.sel + 1) % EN_CHANNELS; return true; }
    if (k != LAP_KEY_CHAR) return false;
    switch (ch | 0x20) {
    case 'v': s.page = s.page == BAND && !s.small ? HOURS : (s.page + 1) % PAGES; return true;
    case 'h': if (s.h > 0) { close_scan(); s.held = true; } else open_scan(); return true;
    case 'n': note(); return true;
    case 'o': options(); return true;
    case 'q': report(); return true;
    default: return false;
    }
}
static bool touch(int col, int row)
{
    const int i = lap_ui_key_hit(col, row);
    if (i >= 0) return key(LAP_KEY_CHAR, s.keys[i].key);
    if (s.bw > 0 && col >= s.bx && col < s.bx + s.bw && row >= s.by && row < s.by + s.bh) {
        const float mhz = s.lo + ((float)(col - s.bx) + 0.5f) * (s.hi - s.lo) / (float)s.bw;
        int c = (int)floorf((mhz - 2412) / 5 + 0.5f);
        s.sel = c < 0 ? 0 : c >= EN_CHANNELS ? EN_CHANNELS - 1 : c;
        return true;
    }
    return false;
}

LAP_APP(.id = "wifi_energy", .name = "WIFI ENERGY", .sub = "what fills 2.4 GHz", .version = "2.0.1",
        .author = "LakeShark", .icon = LAP_ICON_WAVE, .color = LAP_CYAN, .flags = LAP_CAP_RADIO_RX,
        .enter = enter, .leave = leave, .draw = draw, .key = key, .touch = touch);
