/* SH1106 128x64 OLED (I2C 0x3C on GPIO8/9) in the LakeShark look: a
 * character grid with line art, small labels and graphs drawn from real
 * data only. Nothing moves unless a measurement moved it: the waves under
 * the fin advance one step per emitted event, graphs per finished pass.
 *
 * Screens (USER key on GPIO17 or BOOT on GPIO0 cycles; jobs switch to their
 * own): HOME, WARDRIVE, WATCH, SURVEY, CENSUS, LOG. */
#include "node.h"
#include "font5x7.h"
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sdkconfig.h"

#define W 128
#define H 64
#define KEY_USER 17
#define KEY_BOOT 0

static i2c_master_dev_handle_t dev;
static uint8_t fb[W * H / 8];
static bool ok;
enum { S_HOME, S_WD, S_WATCH, S_SURVEY, S_CENSUS, S_LOG, S_COUNT };
static volatile int screen = S_HOME;
static const char *const screen_names[] = {"home", "wd", "watch", "survey", "census", "log"};

/* log ring */
#define LOGN 7
static char log_lines[LOGN][22];
static unsigned log_head;
static portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;

/* --------------------------------------------------------------- panel */
static int cmd(const uint8_t *c, unsigned n)
{
    uint8_t b[32];
    b[0] = 0x00;
    memcpy(b + 1, c, n);
    return i2c_master_transmit(dev, b, n + 1, 50);
}

static void flush(void)
{
    if(!ok) return;
    static uint8_t b[W + 1];
    for(unsigned p = 0; p < 8; p++) {
        const uint8_t c[3] = {(uint8_t)(0xB0 | p), 0x02, 0x10}; /* SH1106: 132 columns, panel starts at 2 */
        if(cmd(c, 3)) return;
        b[0] = 0x40;
        memcpy(b + 1, fb + p * W, W);
        if(i2c_master_transmit(dev, b, sizeof(b), 50)) return;
    }
}

/* --------------------------------------------------------------- drawing */
static void clear(void) { memset(fb, 0, sizeof(fb)); }
static inline void px(int x, int y, bool on)
{
    if((unsigned)x >= W || (unsigned)y >= H) return;
    if(on) fb[(y >> 3) * W + x] |= 1u << (y & 7);
    else fb[(y >> 3) * W + x] &= ~(1u << (y & 7));
}
static inline bool getpx(int x, int y) { return (unsigned)x < W && (unsigned)y < H && (fb[(y >> 3) * W + x] >> (y & 7)) & 1; }
static void hline(int x0, int x1, int y, bool on) { for(int x = x0; x <= x1; x++) px(x, y, on); }
static void vline(int x, int y0, int y1, bool on) { if(y0 > y1) { int t = y0; y0 = y1; y1 = t; } for(int y = y0; y <= y1; y++) px(x, y, on); }
static void dotted_h(int x0, int x1, int y, int step) { for(int x = x0; x <= x1; x += step) px(x, y, true); }
static void dotted_v(int x, int y0, int y1, int step) { for(int y = y0; y <= y1; y += step) px(x, y, true); }
static void line(int x0, int y0, int x1, int y1)
{
    int dx = x1 > x0 ? x1 - x0 : x0 - x1, sx = x0 < x1 ? 1 : -1;
    int dy = -(y1 > y0 ? y1 - y0 : y0 - y1), sy = y0 < y1 ? 1 : -1, err = dx + dy;
    for(;;) {
        px(x0, y0, true);
        if(x0 == x1 && y0 == y1) break;
        int e2 = 2 * err;
        if(e2 >= dy) { err += dy; x0 += sx; }
        if(e2 <= dx) { err += dx; y0 += sy; }
    }
}
static void fill(int x0, int y0, int x1, int y1, bool on) { for(int y = y0; y <= y1; y++) hline(x0, x1, y, on); }

