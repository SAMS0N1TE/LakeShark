/* MIX SCOPE: the keyboard's sub-GHz, 2.4 GHz and NFC radios at once.

   The sample for lap_mixrf_* (API 2.15). The shape every such app has:

     poll()   each frame: ask lap_mixrf_status who has each radio, start what
              the app wants and does not have yet, keep the reason it got
     draw()   read the newest samples out and draw them; a picture changes
              only when a sample's ms does
     leave()  lap_mixrf_stop, so the next screen finds the radios free

   Tap a radio for its full screen. Needs LAP_CAP_RADIO_RX, nothing more. */
#include "lakeshark_app.h"
#include "lakeshark_ui.h"
#include <stdio.h>
#include <string.h>

enum { SUB, GHZ24, NFC, RADIOS };
static const uint8_t MASK[RADIOS] = { LAP_MIXRF_SUBGHZ, LAP_MIXRF_24G, LAP_MIXRF_NFC };
static const char *const NAME[RADIOS] = { "SUB-GHZ", "2.4 GHZ", "NFC" };
static const uint8_t HUE[RADIOS] = { LAP_YELLOW, LAP_CYAN, LAP_MAGENTA };
/* Dark to hot, for levels and counts. */
static const uint8_t HEAT[8] = { LAP_BLUE, LAP_BLUE | LAP_BRIGHT, LAP_CYAN, LAP_GREEN, LAP_GREEN | LAP_BRIGHT,
                                 LAP_YELLOW | LAP_BRIGHT, LAP_RED | LAP_BRIGHT, LAP_WHITE | LAP_BRIGHT };
static const char INK[] = " .:-=+*#";
static const struct { const char *name; uint32_t first, step; } BAND[] = {
    { "433 MHz", 431920000, 62500 }, { "315 MHz", 313000000, 62500 },
    { "868 MHz", 866000000, 62500 }, { "915 MHz", 902000000, 412000 } };

static lap_mixrf_status_t st;
static int page = -1;                   /* -1 all three, or one radio's full screen */
static int band, answer[RADIOS];        /* the last start call's answer */
static bool alt[RADIOS], off[RADIOS];   /* the radio's other job; switched off */
static uint32_t listen_hz, tried;
static lap_mixrf_spectrum_t sweep;
#define PAST 40
static uint8_t past[PAST][LAP_MIXRF_BINS_MAX];   /* sweeps as 0..100, newest at past_at */
static int past_at;

/* ---- the radios ---- */

static int start(int r)
{
    if (r == SUB) {
        const lap_mixrf_profile_t narrow = { .bandwidth_khz = 102, .bitrate = 9600 };
        return alt[SUB] ? lap_mixrf_listen(listen_hz, true, NULL)
                        : lap_mixrf_sweep(BAND[band].first, BAND[band].step, LAP_MIXRF_BINS_MAX, &narrow);
    }
    if (r == GHZ24) return alt[GHZ24] ? lap_mixrf_packets(76, 0xe7e7e7, 8, true) : lap_mixrf_activity();
    return lap_mixrf_nfc(!alt[NFC]);
}
static void change(int r) { answer[r] = start(r); }

static int percent(int tenths) { const int v = (tenths / 10 + 110) * 100 / 70; return v < 0 ? 0 : v > 100 ? 100 : v; }

static void poll(void)
{
    lap_mixrf_status(&st, sizeof(st));
    if (lap_millis() - tried >= 500) {
        tried = lap_millis();
        for (int r = 0; r < RADIOS; r++) if (!off[r] && !(st.mine & MASK[r])) change(r);
    }
    lap_mixrf_spectrum_t s;
    if (lap_mixrf_spectrum(&s) > 0 && s.ms != sweep.ms) {
        sweep = s;
        past_at = (past_at + 1) % PAST;
        for (int i = 0; i < LAP_MIXRF_BINS_MAX; i++) past[past_at][i] = (uint8_t)(i < s.bins ? percent(s.level[i]) : 0);
    }
}
static int peak(void)
{
    int best = 0;
    for (int i = 1; i < sweep.bins; i++) if (sweep.level[i] > sweep.level[best]) best = i;
    return best;
}
/* What to say when the radio gives nothing. */
static const char *why(int r)
{
    static const char *const WHO[] = { "", "", "ANOTHER APP HAS IT", "MIXRF HAS IT", "REC HAS IT", "FIND HAS IT", "A TAG READER HAS IT" };
    if (off[r]) return "SWITCHED OFF";
    if (st.mine & MASK[r]) return NULL;
    if (answer[r] == LAP_RX_EBUSY) return st.owner[r] > LAP_MIXRF_MINE && st.owner[r] <= LAP_MIXRF_READER ? WHO[st.owner[r]] : "BUSY";
    if (answer[r] == LAP_RX_ENODEV) return st.present ? "THIS RADIO IS SILENT" : "NO KEYBOARD FOUND";
    return "LOOKING FOR THE KEYBOARD";
}

