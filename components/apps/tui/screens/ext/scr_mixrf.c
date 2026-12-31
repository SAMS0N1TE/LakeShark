/* MIX-RF: the keyboard board's three radios, each under its own antenna.
 *
 *   DECK     all three at once: what each one hears, on the bus they share.
 *   SUB-GHZ  the CC1101. Sweep a band, tap a peak to stay on it, watch its
 *            level, catch the burst it sends and send it again.
 *   2.4 GHZ  the nRF24. Where the band is busy and where it is quiet, and
 *            packets from an address you know.
 *   NFC      the ST25R3916. A reader's field, a card, and what it holds.
 *
 * The radios start with the page and rest when you leave: no probe, no mode
 * to stop by hand. Everything that moves here is a reading; a radio that
 * another app holds says who has it.
 */
#include "../../ls_tui_screen.h"
#include "../../ls_slide.h"
#include "../../ls_tui_ui.h"
#include "../../ls_deskui.h"
#include "../../ls_deskframe.h"
#include "../../ls_radio_panel.h"
#include "../../ls_field.h"
#include "../../ls_picker.h"
#include "../../ls_numpad.h"
#include "../../ls_keyboard.h"
#include "../../ls_radio_select.h"
#include "../../ls_options.h"
#include "../../ls_calls.h"
#include "../../ls_hills.h"
#include "../../ls_waterfall.h"
#include "../../ls_pixel_wf.h"
#include "ls_mixrf.h"
#include "ls_mixrf_control.h"
#include "ls_nfc.h"
#include "nfc_tags.h"
#include "esp_timer.h"
#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#endif
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "ls_textpack.h"

#define A(c) TUI_ATTR((c), TUI_BLACK)
#define B(c) TUI_ATTR((c) | TUI_BRIGHT, TUI_BLACK)
extern const ls_tui_screen_t ls_scr_nfc;

enum { PG_DECK, PG_SUB, PG_24, PG_NFC, PG_N };
static const char *const PAGE[PG_N] = {"DECK", "SUB-GHZ", "2.4 GHZ", "NFC"};
static const char *const PAGE_ART[PG_N] = {"|=|=|", "((|))", "_/\\_/\\_", "[(o)]"};
static const uint8_t HUE[PG_N] = {TUI_GREEN, TUI_YELLOW, TUI_CYAN, TUI_MAGENTA};

/* What a band sweep covers: first, step, bins. All inside one of the chip's
   three ranges, and never across 400 MHz, where the antenna path changes. */
static const struct { const char *name; uint32_t first, step; uint8_t bins; uint16_t bw; } BAND[] = {
    {"433", 431920000, 62500, 64, 102},   {"915", 902000000, 412500, 64, 406},
    {"315", 313000000, 62500, 64, 102},   {"868", 866400000, 62500, 64, 102},
    {"300-348", 300000000, 760000, 64, 650}, {"400-464", 400000000, 1010000, 64, 650},
    {"779-928", 779000000, 2360000, 64, 650},
};
#define BANDS ((int)(sizeof(BAND) / sizeof(BAND[0])))
#define SPAN_N 64
#define FALL_N 32

/* Settings outlive the page; the readings live in PSRAM with it. */
static uint8_t page, band;
static uint32_t hold_hz;                    /* 0 sweeps the band */
static ls_mixrf_profile_t prof = {false, 650, 3800};
static bool paused, packets_on;
static uint8_t pkt_ch = 76, pkt_len = 8;
static uint32_t pkt_addr = 0xe7e7e7;
static int8_t send_dbm = 10;
static bool card_suite;
static int focus = -1, slot;
static char said[72];
static uint32_t said_ms;

typedef struct {
    ls_mixrf_status_t st;
    ls_mixrf_spectrum_t sp;
    float top[SPAN_N];                      /* the loudest each bin has been */
    bool have_sp;
    ls_mixrf_level_t lev[128];
    int nlev;
    ls_mixrf_row_t row[FALL_N];
    int nrow;
    uint16_t busy[LS_MIXRF_CHANNELS];       /* hits in the rows held */
    ls_mixrf_nfc_point_t pt[64];
    int npt;
    ls_mixrf_burst_t burst;
    bool have_burst;
    uint32_t caught[48];                    /* when the last bursts came */
    int ncaught;
    ls_mixrf_packet_t pkt[16];
    int npkt;
    nfct_card_t card;                   /* the last one read, whole: its page is drawn while the next is read */
    bool have_tag, card_was;
    ls_pwf_t wf;
    int wf_of;                              /* the page the picture belongs to */
    uint32_t wf_key;
    float ground;                           /* the band's quiet level, dBm */
    uint32_t polled, asked;
    uint32_t want;                          /* the modes last asked for */
    tui_rect tab[PG_N], rack[3], plot;
    int tap[3];                             /* the row each radio joins the bus */
    float scratch[LS_MIXRF_CHANNELS];
} mx_t;
static mx_t *V;

static uint32_t now_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000); }
/* Milliseconds since a reading; 0 for one stamped a moment ahead of us. */
static uint32_t since(uint32_t ms) { const int32_t d = (int32_t)(now_ms() - ms); return d > 0 ? (uint32_t)d : 0; }
static void say(const char *f, ...) __attribute__((format(printf, 1, 2)));
static void say(const char *f, ...)
{
    va_list v; va_start(v, f); vsnprintf(said, sizeof(said), f, v); va_end(v);
    said_ms = now_ms();
}
static int put(tui_surface *sf, tui_rect c, int x, int y, uint8_t at, const char *f, ...)
    __attribute__((format(printf, 6, 7)));
static int put(tui_surface *sf, tui_rect c, int x, int y, uint8_t at, const char *f, ...)
{
    char t[128];
    va_list v; va_start(v, f); vsnprintf(t, sizeof(t), f, v); va_end(v);
    tui_put_str(sf, c, x, y, t, at);
    return (int)strlen(t);
}
static void put_r(tui_surface *sf, tui_rect c, int xe, int y, uint8_t at, const char *s)
{
    tui_put_str(sf, c, xe - (int)strlen(s), y, s, at);
}
static void put_c(tui_surface *sf, tui_rect c, int y, uint8_t at, const char *s)
{
    tui_put_str(sf, c, c.x + (c.w - (int)strlen(s)) / 2, y, s, at);
}

/* ---- the radios ----------------------------------------------------------- */

static bool cc_taken(void) { return V->st.cc_owner != LS_MIXRF_OWNER_NONE && V->st.cc_owner != LS_MIXRF_OWNER_MONITOR; }
static bool nrf_taken(void) { return V->st.scan_owner != LS_MIXRF_OWNER_NONE && V->st.scan_owner != LS_MIXRF_OWNER_MONITOR; }
static bool wants_cc(void) { return page == PG_DECK || page == PG_SUB; }
static bool wants_nrf(void) { return page == PG_DECK || page == PG_24; }
static bool wants_nfc(void) { return page == PG_DECK || page == PG_NFC; }

/* Ask for what the page shows. Asked again only when the page's wish
   changes, or a radio that should run has gone quiet for a second. */
static void run(void)
{
    const ls_mixrf_status_t *s = &V->st;
    if (!s->ready || s->busy || card_suite) return;
    if (paused) {
        if (V->want) { ls_mixrf_stop(); V->want = 0; }
        return;
    }
    const uint32_t want = 1u | (uint32_t)page << 1 | (uint32_t)band << 4 | (uint32_t)prof.fsk << 8 |
                          (uint32_t)packets_on << 9 | (uint32_t)(hold_hz / 1000 + prof.bw_khz + prof.bps) << 10;
    const bool cc_idle = wants_cc() && s->cc && !cc_taken() && !s->sweeping && !s->receive_requested && !s->transmitting;
    const bool nrf_idle = wants_nrf() && s->nrf && !nrf_taken() && !s->scan_requested && !s->packets;
    const bool nfc_idle = wants_nfc() && s->nfc && !s->card_requested && !s->nfc_requested && !s->tag_busy;
    const uint32_t t = now_ms();
    if (want == V->want && !((cc_idle || nrf_idle || nfc_idle) && t - V->asked > 1000)) return;
    if (want != V->want) ls_mixrf_stop();
    V->want = want;
    V->asked = t;
    if (wants_cc() && s->cc && !cc_taken()) {
        if (hold_hz) ls_mixrf_listen(hold_hz, true, prof);
        else {
            const ls_mixrf_profile_t p = {false, BAND[band].bw, 3800};
            ls_mixrf_sweep(BAND[band].first, BAND[band].step, BAND[band].bins, p);
        }
    }
    if (wants_nrf() && s->nrf && !nrf_taken()) {
        if (page == PG_24 && packets_on) ls_mixrf_packets(pkt_ch, pkt_addr, pkt_len, true);
        else ls_mixrf_scan(true);
    }
    nfct_search(page == PG_NFC);
    if (wants_nfc() && s->nfc) ls_mixrf_nfc_auto(true);
}
/* Everything new since the last look, ten times a second. */
static void poll(void)
{
    const uint32_t t = now_ms();
    if (V->polled && t - V->polled < 90) return;
    V->polled = t ? t : 1;
    ls_mixrf_snapshot(&V->st);
    run();
    ls_mixrf_spectrum_t sp;
    if (ls_mixrf_spectrum(&sp) && sp.bins && (!V->have_sp || sp.ms != V->sp.ms)) {
        const bool other = !V->have_sp || sp.first_hz != V->sp.first_hz || sp.step_hz != V->sp.step_hz || sp.bins != V->sp.bins;
        V->sp = sp;
        V->have_sp = true;
        if (other) {                            /* another band: its lines and its quiet level start again */
            V->ground = 0;
            if (V->wf.img && V->wf_of == PG_SUB) ls_pwf_clear(&V->wf);
        }
        for (int i = 0; i < sp.bins && i < SPAN_N; i++) {
            const float v = sp.dbm2[i] / 2.0f;
            V->top[i] = other || v > V->top[i] ? v : V->top[i] - 0.4f;
        }
    }
    for (V->nlev = 0; V->nlev < 128 && ls_mixrf_level((unsigned)V->nlev, &V->lev[V->nlev]); V->nlev++) {}
    memset(V->busy, 0, sizeof(V->busy));
    for (V->nrow = 0; V->nrow < FALL_N && ls_mixrf_row((unsigned)V->nrow, &V->row[V->nrow]); V->nrow++)
        for (int i = 0; i < LS_MIXRF_CHANNELS; i++) V->busy[i] += V->row[V->nrow].hit[i];
    for (V->npt = 0; V->npt < 64 && ls_mixrf_nfc_point((unsigned)V->npt, &V->pt[V->npt]); V->npt++) {}
    for (V->npkt = 0; V->npkt < 16 && ls_mixrf_packet((unsigned)V->npkt, &V->pkt[V->npkt]); V->npkt++) {}
    const uint32_t was = V->have_burst ? V->burst.ms : 0;
    V->have_burst = ls_mixrf_burst(&V->burst);
    if (V->have_burst && V->burst.ms != was) {
        memmove(V->caught + 1, V->caught, sizeof(V->caught) - sizeof(V->caught[0]));
        V->caught[0] = V->burst.ms;
        if (V->ncaught < 48) V->ncaught++;
    }
    const nfct_card_t *c = nfct_card();
    if (c && (!V->have_tag || c->tag.ms != V->card.tag.ms)) { V->card = *c; V->have_tag = true; }
    /* a card that has just come is read once, by itself */
    const bool here = V->st.card_present && page == PG_NFC;
    if (here && !V->card_was && !V->st.tag_busy && !nfct_read()) return;
    V->card_was = here;
}
/* The loudest bin of the last sweeps, held so it does not flicker, and how
   far it stands over the middle of the pack; -1 with no sweep. */
static int peak_bin(float *dbm, float *over)
{
    if (!V->have_sp) return -1;
    int best = 0, n = V->sp.bins;
    for (int i = 1; i < n; i++) if (V->top[i] > V->top[best]) best = i;
    int below = 0;
    float mid = -130;
    for (float level = -130; level < 0 && below * 2 < n; level += 1) {
        below = 0;
        for (int i = 0; i < n; i++) below += V->sp.dbm2[i] / 2.0f <= level;
        mid = level;
    }
    if (dbm) *dbm = V->top[best];
    if (over) *over = V->top[best] - mid;
    return best;
}
static uint32_t bin_hz(int i) { return V->sp.first_hz + (uint32_t)i * V->sp.step_hz; }
/* The share of the passes held in which `need` or more of channels a..b
   heard something. Wi-Fi fills many at once; a hopper lights one or two. */
