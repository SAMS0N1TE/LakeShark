/* AFTERGLOW: a lake at dusk, and the sun, the moon and the stars over it are
   where they are from here right now.
   What makes it: an indigo sky that goes through violet and magenta to coral
   just over the hills; one big sun cut by cloud bars, with stars already out
   above it; four ridges, each darker than the one behind; its torn light on
   dark water; and one lit window. That stays, at every hour. The clock and the
   last place GPS gave only decide where the disc stands, and once it is behind
   the hills the same dusk goes darker under the real moon and stars. A streak
   high up is an aircraft the receiver hears, a falling star a packet the mesh
   heard. Without a place there is no disc and no moon, without a clock it is
   night. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lakeshark_app.h"
#include "lap_day.h"
#include "lap_paint.h"
#include "lap_sky.h"
#include "lap_stars.h"

#define DEG 57.29578f
#define PLACE "place.bin"
static uint16_t px[40000];
static lap_paint_t p;
static uint32_t serial, last_ms, sky_ms, air_ms, mesh_ms, fall_ms, opened_ms;
static int t;                                   /* frames */

static bool clock_ok, place_ok, on_mesh;
static int64_t unix_now;
static int minute_now;                          /* of the local day */
static struct { char magic[4]; float lat, lon, alt; } place;
static lap_stars_pos_t sun;
static lap_stars_moon_t moon;
static lap_star_t star[LAP_STARS_MAX];
static int nstar;
static int64_t rises, sets;
static uint32_t mesh_seen, fall_id;
typedef struct { float az, el, turn, len; } trail_t;
static trail_t trail[8];
static int ntrail;

static float clampf(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }
static float turned(float d) { d = fmodf(d + 540, 360); return (d < 0 ? d + 360 : d) - 180; }

static void place_keep(void)
{
    lap_gps_t g;
    if (!lap_gps(&g) || !g.fix) return;
    const bool far = !place_ok || fabsf((float)g.lat - place.lat) > .05f || fabsf((float)g.lon - place.lon) > .05f;
    place_ok = true;
    place.lat = (float)g.lat; place.lon = (float)g.lon; place.alt = g.alt_m;
    if (!far) return;
    memcpy(place.magic, "PLC1", 4);
    const int f = lap_file_open(PLACE, "w");
    if (f >= 0) { lap_file_write(f, &place, sizeof(place)); lap_file_close(f); }
}
static void place_load(void)
{
    place_ok = false;
    const int f = lap_file_open(PLACE, "r");
    if (f < 0) return;
    place_ok = lap_file_read(f, &place, sizeof(place)) == (int)sizeof(place) && !memcmp(place.magic, "PLC1", 4) &&
               fabsf(place.lat) <= 90 && fabsf(place.lon) <= 180;
    lap_file_close(f);
}

