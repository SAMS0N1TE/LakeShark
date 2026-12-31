/* RF LAB: which is better, and is the difference real? And a bench instrument.
 *
 * COMPARE measures ten seconds of the channel and keeps them as a run with a
 * name: an antenna, a cable, a filter, a place. One run is the base; the signal
 * now or any other run is held against it: how much more SNR, whether that is
 * more than the scatter, and whether the signal or the noise made it
 * (rflab_cmp.h). Runs are kept on the card; one measured again says how far the
 * conditions drifted. With automatic gain only the SNR is compared.
 *
 * READINGS answers "what is on this frequency, and how good is my receiver
 * at it" in one look: the spectrum as a braille trace with its floor, peak,
 * channel and 99% bandwidth marked on it, the SNR in big figures, and the
 * readings an analyser's marker table would give - with an I/Q ellipse drawn
 * from the measured gain and phase error. Everything moves only when a new
 * reading lands (about four a second); a held or idle screen is still.
 *
 * It opens the radio picked under SOURCE (an RTL-SDR, a HackRF or the
 * LR2021) itself, tunes it to TUNE, collects 16384 unbroken pairs, measures
 * them (rflab_meas.h) and starts again. HOLD keeps the last reading and gives
 * the radio back. Channel width, offset, the expected carrier, the DC guard
 * and the gain live in OPTIONS. A clean carrier says how far the dongle's
 * reference is out, as the PPM to add in its FRONT END.
 *
 * Keys: v the other page; r source, t tune, c channel, h hold, o options;
 * a take, b base, m name, x delete. */
#include "lakeshark_app.h"
#include "lakeshark_ui.h"
#include "lap_tabs.h"
#include "rflab_cmp.h"
#include "lap_plot.h"
#include "lap_day.h"
#include "lap_rxwhy.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lap_c6_panel.h"

#define A(fg) LAP_ATTR((fg), LAP_BLACK)

/* A bench screen: a spectrum with a carrier standing out, a floor line,
   and the marker over the peak. */
LAP_ICON_PX("....................",
            ".bbbbbbbbbbbbbbbbbb.",
            ".b................b.",
            ".b.........b......b.",
            ".b........bbb.....b.",
            ".b........b.b.....b.",
            ".b.......b...b....b.",
            ".b......3.....3...b.",
            ".b.....3.......3..b.",
            ".b.333.........33.b.",
            ".b3..............3b.",
            ".b4444444444444444b.",
            ".b................b.",
            ".bbbbbbbbbbbbbbbbbb.",
            "....................",
            "...bb..bb..bb..bb...",
            "...bb..bb..bb..bb...",
            "....................");
#define HI(fg) A((fg) | LAP_BRIGHT)
#define CAP_PAIRS   16384u      /* one reading: 32 FFTs                      */
#define READ_PAIRS  2048        /* the SDK's block                           */
#define SPEC_COLS   128         /* the spectrum kept for drawing             */
#define HIST        96          /* readings of SNR history                   */
#define RATE_SDR    1024000u    /* what an SDR is opened at                  */
#define READING_MS  250u        /* at most four readings a second            */

static struct {
    lap_radio_info_t radios[LAP_RADIOS_MAX];
    int nradios;
    int src;                    /* the picked radio, -1 for the first usable */
    int radio, h;               /* the one open, and its session             */
    uint64_t hz;
    uint32_t chan_bw;
    int32_t chan_off, expect_off;
    int dc_guard;
    int gain_tenths;            /* 0 automatic                               */
    bool hold;
    /* capture */
    int16_t *cap, *scratch;
    uint32_t fill, next_ms;
    uint64_t cap_center;
    uint32_t cap_rate;
    /* Handed to the SDK, so in the app's memory, not on the stack: the board
       checks every pointer an app passes belongs to the app. */
    lap_rx_config_t cfg;
    lap_iq_meta_t meta;
    lap_rx_status_t st;
    /* the latest reading */
    rflab_t *lab;
    rflab_result_t r;
    uint64_t r_center;
    uint32_t r_rate, seq;
    bool have, r_sdr;
    float spec[SPEC_COLS];
    float hist[HIST];
    int hist_n;
    char why[64];
    char key_text[3][16];
    lap_btn_t keys[5];
} s;

static int iround(float v) { return (int)(v < 0 ? v - 0.5f : v + 0.5f); }
static float clampf(float v, float a, float b) { return v < a ? a : v > b ? b : v; }

/* ---- the radio ------------------------------------------------------- */

static bool usable(const lap_radio_info_t *r) { return r->present && !r->busy && (r->features & LAP_RXF_IQ); }
static bool is_sdr(const lap_radio_info_t *r)
{
    return r->kind == LAP_RADIO_KIND_RTL || r->kind == LAP_RADIO_KIND_HACKRF;
}
/* The picked radio, or for ANY the first usable one, SDRs before the LoRa chip. */
static int choose(void)
{
    if (s.src >= 0) return s.src < s.nradios ? s.src : -1;
    for (int pass = 0; pass < 2; ++pass)
        for (int i = 0; i < s.nradios; ++i)
            if (usable(&s.radios[i]) && is_sdr(&s.radios[i]) == (pass == 0)) return i;
    return -1;
}

static void close_rx(void)
{
    if (s.h > 0) lap_rx_close(s.h);
    s.h = 0;
    s.radio = -1;
    s.fill = 0;
}

static void open_rx(void)
{
    close_rx();
    const int i = choose();
    if (i < 0) {
        bool iq = false;
        for (int k = 0; k < s.nradios; ++k)
            iq |= s.radios[k].present && (s.radios[k].features & LAP_RXF_IQ);
        /* an SX1262 board lists its radio, but it gives no I/Q to free */
        snprintf(s.why, sizeof(s.why), iq ? "No radio free: RADIOS on the top bar frees one"
                                          : s.nradios ? "No I/Q radio: plug in an RTL-SDR or HackRF"
                                                      : "No radio: fit the LR2021 or plug in an SDR");
        return;
    }
    const lap_radio_info_t *r = &s.radios[i];
    if (!usable(r)) {
        if (r->present && r->busy)
            lap_rx_why(s.why, sizeof(s.why), LAP_RX_EBUSY, i);
        else
            snprintf(s.why, sizeof(s.why), "%s: %s", r->name, r->why[0] ? r->why : "busy");
        return;
    }
    if (s.hz < r->min_hz || s.hz > r->max_hz) {
        snprintf(s.why, sizeof(s.why), "%s tunes %lu-%lu MHz", r->name,
                 (unsigned long)(r->min_hz / 1000000u), (unsigned long)(r->max_hz / 1000000u));
        return;
    }
    uint32_t rate = r->min_rate;
    if (r->features & LAP_RXF_RATE) {
        rate = RATE_SDR;
        if (rate > r->max_rate) rate = r->max_rate;
        if (rate < r->min_rate) rate = r->min_rate;
    }
    s.cfg = (lap_rx_config_t){ s.hz, rate, s.gain_tenths ? s.gain_tenths : LAP_GAIN_AUTO, 0 };
    s.h = lap_rx_open(i, &s.cfg);
    if (s.h < 0) {
        lap_rx_why(s.why, sizeof(s.why), s.h, i);
        s.h = 0;
        return;
    }
    s.radio = i;
    s.why[0] = 0;
    s.next_ms = 0;
}

static void cmp_reading(void);
/* Collect unbroken pairs; measure when there are enough; drain the rest. */
static void pump(void)
{
    if (s.h <= 0 || lap_rx_status(s.h, &s.st) != 0 || s.st.state != LAP_RX_RUNNING) return;
    for (int n = 0; n < 64; ++n) {
        const bool want = s.fill < CAP_PAIRS && lap_millis() >= s.next_ms;
        int16_t *to = want ? s.cap + 2 * s.fill : s.scratch;
        int room = want ? (int)(CAP_PAIRS - s.fill) : READ_PAIRS;
        if (room > READ_PAIRS) room = READ_PAIRS;
        const int got = lap_rx_read(s.h, to, room, &s.meta);
        if (got <= 0) break;
        if (!want) continue;
        if ((s.meta.flags & (LAP_IQ_GAP | LAP_IQ_RETUNED)) || !s.fill ||
            s.meta.center_hz != s.cap_center || s.meta.rate_hz != s.cap_rate) {
            /* A break: this block starts the capture again. */
            if (s.fill) memmove(s.cap, to, (size_t)got * 4);
            s.fill = 0;
            s.cap_center = s.meta.center_hz;
            s.cap_rate = s.meta.rate_hz;
        }
        s.fill += (uint32_t)got;
        if (s.fill >= CAP_PAIRS) break;
    }
    if (s.fill < CAP_PAIRS) return;
    const rflab_cfg_t cfg = {
        .rate_hz = s.cap_rate, .center_hz = s.cap_center, .chan_bw_hz = s.chan_bw,
        .chan_offset_hz = s.chan_off, .expect_offset_hz = s.expect_off,
        .dc_guard_bins = (uint8_t)s.dc_guard,
    };
    if (rflab_measure(s.lab, &cfg, s.cap, CAP_PAIRS, &s.r)) {
        rflab_spectrum_db(s.lab, s.spec, SPEC_COLS);
        s.r_center = s.cap_center;
        s.r_rate = s.cap_rate;
        s.r_sdr = s.radio >= 0 && is_sdr(&s.radios[s.radio]);
        s.have = true;
        s.seq++;
        memmove(s.hist, s.hist + 1, (HIST - 1) * sizeof(float));
        s.hist[HIST - 1] = s.r.snr_db;
        if (s.hist_n < HIST) s.hist_n++;
        cmp_reading();
    }
    s.fill = 0;
    s.next_ms = lap_millis() + READING_MS;
}

/* ---- SOURCE, TUNE, CHANNEL --------------------------------------------- */

