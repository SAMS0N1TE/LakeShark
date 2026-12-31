/* RTL_TCP: this board's receiver, handed to SDR++, GQRX or any other program
   that speaks rtl_tcp. The screen shows the far end's view: where to connect,
   what the program tuned, the spectrum of the samples it is being sent, how
   the stream keeps up, what it asked for, and who has been here. */
#include "../../ls_slide.h"
#include "scr_sq_kit.h"
#include "../../ls_tui_screen.h"
#include "../../ls_tui_ui.h"
#include "../../ls_keyboard.h"
#include "../../ls_calls.h"
#include "../../ls_hills.h"
#include "../../ls_radio_panel.h"
#include "../../ls_waterfall.h"
#include "../../ls_pixel_wf.h"
#include "../../rtltcp/rtltcp_server.h"
#include "ls_lora.h"
#include "lr_wf_session.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *lora_name(void) { return lr_wf_sx() ? "SX1262" : "LR2021"; }

enum { K_ON, K_SOURCE, K_PORT, K_ONLY, KEYS };

typedef struct {
    rtltcp_status_t st;
    rtltcp_seen_t seen;
    ls_pwf_t wf;
    uint32_t iq_seq, looks;
    float db[RTLTCP_FFT_N], top[RTLTCP_FFT_N], fresh[RTLTCP_FFT_N], work[2 * RTLTCP_FFT_N], rate[RTLTCP_RATE_N];
    float ground;
    uint32_t hz, rate_hz;       /* what db[] was measured at */
    uint8_t iq[2 * RTLTCP_FFT_N];
} view_t;

static view_t *V;
static int focus = -1, slot;
static char feedback[80], port_text[8], only_text[20];

static uint8_t A(int hue) { return ls_ink_hue(TUI_ATTR(hue, TUI_BLACK)); }
static uint8_t B(int hue) { return ls_ink_hue(TUI_ATTR(hue | TUI_BRIGHT, TUI_BLACK)); }

static void put_r(tui_surface *sf, tui_rect c, int xe, int y, uint8_t at, const char *s)
{
    tui_put_str(sf, c, xe - (int)strlen(s), y, s, at);
}

/* A frame with its name on the rule and one live figure at the other end;
   the inside comes back. */
static tui_rect pane(tui_surface *sf, tui_rect r, const char *name, int hue, const char *right, uint8_t at)
{
    ls_panel_box(sf, r, name, (uint8_t)hue);
    if (right && right[0] && r.w > (int)(strlen(right) + strlen(name)) + 8) {
        char t[40];
        snprintf(t, sizeof(t), " %s ", right);
        put_r(sf, r, r.x + r.w - 2, r.y, at, t);
    }
    return tui_rect_make(r.x + 2, r.y + 1, r.w - 4, r.h - 2);
}

static void ago(char *out, size_t n, uint32_t s)
{
    if (s < 60) snprintf(out, n, "%" PRIu32 "s", s);
    else if (s < 3600) snprintf(out, n, "%" PRIu32 "m", s / 60);
    else snprintf(out, n, "%" PRIu32 "h%02" PRIu32, s / 3600, s / 60 % 60);
}
static void size_text(char *out, size_t n, uint64_t b)
{
    if (b >= 1000000000ull) snprintf(out, n, "%.2f GB", (double)b / 1e9);
    else if (b >= 1000000ull) snprintf(out, n, "%.0f MB", (double)b / 1e6);
    else snprintf(out, n, "%.0f KB", (double)b / 1e3);
}
static void ip_text(char *out, size_t n, uint32_t a)
{
    snprintf(out, n, "%u.%u.%u.%u", (unsigned)(a & 255u), (unsigned)(a >> 8 & 255u), (unsigned)(a >> 16 & 255u), (unsigned)(a >> 24));
}

/* ---- keys ----------------------------------------------------------------- */

static void rate_text(char *out, size_t n, uint32_t hz)
{
    if (!hz) snprintf(out, n, "--");
    else if (hz >= 1000000u) snprintf(out, n, "%u.%03u MS/s", (unsigned)(hz / 1000000u), (unsigned)(hz / 1000u % 1000u));
    else snprintf(out, n, "%u.%u kS/s", (unsigned)(hz / 1000u), (unsigned)(hz / 100u % 10u));
}

static void port_done(const char *value)
{
    const int p = atoi(value);
    if (p < 1 || p > 65535) snprintf(feedback, sizeof(feedback), "Port must be 1 to 65535");
    else if (!rtltcp_set_port((uint16_t)p)) snprintf(feedback, sizeof(feedback), "Turn the server off to change the port");
}

