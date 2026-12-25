/* REEF: a small school in deep water, and every fish in it is a device near
   you, heard by Bluetooth.
   What makes it: light that falls in slanted shafts from a broken surface and
   is gone half way down, a floor that is nearly black, a few bubbles, and two
   dark sharks that never leave, larger than anything else. The school is small,
   gold and holds together. That stays. How loud a device comes in decides how
   bright and how large its fish is, never as large as a shark; headphones are
   rays above the school, beacons jellyfish, a tracker carries its lamp near the
   floor. A new one swims in from the left, one that is no longer heard leaves
   to the right, and an advert is a bubble from its mouth. Nothing is sent and no
   name is shown. With nobody about, or Bluetooth off, the sharks are alone. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lakeshark_app.h"
#include "lap_blelist.h"
#include "lap_paint.h"

static uint16_t px[40000];
static lap_paint_t p;
static uint32_t serial, last_ms, opened_ms, tried_ms;
static int t, scan = -1;
static lap_bl_t bl;
static uint8_t advert[LAP_BLE_AD_MAX];

/* One per row of the list, and it outlives the row until it is out of sight. */
typedef struct {
    bool here;                      /* its device is still heard */
    bool on;
    uint8_t kind;
    int8_t dir;
    int16_t dbm;
    int x, y;
    uint32_t id, heard, bubble_ms;
} fish_t;
static fish_t fish[LAP_BL_MAX];
typedef struct { int x, y; bool on; } bubble_t;
static bubble_t bub[90];
static int bub_at;

enum { FRONT = -62 };               /* louder than this: one size up */
static int near_n, best_dbm;

static void bubble(int x, int y)
{
    bub[bub_at] = (bubble_t){ x, y, true };
    bub_at = (bub_at + 1) % (int)(sizeof(bub) / sizeof(bub[0]));
}
static void listen(uint32_t now)
{
    if (scan < 0 && (!tried_ms || lap_since(now, tried_ms) > 5000)) {
        tried_ms = now ? now : 1;
        scan = lap_ble_scan_start();
    }
    for (int k = 0; scan >= 0 && k < 24; k++) {
        lap_ble_advert_t a;
        const int n = lap_ble_advert_next(scan, &a, advert, sizeof(advert));
        if (n < 0 && n != LAP_IO_EAGAIN) { lap_ble_scan_stop(scan); scan = -1; break; }
        if (n <= 0) break;
        bool made = false;
        const int s = lap_bl_heard(&bl, a.addr, a.addr_type, a.rssi, advert, a.payload_size <= sizeof(advert) ? a.payload_size : 0, a.scan_response, now, -1, &made);
        if (s < 0) continue;
        fish_t *f = &fish[s];
        if (made || !f->on) {
            memset(f, 0, sizeof(*f));
            f->id = lap_paint_hash((uint32_t)a.addr[0] | (uint32_t)a.addr[1] << 8 | (uint32_t)a.addr[2] << 16 | (uint32_t)a.addr[5] << 24);
            f->on = true;
            f->dir = 1;
            f->kind = bl.row[s].kind;
            f->x = -8 - (int)(f->id % 24);
        }
        f->here = true;
        f->heard = now;
    }
    lap_bl_tick(&bl, now, -1);
    near_n = 0; best_dbm = -128;
    for (int i = 0; i < LAP_BL_MAX; i++) {
        fish_t *f = &fish[i];
        f->here = bl.used[i];
        if (!f->here) continue;
        const lap_bl_row_t *r = &bl.row[i];
        f->kind = r->kind;
        f->dbm = (int16_t)(r->avg / 16);
        near_n++;
        if (f->dbm > best_dbm) best_dbm = f->dbm;
    }
}

/* ----------------------------------------------------------- the picture */