/* ---- drawing ---- */

static void say(int x, int y, uint8_t hue, const char *fmt, ...)
{
    char t[120];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(t, sizeof(t), fmt, ap);
    va_end(ap);
    lap_put_str(x, y, t, LAP_ATTR(hue, LAP_BLACK));
}
/* n values of 0..100 as columns of '|', three steps a cell, hot at the top. */
static void bars(int x, int y, int w, int h, const uint8_t *v, int n)
{
    for (int c = 0; c < w; c++) {
        int top = 0;
        for (int i = c * n / w; i == c * n / w || i < (c + 1) * n / w; i++) if (v[i] > top) top = v[i];
        const int k = top * 3 * h / 100;
        for (int r = 0; r < h; r++) {
            const int part = k - r * 3;
            lap_put_cell(x + c, y + h - 1 - r, part > 2 ? '|' : part > 1 ? ':' : part > 0 ? '.' : r ? ' ' : '_',
                         LAP_ATTR(part > 0 ? HEAT[r * 7 / (h > 1 ? h - 1 : 1)] : LAP_BLACK | LAP_BRIGHT, LAP_BLACK));
        }
    }
}
static void ink(int x, int y, int level)
{
    const int k = level * 7 / 100;
    if (k) lap_put_cell(x, y, INK[k], LAP_ATTR(HEAT[k], LAP_BLACK));
}

/* A burst as a square wave, folded to fit; a cell is its shortest pulse or,
   with room to spare, a part of it. */
static int units(int us, int unit) { const int n = ((us < 0 ? -us : us) + unit / 2) / unit; return n > 8 ? 8 : n; }
static void wave(int x, int y, int w, int h, const lap_mixrf_burst_t *b)
{
    int unit = 1 << 30, all = 0, zoom = 1, c = 0, row = 0;
    for (int i = 0; i < b->count; i++) { const int us = b->us[i] < 0 ? -b->us[i] : b->us[i]; if (us && us < unit) unit = us; }
    for (int i = 0; i < b->count; i++) all += units(b->us[i], unit);
    while (zoom < 4 && (all * (zoom + 1) / w + 1) * 3 <= h) zoom++;
    for (int i = 0; i < b->count; i++) {
        const bool high = b->us[i] > 0;
        for (int n = units(b->us[i], unit) * zoom; n > 0; n--, c++) {
            if (c == w) { c = 0; row += 3; }
            if (row + 1 >= h) return;
            lap_put_cell(x + c, y + row + !high, high ? '#' : '_', LAP_ATTR(high ? LAP_GREEN | LAP_BRIGHT : LAP_BLUE | LAP_BRIGHT, LAP_BLACK));
        }
    }
}