static void look_up(uint32_t now)
{
    if (!sky_ms || lap_since(now, sky_ms) > 5000) {
        lap_time_t c;
        memset(&c, 0, sizeof(c));
        lap_time(&c);
        clock_ok = c.synced && c.year > 2024;
        unix_now = c.unix;
        minute_now = c.hour * 60 + c.minute;
        place_keep();
        nstar = 0; rises = sets = 0;
        if (clock_ok && place_ok) {
            sun = lap_stars_sun(unix_now, place.lat, place.lon);
            moon = lap_stars_moon(unix_now, place.lat, place.lon);
            nstar = lap_stars_up(unix_now, place.lat, place.lon, star, LAP_STARS_MAX);
            rises = lap_stars_sun_at(unix_now, place.lat, place.lon, -.83f, true);
            sets = lap_stars_sun_at(unix_now, place.lat, place.lon, -.83f, false);
        } else {
            /* The light by the hour alone. Where the sun is, is not known. */
            const float h = minute_now / 60.0f;
            memset(&sun, 0, sizeof(sun)); memset(&moon, 0, sizeof(moon));
            sun.el = !clock_ok ? -30 : h < 12 ? (h - 6.5f) * 12 : (18.5f - h) * 12;
            moon.el = -90;
        }
        sky_ms = now ? now : 1;
    }
    if (!air_ms || lap_since(now, air_ms) > 1000) {
        static lap_aircraft_t a[12];
        const int n = place_ok ? lap_aircraft(a, 12) : 0;
        ntrail = 0;
        for (int i = 0; i < n && ntrail < 8; i++) {
            if (a[i].range_km < 0 || !a[i].has_alt || a[i].alt_ft < 18000 || a[i].age_ms > 30000) continue;    /* lower ones leave none */
            const lap_sky_up_t up = { a[i].alt_ft * .3048f - place.alt, LAP_SKY_SEA, 0 };
            const float el = lap_sky_angle(&up, a[i].range_km * 1000, NULL);
            if (!(el >= 1)) continue;
            trail_t *q = &trail[ntrail++];
            q->az = a[i].bearing_deg; q->el = el;
            q->turn = a[i].has_track ? turned(a[i].track_deg - a[i].bearing_deg) : 90;      /* right of the line of sight, or left */
            q->len = clampf(a[i].has_speed ? a[i].speed_kt / 30.0f : 12, 6, 18);
        }
        air_ms = now ? now : 1;
    }
    if (!mesh_ms || lap_since(now, mesh_ms) > 500) {
        lap_mesh_self_t m;
        memset(&m, 0, sizeof(m));
        const bool on = lap_mesh_self(&m) && m.running;
        if (on && on_mesh && m.rx_packets > mesh_seen) { fall_ms = now ? now : 1; fall_id = m.rx_packets; }
        on_mesh = on;
        if (on) mesh_seen = m.rx_packets;
        mesh_ms = now ? now : 1;
    }
}

/* ----------------------------------------------------------- the picture */

static int horizon, ridge;                      /* the water's edge; where the sky ends */
static int night;                               /* 0 the old dusk .. 100 its darkest */
static float view_az, x_deg, y_deg;
static bool at(float az, float el, int *x, int *y)
{
    *x = (int)floorf(p.w * .57f + turned(az - view_az) * x_deg + .5f);
    *y = (int)floorf(ridge - el * y_deg + .5f);
    return *x >= -20 && *x < p.w + 20;
}
/* Where a disc of radius r stands. It is just gone behind the hills when it has
   set, clear of them at 6 degrees, and from there it has the rest of the sky. */
static int disc_y(float el, int r)
{
    if (el < 6) return (int)floorf(ridge + r + 1 - (el + .83f) * (2 * r + 1) / 6.83f + .5f);
    const float top = r + 3, low = ridge - r;
    return (int)(low - (low - top) * (sinf(el / DEG) - .1045f) / .8955f + .5f);
}
/* Toward the sun, at night toward the moon, else the side the sun passes. */
static void look_round(void)
{
    const float noon = place.lat < 0 ? 0 : 180;
    const float want = !place_ok || !clock_ok ? 180 : sun.el > -8 ? sun.az : moon.el > 0 ? moon.az : noon;
    static bool looked;
    if (!looked || !serial) { looked = true; view_az = want; }
    view_az = fmodf(view_az + turned(want - view_az) * .03f + 360, 360);
}

/* Random tracks for scenery: length and place go smoothly from one target to the next. */
enum { SEED = 13517 };
static int drift(uint32_t key, int age, int period)
{
    const uint32_t q = key * 68111u + SEED + (uint32_t)(age / period);
    const int a = (int)(lap_paint_hash(q) & 255) - 128, b = (int)(lap_paint_hash(q + 1) & 255) - 128;
    return a + (b - a) * (age % period) / period;
}
static int least(int a, int b) { return a < b ? a : b; }
static uint32_t dusk(uint32_t a, uint32_t b) { return lap_paint_fade(a, b, night, 100); }

