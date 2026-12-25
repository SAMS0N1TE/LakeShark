/* SCANNER DB: which of my channels are alive?
   Goes round the board's own channel list, or the common US channels, and says
   who is on the air now, who was heard when, and who never is. The living ones
   go to SCAN as its list; the list from before is kept and comes back on a key.
   It measures how strong a channel is, it does not listen in. API 2.4. */
#include <lakeshark_app.h>
#include "lakeshark_ui.h"
#include "lap_alive.h"
#include "lap_day.h"
#include "lap_scroll.h"
#include "lap_week.h"
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

LAP_ICON_PX(".ffffffffffffffffff.", ".777777777777777777.", ".777777777777777777.", ".77aa778aaaaaa88877.",
            ".77aa77888888888877.", "....................", ".ffffffffffffffffff.", ".777777777777777777.",
            ".777777777777777777.", ".778877888888888877.", ".778877888888888877.", "....................",
            ".ffffffffffffffffff.", ".777777777777777777.", ".777777777777777777.", ".778877888888888877.",
            ".778877888888888877.", "....................");

#define MAX LAP_ALIVE_MAX
enum { PIN = 1 };                               /* lap_alive_one_t.flags */
enum { L_MINE, L_COMMON };
static struct { uint8_t list, trimmed, spare[2]; } P;           /* trimmed: SCAN holds the living ones, scan-before the rest */
static lap_alive_t K;
static lap_alive_now_t N;
static lap_channel_t rows[MAX];                 /* the list, in rising order */
static uint8_t far_[MAX];                       /* no radio here reaches it */
static uint16_t ord[MAX];
static int nrows, shown;
static bool more_rows;                          /* the board has more than fit here */
static lap_channel_t mine[64];                  /* SCAN's own list, when it is no longer than 64 */
static int n_mine;                              /* -1: longer, or not read */

/* the board's jobs, one at a time */
enum { J_NONE, J_READ, J_BACKUP, J_SCAN, J_BANK, J_BACK, J_ADD };
static int job, job_is, job_n, loaded;          /* loaded: 0 no, 1 yes */
static lap_channel_t page[64], keep[64];
static int nkeep;
/* the round */
static int radio, h, blk_from, blk_n, err;
static uint16_t blk_ch[64];
static int cursor, last_seq;
static uint32_t now, look_at, retry_at, saved_at, looked_ms, order_at;
static lap_radio_info_t info[LAP_RADIOS_MAX];
static bool ready;
/* the page */
static int view, sel, scroll, smax, list_y, list_end, step, W, H, kr, dialog, asked, save_job;
static bool dragging, no_card;
static lap_scroll_t drag;
static char status[96];
static uint32_t status_at;
enum { ASK_NONE, ASK_LIST, ASK_KEEP, ASK_SCAN, ASK_BACK };
static uint8_t opt[4];

#define HI(c) LAP_ATTR((c) | LAP_BRIGHT, LAP_BLACK)
#define BLUE LAP_ATTR(LAP_WHITE | LAP_BRIGHT, LAP_BLUE)
static uint8_t hue(uint8_t c) { return LAP_ATTR(c, LAP_BLACK); }
static void put(int x, int y, int w, uint8_t a, const char *f, ...) {
    static char b[200];
    va_list ap;
    if (w <= 0 || y < 0 || y >= H) return;
    va_start(ap, f); vsnprintf(b, sizeof(b), f, ap); va_end(ap);
    if ((int)strlen(b) > w) b[w] = 0;
    lap_put_str(x, y, b, a);
}
static void right(int x1, int y, uint8_t a, const char *t) { put(x1 - (int)strlen(t), y, (int)strlen(t), a, "%s", t); }
static void rule(int y, const char *t) { lap_hline(0, y, W, '=', hue(LAP_UI_FRAME)); put(2, y, W - 2, LAP_UI_TEXT, " %s ", t); }
static void bar(const char *t, uint8_t a) { lap_fill(0, 0, W, 1, ' ', a); put(1, 0, W - 2, a, "%s", t); }
static void say(const char *f, ...) {
    va_list ap;
    va_start(ap, f); vsnprintf(status, sizeof(status), f, ap); va_end(ap);
    status_at = lap_millis();
}

/* ---- lists ------------------------------------------------------------------------- */
/* What anybody in the US may hear without asking: weather, MURS, FRS/GMRS, marine and
   air calling. The weather transmitters never stop, so they show that the radio hears. */