static void source_picked(int index)
{
    s.src = index - 1;          /* row 0 is ANY */
    if (s.src >= 0 && s.src < s.nradios && s.radios[s.src].kind == LAP_RADIO_KIND_HACKRF && !s.dc_guard)
        s.dc_guard = 2;         /* the HackRF's DC spike sits on 0 Hz */
    if (!s.hold) open_rx();
}
static void choose_source(void)
{
    s.nradios = lap_radio_list(s.radios, LAP_RADIOS_MAX);
    if (s.nradios < 0) s.nradios = 0;
    if (!lap_picker_open("RF LAB SOURCE", source_picked)) return;
    lap_picker_add("ANY", "the first free: an SDR, else the LR2021");
    for (int i = 0; i < s.nradios; i++) {
        const lap_radio_info_t *r = &s.radios[i];
        static char detail[48];               /* app memory: the list copies it */
        if (usable(r))
            snprintf(detail, sizeof(detail), "%lu-%lu MHz, %.3f MS/s", (unsigned long)(r->min_hz / 1000000u),
                     (unsigned long)(r->max_hz / 1000000u),
                     ((r->features & LAP_RXF_RATE) && r->max_rate >= RATE_SDR ? RATE_SDR : r->min_rate) / 1e6);
        else
            snprintf(detail, sizeof(detail), "%s", r->why[0] ? r->why : !(r->features & LAP_RXF_IQ) ? "no I/Q" : "busy");
        lap_picker_add(r->name, detail);
    }
    lap_picker_select(s.src + 1);
}
static void tuned(double mhz)
{
    if (mhz < 1 || mhz > 6000) return;
    s.hz = (uint64_t)(mhz * 1e6 + 0.5);
    if (s.h > 0 && lap_rx_tune(s.h, s.hz) == 0) s.fill = 0;
    else if (!s.hold) open_rx();
}
static void chan_set(double khz)
{
    if (khz < 0.1 || khz > 2000) return;
    s.chan_bw = (uint32_t)(khz * 1e3 + 0.5);
}

/* ---- OPTIONS ----------------------------------------------------------- */

enum { O_CHAN, O_OFF, O_EXPECT, O_GUARD, O_GAIN, O_HOLD };
static void hold(bool on) { s.hold = on; if (on) close_rx(); else open_rx(); }
static double opt_get(int id)
{
    switch (id) {
    case O_CHAN: return s.chan_bw / 1e3;
    case O_OFF: return s.chan_off / 1e3;
    case O_EXPECT: return s.expect_off / 1e3;
    case O_GUARD: return s.dc_guard;
    case O_HOLD: return s.hold;
    default: return s.gain_tenths / 10.0;
    }
}
static void generator(void);
static void opt_set(int id, double v)
{
    switch (id) {
    case 100: generator(); break;
    case O_CHAN: chan_set(v); break;
    case O_OFF: s.chan_off = (int32_t)(v * 1e3 + (v < 0 ? -0.5 : 0.5)); break;
    case O_EXPECT: s.expect_off = (int32_t)(v * 1e3 + (v < 0 ? -0.5 : 0.5)); break;
    case O_GUARD: s.dc_guard = v < 0 ? 0 : v > 8 ? 8 : (int)v; break;
    case O_HOLD: hold(v != 0); break;
    default:
        s.gain_tenths = (int)(v * 10 + 0.5);
        if (s.h > 0) lap_rx_gain(s.h, s.gain_tenths ? s.gain_tenths : LAP_GAIN_AUTO);
        break;
    }
}
static const lap_opt_t OPT_ROWS[] = {
    { .label = "C6 SIGNAL GENERATOR", .kind = LAP_OPT_ACTION, .id = 100 },
    { .label = "CHANNEL WIDTH", .kind = LAP_OPT_NUMBER, .id = O_CHAN, .lo = 0.1, .hi = 2000,
      .unit = "kHz: channel power and SNR" },
    { .label = "CHANNEL OFFSET", .kind = LAP_OPT_NUMBER, .id = O_OFF, .lo = -1000, .hi = 1000,
      .unit = "kHz from the tuning" },
    { .label = "EXPECTED CARRIER", .kind = LAP_OPT_NUMBER, .id = O_EXPECT, .lo = -1000, .hi = 1000,
      .unit = "kHz from the tuning: frequency error" },
    { .label = "DC GUARD", .kind = LAP_OPT_LEVEL, .id = O_GUARD, .lo = 0, .hi = 8, .step = 1,
      .unit = "bins each side of 0 Hz the peak skips" },
    { .label = "GAIN", .kind = LAP_OPT_LEVEL, .id = O_GAIN, .lo = 0, .hi = 49.6, .step = 2,
      .unit = "dB; 0 automatic" },
    { .label = "HOLD THE READING", .kind = LAP_OPT_TOGGLE, .id = O_HOLD },
};
static const lap_opt_list_t OPTIONS = { "RF LAB", OPT_ROWS, 7, opt_get, opt_set };

/* ---- drawing ---------------------------------------------------------- */

/* Braille dots of one cell column, counted from the bottom. */
static const uint8_t COL_BITS[2][4] = { { 0x40, 0x04, 0x02, 0x01 }, { 0x80, 0x20, 0x10, 0x08 } };
static uint8_t column_bits(int n, int c)
{
    uint8_t b = 0;
    for (int k = 0; k < n && k < 4; ++k) b |= COL_BITS[c][k];
    return b;
}
static uint8_t level_hue(float frac)
{
    return frac < 0.34f ? LAP_BLUE | LAP_BRIGHT : frac < 0.67f ? LAP_GREEN | LAP_BRIGHT : LAP_YELLOW | LAP_BRIGHT;
}
static int col_of(float hz, int px, int pw, float rate)
{
    const int x = px + (int)floorf((hz / rate + 0.5f) * (float)pw);
    return x < px ? px : x >= px + pw ? px + pw - 1 : x;
}

/* The trace: spectrum as filled braille columns over a dotted dB graticule,
   the floor ruled across in blue, the peak flagged, and under it the channel
   bracket and the 99% bandwidth span. */
static void draw_trace(int bx, int by, int bw, int bh)
{
    lap_ui_bezel(bx, by, bw, bh, " SPECTRUM / dBFS ");
    const int axis = 4, px = bx + 1 + axis, py = by + 1, pw = bw - 2 - axis, ph = bh - 5;
    if (pw < 8 || ph < 3) return;
    const rflab_result_t *r = &s.r;
    float top = -200;
    for (int i = 0; i < SPEC_COLS; ++i) if (s.spec[i] > top) top = s.spec[i];
    float hi = ceilf((top + 3) / 10) * 10, lo = floorf((r->noise_dbfs_bin - 8) / 10) * 10;
    if (hi > 0) hi = 0;
    if (hi - lo < 30) lo = hi - 30;
    const float span = hi - lo;
    char t[16];
    for (float g = hi; g >= lo; g -= 10) {                  /* graticule and scale */
        const int y = py + iround((hi - g) / span * (ph - 1));
        snprintf(t, sizeof(t), "%4.0f", g);
        lap_put_str(bx + 1, y, t, LAP_UI_FAINT);
        for (int x = px; x < px + pw; x += 3) lap_put_cell(x, y, '.', LAP_UI_FAINT);
    }
    const int fy = py + iround((hi - r->noise_dbfs_bin) / span * (ph - 1));   /* floor */
    if (fy >= py && fy < py + ph)
        for (int x = px; x < px + pw; x += 2) lap_put_cell(x, fy, '-', A(LAP_BLUE));

    /* Two dot columns a cell: the floor as a line of dots, what stands above
       it filled, the crest bright and the body under it dimmed. */
    const int dots_h = ph * 4, dots_w = pw * 2;
    const int floor_cell = (int)((r->noise_dbfs_bin + 3 - lo) / span * ph);
    for (int cx = 0; cx < pw; ++cx) {
        int h[2];
        for (int half = 0; half < 2; ++half) {
            const int d = cx * 2 + half;
            const int a = d * SPEC_COLS / dots_w, b = (d + 1) * SPEC_COLS / dots_w;
            float v = s.spec[a];
            for (int k = a + 1; k < b && k < SPEC_COLS; ++k) if (s.spec[k] > v) v = s.spec[k];
            const int hh = iround((v - lo) / span * dots_h);
            h[half] = hh < 0 ? 0 : hh > dots_h ? dots_h : hh;
        }
        for (int cy = 0; cy < ph; ++cy) {
            const int l0 = h[0] - cy * 4, l1 = h[1] - cy * 4;
            uint8_t bits = column_bits(l0, 0) | column_bits(l1, 1);
            if (cy < floor_cell)          /* in the floor: the top dot alone */
                bits = (l0 > 0 && l0 <= 4 ? COL_BITS[0][l0 - 1] : 0) | (l1 > 0 && l1 <= 4 ? COL_BITS[1][l1 - 1] : 0);
            if (!bits) continue;
            const bool crest = (l0 > 0 && l0 <= 4) || (l1 > 0 && l1 <= 4);
            if (!crest && cy < floor_cell) continue;
            const uint8_t hue = level_hue((float)cy / (float)ph);
            lap_put_cell(px + cx, py + ph - 1 - cy, LAP_BRAILLE(bits), A(crest ? hue : hue & 7));
        }
    }

    const float rate = (float)(s.r_rate ? s.r_rate : 1);
    if (r->carrier) {                                        /* peak flag */
        const int x = col_of(r->peak_offset_hz, px, pw, rate);
        int y = py + iround((hi - r->peak_dbfs) / span * (ph - 1)) - 1;
        if (y < py) y = py;
        lap_put_cell(x, y, 'v', HI(LAP_YELLOW));
        snprintf(t, sizeof(t), "%+.2fk", r->peak_offset_hz / 1e3);
        const int lx = x + 2 + (int)strlen(t) < px + pw ? x + 2 : x - 1 - (int)strlen(t);
        lap_put_str(lx, y, t, HI(LAP_YELLOW));
    }
    if (s.expect_off)                                        /* expected carrier */
        lap_put_cell(col_of((float)s.expect_off, px, pw, rate), py, ':', HI(LAP_MAGENTA));

    const int yc = py + ph, yo = yc + 1, ya = yo + 1;        /* channel and OBW */
    int xa = col_of((float)s.chan_off - s.chan_bw / 2.0f, px, pw, rate);
    int xb = col_of((float)s.chan_off + s.chan_bw / 2.0f, px, pw, rate);
    for (int x = xa + 1; x < xb; ++x) lap_put_cell(x, yc, '=', A(LAP_CYAN));
    lap_put_cell(xa, yc, '[', HI(LAP_CYAN));
    lap_put_cell(xb > xa ? xb : xa + 1, yc, ']', HI(LAP_CYAN));
    lap_put_str(bx + 1, yc, "CH", A(LAP_CYAN));
    xa = col_of(r->obw_lo_hz, px, pw, rate); xb = col_of(r->obw_hi_hz, px, pw, rate);
    for (int x = xa + 1; x < xb; ++x) lap_put_cell(x, yo, '-', A(LAP_MAGENTA));
    lap_put_cell(xa, yo, '<', HI(LAP_MAGENTA));
    lap_put_cell(xb > xa ? xb : xa + 1, yo, '>', HI(LAP_MAGENTA));
    lap_put_str(bx + 1, yo, "99", A(LAP_MAGENTA));
    snprintf(t, sizeof(t), "-%.0fk", rate / 2e3);           /* frequency axis */
    lap_put_str(px, ya, t, LAP_UI_DIM);
    lap_put_cell(px + pw / 2, ya, '0', LAP_UI_DIM);
    snprintf(t, sizeof(t), "+%.0fk", rate / 2e3);
    lap_put_str(px + pw - (int)strlen(t), ya, t, LAP_UI_DIM);
}