static int hill(int l, int x)
{
    const int u = x + l * 37;
    int m = lap_paint_wave(2 * u + 84);
    m = (m < 0 ? -m : m) + lap_paint_wave(u * 5 + 19) / 3 + lap_paint_wave(u * 11) / 5 + (int)(lap_paint_hash((uint32_t)u) % 5);
    return least(horizon, horizon - (4 - l) * p.h / 23 - m / 7 + least(x, p.w - x) / 10);
}
static void pine(int x, int y, int size, uint16_t c)
{
    for (int i = 0; i < size; i++) {
        const int r = i > size - 3 ? 0 : (i * 15 / size + i % 4) / 4;
        lap_paint_row(&p, x - r, y - size + i, r * 2 + 1, c);
    }
}

static void draw_sun(int x, int y, int r)
{
    for (int i = -r; i <= r; i++) {
        int j = r;
        while (j * j + i * i > r * r) j--;
        if (i > 4 && i % 4 == 0) continue;
        lap_paint_row(&p, x - j, y + i, j * 2 + 1, lap_paint_mix(0xFFF7B0, 0xFF644F, i + r, 2 * r));
    }
}
/* As much of it lit, and on the side, as it is tonight. */
static void draw_moon(int cx, int cy, int r)
{
    const float da = (sun.az - moon.az) / DEG, es = sun.el / DEG, em = moon.el / DEG;
    float ux = sinf(da) * cosf(es), uy = -(cosf(em) * sinf(es) - sinf(em) * cosf(es) * cosf(da));
    const float ul = sqrtf(ux * ux + uy * uy);
    if (ul > 0) { ux /= ul; uy /= ul; }
    const uint16_t lit = lap_paint_mix(0x4E4370, 0xFFF9CE, night, 60), sea = lap_paint_mix(0x4E4370, 0xD8CFA8, night, 60);
    for (int y = -r; y <= r; y++) for (int x = -r; x <= r; x++) {
        if (x * x + y * y > r * r) continue;
        const float fx = x / (r + .3f), fy = y / (r + .3f), u = fx * ux + fy * uy, v = fx * uy - fy * ux;
        if (u >= (1 - 2 * moon.lit) * sqrtf(fmaxf(0, 1 - v * v))) lap_paint_dot(&p, cx + x, cy + y, (x * x + 3 * x + y * y + 2 * y) % 11 == 0 ? sea : lit);
        else lap_paint_veil(&p, cx + x, cy + y, lap_paint_ink(0x3C3E64), 2);
    }
}
static void draw_star(const lap_star_t *s, int i, int x, int y)
{
    const uint16_t c = lap_paint_ink(s->warm == 1 ? 0xFFD2A0 : s->warm == 2 ? 0xCFDDFF : 0xFFEFCE);
    int k = s->mag < 1.6f ? 8 : 6;
    if (drift((uint32_t)s->index + 50, t, 8 + i % 27) > (s->el < 20 ? 70 : 100)) k -= 3;      /* the air flickers more low down */
    lap_paint_veil(&p, x, y, c, k);
    if (s->mag >= 1.2f || night < 30) return;
    for (int j = -1; j <= 1; j += 2) { lap_paint_veil(&p, x + j, y, c, k * night / 200); lap_paint_veil(&p, x, y + j, c, k * night / 200); }
}