static void common(void) {
    static const struct { uint32_t hz; const char *n; uint8_t mode; } F[] = {
        {122800000, "AIR UNICOM", 1}, {123025000, "AIR HELICOPTER", 1}, {151820000, "MURS 1", 1}, {151880000, "MURS 2", 1}, {151940000, "MURS 3", 1},
        {154570000, "MURS 4", 1}, {154600000, "MURS 5", 1}, {156650000, "MARINE 13", 1}, {156800000, "MARINE 16", 1}, {157100000, "MARINE 22A", 1},
        {146520000, "HAM 2 M CALL", 1}, {446000000, "HAM 70 CM CALL", 1}};
    nrows = 0;
#define ADD(H, M, ...) do { lap_channel_t *r = &rows[nrows++]; memset(r, 0, sizeof(*r)); r->size = sizeof(*r); r->version = 1; r->frequency_hz = (H); r->mode = (M); r->flags = 1; snprintf(r->name, sizeof(r->name), __VA_ARGS__); } while (0)
    for (unsigned i = 0; i < sizeof(F) / sizeof(F[0]); i++) ADD(F[i].hz, F[i].mode, "%s", F[i].n);
    static const uint8_t WX[7] = {2, 4, 5, 3, 6, 7, 1};
    for (int i = 0; i < 7; i++) ADD(162400000u + (uint32_t)i * 25000u, 1, "WEATHER WX%d", WX[i]);
    for (int i = 0; i < 7; i++) ADD(462562500u + (uint32_t)i * 25000u, 1, "FRS %d", i + 1);
    for (int i = 0; i < 7; i++) ADD(467562500u + (uint32_t)i * 25000u, 1, "FRS %d", i + 8);
    for (int i = 0; i < 8; i++) ADD(462550000u + (uint32_t)i * 25000u, 1, "FRS %d", i + 15);
#undef ADD
}
static void reach(void) {
    const lap_radio_info_t *r = radio >= 0 ? &info[radio] : NULL;
    for (int i = 0; i < nrows; i++) far_[i] = r && r->max_hz && (rows[i].frequency_hz < r->min_hz || rows[i].frequency_hz > r->max_hz);
}
/* In rising order, each frequency once, and what is known of them beside them. */
static void settle(void) {
    static uint32_t hz[MAX];
    for (int gap = nrows / 2; gap; gap /= 2)
        for (int i = gap; i < nrows; i++) {
            const lap_channel_t t = rows[i];
            int j = i;
            for (; j >= gap && rows[j - gap].frequency_hz > t.frequency_hz; j -= gap) rows[j] = rows[j - gap];
            rows[j] = t;
        }
    int n = 0;
    for (int i = 0; i < nrows; i++) if (!n || rows[n - 1].frequency_hz != rows[i].frequency_hz) { if (n != i) rows[n] = rows[i]; n++; }
    nrows = n;
    for (int i = 0; i < n; i++) { hz[i] = (uint32_t)rows[i].frequency_hz; rows[i].name[15] = 0; }
    lap_alive_list(&K, &N, hz, n);
    reach();
    loaded = 1; shown = 0; order_at = 0; blk_from = 0; scroll = 0;
    if (sel >= n) sel = 0;
}
static const char *mine_name(void) { return P.trimmed ? "scan-before" : "active"; }
static void ask_board(int what) {
    job_is = what;
    if (what == J_READ) job = lap_channels_query(mine_name(), (uint32_t)job_n, 64);
    else if (what == J_BACKUP) job = lap_channels_write("scan-before", mine, n_mine);
    else if (what == J_SCAN || what == J_ADD) job = lap_channels_write("active", keep, nkeep);
    else if (what == J_BANK) job = lap_channels_write("alive", keep, nkeep);
    else if (what == J_BACK) job = lap_channels_write("active", mine, n_mine);
    if (job <= 0) { if (what != J_READ) say("The board did not take it (%d)", job); else loaded = 1; job = 0; job_is = J_NONE; }
}
static void stop_round(void) { if (h > 0) lap_scan_stop(h); h = 0; }
static void load(void) {
    stop_round();
    nrows = 0; loaded = 0; more_rows = false;
    if (P.list == L_COMMON) { common(); settle(); return; }
    n_mine = 0; job_n = 0;
    ask_board(J_READ);
}
static void prefs(void) { save_job = lap_save_write("list", &P, sizeof(P), 1); }
static void jobs(void) {
    if (!job) return;
    lap_io_status_t s = {.size = sizeof(s), .version = 1};
    if (lap_io_status(job, &s) || s.state < LAP_IO_DONE) return;
    const int was = job_is;
    if (was == J_READ) {
        const int n = lap_channels_read(job, page, 64);
        job = 0; job_is = J_NONE;
        for (int i = 0; i < n && nrows < MAX; i++) {
            if (n_mine >= 0) { if (n_mine < 64) mine[n_mine++] = page[i]; else n_mine = -1; }
            if (page[i].flags & 2 || !page[i].frequency_hz) continue;
            rows[nrows++] = page[i];
        }
        if (n == 64 && nrows < MAX) { job_n += 64; ask_board(J_READ); if (job) return; }
        more_rows = n == 64;
        if (n == 64 && job_n >= 64) n_mine = -1;
        settle();
        return;
    }
    const int e = s.error;
    job = 0; job_is = J_NONE;
    if (e < 0) { say(was == J_BANK || was == J_BACKUP ? "The board could not write it, is a card in?" : "The board could not write it"); return; }
    if (was == J_BACKUP) { ask_board(J_SCAN); return; }
    if (was == J_SCAN) { P.trimmed = 1; prefs(); say("SCAN has the %d living ones now", nkeep); }
    if (was == J_ADD) say("SCAN has %d channel%s now", nkeep, nkeep == 1 ? "" : "s");
    if (was == J_BANK) say("%d kept as the bank alive", nkeep);
    if (was == J_BACK) { P.trimmed = 0; prefs(); say("SCAN has your %d channels again", n_mine); }
}

