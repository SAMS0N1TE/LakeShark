/* lssim: a stand-in LAKE TV receiver with numbers like the bench's 12-18
   runs (915 MHz, 2.08 Mbit/s, 576x320 MJPEG, ~10 fps). LSSIM_TV picks the
   state: live (default), rough, nosignal, off, none (no radio), nomem, busy (a start refused so). LSSIM_TV_FRAME names a raw
   576x320 RGB565 picture. */
#include "ls_compass_live.h"
#include "tv_lab.h"
#include "esp_timer.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

static tv_lab_stats_t st;
static tv_lab_tape_t tape;
static uint16_t *pic;
static uint32_t fixed, tune;
static uint8_t cur_ch = 2;
static bool recording;
static int scan_mode;            /* 0 idle, 1 busy, 2 done */
static tv_lab_config_t cfg;

/* What the station's SD card holds: TV channels 2..7 (a folder or file
   each, looped), two radio stations after them, and the LAKETEXT pages. */
#define NLINE 9
static const tv_lab_channel_t LINEUP[NLINE] = {
    { 2, TV_KIND_VIDEO, "BAY", "Water and Light", "Water and Light", 18, 24, 6, 16 },
    { 3, TV_KIND_VIDEO, "SIGNAL", "Test Card", "Countdown", 39, 60, 21, 8 },
    { 4, TV_KIND_VIDEO, "BIRD", "Bird", "", 0, 0, 0, 6 },
    { 5, TV_KIND_VIDEO, "FIREFLIES", "Fireflies", "Fireflies", 31, 90, 59, 16 },
    { 6, TV_KIND_VIDEO, "NIGHT CROSSING", "Night Crossing", "Night Crossing", 100, 150, 50, 16 },
    { 7, TV_KIND_VIDEO, "LIGHTHOUSE", "Beacon", "Beacon", 61, 120, 59, 16 },
    { 8, TV_KIND_RADIO, "TIDE", "Slow Tide Tones", "The Midnight Hum", 312, 1200, 888, 10 },
    { 9, TV_KIND_RADIO, "NIGHT", "Night Chimes", "Low Bells", 60, 600, 540, 10 },
    { 10, TV_KIND_TEXT, "LAKETEXT", "LAKETEXT pages", "", 0, 0, 0, 4 },
};
static const tv_lab_channel_t *entry(uint8_t n)
{
    for (int i = 0; i < NLINE; i++) if (LINEUP[i].number == n) return &LINEUP[i];
    return NULL;
}
/* With LSSIM_TURN the station stands at 240 degrees true and the board's antenna
   hears up to 14 dB less of it the further it is turned away. */
extern float lssim_turn_deg(void);
static float turned(float back_s)
{
    if (!getenv("LSSIM_TURN")) return 0;
    ls_compass_reading_t r;                     /* the board turns by its compass, which points at magnetic north */
    ls_compass_live(&r);
    const float north = isfinite(r.declination) ? r.declination : 0;
    return -7.0f * (1.0f - cosf((lssim_turn_deg() + north - (float)atof(getenv("LSSIM_TURN")) * back_s - 240.0f) * 0.01745329f));
}
/* LSSIM_TV_NOAIR=1: a receiver that cannot measure an empty channel. LSSIM_TV_WEAK=1: a station too
   far away, only broken packets; =0: never one. */
bool tv_lab_air(tv_lab_air_t *out)
{
    const char *mode = getenv("LSSIM_TV");
    if (!mode || strcmp(mode, "nosignal") || getenv("LSSIM_TV_NOAIR")) return false;
    const uint32_t s = (uint32_t)(esp_timer_get_time() / 3500000) + 1, h = (s * 2654435761u) >> 26;
    const int lift = getenv("LSSIM_TURN") ? (int)lrintf(14.0f + turned(1.75f)) : (getenv("LSSIM_TV_WEAK") ? getenv("LSSIM_TV_WEAK")[0] == '1' : s % 60 > 40) ? 9 : 0;
    *out = (tv_lab_air_t){ .lo_dbm = (int16_t)(-112 + (int)(h % 4) + lift), .hi_dbm = (int16_t)(-104 + (int)(h % 7) + lift),
                           .mean_dbm = (int16_t)(-108 + (int)(h % 5) + lift), .broken = lift ? 40 + h : 0, .serial = s };
    return true;
}
static uint32_t sorts[TV_SORTS];
void tv_lab_sorts(uint32_t out[TV_SORTS]) { memcpy(out, sorts, sizeof(sorts)); }
static uint32_t mix(uint32_t x) { x ^= x >> 15; x *= 0x2C1B3C6Du; x ^= x >> 12; x *= 0x297A2D39u; return x ^ (x >> 15); }