/* The farther, the more of it the water takes. */
static uint16_t wet(uint32_t rgb, int y, int far)
{
    return lap_paint_mix(rgb, y < p.h / 2 ? lap_paint_fade(0x159CA7, 0x064369, y, p.h / 2) : lap_paint_fade(0x064369, 0x050E29, y - p.h / 2, p.h / 2), far, 100);
}
static void shark(int x, int y, int dir, int s, int phase)
{
    const uint16_t back = lap_paint_ink(0x05162A), silver = lap_paint_ink(0x54ADBB);
    const int wag = lap_paint_wave(phase) / 23;
    for (int u = -19; u <= 16; u++) {
        const int dy = u < -5 ? wag * (-u - 5) / 14 : 0;
        int r = (294 - u * u) / 62;
        if (u < -8) r = 1 + (u + 19) / 6;
        if (r < 0) r = 0;
        int fin = u >= -6 && u <= 2 ? (u + 6) * 4 : 0;
        if (fin > (3 - u) * 4 / 5) fin = u <= 2 ? (3 - u) * 4 / 5 : 0;
        for (int j = -r - fin; j <= r; j++) for (int q = 0; q < s; q++)
            lap_paint_row(&p, x + u * s * dir, y + (dy + j) * s + q, s, j >= r - 1 && u > 2 ? silver : back);
    }
    for (int j = 0; j < 6; j++) for (int i = 0; i < 6 - j; i++) for (int q = 0; q < s; q++) lap_paint_row(&p, x + (i - 1 - j) * s * dir, y + (j + 3) * s + q, s, back);
    for (int lobe = -1; lobe <= 1; lobe += 2) {
        int last = -19;
        const int deep = lobe < 0 ? 10 : 7;
        for (int j = 0; j <= deep; j++) {
            const int u = -19 - (j * (lobe < 0 ? 8 : 5) + deep / 2) / deep + wag * j / 9, len = 1 + (deep - j) * 4 / deep;
            const int lo = last < u ? last : u, hi = last > u + len - 1 ? last : u + len - 1;
            for (int i = lo; i <= hi; i++) for (int q = 0; q < s; q++) lap_paint_row(&p, x + i * s * dir, y + (wag + lobe * j) * s + q, s, back);
            last = u;
        }
    }
    lap_paint_dot(&p, x + 11 * s * dir, y - s, lap_paint_ink(0xEAFFDE));
    for (int i = 0; i < 3; i++) lap_paint_dot(&p, x + (6 - i * 2) * s * dir, y, lap_paint_ink(0x20495A));
}

/* Where the water is, by the kind: the school in the middle, rays and jellyfish
   over it, trackers under it. */