/* ---- the round ---------------------------------------------------------------------- */
static void clock_now(uint32_t *day, int *hour, int *min) {
    lap_time_t t;
    lap_time(&t);
    *day = t.synced ? lap_week_day(t.year, t.month, t.day) : 0;
    *hour = t.hour; *min = t.minute;
}
static void find_radio(void) {
    if (radio >= 0 && now - look_at < 5000) return;
    if (radio < 0 && now - look_at < 1000) return;
    look_at = now;
    const int n = lap_radio_list(info, LAP_RADIOS_MAX);
    if (radio >= 0 && radio < n && info[radio].present) return;
    const int was = radio;
    radio = -1;
    for (int i = 0; i < n && radio < 0; i++) {
        lap_radio_modes_t m;
        if (info[i].present && !lap_radio_modes(i, &m) && (m.modes & LAP_MODE_RSSI) && (m.modes & (LAP_MODE_FSK | LAP_MODE_LORA))) radio = i;
    }
    if (radio != was) { stop_round(); reach(); order_at = 0; }
}
static int next_block(int from) {
    blk_n = 0;
    int i = from;
    for (; i < nrows && blk_n < 64; i++) if (!far_[i]) blk_ch[blk_n++] = (uint16_t)i;
    return i;
}
static void start_block(void) {
    if (!next_block(blk_from)) blk_n = 0;
    if (!blk_n) { if (!blk_from) return; blk_from = 0; next_block(0); if (!blk_n) return; }
    lap_radio_modes_t m;
    lap_scan_config_t c;
    if (lap_radio_modes(radio, &m)) { retry_at = now + 2000; return; }
    memset(&c, 0, sizeof(c));
    c.size = sizeof(c); c.version = LAP_SCAN_VERSION_PEAKS; c.radio = radio;
    c.dwell_ms = 10; c.squelch_tenths_dbm = INT16_MIN; c.count = (uint16_t)blk_n;
    c.receiver.size = sizeof(c.receiver); c.receiver.version = 1;
    c.receiver.frequency_hz = rows[blk_ch[0]].frequency_hz;
    if (m.modes & LAP_MODE_FSK) {               /* as narrow as a voice channel, so the neighbour stays out */
        c.receiver.modulation = LAP_MOD_FSK; c.receiver.bitrate = 4800; c.receiver.deviation_hz = 2400; c.receiver.bandwidth_hz = 15000;
        c.receiver.sync_word = 0x5AA5C33Cu; c.receiver.sync_bits = 32; c.receiver.preamble = 32; c.receiver.payload_bytes = 32;
    } else {
        c.receiver.modulation = LAP_MOD_LORA; c.receiver.bandwidth_hz = 62500; c.receiver.sf = 7; c.receiver.coding_rate = 5; c.receiver.preamble = 8; c.receiver.sync_word = 0x12;
    }
    for (int i = 0; i < blk_n; i++) c.frequencies[i] = rows[blk_ch[i]].frequency_hz;
    h = lap_scan_start(&c);
    if (h <= 0) { err = h; h = 0; retry_at = now + 2000; return; }
    err = 0; last_seq = -1;
}
static void block_done(void) {
    uint32_t day; int hour, min;
    clock_now(&day, &hour, &min);
    lap_alive_round(&K, &N, blk_ch[0], blk_ch[blk_n - 1] + 1, now, day, hour, min);
}
static void round_done(void) {
    N.round_ms = now - looked_ms; looked_ms = now;
    if (N.round_ms > 60000) return;
    if (N.round_ms > N.line_ms) N.line_ms = (N.round_ms / 5000 + 1) * 5000;     /* no gaps in the lines of a long list */
    N.look_ms += N.round_ms;
    K.look_s += N.look_ms / 1000; N.look_ms %= 1000;
}
static void run(void) {
    now = lap_millis();
    jobs();
    if (!loaded || !nrows) return;
    find_radio();
    if (radio < 0) return;
    if (h <= 0) { if ((int32_t)(now - retry_at) >= 0) start_block(); return; }
    lap_packet_meta_t m;
    int n = 0;
    while (n++ < 32 && lap_scan_next(h, &m) > 0) {
        const int q = (int)m.sequence;
        if (q < 0 || q >= blk_n) continue;
        if (q <= last_seq) {                    /* round again */
            block_done();
            if (!blk_from && blk_ch[blk_n - 1] + 1 >= nrows) { round_done(); }
            else {                              /* the next piece of a long list */
                const int to = blk_ch[blk_n - 1] + 1;
                blk_from = to >= nrows ? 0 : to;
                if (!blk_from) { round_done(); }
                stop_round(); retry_at = now; start_block();
                return;
            }
        }
        last_seq = q; cursor = blk_ch[q];
        if (m.rssi_tenths_dbm != INT16_MIN) lap_alive_level(&N, blk_ch[q], m.rssi_tenths_dbm);
    }
    lap_scan_status_t s = {.size = sizeof(s), .version = 1};
    if (!lap_scan_status(h, &s)) {
        if (s.state == LAP_IO_FAILED || s.state == LAP_IO_DONE) { err = s.error; stop_round(); retry_at = now + 2000; }
    }
}
static void store(bool must) {
    if (save_job >= 0) { const int r = lap_sd_poll(save_job); if (r != LAP_SD_PENDING) { save_job = -1; no_card = r < 0; } else if (!must) return; }
    if (!loaded || !K.look_s || (!must && now - saved_at < 300000)) return;
    saved_at = now;
    save_job = lap_save_write(P.list == L_COMMON ? "common" : "mine", &K, sizeof(K), 1);
}
static void remember(void) {
    uint32_t schema = 0;
    if (lap_save_read(P.list == L_COMMON ? "common" : "mine", &K, sizeof(K), &schema) != (int)sizeof(K) || schema != 1 || K.n > MAX) memset(&K, 0, sizeof(K));
}
static void tick(void) { run(); store(false); }
static void stopped(void) { stop_round(); store(true); }