#define WIFI_WIDE 5
static int share(int a, int b, int need)
{
    if (!V->nrow) return 0;
    int hit = 0;
    for (int r = 0; r < V->nrow; r++) {
        int n = 0;
        for (int i = a; i <= b; i++) n += V->row[r].hit[i] != 0;
        hit += n >= need;
    }
    return hit * 100 / V->nrow;
}
static int quiet_mhz(void)
{
    int best = 2, least = 1 << 30;
    for (int i = 2; i < LS_MIXRF_CHANNELS - 2; i++) {
        int sum = 0;
        for (int k = -2; k <= 2; k++) sum += V->busy[i + k];
        if (sum < least) { least = sum; best = i; }
    }
    return 2400 + best;
}
static int field_now(void)          /* 2 a card, 1 a reader's field, 0 neither */
{
    if (V->st.card_present) return 2;
    if (V->st.nfc_field) return 1;
    return 0;
}

/* The detector is looking: it has not merely been asked to. */
static bool nfc_live(void) { return V->st.nfc_watching || V->st.card_scanning; }

/* ---- pictures ------------------------------------------------------------- */

#define heat   ls_hills_heat
#define bin_at ls_hills_at
#define hills  ls_hills
/* A caption on the scale's row: MHz at the ends and the middle. */
static void mhz_axis(tui_surface *sf, tui_rect r, int y, uint32_t first, uint32_t last)
{
    tui_hline(sf, r, r.x, y, r.w, '-', LS_ATTR_FAINT);
    for (int i = 0; i <= 4; i++) tui_put_char(sf, r, r.x + i * (r.w - 1) / 4, y, '+', A(TUI_WHITE));
    char t[16];
    const bool fine = last - first < 20000000;
    snprintf(t, sizeof(t), fine ? "%.1f" : "%.0f", first / 1e6);
    tui_put_str(sf, r, r.x, y + 1, t, LS_ATTR_DIM);
    snprintf(t, sizeof(t), fine ? "%.1f" : "%.0f", (first / 2.0 + last / 2.0) / 1e6);
    tui_put_str(sf, r, r.x + (r.w - (int)strlen(t)) / 2, y + 1, t, LS_ATTR_DIM);
    snprintf(t, sizeof(t), fine ? "%.1f" : "%.0f", last / 1e6);
    put_r(sf, r, r.x + r.w, y + 1, LS_ATTR_DIM, t);
}
/* The pixel waterfall behind `r`: one line a sweep, a few pixels tall. */
static void fall(tui_surface *sf, tui_rect r, int owner, int bins)
{
    ls_ink_keep(r);
    V->plot = r;
    if (r.w < 4 || r.h < 2) return;
    if (!ls_tui_has_images()) {                 /* the text feed: cells */
        if (owner == PG_24)
            for (int y = 0; y < r.h && y < V->nrow; y++)
                for (int x = 0; x < r.w; x++)
                    if (V->row[y].hit[x * bins / r.w]) tui_put_char(sf, r, r.x + x, r.y + y, '#', B(TUI_CYAN));
        return;
    }
    int cw = 0, ch = 0;
    ls_tui_geometry(NULL, NULL, &cw, &ch);
    if (cw <= 0 || ch <= 0) { cw = 10; ch = 17; }
    const int w = r.w * cw, h = r.h * ch;
    const bool fresh = !V->wf.img || V->wf.w != w || V->wf.h != h || V->wf.bins != bins || V->wf_of != owner;
    if (!ls_pwf_size(&V->wf, LS_PWF_DOWN, w, h, bins)) {
        put_c(sf, r, r.y + r.h / 2, LS_ATTR_DIM, "No memory for the waterfall");
        return;
    }
    if (fresh) {
        ls_pwf_clear(&V->wf);
        if (owner == PG_24) ls_pwf_axis_even(&V->wf, 0, bins - 1);
        else ls_pwf_axis_points(&V->wf, 0, bins - 1);
        V->wf_of = owner;
        V->wf_key = 0;
        if (owner == PG_24) {
            static const ls_pwf_stop_t ICE[] = {{0, 0, 0, 0}, {70, 0, 40, 70}, {150, 0, 150, 170}, {220, 120, 255, 240}, {255, 255, 255, 255}};
            ls_pwf_colours(&V->wf, ICE, 5, 0, 255);
        } else {
            ls_pwf_stop_t pal[8];
            const int n = ls_wf_smooth_stops(0, pal);
            ls_pwf_colours(&V->wf, pal, n, 0, 255);
        }
    }
    if (owner == PG_24) {
        /* oldest first, each pass once; a hit glows by how often its channel is hit */
        for (int i = V->nrow - 1; i >= 0; i--) {
            if (V->wf_key && (int32_t)(V->row[i].ms - V->wf_key) <= 0) continue;
            for (int k = 0; k < 5; k++) {
                uint8_t *line = ls_pwf_push(&V->wf);
                if (!line) break;
                for (int c = 0; c < bins; c++)
                    line[c] = V->row[i].hit[c] ? (uint8_t)(110 + 145 * V->busy[c] / (V->nrow ? V->nrow : 1)) : 0;
            }
            V->wf_key = V->row[i].ms;
        }
    } else if (V->have_sp && V->sp.ms != V->wf_key && V->sp.bins == bins) {
        V->wf_key = V->sp.ms;
        float dbm = 0, over = 0;
        peak_bin(&dbm, &over);
        const float ground = dbm - over;
        V->ground = V->ground < -1 ? V->ground + (ground - V->ground) / 8 : ground;
        for (int k = 0; k < 4; k++) {
            uint8_t *line = ls_pwf_push(&V->wf);
            if (!line) break;
            for (int i = 0; i < bins; i++) {
                const float f = (V->sp.dbm2[i] / 2.0f - V->ground - 3.0f) * 255.0f / 55.0f;
                line[i] = (uint8_t)(f < 0 ? 0 : f > 255 ? 255 : f);
            }
        }
    }
    ls_pwf_compose(&V->wf, esp_timer_get_time(), 50000);
    ls_pwf_show(&V->wf, sf, r);
}
/* One radio's module, 9 wide and 10 tall: its antenna, waves when it hears,
   and the can with its name. Faint until found, yellow while lent out. */
static void module(tui_surface *sf, tui_rect c, int cx, int y, int kind, uint8_t ink, int waves, uint8_t wave,
                   const char *name, const char *unit)
{
    if (kind == 0) {                            /* a whip */
        tui_put_char(sf, c, cx, y, 'o', ink);
        tui_put_char(sf, c, cx, y + 1, '|', ink); tui_put_char(sf, c, cx, y + 2, '|', ink);
        for (int k = 1; k <= waves; k++) {
            tui_put_char(sf, c, cx - 1 - k, y + (k > 1), '(', wave);
            tui_put_char(sf, c, cx + 1 + k, y + (k > 1), ')', wave);
        }
    } else if (kind == 1) {                     /* a trace on the board */
        tui_put_str(sf, c, cx - 3, y, ".-. .-.", waves > 1 ? wave : ink);
        tui_put_str(sf, c, cx - 4, y + 1, "-' '-' '-", waves > 0 ? wave : ink);
        tui_put_char(sf, c, cx, y + 2, '|', ink);
    } else {                                    /* a loop */
        tui_put_str(sf, c, cx - 4, y, ".-------.", ink);
        tui_put_str(sf, c, cx - 4, y + 1, "| .---. |", ink);
        if (waves) tui_put_str(sf, c, cx - 3, y + 1, waves > 1 ? "((###))" : "(( ~ ))", wave);
        tui_put_str(sf, c, cx - 4, y + 2, "'-'-'-'-'", ink);
    }
    const int x = cx - 4;
    for (int k = 1; k < 8; k++) tui_put_char(sf, c, x + k, y + 3, '_', ink);
    tui_put_char(sf, c, x, y + 4, '/', ink);
    for (int k = 1; k < 7; k++) tui_put_char(sf, c, x + k, y + 4, '_', ink);
    tui_put_char(sf, c, x + 7, y + 4, '/', ink); tui_put_char(sf, c, x + 8, y + 4, '|', ink);
    for (int r = 5; r <= 7; r++) {
        tui_put_char(sf, c, x, y + r, '|', ink); tui_put_char(sf, c, x + 7, y + r, '|', ink);
        tui_put_char(sf, c, x + 8, y + r, r < 7 ? '|' : '/', ink);
        for (int k = 1; k < 7; k++) tui_put_char(sf, c, x + k, y + r, r < 7 ? LS_TUI_SHADE_25 : '_', A(TUI_ATTR_FG(ink) & 7));
    }
    char t[8];
    snprintf(t, sizeof(t), "%-6.6s", name);
    tui_put_str(sf, c, x + 1, y + 5, t, ink == LS_ATTR_FAINT ? ink : B(TUI_WHITE));
    snprintf(t, sizeof(t), "%-6.6s", unit);
    tui_put_str(sf, c, x + 1, y + 6, t, ink);
}

/* What the loop measured at each look, newest at the right, in the colour of
   what answered. */
static void nfc_trace(tui_surface *sf, tui_rect r)
{
    const int n = V->npt;
    tui_hline(sf, r, r.x, r.y + r.h - 1, r.w, '-', LS_ATTR_FAINT);
    if (n < 2 || r.h < 3) return;
    for (int i = 0; i < 64; i++) {
        const ls_mixrf_nfc_point_t *p = i < n ? &V->pt[i] : NULL;
        V->scratch[63 - i] = !p ? 0 : p->card ? p->level : p->level ? 15 : 0;
    }
    const int f = field_now();
    hills(sf, tui_rect_make(r.x, r.y, r.w, r.h - 1), V->scratch, NULL, 64, 0, 16, f == 2 ? B(TUI_GREEN) : f ? B(TUI_YELLOW) : B(TUI_MAGENTA));
}

/* A radio's glass, its frame closed at the corners like every box beside it. */
static void glass(tui_surface *sf, tui_rect r, const char *title)
{
    ls_radio_bezel(sf, r, title);
    if (ls_dui_desk()) return;                  /* a window draws its own edge */
    for (int i = 0; i < 4; i++) tui_put_char(sf, r, i & 1 ? r.x + r.w - 1 : r.x, i & 2 ? r.y + r.h - 1 : r.y, '+', A(TUI_CYAN));
}

/* ---- DECK ----------------------------------------------------------------- */