static void action(int i)
{
    rtltcp_status_t st;
    rtltcp_get_status(&st);
    feedback[0] = 0;
    if (i == K_ON) {
        if (st.on) rtltcp_stop();
        else if (!rtltcp_start(0, st.rtl, feedback, sizeof(feedback)) && !feedback[0]) snprintf(feedback, sizeof(feedback), "Could not start");
    } else if (i == K_SOURCE) {
        if (st.rtl && !lr_wf_available()) snprintf(feedback, sizeof(feedback), "The LoRa radio here has no I/Q");
        else if (!rtltcp_set_source(!st.rtl)) snprintf(feedback, sizeof(feedback), "In use: the source changes for the next client");
    } else if (i == K_PORT) {
        if (st.on) snprintf(feedback, sizeof(feedback), "Turn the server off to change the port");
        else { snprintf(port_text, sizeof(port_text), "%u", st.port); ls_keyboard_open("PORT / 1 TO 65535", port_text, 5, port_done); }
    } else if (i == K_ONLY) {
        const char *who = st.client ? st.peer : st.last_peer;
        if (st.only[0]) rtltcp_set_only(NULL);
        else if (!who[0]) snprintf(feedback, sizeof(feedback), "Connect once, then this lets only that computer in");
        else rtltcp_set_only(who);
    }
}

/* ---- the samples ---------------------------------------------------------- */

static int by_level(const void *a, const void *b) { const float d = *(const float *)a - *(const float *)b; return d < 0 ? -1 : d > 0; }

/* Ask for a block, and take the last one asked for into the picture. */
static void look(void)
{
    rtltcp_watch_t *w = rtltcp_watch();
    if (!V->st.client) { V->looks = 0; return; }
    if (V->hz != V->st.hz || V->rate_hz != V->st.rate_hz) {
        /* Another band: the lines so far, and a block taken before the move,
           would stand at the wrong frequencies. */
        V->looks = 0; V->hz = V->st.hz; V->rate_hz = V->st.rate_hz;
        if (V->wf.img) ls_pwf_clear(&V->wf);
        rtltcp_watch_take(w, V->iq, &V->iq_seq);
        rtltcp_watch_want(w);
        return;
    }
    if (rtltcp_watch_take(w, V->iq, &V->iq_seq)) {
        rtltcp_spectrum(V->iq, V->fresh, V->work);
        for (int i = 0; i < RTLTCP_FFT_N; i++) {
            V->db[i] = V->looks ? V->db[i] + (V->fresh[i] - V->db[i]) * 0.3f : V->fresh[i];
            V->top[i] = V->looks && V->top[i] - 0.15f > V->db[i] ? V->top[i] - 0.15f : V->db[i];
        }
        memcpy(V->work, V->db, sizeof(V->db));
        qsort(V->work, RTLTCP_FFT_N, sizeof(float), by_level);
        const float g = V->work[RTLTCP_FFT_N * 2 / 5];
        V->ground = V->looks ? V->ground + (g - V->ground) * 0.1f : g;
        V->looks++;
        if (V->wf.img) {
            uint8_t *line = ls_pwf_push(&V->wf);
            for (int i = 0; line && i < RTLTCP_FFT_N; i++) {
                const float f = (V->fresh[i] - V->ground + 1.0f) * 255.0f / 45.0f;
                line[i] = (uint8_t)(f < 0 ? 0 : f > 255 ? 255 : f);
            }
        }
    }
    rtltcp_watch_want(w);
}

static void fall(tui_surface *sf, tui_rect r)
{
    ls_ink_keep(r);
    if (r.w < 4 || r.h < 2 || !ls_tui_has_images()) return;
    int cw = 0, ch = 0;
    ls_tui_geometry(NULL, NULL, &cw, &ch);
    if (cw <= 0 || ch <= 0) { cw = 10; ch = 17; }
    const bool fresh = !V->wf.img || V->wf.w != r.w * cw || V->wf.h != r.h * ch;
    if (!ls_pwf_size(&V->wf, LS_PWF_DOWN, r.w * cw, r.h * ch, RTLTCP_FFT_N)) return;
    if (fresh) {
        ls_pwf_stop_t pal[8];
        ls_pwf_clear(&V->wf);
        if (V->wf.w > RTLTCP_FFT_N) ls_pwf_axis_lerp(&V->wf, 0, RTLTCP_FFT_N - 1);
        else ls_pwf_axis_even(&V->wf, 0, RTLTCP_FFT_N - 1);
        ls_pwf_colours(&V->wf, pal, ls_wf_smooth_stops(0, pal), 0, 255);
    }
    ls_pwf_compose(&V->wf, esp_timer_get_time(), 50000);
    ls_pwf_show(&V->wf, sf, r);
}

/* ---- the panes ------------------------------------------------------------ */