/* 5x7 text in 6 px cells at any y. inv draws dark on a lit cell. */
static int text(int x, int y, const char *s, bool inv)
{
    for(; *s; s++, x += 6) {
        const uint8_t *g = font5x7 + (uint8_t)*s * 5;
        for(int c = 0; c < 6; c++) {
            const uint8_t col = c < 5 ? g[c] : 0;
            for(int r = 0; r < 8; r++) {
                const bool on = (col >> r) & 1;
                if(inv) px(x + c, y + r, !on);
                else if(on) px(x + c, y + r, true);
            }
        }
    }
    return x;
}
static int textf(int x, int y, bool inv, const char *fmt, ...) __attribute__((format(printf, 4, 5)));
static int textf(int x, int y, bool inv, const char *fmt, ...)
{
    char b[32];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b, sizeof(b), fmt, ap);
    va_end(ap);
    return text(x, y, b, inv);
}
/* 2x scaled 5x7 for the splash. */
static int text2(int x, int y, const char *s)
{
    for(; *s; s++, x += 12) {
        const uint8_t *g = font5x7 + (uint8_t)*s * 5;
        for(int c = 0; c < 5; c++)
            for(int r = 0; r < 7; r++)
                if((g[c] >> r) & 1) { px(x + 2 * c, y + 2 * r, 1); px(x + 2 * c + 1, y + 2 * r, 1); px(x + 2 * c, y + 2 * r + 1, 1); px(x + 2 * c + 1, y + 2 * r + 1, 1); }
    }
    return x;
}

/* 3x5 labels: digits and a few letters, column-major, bit 0 = top row. */
static const struct { char c; uint8_t g[3]; } tiny_font[] = {
    {'0', {0x1F, 0x11, 0x1F}}, {'1', {0x12, 0x1F, 0x10}}, {'2', {0x1D, 0x15, 0x17}}, {'3', {0x15, 0x15, 0x1F}},
    {'4', {0x07, 0x04, 0x1F}}, {'5', {0x17, 0x15, 0x1D}}, {'6', {0x1F, 0x15, 0x1D}}, {'7', {0x01, 0x01, 0x1F}},
    {'8', {0x1F, 0x15, 0x1F}}, {'9', {0x17, 0x15, 0x1F}}, {'.', {0x10, 0x00, 0x00}}, {'-', {0x04, 0x04, 0x04}},
    {'+', {0x04, 0x0E, 0x04}}, {':', {0x00, 0x0A, 0x00}}, {'M', {0x1F, 0x02, 0x1F}}, {'k', {0x1F, 0x04, 0x1A}},
    {'G', {0x1F, 0x11, 0x1D}}, {'H', {0x1F, 0x04, 0x1F}}, {'z', {0x19, 0x15, 0x13}}, {'d', {0x1C, 0x14, 0x1F}},
    {'B', {0x1F, 0x15, 0x0A}}, {'s', {0x12, 0x15, 0x09}}, {'%', {0x19, 0x04, 0x13}}, {'/', {0x18, 0x04, 0x03}},
    {'v', {0x0E, 0x10, 0x0E}}, {'m', {0x1E, 0x06, 0x1E}}, {'e', {0x0E, 0x15, 0x16}},
    {'p', {0x1E, 0x0A, 0x04}}, {'a', {0x08, 0x15, 0x1E}}, {'i', {0x00, 0x1D, 0x00}}, {' ', {0, 0, 0}},
};
static int tiny(int x, int y, const char *s)
{
    for(; *s; s++) {
        for(unsigned k = 0; k < sizeof(tiny_font) / sizeof(tiny_font[0]); k++) {
            if(tiny_font[k].c != *s) continue;
            for(int c = 0; c < 3; c++)
                for(int r = 0; r < 5; r++)
                    if((tiny_font[k].g[c] >> r) & 1) px(x + c, y + r, true);
            break;
        }
        x += *s == '.' ? 2 : 4;
    }
    return x;
}
static int tinyf(int x, int y, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
static int tinyf(int x, int y, const char *fmt, ...)
{
    char b[32];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b, sizeof(b), fmt, ap);
    va_end(ap);
    return tiny(x, y, b);
}

/* --------------------------------------------------------------- art */
/* Shark fin: convex leading edge sweeping back to a tip that hooks over a
 * concave trailing edge; the rear third dithered so it reads as a solid. */