/* The figures of a rack: a headline in dots and its words to the right. */
static void headline(tui_surface *sf, tui_rect g, const char *big, uint8_t hue, const char *one, const char *two, uint8_t at)
{
    const int x = ls_calls_big_text(sf, g, g.x, g.y, big, hue) + 1;
    const int n1 = (int)strlen(one), n2 = (int)strlen(two);
    if (x + (n1 > n2 ? n1 : n2) <= g.x + g.w) {
        tui_put_str(sf, g, x, g.y, one, LS_ATTR_DIM);
        tui_put_str(sf, g, x, g.y + 1, two, at);
        return;
    }
    tui_put_str(sf, g, g.x, g.y + 3, one, LS_ATTR_DIM);
    tui_put_str(sf, g, g.x + n1 + (n1 > 0), g.y + 3, two, at);
}
static void rack(tui_surface *sf, tui_rect r, int which)
{
    const ls_mixrf_status_t *s = &V->st;
    const uint8_t hue = HUE[which + 1];
    const bool found = which == 0 ? s->cc : which == 1 ? s->nrf : s->nfc;
    const bool lent = which == 0 ? cc_taken() : which == 1 ? nrf_taken() : false;
    const uint8_t ink = !found ? LS_ATTR_FAINT : lent ? B(TUI_YELLOW) : B(hue);
    char title[40], one[24] = "", two[24] = "", big[12] = "--";
    snprintf(title, sizeof(title), "%s", which == 0 ? "SUB-GHZ" : which == 1 ? "2.4 GHZ" : "NFC 13.56 MHZ");
    V->rack[which] = r;
    glass(sf, r, NULL);
    /* the frame takes the radio's colour, the name a lit tab on it */
    for (int x = 0; x < r.w; x++) { tui_put_char(sf, r, r.x + x, r.y, x % (r.w - 1) ? '=' : '+', A(hue)); tui_put_char(sf, r, r.x + x, r.y + r.h - 1, x % (r.w - 1) ? '=' : '+', A(hue)); }
    for (int y = 1; y < r.h - 1; y++) { tui_put_char(sf, r, r.x, r.y + y, '|', A(hue)); tui_put_char(sf, r, r.x + r.w - 1, r.y + y, '|', A(hue)); }
    char t[48];
    snprintf(t, sizeof(t), " %s ", title);
    tui_put_str(sf, r, r.x + 2, r.y, t, TUI_ATTR(TUI_BLACK, hue | TUI_BRIGHT));
    const tui_rect in = tui_rect_make(r.x + 1, r.y + 1, r.w - 2, r.h - 2);
    const int mw = 13, my = in.y + (in.h - 10) / 2 + (in.h >= 12);
    int waves = 0;
    uint8_t wave = B(TUI_GREEN);
    const tui_rect g = tui_rect_make(in.x + mw + 1, in.y, in.w - mw - 2, in.h);
    if (lent) {
        snprintf(two, sizeof(two), "%s", ls_mixrf_owner_name(which == 0 ? s->cc_owner : s->scan_owner));
        headline(sf, g, "BUSY", B(TUI_YELLOW), "in use by", two, B(TUI_YELLOW));
    } else if (!found) {
        put(sf, g, g.x, g.y + g.h / 2, LS_ATTR_DIM, "%s", s->busy || !s->ready ? "waking up" : "no answer");
    } else if (which == 0) {
        float dbm = -120, over = 0;
        const int n = peak_bin(&dbm, &over);
        if (n >= 0) {
            snprintf(big, sizeof(big), "%.2f", bin_hz(n) / 1e6);
            snprintf(one, sizeof(one), "MHz");
            snprintf(two, sizeof(two), "%.0f dBm", dbm);
            waves = over > 40 ? 3 : over > 20 ? 2 : over > 8 ? 1 : 0;
            headline(sf, g, big, B(hue), one, two, heat((dbm + 112) / 72));
            for (int i = 0; i < V->sp.bins; i++) V->scratch[i] = V->sp.dbm2[i] / 2.0f;
            const tui_rect h = tui_rect_make(g.x, g.y + 4, g.w, g.h - 6);
            hills(sf, h, V->scratch, V->top, V->sp.bins, -114, -40, 0);
            mhz_axis(sf, g, g.y + g.h - 2, V->sp.first_hz, bin_hz(V->sp.bins - 1));
        }
    } else if (which == 1) {
        if (V->nrow) {
            int peak = 0;
            for (int i = 1; i < LS_MIXRF_CHANNELS; i++) if (V->busy[i] > V->busy[peak]) peak = i;
            waves = V->busy[peak] * 100 / V->nrow > 50 ? 2 : V->busy[peak] ? 1 : 0;
            snprintf(big, sizeof(big), "%d", 2400 + peak);
            snprintf(two, sizeof(two), "busiest, %d%%", V->busy[peak] * 100 / V->nrow);
            headline(sf, g, V->busy[peak] ? big : "CLEAR", B(hue), V->busy[peak] ? "MHz" : "", V->busy[peak] ? two : "", B(TUI_WHITE));
            for (int i = 0; i < LS_MIXRF_CHANNELS; i++) V->scratch[i] = (float)V->busy[i];
            const int hh = (g.h - 6) / 2;
            hills(sf, tui_rect_make(g.x, g.y + 4, g.w, hh), V->scratch, NULL, LS_MIXRF_CHANNELS, 0, (float)V->nrow, 0);
            /* under it the last passes, newest on top */
            for (int y = 0; y < g.h - 6 - hh; y++)
                for (int x = 0; x < g.w; x++) {
                    uint8_t bits = 0;
                    for (int d = 0; d < 4; d++) {
                        const int row = y * 4 + d;
                        if (row >= V->nrow) break;
                        for (int k = 0; k < 2; k++) {
                            const int a = (x * 2 + k) * LS_MIXRF_CHANNELS / (g.w * 2), b = (x * 2 + k + 1) * LS_MIXRF_CHANNELS / (g.w * 2);
                            for (int i = a; i < (b > a ? b : a + 1) && i < LS_MIXRF_CHANNELS; i++)
                                if (V->row[row].hit[i]) { bits |= ls_braille_dot((unsigned)(3 - d), k); break; }
                        }
                    }
                    if (bits) ls_braille_put(sf, g, g.x + x, g.y + 4 + hh + y, (int16_t)(0x2800 | bits), y ? A(hue) : B(hue));
                }
            mhz_axis(sf, g, g.y + g.h - 2, 2400000000u, 2483000000u);
        }
    } else if (V->npt || s->nfc_samples || s->card_polls) {
        const int f = field_now();
        waves = f;
        wave = f == 2 ? B(TUI_GREEN) : B(TUI_YELLOW);
        const bool idle = !f && !nfc_live();
        headline(sf, g, f == 2 ? "CARD" : f ? "READER" : idle ? "IDLE" : "CLEAR", f == 2 ? B(TUI_GREEN) : f ? B(TUI_YELLOW) : idle ? A(TUI_WHITE) : B(hue),
                 f == 2 ? "on the loop" : f ? "field here" : idle ? "detector" : "nothing", f == 2 || f ? "" : idle ? "not looking" : "on the loop", LS_ATTR_DIM);
        nfc_trace(sf, tui_rect_make(g.x, g.y + 4, g.w, g.h - 5));
    }
    if (found && !lent && ((which == 0 && !V->have_sp) || (which == 1 && !V->nrow)))
        put(sf, g, g.x, g.y + g.h / 2, LS_ATTR_DIM, "%s", paused ? "receive is off" : "first sweep");
    module(sf, in, in.x + 1 + mw / 2, my, which, ink, waves, wave, which == 0 ? "CC1101" : which == 1 ? "NRF24" : "ST25R",
           which == 0 ? "<1 GHz" : which == 1 ? "2.4GHz" : "13.56M");
    /* the lead from the can to the bus the three share */
    const uint8_t lead = s->power && found ? B(TUI_GREEN) : LS_ATTR_FAINT;
    tui_put_char(sf, in, in.x, my + 6, '+', lead);
    tui_put_char(sf, in, in.x + 1, my + 6, '=', lead);
    tui_put_char(sf, in, in.x + 2, my + 6, '=', lead);
    V->tap[which] = my + 6;
}
/* The keyboard the three hang on, drawn where the bus ends. */
static void keyboard_art(tui_surface *sf, tui_rect r)
{
    if (r.h < 3 || r.w < 40) return;
    const bool on = V->st.keyboard && V->st.power;
    const uint8_t line = on ? B(TUI_GREEN) : LS_ATTR_FAINT, cap = V->st.keyboard ? A(TUI_WHITE) : LS_ATTR_FAINT;
    static const char *const ROW[] = {"QWERTYUIOP", "ASDFGHJKL", "ZXCVBNM"};
    const int kw = 40, x0 = r.x + (r.w - kw) / 2;
    for (int y = 0; y < r.h && y < 3; y++) {
        const int n = (int)strlen(ROW[y]);
        int x = x0 + (kw - n * 4) / 2;
        for (int i = 0; i < n; i++, x += 4) {
            tui_put_char(sf, r, x, r.y + y, '[', cap);
            tui_put_char(sf, r, x + 1, r.y + y, ROW[y][i], on ? B(TUI_WHITE) : cap);
            tui_put_char(sf, r, x + 2, r.y + y, ']', cap);
        }
    }
    tui_put_char(sf, r, r.x + 1, r.y + 1, '+', line);
    tui_hline(sf, r, r.x + 2, r.y + 1, x0 + 2 - r.x - 2, '=', line);
}
static void draw_deck(tui_surface *sf, tui_rect r)
{
    if (r.w >= 90) {
        const int w = r.w / 3;
        for (int i = 0; i < 3; i++) rack(sf, tui_rect_make(r.x + i * w, r.y, i == 2 ? r.w - 2 * w : w - 1, r.h), i);
        return;
    }
    const int kb = r.h >= 45 ? 4 : 0, h = (r.h - kb) / 3;
    for (int i = 0; i < 3; i++) rack(sf, tui_rect_make(r.x, r.y + i * h, r.w, h), i);
    if (!kb) return;
    const int ky = r.y + 3 * h + 1;
    keyboard_art(sf, tui_rect_make(r.x, ky, r.w, r.h - 3 * h - 1));
    for (int y = V->tap[0] + 1; y <= ky; y++)
        if (y != V->tap[1] && y != V->tap[2])
            tui_put_char(sf, r, r.x + 1, y, '|', V->st.keyboard && V->st.power ? B(TUI_GREEN) : LS_ATTR_FAINT);
}

/* ---- SUB-GHZ -------------------------------------------------------------- */

static void say_state(tui_surface *sf, tui_rect r, const char *what, const char *how)
{
    put_c(sf, r, r.y + r.h / 2 - 1, B(TUI_WHITE), what);
    if (how) put_c(sf, r, r.y + r.h / 2 + 1, LS_ATTR_DIM, how);
}
/* The burst as it was on the air: high and low, to scale. */
static void pulses(tui_surface *sf, tui_rect r, const ls_mixrf_burst_t *b)
{
    if (r.w < 8 || r.h < 2 || !b->count) return;
    ls_ink_keep(r);
    uint64_t all = 0;
    for (int i = 0; i < b->count; i++) all += (uint32_t)abs(b->us[i]);
    if (!all) return;
    const int cols = r.w * 2, mid = r.h * 4;
    int i = 0;
    uint64_t end = (uint32_t)abs(b->us[0]);
    int last = -1;
    for (int c = 0; c < cols; c++) {
        const uint64_t t = all * (uint64_t)c / (uint64_t)cols;
        int changes = 0;
        while (i < b->count - 1 && t >= end) { i++; changes++; end += (uint32_t)abs(b->us[i]); }
        const int hi = b->us[i] > 0;
        for (int y = 0; y < r.h; y++) {
            uint8_t bits = 0;
            for (int d = 0; d < 4; d++) {
                const int up = mid - 1 - (y * 4 + d);
                const bool edge = (last >= 0 && last != hi) || changes > 1;
                if (edge ? (up >= 1 && up <= mid - 2) : up == (hi ? mid - 2 : 1)) bits |= ls_braille_dot((unsigned)(3 - d), c & 1);
            }
            if (!bits) continue;
            const int cell = y * 0 + r.y + y, x = r.x + c / 2;
            int16_t had = 0;
            if (x < sf->w && cell < sf->h) { had = sf->back[cell * sf->w + x].ch; if (had < 0x2800 || had > 0x28ff) had = 0x2800; }
            ls_braille_put(sf, r, x, cell, (int16_t)(had | bits), hi ? B(TUI_YELLOW) : A(TUI_YELLOW));
        }
        last = hi;
    }
}
/* How long the highs and the lows last: a code shows up as two or three
   heaps, and where they stand is its timing. */