static void draw_door(tui_surface *sf, tui_rect r)
{
    const rtltcp_status_t *s = &V->st;
    const int hue = s->client ? TUI_GREEN : s->on ? TUI_CYAN : TUI_WHITE;
    char t[64];
    ago(t, sizeof(t), (uint32_t)s->seconds);
    const tui_rect in = pane(sf, r, s->client ? "CONNECTED" : s->on ? "OPEN" : "OFF", hue, s->client ? t : "", B(TUI_WHITE));
    const char *ip = s->ip[0] ? s->ip : "no network";
    int y = in.y;
    if (in.h >= 4 && s->ip[0]) {
        const int n = (int)strlen(ip);
        int w = 0;
        for (int i = 0; i < n; i++) w += ip[i] == '.' ? 2 : 4;
        if (w <= in.w) { ls_calls_big_text(sf, in, in.x, y, ip, s->on ? B(hue) : A(TUI_WHITE)); y += 3; ip = ""; }
    }
    int x = in.x;
    if (ip[0]) { tui_put_str(sf, in, x, y, ip, s->ip[0] ? B(TUI_WHITE) : B(TUI_YELLOW)); x += (int)strlen(ip) + 2; }
    snprintf(t, sizeof(t), "port %u", s->port);
    tui_put_str(sf, in, x, y, t, B(TUI_WHITE));
    if (s->client) snprintf(t, sizeof(t), "to %s", s->peer);
    else if (s->only[0]) snprintf(t, sizeof(t), "for %s", s->only);
    else snprintf(t, sizeof(t), "%s", !s->on ? "closed" : s->listening ? "open to anyone here" : "opening");
    put_r(sf, in, in.x + in.w, y, s->client || s->only[0] ? B(TUI_GREEN) : s->on ? B(TUI_YELLOW) : LS_ATTR_DIM, t);
}

static void draw_radio(tui_surface *sf, tui_rect r)
{
    const rtltcp_status_t *s = &V->st;
    const bool lost = s->rtl && !s->rtl_present;
    const tui_rect in = pane(sf, r, "RECEIVER", TUI_YELLOW, s->rtl ? lost ? "RTL-SDR NOT PLUGGED IN" : "RTL-SDR" : lora_name(), lost ? B(TUI_RED) : B(TUI_WHITE));
    char f[24], t[48];
    snprintf(f, sizeof(f), "%" PRIu32 ".%03" PRIu32, s->hz / 1000000u, s->hz / 1000u % 1000u);
    int x = in.x, y = in.y;
    if (in.h >= 3) { x = ls_calls_big_text(sf, in, x, y, f, s->client ? B(TUI_YELLOW) : A(TUI_YELLOW)) + 1; tui_put_str(sf, in, x, y, "MHz", LS_ATTR_DIM); y++; }
    else { snprintf(t, sizeof(t), "%s MHz", f); tui_put_str(sf, in, x, y, t, B(TUI_YELLOW)); if (in.h > 1) y++; else x += (int)strlen(t) + 2; }
    const uint32_t rate = s->rate_hz ? s->rate_hz : s->rtl ? 2048000u : RTLTCP_LR_RATE_HZ;
    if (rate >= 1000000u) snprintf(t, sizeof(t), "%.3f MHz wide", rate / 1e6);
    else snprintf(t, sizeof(t), "%.0f kHz wide", rate / 1e3);
    tui_put_str(sf, in, x, y, t, s->client ? B(TUI_CYAN) : A(TUI_CYAN));
    if (!s->client) return;
    if (!s->rtl) snprintf(t, sizeof(t), "gain set by the chip");
    else if (s->gain_manual) snprintf(t, sizeof(t), "gain %d.%d dB  %+d ppm", (int)(s->gain_tenths / 10), abs((int)(s->gain_tenths % 10)), (int)s->ppm);
    else snprintf(t, sizeof(t), "gain automatic  %+d ppm", (int)s->ppm);
    if (in.h >= 3) tui_put_str(sf, in, x, y + 1, t, A(TUI_WHITE));
    else if (in.h > 1) put_r(sf, in, in.x + in.w, y, A(TUI_WHITE), t);
}