static void fin(int ox, int base, int h, int w)
{
    const float tipx = ox + w * 0.78f, x1 = ox + w, hook = w * 0.16f;
    for(int y = 0; y <= h; y++) {
        const float u = 1.0f - (float)y / h;               /* 1 at the tip, 0 at the base */
        const int xl = (int)lroundf(ox + (tipx - ox) * u * u);
        const float v = 1.0f - u;
        const int xr = (int)lroundf(tipx + (x1 - tipx) * v * v * v - hook * 4.0f * u * v);
        const int yy = base - h + y;
        const int shade = xl + (xr - xl) * 2 / 3;
        for(int x = xl; x <= xr; x++) {
            bool on = x < shade || ((x + yy) & 1);
            if(x == xl || x == xr) on = true;
            px(x, yy, on);
        }
    }
}
/* Water line: phase advances with real events only. */
static void waves(int x0, int x1, int y, unsigned phase)
{
    for(int x = x0; x <= x1; x++) {
        const float s = sinf((x + phase * 2) * 0.45f) + 0.5f * sinf((x - phase) * 0.9f);
        const int dy = (int)lroundf(s * 1.2f);
        px(x, y + dy, true);
        if(((x + phase) % 7) == 0) px(x, y + 3 + dy / 2, true);   /* spray dots on the swell */
    }
}
static void icon_ble(int x, int y)
{
    static const uint8_t g[] = {0x22, 0x14, 0x7F, 0x49, 0x36};    /* rune, 5x7 */
    for(int c = 0; c < 5; c++) for(int r = 0; r < 7; r++) if((g[c] >> r) & 1) px(x + c, y + r, false);
}
static void battery(int x, int y, float v, bool inv)
{
    /* 3.3 V empty .. 4.15 V full, 9 segments of 1 px */
    const bool on = !inv;
    hline(x, x + 11, y, on); hline(x, x + 11, y + 6, on);
    vline(x, y, y + 6, on); vline(x + 11, y, y + 6, on); vline(x + 12, y + 2, y + 4, on);
    if(!(v == v) || v < 3.0f) {           /* no cell: USB bolt */
        px(x + 7, y + 1, on); px(x + 6, y + 2, on); px(x + 5, y + 3, on); px(x + 6, y + 3, on); px(x + 7, y + 3, on);
        px(x + 6, y + 4, on); px(x + 5, y + 5, on);
    } else {
        int segs = (int)((v - 3.3f) / (4.15f - 3.3f) * 9 + 0.5f);
        segs = segs < 0 ? 0 : segs > 9 ? 9 : segs;
        for(int s = 0; s < segs; s++) vline(x + 2 + s, y + 2, y + 4, on);
    }
}

static void header(const char *title)
{
    fill(0, 0, W - 1, 8, true);
    text(1, 1, title, true);
    int x = W - 14;
    battery(x, 1, node_battery_v(), true);
    x -= 8;
    if(link_up()) {
        icon_ble(x, 1);
        x -= 6;
        if(!link_subscribed()) px(x + 3, 4, false);
    } else {
        /* advertising: hollow rune */
        for(int r = 1; r <= 7; r += 2) px(x + 2, r, false);
    }
    if(V.gps_fix) { x -= 14; textf(x, 1, true, "%2u", V.gps_sats); px(x - 2, 3, false); px(x - 3, 4, false); px(x - 2, 5, false); }
}

/* --------------------------------------------------------------- screens */
static void draw_splash(const char *stage)
{
    clear();
    fin(4, 34, 26, 30);
    waves(0, W - 1, 37, 0);
    text2(40, 4, "LAKE");
    text2(40, 20, "SHARK");
    hline(0, W - 1, 46, true);
    text(1, 49, "NODE  LR2021  " NODE_FW, false);
    tiny(1, 58, stage);
    flush();
}

static void draw_home(void)
{
    clear();
    header("LAKESHARK NODE");
    fin(3, 44, 24, 30);
    waves(0, 36, 47, V.events);
    vline(38, 11, 54, true);
    dotted_v(39, 11, 54, 2);
    int y = 11;
    if(link_up()) textf(42, y, false, "P4 LINK %d", link_rssi());
    else text(42, y, "P4 waiting", false);
    y += 9;
    if(V.radio_ok) textf(42, y, false, "LR %u.%u %dM", V.lr_major, V.lr_minor, V.session_khz / 1000);
    else text(42, y, "LR down", false);
    y += 9;
    textf(42, y, false, "JOB %s", job_name(job_current()));
    y += 9;
    if(wd_on()) textf(42, y, false, "WD %uap %ubl", V.wf_aps, V.bl_devs);
    else text(42, y, "WD off", false);
    y += 9;
    const float pa = node_pa_c();
    if(V.gps_fix) textf(42, y, false, "GPS %usv", V.gps_sats);
    else textf(42, y, false, "GPS -- %usv", V.gps_sats);
    if(pa == pa) tinyf(108, y + 1, "%dC", (int)pa);
    hline(0, W - 1, 56, true);
    const uint64_t up = esp_timer_get_time() / 1000000u;
    tinyf(1, 58, "%llu:%02llu:%02llu", (unsigned long long)(up / 3600), (unsigned long long)(up / 60 % 60),
          (unsigned long long)(up % 60));
    tinyf(44, 58, "%lu ev", (unsigned long)V.events);
    if(V.note[0]) { char n[13]; strlcpy(n, V.note, sizeof(n)); text(W - 6 * (int)strlen(n) - 1, 57, n, false); }
}

