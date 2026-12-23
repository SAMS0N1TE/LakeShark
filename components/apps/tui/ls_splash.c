/* The boot splash: a turning globe in dots, coloured by continent as MAP's
   chooser has it, over TERMINAL BAY in the site's own white lettering. Three
   stripes run into BAY and are the progress: they reach it when boot is done. */
#include "ls_splash.h"
#include "ls_map_ink.h"
#include "ls_splash_mark.h"
#include "ls_splash_world.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

/* The view settles over North America: the boards are mostly there. */
#define HOME_LAT   22.0f
#define HOME_LON  -96.0f
#define SPIN_DEG  150.0f
/* Degrees a second the globe turns: by the clock, not by boot's progress,
   so it never stops on a stage and never jumps when one finishes. */
#define SPIN_RATE  24.0f

static const char *s_caption;
void ls_splash_set_caption(const char *text) { s_caption = text; }
static const char *s_status;
void ls_splash_set_status(const char *text) { s_status = text; }

/* What a splash keeps between frames, all of it freed by ls_splash_end. */
typedef struct { uint16_t lon; uint8_t lat, on; } spot_t;   /* lon in 1/65536 turns */
static struct {
    uint8_t *world;             /* LS_SPLASH_WORLD_W x _H_, a continent a byte */
    spot_t *spot;               /* where each dot of the globe looks, lon from its middle */
    uint8_t *land;              /* the same dots, this frame */
    int gw, gh;                 /* dots */
    uint16_t *pic;              /* the lettering and stripes, screen colours */
    uint8_t *ink, *glow;        /* its white letters and their light, 0..255 */
    int pw, ph, filled;
    uint32_t serial;
    uint16_t ground;
} s;

static void *ps(size_t n) { return heap_caps_calloc(1, n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT); }

static void globe_free(void)
{
    heap_caps_free(s.spot); heap_caps_free(s.land);
    s.spot = NULL; s.land = NULL; s.gw = s.gh = 0;
}

static void mark_free(void)
{
    if (s.pic) ls_tui_image(tui_rect_make(0, 0, 0, 0), NULL, 0, 0, 0);
    heap_caps_free(s.pic); heap_caps_free(s.ink); heap_caps_free(s.glow);
    s.pic = NULL; s.ink = s.glow = NULL; s.pw = s.ph = 0;
}

void ls_splash_end(void)
{
    globe_free();
    mark_free();
    heap_caps_free(s.world);
    s.world = NULL;
}

/* ---- the globe ---- */

static bool world_ready(void)
{
    if (s.world) return true;
    const int all = LS_SPLASH_WORLD_W * LS_SPLASH_WORLD_H_;
    s.world = ps(all);
    if (!s.world) return false;
    ls_splash_world_unpack(s.world);
    return true;
}

/* The tilt never changes, so a dot always looks at the same latitude and the
   same way round from the middle: the turning is one addition a dot. */
static bool globe_ready(int w, int h, float rx, float ry)
{
    if (!world_ready()) return false;
    if (s.spot && s.gw == w && s.gh == h) return true;
    globe_free();
    s.spot = ps((size_t)w * h * sizeof(*s.spot));
    s.land = ps((size_t)w * h);
    if (!s.spot || !s.land) { globe_free(); return false; }
    s.gw = w; s.gh = h;
    const float sl = sinf(HOME_LAT * (float)M_PI / 180), cl = cosf(HOME_LAT * (float)M_PI / 180);
    for (int j = 0; j < h; j++)
        for (int i = 0; i < w; i++) {
            const float x = (i + 0.5f - w * 0.5f) / rx, y = (h * 0.5f - j - 0.5f) / ry;
            const float z2 = 1 - x * x - y * y;
            if (z2 < 0) continue;
            const float z = sqrtf(z2), up = y * cl + z * sl;
            const float lat = asinf(up > 1 ? 1 : up < -1 ? -1 : up) * (180 / (float)M_PI);
            int row = (int)(90 - lat);
            if (row < 0) row = 0;
            if (row >= LS_SPLASH_WORLD_H_) row = LS_SPLASH_WORLD_H_ - 1;
            s.spot[j * w + i] = (spot_t){
                (uint16_t)(int)lrintf(atan2f(x, z * cl - y * sl) * (32768 / (float)M_PI)), (uint8_t)row, 1 };
        }
    return true;
}

