/* RECEIVER / STATION. The band strip shows measured carrier quieting.
 * Names on saved channels come from the operator's memories. */
#include "fm_stations.h"
#include "fm_rds_view.h"
#include "../../ls_tui_ui.h"
#include "../../ls_slide.h"
#include "apps/fm/fm_bcast.h"
#include "apps/fm/fm_hf.h"
#include "apps/fm/fm_memory.h"
#include "apps/fm/fm_state.h"
#include "lakeshark_backend.h"
#include "scan_engine.h"
#include <stdio.h>
#include <string.h>

enum { CARD, FOUND, SAVED };
static int page, selected, first, count, visible;
static int rows[FM_BAND_COUNT];
static tui_rect keys, list;
static fm_band_t band;
static const char *notice;

static const fm_memory_t *preset(uint32_t hz)
{
    for (int i = 0; i < FM_MEMORIES; ++i) {
        const fm_memory_t *m = fm_memory_at(i);
        if (m->rx == FM_RX_WFM && m->hz == hz) return m;
    }
    return NULL;
}

static void save(void)
{
    if (fm_band_busy()) return;
    int i = fm_memory_find(0);
    for (int k = 0; k < FM_MEMORIES; ++k) {
        const fm_memory_t *m = fm_memory_at(k);
        if (m->rx == FM_RX_WFM && m->hz == FM.freq_hz) { i = k; break; }
    }
    if (i < 0) { notice = "MEMORY FULL / VFO > MEMORY"; return; }
    fm_memory_t m = {.rx = FM_RX_WFM, .hz = FM.freq_hz};
    fm_wfm_status_t st;
    fm_wfm_status(&st);
    if (st.running && st.hz == m.hz && st.rds.synced)
        memcpy(m.name, st.rds.ps, sizeof(m.name));
    if (!m.name[0] && preset(m.hz)) return;
    fm_memory_set(i, &m);
}

static void open_page(int next)
{
    page = next;
    selected = first = count = 0;
    notice = NULL;
}

static bool can_search(void)
{
    return FM.mode == FM_MODE_WFM && !lakeshark_fm_frequency_locked() && !scan_engine_active();
}

static void act(int i)
{
    notice = NULL;
    if (page == CARD) {
        if (!i) open_page(FOUND);
        else save();
    } else if (i == 0) {
        if (fm_band_busy()) fm_band_request(false);
        else if (can_search()) { open_page(FOUND); fm_band_request(true); }
        else notice = "UNLOCK DIAL / STOP SCANNER";
    } else if (i == 1) open_page(page == SAVED ? FOUND : SAVED);
    else if (i == 2) {
        first = first + visible < count ? first + visible : 0;
        selected = first;
    } else {
        fm_band_request(false);
        open_page(CARD);
    }
}

static uint32_t row_hz(int i)
{
    return page == SAVED ? fm_memory_at(rows[i])->hz : FM_BAND_HZ(rows[i]);
}

static void tune(int i)
{
    if (i < 0 || i >= count) return;
    if (!can_search()) { notice = "UNLOCK DIAL / STOP SCANNER"; return; }
    if (fm_band_busy()) { notice = "STOP SEARCH TO TUNE"; return; }
    lakeshark_fm_set_freq(row_hz(i));
    open_page(CARD);
}

