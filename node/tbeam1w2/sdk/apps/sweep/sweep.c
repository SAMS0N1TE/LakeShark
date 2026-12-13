/* SWEEP: a band's spectrum from the LR2021's RSSI, 128 looks a pass.
 *
 *   SCOPE  the band across the screen: the live pass as a solid ground
 *          from the bottom, the peak hold as a line over it, the loudest
 *          point marked with its frequency. It moves once per real pass.
 *   PEAKS  the loudest channels of the pass and of the run: frequency,
 *          now, held, how many passes it stood over the floor.
 *
 * The OLED holds its frame while the radio looks (its I2C reads as bursts
 * below 1 GHz) and puts one out between passes. Receive only.
 * Keys: LEFT / RIGHT switch the view, OK starts / stops, UP / DOWN the band,
 * MENU clears the hold. Console: app do start [band] | stop | bands | stat */
#include "napp.h"

typedef struct { const char *name; uint32_t lo, hi; } band_t;
static const band_t BANDS[] = {
    {"902-928 ISM", 902000000u, 928000000u},
    {"433 ISM", 432000000u, 436000000u},
    {"315", 312000000u, 318000000u},
    {"868 EU", 863000000u, 870000000u},
    {"2M HAM", 144000000u, 148000000u},
    {"FRS/GMRS", 462500000u, 467800000u},
    {"2.4 GHZ", 2400000000u, 2483500000u},
};
#define NB (int)(sizeof(BANDS) / sizeof(BANDS[0]))
#define COLS 128

static struct { uint8_t band, view, pad[2]; } P;
typedef struct {
    int16_t now[COLS], hold[COLS], avg[COLS];   /* tenths of a dBm */
    uint16_t over[COLS];                        /* passes over the floor + 10 dB */
    uint32_t passes, pass_ms, frame_ms, change;
    int floor10;
    int err;
} view_t;
static view_t *VW;
static void *mx;
static volatile int want_band = -1;

static uint32_t col_hz(int b, int c) { return BANDS[b].lo + (uint32_t)((uint64_t)(BANDS[b].hi - BANDS[b].lo) * c / (COLS - 1)); }

static int cmp16(const void *a, const void *b) { return *(const int16_t *)a - *(const int16_t *)b; }

static void radio(volatile bool *stop)
{
    int b = P.band;
    job_band(true);
    napp_mutex_take(mx);
    for(int c = 0; c < COLS; c++) { VW->hold[c] = -1400; VW->avg[c] = -1400; VW->over[c] = 0; VW->now[c] = -1400; }
    VW->passes = 0; VW->err = 0; VW->change++;
    napp_mutex_give(mx);
    int e = napp_rssi_open(col_hz(b, 0));
    if(e) { VW->err = e; node_emit("ER sweep open %d", e); job_band(false); return; }
    node_emit("OK sweep %s", BANDS[b].name);
    int16_t pass[COLS], sorted[COLS];
    while(!*stop) {
        if(want_band >= 0 && want_band != b) {
            b = want_band;
            e = napp_rssi_open(col_hz(b, 0));
            if(e) { VW->err = e; break; }
            napp_mutex_take(mx);
            for(int c = 0; c < COLS; c++) { VW->hold[c] = -1400; VW->avg[c] = -1400; VW->over[c] = 0; }
            VW->passes = 0;
            napp_mutex_give(mx);
        }
        const uint32_t t0 = napp_ms();
        int c = 0;
        for(; c < COLS && !*stop; c++) {
            int t = -1400;
            if(napp_rssi_look(col_hz(b, c), &t)) { e = -1; break; }
            pass[c] = (int16_t)t;
        }
        if(e || c < COLS) break;
        /* the floor: the pass's 25th percentile */
        memcpy(sorted, pass, sizeof(sorted));
        qsort(sorted, COLS, sizeof(sorted[0]), cmp16);
        const int fl = sorted[COLS / 4];
        napp_mutex_take(mx);
        for(int k = 0; k < COLS; k++) {
            VW->now[k] = pass[k];
            if(pass[k] > VW->hold[k]) VW->hold[k] = pass[k];
            VW->avg[k] = VW->passes ? (int16_t)((VW->avg[k] * 7 + pass[k]) / 8) : pass[k];
            if(pass[k] > fl + 100) VW->over[k]++;
        }
        VW->floor10 = fl;
        VW->passes++;
        VW->pass_ms = napp_ms() - t0;
        VW->change++;
        napp_mutex_give(mx);
        const uint32_t t1 = napp_ms();
        job_frame(80);
        VW->frame_ms = napp_ms() - t1;
    }
    if(e) node_emit("ER sweep radio");
    job_band(false);
}

