/* See lap_paint.h. */
#include "lap_paint.h"
#include "lakeshark_app.h"

static int held(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

lap_paint_t lap_paint_fit(uint16_t *px, int cap, int want)
{
    int cw = 0, ch = 0;
    lap_cell_px(&cw, &ch);
    int W = lap_cols() * cw, H = lap_rows() * ch;
    if (W < 1 || H < 1) { W = 1; H = 1; }
    want = held(want, 1, cap);
    /* The largest w whose picture, at the screen's shape, still fits. */
    lap_paint_t p = { px, 1, 1 };
    for (int w = 1; w <= W; w++) {
        const int h = held((int)(((int64_t)w * H + W / 2) / W), 1, H);
        if ((int64_t)w * h > want) break;
        p.w = w; p.h = h;
    }
    return p;
}

uint16_t lap_paint_ink(uint32_t c) { return (uint16_t)(((c >> 8) & 0xF800) | ((c >> 5) & 0x07E0) | ((c >> 3) & 31)); }
uint32_t lap_paint_fade(uint32_t a, uint32_t b, int k, int m)
{
    if (m < 1) return b;
    k = held(k, 0, m);
    uint32_t out = 0;
    for (int s = 16; s >= 0; s -= 8) {
        const int x = (int)(a >> s & 255), y = (int)(b >> s & 255);
        out |= (uint32_t)(x + (y - x) * k / m) << s;
    }
    return out;
}
uint16_t lap_paint_mix(uint32_t a, uint32_t b, int k, int m) { return lap_paint_ink(lap_paint_fade(a, b, k, m)); }
uint16_t lap_paint_over(uint16_t a, uint16_t b, int k)
{
    k = held(k, 0, 8);
    const uint32_t p = (a | (uint32_t)a << 16) & 0x07E0F81Fu, q = (b | (uint32_t)b << 16) & 0x07E0F81Fu;
    const uint32_t c = (p * (uint32_t)(8 - k) + q * (uint32_t)k) >> 3 & 0x07E0F81Fu;
    return (uint16_t)(c | c >> 16);
}

void lap_paint_dot(const lap_paint_t *p, int x, int y, uint16_t c)
{
    if ((unsigned)x < (unsigned)p->w && (unsigned)y < (unsigned)p->h) p->px[y * p->w + x] = c;
}
void lap_paint_veil(const lap_paint_t *p, int x, int y, uint16_t c, int k)
{
    if ((unsigned)x >= (unsigned)p->w || (unsigned)y >= (unsigned)p->h) return;
    uint16_t *q = &p->px[y * p->w + x];
    *q = lap_paint_over(*q, c, k);
}
void lap_paint_row(const lap_paint_t *p, int x, int y, int n, uint16_t c)
{
    if ((unsigned)y >= (unsigned)p->h || n <= 0 || x >= p->w) return;
    if (x < 0) { n += x; x = 0; }
    if (n > p->w - x) n = p->w - x;
    for (uint16_t *q = &p->px[y * p->w + x]; n > 0; n--) *q++ = c;
}
void lap_paint_line(const lap_paint_t *p, int x, int y, int u, int v, uint16_t c)
{
    const int dx = u - x, dy = v - y, ax = dx < 0 ? -dx : dx, ay = dy < 0 ? -dy : dy;
    const int n = ax > ay ? ax : ay;
    if (!n) { lap_paint_dot(p, x, y, c); return; }
    for (int i = 0; i <= n; i++) lap_paint_dot(p, x + dx * i / n, y + dy * i / n, c);
}
void lap_paint_band(const lap_paint_t *p, int y0, int y1, uint32_t top, uint32_t bottom)
{
    for (int y = held(y0, 0, p->h); y < y1 && y < p->h; y++) lap_paint_row(p, 0, y, p->w, lap_paint_mix(top, bottom, y - y0, y1 - y0));
}
void lap_paint_disc(const lap_paint_t *p, int x, int y, int r, uint16_t c)
{
    if (r < 0) return;
    int j = r;
    for (int i = 0; i <= r; i++) {
        while (j > 0 && j * j + i * i > r * r) j--;
        lap_paint_row(p, x - j, y + i, 2 * j + 1, c);
        if (i) lap_paint_row(p, x - j, y - i, 2 * j + 1, c);
    }
}
void lap_paint_glow(const lap_paint_t *p, int x, int y, int r, uint32_t rgb, int power)
{
    if (r < 1 || power < 1) return;
    power = held(power, 0, 255);
    const int R = (int)(rgb >> 16 & 255), G = (int)(rgb >> 8 & 255), B = (int)(rgb & 255), rr = r * r;
    for (int v = y - r < 0 ? -y : -r; v <= r && y + v < p->h; v++) for (int u = x - r < 0 ? -x : -r; u <= r && x + u < p->w; u++) {
        const int d = u * u + v * v;
        if (d >= rr) continue;
        int k = power * (rr - d) / rr;
        k = d ? k * 3 / (6 + d) + power * (rr - d) / rr / 12 : power;     /* a bright core in a wide dim round */
        uint16_t *q = &p->px[(y + v) * p->w + x + u];
        const int a = *q;
        *q = (uint16_t)(held((a >> 11) + (R * k + 270) / 2048, 0, 31) << 11 | held((a >> 5 & 63) + (G * k + 138) / 1024, 0, 63) << 5 |
                        held((a & 31) + (B * k + 270) / 2048, 0, 31));
    }
}

/* Fifteen dots a letter, the top left one first. */
static uint16_t letter(char c)
{
    static const uint16_t NUM[10] = { 31599, 11415, 25255, 29327, 23497, 31119, 27119, 29266, 31727, 31691 };
    static const uint16_t ABC[26] = { 11245, 27566, 14627, 27502, 31143, 31140, 14699, 23533, 29847, 4714, 23469, 18727, 24557,
                                      27501, 11114, 27556, 11131, 27565, 14478, 29842, 23407, 23402, 23549, 23213, 23186, 29351 };
    static const char MARK[] = ".,:-+/%>'";
    static const uint16_t DOTS[] = { 2, 20, 1040, 448, 1488, 4772, 21157, 17492, 9216 };
    if (c >= 'a' && c <= 'z') c = (char)(c - 32);
    if (c >= '0' && c <= '9') return NUM[c - '0'];
    if (c >= 'A' && c <= 'Z') return ABC[c - 'A'];
    for (int i = 0; MARK[i]; i++) if (MARK[i] == c) return DOTS[i];
    return 0;
}
int lap_paint_text_w(const char *s) { int n = 0; while (s && s[n]) n++; return n ? n * 4 - 1 : 0; }
int lap_paint_text(const lap_paint_t *p, int x, int y, const char *s, uint16_t c)
{
    for (int k = 0; s && s[k]; k++) {
        const uint16_t dots = letter(s[k]);
        for (int i = 0; i < 15; i++) if (dots >> (14 - i) & 1) lap_paint_dot(p, x + 4 * k + i % 3, y + i / 3, c);
    }
    return lap_paint_text_w(s);
}

void lap_paint_text_veil(const lap_paint_t *p, int x, int y, const char *s, uint16_t c, int k)
{
    for (int n = 0; s && s[n]; n++) {
        const uint16_t dots = letter(s[n]);
        for (int i = 0; i < 15; i++) if (dots >> (14 - i) & 1) lap_paint_veil(p, x + 4 * n + i % 3, y + i / 3, c, k);
    }
}

bool lap_paint_note_due(uint32_t ms, int *turn, int *k)
{
    const uint32_t in = ms < 20000 ? ms % 10000 : ms % 600000;
    *turn = (int)(ms < 20000 ? ms / 10000 : 1 + ms / 600000);
    *k = (ms >= 20000 && ms < 600000) || in >= 9000 ? 0 : in < 900 ? (int)(in * 5 / 900) : in > 7800 ? (int)((9000 - in) * 5 / 1200) : 5;
    return *k > 0;
}
void lap_paint_note(const lap_paint_t *p, int x, int y, int k, const char *a, const char *b, uint32_t rgb_a, uint32_t rgb_b)
{
    const int wa = lap_paint_text_w(a), wb = lap_paint_text_w(b), h = wb ? 13 : 5;
    y = held(y, 0, p->h > h + 2 ? p->h - h - 2 : 0);
    lap_paint_text_veil(p, x < 0 ? (p->w - wa) / 2 : x, y, a, lap_paint_ink(rgb_a), k);
    lap_paint_text_veil(p, x < 0 ? (p->w - wb) / 2 : x, y + 8, b, lap_paint_ink(rgb_b), k);
}

int lap_paint_wave(int n)
{
    const int x = (n & 127) - 64;
    return (4096 - x * x) / 64 * ((n & 128) ? -1 : 1);
}
uint32_t lap_paint_hash(uint32_t a)
{
    a ^= a >> 16; a *= 0x7feb352du; a ^= a >> 15; a *= 0x846ca68bu;
    return a ^ a >> 16;
}
int lap_paint_wander(uint32_t key, int t, int period)
{
    if (period < 1) period = 1;
    if (t < 0) t = 0;
    const uint32_t q = key * 68111u + (uint32_t)(t / period);
    const int a = (int)(lap_paint_hash(q) & 255) - 128, b = (int)(lap_paint_hash(q + 1) & 255) - 128;
    return a + (b - a) * (t % period) / period;
}
