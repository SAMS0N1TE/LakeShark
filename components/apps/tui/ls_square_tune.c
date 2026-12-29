#include "ls_square_tune.h"
#include "ls_box.h"
#include "scan_engine.h"
#include "ls_wf_drag.h"
#include "ls_wf_source.h"
#include "ls_options.h"
#include "ls_tui_touch.h"
#include "ls_braille.h"
#include "ls_geo.h"
#include "ls_text.h"
#include <math.h>
#include "apps/fm/fm_spectrum.h"
#include "esp_attr.h"
#include "esp_timer.h"
#include "ls_slide.h"
#include "ls_i18n.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "ls_rf_panel_impl.h"

void ls_sq_tune_draw(ls_radio_tune_t *t, tui_surface *sf, tui_rect r)
{
    char step[12], dn[14], up[14];
    ls_radio_tune_step_label(t->step(), step, sizeof(step));
    snprintf(dn, sizeof(dn), "-%s", step);
    snprintf(up, sizeof(up), "+%s", step);
    const int dir = scan_engine_seek_direction();
    const bool scan = scan_engine_active(), hold = scan && scan_engine_manual_hold();
    const ls_sq_key_t k[5] = {
        { "STEP", TUI_YELLOW, false, 0, step },
        { scan ? "NEXT" : "<<", TUI_CYAN, dir < 0, 1, scan ? NULL : dir < 0 ? "stop" : "seek" },
        { scan ? "SKIP" : "<", TUI_GREEN, false, 2, scan ? NULL : dn },
        { scan ? hold ? "RESUME" : "HOLD" : ">", TUI_GREEN, hold, 3, scan ? NULL : up },
        { scan ? "STOP" : ">>", TUI_CYAN, dir > 0, 4, scan ? NULL : dir > 0 ? "stop" : "seek" },
    };
    ls_sq_keys_draw(sf, r, k, 5);
    for (int i = 0; i < 5; ++i) t->keys[i] = ls_sq_key_rect(r, k, 5, i);
}

/* The pad's figures are three cells by three rows in half blocks: the keys are
   five rows, so their own rules stay clear of them. A row of dots is three bits. */
static void figure(tui_surface *sf, tui_rect k, const uint8_t dot[5])
{
    const uint8_t ink = TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK), rev = TUI_ATTR(TUI_BLACK, TUI_WHITE | TUI_BRIGHT);
    const int x = k.x + (k.w - 5) / 2, y = k.y + (k.h - 3) / 2;
    tui_fill(sf, tui_rect_make(x, y, 5, 3), ' ', ink);
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 3; ++c) {
            const bool up = dot[2 * r] >> (2 - c) & 1, dn = r < 2 && (dot[2 * r + 1] >> (2 - c) & 1);
            if (up || dn) tui_put_char(sf, k, x + 1 + c, y + r, up && dn ? LS_TUI_SHADE_FULL : LS_TUI_BLOCK_UPPER, up ? ink : rev);
        }
}

