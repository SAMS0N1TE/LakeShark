/* TOWERS: the LTE cells around the board, on API 2.16 (lap_cell_*).
 *
 * The board searches and keeps the list; this app asks for a search, copies
 * the list when its serial moves and draws it. The page of one tower asks for
 * its channel alone, so the level follows the antenna, and files each new
 * level in a bearing map (lap_bearing_*). Receive only. */
#include "lakeshark_app.h"
#include "lakeshark_ui.h"
#include "lap_cutout.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

#define A(fg) LAP_ATTR((fg), LAP_BLACK)
#define HI(c) A((c) | LAP_BRIGHT)
#define MAX_CELLS 64
#define MAX_BANDS 16
#define MAX_LEVELS 256
#define NONE INT16_MIN

static lap_cell_t cells[MAX_CELLS];
static lap_cell_band_t bands[MAX_BANDS];
static lap_cell_status_t st;
static lap_cell_level_t levels[MAX_LEVELS];
static float trace[MAX_LEVELS];
static int n, bands_n, levels_n, sel, band, map, error;
static uint32_t serial, shown, followed, looks, graphed;    /* shown: the id picked; followed: on its own page */
static int list_x, list_w, list_y, list_rows, list_top;

/* ---- the data ----------------------------------------------------------- */

static const char *who(const lap_cell_t *c)
{
    static char other[8];
    if (!(c->flags & LAP_CELL_NAMED) || !c->nets) return "";
    const char *o = lap_cell_operator(c->net[0].mcc, c->net[0].mnc, c->net[0].mnc_digits);
    if (o[0]) return o;
    snprintf(other, sizeof(other), "%03u-%0*u", c->net[0].mcc, c->net[0].mnc_digits, c->net[0].mnc);
    return other;
}
static uint8_t hue_of(const char *name)
{
    static const uint8_t HUES[] = { LAP_CYAN, LAP_YELLOW, LAP_MAGENTA, LAP_GREEN, LAP_BLUE, LAP_RED };
    if (!name[0]) return LAP_WHITE;
    if (!strcmp(name, "AT&T")) return LAP_CYAN | LAP_BRIGHT;
    if (!strcmp(name, "Verizon")) return LAP_RED | LAP_BRIGHT;
    if (!strcmp(name, "T-Mobile")) return LAP_MAGENTA | LAP_BRIGHT;
    unsigned h = 0;
    while (*name) h = h * 31 + (uint8_t)*name++;
    return HUES[h % sizeof(HUES)] | LAP_BRIGHT;
}
/* -115..-60 near dBm on the scale every bar here uses. */
static float frac(int16_t tenths)
{
    const float f = tenths == NONE ? 0 : (tenths / 10.0f + 115.0f) / 55.0f;
    return f < 0 ? 0 : f > 1 ? 1 : f;
}
static const lap_cell_t *cell_by(uint32_t id)
{
    for (int i = 0; i < n; i++) if (cells[i].id == id) return &cells[i];
    return NULL;
}
static void search(void)
{
    error = lap_cell_start(band, 0, LAP_CELL_KEEP_GOING);
}
/* The levels the graph draws: the followed tower's, or the picked one's. */
static void graph(void)
{
    graphed = followed ? followed : n ? cells[sel].id : 0;
    levels_n = graphed ? lap_cell_levels(graphed, levels, MAX_LEVELS) : 0;
    if (levels_n < 0) levels_n = 0;
}
static void refresh(void)
{
    const int rc = lap_cell_status(&st);
    if (rc < 0) { error = rc; return; }
    if (error == LAP_RX_ENODEV && st.receiver && !followed) search();   /* plugged in since */
    if (st.serial == serial) { if (n && !followed && graphed != cells[sel].id) graph(); return; }
    serial = st.serial;
    const int got = lap_cells(cells, MAX_CELLS, sizeof(cells[0]), LAP_CELLS_BY_LEVEL);
    n = got > 0 ? got : 0;
    if (sel >= n) sel = n ? n - 1 : 0;
    for (int i = 0; i < n; i++) if (cells[i].id == shown) sel = i;
    graph();
    const lap_cell_t *c = followed ? cell_by(followed) : NULL;
    if (!c) return;
    if (c->looks != looks && c->level_tenths != NONE) {     /* one more capture: a level for this heading */
        looks = c->looks;
        lap_bearing_add(map, c->level_tenths / 10.0f, -1.0f, LAP_BEARING_WEIGH);
    }
}
static void follow(int i)
{
    if (i < 0 || i >= n) return;
    followed = shown = cells[i].id; looks = cells[i].looks; levels_n = 0; serial = 0;
    lap_bearing_clear(map);
    error = lap_cell_start(0, cells[i].hz, 0);
}
static void back_to_list(void) { followed = 0; search(); }