/* Where each radio reaches, on a scale that doubles, with what lives there. */
static int band_x(tui_rect r, float mhz) { return r.x + (int)(log2f(mhz / 20.0f) / log2f(3000.0f / 20.0f) * (r.w - 1) + 0.5f); }
static void draw_reach(tui_surface *sf, tui_rect r)
{
    static const struct { const char *name; float mhz; uint8_t hue; } LIFE[] = {
        {"CB", 27.2f, TUI_WHITE}, {"6M", 52, TUI_GREEN}, {"FM", 98, TUI_YELLOW}, {"AIR", 127, TUI_CYAN}, {"2M", 146, TUI_GREEN},
        {"SEA", 159, TUI_BLUE}, {"MIL AIR", 300, TUI_CYAN}, {"SONDES", 403, TUI_MAGENTA}, {"433", 433.9f, TUI_YELLOW}, {"70CM", 445, TUI_GREEN},
        {"TV", 550, TUI_BLUE}, {"P25", 855, TUI_RED}, {"915", 915, TUI_YELLOW}, {"PLANES", 1090, TUI_CYAN}, {"L BAND", 1545, TUI_MAGENTA},
        {"HRPT", 1700, TUI_WHITE}, {"2.4", 2440, TUI_RED},
    };
    const tui_rect in = pane(sf, r, "REACH", TUI_MAGENTA, "", 0);
    if (in.h < 6 || in.w < 30) return;
    const int air = (in.h - 13) / 2 > 0 ? (in.h - 13) / 2 : 0;
    const struct { const char *name; float lo, hi; bool rtl; } RADIO[2] = { {"RTL-SDR", 24, 1766, true},
        {lora_name(), lr_wf_sx() ? 150 : 84, lr_wf_sx() ? 960 : 2740, false} };
    for (int i = 0; i < 2; i++) {
        const bool on = RADIO[i].rtl == V->st.rtl;
        const int a = band_x(in, RADIO[i].lo), b = band_x(in, RADIO[i].hi), y = in.y + (air > 1) + i * (air > 0 ? 3 : 2);
        const uint8_t at = on ? B(TUI_GREEN) : LS_ATTR_DIM;
        for (int x = a; x <= b; x++) tui_put_char(sf, in, x, y + 1, x == a ? '[' : x == b ? ']' : '=', at);
        char t[48];
        snprintf(t, sizeof(t), "%s  %.0f to %.0f MHz  %s wide", RADIO[i].name, (double)RADIO[i].lo, (double)RADIO[i].hi, RADIO[i].rtl ? "up to 3.2 MHz" : "125 kHz");
        tui_put_str(sf, in, in.x + (int)strlen(t) + a - in.x <= in.x + in.w ? a : in.x, y, t, on ? B(TUI_WHITE) : LS_ATTR_DIM);
    }
    const int rule = in.y + 5 + air;
    tui_hline(sf, in, in.x, rule, in.w, '-', LS_ATTR_FAINT);
    int end[24];
    const int rows = in.y + in.h - rule - 2 < 24 ? in.y + in.h - rule - 2 : 24;
    for (int i = 0; i < 24; i++) end[i] = in.x - 1;
    for (int k = 0; k < 7; k++) {
        static const int MARK[7] = {30, 50, 100, 200, 500, 1000, 2000};
        const int x = band_x(in, (float)MARK[k]);
        char t[8];
        snprintf(t, sizeof(t), "%d", MARK[k]);
        tui_put_char(sf, in, x, rule, '+', A(TUI_WHITE));
        tui_put_str(sf, in, x, rule + 1, t, LS_ATTR_DIM);
    }
    for (unsigned i = 0; i < sizeof(LIFE) / sizeof(LIFE[0]); i++) {
        const int n = (int)strlen(LIFE[i].name);
        const int at = band_x(in, LIFE[i].mhz);
        const int x = at + n > in.x + in.w ? in.x + in.w - n : at;
        for (int k = 0; k < rows; k++) {
            if (x <= end[k] + 1) continue;
            for (int j = 0; j < k; j++) if (end[j] < at) tui_put_char(sf, in, at, rule + 2 + j, '|', LS_ATTR_FAINT);
            tui_put_str(sf, in, x, rule + 2 + k, LIFE[i].name, B(LIFE[i].hue));
            end[k] = x + n - 1;
            break;
        }
    }
}

static void draw_join(tui_surface *sf, tui_rect r);
static void draw_air(tui_surface *sf, tui_rect r)
{
    if (!V->st.client) {
        const int join = r.h >= 22 ? 8 : r.h >= 18 ? r.h - 14 : 0;
        draw_reach(sf, tui_rect_make(r.x, r.y, r.w, r.h - join));
        if (join) draw_join(sf, tui_rect_make(r.x, r.y + r.h - join, r.w, join));
        return;
    }
    int best = -1;
    for (int i = 4; V->looks && i < RTLTCP_FFT_N - 4; i++) if (best < 0 || V->db[i] > V->db[best]) best = i;
    const double wide = V->rate_hz, first = V->hz - wide / 2;
    char t[48] = "";
    if (best >= 0 && V->db[best] - V->ground > 8) snprintf(t, sizeof(t), "PEAK %.3f  %.0f dB", (first + wide * best / RTLTCP_FFT_N) / 1e6, (double)(V->db[best] - V->ground));
    const tui_rect in = pane(sf, r, "WHAT IT HEARS", TUI_CYAN, t, B(TUI_YELLOW));
    if (in.h < 5) return;
    if (!V->looks) { tui_put_str(sf, in, in.x + (in.w - 24) / 2, in.y + in.h / 2, "waiting for first samples", A(TUI_CYAN)); return; }
    const int sh = in.h < 9 ? in.h - 2 : in.h * 2 / 5 < 5 ? 5 : in.h * 2 / 5;
    float hi = V->ground + 25;
    for (int i = 0; i < RTLTCP_FFT_N; i++) if (V->top[i] + 3 > hi) hi = V->top[i] + 3;
    /* The loudest bin of each dot, so a thin carrier is never between two. */
    const int dots = in.w * 2 < RTLTCP_FFT_N ? in.w * 2 : RTLTCP_FFT_N;
    float *lv = V->work, *tp = V->work + RTLTCP_FFT_N;
    for (int d = 0; d < dots; d++) {
        lv[d] = tp[d] = -200;
        for (int i = d * RTLTCP_FFT_N / dots; i < (d + 1) * RTLTCP_FFT_N / dots; i++) {
            if (V->db[i] > lv[d]) lv[d] = V->db[i];
            if (V->top[i] > tp[d]) tp[d] = V->top[i];
        }
    }
    ls_hills(sf, tui_rect_make(in.x, in.y, in.w, sh), lv, tp, dots, V->ground - 2, hi, 0);
    tui_hline(sf, in, in.x, in.y + sh, in.w, '-', LS_ATTR_FAINT);
    const int fine = wide < 1000000 ? 3 : 1;
    for (int k = 0; k <= 4; k++) tui_put_char(sf, in, in.x + k * (in.w - 1) / 4, in.y + sh, '+', A(TUI_WHITE));
    snprintf(t, sizeof(t), "%.*f", fine, first / 1e6);
    tui_put_str(sf, in, in.x, in.y + sh + 1, t, LS_ATTR_DIM);
    snprintf(t, sizeof(t), "%.3f", V->hz / 1e6);
    tui_put_str(sf, in, in.x + (in.w - (int)strlen(t)) / 2, in.y + sh + 1, t, B(TUI_WHITE));
    snprintf(t, sizeof(t), "%.*f", fine, (first + wide) / 1e6);
    put_r(sf, in, in.x + in.w, in.y + sh + 1, LS_ATTR_DIM, t);
    fall(sf, tui_rect_make(in.x, in.y + sh + 2, in.w, in.h - sh - 2));
}