static void draw_sub(int x, int y, int w, int h)
{
    if (!alt[SUB]) {
        const int p = peak(), top = (h - 2) / 2;
        const uint32_t hz = sweep.first_hz + (uint32_t)p * sweep.step_hz;
        if (!sweep.bins) { say(x, y, LAP_WHITE, "first sweep..."); return; }
        say(x, y, HUE[SUB] | LAP_BRIGHT, "%u.%03u MHz", (unsigned)(hz / 1000000), (unsigned)(hz / 1000 % 1000));
        say(x + w - 8, y, LAP_GREEN | LAP_BRIGHT, "%4d dBm", sweep.level[p] / 10);
        bars(x, y + 1, w, top, past[past_at], sweep.bins);
        say(x, y + 1 + top, LAP_WHITE, "%u.%u", (unsigned)(sweep.first_hz / 1000000), (unsigned)(sweep.first_hz / 100000 % 10));
        const uint32_t last = sweep.first_hz + (sweep.bins - 1u) * sweep.step_hz;
        say(x + w - 5, y + 1 + top, LAP_WHITE, "%u.%u", (unsigned)(last / 1000000), (unsigned)(last / 100000 % 10));
        for (int r = 0; r < h - top - 2 && r < PAST; r++)
            for (int c = 0; c < w; c++) ink(x + c, y + top + 2 + r, past[(past_at + PAST - r) % PAST][c * sweep.bins / w]);
        return;
    }
    static uint8_t lv[LAP_MIXRF_LEVELS_MAX];
    static lap_mixrf_burst_t burst;
    lap_mixrf_level_t l;
    int now = INT16_MIN;
    for (int i = 0; i < LAP_MIXRF_LEVELS_MAX; i++) {      /* oldest at the left */
        const bool have = lap_mixrf_level((unsigned)i, &l) > 0;
        lv[LAP_MIXRF_LEVELS_MAX - 1 - i] = have ? (uint8_t)percent(l.level) : 0;
        if (!i && have) now = l.level;
    }
    say(x, y, HUE[SUB] | LAP_BRIGHT, "%u.%03u MHz", (unsigned)(listen_hz / 1000000), (unsigned)(listen_hz / 1000 % 1000));
    if (now > INT16_MIN) say(x + w - 8, y, LAP_GREEN | LAP_BRIGHT, "%4d dBm", now / 10);
    const int top = h / 2 - 2;
    bars(x, y + 1, w, top, lv, LAP_MIXRF_LEVELS_MAX);
    if (lap_mixrf_burst(&burst) > 0) {
        say(x, y + top + 2, LAP_WHITE | LAP_BRIGHT, "%u pulses, %u s ago", burst.total, (unsigned)((lap_millis() - burst.ms) / 1000));
        wave(x, y + top + 4, w, h - top - 4, &burst);
    } else say(x, y + top + 2, LAP_WHITE, "no pulses yet");
}

static void draw_24(int x, int y, int w, int h)
{
    if (alt[GHZ24]) {
        lap_mixrf_packet_t p;
        say(x, y, HUE[GHZ24] | LAP_BRIGHT, "2476 MHz  E7E7E7  8 bytes");
        if (lap_mixrf_packet(0, &p) <= 0) say(x, y + 2, LAP_WHITE, "no packets yet");
        const int gap = h > 2 + 3 * LAP_MIXRF_PACKETS_MAX ? 3 : 2;
        for (int i = 0, at_y = y + 2; i < LAP_MIXRF_PACKETS_MAX && at_y + 1 < y + h && lap_mixrf_packet((unsigned)i, &p) > 0; i++, at_y += gap) {
            char t[40];
            int n = 0;
            for (int b = 0; b < p.length && n < 36; b++) n += snprintf(t + n, sizeof(t) - (size_t)n, "%02X ", p.data[b]);
            say(x, at_y, LAP_WHITE, "%4us", (unsigned)((lap_millis() - p.ms) / 1000));
            say(x + 7, at_y, i ? LAP_GREEN : LAP_GREEN | LAP_BRIGHT, "%s", t);
            /* the same bytes as heat, a mark a nibble: a counter stands out */
            const int at = w > 80 ? x + 36 : x + 7, dy = w > 80 ? 0 : 1, wide = w > 80 ? 4 : 2;
            for (int b = 0; b < p.length * 2 * wide && at + b < x + w; b++)
                ink(at + b, at_y + dy, (p.data[b / wide / 2] >> (b / wide & 1 ? 0 : 4) & 15) * 100 / 15);
        }
        return;
    }
    static lap_mixrf_row_t row[LAP_MIXRF_ROWS_MAX];
    uint8_t busy[LAP_MIXRF_CHANNELS] = { 0 };
    int rows = 0;
    while (rows < LAP_MIXRF_ROWS_MAX && lap_mixrf_row((unsigned)rows, &row[rows]) > 0) rows++;
    if (!rows) { say(x, y, LAP_WHITE, "first row..."); return; }
    int best = 0;
    for (int c = 0; c < LAP_MIXRF_CHANNELS; c++) {
        int n = 0;
        for (int r = 0; r < rows; r++) n += row[r].hit[c];
        busy[c] = (uint8_t)(n * 100 / rows);
        if (busy[c] > busy[best]) best = c;
    }
    const int top = (h - 2) / 2;
    say(x, y, HUE[GHZ24] | LAP_BRIGHT, "%d MHz", 2400 + best);
    say(x + w - 9, y, LAP_GREEN | LAP_BRIGHT, "%3d%% busy", busy[best]);
    bars(x, y + 1, w, top, busy, LAP_MIXRF_CHANNELS);
    /* where Wi-Fi 1, 6 and 11 sit */
    for (int k = 0; k < 3; k++) say(x + (12 + 25 * k) * w / LAP_MIXRF_CHANNELS - 1, y + 1 + top, LAP_WHITE, "W%d", 1 + 5 * k);
    const int shown = h - top - 2 < rows ? h - top - 2 : rows;
    for (int r = 0; r < shown; r++)
        for (int c = 0; c < w; c++) ink(x + c, y + top + 2 + r, row[r].hit[c * LAP_MIXRF_CHANNELS / w] ? 100 - r * 80 / shown : 0);
}