static void draw_wd(void)
{
    clear();
    header(wd_on() ? "WARDRIVE" : "WARDRIVE off");
    textf(0, 11, false, "AP%5u", V.wf_aps);
    tinyf(44, 12, "+%u/m", V.wf_new_min);
    textf(66, 11, false, "BL%4u", V.bl_devs);
    tinyf(106, 12, "+%u", V.bl_new_min);
    /* channel graph: one line per channel, cap and count label */
    const int base = 44, top = 21, x0 = 6, pitch = 9;
    unsigned mx = 1;
    for(int c = 0; c < 13; c++) if(V.wf_ch[c] > mx) mx = V.wf_ch[c];
    dotted_h(0, W - 1, base + 1, 3);
    for(int c = 0; c < 13; c++) {
        const int x = x0 + c * pitch;
        const int h = (int)V.wf_ch[c] * (base - top) / (int)mx;
        if(h > 0) { vline(x, base, base - h, true); hline(x - 1, x + 1, base - h, true); }
        if(c == 0 || c == 5 || c == 10 || c == 12) tinyf(x - 1, base + 3, "%d", c + 1);
    }
    tinyf(W - 12, top, "%u", mx);
    hline(0, W - 1, 54, true);
    if(V.tag_last[0]) { text(0, 56, "!", false); text(7, 56, V.tag_last, false); }
    else if(V.wf_last[0]) { char s[16]; strlcpy(s, V.wf_last, sizeof(s)); textf(0, 56, false, "%s", s); tinyf(100, 57, "%d", V.wf_last_rssi); }
}

static void draw_watch(void)
{
    clear();
    header("WATCH");
    if(!V.w_n) { text(0, 20, "watch <MHz,MHz..>", false); return; }
    const int rows = V.w_n, rh = rows > 4 ? 8 : 11;
    for(int i = 0; i < rows; i++) {
        const int y = 10 + i * rh;
        char f[12];
        snprintf(f, sizeof(f), "%.4f", V.w[i].hz / 1e6);
        tiny(0, y + 1, f);
        /* state: filled diamond keyed, hollow idle */
        const int dx = 36, dy = y + 3;
        px(dx, dy - 2, 1); px(dx - 1, dy - 1, 1); px(dx + 1, dy - 1, 1); px(dx - 2, dy, 1); px(dx + 2, dy, 1);
        px(dx - 1, dy + 1, 1); px(dx + 1, dy + 1, 1); px(dx, dy + 2, 1);
        if(V.w[i].on) { px(dx, dy, 1); px(dx, dy - 1, 1); px(dx, dy + 1, 1); px(dx - 1, dy, 1); px(dx + 1, dy, 1); }
        /* history trace: one column per pass, level line, keyed passes doubled */
        const int x0 = 40, yb = y + rh - 2;
        int prev = -1;
        for(int k = 0; k < HIST; k++) {
            const int lv = V.w[i].hist[k] * (rh - 3) / 15;
            const int yy = yb - lv;
            if(prev >= 0) line(x0 + k - 1, prev, x0 + k, yy); else px(x0 + k, yy, 1);
            if(lv >= 3) px(x0 + k, yy + 1, 1);
            prev = yy;
        }
        const float over = V.w[i].db - V.w[i].floor_db;
        tinyf(114, y + 1, "%d", (int)over);
    }
    hline(0, W - 1, 56, true);
    unsigned keys = 0;
    for(unsigned i = 0; i < V.w_n; i++) keys += V.w[i].keyups;
    tinyf(1, 58, "%u pass", V.w_cycles);
    tinyf(52, 58, "%u", keys);
    text(66, 57, "keyups", false);
}