void lssim_tv_seed(const char *mode)
{
    memset(&st, 0, sizeof(st));
    st.freq_hz = 915000000u;
    st.rate_bps = 2080000u;
    const char *frame = getenv("LSSIM_TV_FRAME");
    if (frame) {
        FILE *f = fopen(frame, "rb");
        if (f) {
            pic = malloc(576 * 320 * 2);
            if (pic && fread(pic, 2, 576 * 320, f) != 576 * 320) { free(pic); pic = NULL; }
            fclose(f);
        }
    }
    const char *ch = getenv("LSSIM_TV_CH");
    if (ch) cur_ch = (uint8_t)atoi(ch);
    const char *sc = getenv("LSSIM_TV_SCAN");
    scan_mode = sc ? (!strcmp(sc, "busy") ? 1 : !strcmp(sc, "done") ? 2 : 0) : 0;
    if (mode && (!strcmp(mode, "off") || !strcmp(mode, "none") || !strcmp(mode, "nomem") || !strcmp(mode, "busy"))) return;
    st.running = true;
    if (mode && !strcmp(mode, "nosignal")) return;
    const bool rough = mode && !strcmp(mode, "rough");
    st.locked = true;
    st.rssi_dbm = rough ? -91.4f : -43.2f;
    st.packets_per_s = rough ? 512.f : 769.f;
    st.loss_pct = rough ? 6.3f : 0.1f;
    st.fps = rough ? 6.1f : 10.0f;
    st.packets = 412830;
    st.missed = rough ? 26008 : 402;
    st.fec_fixes = rough ? 18802 : 208;
    fixed = rough ? 1712 : 31;
    st.full_frames = (rough ? 3021 : 5211) + fixed;
    st.lost_frames = rough ? 388 : 2;
    st.clock_valid = true;
    st.hour = 3; st.minute = 42; st.second = 34;
    snprintf(st.title, sizeof(st.title), "Water & Light");
    st.sound = true;
    st.audio_rms = 3400;
    tune = 1840;
    tape.rows = TV_LAB_TAPE_ROWS;
    for (int r = 0; r < TV_LAB_TAPE_ROWS; r++) {
        tape.frags[r] = 34;
        for (int f = 0; f < 34; f++) {
            const uint32_t h = mix((uint32_t)(r * 97 + f * 13 + 7)) % 1000u;
            tape.mark[r][f] = rough ? (h < 60 ? TV_FRAG_LOST : h < 180 ? TV_FRAG_FIXED : TV_FRAG_GOT)
                                    : (h < 4 ? TV_FRAG_LOST : h < 22 ? TV_FRAG_FIXED : TV_FRAG_GOT);
        }
    }
    tape.serial = 1;
}