static const char *problem(void)
{
    return error == LAP_RX_ENODEV ? "No RTL-SDR on the USB port" : error == LAP_RX_EBUSY ? "Another app is searching" :
           error == LAP_RX_EACCES ? "Radio permission is off" : error < 0 ? "The search did not start" : NULL;
}

/* ---- drawing ------------------------------------------------------------ */

/* Everything below draws from this column, so a page can sit beside another. */
static int ox;
static void pc(int x, int y, int16_t c, uint8_t a) { lap_put_cell(ox + x, y, c, a); }
static void ps(int x, int y, const char *s, uint8_t a) { lap_put_str(ox + x, y, s, a); }
static void hl(int x, int y, int w, int16_t c, uint8_t a) { lap_hline(ox + x, y, w, c, a); }
static void fill(int x, int y, int w, int h, int16_t c, uint8_t a) { lap_fill(ox + x, y, w, h, c, a); }
static void big(int x, int y, char c, uint8_t a) { lap_big_char(ox + x, y, c, a); }
static void meter(int x, int y, int w, float f, uint8_t hue) { lap_ui_meter(ox + x, y, w, f, hue); }
static void hist(int x, int y, int w, int h, const float *v, int k, float lo, float hi, uint8_t hue) { lap_ui_history(ox + x, y, w, h, v, k, lo, hi, hue); }


static void put(int x, int y, int w, uint8_t a, const char *s)
{
    char t[120];
    if (w <= 0) return;
    snprintf(t, sizeof(t), "%.*s", w < (int)sizeof(t) - 1 ? w : (int)sizeof(t) - 1, s);
    ps(x, y, t, a);
}
static void title(int x, int y, int w, const char *t, uint8_t hue)
{
    hl(x, y, w, '-', A(LAP_BLACK | LAP_BRIGHT));
    put(x + 1, y, w - 2, A(hue), t);
}
/* The mast. Its arcs are lit by what the receiver does now: green while it
   listens to a channel, yellow while it reads one, dark when it is idle. */