static void swim(uint32_t now)
{
    for (int i = 0; i < LAP_BL_MAX; i++) {
        fish_t *f = &fish[i];
        if (!f->on) continue;
        const int own = (int)(f->id & 255), v = lap_paint_wave(t * 3 + 37 * i), n = i % 30;
        int to, y, d, most = 3;
        switch (f->kind) {
        case LAP_BL_K_AUDIO:
            to = p.w / 2 + lap_paint_wave(t / 2 + own) * p.w * 45 / 6400; d = lap_paint_wave(t / 2 + own + 64) > 0 ? 1 : -1;
            y = p.h * 25 / 100 + own % 9 + lap_paint_wave(t + own) / 24; most = 1; break;
        case LAP_BL_K_BEACON:
            to = (int)(f->id % (uint32_t)(p.w - 16)) + 8 + lap_paint_wave(t / 3 + own) / 16; d = 1;
            y = p.h * 34 / 100 + own % 11 + lap_paint_wave(t + own) / 20; most = 1; break;
        case LAP_BL_K_TRACKER:
            to = p.w / 2 + lap_paint_wave(t / 3 + own) * p.w * 42 / 6400; d = lap_paint_wave(t / 3 + own + 64) > 0 ? 1 : -1;
            y = p.h * 74 / 100 + own % 9 + lap_paint_wave(t + own) / 30; most = 1; break;
        default:
            to = p.w / 2 + lap_paint_wave(t * 2) / 4 + (n % 6 - 3) * (p.w > 150 ? 13 : 10) + v / 30 + i / 30 * 5; d = lap_paint_wave(t * 2 + 64) > 0 ? 1 : -1;
            y = p.h * 46 / 100 + n % 3 * 3 + n / 6 * 5 + lap_paint_wave(t * 4 + i * 33) / 31 + i / 30 * 2;
        }
        if (f->here) {
            const int dx = to - f->x;
            f->x += dx > most ? most : dx < -most ? -most : dx;
            f->dir = (int8_t)(abs(dx) > 4 ? (dx > 0 ? 1 : -1) : d);
        } else { f->dir = 1; f->x += 2; if (f->x > p.w + 14) f->on = false; }
        f->y = y;
        if (f->here && f->heard && lap_since(now, f->heard) < 200 && (!f->bubble_ms || lap_since(now, f->bubble_ms) > 1500)) {
            f->bubble_ms = now ? now : 1;
            bubble(f->x + f->dir * 4, y - 2);
        }
    }
}
static void one(const fish_t *f)
{
    static const uint32_t BODY[LAP_BL_KINDS] = { [LAP_BL_K_PHONE] = 0xFFCB68, [LAP_BL_K_WEAR] = 0xF08048, [LAP_BL_K_OTHER] = 0x6CA8D8, [LAP_BL_K_UNKNOWN] = 0x7FA8A8 };
    static const uint32_t LIT[LAP_BL_KINDS] = { [LAP_BL_K_PHONE] = 0xFFF5C3, [LAP_BL_K_WEAR] = 0xFFD8B8, [LAP_BL_K_OTHER] = 0xC4E4F0, [LAP_BL_K_UNKNOWN] = 0xB8D0C8 };
    int far = (-52 - f->dbm) * 3 / 2;
    far = far < 0 ? 0 : far > 55 ? 55 : far;
    const int x = f->x, y = f->y, d = f->dir, s = f->dbm > FRONT ? 1 : 0;
    if (f->kind == LAP_BL_K_AUDIO) {
        const uint16_t dark = wet(0x0C3458, y, far), rim = wet(0x4C90A8, y, far);
        const int half = 7 + 2 * s;
        for (int u = -half; u <= half; u++) {
            const int m = abs(u), lift = lap_paint_wave(t * 5 + (int)(f->id & 255) + 128) * m / 110;
            for (int j = 0; j <= (half - m) / 3; j++) lap_paint_dot(&p, x + u, y + lift + j, j ? dark : rim);
        }
        for (int j = 0; j < half; j++) lap_paint_dot(&p, x - d * j, y + 2 + j / 3, dark);
    } else if (f->kind == LAP_BL_K_BEACON) {
        const int r = 2 + s + (lap_paint_wave(t * 4 + (int)(f->id & 255)) > 40);
        const uint16_t c = wet(0xB48CC0, y, far);
        for (int j = 0; j < 3; j++) for (int u = -r + (j == 0); u <= r - (j == 0); u++) lap_paint_veil(&p, x + u, y + j, c, j && abs(u) < r ? 3 : 6);
        for (int u = -r + 1; u < r; u += 2) for (int j = 0; j < 5 + s * 2; j++) lap_paint_veil(&p, x + u + lap_paint_wave(t * 3 + j * 30 + u * 40) / 50, y + 3 + j, c, 5 - j * 4 / (5 + s * 2));
    } else if (f->kind == LAP_BL_K_TRACKER) {
        const uint16_t c = lap_paint_ink(0x02101E);
        for (int j = -2; j <= 2; j++) lap_paint_row(&p, x - 3 + abs(j), y + j, 7 - 2 * abs(j), c);
        for (int j = -1; j <= 1; j++) lap_paint_dot(&p, x - d * (4 + abs(j)), y + 2 * j, c);
        lap_paint_dot(&p, x + 3 * d, y - 3, c); lap_paint_dot(&p, x + 4 * d, y - 4, c);
        lap_paint_glow(&p, x + 5 * d, y - 3, 6, 0xD8FF90, 44 + s * 20 + lap_paint_wave(t * 4 + (int)(f->id & 255)) / 4);
    } else {
        const uint16_t c = wet(BODY[f->kind % LAP_BL_KINDS], y, far), l = wet(LIT[f->kind % LAP_BL_KINDS], y, far);
        lap_paint_row(&p, x - 2 - s, y, 5 + 2 * s, c);
        lap_paint_row(&p, x - 1 - s, y - 1, 3 + 2 * s, l); lap_paint_row(&p, x - 1 - s, y + 1, 3 + 2 * s, c);
        if (s) { lap_paint_row(&p, x - 1, y - 2, 3, l); lap_paint_row(&p, x - 1, y + 2, 3, c); }
        for (int j = -1; j <= 1; j += 2) lap_paint_dot(&p, x - (3 + s) * d, y + j * (1 + s), c);
    }
}
static void sea(void)
{
    lap_paint_band(&p, 0, p.h / 2, 0x159CA7, 0x064369);
    lap_paint_band(&p, p.h / 2, p.h, 0x064369, 0x050E29);
    for (int y = 0; y < p.h * 3 / 5; y++) for (int j = 0; j < 4; j++) {
        const int x = (j * p.w / 4 - y / 3 + lap_paint_wave(t + j * 97) / 7 + p.w) % p.w;
        lap_paint_row(&p, x, y, 4 + j % 3 * 4, lap_paint_mix(0x28B6B7, 0x064369, y, p.h * 3 / 5));
    }
    for (uint32_t i = 0; i < 75; i++)
        lap_paint_row(&p, ((int)(lap_paint_hash(i) % (uint32_t)p.w) + t / 3) % p.w, (int)(lap_paint_hash(i + 75) % 9), (int)(lap_paint_hash(i + 123) % 12), lap_paint_ink(0x7CEACC));
    for (int i = 0; i < 45; i++) {
        const uint32_t a = lap_paint_hash((uint32_t)i + 100);
        const int x = (int)(a % (uint32_t)p.w) + lap_paint_wave(t * 3 + i * 13) / 16, y = p.h - 1 - (int)((a >> 14) + (uint32_t)(t * (1 + i % 2) / 2)) % p.h;
        lap_paint_dot(&p, x, y, lap_paint_ink(0x61BDBF));
        if (i % 6 == 0) { lap_paint_dot(&p, x + 1, y - 1, lap_paint_ink(0xABE9CB)); lap_paint_dot(&p, x + 2, y, lap_paint_ink(0x51AFBA)); }
    }
    const bool wide = p.w > p.h;
    for (int i = 0; i < 2; i++) {
        const int x = (t / (1 + i) + p.w / 2 + 45 + i * 25) % (p.w + 100) - 50;
        shark(i ? p.w - x : x, p.h * (wide ? (i ? 79 : 29) : (i ? 62 : 32)) / 100 + lap_paint_wave(t * 2 + i * 80) / (wide ? 18 : 9), i ? -1 : 1, !i && p.w > 120 ? 2 : 1, t * 11 + i * 45);
    }
}
static void bed(void)
{
    for (int x = 0; x < p.w; x++) {
        const uint32_t h = lap_paint_hash((uint32_t)x);
        const int base = p.h - 7 + lap_paint_wave(3 * x) / 12 - (int)(h % 4);
        for (int y = base; y < p.h; y++) lap_paint_dot(&p, x, y, lap_paint_ink(0x041022));
        if (h % 5) continue;
        for (int j = 0; j < 9 + (int)(lap_paint_hash((uint32_t)x + 42) % (uint32_t)(p.h / 6)); j++) {
            const int xx = x + lap_paint_wave(j * 7 + t * 2 + x) / 19;
            lap_paint_row(&p, xx, base - j, 2, lap_paint_ink(0x09626B));
            if (j % 4 == 1) lap_paint_row(&p, xx + (j % 8 == 1 ? -2 : 1), base - j, 3, lap_paint_ink(0x11A38F));
        }
    }
}
static void bubbles(void)
{
    for (int i = 0; i < (int)(sizeof(bub) / sizeof(bub[0])); i++) {
        bubble_t *b = &bub[i];
        if (!b->on) continue;
        b->y--;
        if (b->y < 6) { b->on = false; continue; }
        lap_paint_dot(&p, b->x + lap_paint_wave(b->y * 9 + i * 40) / 30, b->y, lap_paint_ink(0xABE9CB));
    }
}
static void words(uint32_t now)
{
    int turn, k;
    char a[32] = "EVERY FISH IS A DEVICE", b[32] = "HEARD BY BLUETOOTH";
    if (!lap_paint_note_due(lap_since(now, opened_ms), &turn, &k)) return;
    if (scan < 0) snprintf(b, sizeof(b), "BLUETOOTH IS OFF");
    else if (turn && !near_n) snprintf(b, sizeof(b), "NOBODY HEARD NOW");
    else if (turn) { snprintf(a, sizeof(a), "%d NEAR YOU", near_n); snprintf(b, sizeof(b), "CLOSEST %d DBM", best_dbm); }
    lap_paint_note(&p, -1, p.h * 67 / 100, k, a, b, 0x9CD8C8, 0xB89858);
}

