#include "node_ui_int.h"
#include "font5x7.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

uint8_t ui_fb[W * H / 8];
uint8_t *fb = ui_fb;
static uint8_t *msk;
bool ui_hold_now;

void px(int x, int y, bool on)
{
    if((unsigned)x >= W || (unsigned)y >= H) return;
    const int i = (y >> 3) * W + x;
    const uint8_t b = (uint8_t)(1u << (y & 7));
    if(on) fb[i] |= b;
    else fb[i] &= (uint8_t)~b;
    if(msk) msk[i] |= b;
}
void flip(int x, int y)
{
    if((unsigned)x >= W || (unsigned)y >= H) return;
    fb[(y >> 3) * W + x] ^= (uint8_t)(1u << (y & 7));
}

static uint8_t lay_ink[W * H / 8], lay_msk[W * H / 8];
static void layer_begin(void)
{
    memset(lay_ink, 0, sizeof(lay_ink));
    memset(lay_msk, 0, sizeof(lay_msk));
    fb = lay_ink;
    msk = lay_msk;
}
static inline bool mbit(const uint8_t *m, int x, int y) { return (unsigned)x < W && (unsigned)y < H && ((m[(y >> 3) * W + x] >> (y & 7)) & 1); }
static void layer_end(int x0, int y0, int x1, int y1)
{
    fb = ui_fb;
    msk = NULL;
    x0 = x0 < 0 ? 0 : x0; y0 = y0 < 0 ? 0 : y0;
    x1 = x1 >= W ? W - 1 : x1; y1 = y1 >= H ? H - 1 : y1;
    for(int y = y0; y <= y1; y++)
        for(int x = x0; x <= x1; x++) {
            const bool m = mbit(lay_msk, x, y);
            const bool near = m || mbit(lay_msk, x - 1, y) || mbit(lay_msk, x + 1, y) || mbit(lay_msk, x, y - 1) || mbit(lay_msk, x, y + 1);
            if(near) px(x, y, m && mbit(lay_ink, x, y));
        }
}

void clear(void) { memset(fb, 0, sizeof(ui_fb)); }
void hline(int x0, int x1, int y, bool on) { for(int x = x0; x <= x1; x++) px(x, y, on); }
void vline(int x, int y0, int y1, bool on) { if(y0 > y1) { int t = y0; y0 = y1; y1 = t; } for(int y = y0; y <= y1; y++) px(x, y, on); }
void fill(int x0, int y0, int x1, int y1, bool on) { for(int y = y0; y <= y1; y++) hline(x0, x1, y, on); }
void line(int x0, int y0, int x1, int y1, bool on)
{
    int dx = abs(x1 - x0), sx = x0 < x1 ? 1 : -1, dy = -abs(y1 - y0), sy = y0 < y1 ? 1 : -1, err = dx + dy;
    for(;;) {
        px(x0, y0, on);
        if(x0 == x1 && y0 == y1) break;
        const int e2 = 2 * err;
        if(e2 >= dy) { err += dy; x0 += sx; }
        if(e2 <= dx) { err += dx; y0 += sy; }
    }
}
void rframe(int x0, int y0, int x1, int y1, bool on)
{
    hline(x0 + 1, x1 - 1, y0, on); hline(x0 + 1, x1 - 1, y1, on);
    vline(x0, y0 + 1, y1 - 1, on); vline(x1, y0 + 1, y1 - 1, on);
}
void card(int x0, int y0, int x1, int y1)
{
    fill(x0, y0, x1, y1, false);
    rframe(x0, y0, x1, y1, true);
}
void circle(int cx, int cy, int r, bool on)
{
    int x = r, y = 0, e = 1 - r;
    while(x >= y) {
        px(cx + x, cy + y, on); px(cx + y, cy + x, on); px(cx - y, cy + x, on); px(cx - x, cy + y, on);
        px(cx - x, cy - y, on); px(cx - y, cy - x, on); px(cx + y, cy - x, on); px(cx + x, cy - y, on);
        y++;
        if(e < 0) e += 2 * y + 1; else { x--; e += 2 * (y - x) + 1; }
    }
}
void ripple(int cx, int cy, int r, bool dotted)
{
    for(int a = 0; a <= 32; a++) {
        const float t = 3.14159f * (float)a / 32.0f;
        const int x = cx + (int)lroundf(cosf(t) * (float)r * 2.0f), y = cy - (int)lroundf(sinf(t) * (float)r * 0.6f);
        if(!dotted || (a & 1)) px(x, y, true);
    }
}