/* ---- words ---------------------------------------------------------------------------- */
static int count_alive(void) { int n = 0; for (int i = 0; i < nrows; i++) n += lap_alive_is(&K, &N, i); return n; }
static const char *mode_word(int m) { return m == 0 ? "P25" : m == 2 ? "WFM" : "FM"; }
static void ago(char *o, size_t cap, int i) {
    const lap_alive_one_t *k = &K.c[i];
    char d[LAP_DAY_TEXT];
    if (N.c[i].open) { snprintf(o, cap, "NOW"); return; }
    if (N.c[i].heard_ms) {
        const uint32_t s = (now - N.c[i].heard_ms) / 1000;
        if (s < 60) snprintf(o, cap, "%u s ago", (unsigned)s);
        else if (s < 5400) snprintf(o, cap, "%u min ago", (unsigned)(s / 60));
        else snprintf(o, cap, "%u h ago", (unsigned)((s + 1800) / 3600));
        return;
    }
    if (!k->day) { snprintf(o, cap, "%s", far_[i] ? "out of reach" : k->times ? "earlier" : "never"); return; }
    if (k->day == K.days[0]) { snprintf(o, cap, "%02d:%02d", k->min / 60, k->min % 60); return; }
    int y, m, dd;
    lap_week_date(k->day, &y, &m, &dd);
    snprintf(o, cap, "%s", lap_day_text(d, sizeof(d), (uint32_t)(y * 10000 + m * 100 + dd)));
}
static void span(char *o, size_t cap, uint32_t s) {
    if (s < 120) snprintf(o, cap, "%u s", (unsigned)s);
    else if (s < 7200) snprintf(o, cap, "%u min", (unsigned)(s / 60));
    else snprintf(o, cap, "%u h", (unsigned)((s + 1800) / 3600));
}
/* On the air first, then the last heard, then the rest by frequency, the unreachable last. */
static uint32_t rank_of(int i) {
    if (far_[i]) return 0;
    if (N.c[i].open) return 0xFFFFFFFFu;
    if (N.c[i].heard_ms) return 0xF0000000u - (now - N.c[i].heard_ms) / 1000;
    return K.c[i].day ? 2 + K.c[i].day * 1440u + K.c[i].min : K.c[i].times ? 2 : 1;
}
static void sort(void) {
    if (dragging || (shown == nrows && now - order_at < 2000 && order_at)) return;
    static uint32_t r[MAX];
    const int open_ch = view && sel < shown ? ord[sel] : -1;        /* the open page stays with its channel */
    order_at = now; shown = nrows;
    for (int i = 0; i < nrows; i++) {
        const uint32_t v = rank_of(i);
        int j = i;
        for (; j > 0 && r[j - 1] < v; j--) { r[j] = r[j - 1]; ord[j] = ord[j - 1]; }
        r[j] = v; ord[j] = (uint16_t)i;
    }
    for (int p = 0; open_ch >= 0 && p < shown; p++) if (ord[p] == open_ch) sel = p;
}