/* SNR in figures a room away can read; the decimal and unit small. Returns
   the width used. */
static int draw_snr(int x0, int y)
{
    const float snr = s.r.snr_db;
    const uint8_t hue = snr >= 20 ? LAP_GREEN : snr >= 10 ? LAP_YELLOW : LAP_RED;
    char t[12];
    snprintf(t, sizeof(t), "%d", (int)(snr < 0 ? 0 : snr > 99 ? 99 : snr));
    int x = x0;
    for (const char *c = t; *c; ++c, x += 4) lap_big_char(x, y, *c, HI(hue));
    snprintf(t, sizeof(t), ".%d dB", (int)(fabsf(snr) * 10) % 10);
    lap_put_str(x, y + 4, t, HI(hue));
    lap_put_str(x, y, "SNR", A(LAP_CYAN));
    snprintf(t, sizeof(t), "%.1fk", s.chan_bw / 1e3);
    lap_put_str(x, y + 1, t, LAP_UI_DIM);
    return x + 7 - x0;
}

/* The receiver's I/Q error as a shape: the ellipse its gain and phase
   imbalance make of a circle, magnified five times, over a faint true
   circle. Round is perfect. */
static void draw_ellipse(int ax, int ay, int aw, int ah)
{
    if (aw < 6 || ah < 3) return;
    const float g = powf(10.0f, -s.r.iq_gain_db / 20.0f);        /* Q over I */
    const float gv = 1.0f + (g - 1.0f) * 5.0f;
    float ph = s.r.iq_phase_deg * 5.0f * 3.14159265f / 180.0f;
    ph = clampf(ph, -1.2f, 1.2f);
    enum { MAXW = 16, MAXH = 8 };
    const int w = aw < MAXW ? aw : MAXW, h = ah < MAXH ? ah : MAXH;
    uint8_t ring[MAXH][MAXW], shape[MAXH][MAXW];
    memset(ring, 0, sizeof(ring));
    memset(shape, 0, sizeof(shape));
    static const uint8_t BIT[4][2] = { {0, 3}, {1, 4}, {2, 5}, {6, 7} };
    const float rx = w - 0.6f, ry = h * 2 - 0.6f, scale = 1.0f / (gv > 1 ? gv : 1);
    for (int k = 0; k < 96; ++k) {
        const float t = k * 6.2831853f / 96;
        const float x0 = cosf(t), y0 = sinf(t);
        const float x1 = cosf(t) * scale, y1 = gv * sinf(t + ph) * scale;
        int dx = iround(rx + x0 * rx * 0.9f), dy = iround(ry - y0 * ry * 0.9f);
        if (dx >= 0 && dx < w * 2 && dy >= 0 && dy < h * 4) ring[dy / 4][dx / 2] |= 1u << BIT[dy % 4][dx % 2];
        dx = iround(rx + x1 * rx * 0.9f); dy = iround(ry - y1 * ry * 0.9f);
        if (dx >= 0 && dx < w * 2 && dy >= 0 && dy < h * 4) shape[dy / 4][dx / 2] |= 1u << BIT[dy % 4][dx % 2];
    }
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            if (shape[y][x]) lap_put_cell(ax + x, ay + y, LAP_BRAILLE(shape[y][x]), HI(LAP_MAGENTA));
            else if (ring[y][x]) lap_put_cell(ax + x, ay + y, LAP_BRAILLE(ring[y][x]), A(LAP_BLUE));
        }
}

/* One reading: label, value, and where it helps a line meter. */
static void reading(int x, int y, int w, const char *label, const char *value, uint8_t hue, float meter)
{
    lap_put_str(x, y, label, A(LAP_CYAN));
    lap_put_str(x + 7, y, value, HI(hue));
    const int vx = x + 8 + (int)strlen(value), mw = x + w - vx - 1;
    if (meter >= 0 && mw >= 6) lap_ui_meter(vx + 1, y, mw > 16 ? 16 : mw, meter > 1 ? 1 : meter, hue | LAP_BRIGHT);
}

static int draw_readings(int x, int y, int w)
{
    const rflab_result_t *r = &s.r;
    char v[48];
    snprintf(v, sizeof(v), "%+.3f kHz  %.1f dBFS", r->peak_offset_hz / 1e3, r->peak_dbfs);
    reading(x, y++, w, "PEAK", v, r->carrier ? LAP_YELLOW : LAP_WHITE, -1);
    snprintf(v, sizeof(v), "%.1f dBFS/Hz", r->noise_dbfs_hz);
    reading(x, y++, w, "FLOOR", v, LAP_BLUE, -1);
    snprintf(v, sizeof(v), "%.1f dBFS", r->chan_dbfs);
    reading(x, y++, w, "CHAN", v, LAP_CYAN, clampf((r->chan_dbfs + 100) / 100, 0, 1));
    snprintf(v, sizeof(v), "%.2f kHz", r->obw_hz / 1e3);
    reading(x, y++, w, "OBW99", v, LAP_MAGENTA, clampf(r->obw_hz / (float)(s.r_rate ? s.r_rate : 1), 0, 1));
    y++;
    if (r->carrier) {
        snprintf(v, sizeof(v), "%+.0f Hz  %+.2f ppm", r->freq_err_hz, r->freq_err_ppm);
        reading(x, y++, w, "ERROR", v, fabsf(r->freq_err_ppm) < 2 ? LAP_GREEN : LAP_YELLOW, -1);
        if (s.r_sdr && r->fine) {
            /* A carrier heard err ppm high: the reference runs slow by that much. */
            const int adjust = -iround(r->freq_err_ppm);
            if (adjust) snprintf(v, sizeof(v), "%+d in FRONT END", adjust);
            else snprintf(v, sizeof(v), "right as it is");
            reading(x, y++, w, "PPM", v, adjust ? LAP_YELLOW : LAP_GREEN, -1);
        }
    } else {
        reading(x, y++, w, "ERROR", "no carrier over the floor", LAP_WHITE, -1);
    }
    y++;
    snprintf(v, sizeof(v), "%.2f %%", r->clip_pct);
    reading(x, y++, w, "CLIP", v, r->clip_pct > 0.1f ? LAP_RED : LAP_GREEN, clampf(r->clip_pct / 5, 0, 1));
    snprintf(v, sizeof(v), "%.0f dBFS", r->dc_dbfs);
    reading(x, y++, w, "DC", v, r->dc_dbfs > -30 ? LAP_YELLOW : LAP_GREEN, clampf((r->dc_dbfs + 80) / 80, 0, 1));
    snprintf(v, sizeof(v), "%+.2f dB %+.1f deg", r->iq_gain_db, r->iq_phase_deg);
    reading(x, y++, w, "I/Q", v, r->image_db < 25 ? LAP_YELLOW : LAP_GREEN, -1);
    snprintf(v, sizeof(v), "%.0f dB", r->image_db);
    reading(x, y++, w, "IMAGE", v, r->image_db < 25 ? LAP_YELLOW : LAP_GREEN, clampf(r->image_db / 60, 0, 1));
    return y;
}