int text(int x, int y, const char *s, bool inv)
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
int text_dark(int x, int y, const char *s)
{
    for(; *s; s++, x += 6) {
        const uint8_t *g = font5x7 + (uint8_t)*s * 5;
        for(int c = 0; c < 5; c++)
            for(int r = 0; r < 7; r++)
                if((g[c] >> r) & 1) px(x + c, y + r, false);
    }
    return x;
}
int textf(int x, int y, bool inv, const char *fmt, ...)
{
    char b[40];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b, sizeof(b), fmt, ap);
    va_end(ap);
    return text(x, y, b, inv);
}

static const char *const SMALL[64] = {
    "...............", "#..#..#.....#..", "#.##.#.........", "#.#####.#####.#", ".####..#..####.", "#.#..#.#.#..#.#",
    ".#.#.#.#.#.#.##", "#..#...........", "..#.#..#..#...#", "#...#..#..#.#..", "#.#.#.#.#......", "....#.###.#....",
    "..........#.#..", "......###......", "............#..", "..#..#.#.#..#..", "####.##.##.####", ".#.##..#..#.###",
    "###..#####..###", "###..####..####", "#.##.####..#..#", "####..###..####", "####..####.####", "###..#..#..#..#",
    "####.#####.####", "####.####..####", "...#.....#.....", "....#.....#.#..", "..#.#.#...#...#", "...###...###...",
    "#...#...#.#.#..", "##...#.#.....#.", ".#.#.#####...##", ".#.#.#####.##.#", "##.#.###.#.###.", ".###..#..#...##",
    "##.#.##.##.###.", "####..##.#..###", "####..##.#..#..", ".###..#.##.#.##", "#.##.#####.##.#", "###.#..#..#.###",
    "..#..#..##.#.#.", "#.##.###.#.##.#", "#..#..#..#..###", "#.########.##.#", "#.###########.#", ".#.#.##.##.#.#.",
    "##.#.###.#..#..", ".#.#.##.####.##", "##.#.###.#.##.#", ".###...#...###.", "###.#..#..#..#.", "#.##.##.##.#.##",
    "#.##.##.#.#..#.", "#.##.########.#", "#.##.#.#.#.##.#", "#.##.#.#..#..#.", "###..#.#.#..###", "##.#..#..#..##.",
    "#..#...#...#..#", ".##..#..#..#.##", ".#.#.#.........", "............###",
};
static int small_adv(char c) { return (c == '.' || c == ':' || c == '!' || c == '\'') ? 2 : c == ' ' ? 3 : 4; }
int small_w(const char *s)
{
    int w = 0;
    for(; *s; s++) w += small_adv(*s);
    return w > 0 ? w - 1 : 0;
}
int small(int x, int y, const char *s, bool on)
{
    if(!*s) return x;
    /* Paint the full background and its one-pixel margin before the glyphs. */
    fill(x - 1, y - 1, x + small_w(s), y + 5, !on);
    for(; *s; s++) {
        int c = (unsigned char)*s;
        if(c >= 'a' && c <= 'z') c -= 32;
        if(c < 32 || c > 95) c = '?';
        const char *g = SMALL[c - 32];
        for(int i = 0; i < 15; i++)
            if(g[i] == '#') px(x + i % 3, y + i / 3, on);
        x += small_adv(*s);
    }
    return x;
}
int smallf(int x, int y, const char *fmt, ...)
{
    char b[40];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b, sizeof(b), fmt, ap);
    va_end(ap);
    return small(x, y, b, true);
}