/* ------------------------------------------------------------ views */
enum { V_SCOPE, V_PEAKS };

static void mhz_str(char *s, size_t n, uint32_t hz)
{
    if(hz >= 1000000000u) snprintf(s, n, "%lu.%03lu", (unsigned long)(hz / 1000000), (unsigned long)(hz % 1000000 / 1000));
    else snprintf(s, n, "%lu.%03lu", (unsigned long)(hz / 1000000), (unsigned long)(hz % 1000000 / 1000));
}

static void draw_scope(uint32_t now)
{
    (void)now;
    clear();
    char b[40], m[16];
    const int y0 = 9, y1 = 55;   /* -120 dBm at y1, -40 at y0 */
    const int lo = -1200, hi = -400;
    napp_mutex_take(mx);
    const bool have = VW->passes > 0;
    int pk = 0;
    for(int c = 0; c < COLS; c++) if(VW->now[c] > VW->now[pk]) pk = c;
    for(int c = 0; c < COLS && have; c++) {
        int v = VW->now[c], h = VW->hold[c];
        v = v < lo ? lo : v > hi ? hi : v;
        h = h < lo ? lo : h > hi ? hi : h;
        const int yv = y1 - (v - lo) * (y1 - y0) / (hi - lo);
        const int yh = y1 - (h - lo) * (y1 - y0) / (hi - lo);
        vline(c, yv, y1, true);
        /* the hold as a line: joined to the next column so it never breaks into dots */
        if(yh < yv - 1) {
            int hn = c + 1 < COLS ? VW->hold[c + 1] : VW->hold[c];
            hn = hn < lo ? lo : hn > hi ? hi : hn;
            const int yn = y1 - (hn - lo) * (y1 - y0) / (hi - lo);
            vline(c, yh < yn ? yh : yn, yh > yn ? yh : yn, true);
        }
    }
    const int pkv = VW->now[pk], fl = VW->floor10, passes = (int)VW->passes, pms = (int)VW->pass_ms;
    napp_mutex_give(mx);
    header("SWEEP", BANDS[P.band].name);
    if(!have) {
        small(4, 26, napp_radio_running() ? "FIRST PASS" : "OK STARTS THE SWEEP", true);
        mhz_str(m, sizeof(m), BANDS[P.band].lo);
        snprintf(b, sizeof(b), "%s - ", m);
        mhz_str(m, sizeof(m), BANDS[P.band].hi);
        strcat(b, m);
        strip(b, NULL);
        return;
    }
    /* the loudest: a notch over it and its frequency */
    const int xl = pk - 1 < 0 ? 0 : pk - 1;
    fill(xl, y0, xl + 2, y0 + 1, true);
    mhz_str(m, sizeof(m), col_hz(P.band, pk));
    snprintf(b, sizeof(b), "%s %d", m, pkv / 10);
    const int w = small_w(b);
    int tx = pk + 4;
    if(tx + w > 127) tx = pk - 4 - w;
    if(tx < 0) tx = 0;
    fill(tx - 1, y0 + 3, tx + w, y0 + 9, false);
    small(tx, y0 + 4, b, true);
    snprintf(b, sizeof(b), "FLOOR %d  %d MS", fl / 10, pms);
    snprintf(m, sizeof(m), "%d", passes);
    strip(b, m);
}

static void draw_peaks(uint32_t now)
{
    (void)now;
    clear();
    header("PEAKS", BANDS[P.band].name);
    int idx[6], n = 0;
    char b[40], m[16];
    napp_mutex_take(mx);
    if(!VW->passes) { napp_mutex_give(mx); empty_note(napp_radio_running() ? "FIRST PASS" : "STOPPED", "OK STARTS"); return; }
    /* local maxima of the hold, loudest first, 3 columns apart */
    bool used[COLS] = {0};
    for(; n < 6; n++) {
        int best = -1;
        for(int c = 0; c < COLS; c++) {
            if(used[c]) continue;
            if(best < 0 || VW->hold[c] > VW->hold[best]) best = c;
        }
        if(best < 0 || VW->hold[best] < VW->floor10 + 60) break;
        idx[n] = best;
        for(int k = best - 3; k <= best + 3; k++) if(k >= 0 && k < COLS) used[k] = true;
    }
    small(0, 10, "MHZ        NOW  HELD  PASSES", true);
    hline(0, 127, 16, true);
    for(int r = 0; r < n; r++) {
        const int c = idx[r];
        mhz_str(m, sizeof(m), col_hz(P.band, c));
        snprintf(b, sizeof(b), "%-9s %4d  %4d  %lu", m, VW->now[c] / 10, VW->hold[c] / 10, (unsigned long)VW->over[c]);
        small(0, 19 + r * 6, b, true);
    }
    const unsigned long passes = VW->passes;
    const int fl = VW->floor10;
    napp_mutex_give(mx);
    if(!n) small(0, 26, "NOTHING 6 DB OVER THE FLOOR", true);
    snprintf(b, sizeof(b), "FLOOR %d", fl / 10);
    snprintf(m, sizeof(m), "%lu", passes);
    strip(b, m);
}