/* ---- pages ------------------------------------------------------------------------------ */
/* The last five minutes of one channel, newest at the right: its own shade a dB range. */
static void line(int x, int y, int w, int i, bool mark) {
    for (int c = 0; c < w && c < LAP_ALIVE_LINE; c++) {
        const uint8_t v = N.c[i].line[c];
        if (v == 255) continue;
        const int k = v < 4 ? 0 : v < 8 ? 1 : v < 14 ? 2 : v < 22 ? 3 : v < 32 ? 4 : 5;
        static const uint8_t A[6] = {LAP_BLUE, LAP_BLUE | LAP_BRIGHT, LAP_GREEN, LAP_GREEN | LAP_BRIGHT, LAP_YELLOW | LAP_BRIGHT, LAP_WHITE | LAP_BRIGHT};
        lap_put_cell(x + w - 1 - c, y, "..-=*#"[k], mark ? LAP_ATTR(LAP_BLACK, LAP_CYAN) : hue(A[k]));
    }
}
/* Every channel at once, by frequency: how far it stands out of its noise. */
static int band(int y) {
    const int rh = H > 40 ? 6 : 4, w = W - 2;
    int first = -1, last = 0, n = 0;
    static uint16_t in[MAX];
    for (int i = 0; i < nrows; i++) if (!far_[i]) { in[n++] = (uint16_t)i; if (first < 0) first = i; last = i; }
    if (!n) return y;
    const int cell = n * 3 <= w ? 3 : n * 2 <= w ? 2 : 1;
    for (int c = 0; c * cell < w && (n > w ? c < w : c < n); c++) {
        const int a = n > w ? c * n / w : c, b = n > w ? (c + 1) * n / w : c + 1;
        int top = -1, was = 0;
        bool open = false, at = false;
        for (int j = a; j < b; j++) {
            const int v = lap_alive_over(&N, in[j]);
            if (v > top) top = v;
            if (N.c[in[j]].open) open = true;
            if (cursor == in[j] && h > 0) at = true;
            for (int k = 0; k < 12; k++) if (N.c[in[j]].line[k] != 255 && N.c[in[j]].line[k] > was) was = N.c[in[j]].line[k];
        }
        const int x = 1 + c * cell, hi = (top * rh * 2 + 20) / 40, peak = (was * rh * 2 + 20) / 40;
        for (int r = 0; r < rh; r++) {
            const int k = hi - r * 2;
            if (k >= 2) lap_put_cell(x, y + rh - 1 - r, '|', open ? HI(LAP_GREEN) : hue(LAP_CYAN));
            else if (k == 1) lap_put_cell(x, y + rh - 1 - r, '.', open ? HI(LAP_GREEN) : hue(LAP_CYAN));
            else if (peak / 2 == r && was >= 8) lap_put_cell(x, y + rh - 1 - r, '-', HI(LAP_YELLOW));
        }
        lap_put_cell(x, y + rh, at ? '^' : top < 0 ? ' ' : '-', at ? HI(LAP_WHITE) : hue(LAP_BLUE));
    }
    char t[24];
    put(1, y + rh + 1, 16, LAP_UI_DIM, "%.3f", rows[first].frequency_hz / 1e6);
    snprintf(t, sizeof(t), "%.3f MHz", rows[last].frequency_hz / 1e6);
    right(cell * n < w ? (cell * n + 1 > 32 ? cell * n + 1 : 32) : W - 1, y + rh + 1, LAP_UI_DIM, t);
    return y + rh + 3;
}
static void head(void) {
    static char b[120], t[24], r[24];
    const int alive = count_alive();
    int air = 0, away = 0;
    for (int i = 0; i < nrows; i++) { air += N.c[i].open; away += far_[i]; }
    span(t, sizeof(t), K.look_s);
    if (!loaded) bar("READING THE LIST", BLUE);
    else if (!nrows) bar("NO CHANNELS ON THIS BOARD", LAP_ATTR(LAP_BLACK, LAP_YELLOW));
    else if (radio < 0) bar("NO RADIO THAT CAN GO ROUND", LAP_ATTR(LAP_WHITE | LAP_BRIGHT, LAP_RED));
    else if (away == nrows) bar("THIS RADIO REACHES NONE OF THEM", LAP_ATTR(LAP_BLACK, LAP_YELLOW));
    else if (!K.look_s && !alive) bar("LISTENING FOR THE FIRST TIME", BLUE);
    else { snprintf(b, sizeof(b), "%d OF %d CHANNELS ARE ALIVE", alive, nrows); bar(b, alive ? LAP_ATTR(LAP_BLACK, LAP_GREEN) : BLUE); }
    if (loaded && !nrows) { put(1, 1, W - 2, LAP_UI_TEXT, "SCAN's list is empty: LIST has the common"); put(1, 2, W - 2, LAP_UI_TEXT, "US channels, weather to walkie-talkies"); return; }
    if (radio < 0) put(1, 1, W - 2, LAP_UI_TEXT, "it needs an LR2021 or an SX1262");
    else if (err && h <= 0) put(1, 1, W - 2, hue(LAP_UI_WARN), err == LAP_RX_EBUSY ? "another app has %s, it goes on by itself" : err == LAP_RX_EINVAL ? "%s: this board's firmware is too old" : "%s does not answer, trying again", info[radio].name);
    else {
        if (air) snprintf(b, sizeof(b), "%d on the air now", air);
        else snprintf(b, sizeof(b), "nobody on the air now");
        put(1, 1, W - 2, air ? HI(LAP_GREEN) : LAP_UI_TEXT, "%s", b);
    }
    const int days = lap_alive_looked(&K);
    r[0] = 0;
    if (N.round_ms && radio >= 0) snprintf(r, sizeof(r), ", a round %u.%u s", (unsigned)(N.round_ms / 1000), (unsigned)(N.round_ms / 100 % 10));
    if (K.look_s) put(1, 2, W - 2, LAP_UI_DIM, "listened %s on %d day%s%s", t, days ? days : 1, days > 1 ? "s" : "", r);
    if (away && away < nrows && W > 60) { snprintf(b, sizeof(b), "%d of them out of the radio's reach", away); right(W - 1, 2, LAP_UI_DIM, b); }
    if (no_card && W > 60) right(W - 1, 1, hue(LAP_UI_WARN), "no card, the hours are not kept");
}
static void list(int y0) {
    const int two = W < 90, lw = W - 2 > LAP_ALIVE_LINE + 40 ? LAP_ALIVE_LINE : W - 2 - 13 > LAP_ALIVE_LINE ? LAP_ALIVE_LINE : W - 15;
    char t[24];
    step = two ? 2 : 1;
    list_y = y0; list_end = H - kr;
    const int room = (list_end - list_y) / step;
    char m[40];
    snprintf(m, sizeof(m), "last %u min, %u s a dot", (unsigned)((uint32_t)lw * N.line_ms / 60000), (unsigned)(N.line_ms / 1000));
    if (two) put(1, y0 - 1, 12, LAP_UI_DIM, "time on air");
    else { put(1, y0 - 1, 16, LAP_UI_DIM, "channel"); put(18, y0 - 1, 9, LAP_UI_DIM, "MHz"); right(40, y0 - 1, LAP_UI_DIM, "last heard"); put(42, y0 - 1, 11, LAP_UI_DIM, "on the air"); }
    right(W - 1, y0 - 1, LAP_UI_DIM, m);
    smax = nrows > room ? (nrows - room) * step : 0;
    dragging = lap_scroll_follow(&drag, &scroll, smax, list_y, list_end);
    if (scroll > smax) scroll = smax;
    if (scroll < 0) scroll = 0;
    scroll -= scroll % step;
    for (int p = scroll / step; p < shown; p++) {
        const int i = ord[p], y = list_y + p * step - scroll;
        if (y + step > list_end) break;
        const bool mark = p == sel, live = lap_alive_is(&K, &N, i);
        const uint8_t a = mark ? LAP_ATTR(LAP_BLACK, LAP_CYAN) : N.c[i].open ? HI(LAP_GREEN) : live ? LAP_UI_TEXT : LAP_UI_DIM;
        if (mark) lap_fill(0, y, W, 1, ' ', a);
        ago(t, sizeof(t), i);
        put(1, y, 16, a, "%s%s", K.c[i].flags & PIN ? "*" : "", rows[i].name);
        put(18, y, 9, a, "%.4f", rows[i].frequency_hz / 1e6);
        if (two) right(W - 1, y, a, t); else right(40, y, a, t);
        if (two) { if (live && K.c[i].air_s) { span(t, sizeof(t), K.c[i].air_s); put(1, y + 1, 11, LAP_UI_DIM, "%s", t); } line(W - 1 - lw, y + 1, lw, i, false); }
        else { span(t, sizeof(t), K.c[i].air_s); if (live) put(42, y, 10, mark ? a : LAP_UI_DIM, "%s", t); line(W - 1 - lw, y, lw, i, mark); }
    }
}
static void channel(int i) {
    static char b[96], t[24];
    const lap_channel_t *c = &rows[i];
    const lap_alive_one_t *k = &K.c[i];
    const int over = lap_alive_over(&N, i), days = lap_alive_days(&K, i), of = lap_alive_looked(&K);
    ago(t, sizeof(t), i);
    snprintf(b, sizeof(b), "%s %s", c->name, N.c[i].open ? "IS ON THE AIR" : far_[i] ? "IS OUT OF REACH" : lap_alive_is(&K, &N, i) ? "IS ALIVE" : "WAS NEVER HEARD");
    bar(b, N.c[i].open ? LAP_ATTR(LAP_BLACK, LAP_GREEN) : lap_alive_is(&K, &N, i) ? BLUE : LAP_ATTR(LAP_WHITE, LAP_BLACK));
    if (over >= 0) snprintf(b, sizeof(b), ", %d dB over the noise", over); else b[0] = 0;
    put(1, 1, W - 2, LAP_UI_TEXT, "%.4f MHz %s%s", c->frequency_hz / 1e6, mode_word(c->mode), b);
    if (k->times) {
        char s[24];
        span(s, sizeof(s), k->air_s);
        put(1, 2, W - 2, LAP_UI_DIM, "heard %u time%s, %s in all%s%s", k->times, k->times == 1 ? "" : "s", s, N.c[i].open ? "" : ", ", N.c[i].open ? "" : t);
    } else put(1, 2, W - 2, LAP_UI_DIM, far_[i] ? "the radio here cannot tune there" : "quiet for as long as it was listened to");
    /* the last minutes */
    const int gw = W >= 90 ? LAP_ALIVE_LINE : W - 6 > LAP_ALIVE_LINE ? LAP_ALIVE_LINE : W - 6, gh = H > 40 ? 21 : H > 28 ? 15 : 9, gy = 5;
    const int gx = 5;
    snprintf(b, sizeof(b), "THE LAST %u MINUTES, dB OVER THE NOISE", (unsigned)((uint32_t)gw * N.line_ms / 60000));
    rule(4, b);
    for (int r = 0; r < gh; r++) {
        const int db = (gh - 1 - r) * 40 / (gh - 1);
        if (r == 0 || r == gh - 1 || r == gh / 2) put(1, gy + r, 3, LAP_UI_DIM, "%2d", db);
        if ((gh - 1 - r) == (8 * (gh - 1) + 20) / 40) lap_hline(gx, gy + r, gw, '-', hue(LAP_BLUE));
    }
    for (int x = 0; x < gw; x++) {
        const uint8_t v = N.c[i].line[x];
        if (v == 255) continue;
        const int top = ((v > 40 ? 40 : v) * (gh - 1) + 20) / 40;
        if (!top) { lap_put_cell(gx + gw - 1 - x, gy + gh - 1, '.', hue(LAP_BLUE)); continue; }
        for (int r = 0; r <= top; r++) lap_put_cell(gx + gw - 1 - x, gy + gh - 1 - r, r == top ? '*' : ':', r == top ? v >= 8 ? HI(LAP_GREEN) : hue(LAP_CYAN) : hue(v >= 8 ? LAP_GREEN : LAP_BLUE));
    }
    /* fourteen days, below it or beside it */
    const bool beside = W >= 90;
    const int cw = beside ? 1 : W - 9 >= 48 ? 2 : 1, x0 = beside ? gx + gw + 11 : 8;
    int y = beside ? gy : gy + gh + 1;
    snprintf(b, sizeof(b), days ? "ON %d OF %d DAYS, BY THE HOUR" : "BY THE HOUR", days, of);
    if (beside) put(x0 - 7, 4, W - x0 + 7, LAP_UI_TEXT, " %s ", b); else rule(y++, b);
    for (int hr = 0; hr < 24; hr += 6) put(x0 + hr * cw, y, 3, LAP_UI_DIM, "%d", hr);
    y++;
    for (int d = 0; d < LAP_ALIVE_DAYS && y < H - kr; d++) {
        if (!K.days[d]) break;
        int yy, mm, dd;
        lap_week_date(K.days[d], &yy, &mm, &dd);
        put(x0 - 7, y, 6, LAP_UI_DIM, "%s", lap_day_text(t, sizeof(t), (uint32_t)(yy * 10000 + mm * 100 + dd)));
        for (int hr = 0; hr < 24; hr++) {
            const int v = lap_alive_hour(&K, i, d, hr);
            if (v >= 0) lap_put_cell(x0 + hr * cw, y, v ? '#' : '.', v ? HI(LAP_GREEN) : hue(LAP_BLUE));
        }
        y++;
    }
}