/* A small square: every reading in two short columns. Twelve in six rows. */
static void draw_readings_small(int x, int y, int w)
{
    const rflab_result_t *r = &s.r;
    const int cw = w / 2;
    char v[12][16];
    snprintf(v[0], 16, "%.1f dB", r->snr_db);
    snprintf(v[1], 16, r->carrier ? "%+.0f Hz" : "no carrier", r->freq_err_hz);
    snprintf(v[2], 16, "%.1f dBFS", r->peak_dbfs);
    snprintf(v[3], 16, r->carrier ? "%+.2f ppm" : "--", r->freq_err_ppm);
    snprintf(v[4], 16, "%.1f dBFS", r->chan_dbfs);
    snprintf(v[5], 16, "%.2f kHz", r->obw_hz / 1e3);
    snprintf(v[6], 16, "%.0f /Hz", r->noise_dbfs_hz);
    snprintf(v[7], 16, "%.2f %%", r->clip_pct);
    snprintf(v[8], 16, "%+.2f dB", r->iq_gain_db);
    snprintf(v[9], 16, "%+.1f deg", r->iq_phase_deg);
    snprintf(v[10], 16, "%.0f dB", r->image_db);
    snprintf(v[11], 16, "%.0f dBFS", r->dc_dbfs);
    static const char *const NAMES[12] = { "SNR", "ERROR", "PEAK", "", "CHAN", "OBW99", "FLOOR", "CLIP", "I/Q", "", "IMAGE", "DC" };
    const uint8_t hue[12] = { r->snr_db >= 20 ? LAP_GREEN : r->snr_db >= 10 ? LAP_YELLOW : LAP_RED, r->carrier ? LAP_YELLOW : LAP_WHITE, LAP_YELLOW,
        LAP_YELLOW, LAP_CYAN, LAP_MAGENTA, LAP_BLUE, r->clip_pct > 0.1f ? LAP_RED : LAP_GREEN, LAP_GREEN, LAP_GREEN,
        r->image_db < 25 ? LAP_YELLOW : LAP_GREEN, r->dc_dbfs > -30 ? LAP_YELLOW : LAP_GREEN };
    for (int i = 0; i < 12; i++) {
        lap_put_str(x + i % 2 * cw, y + i / 2, NAMES[i], A(LAP_CYAN));
        lap_put_str(x + i % 2 * cw + 6, y + i / 2, v[i], HI(hue[i]));
    }
}

/* What is being measured: chips on a rail, then the tuning. */
static void draw_rail(int x, int y, int w)
{
    const lap_radio_info_t *r = s.radio >= 0 && s.radio < s.nradios ? &s.radios[s.radio] : NULL;
    const bool live = s.h > 0 && s.st.state == LAP_RX_RUNNING;
    static lap_chip_t left[4];
    const lap_chip_t l[] = {
        { r ? r->name : "NO RADIO", r != NULL, LAP_CYAN },
        { s.hold ? "HELD" : live ? "LIVE" : s.why[0] ? "STOPPED" : "OPENING", !s.hold && live,
          s.hold ? LAP_UI_WARN : LAP_UI_LIVE },
        { "CARRIER", s.r.carrier, LAP_YELLOW },
        { "CLIP", s.r.clip_pct > 0.1f, LAP_RED },
    };
    memcpy(left, l, sizeof(left));
    lap_ui_rail(x, y, w, left, 4, NULL, 0);
    char t[80];
    snprintf(t, sizeof(t), w < 48 ? "%.6f MHz %.3f MS/s RBW %.0f Hz" : "%.6f MHz  %.3f MS/s  RBW %.0f Hz  %d avg%s", s.r_center / 1e6, s.r_rate / 1e6,
             s.r.rbw_hz, s.r.frames, s.hold ? "  HELD" : "");
    lap_put_str(x, y + 1, t, s.hold ? HI(LAP_YELLOW) : LAP_UI_DIM);
    /* Not measuring after a reading (the radio lost, taken or out of its
       range): why, and what to do, over the last reading kept below. */
    if (!s.hold && s.why[0] && !live) {
        snprintf(t, sizeof(t), "! %s", s.why);
        lap_put_str(x, y + 2, t, LAP_UI_WARN);
    }
}

/* SNR quality by colour: good green, usable amber, poor red. */
static uint8_t snr_hue(float snr) { return snr >= 20 ? LAP_GREEN : snr >= 10 ? LAP_YELLOW : LAP_RED; }

/* The SNR of the last readings as one braille line, oldest at the left, each
   cell in the colour of what it reached, over faint rules at 10 and 20 dB.
   A new point arrives only with a new reading. */
static void draw_history(int x, int y, int w, int h)
{
    if (h < 5 || w < 20 || s.hist_n < 1) return;
    lap_ui_bezel(x, y, w, h, " SNR HISTORY ");
    const int px = x + 4, py = y + 1, pw = w - 5, ph = h - 3;
    if (pw < 8 || ph < 2) return;
    const int n = s.hist_n < pw * 2 ? s.hist_n : pw * 2;
    const float *v = s.hist + HIST - n;
    float lo = 1e9f, hi = -1e9f;
    for (int i = 0; i < n; ++i) {
        if (v[i] < lo) lo = v[i];
        if (v[i] > hi) hi = v[i];
    }
    lo = floorf(lo / 5) * 5 - 5; hi = ceilf(hi / 5) * 5 + 5;
    if (lo < 0) lo = 0;
    if (hi - lo < 20) hi = lo + 20;
    const int dots = ph * 4;
    char t[16];
    /* The quality rules and the scale. */
    for (int g = 10; g <= 20; g += 10) {
        if (g <= lo || g >= hi) continue;
        const int gy = py + (int)((hi - g) / (hi - lo) * (dots - 1)) / 4;
        for (int cx = px; cx < px + pw; cx += 2) lap_put_cell(cx, gy, '.', LAP_UI_FAINT);
        snprintf(t, sizeof(t), "%3d", g);
        lap_put_str(x + 1, gy, t, A(snr_hue((float)g)));
    }
    snprintf(t, sizeof(t), "%3.0f", hi);
    lap_put_str(x + 1, py, t, LAP_UI_DIM);
    snprintf(t, sizeof(t), "%3.0f", lo);
    lap_put_str(x + 1, py + ph - 1, t, LAP_UI_DIM);
    /* The line: a dot per reading, joined to the one before. */
    static const uint8_t BITS[4][2] = { { 0x01, 0x08 }, { 0x02, 0x10 }, { 0x04, 0x20 }, { 0x40, 0x80 } };
    const int first = pw * 2 - n;            /* right-aligned: newest at the edge */
    int prev = -1;
    for (int cx = 0; cx < pw; ++cx) {
        uint8_t cell[64];
        const int rows = ph < 64 ? ph : 64;
        memset(cell, 0, (size_t)rows);
        float best = -1e9f;
        bool any = false;
        for (int half = 0; half < 2; ++half) {
            const int k = cx * 2 + half - first;
            if (k < 0 || k >= n) continue;
            int d = iround((hi - v[k]) / (hi - lo) * (dots - 1));
            d = d < 0 ? 0 : d >= dots ? dots - 1 : d;
            int a = d, b = d;
            if (prev >= 0) { a = prev < d ? prev : d; b = prev < d ? d : prev; }
            for (int q = a; q <= b; ++q)
                if (q / 4 < rows) cell[q / 4] |= BITS[q % 4][half];
            prev = d;
            if (v[k] > best) best = v[k];
            any = true;
        }
        if (!any) continue;
        const uint8_t ink = HI(snr_hue(best));
        for (int r = 0; r < rows; ++r)
            if (cell[r]) lap_put_cell(px + cx, py + r, LAP_BRAILLE(cell[r]), ink);
    }
    /* The latest reading on the top rule, and how far back the line goes. */
    const float last = s.hist[HIST - 1];
    snprintf(t, sizeof(t), " %.1f dB ", last);
    lap_put_str(x + w - 1 - (int)strlen(t), y, t, HI(snr_hue(last)));
    snprintf(t, sizeof(t), "%d readings", n);
    lap_put_str(px, y + h - 2, t, LAP_UI_DIM);
    lap_put_str(px + pw - 3, y + h - 2, "now", LAP_UI_DIM);
}
/* ---- COMPARE: which is better, and is it real --------------------------- */

enum { PAST = 240 };

typedef struct { int32_t n, base; cmp_how_t last; cmp_run_t run[CMP_RUNS]; } keep_t;      /* last: what the app was tuned to */
static struct {
    keep_t k;                   /* what goes to the card */
    cmp_run_t now;              /* the last five seconds, as a run */
    cmp_take_t live, take;
    cmp_how_t how;              /* what `live` was measured with */
    uint32_t at_ms, live_ms;    /* the last reading; the begin of `live` */
    int sel;                    /* -1 the signal now, else a run */
    int taking;                 /* -2 no, -1 a new one, else the run that is measured again */
    int order[CMP_RUNS];
    int name_h, name_of, job;
    bool dirty, page;           /* page: COMPARE, else READINGS */
    float past[PAST]; int past_n;       /* the SNR of the last minute, a reading each */
    char say[64];
    uint32_t say_ms;
    int row0, rows, top, col0;  /* the table, for taps */
} c;
static lap_plot_t plot;