/* `at` in cells; the radius in screen pixels. */
static void globe(tui_surface *sf, tui_rect at, float r, int cw, int ch)
{
    static const uint8_t HUE[7] = { 0, TUI_GREEN, TUI_RED, TUI_MAGENTA, TUI_BLUE, TUI_YELLOW, TUI_CYAN };
    static const uint8_t BIT[4][2] = { { 1, 8 }, { 2, 16 }, { 4, 32 }, { 64, 128 } };
    const int w = at.w * 2, h = at.h * 4;
    const float rx = r * 2 / cw, ry = r * 4 / ch;
    if (ls_ink_begin_braille(at)) {
        ls_ink_ellipse(w / 2, h / 2, (int)lrintf(rx), (int)lrintf(ry), TUI_ATTR(TUI_BLUE, TUI_BLACK), 1, 0);
        ls_ink_flush(sf, tui_rect_make(0, -1, 0, 0));
    }
    if (!globe_ready(w, h, rx, ry)) return;
    const double lon = HOME_LON - SPIN_DEG + esp_timer_get_time() / 1e6 * SPIN_RATE + 180;
    const uint16_t turn = (uint16_t)(int64_t)(lon * (65536 / 360.0));
    for (int i = 0; i < w * h; i++) {
        const spot_t p = s.spot[i];
        s.land[i] = !p.on ? 0 :
            s.world[p.lat * LS_SPLASH_WORLD_W + (((uint32_t)(uint16_t)(p.lon + turn) * LS_SPLASH_WORLD_W) >> 16)];
    }
    for (int row = 0; row < at.h; row++)
        for (int col = 0; col < at.w; col++) {
            uint8_t mask = 0, votes[8] = { 0 }, best = 0;
            bool coast = false;
            for (int dy = 0; dy < 4; dy++)
                for (int dx = 0; dx < 2; dx++) {
                    const int x = col * 2 + dx, y = row * 4 + dy;
                    const uint8_t *p = s.land + y * w + x, c = *p;
                    if (!c) continue;
                    const uint8_t right = x + 1 < w ? p[1] : 0, below = y + 1 < h ? p[w] : 0;
                    /* A dark hair between two continents that touch. */
                    if ((right && right != c) || (below && below != c)) continue;
                    mask |= BIT[dy][dx];
                    if (++votes[c] > votes[best]) best = c;
                    coast |= !right || !below || !x || !p[-1] || !y || !p[-w];
                }
            if (mask)
                ls_tui_put_glass(sf, at, at.x + col, at.y + row, (uint16_t)(0x2800 | mask),
                                 TUI_ATTR(HUE[best] | (coast ? TUI_BRIGHT : 0), TUI_BLACK));
        }
}

/* ---- the lettering ---- */

/* How much of each pixel a word covers, added into `out`, its top left at
   x0,y0 and `sx`,`sy` pixels a unit. */
static void word(uint8_t *out, int w, int h, const int16_t *path, float x0, float y0, float sx, float sy)
{
    enum { SUB = 4, MOST = 48 };
    const int top = y0 < 0 ? 0 : (int)y0, end = (int)(y0 + LS_MARK_TALL * sy) + 1;
    for (int y = top; y < end && y < h; y++)
        for (int k = 0; k < SUB; k++) {
            const float at = (y + (k + 0.5f) / SUB - y0) / sy;
            float cut[MOST];
            int n = 0;
            for (const int16_t *p = path; *p; p += 1 + 2 * *p)
                for (int i = 0, m = *p; i < m; i++) {
                    const int16_t *a = p + 1 + 2 * i, *b = p + 1 + 2 * ((i + 1) % m);
                    if ((a[1] > at) == (b[1] > at) || n == MOST) continue;
                    const float x = x0 + sx * (a[0] + (at - a[1]) * (b[0] - a[0]) / (b[1] - a[1]));
                    int j = n++;
                    for (; j && cut[j - 1] > x; j--) cut[j] = cut[j - 1];
                    cut[j] = x;
                }
            for (int i = 0; i + 1 < n; i += 2) {
                const float l = cut[i] < 0 ? 0 : cut[i], r = cut[i + 1] > w ? w : cut[i + 1];
                for (int x = (int)l; x < r; x++) {
                    const float part = (r < x + 1 ? r : x + 1) - (l > x ? l : x);
                    const int v = out[y * w + x] + (int)(part * (255.0f / SUB) + 0.5f);
                    out[y * w + x] = v > 255 ? 255 : v;
                }
            }
        }
}