static void draw_survey(void)
{
    clear();
    if(V.sv_hi <= V.sv_lo) { header("SURVEY"); text(0, 20, "survey <lo> <hi>", false); return; }
    char t[22];
    snprintf(t, sizeof(t), "SURVEY %u", V.sv_pass);
    header(t);
    int lo = 0, hi = -128;
    for(int c = 0; c < SV_BINS; c++) {
        if(V.sv_pk[c] > hi) hi = V.sv_pk[c];
        if(V.sv_db[c] < lo && V.sv_db[c] > -128) lo = V.sv_db[c];
    }
    if(hi - lo < 20) lo = hi - 20;
    const int top = 18, bot = 52;
    for(int y = top; y <= bot; y += 8) dotted_h(0, W - 1, y, 4);
    int prev = -1;
    for(int c = 0; c < SV_BINS; c++) {
        const int y = bot - (V.sv_db[c] - lo) * (bot - top) / (hi - lo);
        const int yp = bot - (V.sv_pk[c] - lo) * (bot - top) / (hi - lo);
        if(prev >= 0) line(c - 1, prev, c, y); else px(c, y, 1);
        if(yp < y - 1 && (c & 1)) px(c, yp, 1);
        prev = y;
    }
    const int cx = (int)V.sv_cursor;
    dotted_v(cx, top - 6, bot, 2);
    const double chz = V.sv_lo + (double)(V.sv_hi - V.sv_lo) * (2 * cx + 1) / (2 * SV_BINS);
    char lab[16];
    snprintf(lab, sizeof(lab), "%.3f", chz / 1e6);
    int lx = cx + 3;
    if(lx + 4 * (int)strlen(lab) > W) lx = cx - 3 - 4 * (int)strlen(lab);
    fill(lx - 1, 10, lx + 4 * (int)strlen(lab) - 1, 16, false);
    tiny(lx, 11, lab);
    tinyf(1, 11, "%d", hi);
    hline(0, W - 1, 55, true);
    tinyf(1, 58, "%.3f", V.sv_lo / 1e6);
    snprintf(lab, sizeof(lab), "%.3f", V.sv_hi / 1e6);
    tiny(W - 4 * (int)strlen(lab), 58, lab);
    tinyf(54, 58, "%dk", (int)((V.sv_hi - V.sv_lo) / SV_BINS / 1000));
}

static void draw_census(void)
{
    clear();
    char t[22];
    snprintf(t, sizeof(t), "CENSUS %u", V.xt_bursts);
    header(t);
    if(!V.xt_hz) { text(0, 20, "census <MHz>", false); return; }
    tinyf(1, 11, "%.4f", V.xt_hz / 1e6);
    tinyf(80, 11, "%dk", V.xt_rate / 1000);
    const unsigned n = V.xt_head < XT_KEEP ? V.xt_head : XT_KEEP;
    const int top = 18, bot = 46;
    dotted_h(0, W - 1, (top + bot) / 2, 3);
    if(n) {
        float mn = 1e9f, mx = -1e9f, t0 = 1e9f, t1 = -1e9f;
        for(unsigned i = 0; i < n; i++) {
            const unsigned k = (V.xt_head - 1 - i) % XT_KEEP;
            if(V.xt[k].off < mn) mn = V.xt[k].off;
            if(V.xt[k].off > mx) mx = V.xt[k].off;
            if(V.xt[k].t < t0) t0 = V.xt[k].t;
            if(V.xt[k].t > t1) t1 = V.xt[k].t;
        }
        if(mx - mn < 200) { const float c = (mx + mn) / 2; mn = c - 100; mx = c + 100; }
        if(t1 - t0 < 1) t1 = t0 + 1;
        for(unsigned i = 0; i < n; i++) {
            const unsigned k = (V.xt_head - 1 - i) % XT_KEEP;
            const int x = 2 + (int)((V.xt[k].t - t0) / (t1 - t0) * (W - 6));
            const int y = bot - (int)((V.xt[k].off - mn) / (mx - mn) * (bot - top));
            px(x, y, 1); px(x + 1, y, 1);
            if(V.xt[k].db > -30) { px(x, y + 1, 1); px(x + 1, y + 1, 1); }
            if(i == 0) { px(x - 2, y, 1); px(x + 3, y, 1); px(x, y - 2, 1); px(x, y + 2, 1); }
        }
        tinyf(100, top, "%+d", (int)mx);
        tinyf(100, bot - 4, "%+d", (int)mn);
        const unsigned k = (V.xt_head - 1) % XT_KEEP;
        hline(0, W - 1, 48, true);
        textf(0, 50, false, "%+.1fHz", V.xt[k].off);
        tinyf(70, 51, "%.1fms", V.xt[k].dur);
        tinyf(100, 51, "%ddB", (int)V.xt[k].db);
    }
    tinyf(1, 59, "floor %d", (int)V.xt_floor);
    tinyf(64, 59, "%u ids", V.xt_ids);
}