static void draw_nfc(int x, int y, int w, int h)
{
    uint8_t lv[LAP_MIXRF_POINTS_MAX] = { 0 };
    lap_mixrf_nfc_point_t p;
    int n = 0;                                          /* one kind of point at a time */
    for (unsigned i = 0; i < LAP_MIXRF_POINTS_MAX && lap_mixrf_nfc_point(i, &p) > 0; i++)
        if (p.card == !alt[NFC] || st.field) lv[LAP_MIXRF_POINTS_MAX - 1 - n++] = (uint8_t)(p.card ? p.level * 100 / 15 : p.level * 100);
    const uint8_t hue = st.card ? LAP_GREEN | LAP_BRIGHT : st.field ? LAP_RED | LAP_BRIGHT : HUE[NFC];
    if (st.card) say(x, y, hue, "CARD  ATQA %04X", st.atqa);
    else say(x, y, hue, st.field ? "ANOTHER READER" : alt[NFC] ? "NO FIELD" : "NO CARD");
    say(x + w - 14, y, LAP_WHITE, "%6lu %7s", (unsigned long)(alt[NFC] ? st.field_arrivals : st.card_answers), alt[NFC] ? "seen" : "answers");
    /* the loop, and what lies on it; below, how strong each look was */
    const int strip = h / 4 < 3 ? 3 : h / 4, lh = h - strip - 1;
    for (int i = 0; i < 4 && lh - i * 2 > 4; i++) lap_box(x + i * 2, y + 1 + i, w - i * 4, lh - i * 2, NULL, LAP_ATTR(i & 1 ? hue : hue & 7, LAP_BLACK));
    const char *on = st.card ? "[ CARD ]" : st.field ? "((FIELD))" : NULL;
    if (on) say(x + (w - (int)strlen(on)) / 2, y + 1 + lh / 2, hue, "%s", on);
    bars(x, y + 1 + lh, w, strip, lv, LAP_MIXRF_POINTS_MAX);
}

static struct { int x, y, w, h; } box[RADIOS];
static void panel(int r, int x, int y, int w, int h)
{
    static void (*const DRAW[RADIOS])(int, int, int, int) = { draw_sub, draw_24, draw_nfc };
    box[r].x = x; box[r].y = y; box[r].w = w; box[r].h = h;
    const char *no = why(r);
    char t[24];
    snprintf(t, sizeof(t), " %s ", NAME[r]);
    lap_box(x, y, w, h, NULL, LAP_ATTR(HUE[r], LAP_BLACK));
    lap_put_str(x + 2, y, t, LAP_ATTR(LAP_BLACK, HUE[r]));
    lap_put_str(x + w - 9, y, no ? "  OFF  " : " LIVE  ", LAP_ATTR(LAP_BLACK, no ? LAP_RED : LAP_GREEN | LAP_BRIGHT));
    if (!no) { DRAW[r](x + 2, y + 1, w - 4, h - 2); return; }
    say(x + (w - (int)strlen(no)) / 2, y + h / 2 - 1, LAP_RED | LAP_BRIGHT, "%s", no);
    if (st.text[0] && !off[r]) say(x + 2, y + h / 2 + 1, LAP_WHITE, "%.*s", w - 4, st.text);
}