static int glade_x, glade;                      /* under what shines on the water, and how much */
static void sky(void)
{
    const uint32_t mid = dusk(0x90417D, 0x19264E);
    int x, y;
    lap_paint_band(&p, 0, horizon * 2 / 3, dusk(0x0B1236, 0x040C22), mid);
    lap_paint_band(&p, horizon * 2 / 3, horizon, mid, dusk(0xFF9959, 0x536295));
    /* The dust of small ones, only there for the dusk; the stars proper stand in it where they are. */
    for (int i = 0; i < p.w * p.h / 130; i++) {
        const uint32_t v = lap_paint_hash((uint32_t)i * 9u + SEED);
        if ((int)(v % 100) < 47 + night / 2)
            lap_paint_dot(&p, (int)(v % (uint32_t)p.w), (int)((v >> 12) % (uint32_t)(horizon * 2 / 3)), lap_paint_ink(drift((uint32_t)i, t, 8 + i % 27) > 60 ? 0xE6CDBE : 0xAF86AC));
    }
    /* The figures people see in them, as faint as chalk, in the dark only. */
    uint8_t a, b;
    for (int i = 0; night > 80 && nstar && lap_stars_line(i, &a, &b); i++) {
        const lap_star_t *s = NULL, *u = NULL;
        for (int k = 0; k < nstar; k++) { if (star[k].index == a) s = &star[k]; if (star[k].index == b) u = &star[k]; }
        int x1, y1;
        if (!s || !u || !at(s->az, s->el, &x, &y) || !at(u->az, u->el, &x1, &y1) || abs(x1 - x) > p.w / 2) continue;
        const int dx = x1 - x, dy = y1 - y, n = abs(dx) > abs(dy) ? abs(dx) : abs(dy);
        for (int k = 2; k < n - 1; k++) lap_paint_veil(&p, x + dx * k / n, y + dy * k / n, lap_paint_ink(0x6E82C8), 1);
    }
    for (int i = nstar - 1; i >= 0; i--) if (at(star[i].az, star[i].el, &x, &y)) draw_star(&star[i], i, x, y);

    const int small = least(p.w, p.h), r = small * 18 / 100;
    int bars = horizon * 2 / 3;                 /* the clouds lie where the sun is, or was */
    glade = 0;
    if (place_ok && clock_ok) {
        if (night > 15 && moon.el > -.8f) {
            const int mr = small * 8 / 104;
            at(moon.az, moon.el, &x, &y);
            draw_moon(x, y = disc_y(moon.el, mr), mr);
            if (night > 60) { glade = (int)((night - 60) * 2.5f * (.25f + .75f * moon.lit)); glade_x = x; }
        }
        if (sun.el > -.83f) {
            at(sun.az, sun.el, &x, &y);
            draw_sun(x, y = disc_y(sun.el, r), r);
            if (y + r / 3 < bars) bars = y + r / 3;
        }
        if (sun.el > -5) { at(sun.az, sun.el, &x, &y); glade_x = x; glade = (int)(100 * clampf((sun.el + 5) / 5, 0, 1)); }
    }
    for (int i = 0; i < 18; i++) {
        const uint32_t v = lap_paint_hash((uint32_t)i + SEED);
        const int way = p.w + 44, travel = t / (4 + i % 9) + (int)(v % (uint32_t)way);
        lap_paint_row(&p, travel % way - 44, bars + (int)(lap_paint_hash(v + (uint32_t)(travel / way)) % (uint32_t)(r * 2)) - r,
                      8 + (int)(v % 22) + drift((uint32_t)i, t, 40) / 20, lap_paint_mix(i & 1 ? 0xFF9578 : 0xCC5776, 0x303665, night, 100));
    }

    /* Aircraft: a streak, still in the sun up there when the lake no longer is. */
    for (int i = 0; i < ntrail; i++) if (at(trail[i].az, trail[i].el, &x, &y)) {
        const int dir = trail[i].turn >= 0 ? 1 : -1, n = (int)(trail[i].len * p.w / 104);
        const float slope = cosf(trail[i].turn / DEG) * .35f;               /* coming nearer it climbs the sky */
        for (int j = 0; j < n; j++) lap_paint_veil(&p, x - dir * j, y - (int)(slope * j), lap_paint_ink(dusk(0xFFC9A0, 0x5A6488)), 7 - 7 * j / n);
        lap_paint_dot(&p, x, y, lap_paint_ink(night > 60 ? 0xFF6050 : 0xFFF5C3));
    }
    if (fall_ms) {
        const uint32_t ms = lap_since(last_ms, fall_ms);
        if (ms > 1600) fall_ms = 0;
        else {
            const uint32_t v = lap_paint_hash(fall_id);
            const int k = (int)(ms * 100 / 1600), fx = (int)(v % (uint32_t)(p.w * 3 / 4)) + k / 2, fy = p.h / 10 + (int)((v >> 12) % (uint32_t)(horizon / 4)) + k / 4;
            for (int j = 0; j < 14; j++) lap_paint_dot(&p, fx - j, fy - j / 2, lap_paint_mix(0xFFFFCA, 0x733577, j, 14));
        }
    }
}