static const uint8_t SEGS[12] = {0x3F, 0x06, 0x5B, 0x4F, 0x66, 0x6D, 0x7D, 0x07, 0x7F, 0x6F, 0x40, 0x00};
static void seg_digit(int x, int y, int d, int clip0, int clip1)
{
    const uint8_t m = SEGS[d];
    const int w = 9, h = 15, t = 2;
#define SPX(xx, yy) do { const int _x = (xx), _y = (yy); if(_y >= clip0 && _y <= clip1) px(_x, _y, true); } while(0)
    for(int i = 0; i < t; i++) {
        if(m & 0x01) for(int k = 1 + i; k < w - 1 - i; k++) SPX(x + k, y + i);
        if(m & 0x08) for(int k = 1 + i; k < w - 1 - i; k++) SPX(x + k, y + h - 1 - i);
        if(m & 0x40) for(int k = 2; k < w - 2; k++) SPX(x + k, y + h / 2 - (t / 2) + i);
        if(m & 0x20) for(int k = 1 + i; k < h / 2 - i; k++) SPX(x + i, y + k);
        if(m & 0x02) for(int k = 1 + i; k < h / 2 - i; k++) SPX(x + w - 1 - i, y + k);
        if(m & 0x10) for(int k = h / 2 + 1 + i; k < h - 1 - i; k++) SPX(x + i, y + k);
        if(m & 0x04) for(int k = h / 2 + 1 + i; k < h - 1 - i; k++) SPX(x + w - 1 - i, y + k);
    }
#undef SPX
}
int big_w(const char *s)
{
    int w = 0;
    for(; *s; s++) w += *s == '.' ? 4 : 11;
    return w > 0 ? w - 2 : 0;
}
int big(int x, int y, const char *s, const char *old, float roll)
{
    const int x0 = x;
    const int ol = old ? (int)strlen(old) : 0, nl = (int)strlen(s);
    for(int i = 0; i < nl; i++) {
        const char c = s[i];
        if(c == '.') { fill(x + 1, y + 13, x + 2, y + 14, true); x += 4; continue; }
        const int d = c >= '0' && c <= '9' ? c - '0' : c == '-' ? 10 : 11;
        const int j = i - (nl - ol);
        const char oc = (old && j >= 0 && j < ol) ? old[j] : ' ';
        if(old && roll < 1.0f && oc != c) {
            const int dy = (int)(roll * 17.0f);
            const int od = oc >= '0' && oc <= '9' ? oc - '0' : oc == '-' ? 10 : 11;
            seg_digit(x, y - dy, od, y, y + 14);
            seg_digit(x, y + 17 - dy, d, y, y + 14);
        } else seg_digit(x, y, d, y, y + 14);
        x += 11;
    }
    return x0 + big_w(s);
}