static void mast(int x, int y)
{
    static const char *const ART[7] = { "   (( o ))   ", "  (( /|\\ ))  ", "     /|\\     ", "    /_|_\\    ",
                                        "    /\\|/\\    ", "   /__|__\\   ", "  /___|___\\  " };
    const uint8_t arc = st.state == LAP_CELL_READING ? HI(LAP_YELLOW) : st.state == LAP_CELL_LISTENING ? HI(LAP_GREEN) :
                        st.state == LAP_CELL_POWER ? HI(LAP_CYAN) : A(LAP_BLACK | LAP_BRIGHT);
    for (int r = 0; r < 7; r++)
        for (int c = 0; ART[r][c]; c++) {
            const char ch = ART[r][c];
            if (ch == ' ') continue;
            pc(x + c, y + r, ch, ch == '(' || ch == ')' ? arc : ch == 'o' ? HI(LAP_RED) : ch == '_' ? A(LAP_YELLOW) : HI(LAP_WHITE));
        }
}
static void header(int w)
{
    char t[96];
    mast(1, 0);
    const int x = 17, room = w - x - 1;
    snprintf(t, sizeof(t), "%u", st.cells);
    int at = x;
    for (const char *p = t; *p; p++, at += 4) big(at, 0, *p, HI(LAP_GREEN));
    put(at, 1, w - at, HI(LAP_WHITE), st.cells == 1 ? "CELL" : "CELLS");
    snprintf(t, sizeof(t), "%u named", st.named);
    put(at, 2, w - at, HI(LAP_CYAN), t);
    if (st.check) { snprintf(t, sizeof(t), "%u to check", st.check); put(at + 11, 2, w - at - 11, HI(LAP_YELLOW), t); }
    const char *bad = problem();
    if (bad) put(x, 5, room, HI(LAP_RED), bad);
    else if (st.hz) {
        snprintf(t, sizeof(t), "%.1f MHz  %s", st.hz / 1e6, st.band >= 0 && st.band < bands_n ? bands[st.band].region : "");
        put(x, 5, room, HI(LAP_YELLOW), t);
    } else put(x, 5, room, A(LAP_WHITE), st.state == LAP_CELL_WAITING ? "Waiting for the receiver" : "Idle");
    /* The board's own line where it fits, else what it is doing in short. */
    const char *say = (int)strlen(st.text) <= room ? st.text : st.state == LAP_CELL_POWER ? "Measuring the band" :
                      st.state == LAP_CELL_LISTENING ? "Listening for cells" : st.state == LAP_CELL_READING ? "Reading the broadcast" : st.text;
    if (!bad) put(x, 6, room, st.receiver ? A(LAP_GREEN) : HI(LAP_RED), say);
    if (st.state >= LAP_CELL_POWER) meter(x, 7, room, st.percent / 100.0f, LAP_CYAN | LAP_BRIGHT);
}
/* Every cell as a mast at its frequency, as tall as it is strong. */
static void skyline(int y, int w, int h)
{
    char t[24];
    const float lo = 600, hi = 960;
    const int base = y + h - 2, top = y + 1, tall = base - top;
    title(0, y, w, "SKYLINE", LAP_CYAN | LAP_BRIGHT);
    for (int db = -110; db <= -60; db += 10) {
        const int r = base - (int)(frac((int16_t)(db * 10)) * tall + 0.5f);
        for (int c = 5; c < w; c += 4) pc(c, r, '.', A(LAP_BLACK | LAP_BRIGHT));
        snprintf(t, sizeof(t), "%4d", db);
        if (tall >= 12 || db % 20 == 0) ps(0, r, t, A(LAP_BLUE | LAP_BRIGHT));
    }
    hl(5, base + 1, w - 5, '=', A(LAP_GREEN));
    for (int mhz = 600; mhz <= 950; mhz += 50) {
        snprintf(t, sizeof(t), "%d", mhz);
        const int c = 5 + (int)((mhz - lo) / (hi - lo) * (w - 9));
        ps(c, base + 1, t, A(LAP_WHITE));
    }
    for (int i = n - 1; i >= 0; i--) {
        const lap_cell_t *c = &cells[i];
        const int x = 5 + (int)((c->hz / 1e6f - lo) / (hi - lo) * (w - 9)) + (int)(c->pci % 3);
        const uint8_t hue = hue_of(who(c)), a = c->age_s < 120 ? A(hue) : A(hue & 7);
        const int r = base - (int)(frac(c->level_tenths) * tall + 0.5f);
        for (int k = r + 1; k <= base; k++) pc(x, k, (k - r) & 1 ? 'X' : 'H', a);
        pc(x, r, c->check ? '!' : i == sel ? '@' : 'o', c->check ? HI(LAP_YELLOW) : i == sel ? HI(LAP_WHITE) : a);
        if (i == sel && r > top) { snprintf(t, sizeof(t), "%.8s", c->name); put(x + 1 + (int)strlen(t) < w ? x + 1 : w - (int)strlen(t), r - 1, 8, HI(LAP_WHITE), t); }
    }
}
/* A lane an operator: its strongest cell and how many it has here. */
static int operators(int y, int w, int max_rows)
{
    const char *seen[8];
    int k = 0;
    title(0, y++, w, "OPERATORS", LAP_MAGENTA | LAP_BRIGHT);
    for (int i = 0; i < n && k < 8 && k < max_rows; i++) {
        const char *o = who(&cells[i]);
        bool have = false;
        for (int j = 0; j < k; j++) have = have || !strcmp(seen[j], o);
        /* A code the board has no name for lives in a shared buffer: it is listed as a cell only. */
        if (have || !o[0] || (o[0] >= '0' && o[0] <= '9')) continue;
        seen[k++] = o;
        int count = 0;
        for (int j = i; j < n; j++) count += !strcmp(who(&cells[j]), o);
        char t[40];
        put(0, y, 12, A(hue_of(o)), o);
        snprintf(t, sizeof(t), "%2d", count);
        ps(13, y, t, HI(LAP_WHITE));
        meter(16, y, w - 16 - 8, frac(cells[i].best_tenths), hue_of(o));
        snprintf(t, sizeof(t), "%5.0f", cells[i].best_tenths / 10.0f);
        ps(w - 6, y++, t, HI(LAP_YELLOW));
    }
    return k ? k + 1 : 0;
}
static void rows(int y, int w, int h)
{
    char t[96];
    title(0, y++, w, "STRONGEST", LAP_GREEN | LAP_BRIGHT);
    list_x = ox; list_w = w; list_y = y; list_rows = h - 1;
    if (sel < list_top) list_top = sel;
    if (sel >= list_top + list_rows) list_top = sel - list_rows + 1;
    if (list_top > n - list_rows) list_top = n > list_rows ? n - list_rows : 0;
    for (int r = 0; r < list_rows && list_top + r < n; r++) {
        const lap_cell_t *c = &cells[list_top + r];
        const bool on = list_top + r == sel;
        const uint8_t bg = on ? LAP_BLUE : LAP_BLACK, hue = hue_of(who(c));
        if (on) fill(0, y + r, w, 1, ' ', LAP_ATTR(LAP_WHITE, bg));
        pc(0, y + r, c->check ? '!' : c->age_s < 60 ? '*' : '.', LAP_ATTR(c->check ? LAP_YELLOW | LAP_BRIGHT : hue, bg));
        snprintf(t, sizeof(t), "LTE band %u", c->band);
        put(2, y + r, 12, LAP_ATTR(hue, bg), c->flags & LAP_CELL_NAMED ? c->name : t);
        snprintf(t, sizeof(t), "%6.1f  PCI %-3u", lap_cell_mhz(c), c->pci);
        put(15, y + r, w - 15, LAP_ATTR(LAP_WHITE | (on ? LAP_BRIGHT : 0), bg), t);
        const int bx = 33, bw = w - bx - 7;
        for (int b = 0; b < bw; b++) {
            const bool lit = b < (int)(frac(c->level_tenths) * bw + 0.5f);
            pc(bx + b, y + r, lit ? '=' : '.', LAP_ATTR(lit ? b * 3 > bw * 2 ? LAP_YELLOW | LAP_BRIGHT : LAP_GREEN | LAP_BRIGHT : LAP_BLACK | LAP_BRIGHT, bg));
        }
        if (c->level_tenths != NONE) { snprintf(t, sizeof(t), "%6.1f", c->level_tenths / 10.0f); ps(w - 6, y + r, t, LAP_ATTR(LAP_YELLOW | LAP_BRIGHT, bg)); }
    }
}
/* The level over time, the whole box high, between the least and the most heard. */
static void level(int y, int w, int h, uint8_t hue, const char *name)
{
    char t[40];
    float lo = 0, hi = -200;
    int k = 0;
    for (int i = 0; i < levels_n; i++) {
        if (levels[i].level_tenths == NONE) continue;
        trace[k] = levels[i].level_tenths / 10.0f;
        if (trace[k] < lo) lo = trace[k];
        if (trace[k] > hi) hi = trace[k];
        k++;
    }
    snprintf(t, sizeof(t), "LEVEL%s%s", name[0] ? "  " : "", name);
    title(0, y, w, t, LAP_GREEN | LAP_BRIGHT);
    if (!k) return;
    if (hi - lo < 8) { const float mid = (hi + lo) / 2; lo = mid - 4; hi = mid + 4; }
    snprintf(t, sizeof(t), "%4.0f", hi); ps(0, y + 1, t, HI(LAP_YELLOW));
    snprintf(t, sizeof(t), "%4.0f", lo); ps(0, y + h - 1, t, HI(LAP_BLUE));
    hist(5, y + 1, w - 5, h - 1, trace, k, lo, hi, hue);
}