static void land(void)
{
    static const uint32_t PEAK[4] = { 0x723665, 0x482B60, 0x27234B, 0x151936 };
    for (int l = 0; l < 4; l++) {
        const uint16_t c = lap_paint_mix(PEAK[l], 0x060D21, night, 154);
        for (int x = 0; x < p.w; x++) {
            const int y = hill(l, x);
            for (int i = y; i <= horizon; i++) lap_paint_dot(&p, x, i, c);
            if (l == 3 && lap_paint_hash((uint32_t)x) % 4 == 1) pine(x, y + 2, 4 + (int)(lap_paint_hash((uint32_t)x + 31) % 8), c);
        }
    }
}
static void water(void)
{
    const uint32_t light = dusk(0xFFBD7D, 0xADCDE2);
    const int deep = p.h - horizon;
    for (int y = horizon + 1; y < p.h; y++) {
        const int d = y - horizon;
        lap_paint_row(&p, 0, y, p.w, lap_paint_mix(dusk(0x754578, 0x283965), 0x0A152E, d, deep));
        const int x = glade_x + drift((uint32_t)y * 7, t, 6 + y % 9) / 17 + drift((uint32_t)d, t, 34) / 17;
        const int n = (9 + drift((uint32_t)y, t, 7 + y % 17) / 13 + drift((uint32_t)y + 413, t, 19) / 28) * glade / 100;
        if (n > 0) lap_paint_row(&p, x - n / 2, y, n, lap_paint_mix(light, 0x503961, d, deep));
        for (int j = 0; j < p.w / 14; j++) {
            const uint32_t id = lap_paint_hash((uint32_t)(y * 159 + j));
            lap_paint_row(&p, (int)(id % (uint32_t)p.w) + drift(id, t, 11 + j) / 25, y, 4 + drift(id + 41, t, 15) / 31, lap_paint_ink(j & 1 ? 0x462C5D : 0x232042));
        }
    }
    for (int side = 0; side < 2; side++) {
        const int size = side ? p.w / 4 : p.w / 3;
        const uint16_t c = lap_paint_ink(0x090E20);
        for (int x = 0; x < size; x++) {
            const int xx = side ? p.w - 1 - x : x, y = horizon + 3 + (size - x) / 5 + side * 8;
            for (int j = y - (size - x) / 3; j <= y; j++) lap_paint_dot(&p, xx, j, c);
            if (lap_paint_hash((uint32_t)(x + side)) % 5 == 0) pine(xx, y - 1, 6 + (size - x) * 32 / size * (7 + (int)(lap_paint_hash((uint32_t)x) % 9)) / 16, c);
        }
    }
    /* Somebody is in, always. */
    const int a = p.w / 4, b = horizon;
    for (int y = -6; y < 1; y++) lap_paint_row(&p, a - 6, b + y, 14, lap_paint_ink(0x130F24));
    for (int y = 0; y < 6; y++) lap_paint_row(&p, a - y - 1, b - 12 + y, y * 2 + 4, lap_paint_ink(0x080D20));
    for (int j = 0; j < 3; j++) {
        lap_paint_row(&p, a - 4, b - 5 + j, 3, lap_paint_ink(0xFFAC59));
        lap_paint_row(&p, a + 2, b - 5 + j, 3, lap_paint_ink(0xFFDD74));
    }
    for (int j = 0; j < 6; j++) lap_paint_row(&p, a + drift((uint32_t)j + 599, t, 9 + j) / 31, b + 5 + j * 2, 1 + j % 4, lap_paint_ink(0xF38065));
}

/* ------------------------------------------------------------- the words */