/* A running mean along one axis; twice each way is the light round a tube. */
static void soften(uint8_t *p, int n, int step, int r, uint8_t *line)
{
    int sum = 0;
    for (int i = 0; i < n; i++) line[i] = p[i * step];
    for (int i = -r; i < n; i++) {
        if (i + r < n) sum += line[i + r];
        if (i - r - 1 >= 0) sum -= line[i - r - 1];
        if (i >= 0) p[i * step] = (uint8_t)(sum / (2 * r + 1));
    }
}

static uint16_t mix(uint16_t a, uint16_t b, int t)     /* 0 a .. 255 b */
{
    const int r = (a >> 11) + (((b >> 11) - (a >> 11)) * t + 127) / 255;
    const int g = (a >> 5 & 63) + (((b >> 5 & 63) - (a >> 5 & 63)) * t + 127) / 255;
    const int l = (a & 31) + (((b & 31) - (a & 31)) * t + 127) / 255;
    return (uint16_t)(r << 11 | g << 5 | l);
}

/* The lockup: TERMINAL over BAY, BAY hung from the right edge, the stripes
   filling the row to its left. In pixels, or in dots without a panel. */
typedef struct { float sx, sy, x, y, row, bay, end, bar, step; } lock_t;

#define ROW_UNITS  940          /* from one line's top to the next */
#define LOCK_UNITS (ROW_UNITS + LS_MARK_TALL)

static lock_t lockup(float x, float y, float wide, float shape)
{
    lock_t k = { .sx = wide / LS_MARK_TOP_WIDE, .x = x, .y = y };
    k.sy = k.sx * shape;
    k.row = y + ROW_UNITS * k.sy;
    k.bay = x + (LS_MARK_TOP_WIDE - LS_MARK_BAY_WIDE) * k.sx;
    k.end = k.bay - 130 * k.sx;
    k.bar = 170 * k.sy;
    k.step = (LS_MARK_TALL * k.sy - k.bar) / 2;
    return k;
}

static const uint8_t STRIPE[3] = { TUI_RED | TUI_BRIGHT, TUI_YELLOW | TUI_BRIGHT, TUI_BLUE | TUI_BRIGHT };

static bool mark_ready(int w, int h, const lock_t *k)
{
    if (s.pic && s.pw == w && s.ph == h && s.ground == ls_tui_ink565(TUI_BLACK)) return true;
    mark_free();
    s.pic = ps((size_t)w * h * 2);
    s.ink = ps((size_t)w * h);
    s.glow = ps((size_t)w * h);
    uint8_t *line = ps(w > h ? w : h);
    if (!s.pic || !s.ink || !s.glow || !line) { heap_caps_free(line); mark_free(); return false; }
    s.pw = w; s.ph = h; s.filled = -1;
    s.ground = ls_tui_ink565(TUI_BLACK);
    word(s.ink, w, h, ls_mark_top, k->x, k->y, k->sx, k->sy);
    word(s.ink, w, h, ls_mark_bay, k->bay, k->row, k->sx, k->sy);
    /* Light spills only on a dark ground: on paper it would be a smudge. */
    if ((s.ground >> 5 & 63) < 24) {
        memcpy(s.glow, s.ink, (size_t)w * h);
        const int r = (int)(LS_MARK_TALL * k->sy / 11) + 1;
        for (int pass = 0; pass < 2; pass++) {
            for (int y = 0; y < h; y++) soften(s.glow + y * w, w, 1, r, line);
            for (int x = 0; x < w; x++) soften(s.glow + x, h, w, r, line);
        }
    }
    heap_caps_free(line);
    return true;
}