const icon_t IC_ANT = {7, 7, {"#..#..#", ".#.#.#.", "..###..", "...#...", "...#...", "...#...", "..###.."}};
const icon_t IC_CHIP = {7, 7, {".#.#.#.", "#######", "##...##", "##.#.##", "##...##", "#######", ".#.#.#."}};
const icon_t IC_PLAY = {7, 7, {".#.....", ".##....", ".###...", ".####..", ".###...", ".##....", ".#....."}};
const icon_t IC_PAUSE = {7, 7, {".......", ".##.##.", ".##.##.", ".##.##.", ".##.##.", ".##.##.", "......."}};
const icon_t IC_WIFI = {7, 7, {".#####.", "#.....#", "..###..", ".#...#.", "...#...", "..###..", "...#..."}};
const icon_t IC_SAT = {7, 7, {"##.....", "###.#..", ".#.#.#.", "..#.#..", ".#.#.#.", "....###", ".....##"}};
const icon_t IC_TEMP = {7, 7, {"..#....", ".#.#.##", ".#.#...", ".#.#.##", "#####..", "#####..", ".###..."}};
const icon_t IC_BLE = {7, 7, {"..##...", "..#.#..", "#.#..#.", ".###...", "#.#..#.", "..#.#..", "..##..."}};
const icon_t IC_EYE = {7, 5, {"..###..", ".#...#.", "#..#..#", ".#...#.", "..###.."}};
const icon_t IC_BUG = {7, 7, {"#.....#", ".#.#.#.", "..###..", "#.###.#", ".#####.", "#.###.#", "..#.#.."}};
const icon_t IC_DRONE = {7, 7, {"##...##", "##...##", "..#.#..", "...#...", "..#.#..", "##...##", "##...##"}};
const icon_t IC_RADAR = {7, 7, {"..###..", ".#...#.", "#..#..#", "#.###.#", "#..#..#", ".#...#.", "..###.."}};
const icon_t IC_GRID = {7, 7, {"##.##..", "##.##..", ".......", "##.##..", "##.##..", ".......", "......."}};
const icon_t IC_PADI = {7, 7, {".......", ".#####.", "#.#...#", "###.#.#", "#.#...#", ".##.##.", "......."}};
const icon_t IC_LINES = {7, 7, {"#######", ".......", "#####..", ".......", "######.", ".......", "###...."}};
const icon_t IC_GEAR = {7, 7, {"..#.#..", ".#####.", "##...##", ".#.#.#.", "##...##", ".#####.", "..#.#.."}};
const icon_t IC_MASTS = {7, 7, {"#..#..#", ".#.#.#.", "..###..", "...#...", "..#.#..", ".#...#.", "#.....#"}};
const icon_t IC_SPEC = {7, 7, {"...#...", "...#...", "...#...", "..##.#.", ".###.#.", "#######", "......."}};
const icon_t IC_FISHI = {7, 7, {".......", "...##..", "#.####.", "####.##", "#.####.", "...##..", "......."}};
const icon_t IC_ARROW = {7, 7, {"#......", "##.....", "###....", "####...", "#####..", "##.....", "#.#...."}};
const icon_t IC_KNOB = {7, 7, {"..###..", ".#...#.", "#....##", "#...#.#", "#.....#", ".#...#.", "..###.."}};
const icon_t IC_CROSS = {7, 7, {"..###..", "..#.#..", "###.###", "#.....#", "###.###", "..#.#..", "..###.."}};
const icon_t IC_OUT = {7, 7, {"....#..", "....##.", "######.", "....##.", "....#..", ".......", "#######"}};
const icon_t IC_SUB = {7, 7, {".......", "..#....", ".#.#...", "#...#.#", ".....#.", ".......", "#######"}};
const icon_t IC_MESH = {7, 7, {"##...##", "##...##", "..#.#..", "...#...", "..#.#..", "##...##", "##...##"}};
const icon_t IC_PIN = {7, 7, {"..###..", ".#...#.", ".#.#.#.", ".#...#.", "..#.#..", "..#.#..", "...#..."}};
const icon_t IC_DISK = {7, 7, {".#####.", ".#.#.##", ".######", ".#....#", ".#....#", ".#....#", ".######"}};
const icon_t IC_STAR = {7, 7, {"...#...", "...#...", "#######", ".#####.", "..###..", ".##.##.", "#.....#"}};
const icon_t IC_BATT = {7, 7, {"..###..", ".#...#.", ".#...#.", ".#####.", ".#####.", ".#####.", ".#####."}};
const icon_t IC_KEY = {7, 7, {"..###..", ".#...#.", ".#...#.", "..###..", "...#...", "...##..", "...##.."}};
const icon_t IC_HOP = {7, 7, {"#......", "#..#...", "#..#..#", "#..#..#", "#.##.##", "#######", "......."}};
const icon_t IC_SAVE = {7, 7, {"#####..", "#...##.", "#....##", "#.###.#", "#.#.#.#", "#.###.#", "#######"}};
void icon(int x, int y, const icon_t *ic, bool on)
{
    for(int r = 0; r < ic->h; r++)
        for(int c = 0; c < ic->w && ic->rows[r][c]; c++)
            if(ic->rows[r][c] == '#') px(x + c, y + r, on);
}

static const char *const SHARK_L_ROWS[] = {
    "#.................#.....................",
    "##................###...................",
    ".##...............####..................",
    "..##..............######................",
    "..###......#.....##########.............",
    "...###.....#######################......",
    "....###...###########################...",
    ".....#######################-#-#-##-###.",
    "......######################-#-#-#######",
    ".....#################################..",
    "....###...#+++++++++++++++++++##---#....",
    "...###.......#++++++++++++++######......",
    "..###..........################.........",
    ".###..................######............",
    ".##..................#####..............",
    "....................###.................",
};
const spr_t SHARK_L = {40, 16, 9, SHARK_L_ROWS};
static const char *const SHARK_S_ROWS[] = {
    ".........#............",
    "#........##...........",
    ".#.......###..........",
    ".##..###########......",
    "..##############-##...",
    "...###################",
    "..##.#+++++++++##--#..",
    ".##....#########......",
    "#.........##..........",
};
const spr_t SHARK_S = {22, 9, 5, SHARK_S_ROWS};
static const char *const FISH0_ROWS[] = {"#.###.", "######", "#.###."};
static const char *const FISH1_ROWS[] = {"...###..", "#.###-#.", "########", "#.#####.", "...###.."};
static const char *const FISH2_ROWS[] = {"....###...", "#..#####..", "##.####-#.", "##########", "##.+++++#.", "#..#####..", "....###..."};
const spr_t FISHES[3] = {{6, 3, 1, FISH0_ROWS}, {8, 5, 2, FISH1_ROWS}, {10, 7, 2, FISH2_ROWS}};