/* ---- keeping ------------------------------------------------------------------------------ */
/* The living ones and those with a pin, the most heard first when they are more than fit. */
static void gather(void) {
    static uint32_t v[64];
    nkeep = 0;
    for (int i = 0; i < nrows; i++) {
        const bool pin = K.c[i].flags & PIN;
        if (!pin && !lap_alive_is(&K, &N, i)) continue;
        const uint32_t w = (pin ? 0x80000000u : 0) + (uint32_t)lap_alive_days(&K, i) * 0x1000000u + (K.c[i].air_s > 0xffffff ? 0xffffff : K.c[i].air_s);
        int j = nkeep < 64 ? nkeep++ : 63;
        if (j == 63 && nkeep == 64 && v[63] >= w && keep[63].size) continue;
        for (; j > 0 && v[j - 1] < w; j--) { v[j] = v[j - 1]; keep[j] = keep[j - 1]; }
        v[j] = w; keep[j] = rows[i];
        if (!keep[j].name[0]) snprintf(keep[j].name, sizeof(keep[j].name), "%.4f", rows[i].frequency_hz / 1e6);
    }
}
static void ask(int what) {
    static const char *L[4];
    static char a[4][48], q[200];
    int n = 0;
    if (dialog > 0) return;
    asked = what;
    if (what == ASK_LIST) {
        L[n++] = "SCAN'S OWN LIST"; L[n++] = "THE COMMON US CHANNELS";
        dialog = lap_choose(L, n);
    } else if (what == ASK_KEEP) {
        memset(keep, 0, sizeof(keep));
        gather();
        const bool can = n_mine >= 0 && P.list == L_MINE && !P.trimmed && nkeep, add = P.list == L_COMMON && n_mine >= 0 && nkeep && n_mine + nkeep <= 64 && !P.trimmed;
        if (can) { snprintf(a[n], 48, "SCAN ONLY THESE %d", nkeep); opt[n] = 1; L[n] = a[n]; n++; }
        if (add) { snprintf(a[n], 48, "ADD THESE %d TO SCAN", nkeep); opt[n] = 2; L[n] = a[n]; n++; }
        if (nkeep) { snprintf(a[n], 48, "SAVE THESE %d AS A BANK", nkeep); opt[n] = 3; L[n] = a[n]; n++; }
        if (P.trimmed && P.list == L_MINE && n_mine > 0) { snprintf(a[n], 48, "SCAN ALL %d AGAIN", n_mine); opt[n] = 4; L[n] = a[n]; n++; }
        if (!n) { say("Nobody was heard yet, there is nothing to keep"); return; }
        dialog = lap_choose(L, n);
    } else if (what == ASK_SCAN) {
        snprintf(q, sizeof(q), "SCAN gets the %d living channels. Your %d are kept, KEEP brings them back. Do it?", nkeep, n_mine);
        dialog = lap_confirm(q);
    } else if (what == ASK_BACK) {
        snprintf(q, sizeof(q), "SCAN gets your %d channels from before. What was changed in it since is gone. Do it?", n_mine);
        dialog = lap_confirm(q);
    }
    if (dialog < 0) dialog = 0;
}
static void answered(void) {
    int v = 0;
    char t[4];
    const int r = lap_dialog_poll(dialog, t, sizeof(t), &v);
    if (!r) return;
    lap_dialog_cancel(dialog);
    dialog = 0;
    const int was = asked;
    asked = ASK_NONE;
    if (r != 1) return;
    if (was == ASK_LIST) {
        if (v == P.list || job) return;
        store(true);
        P.list = (uint8_t)(v == 1); prefs(); remember(); load(); view = 0; sel = 0;
    } else if (was == ASK_KEEP && v >= 0 && v < 4) {
        if (job) { say("The board is still writing"); return; }
        if (opt[v] == 1) ask(ASK_SCAN);
        else if (opt[v] == 2) {
            /* the living ones go behind what SCAN has, those it has already stay out */
            int n = n_mine;
            static lap_channel_t all[64];
            memcpy(all, mine, sizeof(mine));
            for (int i = 0; i < nkeep && n < 64; i++) {
                bool in = false;
                for (int j = 0; j < n_mine && !in; j++) in = mine[j].frequency_hz == keep[i].frequency_hz;
                if (!in) all[n++] = keep[i];
            }
            memcpy(keep, all, sizeof(keep));
            nkeep = n; n_mine = n; memcpy(mine, all, sizeof(mine));
            ask_board(J_ADD);
        } else if (opt[v] == 3) ask_board(J_BANK);
        else if (opt[v] == 4) ask(ASK_BACK);
    } else if (was == ASK_SCAN && v) ask_board(J_BACKUP);
    else if (was == ASK_BACK && v) ask_board(J_BACK);
}
static void draw(void) {
    W = lap_cols(); H = lap_rows();
    now = lap_millis();
    if (dialog > 0) answered();
    if (!lap_service_running()) tick();
    if (lap_swipe() == LAP_SWIPE_RIGHT && view) view = 0;
    kr = lap_ui_keys_rows(3);
    lap_clear(LAP_ATTR(LAP_WHITE, LAP_BLACK));
    sort();
    static char n[8];
    lap_btn_t k[3];
    if (view && sel < shown) {
        const int i = ord[sel];
        channel(i);
        k[0] = (lap_btn_t){"BACK", NULL, 'b', false, false, false};
        k[1] = (lap_btn_t){"PIN", K.c[i].flags & PIN ? "kept" : "off", 'p', K.c[i].flags & PIN, false, false};
        lap_ui_keys(0, H - kr, W, kr, k, 2, -1);
    } else {
        view = 0;
        head();
        if (nrows) list(band(4));
        snprintf(n, sizeof(n), "%d", count_alive());
        k[0] = (lap_btn_t){"KEEP", n, 'k', false, !nrows, false};
        k[1] = (lap_btn_t){"LIST", P.list == L_COMMON ? "common" : "SCAN", 'l', false, job != 0, false};
        k[2] = (lap_btn_t){"WATCH", lap_service_running() ? "on" : "off", 'w', lap_service_running(), false, false};
        lap_ui_keys(0, H - kr, W, kr, k, 3, -1);
    }
    if (status[0] && now - status_at < 5000) { lap_fill(0, 3, W, 1, ' ', LAP_ATTR(LAP_BLACK, LAP_YELLOW)); put(1, 3, W - 2, LAP_ATTR(LAP_BLACK, LAP_YELLOW), "%s", status); }
}