static void draw(void)
{
    poll();
    const int W = lap_cols(), H = lap_rows();
    lap_clear(LAP_ATTR(LAP_WHITE, LAP_BLACK));
    lap_btn_t k[4] = { { "BACK", "ALL 3", 'b', false, false, false } };
    if (page < 0) for (int r = 0; r < RADIOS; r++) k[r] = (lap_btn_t){ NAME[r], off[r] ? "OFF" : why(r) ? "WAITING" : "LIVE", (char)('1' + r), !why(r), false, false };
    else {
        static const char *const JOB[RADIOS][2] = { { "SWEEP", "LISTEN" }, { "ACTIVITY", "PACKETS" }, { "CARDS", "FIELD" } };
        k[1] = (lap_btn_t){ "JOB", JOB[page][alt[page]], 'j', alt[page], false, false };
        k[2] = (lap_btn_t){ "RADIO", off[page] ? "OFF" : "ON", 'r', !off[page], false, false };
        k[3] = (lap_btn_t){ "BAND", BAND[band].name, 'n', false, alt[SUB], false };
    }
    const int nk = page < 0 ? 3 : page == SUB ? 4 : 3, kr = lap_ui_keys_rows(nk), room = H - kr;
    if (page >= 0) panel(page, 0, 0, W, room);
    else if (W > room * 2) for (int r = 0; r < RADIOS; r++) panel(r, W * r / 3, 0, W * (r + 1) / 3 - W * r / 3, room);
    else for (int r = 0; r < RADIOS; r++) panel(r, 0, room * r / 3, W, room * (r + 1) / 3 - room * r / 3);
    lap_ui_keys(0, room, W, kr, k, nk, LAP_KEYS_FILL);
}

static void press(int i)
{
    if (page < 0) { page = i; return; }
    if (i == 0) { page = -1; return; }
    if (i == 1) {
        alt[page] = !alt[page];
        if (page == SUB && alt[SUB]) listen_hz = sweep.bins ? sweep.first_hz + (uint32_t)peak() * sweep.step_hz : 433920000;
    } else if (i == 2) {
        off[page] = !off[page];
        if (off[page]) { lap_mixrf_stop(MASK[page]); return; }
    } else if (alt[SUB]) return;                /* BAND is dim while listening */
    else band = (band + 1) % 4;
    if (page == SUB) { memset(&sweep, 0, sizeof(sweep)); memset(past, 0, sizeof(past)); }
    if (!off[page]) change(page);
}
static bool key(lap_key_t kc, char ch)
{
    if (kc == LAP_KEY_BACK && page >= 0) { page = -1; return true; }
    const char *keys = page < 0 ? "123" : page == SUB ? "bjrn" : "bjr";
    const char *at = kc == LAP_KEY_CHAR && ch ? strchr(keys, ch) : NULL;
    if (at) press((int)(at - keys));
    return at != NULL;
}
static bool touch(int col, int row)
{
    const int i = lap_ui_key_hit(col, row);
    if (i >= 0) { press(i); return true; }
    if (page < 0)
        for (int r = 0; r < RADIOS; r++)
            if (col >= box[r].x && col < box[r].x + box[r].w && row >= box[r].y && row < box[r].y + box[r].h) { page = r; return true; }
    return false;
}

static void enter(void)
{
    page = -1;
    tried = lap_millis() - 500;
    memset(&sweep, 0, sizeof(sweep));
    memset(past, 0, sizeof(past));
}
static void leave(void) { lap_mixrf_stop(LAP_MIXRF_ALL); }

LAP_APP(.id = "mix_scope", .name = "MIX SCOPE", .sub = "three radios at once", .version = "1.0.0",
        .author = "LakeShark", .color = LAP_MAGENTA, .flags = LAP_CAP_RADIO_RX,
        .icon_art = { "  .  |  . ", " ..:.|.:..", "----------", " # #  ### ", "  ((  ))  ", "  [card]  " },
        .enter = enter, .leave = leave, .draw = draw, .key = key, .touch = touch);