static void sprite(const spr_t *s, int x, int y, int dir, int flex, int tilt, bool inv)
{
    layer_begin();
    if(inv) fill(x - 2, y - 2 - (tilt > 0 ? tilt : 0), x + s->w + 1, y + s->h + 1 + (tilt < 0 ? -tilt : 0), true);
    for(int c = 0; c < s->w; c++) {
        int dy = 0;
        if(flex && c < s->tail) dy += (flex * (s->tail - c) + s->tail / 2) / s->tail;
        if(tilt) dy -= (tilt * (2 * c - s->w)) / (2 * s->w);
        const int xx = dir >= 0 ? x + c : x + s->w - 1 - c;
        for(int r = 0; r < s->h; r++) {
            const char ch = s->rows[r][c];
            const int yy = y + r + dy;
            if(ch == '#' || ch == '+') px(xx, yy, !inv);
            else if(ch == '-') px(xx, yy, inv);
        }
    }
    const int m = 3 + (tilt < 0 ? -tilt : tilt) + (flex < 0 ? -flex : flex);
    layer_end(x - m, y - m, x + s->w + m, y + s->h + m);
}
void shark(int x, int y, bool large, int dir, int flex, int tilt) { sprite(large ? &SHARK_L : &SHARK_S, x, y, dir, flex, tilt, false); }
void fish(int cx, int cy, int size, int dir, bool lit)
{
    const spr_t *s = &FISHES[size < 0 ? 0 : size > 2 ? 2 : size];
    sprite(s, cx - s->w / 2, cy - s->h / 2, dir, 0, 0, lit);
}
void lake(int x0, int x1, int ys, int y1, unsigned phase)
{
    for(int x = x0; x <= x1; x++) {
        const float sw = sinf((float)(x + (int)phase * 2) * 0.42f) + 0.45f * sinf((float)(x - (int)phase) * 0.93f);
        px(x, ys + (int)lroundf(sw * 0.9f), true);
    }
    hline(x0, x1, y1, true);
}

bool fresh(uint32_t t, uint32_t now, uint32_t ms) { return t && now - t < ms; }
float age01(uint32_t t, uint32_t now, uint32_t ms) { if(!t || now - t >= ms) return 1.0f; return (float)(now - t) / (float)ms; }

static void battery(int x, int y, float v)
{
    rframe(x, y, x + 11, y + 6, true);
    vline(x + 12, y + 2, y + 4, true);
    if(!(v == v) || v < 3.0f) {
        static const char *const BOLT[] = {"..#", ".#.", "###", ".#.", "#.."};
        for(int r = 0; r < 5; r++) for(int c = 0; c < 3; c++) if(BOLT[r][c] == '#') px(x + 5 + c, y + 1 + r, true);
        return;
    }
    const bool two = v > 5.5f;
    const float lo = two ? 6.6f : 3.3f, hi = two ? 8.3f : 4.15f;
    int segs = (int)((v - lo) / (hi - lo) * 4.0f + 0.5f);
    segs = segs < 0 ? 0 : segs > 4 ? 4 : segs;
    for(int s = 0; s < segs; s++) fill(x + 2 + s * 2, y + 2, x + 2 + s * 2, y + 4, true);
}

void header(const char *title, const char *badge)
{
    const int tw = (int)strlen(title) * 6 + 2;
    for(int y = 0; y <= 8; y++) hline(0, tw + y / 2, y, true);
    text_dark(2, 1, title);
    hline(0, W - 1, 9, true);
    int x = tw + 8;
    if(ui_hold_now) {
        const int bw = small_w("RF HOLD") + 4;
        fill(x, 0, x + bw, 8, true);
        small(x + 2, 2, "RF HOLD", false);
        x += bw + 2;
    } else if(badge && badge[0]) {
        const int bw = small_w(badge) + 4;
        rframe(x, 0, x + bw, 8, true);
        small(x + 2, 2, badge, true);
        x += bw + 2;
    }
    int r = W - 14;
    battery(r, 1, node_battery_v());
    r -= 9;
    if(link_up()) {
        icon(r, 1, &IC_BLE, true);
        if(!link_subscribed()) for(int y = 2; y <= 7; y += 2) hline(r, r + 6, y, false);
    }
    if(V.gps_fix) {
        r -= 8;
        icon(r, 1, &IC_SAT, true);
        char b[6];
        snprintf(b, sizeof(b), "%u", V.gps_sats);
        r -= 1 + small_w(b);
        small(r, 2, b, true);
    }
}