esp_err_t tv_lab_start(tv_lab_band_t band, uint32_t freq_hz)
{
    const char *mode = getenv("LSSIM_TV");
    if (mode && !strcmp(mode, "none")) return ESP_ERR_NOT_FOUND;     /* a board without the radio */
    if (mode && !strcmp(mode, "busy")) return ESP_ERR_TIMEOUT;
    static int tries;
    if (mode && !strcmp(mode, "nomem") && ++tries < 3) return ESP_ERR_NO_MEM;       /* room comes with the third try */
    st.running = true;
    st.freq_hz = freq_hz ? freq_hz : (uint32_t)band * 1000000u;
    return ESP_OK;
}
esp_err_t tv_lab_stop(void) { st.running = false; st.locked = false; return ESP_OK; }
bool tv_lab_release(void) { return !st.running; }
esp_err_t tv_lab_retune(tv_lab_band_t band, uint32_t freq_hz) { return tv_lab_start(band, freq_hz); }
bool ls_tv_running(void) { return st.running; }   /* the firmware's receive task (lr2021_tv.inc) */
void tv_lab_stats(tv_lab_stats_t *out)
{
    static uint32_t n;
    n++;
    *out = st;
    /* The totals run with the clock, unevenly, as the bench's captures did. */
    if (st.locked) {
        static uint32_t last, got, lost, mended;
        const uint32_t t = (uint32_t)(esp_timer_get_time() / 1000) / 50u;
        if (!last || t - last > 4000u) last = t;
        for (; last < t; last++) {
            const uint32_t h = mix(last), want = (uint32_t)(st.packets_per_s / 20.0f);
            const bool bad = h % 100u < (st.loss_pct > 1.0f ? 30u : 3u);
            const uint32_t in = want - (bad ? h % (want / 2u) : h % 3u);
            got += in;
            /* a picture's packets come in a burst at each key frame */
            const uint32_t own = last % 40u < 5u ? in * 6u / 10u : in * (2u + h / 11u % 2u) / 10u, table = h % 29u == 0 ? 4u : 0;
            sorts[TV_SORT_PICTURE] += own; sorts[TV_SORT_REPAIR] += own / 5u + h / 5u % 2u;
            sorts[TV_SORT_GUIDE] += table; sorts[TV_SORT_OTHER] += in - own - own / 5u - table;
            if (bad) { lost += 1u + h / 100u % (st.loss_pct > 1.0f ? 12u : 2u); mended += h / 7u % 4u; }
        }
        out->packets += got; out->missed += lost; out->fec_fixes += mended;
    }
    if (st.locked && entry(cur_ch)) snprintf(out->title, sizeof(out->title), "%s", entry(cur_ch)->now);
    out->last_packet_ms = st.locked ? (uint32_t)(esp_timer_get_time() / 1000) : 0;
    if (st.locked) out->rssi_dbm = st.rssi_dbm + (float)(mix(n) % 9u) - 4.0f - (float)((n / 17u) % 3u) * 3.0f + turned(0);
}
bool tv_lab_frame_acquire(tv_lab_frame_t *out)
{
    if (!pic || !st.locked) { memset(out, 0, sizeof(*out)); return false; }
    *out = (tv_lab_frame_t){ pic, 576, 320, 1 };
    return true;
}
void tv_lab_frame_release(tv_lab_frame_t *frame) { memset(frame, 0, sizeof(*frame)); }
void tv_lab_tape(tv_lab_tape_t *out) { *out = tape; }
uint32_t tv_lab_fixed_frames(void) { return fixed; }
uint32_t tv_lab_tune_ms(void) { return tune; }
void tv_lab_mute(bool on) { st.muted = on; }