/* ---- input ----------------------------------------------------------------------------------- */
static void act(char c) {
    if (c == 'b') view = 0;
    else if (c == 'p' && view && sel < shown) { K.c[ord[sel]].flags ^= PIN; saved_at = now - 290000; }
    else if (c == 'k' && !view && nrows) ask(ASK_KEEP);
    else if (c == 'l' && !view) ask(ASK_LIST);
    else if (c == 'w' && !view) {
        if (lap_service_running()) { lap_service_stop(); say("WATCH off: it listens only while it is open"); return; }
        const lap_service_t v = {tick, stopped, 60};
        if (lap_service_start(&v) == LAP_SVC_OK) say("WATCH on: it goes on after you leave");
        else say("The board did not allow a service");
    }
}
static bool key(lap_key_t k, char ch) {
    if (k == LAP_KEY_BACK && view) { view = 0; return true; }
    if (k == LAP_KEY_DOWN || k == LAP_KEY_UP) {
        const int room = (list_end - list_y) / (step ? step : 1);
        sel += k == LAP_KEY_DOWN ? 1 : -1;
        if (sel >= shown) sel = shown - 1;
        if (sel < 0) sel = 0;
        if (sel * step < scroll) scroll = sel * step;
        if ((sel + 1 - room) * step > scroll) scroll = (sel + 1 - room) * step;
        return true;
    }
    if (k == LAP_KEY_ENTER && !view && nrows) { view = 1; return true; }
    if (k == LAP_KEY_CHAR && ch && strchr("bpklw", ch)) { act(ch); return true; }
    return false;
}
static bool touch(int col, int row) {
    if (row >= H - kr) { const int i = lap_ui_key_hit(col, row); if (i >= 0) act(view ? "bp"[i & 1] : "klw"[i < 3 ? i : 2]); return true; }
    if (!view && !dragging && nrows && row >= list_y && row < list_end) {
        const int p = (row - list_y + scroll) / (step ? step : 1);
        if (p < shown) { sel = p; view = 1; }
    }
    return true;
}
static void enter(void) {
    view = 0; dialog = asked = 0; kr = 1; step = 2; status[0] = 0; list_y = list_end = 0;
    memset(&drag, 0, sizeof(drag));
    if (ready) return;                          /* the service was going round all the time */
    ready = true;
    uint32_t schema = 0;
    if (lap_save_read("list", &P, sizeof(P), &schema) != (int)sizeof(P) || schema != 1) memset(&P, 0, sizeof(P));
    now = lap_millis();
    radio = -1; h = err = job = job_is = nrows = shown = sel = scroll = cursor = 0;
    n_mine = 0; save_job = -1; no_card = false;
    look_at = now - 5000; retry_at = now; saved_at = looked_ms = now;
    remember();
    load();
}
static void leave(void) {
    if (dialog > 0) lap_dialog_cancel(dialog);
    dialog = 0;
    now = lap_millis();
    store(true);
    if (lap_service_running()) return;
    stop_round();
    ready = false;
}

LAP_APP(.id = "scanner_db", .name = "SCANNER DB", .sub = "which channels are alive", .version = "2.0.1",
        .author = "LakeShark", .icon = LAP_ICON_TOWER, .color = LAP_GREEN, .flags = LAP_CAP_RADIO_RX | LAP_CAP_SERVICE,
        .enter = enter, .leave = leave, .draw = draw, .key = key, .touch = touch);