void strip(const char *s, const char *tag)
{
    fill(0, 56, W - 1, H - 1, false);
    hline(0, W - 1, 56, true);
    const bool keyed = tag && tag[0];
    const int tag_x = keyed ? W - 4 - small_w(tag) : W;
    if(s && s[0]) {
        char label[W / 2 + 1];
        int n = 0, x = 1;
        while(s[n] && x + small_adv(s[n]) <= tag_x - keyed) {
            x += small_adv(s[n]);
            label[n] = s[n];
            n++;
        }
        label[n] = '\0';
        small(1, 58, label, true);
    }
    if(keyed) {
        small(tag_x + 2, 58, tag, true);
        rframe(tag_x, 57, W - 1, H - 1, true);
    }
}

void hints(const char *l, const char *c, const char *r)
{
    fill(0, 56, W - 1, H - 1, false);
    hline(0, W - 1, 56, true);
    if(l && l[0]) {
        for(int k = 0; k < 3; k++) vline(1 + k, 60 - k, 60 + k, true);
        small(6, 58, l, true);
    }
    if(r && r[0]) {
        const int w = small_w(r);
        for(int k = 0; k < 3; k++) vline(W - 2 - k, 60 - k, 60 + k, true);
        small(W - 7 - w, 58, r, true);
    }
    if(c && c[0]) {
        const int w = small_w(c) + 6, x0 = (W - w) / 2;
        fill(x0, 57, x0 + w, H - 1, true);
        px(x0, 57, false); px(x0 + w, 57, false); px(x0, H - 1, false); px(x0 + w, H - 1, false);
        small(x0 + 3, 58, c, false);
    }
}

static char toast_msg[22];
static char toast_sub[12];
static uint32_t toast_t;
static bool toast_modal;
void toast_detail(const char *m, const char *detail, uint32_t now)
{
    snprintf(toast_msg, sizeof(toast_msg), "%s", m);
    snprintf(toast_sub, sizeof(toast_sub), "%s", detail);
    toast_t = now ? now : 1;
    toast_modal = false;
}
void toast_notice(const char *m, uint32_t now) { toast_detail(m, "", now); }
void toast(const char *m, uint32_t now) { toast_notice(m, now); toast_modal = true; }
uint32_t toast_remaining(uint32_t now)
{
    const uint32_t duration = toast_modal ? 800 : 1800;
    return fresh(toast_t, now, duration) ? duration - (now - toast_t) : 0;
}
bool toast_dismiss(uint32_t now)
{
    const bool consume = toast_modal && toast_remaining(now);
    toast_t = 0;
    return consume;
}
void draw_toast(uint32_t now, int lake_width)
{
    if(!toast_remaining(now)) return;
    const int msg_w = small_w(toast_msg), sub_w = small_w(toast_sub);
    const int w = (msg_w > sub_w ? msg_w : sub_w) + 8;
    const int h = toast_sub[0] ? 18 : 11;
    const bool over_lake = w + 2 <= lake_width;
    const int x0 = ((over_lake ? lake_width : W) - w) / 2;
    const int y0 = ((over_lake ? 26 : 10) + 55 - h) / 2;
    const int x1 = x0 + w - 1, y1 = y0 + h - 1;
    /* HOME has a text-free lake. On app pages the toast replaces the body. */
    if(over_lake) fill(x0 - 1, y0 - 1, x1 + 1, y1 + 1, false);
    else fill(0, 10, W - 1, 54, false);
    card(x0, y0, x1, y1);
    fill(x0 + 2, y0 + 2, x1 - 2, y1 - 2, true);
    small(x0 + (w - msg_w) / 2, y0 + 3, toast_msg, false);
    if(toast_sub[0]) small(x0 + (w - sub_w) / 2, y0 + 10, toast_sub, false);
}

void cell(int xr, int y, const char *s, bool sel)
{
    const int x = xr - (int)strlen(s) * 6 + 1;
    if(sel) text_dark(x, y, s);
    else text(x, y, s, false);
}

void spark(int x0, int y0, int x1, int y1, const int8_t *v, int n, int lo, int hi)
{
    if(n <= 0) return;
    if(hi <= lo) hi = lo + 1;
    const int w = x1 - x0;
    int prev_x = -1, prev_y = 0;
    for(int i = 0; i < n; i++) {
        const int x = n == 1 ? x1 : x0 + i * w / (n - 1);
        int val = v[i] < lo ? lo : v[i] > hi ? hi : v[i];
        const int y = y1 - (val - lo) * (y1 - y0) / (hi - lo);
        if(prev_x >= 0) line(prev_x, prev_y, x, y, true);
        else px(x, y, true);
        prev_x = x; prev_y = y;
    }
    fill(prev_x - 1, prev_y - 1, prev_x + 1, prev_y + 1, true);
}