static void widths(tui_surface *sf, tui_rect r, const ls_mixrf_burst_t *b)
{
    int32_t most = 0;
    for (int i = 0; i < b->count; i++) {
        const int32_t u = abs(b->us[i]);
        int near = 0;
        for (int k = 0; k < b->count; k++) near += abs(b->us[k]) > u - u / 5 && abs(b->us[k]) < u + u / 5;
        if (near >= 3 && u > most) most = u;                    /* one or two alone are gaps */
    }
    if (most < 100) return;
    most += most / 5;
    const int h = (r.h - 1) / 2;
    for (int lane = 0; lane < 2; lane++) {
        const tui_rect g = tui_rect_make(r.x + 6, r.y + lane * h, r.w - 6, h);
        memset(V->scratch, 0, sizeof(V->scratch));
        float top = 1;
        for (int i = 0; i < b->count; i++) {
            const int32_t u = abs(b->us[i]);
            if ((b->us[i] > 0) != (lane == 0) || u >= most) continue;
            float *v = &V->scratch[(int64_t)u * LS_MIXRF_CHANNELS / most];
            if (++*v > top) top = *v;
        }
        tui_put_str(sf, r, r.x, g.y + g.h - 1, lane ? "LOW" : "HIGH", lane ? A(TUI_CYAN) : B(TUI_YELLOW));
        tui_hline(sf, r, g.x, g.y + g.h - 1, g.w, '_', LS_ATTR_FAINT);
        hills(sf, g, V->scratch, NULL, LS_MIXRF_CHANNELS, 0, top, lane ? B(TUI_CYAN) : B(TUI_YELLOW));
    }
    const int y = r.y + 2 * h;
    put(sf, r, r.x + 6, y, LS_ATTR_DIM, "0");
    char t[16];
    snprintf(t, sizeof(t), "%ld us", (long)most);
    put_r(sf, r, r.x + r.w, y, LS_ATTR_DIM, t);
}
/* The strongest separate peaks of the band, loudest first. */
static void loudest(tui_surface *sf, tui_rect in)
{
    bool used[SPAN_N] = {0};
    const int n = V->sp.bins < SPAN_N ? V->sp.bins : SPAN_N, step = in.h >= 11 ? 2 : 1;
    for (int y = in.y; y < in.y + in.h; y += step) {
        int best = -1;
        for (int i = 0; i < n; i++) if (!used[i] && (best < 0 || V->top[i] > V->top[best])) best = i;
        if (best < 0) break;
        for (int i = best - 2; i <= best + 2; i++) if (i >= 0 && i < n) used[i] = true;
        const float v = (V->top[best] + 112) / 72;
        char t[12];
        put(sf, in, in.x, y, B(TUI_WHITE), "%8.3f", bin_hz(best) / 1e6);
        ls_meter_ascii(sf, in, in.x + 10, y, in.w - 19, v < 0 ? 0 : v > 1 ? 1 : v, v > 0.7f ? TUI_RED : v > 0.5f ? TUI_YELLOW : v > 0.3f ? TUI_GREEN : TUI_CYAN);
        snprintf(t, sizeof(t), "%.0f dBm", V->top[best]);
        put_r(sf, in, in.x + in.w, y, heat(v), t);
    }
}
static void catch_pane(tui_surface *sf, tui_rect r)
{
    if (r.h < 5) return;
    if (!V->have_burst && !hold_hz && V->have_sp && r.w >= 34) {
        ls_panel_box(sf, r, "LOUDEST", TUI_YELLOW);
        loudest(sf, tui_rect_make(r.x + 2, r.y + 1, r.w - 4, r.h - 2));
        return;
    }
    ls_panel_box(sf, r, "LAST CATCH", TUI_YELLOW);
    const tui_rect in = tui_rect_make(r.x + 2, r.y + 1, r.w - 4, r.h - 2);
    if (!V->have_burst) {
        say_state(sf, in, "Nothing caught yet", NULL);
        return;
    }
    const ls_mixrf_burst_t *b = &V->burst;
    uint32_t shortest = 0xffffffffu, all = 0;
    for (int i = 0; i < b->count; i++) {
        const uint32_t u = (uint32_t)abs(b->us[i]);
        all += u;
        if (u > 40 && u < shortest) shortest = u;
    }
    const uint32_t ago = since(b->ms) / 1000;
    int x = in.x;
    x += put(sf, in, x, in.y, B(TUI_YELLOW), "%.3f", b->hz / 1e6) + 1;
    x += put(sf, in, x, in.y, B(TUI_CYAN), "%s", b->fsk ? "FSK" : "OOK") + 2;
    x += put(sf, in, x, in.y, B(TUI_WHITE), "%u", b->total ? b->total : b->count);
    x += put(sf, in, x, in.y, LS_ATTR_DIM, " edges  ") ;
    x += put(sf, in, x, in.y, B(TUI_WHITE), "%.1f", all / 1000.0);
    x += put(sf, in, x, in.y, LS_ATTR_DIM, "%s", b->clipped ? " ms shown" : " ms");
    char t[24];
    snprintf(t, sizeof(t), ago < 90 ? "%lus ago" : "%lum ago", (unsigned long)(ago < 90 ? ago : ago / 60));
    if (x + (int)strlen(t) < in.x + in.w) put_r(sf, in, in.x + in.w, in.y, LS_ATTR_DIM, t);
    const int ph = in.h - 3 > 5 ? 5 : in.h - 3;
    const int py = in.y + 1 + (in.h - 3 > ph), more = in.y + in.h - 2 - (py + ph + 1);
    pulses(sf, tui_rect_make(in.x, py, in.w, ph), b);
    if (more >= 7) widths(sf, tui_rect_make(in.x, py + ph + 1, in.w, more), b);
    if (shortest != 0xffffffffu) {
        const int y = in.y + in.h - 1;
        x = in.x + put(sf, in, in.x, y, LS_ATTR_DIM, "shortest ");
        x += put(sf, in, x, y, B(TUI_WHITE), "%lu us", (unsigned long)shortest);
        x += put(sf, in, x, y, LS_ATTR_DIM, "   about ");
        put(sf, in, x, y, B(TUI_WHITE), "%lu bit/s", (unsigned long)(1000000u / shortest));
    }
}
/* The last minute of catches along a rule, now at the right. */
static void minute(tui_surface *sf, tui_rect r, int y)
{
    for (int x = 0; x < r.w; x++) tui_put_char(sf, r, r.x + x, y, '.', LS_ATTR_FAINT);
    for (int i = 0; i < V->ncaught; i++) {
        const uint32_t age = since(V->caught[i]);
        if (age < 60000) tui_put_char(sf, r, r.x + r.w - 1 - (int)(age * (uint32_t)(r.w - 1) / 60000), y, i ? '|' : '!', i ? B(TUI_CYAN) : B(TUI_WHITE));
    }
}
static void sub_glass(tui_surface *sf, tui_rect r)
{
    const ls_mixrf_status_t *s = &V->st;
    char t[48];
    snprintf(t, sizeof(t), "CC1101  %s", cc_taken() ? "IN USE" : !s->cc ? "NOT FOUND" : s->transmitting ? "SENDING" :
             paused ? "PAUSED" : hold_hz ? "LISTENING" : "SWEEPING");
    glass(sf, r, t);
    const tui_rect in = tui_rect_make(r.x + 2, r.y + 1, r.w - 4, r.h - 2);
    if (cc_taken()) { say_state(sf, in, ls_mixrf_owner_name(s->cc_owner), "has the CC1101"); return; }
    float dbm = -120, over = 0;
    const int n = peak_bin(&dbm, &over);
    const uint32_t hz = hold_hz ? hold_hz : n >= 0 ? bin_hz(n) : BAND[band].first + BAND[band].step * 32;
    if (hold_hz) dbm = V->nlev ? V->lev[0].dbm2 / 2.0f : NAN;
    int y = in.y + (r.h > 24);
    snprintf(t, sizeof(t), "%.3f", hz / 1e6);
    const int fs = ls_radio_glass_number_w(t, 2) + 10 <= in.w ? 2 : 1;
    ls_radio_glass_number(sf, r, in.x, y, t, fs, B(TUI_YELLOW), NULL);
    const int nx = in.x + ls_radio_glass_number_w(t, fs) + 2;
    put(sf, in, nx, y, LS_ATTR_DIM, "MHz");
    if (isfinite(dbm) && (hold_hz || n >= 0)) {
        put(sf, in, nx, y + 2, heat((dbm + 112) / 72), "%.0f", dbm);
        put(sf, in, nx, y + 3, LS_ATTR_DIM, "dBm");
    }
    y += LS_RADIO_FIG_H + (r.h > 24);
    int x = in.x;
    x += put(sf, in, x, y, hold_hz ? B(TUI_GREEN) : B(TUI_CYAN), hold_hz ? "[HOLD]" : "[PEAK]") + 1;
    x += put(sf, in, x, y, LS_ATTR_FAINT, "BAND ") ; x += put(sf, in, x, y, B(TUI_CYAN), "%s", BAND[band].name) + 1;
    x += put(sf, in, x, y, LS_ATTR_FAINT, "BW "); x += put(sf, in, x, y, B(TUI_MAGENTA), "%uk", hold_hz ? prof.bw_khz : BAND[band].bw) + 1;
    if (hold_hz) { x += put(sf, in, x, y, LS_ATTR_FAINT, "AS "); x += put(sf, in, x, y, B(TUI_YELLOW), "%s", prof.fsk ? "FSK" : "OOK"); }
    y++;
    const int left = r.y + r.h - 1 - y;
    if (left < 5) return;
    if (hold_hz) {
        /* the level on this frequency, about ten readings a second */
        const tui_rect h = tui_rect_make(in.x + 5, y, in.w - 5, left - 1);
        for (int g = 0; g < 4; g++) {
            const int d = -40 - g * 24, gy = h.y + g * (h.h - 1) / 3;
            snprintf(t, sizeof(t), "%4d", d);
            tui_put_str(sf, in, in.x, gy, t, LS_ATTR_DIM);
            for (int k = 0; k < h.w; k += 3) tui_put_char(sf, h, h.x + k, gy, '.', LS_ATTR_FAINT);
        }
        const int m = V->nlev < 128 ? V->nlev : 128;
        if (m > 1) {
            const int cells = h.w < 64 ? h.w : 64, nshow = m < cells * 2 ? m : cells * 2;
            for (int i = 0; i < nshow && i < LS_MIXRF_CHANNELS; i++) V->scratch[i] = V->lev[(nshow < LS_MIXRF_CHANNELS ? nshow : LS_MIXRF_CHANNELS) - 1 - i].dbm2 / 2.0f;
            const int k = nshow < LS_MIXRF_CHANNELS ? nshow : LS_MIXRF_CHANNELS;
            hills(sf, h, V->scratch, NULL, k, -112, -40, 0);
        }
        minute(sf, in, r.y + r.h - 2);
        return;
    }
    if (n < 0) { say_state(sf, tui_rect_make(in.x, y, in.w, left), !s->cc ? "The keyboard's CC1101 does not answer" : "First sweep coming in", NULL); return; }
    for (int i = 0; i < V->sp.bins; i++) V->scratch[i] = V->sp.dbm2[i] / 2.0f;
    const int hh = left > 14 ? (left - 2) * 2 / 5 : (left - 2) / 2;
    const tui_rect h = tui_rect_make(in.x, y, in.w, hh);
    hills(sf, h, V->scratch, V->top, V->sp.bins, -112, -40, 0);
    fall(sf, tui_rect_make(in.x, y + hh, in.w, left - 2 - hh), PG_SUB, V->sp.bins);
    V->plot = tui_rect_make(in.x, y, in.w, left - 2);
    /* the peak's column, marked on the scale */
    mhz_axis(sf, in, r.y + r.h - 3, V->sp.first_hz, bin_hz(V->sp.bins - 1));
    tui_put_char(sf, in, in.x + n * (in.w - 1) / (V->sp.bins - 1), r.y + r.h - 3, '^', B(TUI_YELLOW));
}
static void draw_sub(tui_surface *sf, tui_rect r)
{
    if (r.w >= 90) {
        const int w = r.w * 3 / 5;
        sub_glass(sf, tui_rect_make(r.x, r.y, w, r.h));
        catch_pane(sf, tui_rect_make(r.x + w + 1, r.y, r.w - w - 1, r.h));
        return;
    }
    const int c = r.h > 40 ? 11 : 7;
    sub_glass(sf, tui_rect_make(r.x, r.y, r.w, r.h - c));
    catch_pane(sf, tui_rect_make(r.x, r.y + r.h - c, r.w, c));
}

/* ---- 2.4 GHZ -------------------------------------------------------------- */

static int ch_x(tui_rect r, float mhz) { return r.x + (int)((mhz - 2400.0f) * (r.w - 1) / (LS_MIXRF_CHANNELS - 1) + 0.5f); }
/* The band's neighbours, drawn where they sit: three Wi-Fi channels as the
   humps they are, Bluetooth's three calling channels as posts. */
static void neighbours(tui_surface *sf, tui_rect r, int y)
{
    static const struct { int ch, mhz; } WIFI[] = {{1, 2412}, {6, 2437}, {11, 2462}};
    static const struct { int ch, mhz; } BLE[] = {{37, 2402}, {38, 2426}, {39, 2480}};
    tui_hline(sf, r, r.x, y + 1, r.w, '-', LS_ATTR_FAINT);
    for (int i = 0; i < 3; i++) {
        const int a = ch_x(r, WIFI[i].mhz - 10), b = ch_x(r, WIFI[i].mhz + 10);
        const uint8_t at = share(WIFI[i].mhz - 2410, WIFI[i].mhz - 2390, WIFI_WIDE) > 30 ? B(TUI_YELLOW) : A(TUI_YELLOW);
        tui_hline(sf, r, a + 1, y, b - a - 1, '_', at);
        tui_put_char(sf, r, a, y + 1, '/', at); tui_put_char(sf, r, b, y + 1, '\\', at);
        char t[12]; snprintf(t, sizeof(t), "Wi-Fi %d", WIFI[i].ch);
        tui_put_str(sf, r, (a + b + 1 - (int)strlen(t)) / 2, y + 1, t, at);
    }
    for (int i = 0; i < 3; i++) {
        const int x = ch_x(r, (float)BLE[i].mhz);
        const uint8_t at = V->busy[BLE[i].mhz - 2400] ? B(TUI_MAGENTA) : A(TUI_MAGENTA);
        tui_put_char(sf, r, x, y + 2, '^', at);
        char t[8]; snprintf(t, sizeof(t), "%d", BLE[i].ch);
        const int tx = x + 1 + 2 > r.x + r.w ? x - 2 : x + 1;
        tui_put_str(sf, r, tx, y + 2, t, at);
    }
}
static void traffic(tui_surface *sf, tui_rect r)
{
    if (r.h < 6) return;
    ls_panel_box(sf, r, "WHERE THE TRAFFIC SITS", TUI_CYAN);
    const tui_rect in = tui_rect_make(r.x + 2, r.y + 1, r.w - 4, r.h - 2);
    const int ble = (share(2, 2, 1) + share(26, 26, 1) + share(80, 80, 1)) / 3;
    const struct { const char *what; int pct; uint8_t hue; } L[] = {
        {"Wi-Fi 1", share(2, 22, WIFI_WIDE), TUI_YELLOW}, {"Wi-Fi 6", share(27, 47, WIFI_WIDE), TUI_YELLOW},
        {"Wi-Fi 11", share(52, 72, WIFI_WIDE), TUI_YELLOW}, {"BLE 37-39", ble, TUI_MAGENTA}, {"Over 2473", share(73, 83, 1), TUI_CYAN}};
    const int step = in.h >= 16 ? 3 : in.h >= 11 ? 2 : 1;
    int y = in.y + (step > 1);
    for (int i = 0; i < 5 && y < in.y + in.h - 1; i++, y += step) {
        tui_put_str(sf, in, in.x, y, L[i].what, A(TUI_WHITE));
        ls_meter_ascii(sf, in, in.x + 11, y, in.w - 17, L[i].pct / 100.0f, L[i].hue);
        char t[8]; snprintf(t, sizeof(t), "%d%%", L[i].pct);
        put_r(sf, in, in.x + in.w, y, L[i].pct > 50 ? B(TUI_WHITE) : A(TUI_WHITE), t);
    }
    y = in.y + in.h - 1;
    if (V->nrow) { const int x = in.x + put(sf, in, in.x, y, LS_ATTR_DIM, "quietest spot "); put(sf, in, x, y, B(TUI_GREEN), "%d MHz", quiet_mhz()); }
}
static bool printable(uint8_t c) { return c >= 32 && c < 127; }
/* Each byte of the packets held, oldest at the left of its column: a counter
   climbs, a sensor wanders, an address stays flat. */