/* What to type into the program at the other end, ready to copy. */
static void draw_join(tui_surface *sf, tui_rect r)
{
    char at[40], t[64];
    snprintf(at, sizeof(at), "%s:%u", V->st.ip[0] ? V->st.ip : "ADDRESS", V->st.port);
    const tui_rect in = pane(sf, r, "CONNECT FROM", TUI_BLUE, at, V->st.on ? B(TUI_CYAN) : LS_ATTR_DIM);
    static const struct { const char *name, *fmt; } FROM[] = {
        {"SDR++", "RTL-TCP source, %s"}, {"GQRX", "rtl_tcp=%s"}, {"SDRangel", "RemoteTCPInput, %s"}, {"SDR#", "RTL-SDR TCP, %s"},
        {"rtl_433", "-d rtl_tcp:%s"}, {"Welle.io", "rtl_tcp, %s"},
    };
    for (int i = 0; i < (int)(sizeof(FROM) / sizeof(FROM[0])) && i < in.h; i++) {
        snprintf(t, sizeof(t), FROM[i].fmt, at);
        tui_put_str(sf, in, in.x, in.y + i, FROM[i].name, B(TUI_WHITE));
        tui_put_str(sf, in, in.x + 10, in.y + i, t, V->st.on ? B(TUI_CYAN) : A(TUI_CYAN));
    }
}

static void draw_flow(tui_surface *sf, tui_rect r)
{
    const rtltcp_status_t *s = &V->st;
    const uint32_t need = s->client ? s->rate_hz * 2u : 0;
    char t[56], z[16];
    snprintf(t, sizeof(t), need ? "%.2f of %.2f MB/s" : "", s->bytes_per_s / 1e6, need / 1e6);
    const bool behind = need && s->bytes_per_s < need / 10 * 9 && s->seconds > 3;
    const tui_rect in = pane(sf, r, "STREAM", behind ? TUI_RED : TUI_GREEN, t, behind ? B(TUI_RED) : B(TUI_GREEN));
    const int n = V->seen.rates, gh = in.h - 1;
    if (gh >= 1 && n >= 2) {
        float hi = need;
        for (int i = 0; i < RTLTCP_RATE_N; i++) {
            const int k = i - (RTLTCP_RATE_N - n);
            V->rate[i] = k >= 0 ? (float)V->seen.rate[k] : 0;
            if (V->rate[i] > hi) hi = V->rate[i];
        }
        ls_hills(sf, tui_rect_make(in.x, in.y, in.w, gh), V->rate, NULL, RTLTCP_RATE_N, 0, hi > 0 ? hi : 1, behind ? B(TUI_RED) : B(TUI_GREEN));
    } else if (gh >= 1) tui_hline(sf, in, in.x, in.y + gh - 1, in.w, '.', LS_ATTR_FAINT);
    const int y = in.y + in.h - 1;
    size_text(z, sizeof(z), s->sent_bytes);
    snprintf(t, sizeof(t), "%s sent", z);
    tui_put_str(sf, in, in.x, y, t, s->sent_bytes ? B(TUI_WHITE) : LS_ATTR_DIM);
    if (s->dropped_bytes) { size_text(z, sizeof(z), s->dropped_bytes); snprintf(t, sizeof(t), "%s lost", z); }
    else snprintf(t, sizeof(t), "none lost");
    put_r(sf, in, in.x + in.w, y, s->dropped_bytes ? B(TUI_RED) : A(TUI_GREEN), t);
    if (in.w >= 40) { const char *m = "2 min"; tui_put_str(sf, in, in.x + (in.w - 5) / 2, y, m, LS_ATTR_DIM); }
}