static void keep(void)
{
    if (c.job >= 0) { if (lap_sd_poll(c.job) == LAP_SD_PENDING) return; c.job = -1; }
    c.k.last = (cmp_how_t){ .hz = s.hz, .bw = s.chan_bw, .off = s.chan_off, .gain = s.gain_tenths ? (int16_t)s.gain_tenths : CMP_AUTO };
    c.job = lap_save_write("runs", &c.k, sizeof(c.k), 1);
    if (c.job >= 0) c.dirty = false;
}
static void fetch(void)
{
    uint32_t schema = 0;
    if (lap_save_read("runs", &c.k, sizeof(c.k), &schema) != (int)sizeof(c.k) || schema != 1 || c.k.n < 0 || c.k.n > CMP_RUNS ||
        c.k.base < -1 || c.k.base >= c.k.n) { memset(&c.k, 0, sizeof(c.k)); c.k.base = -1; }
    for (int i = 0; i < c.k.n; i++) c.k.run[i].name[sizeof(c.k.run[i].name) - 1] = 0;
}
static void sort_runs(void)     /* what fits the measure first, the best on top */
{
    for (int i = 0; i < c.k.n; i++) {
        int j = i;
        const cmp_how_t *with = c.k.base >= 0 ? &c.k.run[c.k.base].how : &c.k.run[i].how;
        const bool fits = !cmp_fits(with, &c.k.run[i].how);
        for (; j > 0; j--) {
            const cmp_run_t *o = &c.k.run[c.order[j - 1]];
            const bool of = !cmp_fits(with, &o->how);
            if (of != fits ? of : o->snr >= c.k.run[i].snr) break;
            c.order[j] = c.order[j - 1];
        }
        c.order[j] = i;
    }
}
static cmp_how_t how_now(void)
{
    cmp_how_t h;
    memset(&h, 0, sizeof(h));
    h.hz = s.r_center; h.rate = s.r_rate; h.bw = s.chan_bw; h.off = s.chan_off;
    h.gain = s.gain_tenths ? (int16_t)s.gain_tenths : CMP_AUTO;
    if (s.radio >= 0) snprintf(h.radio, sizeof(h.radio), "%s", s.radios[s.radio].name);
    return h;
}
static void tell(const char *t) { snprintf(c.say, sizeof(c.say), "%s", t); c.say_ms = lap_millis(); }
static void taken(void)
{
    cmp_run_t r;
    memset(&r, 0, sizeof(r));
    cmp_end(&c.take, &r);
    r.how = c.how; r.secs = CMP_SECS;
    lap_time_t t;
    lap_time(&t);
    if ((r.date = lap_day_today()) != 0) { r.time = (uint16_t)(t.hour * 100 + t.minute); }
    if (c.taking >= 0) {                                /* again: the first stays, how far this one is off counts from now on */
        cmp_run_t *o = &c.k.run[c.taking];
        const float off = r.snr - o->snr;
        if (fabsf(off) > fabsf(o->drift)) o->drift = off;
        o->times++;
        char b[48];
        snprintf(b, sizeof(b), "%s AGAIN: %+.1f dB", o->name, off);
        tell(b);
    } else {
        for (int k = 1, used = 1; used; k++) {
            used = 0;
            snprintf(r.name, sizeof(r.name), "RUN %d", k);
            for (int i = 0; i < c.k.n; i++) used |= !strcmp(c.k.run[i].name, r.name);
        }
        c.sel = c.k.n;
        c.k.run[c.k.n++] = r;
        if (c.k.base < 0) c.k.base = c.sel;
    }
    c.taking = -2;
    c.dirty = true;
}
/* Every reading comes through here. */
static void cmp_reading(void)
{
    const uint32_t now = lap_millis();
    const cmp_how_t h = how_now();
    if (memcmp(&h, &c.how, sizeof(h)) || now - c.at_ms > 3000 || !c.live.n) {
        if (c.taking > -2 && memcmp(&h, &c.how, sizeof(h))) { c.taking = -2; tell("STOPPED: THE TUNING CHANGED"); }
        c.how = h; c.live_ms = now;
        cmp_begin(&c.live, 5);
    }
    c.at_ms = now;
    if (c.live_ms == now) c.past_n = 0;                 /* another tuning, another line */
    float snr, sig, noise;
    cmp_levels(&s.r, s.chan_bw, &snr, &sig, &noise);
    memmove(c.past, c.past + 1, (PAST - 1) * sizeof(float));
    c.past[PAST - 1] = snr;
    if (c.past_n < PAST) c.past_n++;
    cmp_feed(&c.live, &s.r, s.chan_bw, s.spec, now, 0.12f);
    cmp_end(&c.live, &c.now);
    c.now.how = h;
    c.now.secs = (uint16_t)lap_ab_blocks(&c.live.snr);
    if (c.taking > -2) {
        cmp_feed(&c.take, &s.r, s.chan_bw, s.spec, now, 0);
        if (lap_ab_blocks(&c.take.snr) >= CMP_SECS) taken();
    }
}
static void set_how(const cmp_how_t *h)
{
    s.hz = h->hz; s.chan_bw = h->bw; s.chan_off = h->off;
    s.gain_tenths = h->gain == CMP_AUTO ? 0 : h->gain;
}
/* The picked run was taken with another tuning or channel than the one now. */
static bool fits_not(void)
{
    if (c.sel < 0 || c.sel >= c.k.n) return false;
    const cmp_how_t *h = &c.k.run[c.sel].how;
    return h->hz != s.hz || h->bw != s.chan_bw || h->off != s.chan_off;
}
static bool now_ok(void) { return c.live.n > 0 && (s.hold || lap_millis() - c.at_ms < 3000); }

static const char *num(char *b, size_t n, float v) { snprintf(b, n, "%+.1f", v); return b; }
static void line(int y, uint8_t attr, const char *t) { lap_put_str(1, y, t, attr); }
static void bar(int y, int w, uint8_t ink, uint8_t ground, const char *t)
{
    lap_fill(0, y, w, 1, ' ', LAP_ATTR(ink, ground));
    lap_put_str(1, y, t, LAP_ATTR(ink, ground));
}
/* The answer in a filled row, why in the next, the numbers in the third. */
static void cmp_answer(int y, int w)
{
    char t[96], a[12], b[12];
    if (c.taking > -2) {
        const int left = CMP_SECS - lap_ab_blocks(&c.take.snr);
        if (c.taking < 0) snprintf(t, sizeof(t), "MEASURING, %d s", left);
        else snprintf(t, sizeof(t), "MEASURING %s AGAIN, %d s", c.k.run[c.taking].name, left);
        bar(y, w, LAP_BLACK, LAP_CYAN, t);
        lap_ui_meter(1, y + 1, w - 2, (float)(CMP_SECS - left) / CMP_SECS, LAP_CYAN | LAP_BRIGHT);
        const float e = lap_ab_error(&c.take.snr);
        if (e < LAP_AB_OPEN) snprintf(t, sizeof(t), "SNR %.1f +-%.1f dB", lap_ab_mean(&c.take.snr), e);
        else snprintf(t, sizeof(t), "SNR %.1f dB", lap_ab_mean(&c.take.snr));
        line(y + 2, LAP_UI_TEXT, t);
        return;
    }
    const cmp_run_t *q = c.sel >= 0 ? &c.k.run[c.sel] : &c.now, *m = c.k.base >= 0 ? &c.k.run[c.k.base] : NULL;
    const char *name = c.sel >= 0 ? q->name : "NOW";
    if (c.sel < 0 && !now_ok()) {
        bar(y, w, LAP_WHITE | LAP_BRIGHT, LAP_RED, "NOT MEASURING");
        line(y + 1, LAP_UI_WARN, s.why[0] ? s.why : s.h > 0 ? "waiting for the first reading" : "looking for a radio");
        return;
    }
    if (q->clip > 0.1f) {
        snprintf(t, sizeof(t), "%s IS OVERLOADED, %.1f %% CLIPPED", name, q->clip);
        bar(y, w, LAP_WHITE | LAP_BRIGHT, LAP_RED, t);
        line(y + 1, LAP_UI_TEXT, "less gain in OPTIONS, then the numbers count");
        return;
    }
    if (q->snr < 0 && (!m || q == m || m->snr < 0)) {
        snprintf(t, sizeof(t), "%s: NOTHING IN THE CHANNEL", name);
        bar(y, w, LAP_WHITE | LAP_BRIGHT, LAP_BLUE, t);
        if (c.sel < 0 && s.r.carrier) {
            snprintf(t, sizeof(t), "strongest: %.4f MHz, %.0f dB over the floor", (s.r_center + (double)s.r.peak_offset_hz) / 1e6, s.r.snr_db);
            line(y + 1, LAP_UI_TEXT, t);
        }
        snprintf(t, sizeof(t), "noise %.1f dBFS in %.1f kHz, measured %u s", q->noise, q->how.bw / 1e3, q->secs);
        line(y + 2, LAP_UI_TEXT, t);
        return;
    }
    if (!m || q == m) {
        snprintf(t, sizeof(t), "%s: %.1f dB OVER THE NOISE", name, q->snr);
        bar(y, w, LAP_WHITE | LAP_BRIGHT, LAP_BLUE, t);
        snprintf(t, sizeof(t), "signal %.1f, noise %.1f dBFS in %.1f kHz", q->sig, q->noise, q->how.bw / 1e3);
        line(y + 1, LAP_UI_TEXT, t);
        const int n = q->snr_err < LAP_AB_OPEN ? snprintf(t, sizeof(t), "+-%.1f dB, measured %u s", q->snr_err, q->secs) : snprintf(t, sizeof(t), "measured %u s", q->secs);
        if (q->times) snprintf(t + n, sizeof(t) - (size_t)n, ", again %ux: off %+.1f", q->times, q->drift);
        line(y + 2, LAP_UI_TEXT, t);
        return;
    }
    const char *no = cmp_fits(&m->how, &q->how);
    if (no) {
        snprintf(t, sizeof(t), "NOT COMPARED: %s", no);
        bar(y, w, LAP_BLACK, LAP_YELLOW, t);
        snprintf(t, sizeof(t), "%s: %.4f MHz, %.1f kHz, %s", m->name, m->how.hz / 1e6, m->how.bw / 1e3, m->how.radio);
        line(y + 1, LAP_UI_TEXT, t);
        return;
    }
    const cmp_two_t d = cmp_two(m, q);
    static const uint8_t GROUND[4] = { LAP_YELLOW, LAP_BLUE, LAP_GREEN, LAP_RED };
    const float by = fabsf(d.snr.diff);
    switch (d.snr.verdict) {
    case LAP_AB_MORE: case LAP_AB_LESS: {
        const char *than = d.snr.verdict == LAP_AB_MORE ? "BETTER THAN" : "WORSE THAN";
        if (snprintf(t, sizeof(t), "%s IS %.1f dB %s %s", name, by, than, m->name) > w - 2) snprintf(t, sizeof(t), "%.1f dB %s %s", by, than, m->name);
        break; }
    case LAP_AB_SAME: snprintf(t, sizeof(t), "%s: THE SAME AS %s", name, m->name); break;
    default:
        if (d.snr.error >= LAP_AB_OPEN) snprintf(t, sizeof(t), "%s AGAINST %s: %d s", name, m->name, 3 - (int)q->secs);
        else snprintf(t, sizeof(t), "NO DIFFERENCE TO BE SEEN TO %s", m->name);
    }
    bar(y, w, d.snr.verdict == LAP_AB_UNSURE ? LAP_BLACK : d.snr.verdict == LAP_AB_MORE ? LAP_BLACK : LAP_WHITE | LAP_BRIGHT, GROUND[d.snr.verdict], t);
    if (d.snr.error >= LAP_AB_OPEN) return;
    const char *why = d.levels || d.snr.verdict == LAP_AB_UNSURE ? cmp_why(&d) : "signal and noise apart need a fixed gain";
    line(y + 1, LAP_UI_TEXT, why);
    int n = snprintf(t, sizeof(t), "SNR %s +-%.1f dB", num(a, sizeof(a), d.snr.diff), d.snr.error);
    if (d.levels) n += snprintf(t + n, sizeof(t) - (size_t)n, ", signal %s, noise %s", num(a, sizeof(a), d.sig.diff), num(b, sizeof(b), d.noise.diff));
    line(y + 2, LAP_UI_TEXT, t);
    snprintf(t, sizeof(t), "%u s against %u s", q->secs, m->secs);
    if (n + 2 + (int)strlen(t) <= w - 2) lap_put_str(1 + n + 2, y + 2, t, LAP_UI_DIM);
    else if ((int)(strlen(why) + strlen(t)) + 4 <= w) lap_put_str(w - 1 - (int)strlen(t), y + 1, t, LAP_UI_DIM);
}