/* Every direction's level round the compass, from the bearing map. */
static void directions(int y, int w, int h, const lap_bearing_fix_t *f)
{
    static float bins[72];
    static const char *const NAMES[4] = { "N", "E", "S", "W" };
    char t[64];
    title(0, y, w, "DIRECTION", LAP_YELLOW | LAP_BRIGHT);
    const int have = lap_bearing_bins(map, bins, 72);
    float lo = f->floor, hi = f->top;
    if (!isfinite(lo) || !isfinite(hi) || hi - lo < 6) { hi = isfinite(hi) ? hi : -80; lo = hi - 6; }
    const int base = y + h - 2, tall = h - 3;
    for (int c = 0; c < w; c++) {
        const int b = c * 72 / w;
        pc(c, base, '_', A(LAP_BLACK | LAP_BRIGHT));
        if (b >= have || !isfinite(bins[b])) continue;
        const int up = (int)((bins[b] - lo) / (hi - lo) * tall + 0.5f);
        for (int k = 0; k <= up && k <= tall; k++)
            pc(c, base - k, k == up ? '^' : ':', k * 3 > tall * 2 ? HI(LAP_YELLOW) : k * 3 > tall ? HI(LAP_GREEN) : A(LAP_CYAN));
    }
    for (int i = 0; i < 4; i++) ps(i * w / 4, base + 1, NAMES[i], HI(i ? LAP_WHITE : LAP_RED));
    static lap_motion_state_t m;
    if (lap_motion_state(&m) == 0 && m.heading >= 0) pc((int)(m.heading / 360.0f * w) % w, base + 1, 'A', HI(LAP_GREEN));
    if (f->valid) {
        const int c = (int)(f->bearing / 360.0f * w) % w;
        for (int k = y + 1; k < base; k++) if (k & 1) pc(c, k, '|', HI(LAP_WHITE));
        snprintf(t, sizeof(t), " %03.0f deg, %d%% sure ", f->bearing, f->confidence);
        put(w - (int)strlen(t) - 1, y, 24, HI(LAP_WHITE), t);
    } else put(w - 20, y, 19, A(LAP_WHITE), m.why[0] ? m.why : " turn on the spot ");
}
static void tower(int w, int h)
{
    const lap_cell_t *c = cell_by(followed);
    char t[96];
    if (!c) { back_to_list(); return; }
    const uint8_t hue = hue_of(who(c));
    mast(1, 0);
    const int x = 17;
    if (c->level_tenths != NONE) {
        snprintf(t, sizeof(t), "%d", (5 - c->level_tenths) / 10);
        ps(x, 1, "--", HI(LAP_YELLOW));
        int at = x + 3;
        for (const char *p = t; *p; p++, at += 4) big(at, 0, *p, HI(LAP_YELLOW));
        snprintf(t, sizeof(t), "best %.1f", c->best_tenths / 10.0f);
        put(at + 1, 0, w - at - 1, HI(LAP_GREEN), t);
        snprintf(t, sizeof(t), "%lu captures", (unsigned long)c->looks);
        put(at + 1, 1, w - at - 1, A(LAP_WHITE), t);
        if (c->age_s < 3600) { snprintf(t, sizeof(t), "%lu s ago", (unsigned long)c->age_s); put(at + 1, 2, w - at - 1, c->age_s < 4 ? HI(LAP_GREEN) : A(LAP_WHITE), t); }
    }
    snprintf(t, sizeof(t), "%s  %.1f MHz  band %u", c->name, lap_cell_mhz(c), c->band);
    put(x, 5, w - x, A(hue), t);
    snprintf(t, sizeof(t), "PCI %u  %s%.3g MHz wide  %u ports", c->pci, c->rb ? "" : "~", c->rb == 6 ? 1.4 : c->rb / 5.0, c->ports);
    put(x, 6, w - x, HI(LAP_CYAN), c->rb ? t : "Width not read yet");
    if (c->flags & LAP_CELL_NAMED) snprintf(t, sizeof(t), "Area %u  mast %lu  sector %lu", c->area, (unsigned long)(c->cell_id >> 8), (unsigned long)(c->cell_id & 255));
    else snprintf(t, sizeof(t), "Operator: HIGH RATE in CELL WATCH reads it");
    put(x, 7, w - x, HI(LAP_MAGENTA), t);
    int y = 8;
    for (uint32_t b = 1; b <= LAP_CELL_CHECK_NEIGHBOURS && y < h - 12; b <<= 1)
        if ((c->check & b) && lap_cell_check_text(c->id, b, t, sizeof(t)) == 1) put(1, y++, w - 1, HI(LAP_YELLOW), t);
    lap_bearing_fix_t f;
    lap_motion_state_t m;
    if (lap_bearing_fix(map, LAP_BEARING_PEAK, &f) != 0) f.samples = 0;
    /* Without a compass the level has the page to itself. */
    const bool wide = w > 90, turn = f.samples || (lap_motion_state(&m) == 0 && m.heading >= 0);
    const int room = h - y, dir = !turn ? 0 : wide ? room : room / 2, lw = wide && turn ? w / 2 - 1 : w;
    level(y, lw, wide ? room : room - dir, hue, "");
    if (turn) {
        if (wide) ox = lw + 2;
        directions(y + room - dir, w - ox, dir, &f);
        ox = 0;
    }
}