void age_str(char *b, size_t n, uint32_t ms)
{
    const uint32_t s = ms / 1000u;
    if(s < 60) snprintf(b, n, "%luS", (unsigned long)s);
    else if(s < 3600) snprintf(b, n, "%luM", (unsigned long)(s / 60));
    else snprintf(b, n, "%luH", (unsigned long)(s / 3600));
}

const char *upper(const char *s)
{
    static char b[24];
    snprintf(b, sizeof(b), "%s", s);
    for(char *c = b; *c; c++) if(*c >= 'a' && *c <= 'z') *c = (char)(*c - 32);
    return b;
}

void empty_note(const char *l1, const char *l2)
{
    text(4, 24, l1, false);
    if(l2 && l2[0]) small(4, 36, l2, true);
}

void list_draw(const char *title, const char *badge, const row_t *it, int n, int *cur, int *top)
{
    clear();
    const int rows = 5, rh = 9;
    if(*cur >= n) *cur = n ? n - 1 : 0;
    if(*cur < 0) *cur = 0;
    char b[24];
    if(badge) snprintf(b, sizeof(b), "%s", badge);
    else snprintf(b, sizeof(b), "%d/%d", n ? *cur + 1 : 0, n);
    header(title, b);
    if(!n) return;
    if(*cur < *top) *top = *cur;
    if(*cur >= *top + rows) *top = *cur - rows + 1;
    if(*top > n - rows) *top = n - rows > 0 ? n - rows : 0;
    for(int r = 0; r < rows && *top + r < n; r++) {
        const int i = *top + r, y0 = 11 + r * rh, ty = y0 + 1;
        const bool sel = i == *cur;
        if(sel) { fill(0, y0, W - 4, y0 + rh - 1, true); px(0, y0, false); px(0, y0 + rh - 1, false); }
        int x = 3;
        if(it[i].ic) { icon(x, ty, it[i].ic, !sel); x = 13; }
        int rx = W - 5;
        int label_end = W - 3;
        if(it[i].chevron) {
            for(int k = 0; k < 4; k++) { px(rx - 3 + k, ty + k, !sel); px(rx - 3 + k, ty + 6 - k, !sel); }
            label_end = rx - 4;
            rx -= 7;
        }
        if(it[i].state[0]) {
            const int sw = small_w(it[i].state);
            const int chip_x = rx - 4 - sw;
            small(rx - 2 - sw, ty + 1, it[i].state, !sel);
            rframe(chip_x, ty - 1, rx, ty + 6, !sel);
            label_end = chip_x - 1;
        }
        char label[sizeof(it[i].label)];
        snprintf(label, sizeof(label), "%.*s", (label_end - x) / 6, it[i].label);
        if(sel) text_dark(x, ty, label);
        else text(x, ty, label, false);
    }
    if(n > rows) {
        const int span = rows * rh;
        const int th = span * rows / n, ty = 11 + (span - th) * *top / (n - rows);
        vline(W - 1, ty, ty + th - 1, true);
        vline(W - 2, ty, ty + th - 1, true);
    }
    strip(it[*cur].info, NULL);
}