/* Both spectra over each other, and what is left when one is taken from the other. */
static void cmp_traces(int x, int y, int w, int h)
{
    const cmp_run_t *q = c.sel >= 0 ? &c.k.run[c.sel] : &c.now, *m = c.k.base >= 0 ? &c.k.run[c.k.base] : NULL;
    const bool have = c.sel >= 0 || now_ok();
    if (m && (m == q || (have && cmp_fits(&m->how, &q->how)))) m = NULL;
    if (!have && !m) return;
    const bool levels = m && have && m->how.gain != CMP_AUTO && m->how.gain == q->how.gain;
    /* with automatic gain each is drawn over its own noise */
    const float ma = m && !levels && have ? m->noise : 0, qa = m && !levels && have ? q->noise : 0;
    static float va[CMP_COLS], vb[CMP_COLS];
    float lo = 1e9f, hi = -1e9f;
    for (int i = 0; i < CMP_COLS; i++) {
        va[i] = m ? m->spec[i] / 10.0f - ma : NAN; vb[i] = have ? q->spec[i] / 10.0f - qa : NAN;
        if (m) { if (va[i] < lo) lo = va[i]; if (va[i] > hi) hi = va[i]; }
        if (have) { if (vb[i] < lo) lo = vb[i]; if (vb[i] > hi) hi = vb[i]; }
    }
    lo = floorf(lo / 10) * 10; hi = ceilf((hi + 1) / 10) * 10;
    if (hi - lo < 20) hi = lo + 20;
    const cmp_how_t *f = have ? &q->how : &m->how;
    const int dh = m && have && h >= 11 ? h >= 18 ? h / 3 : 4 : 0, sh = h - dh - 2, px = x + 5, pw = w - 5;
    char t[40];
    if (sh < 3) return;
    /* names in the colour of their line */
    int lx = x;
    if (m) { snprintf(t, sizeof(t), "-- %s  ", m->name); lap_put_str(lx, y, t, HI(LAP_BLUE)); lx += (int)strlen(t); }
    if (have) { snprintf(t, sizeof(t), "-- %s", c.sel >= 0 ? q->name : "NOW"); lap_put_str(lx, y, t, HI(LAP_YELLOW)); lx += (int)strlen(t); }
    if (levels || !m || !have) { if (lx + 6 <= x + w) lap_put_str(x + w - 4, y, "dBFS", LAP_UI_DIM); }
    else if (lx + 20 <= x + w) lap_put_str(x + w - 17, y, "dB over the noise", LAP_UI_DIM);
    const float rate = (float)(f->rate ? f->rate : 1), ca = ((float)f->off - f->bw / 2.0f) / rate * CMP_COLS + CMP_COLS / 2, cb = ((float)f->off + f->bw / 2.0f) / rate * CMP_COLS + CMP_COLS / 2;
    if (lap_plot_begin(&plot, px, y + 1, pw, sh, 0, CMP_COLS - 1, lo, hi)) {
        const float step = hi - lo > 40 && sh < 10 ? 20 : 10;
        lap_plot_grid(&plot, 0, step, LAP_UI_FAINT);
        lap_plot_line(&plot, ca, lo, ca, hi, 3, A(LAP_CYAN)); lap_plot_line(&plot, cb, lo, cb, hi, 3, A(LAP_CYAN));
        if (m) lap_plot_trace(&plot, va, CMP_COLS, HI(LAP_BLUE));
        if (have) lap_plot_trace(&plot, vb, CMP_COLS, HI(LAP_YELLOW));
        lap_plot_flush(&plot);
        snprintf(t, sizeof(t), "%4.0f", hi); lap_put_str(x, y + 1, t, LAP_UI_DIM);
        snprintf(t, sizeof(t), "%4.0f", lo); lap_put_str(x, y + sh, t, LAP_UI_DIM);
    }
    int at = y + 1 + sh;
    if (dh) {
        float up = 0, down = 0;                         /* 0 stays in the picture, the rest is as wide as it must be */
        for (int i = 0; i < CMP_COLS; i++) { va[i] = vb[i] - va[i]; if (va[i] > up) up = va[i]; if (va[i] < down) down = va[i]; }
        up = ceilf((up + 0.5f) / 5) * 5; down = floorf((down - 0.5f) / 5) * 5;
        if (lap_plot_begin(&plot, px, at, pw, dh, 0, CMP_COLS - 1, down, up)) {
            for (int d = 0; d < pw * 2; d++) {
                const float v = va[d * CMP_COLS / (pw * 2)], vx = (float)d * (CMP_COLS - 1) / (float)(pw * 2 - 1);
                lap_plot_column(&plot, vx, 0, v, v > 0 ? HI(LAP_GREEN) : HI(LAP_RED));
            }
            lap_plot_line(&plot, 0, 0, CMP_COLS - 1, 0, 1, LAP_UI_DIM);
            lap_plot_flush(&plot);
            snprintf(t, sizeof(t), "%+4.0f", up); lap_put_str(x, at, t, HI(LAP_GREEN));
            snprintf(t, sizeof(t), "%+4.0f", down); lap_put_str(x, at + dh - 1, t, HI(LAP_RED));
            if (dh > 4) lap_put_str(x, at + dh / 2, "dB", LAP_UI_DIM);
        }
        at += dh;
    }
    snprintf(t, sizeof(t), "-%.0fk", rate / 2e3); lap_put_str(px, at, t, LAP_UI_DIM);
    snprintf(t, sizeof(t), "+%.0fk", rate / 2e3); lap_put_str(px + pw - (int)strlen(t), at, t, LAP_UI_DIM);
    snprintf(t, sizeof(t), "%.4f MHz", f->hz / 1e6); lap_put_str(px + (pw - (int)strlen(t)) / 2, at, t, LAP_UI_TEXT);
}