/* Colours columns x0..x1: the letters over their light, and the stripes, lit
   as far as `lit` and a trace of themselves beyond it. */
static void mark_paint(const lock_t *k, int x0, int x1, float lit)
{
    const uint16_t white = ls_tui_ink565(TUI_WHITE | TUI_BRIGHT), halo = ls_tui_ink565(TUI_BLUE | TUI_BRIGHT);
    uint16_t hue[3];
    for (int i = 0; i < 3; i++) hue[i] = ls_tui_ink565(STRIPE[i]);
    if (x0 < 0) x0 = 0;
    if (x1 > s.pw) x1 = s.pw;
    for (int y = 0; y < s.ph; y++) {
        int stripe = -1, solid = 0;
        for (int i = 0; i < 3; i++) {
            const float t = k->row + i * k->step, b = t + k->bar;
            const float part = (b < y + 1 ? b : y + 1) - (t > y ? t : y);
            if (part > 0) { stripe = i; solid = (int)(part * 255); }
        }
        for (int x = x0; x < x1; x++) {
            const size_t at = (size_t)y * s.pw + x;
            uint16_t c = s.glow[at] ? mix(s.ground, halo, s.glow[at] * 80 / 255) : s.ground;
            if (stripe >= 0 && x + 1 > k->x && x < k->end) {
                float in = (k->end < x + 1 ? k->end : x + 1) - (k->x > x ? k->x : x);
                float on = lit - x;
                on = on < 0 ? 0 : on > 1 ? 1 : on;
                const int a = (int)(solid * in * (0.17f + 0.83f * on));
                c = mix(c, hue[stripe], a);
            }
            s.pic[at] = s.ink[at] ? mix(c, white, s.ink[at]) : c;
        }
    }
}

/* Without a panel's pixels (a terminal, a browser of cells): the same shapes
   in dots, two across and three down a cell. */
static void mark_dots(tui_surface *sf, tui_rect at, float shape, float t)
{
    const int w = at.w * 2, h = at.h * 3;
    uint8_t *ink = ps((size_t)w * h);
    if (!ink) return;
    const lock_t k = lockup(0, 0, w, shape);
    word(ink, w, h, ls_mark_top, k.x, k.y, k.sx, k.sy);
    word(ink, w, h, ls_mark_bay, k.bay, k.row, k.sx, k.sy);
    if (ls_ink_begin(at)) {
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++)
                if (ink[y * w + x] >= 110) ls_ink_dot(x, y, TUI_ATTR(TUI_WHITE | TUI_BRIGHT, TUI_BLACK), 5);
        for (int i = 0; i < 3; i++)
            for (int x = 0; x < (int)k.end; x++) {
                const bool on = x < k.end * t;
                if (!on && x % 3) continue;
                for (int y = (int)(k.row + i * k.step + 0.5f), n = k.bar < 1 ? 1 : (int)k.bar; n; n--, y++)
                    ls_ink_dot(x, y, TUI_ATTR(on ? STRIPE[i] : STRIPE[i] & 7, TUI_BLACK), 4);
            }
        ls_ink_flush(sf, tui_rect_make(0, -1, 0, 0));
    }
    heap_caps_free(ink);
}