/* a settings page: rows that change with LEFT / RIGHT (also exported to SD apps) */
void cfg_draw(const char *title, const crow_t *r, int n, int *cur, int *top)
{
    clear();
    if(*cur >= n) *cur = n ? n - 1 : 0;
    if(*cur < 0) *cur = 0;
    char b[24];
    snprintf(b, sizeof(b), "%d/%d", n ? *cur + 1 : 0, n);
    header(title, b);
    const int rows = 5, rh = 9;
    if(*cur < *top) *top = *cur;
    if(*cur >= *top + rows) *top = *cur - rows + 1;
    for(int k = 0; k < rows && *top + k < n; k++) {
        const int i = *top + k, y0 = 11 + k * rh, ty = y0 + 1;
        const crow_t *c = &r[i];
        const bool sel = i == *cur;
        const bool arrows = sel && (c->kind == RK_VAL || c->kind == RK_DIAL || c->kind == RK_CONFIRM);
        int vx = W - 4 - (int)strlen(c->val) * 6;
        if(arrows) vx -= 6;
        if(sel) { fill(0, y0, W - 4, y0 + rh - 1, true); px(0, y0, false); px(0, y0 + rh - 1, false); }
        char lb[22];
        int maxc = (vx - 8) / 6;
        if(maxc < 1) maxc = 1;
        snprintf(lb, sizeof(lb), "%.*s", maxc > 21 ? 21 : maxc, c->label);
        if(sel) text_dark(3, ty, lb); else text(3, ty, lb, false);
        if(c->kind == RK_ACT) {
            const int ax = W - 7;
            for(int q = 0; q < 4; q++) { px(ax + q, ty + q, !sel); px(ax + q, ty + 6 - q, !sel); }
        }
        if(c->val[0]) {
            if(c->pending) {
                const int w = (int)strlen(c->val) * 6 + 2;
                if(sel) {   /* a draft on the selected row: the value as any selected one, in a plain bracket */
                    text_dark(vx, ty, c->val);
                    const int bl = vx - 2, br = vx + w - 2;
                    vline(bl, y0, y0 + rh - 1, false); px(bl + 1, y0, false); px(bl + 1, y0 + rh - 1, false);
                    vline(br, y0, y0 + rh - 1, false); px(br - 1, y0, false); px(br - 1, y0 + rh - 1, false);
                } else rframe(vx - 2, y0, vx + w - 1, y0 + rh - 1, true);
            } else if(sel) text_dark(vx, ty, c->val);
            else text(vx, ty, c->val, false);
        }
        if(arrows) {
            const int lx = vx - 6, rx = W - 8;
            for(int q = 0; q < 3; q++) { vline(lx + q, ty + 3 - q, ty + 3 + q, false); vline(rx + 2 - q, ty + 3 - q, ty + 3 + q, false); }
        }
    }
    if(n > rows) {
        const int span = rows * rh, th = span * rows / n, ty = 11 + (span - th) * *top / (n - rows);
        vline(W - 1, ty, ty + th - 1, true);
        vline(W - 2, ty, ty + th - 1, true);
    }
    if(n) {
        const crow_t *c = &r[*cur];
        /* a hint that starts with '!' (why a draft was refused) shows over OK: APPLY */
        if(c->hint && c->hint[0] == '!') strip(c->hint + 1, NULL);
        else if(c->pending) hints(NULL, "OK: APPLY", NULL);
        else strip(c->hint ? c->hint : "", NULL);
    }
}

double gps_dist_m(double la1, double lo1, double la2, double lo2)
{
    const double r = 6371000.0, k = 3.14159265358979 / 180.0;
    const double dla = (la2 - la1) * k, dlo = (lo2 - lo1) * k;
    const double a = sin(dla / 2) * sin(dla / 2) + cos(la1 * k) * cos(la2 * k) * sin(dlo / 2) * sin(dlo / 2);
    return 2 * r * atan2(sqrt(a), sqrt(1 - a));
}
double gps_bearing(double la1, double lo1, double la2, double lo2)
{
    const double k = 3.14159265358979 / 180.0;
    const double y = sin((lo2 - lo1) * k) * cos(la2 * k);
    const double x = cos(la1 * k) * sin(la2 * k) - sin(la1 * k) * cos(la2 * k) * cos((lo2 - lo1) * k);
    double b = atan2(y, x) / k;
    return b < 0 ? b + 360.0 : b;
}
void dist_str(char *b, size_t n, double m)
{
    if(CFG.gps_units) {
        const double ft = m * 3.28084;
        if(ft < 1000) snprintf(b, n, "%.0fFT", ft);
        else snprintf(b, n, "%.1fMI", m / 1609.344);
    } else {
        if(m < 1000) snprintf(b, n, "%.0fM", m);
        else if(m < 100000) snprintf(b, n, "%.1fKM", m / 1000.0);
        else snprintf(b, n, "%.0fKM", m / 1000.0);
    }
}
void fish_name(char *out, size_t n, uint32_t seed)
{
    static const char *const A[] = {"SWIFT", "QUIET", "BOLD", "DEEP", "SLY", "BRIGHT", "COLD", "LONE", "WILD", "SHY", "FAST", "GREY"};
    static const char *const F[] = {"PIKE", "EEL", "TROUT", "PERCH", "CARP", "RAY", "BASS", "CHUB", "GAR", "TUNA", "SOLE", "COD"};
    seed ^= seed >> 13; seed *= 0x5bd1e995u; seed ^= seed >> 15;
    snprintf(out, n, "%s %s", A[seed % 12], F[(seed / 12) % 12]);
}