/* --------------------------------------------------------------- the app */

static void enter(void)
{
    serial = 0; t = 0; scan = -1;
    last_ms = tried_ms = 0;
    opened_ms = lap_millis();
    memset(fish, 0, sizeof(fish)); memset(bub, 0, sizeof(bub));
    lap_bl_init(&bl);
    bl.age_ms = 45000;
    lap_immersive(true);
    lap_keep_awake(true);
}
static void leave(void)
{
    if (scan >= 0) lap_ble_scan_stop(scan);
    scan = -1;
    lap_keep_awake(false); lap_immersive(false);
}
static void draw(void)
{
    const uint32_t now = lap_millis();
    if (!serial || lap_since(now, last_ms) >= 60) {
        last_ms = now;
        p = lap_paint_fit(px, (int)(sizeof(px) / sizeof(px[0])), 22500);
        t++;
        listen(now);
        sea(); bed(); swim(now); bubbles();
        for (int i = 0; i < LAP_BL_MAX; i++) if (fish[i].on) one(&fish[i]);
        words(now);
        serial++;
    }
    lap_image(0, 0, lap_cols(), lap_rows(), px, p.w, p.h, serial);
}
static bool key(lap_key_t k, char c) { (void)k; (void)c; lap_exit(); return true; }
static bool touch(int x, int y) { (void)x; (void)y; lap_exit(); return true; }

LAP_SCREENSAVER();
LAP_APP(.id = "biome_reef", .name = "REEF", .sub = "Every fish a device near you", .version = "2.0", .author = "LakeShark",
        .color = LAP_CYAN,
        .icon_art = { "  o   ><> ", " ><(((('> ", "    o  .  ", " )( }{ )( ", "}{ )( }{ )", "~~~~~~~~~~" },
        .enter = enter, .leave = leave, .draw = draw, .key = key, .touch = touch);