static void draw_talk(tui_surface *sf, tui_rect r)
{
    const uint32_t now = (uint32_t)(esp_timer_get_time() / 1000000);
    char t[56], w[12];
    snprintf(t, sizeof(t), V->st.commands ? "%" PRIu32 " THIS VISIT" : "", V->st.commands);
    const tui_rect in = pane(sf, r, "ASKED FOR", TUI_YELLOW, t, B(TUI_WHITE));
    for (int i = 0; i < V->seen.logs && i < in.h; i++) {
        const rtltcp_log_t *e = &V->seen.log[i];
        const bool did = rtltcp_log_text(e, t, sizeof(t));
        const bool person = e->id >= RTLTCP_LOG_CAME;
        ago(w, sizeof(w), now - e->at_s);
        const uint8_t at = person ? B(e->id == RTLTCP_LOG_CAME ? TUI_GREEN : e->id == RTLTCP_LOG_LEFT ? TUI_MAGENTA : TUI_RED) :
                           !did ? A(TUI_RED) : i ? A(TUI_WHITE) : B(TUI_WHITE);
        put_r(sf, in, in.x + 5, in.y + i, LS_ATTR_DIM, w);
        tui_put_str(sf, in, in.x + 7, in.y + i, t, at);
        if (!did && !person) snprintf(w, sizeof(w), "not done");
        else if (e->times > 1) snprintf(w, sizeof(w), "x%u", e->times);
        else continue;
        put_r(sf, in, in.x + in.w, in.y + i, did ? LS_ATTR_DIM : A(TUI_RED), w);
    }
    if (!V->seen.logs) tui_put_str(sf, in, in.x, in.y, "nothing yet", LS_ATTR_DIM);
}

static void draw_people(tui_surface *sf, tui_rect r)
{
    const uint32_t now = (uint32_t)(esp_timer_get_time() / 1000000);
    char t[32];
    snprintf(t, sizeof(t), V->st.refused_clients ? "%" PRIu32 " TURNED AWAY" : "", V->st.refused_clients);
    const tui_rect in = pane(sf, r, "BEEN HERE", TUI_MAGENTA, t, B(TUI_RED));
    for (int i = 0; i < V->seen.visits && i < in.h; i++) {
        const rtltcp_visit_t *v = &V->seen.visit[i];
        ip_text(t, sizeof(t), v->ip);
        tui_put_str(sf, in, in.x, in.y + i, t, !strcmp(t, V->st.only) ? B(TUI_GREEN) : B(TUI_WHITE));
        size_text(t, sizeof(t), v->bytes);
        put_r(sf, in, in.x + (in.w > 44 ? 27 : 25), in.y + i, A(TUI_CYAN), t);
        ago(t, sizeof(t), v->secs);
        if (in.w > 34) put_r(sf, in, in.x + 33, in.y + i, A(TUI_WHITE), t);
        ago(t, sizeof(t), now - v->at_s);
        if (in.w > 44) { strncat(t, " ago", sizeof(t) - strlen(t) - 1); put_r(sf, in, in.x + in.w, in.y + i, LS_ATTR_DIM, t); }
    }
    if (!V->seen.visits) tui_put_str(sf, in, in.x, in.y, "nobody yet", LS_ATTR_DIM);
}

/* ---- the frame ------------------------------------------------------------ */