int tv_lab_lineup(tv_lab_channel_t *out, int max)
{
    if (!st.running || !st.locked) return 0;
    const int n = max < NLINE ? max : NLINE;
    memcpy(out, LINEUP, (size_t)n * sizeof(*out));
    return n;
}
esp_err_t tv_lab_channel(uint8_t number)
{
    if (number && !entry(number)) return ESP_ERR_NOT_FOUND;
    cur_ch = number ? number : 2;
    return ESP_OK;
}
uint8_t tv_lab_channel_now(void) { return cur_ch; }
esp_err_t tv_lab_scan_start(void) { scan_mode = 1; return ESP_OK; }
bool tv_lab_scan_busy(uint32_t *freq_hz, int *done, int *total)
{
    if (freq_hz) *freq_hz = scan_mode == 1 ? 2431000000u : 0;
    if (done) *done = scan_mode == 1 ? 38 : scan_mode == 2 ? 63 : 0;
    if (total) *total = 63;
    return scan_mode == 1;
}
int tv_lab_scan_found(tv_lab_found_t *out, int max)
{
    if (!scan_mode || max < 1) return 0;
    out[0] = (tv_lab_found_t){ 915000000u, -43.0f, "LAKE", 9 };
    if (scan_mode == 2 && max > 1) { out[1] = (tv_lab_found_t){ 2445000000u, -51.0f, "LAKE", 9 }; return 2; }
    return 1;
}
void tv_lab_levels(uint8_t *out, int n)
{
    /* a stand-in for measured levels: a slow phrase shape with breaths */
    for (int i = 0; i < n; i++) {
        const uint32_t h = mix((uint32_t)i * 2654435761u) % 60u;
        const int phrase = (i / 14) % 4 == 3 ? 20 : 150 + (int)((i * 37) % 70);
        int v = phrase + (int)h - 30;
        out[i] = (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v);
    }
}
static void row(tv_lab_text_t *p, int r, uint8_t hue, const char *s)
{
    for (int c = 0; c < TV_LAB_TEXT_COLS && s[c]; c++) { p->ch[r][c] = s[c]; p->hue[r][c] = hue; }
}
bool tv_lab_text(uint16_t page, tv_lab_text_t *out)
{
    if (page != 100 && page != 101) return false;
    memset(out, 0, sizeof(*out));
    out->page = page;
    out->serial = 1;
    if (page == 100) {
        row(out, 0, 14, "  _      _   _  _____ _____ _____  _  _____");
        row(out, 1, 14, " | |    /_\\ | |/ / __|_   _| __\\ \\/ /|_   _|");
        row(out, 2, 14, " | |__ / _ \\| ' <| _|  | | | _| >  <   | |");
        row(out, 3, 14, " |____/_/ \\_\\_|\\_\\___| |_| |___/_/\\_\\  |_|");
        row(out, 5, 15, "  INDEX                              PAGE");
        row(out, 6, 6,  "  ------------------------------------------");
        row(out, 7, 15, "  About this station . . . . . . . . . 110");
        row(out, 8, 15, "  How LAKE TV works  . . . . . . . . . 111");
        row(out, 9, 15, "  Station status . . . . . . . . . . . 101");
        row(out, 10, 15, "  Clock and date . . . . . . . . . . . 102");
        row(out, 11, 15, "  Tonight's guide  . . . . . . . . . . 103");
        row(out, 12, 15, "  Test pattern . . . . . . . . . . . . 120");
        row(out, 13, 15, "  ASCII gallery  . . . . . . . . . . . 130");
        row(out, 15, 2,  "  Type a page number, or tap the left or");
        row(out, 16, 2,  "  right edge of the page to turn it.");
        row(out, 20, 13, "  LAKE TEXT  from the T-Beam 1W2 station");
    } else {
        row(out, 0, 15, "  STATION STATUS                       101");
        row(out, 2, 7,  "  Uptime              2 h 14 min");
        row(out, 3, 7,  "  Band                915 MHz");
        row(out, 4, 7,  "  Power               -9 dBm into the 1 W PA");
        row(out, 5, 7,  "  PA temperature      96.8 F (36.0 C)");
        row(out, 6, 7,  "  Airtime used        81 %");
        row(out, 7, 7,  "  Packets sent        5 128 402");
        row(out, 9, 10, "  All channels on air");
    }
    return true;
}
int tv_lab_text_index(uint16_t *pages, int max)
{
    static const uint16_t heard[] = { 100, 101, 102, 103, 110, 111, 120, 130 };
    const int n = max < 8 ? max : 8;
    memcpy(pages, heard, (size_t)n * sizeof(*pages));
    return n;
}
void tv_lab_config_get(tv_lab_config_t *out) { *out = cfg; }
esp_err_t tv_lab_config_set(const tv_lab_config_t *in) { cfg = *in; return ESP_OK; }
esp_err_t tv_lab_snap(char *path, size_t n) { snprintf(path, n, "/sdcard/tv/snap-20261218-231502.jpg"); return ESP_OK; }
esp_err_t tv_lab_record(bool on) { recording = on; return ESP_OK; }
bool tv_lab_recording(void) { return recording; }
esp_err_t tv_lab_play(const char *path) { (void)path; return ESP_OK; }
bool tv_lab_playing(void) { return false; }