static void draw_list(tui_surface *sf, tui_rect a)
{
    fm_band_snapshot(&band);
    count = 0;
    if (page == SAVED) {
        for (int i = 0; i < FM_MEMORIES; ++i) {
            const fm_memory_t *m = fm_memory_at(i);
            if (m->hz && m->rx == FM_RX_WFM) rows[count++] = i;
        }
    } else {
        for (int i = 0; i < band.checked; ++i)
            if (band.quality[i]) rows[count++] = i;
    }
    /* Leave the live station visible while browsing memories. A wide
       window gets a second column. In portrait use the spare rows below
       a short list, keeping the hit rows in place as results arrive. */
    if (a.w >= 88) {
        int left = a.w * 46 / 100;
        fm_rds_draw(sf, tui_rect_make(a.x + left, a.y, a.w-left, a.h));
        a.w = left;
    } else if (!band.running && a.h >= 29) {
        int h = 7 + count * 3;
        if (h < 10) h = 10;
        if (a.h - h >= 17) {
            fm_rds_draw(sf, tui_rect_make(a.x, a.y+h, a.w, a.h-h));
            a.h = h;
        }
    }
    ls_panel_box(sf, a, page == SAVED ? "WFM / SAVED" : "WFM / SEARCH", TUI_MAGENTA);
    int x = a.x + 2, y = a.y + 1, w = a.w - 4;
    const uint8_t gold = TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK);
    const uint8_t cyan = TUI_ATTR(TUI_CYAN | TUI_BRIGHT, TUI_BLACK);
    char buf[80];
    snprintf(buf, sizeof(buf), " %d %s ", count, page == SAVED ? "SAVED" : "FOUND");
    tui_put_str(sf, a, x + w - (int)strlen(buf), a.y, buf, TUI_ATTR(TUI_BLACK, TUI_CYAN));
    if (page == FOUND) {
        snprintf(buf, sizeof(buf), "87.5   %3d/206   %u.%us", band.checked,
                 (unsigned)(band.elapsed_ms / 1000), (unsigned)(band.elapsed_ms / 100 % 10));
        tui_put_str(sf, a, x, y, buf, gold);
        tui_put_str(sf, a, x + w - 5, y++, "108.0", gold);
        const int plot = a.h >= 24 ? 4 : 1;
        for (int k = 0; k < w; ++k) {
            int peak = 0, lo = k * FM_BAND_COUNT / w;
            for (int b = lo; b < (k + 1) * FM_BAND_COUNT / w; ++b)
                if (band.quality[b] > peak) peak = band.quality[b];
            for (int r = 1; r < plot; ++r)
                if (peak >= 48 + r*13)
                    tui_put_char(sf, a, x+k, y+plot-1-r, r == plot-1 ? '^' : '|', cyan);
            tui_put_char(sf, a, x+k, y+plot-1, peak ? '|' : lo < band.checked ? '-' : '.',
                         peak ? gold : lo < band.checked ? cyan : LS_ATTR_DIM);
        }
        y += plot;
    }
    if (notice) tui_put_str(sf, a, x, y++, notice, gold);
    else if (band.failed && page == FOUND) tui_put_str(sf, a, x, y++, "IQ TIMEOUT / CHECK RADIO", gold);
    else if (band.running) {
        snprintf(buf, sizeof(buf), "SEARCHING   %u.%u MHz", (unsigned)(FM.freq_hz/1000000),
                 (unsigned)(FM.freq_hz/100000%10));
        tui_put_str(sf, a, x, y++, buf, cyan);
    } else if (!count) {
        const char *why = page == SAVED ? "NO WFM MEMORIES" :
            band.checked ? "NO CARRIERS FOUND" : "BAND NOT SEARCHED";
        tui_put_str(sf, a, x, y++, why, LS_ATTR_DIM);
    }
    if (count && w >= 39 && a.h >= 13) {
        tui_put_str(sf, a, x + 2, y, "FREQUENCY", LS_ATTR_DIM);
        tui_put_str(sf, a, x + 15, y, "STATION", LS_ATTR_DIM);
        tui_put_str(sf, a, x + w - 9, y++, page == SAVED ? "MEMORY" : "QUIETING", LS_ATTR_DIM);
    }
    list = tui_rect_make(x, y, w, a.y + a.h - y - 1);
    visible = list.h / 3;
    if (selected >= count) selected = 0;
    if (first > selected || first + visible <= selected) first = selected;
    fm_wfm_status_t st;
    fm_wfm_status(&st);
    for (int k = 0; k < visible && k + first < count; ++k) {
        int i = first + k;
        uint32_t hz = row_hz(i);
        const fm_memory_t *m = preset(hz);
        uint8_t bg = i == selected ? TUI_BLUE : TUI_BLACK;
        uint8_t text = TUI_ATTR(TUI_WHITE | TUI_BRIGHT, bg);
        tui_fill(sf, tui_rect_make(x, y, w, 3), ' ', text);
        snprintf(buf, sizeof(buf), "%c %3u.%03u MHz", hz == FM.freq_hz ? '>' : ' ',
                 (unsigned)(hz/1000000), (unsigned)(hz/1000%1000));
        tui_put_str(sf, a, x, y+1, buf, text);
        const char *name = m && m->name[0] ? m->name :
            st.running && st.hz == hz && st.rds.synced && st.rds.ps[0] ? st.rds.ps :
            m ? "SAVED" : "";
        if (w >= 38) tui_put_str(sf, a, x+15, y+1, name,
                          TUI_ATTR(TUI_YELLOW | TUI_BRIGHT, bg));
        if (page == FOUND && w >= 34) {
            int q = band.quality[rows[i]];
            snprintf(buf, sizeof(buf), "[%.8s] %3d", "========--------" + 8 - (q*8+50)/100, q);
            tui_put_str(sf, a, x+w-14, y+1, buf, TUI_ATTR(TUI_GREEN | TUI_BRIGHT, bg));
        } else if (page == SAVED) {
            snprintf(buf, sizeof(buf), "M%02d", rows[i]+1);
            tui_put_str(sf, a, x+w-4, y+1, buf, TUI_ATTR(TUI_CYAN | TUI_BRIGHT, bg));
        }
        y += 3;
    }
}