/* The signal now and every run, the best on top: how long its bar is, and how far from the base. */
static void cmp_table(int x, int y, int w, int h)
{
    c.row0 = y; c.rows = 0; c.col0 = x;
    if (h < 2) return;
    char t[48];
    lap_hline(x, y, w, '=', LAP_ATTR(LAP_UI_FRAME, LAP_BLACK));
    snprintf(t, sizeof(t), c.k.n == 1 ? " 1 RUN " : " %d RUNS ", c.k.n);
    lap_put_str(x + 2, y, t, LAP_UI_TEXT);
    lap_put_str(x + w - 11, y, " SNR, dB ", LAP_UI_TEXT);
    const cmp_run_t *m = c.k.base >= 0 ? &c.k.run[c.k.base] : NULL;
    float most = 30;
    for (int i = 0; i < c.k.n; i++) if (c.k.run[i].snr > most) most = c.k.run[i].snr;
    if (now_ok() && c.now.snr > most) most = c.now.snr;
    const int two = h - 1 >= 2 * (c.k.n + 1) ? 2 : 1, fit = (h - 1) / two;
    int at = 0;
    for (int k = 0; k < c.k.n; k++) if (c.order[k] == c.sel) at = k + 1;
    const int top = at < fit ? 0 : at - fit + 1;
    c.rows = two; c.top = top;
    for (int k = top; k <= c.k.n && k - top < fit; k++) {
        const int i = k ? c.order[k - 1] : -1, ry = y + 1 + (k - top) * two;
        const cmp_run_t *q = i >= 0 ? &c.k.run[i] : &c.now;
        const bool on = i == c.sel, ok = i >= 0 || now_ok();
        const char *no = m && ok ? cmp_fits(&m->how, &q->how) : NULL;
        const uint8_t bg = LAP_ATTR(LAP_BLACK, LAP_YELLOW);
        if (on) lap_fill(x, ry, w, 1, ' ', bg);
        lap_put_str(x + 1, ry, i >= 0 ? q->name : "NOW", on ? bg : i < 0 ? HI(LAP_YELLOW) : no ? LAP_UI_DIM : LAP_UI_TEXT);
        if (!ok) { lap_put_str(x + 17, ry, "not measuring", on ? bg : LAP_UI_DIM); continue; }
        if (no) { snprintf(t, sizeof(t), "%.4f MHz", q->how.hz / 1e6); lap_put_str(x + 17, ry, t, on ? bg : LAP_UI_DIM); }
        else if (w >= 40) lap_ui_meter(x + 17, ry, w - 17 - 14, q->snr > 0 ? q->snr / most : 0, q == m ? LAP_BLUE | LAP_BRIGHT : i < 0 ? LAP_YELLOW | LAP_BRIGHT : LAP_CYAN);
        snprintf(t, sizeof(t), "%5.1f", q->snr);
        lap_put_str(x + w - 13, ry, t, on ? bg : LAP_UI_TEXT);
        uint8_t hue = LAP_UI_TEXT;
        if (q == m) snprintf(t, sizeof(t), "BASE");
        else if (!m || no) t[0] = 0;
        else {
            const cmp_two_t d = cmp_two(m, q);
            if (d.snr.verdict == LAP_AB_SAME) snprintf(t, sizeof(t), "same");
            else if (d.snr.verdict == LAP_AB_UNSURE) snprintf(t, sizeof(t), "?");
            else { snprintf(t, sizeof(t), "%+.1f", d.snr.diff); hue = d.snr.verdict == LAP_AB_MORE ? HI(LAP_GREEN) : HI(LAP_RED); }
        }
        lap_put_str(x + w - 1 - (int)strlen(t), ry, t, on ? bg : hue);
        if (two < 2) continue;
        int n;
        if (i < 0) n = snprintf(t, sizeof(t), "the last %u s", q->secs);
        else {
            n = snprintf(t, sizeof(t), "%u s", q->secs);
            char day[LAP_DAY_TEXT];
            if (q->date) n += snprintf(t + n, sizeof(t) - (size_t)n, ", %s %02u:%02u", lap_day_text(day, sizeof(day), q->date), q->time / 100, q->time % 100);
            if (q->times) n += snprintf(t + n, sizeof(t) - (size_t)n, ", again %+.1f", q->drift);
        }
        if (n < (int)sizeof(t) - 12 && q->how.gain != CMP_AUTO) snprintf(t + n, sizeof(t) - (size_t)n, ", gain %.0f", q->how.gain / 10.0);
        lap_put_str(x + 3, ry + 1, t, LAP_UI_DIM);
    }
}
/* The SNR of the last minute against the base: turn an antenna and watch it. */
static void cmp_past(int x, int y, int w, int h)
{
    const cmp_run_t *m = c.k.base >= 0 && !cmp_fits(&c.k.run[c.k.base].how, &c.how) ? &c.k.run[c.k.base] : NULL;
    if (h < 5 || c.past_n < 2) return;
    float lo = 1e9f, hi = -1e9f;
    static float v[PAST];
    for (int i = 0; i < PAST; i++) {
        v[i] = i >= PAST - c.past_n ? c.past[i] : NAN;
        if (i >= PAST - c.past_n) { if (v[i] < lo) lo = v[i]; if (v[i] > hi) hi = v[i]; }
    }
    if (m) { if (m->snr < lo) lo = m->snr; if (m->snr > hi) hi = m->snr; }
    lo = floorf((lo - 1) / 5) * 5; hi = ceilf((hi + 1) / 5) * 5;
    char t[40];
    lap_put_str(x, y, "-- SNR NOW", HI(LAP_YELLOW));
    if (m) { snprintf(t, sizeof(t), "-- %s", m->name); lap_put_str(x + 12, y, t, HI(LAP_BLUE)); }
    lap_put_str(x + w - 2, y, "dB", LAP_UI_DIM);
    if (!lap_plot_begin(&plot, x + 5, y + 1, w - 5, h - 2, 0, PAST - 1, lo, hi)) return;
    lap_plot_grid(&plot, 0, hi - lo > 20 ? 10 : 5, LAP_UI_FAINT);
    if (m) lap_plot_line(&plot, 0, m->snr, PAST - 1, m->snr, 1, HI(LAP_BLUE));
    lap_plot_trace(&plot, v, PAST, HI(LAP_YELLOW));
    lap_plot_flush(&plot);
    snprintf(t, sizeof(t), "%4.0f", hi); lap_put_str(x, y + 1, t, LAP_UI_DIM);
    snprintf(t, sizeof(t), "%4.0f", lo); lap_put_str(x, y + h - 2, t, LAP_UI_DIM);
    lap_put_str(x + 5, y + h - 1, "-1 min", LAP_UI_DIM);
    lap_put_str(x + w - 3, y + h - 1, "now", LAP_UI_TEXT);
}
static void cmp_draw(int y, int W, int H)
{
    sort_runs();
    if (c.name_h > 0) {
        char n[16] = "";
        const int r = lap_dialog_poll(c.name_h, n, sizeof(n), NULL);
        if (r) c.name_h = 0;
        if (r == 1 && n[0] && c.name_of < c.k.n) { snprintf(c.k.run[c.name_of].name, sizeof(n), "%s", n); c.dirty = true; }
    }
    if (c.say[0] && lap_millis() - c.say_ms < 5000 && c.taking < -1) bar(y, W, LAP_BLACK, LAP_CYAN, c.say);
    else cmp_answer(y, W);
    y += 3;
    const int h = H - y;
    if (W >= 90) {
        const int tw = W * 11 / 20;
        cmp_traces(0, y, tw, h);
        /* the table in its own half */
        const int tx = tw + 1;
        int th = 1 + 2 * (c.k.n + 1), ph = h - th;
        if (ph < 6) ph = 0; else if (ph > 10) ph = 10;
        cmp_table(tx, y, W - tx, h - ph);
        if (ph) cmp_past(tx, H - ph, W - tx, ph);
        return;
    }
    int want = 1 + 2 * (c.k.n + 1), th = h - want;      /* the table gets what it needs, the picture at least half */
    if (th < h * 11 / 20) th = h * 11 / 20;
    const int ph = h >= 36 ? 10 : 0;
    cmp_traces(0, y, W, th - ph);
    if (ph) cmp_past(0, y + th - ph, W, ph);
    cmp_table(0, y + th, W, h - th);
}
static void cmp_page(bool on) { c.page = on; }
static bool cmp_key(char ch)
{
    const bool run = c.sel >= 0 && c.sel < c.k.n;
    switch (ch) {
    case 'a':
        if (c.taking > -2) { c.taking = -2; tell("STOPPED"); return true; }
        if (!fits_not() && (!now_ok() || s.hold)) return true;
        if (run) {
            const cmp_how_t *h = &c.k.run[c.sel].how;
            if (cmp_fits(h, &c.how)) { set_how(h); s.hold = false; open_rx(); c.sel = -1; return true; }    /* the key says TUNE TO IT */
        } else if (c.k.n >= CMP_RUNS) { tell("12 RUNS KEPT: DELETE ONE FIRST"); return true; }
        c.taking = run ? c.sel : -1;
        cmp_begin(&c.take, CMP_SECS);
        c.say[0] = 0;
        return true;
    case 'b': if (run) { c.k.base = c.sel; c.dirty = true; } return true;
    case 'm': if (run && c.name_h <= 0) { c.name_of = c.sel; c.name_h = lap_text_input("WHAT WAS IT?", c.k.run[c.sel].name, 15, 0); } return true;
    case 'x':
        if (!run) return true;
        if (c.name_h > 0) { lap_dialog_cancel(c.name_h); c.name_h = 0; }
        c.taking = -2;
        memmove(&c.k.run[c.sel], &c.k.run[c.sel + 1], (size_t)(c.k.n - 1 - c.sel) * sizeof(cmp_run_t));
        c.k.n--;
        if (c.k.base == c.sel) c.k.base = c.k.n ? 0 : -1; else if (c.k.base > c.sel) c.k.base--;
        c.sel = -1; c.dirty = true;
        return true;
    default: return false;
    }
}
static bool cmp_move(int by)
{
    int at = 0;
    for (int k = 0; k < c.k.n; k++) if (c.order[k] == c.sel) at = k + 1;
    at += by;
    if (at >= 0 && at <= c.k.n) c.sel = at ? c.order[at - 1] : -1;
    return true;
}
static bool cmp_tap(int col, int row)
{
    if (!c.rows || row <= c.row0 || col < c.col0) return false;
    const int k = c.top + (row - c.row0 - 1) / c.rows;
    if (k > c.k.n) return false;
    c.sel = k ? c.order[k - 1] : -1;
    return true;
}

static void draw_keys(int y, int h)
{
    if (c.page) {
        const bool run = c.sel >= 0;
        s.keys[0] = (lap_btn_t){ c.taking > -2 ? "STOP" : "TAKE", c.taking > -2 ? NULL : run ? "AGAIN" : "10 s", 'a', c.taking > -2, !now_ok() || s.hold, false };
        if (c.taking < -1 && fits_not()) s.keys[0] = (lap_btn_t){ "TUNE", "TO IT", 'a', false, false, false };
        s.keys[1] = (lap_btn_t){ "BASE", NULL, 'b', run && c.sel == c.k.base, !run, false };
        s.keys[2] = (lap_btn_t){ "NAME", NULL, 'm', false, !run, false };
        s.keys[3] = (lap_btn_t){ "DELETE", NULL, 'x', false, !run, false };
        lap_ui_keys(0, y, lap_cols(), h, s.keys, 4, -1);
        return;
    }
    const lap_radio_info_t *r = s.src >= 0 && s.src < s.nradios ? &s.radios[s.src] : NULL;
    snprintf(s.key_text[0], sizeof(s.key_text[0]), "%s", r ? r->name : "ANY");
    snprintf(s.key_text[1], sizeof(s.key_text[1]), "%.4f", s.hz / 1e6);
    snprintf(s.key_text[2], sizeof(s.key_text[2]), "%.1fk", s.chan_bw / 1e3);
    s.keys[0] = (lap_btn_t){ "SOURCE", s.key_text[0], 'r', false, false, false };
    s.keys[1] = (lap_btn_t){ "TUNE", s.key_text[1], 't', false, false, false };
    s.keys[2] = (lap_btn_t){ "CHANNEL", s.key_text[2], 'c', false, false, false };
    s.keys[3] = (lap_btn_t)LAP_BTN_OPTIONS;
    lap_ui_keys(0, y, lap_cols(), h, s.keys, 4, -1);
}