/* A time of day from the offset the board's own clock has now. */
static void hour(char *out, size_t n, int64_t utc)
{
    int m = (int)((minute_now + (utc - unix_now + 30) / 60) % 1440);
    if (m < 0) m += 1440;
    if (!lap_day_metric()) snprintf(out, n, "%d:%02d%s", (m / 60 + 11) % 12 + 1, m % 60, m >= 720 ? "PM" : "AM");
    else snprintf(out, n, "%02d:%02d", m / 60, m % 60);
}
/* Dim, on the water, and seldom: what the sky is made of when it opens, then
   when the sun goes or comes, and that again every ten minutes. */
static void say(uint32_t now)
{
    int turn, k;
    char a[40] = "THE SKY OVER YOU NOW", b[40] = "BY THE CLOCK AND GPS", when[12];
    if (!lap_paint_note_due(lap_since(now, opened_ms), &turn, &k)) return;
    if (!clock_ok || !place_ok) snprintf(b, sizeof(b), !clock_ok ? "NO CLOCK YET" : "WAITS FOR A GPS PLACE");
    else if (turn) {
        const bool up = sun.el > -.83f;
        const int64_t next = up ? sets : rises;
        if (!next) return;
        hour(when, sizeof(when), next);
        const int m = (int)((next - unix_now) / 60);
        snprintf(a, sizeof(a), up ? "SUNSET %s" : "SUNRISE %s", when);
        if (m < 60) snprintf(b, sizeof(b), "IN %d MIN", m);
        else snprintf(b, sizeof(b), "IN %d H %02d", m / 60, m % 60);
    }
    const int wa = lap_paint_text_w(a), wb = lap_paint_text_w(b), wide = wa > wb ? wa : wb, side = glade_x > p.w / 2 ? 6 : p.w - 6 - wide;
    const int x = glade && wide < p.w * 2 / 3 ? side : -1;          /* beside the light on the water where there is room */
    lap_paint_note(&p, x, p.h - (p.h - horizon) * 3 / 10, k, a, b, 0xFFD9A8, 0xD08A9C);
}

/* --------------------------------------------------------------- the app */

static void enter(void)
{
    serial = 0; t = 0;
    last_ms = sky_ms = air_ms = mesh_ms = fall_ms = 0;
    opened_ms = lap_millis();
    on_mesh = false; ntrail = 0;
    place_load();
    lap_immersive(true);
    lap_keep_awake(true);
}
static void leave(void) { lap_keep_awake(false); lap_immersive(false); }
static void draw(void)
{
    const uint32_t now = lap_millis();
    if (!serial || lap_since(now, last_ms) >= 60) {
        last_ms = now;
        p = lap_paint_fit(px, (int)(sizeof(px) / sizeof(px[0])), 22500);
        look_up(now);
        look_round();
        night = (int)clampf((-sun.el - 3) * 10, 0, 100);
        horizon = p.h * 67 / 100;
        ridge = horizon;
        for (int x = p.w * 57 / 100 - 4, y; x < p.w * 57 / 100 + 5; x++) for (int l = 0; l < 4; l++) if ((y = hill(l, x)) < ridge) ridge = y;
        /* The night has more to see: a wider look round. */
        x_deg = p.w / ((p.w > p.h * 3 / 2 ? 130.0f : p.w * 5 > p.h * 4 ? 100.0f : 80.0f) * (1 + .45f * clampf((-sun.el - 8) / 8, 0, 1)));
        y_deg = ridge / 92.0f;
        t++;
        sky(); land(); water(); say(now);
        serial++;
    }
    lap_image(0, 0, lap_cols(), lap_rows(), px, p.w, p.h, serial);
}
static bool key(lap_key_t k, char c) { (void)k; (void)c; lap_exit(); return true; }
static bool touch(int x, int y) { (void)x; (void)y; lap_exit(); return true; }

LAP_SCREENSAVER();
LAP_APP(.id = "biome_afterglow", .name = "AFTERGLOW", .sub = "The sky over you now", .version = "2.0", .author = "LakeShark",
        .color = LAP_MAGENTA,
        .icon_art = { " *   .  * ", "   .   *  ", "   .--.   ", "--(    )--", "~~~~~~~~~~", " ~  ~~  ~ " },
        .enter = enter, .leave = leave, .draw = draw, .key = key, .touch = touch);