static void packet_pane(tui_surface *sf, tui_rect r)
{
    ls_panel_box(sf, r, "WHICH BYTES MOVE", TUI_CYAN);
    const tui_rect in = tui_rect_make(r.x + 2, r.y + 1, r.w - 4, r.h - 2);
    const int len = V->npkt ? V->pkt[0].len : 0;
    int n = 0;
    while (n < V->npkt && V->pkt[n].len == len) n++;
    if (n < 2 || !len) { say_state(sf, in, "Two packets show it", NULL); return; }
    const int cw = in.w / len < 3 ? 3 : in.w / len > 9 ? 9 : in.w / len;
    for (int b = 0; b < len && (b + 1) * cw <= in.w; b++) {
        const int x = in.x + b * cw;
        int lo = 255, hi = 0;
        for (int i = 0; i < n; i++) {
            const int v = V->pkt[n - 1 - i].data[b];
            V->scratch[i] = (float)v;
            if (v < lo) lo = v;
            if (v > hi) hi = v;
        }
        const bool moves = hi > lo;
        const tui_rect g = tui_rect_make(x, in.y, cw - 1, in.h - 2);
        if (moves) hills(sf, g, V->scratch, NULL, n, lo - (hi - lo) * 0.25f, (float)hi, B(TUI_GREEN));
        else tui_hline(sf, in, x, g.y + g.h - 1, cw - 1, '_', A(TUI_CYAN));
        put(sf, in, x, in.y + in.h - 2, moves ? B(TUI_WHITE) : A(TUI_WHITE), "%02X", V->pkt[0].data[b]);
        put(sf, in, x, in.y + in.h - 1, LS_ATTR_FAINT, "%d", b);
    }
}
static void packet_glass(tui_surface *sf, tui_rect r)
{
    glass(sf, r, paused ? "NRF24  PAUSED" : "NRF24  ONE CHANNEL");
    const tui_rect in = tui_rect_make(r.x + 2, r.y + 1, r.w - 4, r.h - 2);
    char t[16];
    snprintf(t, sizeof(t), "%u", 2400u + pkt_ch);
    int y = in.y + (r.h > 24);
    ls_radio_glass_number(sf, r, in.x, y, t, 2, B(TUI_CYAN), NULL);
    const int nx = in.x + ls_radio_glass_number_w(t, 2) + 2;
    put(sf, in, nx, y, LS_ATTR_DIM, "MHz");
    put(sf, in, nx, y + 2, B(TUI_YELLOW), "%06lX", (unsigned long)pkt_addr);
    put(sf, in, nx, y + 3, LS_ATTR_DIM, "address");
    y += LS_RADIO_FIG_H + 1;
    const int rows = r.y + r.h - 1 - y;
    if (!V->npkt) { say_state(sf, tui_rect_make(in.x, y, in.w, rows), "Nothing for this address yet", NULL); return; }
    /* a packet a row: when, its bytes, and the same as letters */
    const bool letters = in.w >= 7 + 3 * V->pkt[0].len + V->pkt[0].len;
    for (int i = 0; i < V->npkt && i < rows; i++) {
        const ls_mixrf_packet_t *p = &V->pkt[i];
        const uint32_t ago = since(p->ms);
        int x = in.x + put(sf, in, in.x, y + i, LS_ATTR_DIM, ago < 100000 ? "%4.1fs " : "%4.0fs ", ago / 1000.0);
        for (int k = 0; k < p->len && k < 32 && x + 2 <= in.x + in.w; k++) {
            const bool changed = i + 1 < V->npkt && V->pkt[i + 1].len == p->len && V->pkt[i + 1].data[k] != p->data[k];
            x += put(sf, in, x, y + i, changed ? B(TUI_GREEN) : i ? A(TUI_CYAN) : B(TUI_CYAN), "%02X ", p->data[k]);
        }
        if (letters) for (int k = 0; k < p->len && k < 32; k++) tui_put_char(sf, in, x + k, y + i, printable(p->data[k]) ? (char)p->data[k] : '.', LS_ATTR_DIM);
    }
}
static void air_glass(tui_surface *sf, tui_rect r)
{
    const ls_mixrf_status_t *s = &V->st;
    char t[48];
    snprintf(t, sizeof(t), "NRF24  %s", nrf_taken() ? "IN USE" : !s->nrf ? "NOT FOUND" : paused ? "PAUSED" : "SCANNING");
    glass(sf, r, t);
    const tui_rect in = tui_rect_make(r.x + 2, r.y + 1, r.w - 4, r.h - 2);
    if (nrf_taken()) { say_state(sf, in, ls_mixrf_owner_name(s->scan_owner), "has the nRF24"); return; }
    if (!V->nrow) { say_state(sf, in, !s->nrf ? "The keyboard's nRF24 does not answer" : "First pass coming in", NULL); return; }
    int peak = 0;
    for (int i = 1; i < LS_MIXRF_CHANNELS; i++) if (V->busy[i] > V->busy[peak]) peak = i;
    char big[12];
    snprintf(big, sizeof(big), "%d", 2400 + peak);
    ls_radio_glass_number(sf, r, in.x, in.y + (r.h > 24), big, 2, B(TUI_CYAN), NULL);
    const int nx = in.x + ls_radio_glass_number_w(big, 2) + 2, ny = in.y + (r.h > 24);
    put(sf, in, nx, ny, LS_ATTR_DIM, "MHz");
    put(sf, in, nx, ny + 1, LS_ATTR_DIM, in.x + in.w - nx < 7 ? "busy" : "busiest");
    put(sf, in, nx, ny + 3, heat(V->busy[peak] / (float)V->nrow), "%d%%", V->busy[peak] * 100 / V->nrow);
    if (in.x + in.w - nx >= 9) put(sf, in, nx, ny + 4, LS_ATTR_DIM, "of passes");
    int y = ny + LS_RADIO_FIG_H + 1;
    const int left = r.y + r.h - 1 - y - 4;
    if (left < 4) return;
    for (int i = 0; i < LS_MIXRF_CHANNELS; i++) V->scratch[i] = (float)V->busy[i];
    const int hh = left / 2 > 9 ? 9 : left / 2;
    hills(sf, tui_rect_make(in.x, y, in.w, hh), V->scratch, NULL, LS_MIXRF_CHANNELS, 0, (float)V->nrow, 0);
    neighbours(sf, in, y + hh);
    fall(sf, tui_rect_make(in.x, y + hh + 3, in.w, left - hh), PG_24, LS_MIXRF_CHANNELS);
    tui_put_str(sf, in, in.x, r.y + r.h - 2, "2400", LS_ATTR_DIM);
    put_c(sf, in, r.y + r.h - 2, LS_ATTR_DIM, "2441 MHz");
    put_r(sf, in, in.x + in.w, r.y + r.h - 2, LS_ATTR_DIM, "2483");
}
static void draw_24(tui_surface *sf, tui_rect r)
{
    const bool wide = r.w >= 90;
    const int w = wide ? r.w * 3 / 5 : r.w, c = wide ? r.h : packets_on ? r.h * 2 / 5 : r.h > 48 ? 13 : 9;
    const tui_rect under = wide ? tui_rect_make(r.x + w + 1, r.y, r.w - w - 1, r.h) : tui_rect_make(r.x, r.y + r.h - c, r.w, c);
    const tui_rect top = tui_rect_make(r.x, r.y, w, wide ? r.h : r.h - c);
    if (packets_on && V->st.nrf && !nrf_taken()) packet_glass(sf, top);
    else air_glass(sf, top);
    if (packets_on) packet_pane(sf, under);
    else traffic(sf, under);
}

/* ---- NFC ------------------------------------------------------------------ */