void ls_sq_pad_draw(tui_surface *sf, tui_rect a, uint32_t tuned_hz, const char *entry, bool invalid,
                    uint32_t blink, tui_rect keys[12], tui_rect actions[3])
{
    static const uint8_t DOT[11][5] = {
        { 2, 6, 2, 2, 7 }, { 7, 1, 7, 4, 7 }, { 7, 1, 3, 1, 7 }, { 5, 5, 7, 1, 1 }, { 7, 4, 7, 1, 7 }, { 7, 4, 7, 5, 7 },
        { 7, 1, 1, 2, 2 }, { 7, 5, 7, 5, 7 }, { 7, 5, 7, 1, 7 }, { 0, 0, 0, 0, 2 }, { 7, 5, 5, 5, 7 },
    };
    const uint8_t edge = TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLACK);
    char buf[32];
    tui_hline(sf, a, a.x, a.y, a.w, '=', TUI_ATTR(TUI_CYAN, TUI_BLACK));
    snprintf(buf, sizeof(buf), " ON %u.%04u MHz ", (unsigned)(tuned_hz / 1000000u), (unsigned)((tuned_hz % 1000000u) / 100u));
    tui_put_str(sf, a, a.x + 2, a.y, buf, edge);
    if (invalid) tui_put_str(sf, a, a.x + a.w - 17, a.y, ls_tr(" INVALID RANGE "), TUI_ATTR(TUI_RED | TUI_BRIGHT, TUI_BLACK));
    const tui_rect g = tui_rect_make(a.x, a.y, a.w, 6);
    const int w = ls_radio_glass_number_w(entry, 1);
    int x = a.x + (a.w - w) / 2;
    if (x < a.x + 1) x = a.x + 1;
    ls_radio_glass_number(sf, g, x, a.y + 1, entry, 1, TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK), NULL);
    if ((blink / 8) & 1)
        for (int i = 0; i < 4 && x + w + 1 + i < a.x + a.w; ++i)
            tui_put_char(sf, g, x + w + (w > 0) + i, a.y + 5, '_', edge);

    static const char *const ACT[3] = { "CLEAR", "CANCEL", "TUNE" };
    const tui_rect p = tui_rect_make(a.x, a.y + 6, a.w, a.h - 6);
    const int gw = p.w * 2 / 3, kh = p.h / 4;
    for (int i = 0; i < 12; ++i) {
        const int x0 = p.x + gw * (i % 3) / 3, x1 = p.x + gw * (i % 3 + 1) / 3;
        keys[i] = tui_rect_make(x0, p.y + i / 3 * kh, x1 - x0 - 1, kh);
        ls_sq_key(sf, keys[i], i == 11 ? "DEL" : "", NULL, i == 11 ? TUI_YELLOW : TUI_CYAN, false);
        if (i < 11) figure(sf, keys[i], DOT[i]);
    }
    for (int i = 0; i < 3; ++i) {
        actions[i] = tui_rect_make(p.x + gw, p.y + i * kh, p.w - gw, i == 2 ? kh * 2 : kh);
        ls_sq_key(sf, actions[i], ACT[i], NULL, i == 2 ? TUI_GREEN : i ? TUI_MAGENTA : TUI_YELLOW, i == 2);
    }
}

int64_t ls_sq_falls_drag(const ls_sq_falls_t *f, uint32_t dial_hz, int dx, uint32_t step)
{
    uint32_t left = 0, span = 0;
    (void)ls_wf_shown(f->plot, &left, &span);
    return (int64_t)dial_hz + ls_wf_drag_hz(span, f->plot.w, dx, step);
}

void ls_sq_scope_keys(ls_sq_falls_t *f, tui_surface *sf, tui_rect bar, const ls_sq_key_t *mine, int n)
{
    static char zoom[8], mark[12];
    f->bar = bar;
    const uint32_t hz = ls_wf_marker_hz();
    const ls_wf_cfg_t *cfg = ls_wf_cfg();
    const char *color = NULL;
    const ls_opt_ctx_t *o = ls_wf_options();
    for (int i = 0; o && i < o->n && !color; i++)
        if (o->opt[i].names && !strcmp(o->opt[i].label, "COLOR") && cfg->palette < o->opt[i].n) color = o->opt[i].names[cfg->palette];
    snprintf(zoom, sizeof(zoom), "%ux", ls_wf_zoom());
    if (hz) snprintf(mark, sizeof(mark), "%u.%04u", (unsigned)(hz/1000000), (unsigned)(hz%1000000/100));
    else snprintf(mark, sizeof(mark), "no mark");
    const ls_sq_key_t own[4] = {
        { "ZOOM", TUI_CYAN, ls_wf_zoom() > 1, 'z', zoom }, { "HOLD", TUI_RED, cfg->paused, 'h', cfg->paused ? "held" : "live" },
        { "COLOR", TUI_MAGENTA, false, 'p', color },
        { "TUNE", TUI_YELLOW, false, 'y', hz && hz == ls_wf_header_frequency() ? NULL : mark },
    };
    f->n = 0;
    for (int i = 0; i < (n ? n : 4) && i < 5; i++) {
        ls_sq_key_t k = n ? mine[i] : own[i];
        for (int j = 0; n && !k.now && j < 4; j++) if (own[j].id == k.id) k = own[j];
        f->k[f->n++] = k;
    }
    tui_fill(sf, bar, ' ', LS_ATTR_DIM);
#ifdef LSSIM_AIR
    if (getenv("LSSIM_LAYOUT")) {
        int oy,ch;
        ls_tui_geometry(NULL,NULL,NULL,&ch);
        ls_tui_inset(NULL,&oy);
        printf("layout-erase %d,%d\n",oy+f->bar.y*ch,f->bar.h*ch);
    }
#endif
    ls_sq_keys_draw(sf, f->bar, f->k, f->n);
}