static void draw_log(void)
{
    clear();
    header("LOG");
    char l[LOGN][22];
    unsigned head;
    portENTER_CRITICAL(&mux);
    memcpy(l, log_lines, sizeof(l));
    head = log_head;
    portEXIT_CRITICAL(&mux);
    for(int i = 0; i < LOGN - 1; i++) {
        const unsigned k = (head + 1 + i) % LOGN;
        text(0, 10 + i * 9, l[k], false);
    }
}

/* --------------------------------------------------------------- API */
void oled_log(const char *line)
{
    portENTER_CRITICAL(&mux);
    log_head = (log_head + 1) % LOGN;
    strlcpy(log_lines[log_head], line, sizeof(log_lines[0]));
    portEXIT_CRITICAL(&mux);
}
/* FB <n> <hex>: the framebuffer in 16 lines of 64 bytes (SH1106 page
 * layout: page n/2, columns (n%2)*64.., bit 0 = top row of the page). */
void oled_dump(void)
{
    static uint8_t copy[sizeof(fb)];
    memcpy(copy, fb, sizeof(fb));
    for(unsigned n = 0; n < 16; n++) {
        char hex[129];
        for(unsigned i = 0; i < 64; i++) snprintf(hex + 2 * i, 3, "%02x", copy[n * 64 + i]);
        node_emit("FB %u %s", n, hex);
    }
}
void oled_note(const char *s) { strlcpy(V.note, s, sizeof(V.note)); }
void oled_screen(const char *name)
{
    if(!strcmp(name, "next")) { screen = (screen + 1) % S_COUNT; return; }
    for(int i = 0; i < S_COUNT; i++) if(!strcmp(name, screen_names[i])) screen = i;
}

static void oled_task(void *arg)
{
    (void)arg;
    bool was_up = false, was_boot = false;
    vTaskDelay(pdMS_TO_TICKS(1500)); /* splash stays through radio and BLE bring-up */
    for(;;) {
        const bool up = !gpio_get_level(KEY_USER), boot = !gpio_get_level(KEY_BOOT);
        if((up && !was_up) || (boot && !was_boot)) screen = (screen + 1) % S_COUNT;
        was_up = up; was_boot = boot;
        switch(screen) {
        case S_HOME: draw_home(); break;
        case S_WD: draw_wd(); break;
        case S_WATCH: draw_watch(); break;
        case S_SURVEY: draw_survey(); break;
        case S_CENSUS: draw_census(); break;
        default: draw_log(); break;
        }
        flush();
        vTaskDelay(pdMS_TO_TICKS(150));
    }
}

void oled_init(void)
{
    gpio_config(&(gpio_config_t){.pin_bit_mask = (1ULL << KEY_USER) | (1ULL << KEY_BOOT), .mode = GPIO_MODE_INPUT,
                                 .pull_up_en = GPIO_PULLUP_ENABLE});
    i2c_master_bus_handle_t bus;
    i2c_master_bus_config_t bc = {.i2c_port = 0, .sda_io_num = CONFIG_LRIQ_SDA, .scl_io_num = CONFIG_LRIQ_SCL,
                                  .clk_source = I2C_CLK_SRC_DEFAULT, .glitch_ignore_cnt = 7,
                                  .flags.enable_internal_pullup = true};
    if(i2c_new_master_bus(&bc, &bus)) return;
    if(i2c_master_probe(bus, 0x3C, 50)) { printf("oled: no SH1106 at 0x3C\n"); return; }
    i2c_device_config_t dc = {.dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = 0x3C, .scl_speed_hz = 400000};
    if(i2c_master_bus_add_device(bus, &dc, &dev)) return;
    static const uint8_t init[] = {0xAE, 0xD5, 0x80, 0xA8, 0x3F, 0xD3, 0x00, 0x40, 0xAD, 0x8B, 0xA1, 0xC8,
                                   0xDA, 0x12, 0x81, 0xCF, 0xD9, 0x22, 0xDB, 0x40, 0x32, 0xA4, 0xA6};
    if(cmd(init, sizeof(init))) { printf("oled: init failed\n"); return; }
    ok = true;
    draw_splash("radio power");
    static const uint8_t on[] = {0xAF};
    cmd(on, 1);
    xTaskCreatePinnedToCore(oled_task, "node_oled", 4096, NULL, 2, NULL, 0);
}