static const char *card_name(void)
{
    if (V->have_tag && V->card.tag.uid_len) return V->card.tag.type;
    return "NFC CARD";
}
/* One line on the card: a name in grey, its value in blue, and so on. */
static void fact(tui_surface *sf, tui_rect c, int y, int *x, const char *name, const char *value)
{
    *x += put(sf, c, *x, y, LS_ATTR_DIM, "%s ", name);
    *x += put(sf, c, *x, y, B(TUI_CYAN), "%s", value) + 1;
}
static const char *hexes(char *out, size_t cap, const uint8_t *p, unsigned n, const char *gap)
{
    size_t at = 0;
    out[0] = 0;
    for (unsigned i = 0; i < n && at + 4 < cap; i++) at += (size_t)snprintf(out + at, cap - at, "%02X%s", p[i], i + 1 < n ? gap : "");
    return out;
}
/* What this technology says of itself, on the two lines under the number. */
static void card_facts(tui_surface *sf, tui_rect c)
{
    const nfct_card_t *d = &V->card;
    const int one = c.y + c.h - 3, two = c.y + c.h - 2;
    char v[40];
    int x = c.x + 2, z = x;
    if (d->family == NFCT_PRIVATE) return;
    if (d->tech == NFCT_A) {
        if (d->ats_len) fact(sf, c, one, &x, "ATS", hexes(v, sizeof(v), d->ats, d->ats_len > (c.w - 8) / 2 ? (unsigned)(c.w - 8) / 2 : d->ats_len, ""));
        snprintf(v, sizeof(v), "%04X", d->tag.atqa); fact(sf, c, two, &z, "ATQA", v);
        snprintf(v, sizeof(v), "%02X", d->tag.sak); fact(sf, c, two, &z, "SAK", v);
        if (d->tag.capacity) put(sf, c, z, two, LS_ATTR_DIM, "%u bytes", d->tag.capacity);
    } else if (d->tech == NFCT_B) {
        fact(sf, c, one, &x, "APPLICATION", hexes(v, sizeof(v), d->app, 4, ""));
        fact(sf, c, two, &z, "PROTOCOL", hexes(v, sizeof(v), d->proto, 3, ""));
        if (d->tag.capacity) put(sf, c, z, two, LS_ATTR_DIM, "%u bytes", d->tag.capacity);
    } else if (d->tech == NFCT_F) {
        fact(sf, c, one, &x, "PMM", hexes(v, sizeof(v), d->pmm, 8, ""));
        snprintf(v, sizeof(v), "%04X", d->system); fact(sf, c, two, &z, "SYSTEM", v);
        put(sf, c, z, two, LS_ATTR_DIM, "%u kbit/s", d->kbit);
    } else if (d->tech == NFCT_V) {
        if (d->unit) { snprintf(v, sizeof(v), "%u x %u", d->units, d->unit); fact(sf, c, one, &x, "BLOCKS", v); }
        snprintf(v, sizeof(v), "%02X", d->afi); fact(sf, c, two, &z, "AFI", v);
        snprintf(v, sizeof(v), "%02X", d->dsfid); fact(sf, c, two, &z, "DSFID", v);
        snprintf(v, sizeof(v), "%02X", d->icref); fact(sf, c, two, &z, "IC", v);
    }
}
static void loop_glass(tui_surface *sf, tui_rect r)
{
    const ls_mixrf_status_t *s = &V->st;
    const int f = field_now();
    char t[48];
    snprintf(t, sizeof(t), "ST25R3916  %s", !s->nfc ? "NOT FOUND" : paused ? "PAUSED" : s->tag_busy ? "READING" : f == 2 ? "CARD" : f ? "READER NEARBY" : nfc_live() ? "WATCHING" : "NOT LOOKING");
    glass(sf, r, t);
    const tui_rect in = tui_rect_make(r.x + 2, r.y + 1, r.w - 4, r.h - 2);
    /* the loop's turns: lit from the inside out by the level just measured */
    const int rings = in.h >= 17 ? 4 : in.h >= 13 ? 3 : 2;
    int lit = 0;
    if (V->npt) lit = V->pt[0].card ? (V->pt[0].level * rings + 14) / 15 : V->pt[0].level ? rings : 0;
    if (f == 2 && lit < 1) lit = 1;
    const uint8_t hot = f == 2 ? B(TUI_GREEN) : f ? B(TUI_YELLOW) : B(TUI_MAGENTA);
    for (int k = 0; k < rings; k++) {
        const tui_rect q = tui_rect_make(in.x + k * 2, in.y + k, in.w - k * 4, in.h - 1 - k * 2);
        const uint8_t at = rings - k <= lit ? hot : A(TUI_MAGENTA);
        tui_hline(sf, in, q.x + 1, q.y, q.w - 2, '-', at); tui_hline(sf, in, q.x + 1, q.y + q.h - 1, q.w - 2, '-', at);
        for (int y = 1; y < q.h - 1; y++) { tui_put_char(sf, in, q.x, q.y + y, '|', at); tui_put_char(sf, in, q.x + q.w - 1, q.y + y, '|', at); }
        tui_put_char(sf, in, q.x, q.y, '.', at); tui_put_char(sf, in, q.x + q.w - 1, q.y, '.', at);
        tui_put_char(sf, in, q.x, q.y + q.h - 1, '\'', at); tui_put_char(sf, in, q.x + q.w - 1, q.y + q.h - 1, '\'', at);
    }
    /* the loop's two ends run down to the chip */
    tui_put_str(sf, in, in.x + in.w / 2 - 3, in.y + in.h - 1, "||  ||", A(TUI_MAGENTA));
    const tui_rect mid = tui_rect_make(in.x + rings * 2 + 1, in.y + rings, in.w - rings * 4 - 2, in.h - 1 - rings * 2);
    const bool have = V->have_tag && V->card.tag.uid_len;
    if (!s->nfc || (f != 2 && !have)) {
        if (!s->nfc || f) {
            say_state(sf, mid, !s->nfc ? "The reader does not answer" : "A reader powers this loop", !s->nfc ? NULL : "Its field is on now");
            return;
        }
        /* nobody there: what the loop has looked for and met so far */
        const struct { const char *what; uint32_t n; uint8_t hue; } L[] = {
            {"looks for a card", s->card_polls, B(TUI_MAGENTA)}, {"cards met", s->card_hits, B(TUI_GREEN)},
            {"looks for a reader", s->nfc_samples, B(TUI_MAGENTA)}, {"readers met", s->nfc_events, B(TUI_YELLOW)}};
        const int rows = mid.h >= 8 ? 2 : 1, x = mid.x + (mid.w - 30) / 2;
        for (int i = 0; i < 4 && mid.w >= 30 && mid.h >= 4; i++) {
            const int y = mid.y + (mid.h - 4 * rows + rows - 1) / 2 + i * rows;
            snprintf(t, sizeof(t), "%lu", (unsigned long)L[i].n);
            put_r(sf, mid, x + 10, y, L[i].n ? L[i].hue : LS_ATTR_DIM, t);
            put(sf, mid, x + 12, y, LS_ATTR_DIM, "%s", L[i].what);
        }
        return;
    }
    /* the card itself; after it is lifted it stays, faded, with its numbers */
    int cw = mid.w > 40 ? 40 : mid.w, ch = mid.h > 13 ? 13 : mid.h;
    const tui_rect c = tui_rect_make(mid.x + (mid.w - cw) / 2, mid.y + (mid.h - ch) / 2, cw, ch);
    const uint8_t edge = f == 2 ? B(TUI_WHITE) : A(TUI_WHITE);
    tui_fill(sf, tui_rect_make(c.x + 1, c.y + 1, c.w - 2, c.h - 2), ' ', A(TUI_WHITE));
    tui_box(sf, c, NULL, edge);
    if (c.h < 6) return;
    char name[26];
    snprintf(name, sizeof(name), "%s", card_name());
    tui_put_str(sf, c, c.x + 2, c.y + 1, name, f == 2 ? B(TUI_GREEN) : A(TUI_GREEN));
    put_r(sf, c, c.x + c.w - 2, c.y + 1, f == 2 ? B(TUI_GREEN) : LS_ATTR_FAINT, ")))");
    if (have && c.h >= 7) put_r(sf, c, c.x + c.w - 2, c.y + 2, f == 2 ? B(TUI_YELLOW) : A(TUI_YELLOW), nfct_tech(V->card.tech));
    if (c.h >= 9) {
        tui_put_str(sf, c, c.x + 2, c.y + 3, "[=|=]", A(TUI_YELLOW)); tui_put_str(sf, c, c.x + 2, c.y + 4, "[=|=]", A(TUI_YELLOW));
    }
    char uid[36] = "";
    /* NFC-V says its number backwards: it is written from its E0 on */
    if (have && V->card.family == NFCT_PRIVATE) return;
    if (have) {
        const uint8_t *id = V->card.tag.uid;
        const unsigned n = V->card.tag.uid_len > 10 ? 10 : V->card.tag.uid_len;
        uint8_t turned[10];
        for (unsigned i = 0; i < n; i++) turned[i] = V->card.tech == NFCT_V ? id[n - 1 - i] : id[i];
        hexes(uid, sizeof(uid), turned, n, (int)n * 3 - 1 > c.w - 4 ? "" : " ");
    } else snprintf(uid, sizeof(uid), "READ shows its number");
    tui_put_str(sf, c, c.x + 2, c.y + c.h - 4, uid, have ? B(TUI_WHITE) : LS_ATTR_DIM);
    if (have) card_facts(sf, c);
}
/* One record as words: a link, a text, or its type and size. */
static uint8_t record_words(const ls_nfc_ndef_record_t *rec, char *out, size_t cap)
{
    const uint8_t *lang, *text;
    uint8_t lang_len, prefix;
    size_t n;
    bool wide;
    if (ls_ndef_decode_uri(rec, &prefix, &text, &n)) {
        static const char *const PRE[] = {"", "http://www.", "https://www.", "http://", "https://", "tel:", "mailto:"};
        snprintf(out, cap, "%s%.*s", prefix < 7 ? PRE[prefix] : "", (int)n, (const char *)text);
        return B(TUI_CYAN);
    }
    if (ls_ndef_decode_text(rec, &lang, &lang_len, &text, &n, &wide) && !wide) {
        snprintf(out, cap, "%.*s", (int)n, (const char *)text);
        return B(TUI_WHITE);
    }
    snprintf(out, cap, "%.*s, %u bytes", (int)(rec->type_len > 24 ? 24 : rec->type_len), rec->type ? (const char *)rec->type : "", (unsigned)rec->payload_len);
    return A(TUI_WHITE);
}
static void contents(tui_surface *sf, tui_rect r)
{
    if (r.h < 5) return;
    const bool held = V->have_tag && V->card.tag.uid_len;
    ls_panel_box(sf, r, held ? "WHAT IT HOLDS" : "ON THE LOOP", TUI_MAGENTA);
    const tui_rect in = tui_rect_make(r.x + 2, r.y + 1, r.w - 4, r.h - 2);
    if (!held) {
        nfc_trace(sf, tui_rect_make(in.x, in.y, in.w, in.h - 1));
        const int f = field_now();
        const char *w = V->st.tag_busy ? "Hold it still" : V->have_tag && V->card.tag.status[0] ? V->card.tag.status : f == 2 ? "Card here" : f ? "Reader field here" : "Quiet";
        put(sf, in, in.x, in.y + in.h - 1, f ? B(TUI_GREEN) : LS_ATTR_DIM, "%s", w);
        char t[24];
        snprintf(t, sizeof(t), "%lu events", (unsigned long)(V->st.nfc_events + V->st.card_hits));
        put_r(sf, in, in.x + in.w, in.y + in.h - 1, LS_ATTR_DIM, t);
        return;
    }
    int y = in.y;
    if (V->card.tag.len) {
        ls_nfc_ndef_record_t rec[4];
        size_t n = 0;
        ls_ndef_parse(V->card.tag.ndef, V->card.tag.len, rec, 4, &n);
        for (size_t i = 0; i < n && y < in.y + in.h - 2; i++) {
            char words[160];
            const uint8_t at = record_words(&rec[i], words, sizeof(words));
            for (const char *p = words; *p && y < in.y + in.h - 2; y++) {
                const int len = (int)strlen(p) < in.w ? (int)strlen(p) : in.w;
                put(sf, in, in.x, y, at, "%.*s", len, p);
                p += len;
            }
        }
        y++;
        for (unsigned k = 0; k < V->card.tag.len && y < in.y + in.h - 1; y++) {
            int x = in.x + put(sf, in, in.x, y, LS_ATTR_FAINT, "%02X  ", k);
            const unsigned per = in.w >= 52 ? 16 : 12;
            for (unsigned i = 0; i < per && k < V->card.tag.len; i++, k++)
                x += put(sf, in, x, y, V->card.tag.ndef[k] >= 32 && V->card.tag.ndef[k] < 127 ? B(TUI_GREEN) : A(TUI_GREEN), "%02X ", V->card.tag.ndef[k]);
        }
    } else { say_state(sf, in, V->card.tag.writable ? "Empty, ready to write" : V->card.tag.status, NULL); return; }
    put(sf, in, in.x, in.y + in.h - 1, V->card.tag.writable ? B(TUI_GREEN) : LS_ATTR_DIM, "%s", V->card.tag.status);
}
static void draw_nfc(tui_surface *sf, tui_rect r)
{
    if (r.w >= 90) {
        const int w = r.w / 2;
        loop_glass(sf, tui_rect_make(r.x, r.y, w, r.h));
        contents(sf, tui_rect_make(r.x + w + 1, r.y, r.w - w - 1, r.h));
        return;
    }
    const int c = r.h > 40 ? r.h * 2 / 5 : r.h / 3;
    loop_glass(sf, tui_rect_make(r.x, r.y, r.w, r.h - c));
    contents(sf, tui_rect_make(r.x, r.y + r.h - c, r.w, c));
}

/* ---- actions -------------------------------------------------------------- */