static void centre(int x, int w, int y, const char *t, uint8_t attr)
{
    const int n = (int)strlen(t);
    lap_put_str(x + (w - n > 0 ? (w - n) / 2 : 0), y, t, attr);
}

/* Before the first reading: the bench analyser itself, its screen an empty
   graticule with what it is doing written on it, its RUN lamp lit only
   while the radio really streams. */
static void draw_notice(int y, int H)
{
    const int W = lap_cols();
    const char *a = s.why[0] ? s.why : s.h > 0 ? "measuring..." : "looking for a radio";
    const char *b = W < 48 ? "SOURCE picks another radio" : "SOURCE picks the radio; RF LAB tunes it to TUNE";
    const int cw = W - 4 < 46 ? W - 4 : 46, ch = 12;
    if (cw < 30 || H - y < ch + 4) {
        centre(0, W, y + 2, "RF LAB", HI(LAP_YELLOW));
        centre(0, W, y + 4, a, LAP_UI_TEXT);
        centre(0, W, y + 6, b, A(LAP_CYAN));
        return;
    }
    const int cx = (W - cw) / 2, cy = y + (H - y - ch - 4) / 3;
    const bool live = s.h > 0 && s.st.state == LAP_RX_RUNNING;
    lap_box(cx, cy, cw, ch, " RF LAB ", A(LAP_CYAN));
    /* the screen */
    const int sx = cx + 2, sy = cy + 1, sw = cw - 14, sh = ch - 3;
    lap_box(sx, sy, sw, sh, "", A(LAP_BLUE));
    for (int r = 1; r < sh - 1; ++r)
        for (int k = 1; k < sw - 1; ++k)
            if (k % 5 == 0 || r == sh / 2) lap_put_cell(sx + k, sy + r, k % 5 == 0 && r == sh / 2 ? '+' : k % 5 == 0 ? ':' : '.', LAP_UI_FAINT);
    /* The screen says the state; why it is not measuring, which is longer
       than the screen, goes under the instrument in full. */
    char t[72];
    snprintf(t, sizeof(t), " %s ", s.why[0] ? "NOT MEASURING" : a);
    centre(sx + 1, sw - 2, sy + sh / 2 - 1, t, s.why[0] ? LAP_UI_WARN : LAP_UI_TEXT);
    snprintf(t, sizeof(t), " %.4f MHz ", s.hz / 1e6);
    centre(sx + 1, sw - 2, sy + sh / 2 + 1, t, HI(LAP_YELLOW));
    /* the front panel: knobs, keys, the RUN lamp and the input */
    const int fx = cx + cw - 11;
    lap_put_str(fx, sy, ".-.  .-.", LAP_UI_DIM);
    lap_put_str(fx, sy + 1, "(o)  (o)", HI(LAP_YELLOW));
    lap_put_str(fx, sy + 2, "'-'  '-'", LAP_UI_DIM);
    lap_put_str(fx, sy + 3, "TUNE CHAN", LAP_UI_FAINT);
    lap_put_str(fx, sy + 5, "[==] [==]", LAP_UI_DIM);
    lap_put_cell(fx, sy + 7, live ? '*' : 'o', live ? LAP_UI_LIVE : LAP_UI_FAINT);
    lap_put_str(fx + 2, sy + 7, live ? "RUN" : "RUN", live ? LAP_UI_LIVE : LAP_UI_FAINT);
    lap_put_str(sx, cy + ch - 2, "IN (@)", A(LAP_CYAN));
    lap_put_str(sx + 8, cy + ch - 2, "I/Q  16384 pairs a reading", LAP_UI_FAINT);
    if (s.why[0]) centre(0, W, cy + ch + 1, s.why, LAP_UI_WARN);
    centre(0, W, cy + ch + (s.why[0] ? 2 : 1), b, A(LAP_CYAN));
}

static void generator(void)
{
    if(c.taking < -1){close_rx();burst_open(true);}
    else tell("Finish the reading first");
}
static void draw(void)
{
    if(burst.active){burst_draw();return;}
    lap_clear(LAP_UI_DIM);
    if (!s.cap || !s.scratch || !s.lab) {
        lap_put_str(1, 1, "RF LAB: no memory", HI(LAP_RED));
        return;
    }
    if (!s.nradios || !(lap_frame() % 25)) {
        const int n = lap_radio_list(s.radios, LAP_RADIOS_MAX);
        if (n >= 0) s.nradios = n;
    }
    if (!s.hold) {
        if (s.h <= 0 && !(lap_frame() % 25)) open_rx();   /* none fitted says so */
        if (s.h > 0 && s.st.state < 0) {
            lap_rx_why(s.why, sizeof(s.why), s.st.state, s.radio);
            close_rx();
        }
        pump();
    }

    if (c.dirty && c.name_h <= 0) keep();
    if (c.taking > -2 && !now_ok()) { c.taking = -2; tell("STOPPED: NO READINGS"); }
    const int W = lap_cols(), kh = lap_ui_keys_rows(4), H = lap_rows() - kh;
    int y = 4;
    const lap_btn_t tabs[] = { { .label = "COMPARE" }, { .label = "READINGS" } };
    lap_ui_tabs(0, y, tabs, 2, c.page ? 0 : 1, LAP_YELLOW);
    draw_keys(H, kh);
    if (c.page && (s.have || c.k.n)) { cmp_draw(y, W, H); return; }
    if (!s.have) { draw_notice(y, H); return; }
    draw_rail(1, y, W - 2);
    if (W < 60 && H - y < 26) {
        draw_trace(0, y + 2, W, H - y - 8);
        draw_readings_small(1, H - 6, W - 2);
        return;
    }
    y += 3;
    const int bh = H - y;
    if (W >= 90) {
        const int tw = W * 3 / 5;
        draw_trace(0, y, tw, bh);
        const int sx = tw + 2, sw = W - tw - 3;
        const int used = draw_snr(sx, y);
        draw_ellipse(sx + used + 2, y, sw - used - 2, 5);
        draw_readings(sx, y + 6, sw);
    } else {
        int th = bh * 9 / 20;
        if (th < 10) th = 10;
        draw_trace(0, y, W, th);
        const int ly = y + th + 1;
        const int used = draw_snr(1, ly);
        draw_ellipse(1 + used + 3, ly, W - 2 - used - 3, 5);
        const int ry = ly + 6, end = draw_readings(1, ry, W - 2);
        if (H - (end + 1) >= 5) draw_history(0, end + 1, W, H - (end + 1));
    }
}

/* ---- input ------------------------------------------------------------- */

static bool key(lap_key_t k, char ch)
{
    if(burst.active)return burst_action(k==LAP_KEY_BACK?'b':k==LAP_KEY_CHAR?(char)(ch|32):0);
    if(k==LAP_KEY_CHAR && (ch|32)=='g'){generator();return true;}
    if (c.page && k == LAP_KEY_UP) return cmp_move(-1);
    if (c.page && k == LAP_KEY_DOWN) return cmp_move(1);
    if (k != LAP_KEY_CHAR) return false;
    if ((ch | 0x20) == 'v') { cmp_page(!c.page); return true; }
    if (c.page && cmp_key((char)(ch | 0x20))) return true;
    switch (ch | 0x20) {
    case 'r': choose_source(); return true;
    case 't': lap_numpad_open("TUNE", "MHz", s.hz / 1e6, tuned); return true;
    case 'c': lap_numpad_open("CHANNEL WIDTH", "kHz", s.chan_bw / 1e3, chan_set); return true;
    case 'h':
        hold(!s.hold);
        return true;
    case 'o': lap_options_open(&OPTIONS); return true;
    default: return false;
    }
}

static bool touch(int col, int row)
{
    if(burst.active)return burst_touch(col,row);
    const int i = lap_ui_key_hit(col, row);
    if (i >= 0) return key(LAP_KEY_CHAR, s.keys[i].key);
    if (row >= 0 && row < 4) {
        int page = lap_ui_tab_hit(col, lap_cols(), 2);
        if (page >= 0 && c.page != (page == 0)) cmp_page(!c.page);
        return page >= 0;
    }
    if (c.page && cmp_tap(col, row)) return true;
    return false;
}

static void enter(void)
{
    memset(&s, 0, sizeof(s));
    s.src = -1;
    s.radio = -1;
    s.hz = 162400000u;
    s.chan_bw = 12500;
    s.cap = malloc(CAP_PAIRS * 4);
    s.scratch = malloc(READ_PAIRS * 4);
    s.lab = malloc(sizeof(*s.lab));
    if (s.lab) rflab_init(s.lab);
    memset(&c, 0, sizeof(c));
    c.page = true; c.sel = -1; c.taking = -2; c.job = -1;
    fetch();
    if (c.k.last.hz >= 1000000u && c.k.last.hz <= 6000000000ull && c.k.last.bw >= 100 && c.k.last.bw <= 2000000) set_how(&c.k.last);
}

static void leave(void)
{
    burst_leave();
    if (c.dirty || c.k.last.hz != s.hz || c.k.last.bw != s.chan_bw || c.k.last.off != s.chan_off ||
        c.k.last.gain != (s.gain_tenths ? s.gain_tenths : CMP_AUTO)) keep();
    close_rx();                      /* the board would do it anyway */
    free(s.cap); free(s.scratch); free(s.lab);
    memset(&s, 0, sizeof(s));
}

LAP_APP(.id = "rflab", .name = "RF LAB", .sub = "which is better?", .version = "3.0.2",
        .author = "LakeShark", .icon = LAP_ICON_WAVE, .color = LAP_YELLOW, .flags = LAP_CAP_RADIO_RX | LAP_CAP_RADIO_TX,
        .icon_art = { " .------. ", " | /\\/\\ | ", " |/    \\| ", " '------' ", "  RF LAB  ", "          " },
        .enter = enter, .leave = leave, .draw = draw, .key = key, .touch = touch);