void ls_sq_falls_draw(ls_sq_falls_t *f, tui_surface *sf, tui_rect a, const ls_sq_key_t *mine, int n,
                      uint32_t dial_hz, uint32_t step)
{
    int sc, sr, c, r;
    int64_t to = 0;
    if (step && dial_hz && ls_tui_touch_held(&sc, &sr, &c, &r) && tui_rect_contains(f->plot, sc, sr) && (c - sc > 3 || sc - c > 3))
        to = ls_sq_falls_drag(f, dial_hz, c - sc, step);
    f->bar = tui_rect_make(a.x, a.y + a.h - LS_SQ_KEY_H, a.w, LS_SQ_KEY_H);
    if (n) {
        char face_keys[6] = {0};
        for (int i = 0; i < n && i < 5; i++) face_keys[i] = mine[i].id;
        f->plot = ls_wf_draw_falls(sf, tui_rect_make(a.x, a.y, a.w, a.h - LS_SQ_KEY_H), face_keys);
    } else {
        ls_wf_draw(sf, tui_rect_make(a.x, a.y, a.w, a.h - 1));
        f->plot = tui_rect_make(a.x + 1, a.y, a.w - 2, a.h - 6);
    }
    ls_sq_scope_keys(f,sf,f->bar,mine,n);
    if (!to) return;
    char t[40];
    const int readout = n ? f->plot.y + f->plot.h + 1 : f->bar.y - 1;
    const tui_rect say = tui_rect_make(a.x + 1, readout, a.w - 2, 1);
    snprintf(t, sizeof(t), "%s %.4f MHz", ls_tr("TO"), to / 1e6);
    tui_fill(sf, say, ' ', LS_ATTR_DIM);
    tui_put_str(sf, say, say.x, say.y, t, TUI_ATTR(TUI_GREEN | TUI_BRIGHT, TUI_BLACK));
}

char ls_sq_falls_hit(const ls_sq_falls_t *f, int col, int row)
{
    if (!tui_rect_contains(f->bar, col, row)) return 0;
    const int id = ls_sq_keys_hit(f->bar, f->k, f->n, col, row);
    return id > 0 ? (char)id : 0;
}

void ls_sq_rail(tui_surface *sf, tui_rect r, int x0, int y, int iw, const ls_radio_chip_t *left, int left_n,
                const ls_radio_chip_t *right, int right_n)
{
    char t[24];
    int x = x0, end = x0 + iw;
    for (int i = right_n - 1; i >= 0; i--) {
        if (!right[i].on || !right[i].text) continue;
        const int w = snprintf(t, sizeof(t), " %.20s ", ls_tr(right[i].text));
        end -= w;
        tui_put_str(sf, r, end, y, t, TUI_ATTR(right[i].hue | TUI_BRIGHT, TUI_BLACK));
    }
    for (int i = 0; i < left_n; i++) {
        if (!left[i].text) continue;
        const int w = snprintf(t, sizeof(t), " %.20s ", ls_tr(left[i].text));
        if (x + w > end) break;
        tui_put_str(sf, r, x, y, t, left[i].on ? TUI_ATTR(left[i].hue | TUI_BRIGHT, TUI_BLACK) : LS_ATTR_DIM);
        x += w + 1;
    }
}