static ls_rsel_radio_t viewed(void) { return page == PG_NFC ? LS_RSEL_NFC : page == PG_24 ? LS_RSEL_NRF24 : LS_RSEL_CC1101; }
static void go(int p)
{
    page = (uint8_t)((p + PG_N) % PG_N);
    focus = -1;
    if (page != PG_DECK) ls_rsel_set(LS_RSEL_MIXRF, viewed());
    if (V) { V->polled = 0; if (V->wf_of != page) ls_pwf_release(&V->wf); }
}
static void radio_chosen(ls_rsel_radio_t r) { go(r == LS_RSEL_NFC ? PG_NFC : r == LS_RSEL_NRF24 ? PG_24 : PG_SUB); }
static void open_radio(void)
{
    ls_rsel_open_capture(LS_RSEL_MIXRF, radio_chosen, page == PG_SUB ? hold_hz : 0);
}
static void hold_at(uint32_t hz)
{
    const bool ok = (hz >= 300000000 && hz <= 348000000) || (hz >= 387000000 && hz <= 464000000) || (hz >= 779000000 && hz <= 928000000);
    if (!ok) { say("The CC1101 tunes 300-348, 387-464 and 779-928 MHz"); return; }
    hold_hz = hz;
    paused = false;
}
static void hold_typed(double mhz) { hold_at((uint32_t)(mhz * 1e6 + 0.5)); }
static void pkt_ch_typed(double mhz) { if (mhz >= 2400 && mhz <= 2525) { pkt_ch = (uint8_t)(mhz - 2400); if (V) V->want = 0; } }
static void pkt_addr_typed(const char *s) { pkt_addr = (uint32_t)strtoul(s, NULL, 16) & 0xffffff; if (V) V->want = 0; }
/* A short NDEF message: a link when it looks like one, else plain text. */
static void tag_typed(const char *s)
{
    uint8_t m[256];
    size_t n = strlen(s);
    if (!n || n > 240) return;
    const bool https = !strncmp(s, "https://", 8), http = !strncmp(s, "http://", 7);
    size_t at = 0;
    m[at++] = 0xd1; m[at++] = 1;
    if (http || https) { s += https ? 8 : 7; n = strlen(s); m[at++] = (uint8_t)(n + 1); m[at++] = 'U'; m[at++] = https ? 4 : 3; }
    else { m[at++] = (uint8_t)(n + 3); m[at++] = 'T'; m[at++] = 2; m[at++] = 'e'; m[at++] = 'n'; }
    memcpy(m + at, s, n);
    if (nfct_write(m, at + n)) say("Writing, hold the tag still");
    else if (V && V->have_tag && V->card.tag.writable && at + n > V->card.tag.capacity) say("Too long, this tag has room for %u bytes", V->card.tag.capacity);
    else say("The tag cannot be written now");
}
static void save_card(void)
{
    char t[64];
    nfct_save(t, sizeof(t));
    say("%s", t);
}
static void cards_open(void)
{
    if (!V->st.nfc || V->st.busy) { say("The keyboard's NFC reader does not answer"); return; }
    ls_mixrf_stop(); V->want = 0;
    ls_pwf_release(&V->wf);
    card_suite = true;
    ls_scr_nfc.enter();
}
static void mark(void)
{
    char text[192];
    bool ok = false;
    if (page == PG_NFC || (page == PG_DECK && field_now())) {
        snprintf(text, sizeof(text), "NFC: %s. %s", field_now() == 2 ? "card on the loop" : field_now() ? "reader field present" : "nothing on the loop",
                 V->have_tag && V->card.tag.uid_len ? card_name() : "");
        ok = ls_field_mark_radio("NFC observation", text, LS_FIELD_NFC, 13560000, 0);
    } else if (page == PG_24 && V->nrow) {
        int peak = 0;
        for (int i = 1; i < LS_MIXRF_CHANNELS; i++) if (V->busy[i] > V->busy[peak]) peak = i;
        snprintf(text, sizeof(text), "2.4 GHz: busiest %d MHz in %d%% of passes, quietest %d MHz. Energy above about -64 dBm.",
                 2400 + peak, V->busy[peak] * 100 / V->nrow, quiet_mhz());
        ok = ls_field_mark_radio("2.4 GHz observation", text, LS_FIELD_NRF24, 2400000000u + (uint32_t)peak * 1000000u, 0);
    } else {
        float dbm = 0;
        const int n = peak_bin(&dbm, NULL);
        if (hold_hz && V->nlev) dbm = V->lev[0].dbm2 / 2.0f;
        else if (n < 0) { say("Nothing to mark yet"); return; }
        const uint32_t hz = hold_hz ? hold_hz : bin_hz(n);
        snprintf(text, sizeof(text), "CC1101: %.3f MHz at about %.0f dBm.", hz / 1e6, dbm);
        ok = ls_field_mark_radio("Sub-GHz observation", text, LS_FIELD_CC1101, hz, 0);
    }
    say("%s", ok ? "Marked in NOTES" : "NOTES is busy, try again");
}
static void act_pause(void)
{
    if (V && !V->st.keyboard && !V->st.busy) { say("Looking for the keyboard"); ls_mixrf_probe(); return; }
    paused = !paused;
    if (V) V->polled = 0;
}

/* ---- options -------------------------------------------------------------- */

static const char *BAND_NAMES[BANDS];
static const char *const MOD_NAMES[] = {"OOK", "2-FSK"};
static const char *const BW_NAMES[] = {"102 kHz", "203 kHz", "406 kHz", "650 kHz"};
static const uint16_t BW_KHZ[] = {102, 203, 406, 650};
static const char *const RATE_NAMES[] = {"1200", "3800", "9600", "38400"};
static const uint32_t RATES[] = {1200, 3800, 9600, 38400};
static const char *const PWR_NAMES[] = {"-10 dBm", "0 dBm", "+5 dBm", "+10 dBm"};
static const int8_t PWR[] = {-10, 0, 5, 10};
enum { OA_SAVE, OA_CARDS, OA_MARK, OA_PROBE, OA_RADIO, OA_ADDR };
static int o_get(const ls_opt_t *o)
{
    switch (o->arg) {
    case 0: return band;
    case 1: return prof.fsk;
    case 2: for (int i = 0; i < 4; i++) if (BW_KHZ[i] == prof.bw_khz) return i; return 3;
    case 3: for (int i = 0; i < 4; i++) if (RATES[i] == prof.bps) return i; return 1;
    default: for (int i = 0; i < 4; i++) if (PWR[i] == send_dbm) return i; return 3;
    }
}
static void o_set(const ls_opt_t *o, int v)
{
    switch (o->arg) {
    case 0: band = (uint8_t)v; hold_hz = 0; break;
    case 1: prof.fsk = v != 0; break;
    case 2: prof.bw_khz = BW_KHZ[v & 3]; break;
    case 3: prof.bps = RATES[v & 3]; break;
    default: send_dbm = PWR[v & 3];
    }
}
static void o_do(const ls_opt_t *o)
{
    if (!V) return;
    if (o->arg == OA_SAVE) save_card();
    else if (o->arg == OA_CARDS) cards_open();
    else if (o->arg == OA_MARK) mark();
    else if (o->arg == OA_PROBE) { ls_mixrf_probe(); say("Looking at the radios again"); }
    else if (o->arg == OA_RADIO) open_radio();
    else { char t[8]; snprintf(t, sizeof(t), "%06lX", (unsigned long)pkt_addr); ls_keyboard_open("PACKET ADDRESS, 6 HEX DIGITS", t, 6, pkt_addr_typed); }
}
static void o_addr(const ls_opt_t *o, char *out, size_t n) { (void)o; snprintf(out, n, "%06lX", (unsigned long)pkt_addr); }
static const ls_opt_t OPT[] = {
    {.label = "BAND", .kind = LS_OPT_CYCLE, .page_key = 'b', .names = BAND_NAMES, .n = BANDS, .arg = 0, .get = o_get, .set = o_set},
    {.label = "MODULATION", .kind = LS_OPT_CYCLE, .names = MOD_NAMES, .n = 2, .arg = 1, .get = o_get, .set = o_set},
    {.label = "RX WIDTH", .kind = LS_OPT_CYCLE, .names = BW_NAMES, .n = 4, .arg = 2, .get = o_get, .set = o_set},
    {.label = "DATA RATE", .kind = LS_OPT_CYCLE, .names = RATE_NAMES, .n = 4, .arg = 3, .get = o_get, .set = o_set},
    {.label = "SEND POWER", .kind = LS_OPT_CYCLE, .names = PWR_NAMES, .n = 4, .arg = 4, .get = o_get, .set = o_set},
    {.label = "ADDRESS", .kind = LS_OPT_ACTION, .mark = LS_OPT_SETS, .arg = OA_ADDR, .act = o_do, .show = o_addr, .leaves = true},
    {.label = "SAVE CARD", .kind = LS_OPT_ACTION, .page_key = 's', .arg = OA_SAVE, .act = o_do},
    {.label = "CARD BLOCKS", .kind = LS_OPT_ACTION, .mark = LS_OPT_OPENS, .arg = OA_CARDS, .act = o_do, .leaves = true},
    {.label = "MARK IN NOTES", .kind = LS_OPT_ACTION, .page_key = 'j', .arg = OA_MARK, .act = o_do},
    {.label = "LOOK FOR RADIOS", .kind = LS_OPT_ACTION, .arg = OA_PROBE, .act = o_do},
    {.label = "RADIO", .kind = LS_OPT_ACTION, .mark = LS_OPT_OPENS, .arg = OA_RADIO, .act = o_do, .leaves = true}};
static const ls_opt_ctx_t CTX = {.name = "MIX-RF", .job = -1, .radio = LS_RSEL_NONE, LS_OPT_ROWS(OPT), .tag = "RADIOS"};

/* ---- keys: four on the bar, per page --------------------------------------- */

#define KEYS 4
static char kv[KEYS][16];
#define KEY(l, v, k, lit, off) (ls_btn_t){.label = (l), .value = (v), .key = (k), .on = (lit), .dim = (off)}
static void page_keys(ls_btn_t k[KEYS])
{
    const ls_mixrf_status_t *s = &V->st;
    const bool lost = !s->keyboard && !s->busy && s->ready;
    k[2] = KEY(lost ? "LOOK" : "RECEIVE", lost ? "again" : paused ? "off" : "on", 'x', !paused && !lost, false);
    k[3] = ls_opt_button(&CTX);
    if (page == PG_DECK) {
        k[0] = KEY("BAND", BAND[band].name, 'b', false, !s->cc);
        k[1] = KEY("MARK", "note", 'j', false, !s->keyboard);
    } else if (page == PG_SUB) {
        const int n = peak_bin(NULL, NULL);
        if (hold_hz) {
            snprintf(kv[0], sizeof(kv[0]), "%s", BAND[band].name);
            k[0] = KEY("SWEEP", kv[0], 'b', false, !s->cc);
            snprintf(kv[1], sizeof(kv[1]), "%.3f", hold_hz / 1e6);
            k[1] = KEY("TUNE", kv[1], 't', false, !s->cc);
            snprintf(kv[2], sizeof(kv[2]), "%+d dBm", send_dbm);
            k[2] = KEY("SEND", s->transmitting ? "sending" : kv[2], 's', s->transmitting, !V->have_burst || cc_taken());
        } else {
            k[0] = KEY("BAND", BAND[band].name, 'b', false, !s->cc);
            if (n >= 0) snprintf(kv[1], sizeof(kv[1]), "%.3f", bin_hz(n) / 1e6);
            k[1] = KEY("HOLD", n >= 0 ? kv[1] : "peak", 't', false, n < 0);
        }
    } else if (page == PG_24) {
        snprintf(kv[1], sizeof(kv[1]), "%u MHz", 2400u + pkt_ch);
        k[0] = KEY("PACKETS", packets_on ? "on" : "off", 'k', packets_on, !s->nrf || nrf_taken());
        k[1] = KEY("CHANNEL", kv[1], 't', false, !s->nrf);
    } else {
        k[0] = KEY("READ", s->tag_busy ? "hold still" : "card", 'r', s->tag_busy, !s->nfc || s->tag_busy);
        k[1] = KEY("WRITE", "message", 'w', false, !s->nfc || s->tag_busy || !V->have_tag || !V->card.tag.writable);
    }
}
static void press(int i)
{
    if (!V) return;
    if (i == 3) { ls_opt_open(&CTX); return; }
    if (i == 2 && !(page == PG_SUB && hold_hz)) { act_pause(); return; }
    if (page == PG_DECK) {
        if (i == 0) { band = (uint8_t)((band + 1) % BANDS); hold_hz = 0; }
        else mark();
    } else if (page == PG_SUB) {
        if (i == 0) { if (hold_hz) hold_hz = 0; else band = (uint8_t)((band + 1) % BANDS); }
        else if (i == 1) {
            const int n = peak_bin(NULL, NULL);
            if (!hold_hz && n >= 0) hold_at(bin_hz(n));
            else ls_numpad_open("FREQUENCY", "MHz", hold_hz / 1e6, hold_typed);
        } else if (!ls_mixrf_burst_send(send_dbm)) say("%s", V->st.status);
        else say("Sending the last catch");
    } else if (page == PG_24) {
        if (i == 0) { packets_on = !packets_on; paused = false; }
        else ls_numpad_open("PACKET CHANNEL", "MHz", 2400.0 + pkt_ch, pkt_ch_typed);
    } else if (i == 0) { if (!nfct_read()) say("%s", V->st.status); }
    else ls_keyboard_open_lower("WRITE TO THE TAG: TEXT OR A LINK", "", 200, tag_typed);
}

/* ---- the frame ------------------------------------------------------------ */