static void station_keys(tui_surface *sf, const ls_btn_t *b, int n, int lines, const uint8_t *hue)
{
#if LS_HAS_SLIDES
    if (ls_tui_is_square()) {
        ls_btn_bar_square(sf, keys, b, n, -1, LS_BTN_SLOT_WATERFALL);
        return;
    }
#endif
    ls_btn_bar_grid_slot(sf, keys, b, n, -1, LS_BTN_SLOT_WATERFALL, lines, hue);
}

bool fm_stations_draw(tui_surface *sf, tui_rect a)
{
    int lines = page == CARD || a.w >= 88 || ls_tui_is_square() || a.h < 14 ? 1 : 2;
    int height = lines * (ls_tui_compact() ? 3 : 4);
    if (a.w < 32 || a.h < height + 6) return false;
    a.h -= height;
    keys = tui_rect_make(a.x, a.y + a.h, a.w, height);
    if (page == CARD) {
        fm_rds_draw(sf, a);
        const ls_btn_t b[] = {
            {.label="STATIONS", .key='L'},
            {.label=notice ? "MEMORY FULL" : preset(FM.freq_hz) ? "SAVED" : "SAVE",
             .key='S', .on=preset(FM.freq_hz) != NULL, .dim=fm_band_busy()}
        };
        const uint8_t hue[] = {TUI_CYAN, TUI_GREEN};
        station_keys(sf, b, 2, lines, hue);
    } else {
        draw_list(sf, a);
        const ls_btn_t b[] = {
            {.label=band.running ? "STOP" : "SEARCH", .key='F', .on=band.running},
            {.label=page == SAVED ? "FOUND" : "SAVED", .key='V'},
            {.label=first + visible < count ? "MORE" : "FIRST", .key='J', .dim=count <= visible},
            {.label="STATION", .key='B'}
        };
        const uint8_t hue[] = {TUI_GREEN,TUI_YELLOW,TUI_CYAN,TUI_MAGENTA};
        station_keys(sf, b, 4, lines, hue);
    }
    return true;
}

bool fm_stations_input(bool touch, int x, int y)
{
    if (touch) {
        int i = ls_btn_hit_slot(x, y, LS_BTN_SLOT_WATERFALL);
        if (i >= 0 && ls_btn_in_bar(keys, LS_BTN_SLOT_WATERFALL, x, y)) { act(i); return true; }
        if (page && tui_rect_contains(list, x, y)) {
            int row = (y - list.y) / 3;
            if (row < visible) tune(first + row);
            return true;
        }
        return false;
    }
    if (x == LS_TK_CHAR && y) {
        const char *letters = page == CARD ? "ls" : "fvjb";
        const char *k = strchr(letters, y | 32);
        if (k) { act(k - letters); return true; }
    }
    if (!page) return false;
    if (x == LS_TK_ESC) act(3);
    else if (x == LS_TK_ENTER) tune(selected);
    else if (x == LS_TK_UP) { if (selected) --selected; }
    else if (x == LS_TK_DOWN) { if (selected + 1 < count) ++selected; }
    else return false;
    return true;
}