static uint32_t seen_change;
static void draw(uint32_t now)
{
    if(P.view == V_PEAKS) draw_peaks(now);
    else draw_scope(now);
    seen_change = VW->change;
    /* while it sweeps the screen is held between passes: look for the next
       pass's frame often, so the radio waits for it as little as it can */
    if(napp_radio_running()) napp_next_frame(15);
}

static bool key(int k, uint32_t now)
{
    (void)now;
    if(k == UI_LEFT && P.view == V_PEAKS) { P.view = V_SCOPE; return true; }
    if(k == UI_RIGHT) { P.view = P.view == V_SCOPE ? V_PEAKS : V_SCOPE; return true; }
    if(k == UI_UP || k == UI_DOWN) {
        P.band = (uint8_t)((P.band + (k == UI_UP ? NB - 1 : 1)) % NB);
        want_band = P.band;
        if(!napp_radio_running()) napp_prefs_save(&P, sizeof(P));
        return true;
    }
    if(k == UI_OK) {
        if(napp_radio_running()) napp_radio_stop();
        else { want_band = -1; napp_prefs_save(&P, sizeof(P)); napp_radio_start(); }
        return true;
    }
    if(k == UI_CFG) {
        napp_mutex_take(mx);
        for(int c = 0; c < COLS; c++) { VW->hold[c] = VW->now[c]; VW->over[c] = 0; }
        napp_mutex_give(mx);
        toast("HOLD CLEARED", now);
        return true;
    }
    return false;
}

static int cmd(int argc, char **argv)
{
    if(argc >= 1 && !strcmp(argv[0], "bands")) {
        for(int i = 0; i < NB; i++) node_emit("SW band %d %s %lu-%lu", i, BANDS[i].name, (unsigned long)BANDS[i].lo, (unsigned long)BANDS[i].hi);
        return 0;
    }
    if(argc >= 1 && !strcmp(argv[0], "stop")) { napp_radio_stop(); node_emit("OK sweep stop"); return 0; }
    if(argc >= 1 && !strcmp(argv[0], "start")) {
        if(argc >= 2) { const int i = atoi(argv[1]); if(i >= 0 && i < NB) P.band = (uint8_t)i; }
        if(napp_radio_running()) napp_radio_stop();
        want_band = -1;
        napp_prefs_save(&P, sizeof(P));
        if(napp_radio_start() < 0) node_emit("ER sweep start");
        return 0;
    }
    napp_mutex_take(mx);
    int pk = 0;
    for(int c = 0; c < COLS; c++) if(VW->hold[c] > VW->hold[pk]) pk = c;
    node_emit("SW %s %s passes=%lu pass_ms=%lu frame_ms=%lu floor=%d peak=%lu %d", napp_radio_running() ? "on" : "off", BANDS[P.band].name,
              (unsigned long)VW->passes, (unsigned long)VW->pass_ms, (unsigned long)VW->frame_ms, VW->floor10 / 10, (unsigned long)col_hz(P.band, pk), VW->hold[pk] / 10);
    napp_mutex_give(mx);
    return 0;
}

static const napp_t APP = {NAPP_API, "SWEEP", draw, key, NULL, radio, cmd, NULL};

int napp_main(int argc, char **argv)
{
    (void)argc; (void)argv;
    mx = napp_mutex_new();
    VW = napp_alloc(sizeof(view_t));
    if(!VW) return -1;
    if(!napp_prefs_load(&P, sizeof(P)) || P.band >= NB) { P.band = 0; P.view = V_SCOPE; }
    for(int c = 0; c < COLS; c++) { VW->hold[c] = VW->now[c] = VW->avg[c] = -1400; }
    napp_register(&APP);
    return 0;
}