static void tabs(tui_surface *sf, tui_rect r)
{
    const int w = r.w / PG_N;
    for (int i = 0; i < PG_N; i++) {
        const int x = r.x + i * w, bw = (i == PG_N - 1 ? r.x + r.w - x : w - 1);
        const bool on = i == page;
        const uint8_t edge = on ? B(HUE[i]) : A(HUE[i]);
        const char rule = on ? '=' : '-';
        V->tab[i] = tui_rect_make(x, r.y, bw, r.h);
        tui_put_char(sf, r, x, r.y, '+', edge); tui_hline(sf, r, x + 1, r.y, bw - 2, rule, edge); tui_put_char(sf, r, x + bw - 1, r.y, '+', edge);
        tui_put_char(sf, r, x, r.y + r.h - 1, '+', edge); tui_hline(sf, r, x + 1, r.y + r.h - 1, bw - 2, rule, edge); tui_put_char(sf, r, x + bw - 1, r.y + r.h - 1, '+', edge);
        tui_vline(sf, r, x, r.y + 1, r.h - 2, '|', edge); tui_vline(sf, r, x + bw - 1, r.y + 1, r.h - 2, '|', edge);
        tui_fill(sf, tui_rect_make(x + 1, r.y + 1, bw - 2, r.h - 2), on ? ' ' : LS_TUI_SHADE_25, on ? TUI_ATTR(TUI_BLACK, HUE[i]) : A(HUE[i]));
        tui_put_char(sf, r, x + 2, r.y, (char)('1' + i), B(TUI_WHITE));
        char t[16];
        const int ly = r.y + 1 + (r.h - 2 - (r.h >= 4 ? 2 : 1)) / 2;
        int n = snprintf(t, sizeof(t), " %s ", PAGE[i]);
        tui_put_str(sf, r, x + (bw - n) / 2, ly, t, B(TUI_WHITE));
        if (r.h >= 4) { n = snprintf(t, sizeof(t), " %s ", PAGE_ART[i]); tui_put_str(sf, r, x + (bw - n) / 2, ly + 1, t, B(HUE[i])); }
    }
}
static void body(tui_surface *sf, tui_rect r)
{
    memset(V->rack, 0, sizeof(V->rack));
    V->plot = tui_rect_make(0, 0, 0, 0);
    if (page == PG_DECK) draw_deck(sf, r);
    else if (page == PG_SUB) draw_sub(sf, r);
    else if (page == PG_24) draw_24(sf, r);
    else draw_nfc(sf, r);
}
/* One line of news over the keys: what just happened, else what is wrong,
   else what the radios are doing. */
static const char *news(uint8_t *at)
{
    *at = B(TUI_GREEN);
    if (said[0] && now_ms() - said_ms < 5000) return said;
    said[0] = 0;
    *at = B(TUI_YELLOW);
    if (V->st.ready && !V->st.busy && !V->st.keyboard) return "Keyboard board not found, seat it firmly";
    *at = LS_ATTR_DIM;
    return V->st.status;
}
static bool key(ls_tk_t k, char c);
#if LS_TUI_HAS_COMPACT
enum { DC_PAGE, DC_CARDS = DC_PAGE + PG_N, DC_MARK, DC_PROBE, DC_ADDR, DC_BAND };
static const char *const MENUS[] = {"Radio", "View"};
static void desk_cmd(int n)
{
    if (n < DC_PAGE + PG_N) go(n - DC_PAGE);
    else if (n >= DC_BAND && n < DC_BAND + BANDS) { band = (uint8_t)(n - DC_BAND); hold_hz = 0; go(PG_SUB); }
    else if (n == DC_ADDR) o_do(&OPT[5]);
    else if (n == DC_CARDS) cards_open();
    else if (n == DC_MARK) mark();
    else if (n == DC_PROBE) ls_mixrf_probe();
}
static void desk_fill(int which, ls_dui_menu_t *m)
{
    if (which == 1) { for (int i = 0; i < PG_N; i++) ls_dui_menu_item(m, PAGE[i], NULL, LS_DF_CMD + DC_PAGE + i, page == i ? LS_DUI_CHECK : 0); return; }
    for (int i = 0; i < BANDS; i++) ls_dui_menu_item(m, BAND[i].name, NULL, LS_DF_CMD + DC_BAND + i, band == i ? LS_DUI_CHECK : 0);
    ls_dui_menu_rule(m);
    ls_dui_menu_item(m, "Packet address...", NULL, LS_DF_CMD + DC_ADDR, 0);
    ls_dui_menu_item(m, "Card blocks...", "C", LS_DF_CMD + DC_CARDS, V && V->st.nfc ? 0 : LS_DUI_OFF);
    ls_dui_menu_rule(m);
    ls_dui_menu_item(m, "Mark a note", "J", LS_DF_CMD + DC_MARK, 0);
    ls_dui_menu_item(m, "Look for the radios", "P", LS_DF_CMD + DC_PROBE, 0);
    ls_dui_menu_item(m, "Options...", "O", 'o', 0);
}
static const ls_df_app_t DESK = {MENUS, 2, desk_fill, key, desk_cmd, TUI_CYAN};
#endif
static void draw(tui_surface *sf, tui_rect a)
{
    if (card_suite) { ls_scr_nfc.draw(sf, a); return; }
    if (!V) { ls_panel_notice(sf, a, NULL, "Not enough memory for MIX-RF", "Close an app and come back"); return; }
    if (a.w < 40 || a.h < 18) { ls_panel_notice(sf, a, NULL, "Enlarge the pane", NULL); return; }
    poll();
    ls_btn_t k[KEYS];
    page_keys(k);
    uint8_t at;
#if LS_TUI_HAS_COMPACT
    if (ls_dui_desk() && a.w >= 60) {
        const tui_rect in = ls_df_begin(sf, a, &DESK, true);
        for (int i = 0; i < PG_N; i++) ls_df_tool(sf, PAGE[i], '1' + i, page == i, false, HUE[i]);
        ls_df_gap();
        for (int i = 0; i < KEYS; i++) {
            char t[40];
            snprintf(t, sizeof(t), k[i].value && i < 3 ? "%s %s" : "%s", k[i].label, k[i].value);
            ls_df_tool(sf, t, k[i].key, k[i].on, k[i].dim, HUE[page]);
        }
        body(sf, in);
        ls_tui_status_set(news(&at), NULL);
        ls_df_end(sf);
        return;
    }
#endif
    const bool wide = a.w >= 90;
    const int th = wide ? 3 : 5, kh = wide || ls_tui_is_square() ? 4 : 6;
    tabs(sf, tui_rect_make(a.x, a.y, a.w, th));
    body(sf, tui_rect_make(a.x, a.y + th, a.w, a.h - th - kh - 1));
    const char *n = news(&at);
    ls_safe_line(sf, a, a.y + a.h - kh - 1, n, at);
    const uint8_t hues[KEYS] = {HUE[page], HUE[page], paused ? TUI_YELLOW : TUI_GREEN, TUI_CYAN};
    ls_btn_bar_grid_slot(sf, tui_rect_make(a.x, a.y + a.h - kh, a.w, kh), k, KEYS, focus, 0, 1, hues);
}

static bool provider(ls_field_sample_t *out)
{
    ls_mixrf_level_t l;
    if (!ls_mixrf_level(0, &l) || now_ms() - l.ms > 2000) return false;
    out->frequency = l.hz; out->packets = 0; out->rssi = l.dbm2 / 2.0f; out->snr = NAN;
    out->signal_valid = out->radio_valid = true;
    return true;
}
static bool provider_24(ls_field_sample_t *out)
{
    ls_mixrf_status_t s;
    ls_mixrf_snapshot(&s);
    if (!s.scanning || !s.sweeps) return false;
    out->frequency = 2400000000u + (uint32_t)s.channel * 1000000u;
    out->packets = 0; out->rssi = out->snr = NAN; out->signal_valid = false; out->radio_valid = true;
    return true;
}
static bool provider_nfc(ls_field_sample_t *out)
{
    ls_mixrf_status_t s;
    ls_mixrf_snapshot(&s);
    if (!(s.nfc_watching && s.nfc_samples) && !(s.card_scanning && s.card_polls)) return false;
    out->frequency = 13560000; out->packets = 0; out->rssi = out->snr = NAN; out->signal_valid = false; out->radio_valid = true;
    return true;
}
static void enter(void)
{
    for (int i = 0; i < BANDS; i++) BAND_NAMES[i] = BAND[i].name;
#ifdef ESP_PLATFORM
    if (!V) V = heap_caps_calloc(1, sizeof(*V), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
    if (!V) V = calloc(1, sizeof(*V));
#endif
    focus = -1; slot = 0; card_suite = false; paused = false; said[0] = 0;
    if (V) V->wf_of = -1;
    if (page != PG_DECK) radio_chosen(ls_rsel_get(LS_RSEL_MIXRF));
    ls_rsel_track(LS_RSEL_MIXRF, viewed);
    ls_field_start(); ls_field_watch(true);
    ls_field_provider(LS_FIELD_CC1101, provider); ls_field_provider(LS_FIELD_NRF24, provider_24); ls_field_provider(LS_FIELD_NFC, provider_nfc);
    ls_mixrf_start();
}
static void leave(void)
{
    card_suite = false;
    ls_mixrf_stop();
    nfct_search(false);
    ls_field_watch(false);
    if (!V) return;
    ls_pwf_release(&V->wf);
    ls_pwf_free(&V->wf);
#ifdef ESP_PLATFORM
    heap_caps_free(V);
#else
    free(V);
#endif
    V = NULL;
}
/* Before the module leaves memory (ls_mod.c). FIELD asks these for a level; enter() names them again. */
bool ls_tools_release(void);
bool ls_tools_release(void)
{
    ls_field_provider(LS_FIELD_CC1101, NULL); ls_field_provider(LS_FIELD_NRF24, NULL); ls_field_provider(LS_FIELD_NFC, NULL);
    return true;
}
static bool key(ls_tk_t k, char c)
{
    if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
    if (card_suite) {
        if (k == LS_TK_ESC) { card_suite = false; return true; }
        return ls_scr_nfc.key(k, c);
    }
    if (!V) return false;
#if LS_TUI_HAS_COMPACT
    if (ls_df_on(&DESK) && ls_df_key(k, c)) return true;
#endif
    if (k == LS_TK_TAB) { go(page + 1); return true; }
    if (k == LS_TK_ESC && page != PG_DECK) {
        hold_hz = 0;
        go(PG_DECK);
        return true;
    }
    if (ls_btn_navigate(k, &slot, &focus, false)) return true;
    if (k == LS_TK_ENTER) { if (focus >= 0 && focus < KEYS && ls_btn_enabled(0, focus)) press(focus); return true; }
    if (k != LS_TK_CHAR || !c) return false;
    if (c >= '1' && c < '1' + PG_N) { go(c - '1'); return true; }
    if (c == 'v') { go(page + 1); return true; }
    if (c == 'c') { cards_open(); return true; }
    if (c == 'j') { mark(); return true; }
    if (c == 's' && page == PG_NFC) { save_card(); return true; }
    if (c == 'p') { ls_mixrf_probe(); return true; }
    if (c == 'f') { ls_numpad_open("FREQUENCY", "MHz", hold_hz ? hold_hz / 1e6 : 433.92, hold_typed); go(PG_SUB); return true; }
    ls_btn_t b[KEYS];
    page_keys(b);
    for (int i = 0; i < KEYS; i++) if (b[i].key == c) { if (!b[i].dim) press(i); return true; }
    if (c == 'x') { act_pause(); return true; }
    if (c == 'r') { open_radio(); return true; }
    return ls_opt_key(&CTX, c);
}
static bool touch(int x, int y)
{
    if (card_suite) { if (!ls_scr_nfc.touch(x, y)) card_suite = false; return true; }
    if (!V) return false;
    for (int i = 0; i < 3; i++) if (V->rack[i].w && tui_rect_contains(V->rack[i], x, y)) { go(i + 1); return true; }
    if (page == PG_SUB && !hold_hz && V->have_sp && V->plot.w > 1 && tui_rect_contains(V->plot, x, y)) {
        /* the peak nearest the finger, two bins either side */
        int n = ((x - V->plot.x) * (V->sp.bins - 1) + (V->plot.w - 1) / 2) / (V->plot.w - 1), best = n;
        for (int i = n - 2; i <= n + 2; i++) if (i >= 0 && i < V->sp.bins && V->top[i] > V->top[best]) best = i;
        hold_at(bin_hz(best));
        return true;
    }
#if LS_TUI_HAS_COMPACT
    if (ls_df_on(&DESK)) { ls_df_touch(x, y); return true; }
#endif
    for (int i = 0; i < PG_N; i++) if (tui_rect_contains(V->tab[i], x, y)) { go(i); return true; }
    const int i = ls_btn_hit(x, y);
    if (i >= 0 && i < KEYS) press(i);
    return true;
}
/* Sideways on the square glass: the next page. */
static bool swipe(int dx, int dy, int col, int row)
{
    if (card_suite) return ls_scr_nfc.swipe && ls_scr_nfc.swipe(dx, dy, col, row);
    if (dx) go(page + (dx < 0 ? 1 : -1));
    return dx != 0;
}

const ls_tui_screen_t ls_scr_mixrf = {.name = "MIX-RF", .hint = "1-4 page   T tune   J mark", .enter = enter, .leave = leave, .draw = draw, .key = key, .touch = touch, .swipe = swipe};