/* ---- the app ------------------------------------------------------------ */

static lap_btn_t keys[4];
static int key_rows;
static const char *band_name(void)
{
    static char t[12];
    if (band < 0) return "ALL";
    snprintf(t, sizeof(t), "B%u %u", bands[band].band, (unsigned)(bands[band].low_hz / 1000000));
    return t;
}
static void draw(void)
{
    const int w = lap_cols(), full = lap_rows();
    refresh();
    lap_clear(A(LAP_WHITE));
    int k = 0;
    memset(keys, 0, sizeof(keys));
    if (followed) keys[k++] = (lap_btn_t){ .label = "BACK", .key = 'b' };
    keys[k++] = (lap_btn_t){ .label = st.mine ? "STOP" : followed ? "FOLLOW" : "SEARCH", .key = 's', .on = st.mine, .dim = !st.receiver };
    if (followed) keys[k++] = (lap_btn_t){ .label = "NEW TURN", .key = 'n' };
    else {
        keys[k++] = (lap_btn_t){ .label = "BAND", .value = band_name(), .key = 'a' };
        keys[k++] = (lap_btn_t){ .label = "FOLLOW", .value = n ? cells[sel].name : NULL, .key = 'f', .dim = !n || !st.receiver };
    }
    key_rows = lap_ui_keys_rows(k);
    const int h = full - key_rows;
    if (followed) {
        tower(w, h);
        if (st.state == LAP_CELL_WAITING && !strcmp(st.text,"Receiver closing"))
            put(1,6,w-2,HI(LAP_YELLOW),st.text);
    }
    else if (w > 90) {                      /* landscape: the skyline beside the list */
        const int half = w / 2 - 1;
        header(half);
        const int ops = operators(8, half, 4);
        /* What a short list leaves shows the picked tower's level. */
        const int room = h - 8 - ops, over = n && room - n - 1 >= 6 ? room - n - 1 : 0;
        rows(8 + ops, half, room - over);
        if (over) level(h - over, half, over, hue_of(who(&cells[sel])), cells[sel].name);
        ox = half + 2;
        skyline(0, lap_text_right(w, 0, h) - ox, h);
        ox = 0;
    } else {
        header(w);
        const int ops = operators(8, w, 5), y = 8 + ops, room = h - y;
        int list = n + 1;
        if (list > room / 2) list = room / 2;
        skyline(y, w, room - list);
        rows(y + room - list, w, list);
    }
    lap_ui_keys(0, h, w, key_rows, keys, k, LAP_KEYS_FILL);
}
static void picked(int i) { band = i - 1; if (st.mine) search(); }
static bool press(char ch)
{
    if (ch == 's') { if (st.mine) lap_cell_stop(); else if (followed) error = lap_cell_start(0, cell_by(followed) ? cell_by(followed)->hz : 0, 0); else search(); return true; }
    if (ch == 'b' && followed) { back_to_list(); return true; }
    if (ch == 'n' && followed) { lap_bearing_clear(map); return true; }
    if (ch == 'f' && !followed) { follow(sel); return true; }
    if (ch == 'a' && !followed && lap_picker_open("BAND", picked)) {
        char d[40];
        lap_picker_add("ALL BANDS", "600 to 960 MHz");
        for (int i = 0; i < bands_n; i++) {
            char l[16];
            snprintf(l, sizeof(l), "BAND %u", bands[i].band);
            snprintf(d, sizeof(d), "%u-%u MHz  %s", (unsigned)(bands[i].low_hz / 1000000), (unsigned)(bands[i].high_hz / 1000000), bands[i].region);
            lap_picker_add(l, d);
        }
        lap_picker_select(band + 1);
        return true;
    }
    return false;
}
static bool key(lap_key_t k, char ch)
{
    if (k == LAP_KEY_CHAR) return press(ch);
    if (followed || !n) return false;
    if (k == LAP_KEY_UP && sel > 0) sel--;
    else if (k == LAP_KEY_DOWN && sel < n - 1) sel++;
    else if (k == LAP_KEY_ENTER) { follow(sel); return true; }
    else return false;
    shown = cells[sel].id;
    return true;
}
static bool touch(int col, int row)
{
    const int k = lap_ui_key_hit(col, row);
    if (k >= 0) return press(keys[k].key);
    if (!followed && col >= list_x && col < list_x + list_w && row >= list_y && row < list_y + list_rows && list_top + row - list_y < n) {
        const int i = list_top + row - list_y;
        if (i == sel) follow(i);
        else { sel = i; shown = cells[i].id; }
        return true;
    }
    return false;
}
static void enter(void)
{
    n = sel = levels_n = list_top = 0; serial = shown = followed = graphed = 0; band = LAP_CELL_ALL_BANDS;
    bands_n = lap_cell_bands(bands, MAX_BANDS);
    map = lap_bearing_open();
    lap_keep_awake(true);
    search();
}

LAP_APP(.id = "towers", .name = "TOWERS", .sub = "LTE towers around you", .version = "1.0.0", .author = "LakeShark",
        .icon = LAP_ICON_TOWER, .color = LAP_YELLOW, .flags = LAP_CAP_RADIO_RX,
        .enter = enter, .draw = draw, .key = key, .touch = touch);