#define BAND_COLS 96
static EXT_RAM_BSS_ATTR float s_band_bins[FM_SPECTRUM_BINS];
static EXT_RAM_BSS_ATTR uint8_t s_band[BAND_COLS];
static uint32_t s_band_ms, s_band_hz, s_band_span;

void ls_sq_band_keep(void)
{
    const uint32_t now = (uint32_t)(esp_timer_get_time() / 1000);
    fm_spectrum_snapshot_t snap;
    if (s_band_span && now - s_band_ms < 1000) return;
    if (!fm_spectrum_read(s_band_bins, FM_SPECTRUM_BINS, now, &snap) || !snap.span_hz) return;
    for (int c = 0; c < BAND_COLS; c++) {
        float top = 0;
        for (int b = c * FM_SPECTRUM_BINS / BAND_COLS; b < (c + 1) * FM_SPECTRUM_BINS / BAND_COLS; b++)
            if (s_band_bins[b] > top) top = s_band_bins[b];
        s_band[c] = (uint8_t)(top >= 1 ? 255 : top * 255);
    }
    s_band_ms = now; s_band_hz = snap.center_hz; s_band_span = snap.span_hz;
}

bool ls_sq_band_last(tui_surface *sf, tui_rect r)
{
    if (!s_band_span || r.h < 3) return false;
    const uint32_t ago = ((uint32_t)(esp_timer_get_time() / 1000) - s_band_ms) / 1000;
    int lo = 255, hi = 0;
    for (int c = 0; c < BAND_COLS; c++) { if (s_band[c] < lo) lo = s_band[c]; if (s_band[c] > hi) hi = s_band[c]; }
    if (hi < lo + 40) hi = lo + 40;
    const int w = r.w - 2, rows = r.h - 1, y = r.y + r.h - 1;
    for (int x = 0; x < w; x++) {
        uint8_t bits[2];
        int lv[2];
        for (int h = 0; h < 2; h++) lv[h] = 1 + (s_band[(2 * x + h) * BAND_COLS / (2 * w)] - lo) * (rows * 4 - 1) / (hi - lo);
        for (int k = 0; k < rows; k++) {
            for (int h = 0; h < 2; h++) {
                const int n = lv[h] - k * 4;
                bits[h] = n > 0 ? ls_braille_column((unsigned)(n > 4 ? 4 : n), h) : 0;
            }
            if (bits[0] | bits[1]) ls_braille_put(sf, r, r.x + 1 + x, y - 1 - k, (int16_t)(0x2800 | bits[0] | bits[1]), LS_ATTR_DIM);
        }
    }
    char t[32];
    snprintf(t, sizeof(t), "%.3f", (s_band_hz - s_band_span / 2) / 1e6);
    tui_put_str(sf, r, r.x + 1, y, t, LS_ATTR_DIM);
    snprintf(t, sizeof(t), "%.3f", (s_band_hz + s_band_span / 2) / 1e6);
    tui_put_str(sf, r, r.x + r.w - 1 - (int)strlen(t), y, t, LS_ATTR_DIM);
    if (ago < 60) snprintf(t, sizeof(t), "%s %us ago", ls_tr("heard"), (unsigned)ago);
    else if (ago < 3600) snprintf(t, sizeof(t), "%s %u min ago", ls_tr("heard"), (unsigned)(ago / 60));
    else snprintf(t, sizeof(t), "%s %u h ago", ls_tr("heard"), (unsigned)(ago / 3600));
    tui_put_str(sf, r, r.x + (r.w - (int)strlen(t)) / 2, y, t, TUI_ATTR(TUI_YELLOW, TUI_BLACK));
    return true;
}