static void enter(void)
{
    focus = -1;
    slot = 0;
    feedback[0] = 0;
    if (!V) V = heap_caps_calloc(1, sizeof(*V), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
}
static void leave(void)
{
    if (!V) return;
    ls_pwf_release(&V->wf);
    ls_pwf_free(&V->wf);
    heap_caps_free(V);
    V = NULL;
}

#if LS_HAS_SLIDES
/* The square glass: the address to type into the program, the way from the
   receiver to it with what flows, the figures, and the three keys. */
static void square(tui_surface *sf, tui_rect a, const rtltcp_status_t *st)
{
    snprintf(port_text, sizeof(port_text), "%u", st->port);
    const bool flow = st->client && st->bytes_per_s > 0, no_lr = !lr_wf_available(), bare = !st->rtl && no_lr;
    const bool gone = bare || (st->rtl && !st->rtl_present);
    char t[64], rate[24];
    const tui_rect in = tui_rect_make(a.x + 1, a.y, a.w - 2, a.h - 5);
    int y = in.y;
    const char *say = st->client ? "SENDING" : !st->on ? "OFF" : st->listening ? "LISTENING" : "WAITING FOR THE NETWORK";
    tui_put_str(sf, in, in.x, y, say, SQ_BRIGHT(st->client ? TUI_GREEN : st->on ? TUI_YELLOW : TUI_WHITE));
    if (st->ip[0]) snprintf(t, sizeof(t), "%s:%u", st->ip, st->port);
    else snprintf(t, sizeof(t), "port %u", st->port);
    tui_put_str(sf, in, in.x + in.w - (int)strlen(t), y, t, SQ_BRIGHT(TUI_CYAN));
    y += 2;
    /* receiver, this board, the program */
    const struct { const char *top, *low; uint8_t hue; bool lit; } box[3] = {
        { st->rtl ? "RTL-SDR" : lora_name(), gone ? "not there" : st->rtl ? "on USB" : "inside", gone ? TUI_RED : TUI_YELLOW, !gone },
        { "THIS BOARD", st->on ? "serving" : "off", TUI_CYAN, st->on },
        { "PROGRAM", st->client ? st->peer : "no one yet", TUI_MAGENTA, st->client },
    };
    static const uint8_t BW[3] = {11, 12, 16};
    int x = in.x;
    for (int i = 0; i < 3; i++) {
        const tui_rect b = tui_rect_make(x, y, BW[i], 4);
        const uint8_t hue = box[i].lit ? SQ_BRIGHT(box[i].hue) : SQ_INK(box[i].hue);
        ls_rframe(sf, in, b, box[i].lit ? '=' : '-', hue);
        tui_put_str(sf, b, b.x + (b.w - (int)strlen(box[i].top)) / 2, y + 1, box[i].top, SQ_BRIGHT(TUI_WHITE));
        snprintf(t, sizeof(t), "%.*s", b.w - 2, box[i].low);
        tui_put_str(sf, b, b.x + (b.w - (int)strlen(t)) / 2, y + 2, t, hue);
        x += BW[i];
        if (i < 2) { tui_put_str(sf, in, x, y + 1, flow ? "=>" : "--", flow ? SQ_BRIGHT(TUI_GREEN) : LS_ATTR_FAINT); x += 2; }
    }
    y += 5;
    /* how full the pipe is against what the program asked for */
    sq_rule(sf, in, y++, "FLOW", NULL, TUI_GREEN);
    const uint32_t want = st->rate_hz ? st->rate_hz * 2u : 0;
    int fill = want ? (int)((uint64_t)st->bytes_per_s * (uint64_t)in.w / want) : 0;
    if (fill > in.w) fill = in.w;
    for (int k = 0; k < in.w; k++) tui_put_char(sf, in, in.x + k, y, k < fill ? '=' : '.', k < fill ? SQ_BRIGHT(TUI_GREEN) : LS_ATTR_FAINT);
    y += 2;
    rate_text(rate, sizeof(rate), st->rate_hz);
    struct { const char *k; char v[40]; uint8_t hue; } row[7];
    int n = 0;
#define ROW(name, h, ...) do { row[n].k = name; row[n].hue = h; snprintf(row[n].v, sizeof(row[n].v), __VA_ARGS__); n++; } while (0)
    ROW("Speed", TUI_GREEN, "%u.%02u MB/s", (unsigned)(st->bytes_per_s / 1000000u), (unsigned)(st->bytes_per_s / 10000u % 100u));
    if (st->client) ROW("Tuned", TUI_YELLOW, "%u.%03u MHz at %s", (unsigned)(st->hz / 1000000u), (unsigned)(st->hz / 1000u % 1000u), rate);
    else ROW("Covers", TUI_YELLOW, "%s", st->rtl ? "24 to 1766 MHz" : "85 to 2740 MHz at 125 kS/s");
    ROW("Sent", TUI_CYAN, "%" PRIu64 " KB", st->sent_bytes / 1000u);
    ROW("Dropped", st->dropped_bytes ? TUI_RED : TUI_CYAN, "%" PRIu64 " B in %" PRIu32 " gaps", st->dropped_bytes, st->gaps);
    ROW("Turned away", TUI_CYAN, "%" PRIu32, st->refused_clients);
    if (!st->client && st->last_peer[0]) ROW("Last program", TUI_MAGENTA, "%.24s", st->last_peer);
#undef ROW
    for (int i = 0; i < n; i++, y++) {
        tui_put_str(sf, in, in.x, y, row[i].k, LS_ATTR_DIM);
        tui_put_str(sf, in, in.x + 14, y, row[i].v, SQ_BRIGHT(row[i].hue));
    }
    const char *note = feedback[0] ? feedback : st->note[0] ? st->note : bare ? "No receiver here: it takes an RTL-SDR" : gone && no_lr ? "Plug an RTL-SDR into the USB-A port" : gone && !st->on ? "No RTL-SDR on USB: SOURCE picks another"
                     : st->on ? "Open to anyone on this network" : "";
    ls_safe_line(sf, a, in.y + in.h - 1, note, SQ_BRIGHT(TUI_YELLOW));
    const ls_btn_t k[] = {
        { st->on ? "STOP" : "START", st->on ? "server on" : "server off", 's', st->on, false, false },
        { "SOURCE", st->rtl ? "RTL-SDR" : lora_name(), 'r', false, st->client || (st->rtl && no_lr), false },
        { "PORT", port_text, 'p', false, st->on, false },
    };
    ls_btn_bar_square(sf, tui_rect_make(a.x + 1, a.y + a.h - 4, a.w - 2, 4), k, 3, focus, LS_BTN_SLOT_SCREEN);
}
#endif

static void draw(tui_surface *sf, tui_rect a)
{
    if (ls_tui_is_square()) {
        rtltcp_status_t st;
        rtltcp_get_status(&st);
        if (sq_no_wifi_module()) {
            const char *const rows[][2] = { { "RECEIVER", st.rtl_present ? "RTL-SDR on USB" : "none on USB" }, { "SERVER", "off" } };
            sq_no_wifi_page(sf, a, rows, 2);
            return;
        }
#if LS_HAS_SLIDES
        square(sf, a, &st);
        return;
#endif
    }
    if (!V) { ls_panel_notice(sf, a, NULL, "Not enough memory for RTL_TCP", "Close an app and come back"); return; }
    if (a.w < 40 || a.h < 16) { ls_panel_notice(sf, a, NULL, "Enlarge the pane", NULL); return; }
    rtltcp_get_status(&V->st);
    rtltcp_watch_read(rtltcp_watch(), &V->seen);
    look();
    const rtltcp_status_t *s = &V->st;
    const bool wide = a.w >= 90;
    snprintf(port_text, sizeof(port_text), "%u", s->port);
    snprintf(only_text, sizeof(only_text), "%s", s->only[0] ? s->only : "ANYONE");
    const ls_btn_t k[KEYS] = {
        { s->on ? "STOP" : "START", s->on ? "ON" : "OFF", 's', s->on, false, false },
        { "SOURCE", s->rtl ? "RTL-SDR" : lora_name(), 'r', false, s->client, false },
        { "PORT", port_text, 'p', false, s->on, false },
        { "LET IN", wide || !s->only[0] ? only_text : strrchr(only_text, '.') ? strrchr(only_text, '.') : only_text, 'l', s->only[0] != 0, !s->only[0] && !s->client && !s->last_peer[0], false },
    };
    const char *news = feedback[0] ? feedback : s->on || !s->client ? s->note : "";
    const int kh = wide ? 4 : 6;
    tui_rect r = tui_rect_make(a.x, a.y, a.w, a.h - kh - 1);
    if (ls_tui_compact()) {             /* a desk window: the keys are the toolbar, the news the status bar */
        const int bh = ls_btn_raised_height(a, KEYS);
        ls_btn_bar_raised(sf, tui_rect_make(a.x, a.y, a.w, bh), k, KEYS, focus);
        r = tui_rect_make(a.x, a.y + bh, a.w, a.h - bh);
        ls_tui_status_set(news, NULL);
    }
    if (wide) {
        const int side = a.w * 2 / 5 < 44 ? 44 : a.w * 2 / 5;
        draw_door(sf, tui_rect_make(r.x, r.y, side, 6));
        draw_radio(sf, tui_rect_make(r.x + side, r.y, r.w - side, 5));
        draw_air(sf, tui_rect_make(r.x + side, r.y + 5, r.w - side, r.h - 5));
        const int left = r.h - 6, flow = left >= 18 ? 6 : 5, people = left - flow >= 12 ? 5 : 4;
        draw_flow(sf, tui_rect_make(r.x, r.y + 6, side, flow));
        draw_talk(sf, tui_rect_make(r.x, r.y + 6 + flow, side, left - flow - people));
        draw_people(sf, tui_rect_make(r.x, r.y + r.h - people, side, people));
    } else if (r.h < 34) {
        draw_door(sf, tui_rect_make(r.x, r.y, r.w, 3));
        draw_radio(sf, tui_rect_make(r.x, r.y + 3, r.w, 4));
        const int low = r.h >= 22 ? 4 : 0;
        draw_air(sf, tui_rect_make(r.x, r.y + 7, r.w, r.h - 7 - low));
        if (low) draw_flow(sf, tui_rect_make(r.x, r.y + r.h - low, r.w, low));
    } else {
        const int talk = r.h >= 56 ? 11 : 8, people = r.h >= 56 ? 6 : 4, flow = r.h >= 50 ? 7 : 5;
        const int air = r.h - 11 - talk - people - flow;
        int y = r.y;
        draw_door(sf, tui_rect_make(r.x, y, r.w, 6)); y += 6;
        draw_radio(sf, tui_rect_make(r.x, y, r.w, 5)); y += 5;
        draw_air(sf, tui_rect_make(r.x, y, r.w, air)); y += air;
        draw_flow(sf, tui_rect_make(r.x, y, r.w, flow)); y += flow;
        draw_talk(sf, tui_rect_make(r.x, y, r.w, talk)); y += talk;
        draw_people(sf, tui_rect_make(r.x, y, r.w, people));
    }
    if (ls_tui_compact()) return;
    ls_safe_line(sf, a, a.y + a.h - kh - 1, news, feedback[0] ? B(TUI_YELLOW) : LS_ATTR_DIM);
    static const uint8_t HUES[KEYS] = { TUI_GREEN, TUI_YELLOW, TUI_CYAN, TUI_MAGENTA };
    ls_btn_bar_grid_slot(sf, tui_rect_make(a.x, a.y + a.h - kh, a.w, kh), k, KEYS, focus, 0, 1, HUES);
}

static bool key(ls_tk_t k, char c)
{
    if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
    if (k == LS_TK_TAB || k == LS_TK_LEFT || k == LS_TK_RIGHT) { ls_btn_navigate(k, &slot, &focus, false); return true; }
    if (k == LS_TK_ENTER) { if (focus >= 0 && ls_btn_enabled(0, focus)) action(focus); return true; }
    if (k != LS_TK_CHAR) return false;
    const char *p = c ? strchr("srpl", c) : NULL;
    if (!p) return false;
    action((int)(p - "srpl"));
    return true;
}

static bool touch(int x, int y)
{
    const int i = ls_btn_hit(x, y);
    if (i >= 0 && ls_btn_enabled(0, i)) action(i);
    return true;
}

const ls_tui_screen_t ls_scr_rtltcp = { .name = "RTL_TCP", .enter = enter, .leave = leave, .draw = draw, .key = key, .touch = touch };