void ls_splash_draw(tui_surface *sf, int cols, int rows, int frame, int frames)
{
    const tui_rect all = tui_surface_rect(sf);
    tui_frame_begin(sf);
    if (frames < 1) frames = 1;
    float t = (float)frame / frames;
    t = t < 0 ? 0 : t > 1 ? 1 : t;
    int cw = 0, ch = 0;
    ls_tui_geometry(NULL, NULL, &cw, &ch);
    if (cw < 1 || ch < 1) { cw = 10; ch = 17; }

    /* All of it in pixels first. Side by side when the glass is wide, else the
       globe over the name, both the same width and one group in the middle. */
    const float W = cols * cw, H = rows * ch, tall = (float)LOCK_UNITS / LS_MARK_TOP_WIDE;
    const bool wide = W > H * 1.35f;
    float mw = wide ? W * 0.43f : W * 0.80f;
    if (wide && mw * tall > H * 0.55f) mw = H * 0.55f / tall;
    float d = wide ? (H * 0.86f < W * 0.40f ? H * 0.86f : W * 0.40f) : mw;
    const float words = 3.0f * ch;
    if (!wide && d > H * 0.94f - mw * tall - words - 2 * ch) d = H * 0.94f - mw * tall - words - 2 * ch;
    const bool round = d >= 6 * ch;
    if (!round) d = 0;

    const int mc = (int)(mw / cw), mrow = (int)(mc * cw * tall / ch) + 1;
    const int gc = ((int)(d / cw) + 3) & ~1, gr = ((int)(d / ch) + 3) & ~1;
    tui_rect g = { 0 };
    int mx, my;
    if (wide) {
        const int gap = round ? cols / 16 : 0, left = (cols - mc - gap - (round ? gc : 0)) / 2;
        mx = left;
        my = (rows - mrow - 3) / 2 + 1;
        g = tui_rect_make(left + mc + gap, (rows - gr) / 2, gc, gr);
    } else {
        const int gap = round ? (rows > 60 ? 4 : 1) : 0;
        const int all_rows = (round ? gr + gap : 0) + mrow + 3;
        const int top = (rows - all_rows) / 2 > 0 ? (rows - all_rows) / 2 : 0;
        mx = (cols - mc) / 2;
        my = top + (round ? gr + gap : 0);
        g = tui_rect_make((cols - gc) / 2, top, gc, gr);
    }

    if (ls_tui_has_images() && !ls_tui_pixels_off()) {
        /* A cell of margin all round for the light, where there is one. */
        const tui_rect at = tui_rect_make(mx > 0 ? mx - 1 : 0, my > 0 ? my - 1 : 0, mc + 2, mrow + 2);
        const lock_t k = lockup((mx - at.x) * cw, (my - at.y) * ch, mc * cw, 1);
        if (at.x + at.w <= cols && at.y + at.h <= rows && mark_ready(at.w * cw, at.h * ch, &k)) {
            const float lit = k.x + (k.end - k.x) * t;
            const int now = (int)lit;
            if (s.filled < 0) mark_paint(&k, 0, s.pw, lit);
            else if (now != s.filled) mark_paint(&k, (now < s.filled ? now : s.filled) - 1, (now > s.filled ? now : s.filled) + 2, lit);
            if (now != s.filled) s.serial++;
            s.filled = now;
            ls_tui_image(at, s.pic, s.pw, s.ph, s.serial);
            for (int y = 0; y < at.h; y++)
                for (int x = 0; x < at.w; x++)
                    tui_put_char(sf, all, at.x + x, at.y + y, LS_TUI_IMAGE_CELL, TUI_ATTR(TUI_WHITE, TUI_BLACK));
        }
    } else {
        mark_dots(sf, tui_rect_make(mx, my, mc, mrow), 1.5f * cw / ch, t);
    }
    if (round) globe(sf, g, d / 2, cw, ch);

    /* One quiet line under the name: what this is, and what boot is doing. */
    static const char *const STAGE[] = { "PANEL", "RADIO", "USB HOST", "KEYBOARD", "READY" };
    const bool told = s_status && *s_status;
    const char *label = told ? s_status : STAGE[frame >= frames ? 4 : frame * 4 / frames];
    const int y = my + mrow + 1, room = mc - (int)strlen(label) - 2;
    char is[48];
    snprintf(is, sizeof(is), "LAKESHARK %s", s_caption ? s_caption : "");
    if ((int)strlen(is) > room) is[room < 9 ? 0 : 9] = 0;
    if (y < rows) {
        tui_put_str(sf, all, mx, y, is, TUI_ATTR(TUI_WHITE, TUI_BLACK));
        tui_put_str(sf, all, mx + mc - (int)strlen(label), y, label,
                    TUI_ATTR(t >= 1 ? TUI_GREEN | TUI_BRIGHT : TUI_CYAN, TUI_BLACK));
    }
}
