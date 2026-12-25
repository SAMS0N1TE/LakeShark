/* SUN GARDEN: a thicket under a low canopy, and every flower in it is a node
   of the mesh.
   What makes it: a small round sun in green mist, broad shafts of light between
   trunks that fade away, leaves and hanging vines as a dark frame above, and
   from below a tangle of vines that climb, sink back and climb again and never
   leave a gap. That stays when nobody is about. A node heard within the hour
   makes one vine bloom: the colour says what it is, the size how well it comes
   in. After that the flower is a bud until the evening, then the vine is green
   like the others. A packet brings the sun up for a moment and light out of the
   flower that spoke last. No names are shown and nothing is sent. */
#include <stdio.h>
#include <string.h>
#include "lakeshark_app.h"
#include "lap_paint.h"

static uint16_t px[40000];
static lap_paint_t p;
static uint32_t serial, last_ms, opened_ms, poll_ms, packet_ms;
static int t;
static uint16_t back[40000];                    /* what never moves, painted once a shape */
static int back_w, back_h;

#define SEATS 24                                /* the vines of the thicket */
typedef struct {
    bool used;
    char id[17];
    uint8_t type, turn;
    float db;
    uint32_t heard_s, seen_ms;                  /* as told, and when it was */
    int tall, open;                             /* now, in percent of the way */
    int x, y;                                   /* the flower, this frame */
} vine_t;
static vine_t vine[SEATS];
static bool on, asked, polled;
static uint32_t packets, total;
static int last;                                /* the vine heard last, -1 none */

static int imin(int a, int b) { return a < b ? a : b; }
static int imax(int a, int b) { return a > b ? a : b; }
static int iabs(int a) { return a < 0 ? -a : a; }

static uint32_t since_heard(const vine_t *v, uint32_t now) { return v->heard_s + lap_since(now, v->seen_ms) / 1000; }
static void listen(uint32_t now)
{
    if (polled && lap_since(now, poll_ms) < 1000) return;
    polled = true; poll_ms = now;
    lap_mesh_self_t me;
    memset(&me, 0, sizeof(me));
    const bool was = on;
    asked = lap_mesh_self(&me);
    on = asked && me.running;
    static lap_mesh_node_t n[SEATS];
    const int count = on ? lap_mesh_nodes(n, SEATS) : 0;
    bool still[SEATS] = { false };
    last = -1;
    for (int i = 0; i < count; i++) {
        int s = -1;
        uint32_t h = 2166136261u;                            /* which way its flowers are turned */
        for (const char *c = n[i].id; *c; c++) h = (h ^ (uint8_t)*c) * 16777619u;
        for (int k = 0; k < SEATS; k++) if (vine[k].used && !strcmp(vine[k].id, n[i].id)) s = k;
        for (int k = 0; s < 0 && k < SEATS; k++) if (!vine[k].used) s = k;       /* a vine nobody has yet */
        if (s < 0) continue;
        vine_t *v = &vine[s];
        v->used = still[s] = true;
        snprintf(v->id, sizeof(v->id), "%.16s", n[i].id);
        v->type = n[i].type; v->db = n[i].rssi; v->heard_s = n[i].heard_s; v->seen_ms = now;
        v->turn = (uint8_t)(h >> 9);
        if (last < 0 || v->heard_s < vine[last].heard_s) last = s;
    }
    for (int k = 0; k < SEATS; k++) if (count && !still[k]) vine[k].used = false;      /* pushed off the list by newer ones */
    if (on && was && me.rx_packets > packets) {
        packet_ms = now ? now : 1;
        total += me.rx_packets - packets;
    }
    if (on) packets = me.rx_packets;
}

/* ----------------------------------------------------------- the picture */

static void leaf(int x, int y, int side, int len, uint16_t shade, uint16_t light)
{
    for (int k = 0; k < len; k++) {
        const int r = imin(2, imin(k, len - 1 - k)), a = x + side * k, b = y - k / 2;
        for (int j = -r; j <= r; j++) lap_paint_dot(&p, a, b + j, j < 0 ? light : shade);
        if (r == 2) lap_paint_dot(&p, a, b, light);
    }
}
/* By what the node is: a person's, a repeater, a room, a sensor. */
static const uint32_t PETAL[5] = { 0xFFF8C1, 0xFF96AB, 0xFFCF94, 0xFFD4E0, 0xFFAA8C };
static const uint32_t DEEP[5] = { 0xE8BC5B, 0xDB426B, 0xE17046, 0xD766AD, 0xF3624E };
static void blossom(int x, int y, int type, int turn, int size)
{
    const int k = type > 4 ? 0 : type;
    const uint16_t a = lap_paint_ink(PETAL[k]), b = lap_paint_ink(DEEP[k]);
    if (size < 1) return;
    if (size < 2) { lap_paint_disc(&p, x, y, 1, b); lap_paint_dot(&p, x, y - 1, a); return; }
    for (int i = 0; i < 5; i++) {
        const int u = x + lap_paint_wave(51 * i + turn * 13) * size / 62, v = y + lap_paint_wave(51 * i + 64 + turn * 13) * size / 66;
        lap_paint_disc(&p, u, v + 1, size - 1, b);
        lap_paint_disc(&p, u, v, size - 1, a);
        lap_paint_dot(&p, u, v - size + 1, lap_paint_ink(0xFFFEE2));
    }
    lap_paint_disc(&p, x, y, 2, lap_paint_ink(0xC2562C));
    lap_paint_disc(&p, x, y - 1, 1, lap_paint_ink(0xFFDF56));
    lap_paint_dot(&p, x, y - 2, lap_paint_ink(0xFFFFC5));
}
static void bud(int x, int y, int type)
{
    const int k = type > 4 ? 0 : type;
    lap_paint_disc(&p, x, y, 2, lap_paint_ink(0x2C9853));
    lap_paint_row(&p, x - 1, y - 2, 3, lap_paint_ink(DEEP[k]));
    lap_paint_dot(&p, x, y - 3, lap_paint_ink(PETAL[k]));
    lap_paint_dot(&p, x - 1, y, lap_paint_ink(0x91D957));
}

static int sun_x(void) { return p.w * 63 / 100 + lap_paint_wave(t / 3) / 11; }
static int sun_y(void) { return p.h / 5 + lap_paint_wave(t / 5) / 18; }
/* The scenery is laid out on the picture it was drawn for, 104 or 216 wide. */
static int place(uint32_t n) { const uint32_t w = p.w > 150 ? 216 : 104; return (int)(n % w) * p.w / (int)w; }
/* Mist, trunks and undergrowth: the same every frame. */
static void glade(void)
{
    const int sx = p.w * 63 / 100;
    lap_paint_band(&p, 0, p.h / 3, 0x306E75, 0xACE6B3);
    lap_paint_band(&p, p.h / 3, p.h, 0xACE6B3, 0x064D54);
    for (int i = 0; i < 12; i++) {
        const int u = place((uint32_t)i * 47 + 12);
        if (iabs(u - sx) < p.w / 7) continue;
        for (int y = 0; y < p.h; y++) lap_paint_row(&p, u + lap_paint_wave(y / 2 + 17 * i) / 14 + y / 16, y, 2 + i % 6, lap_paint_mix(0x397C76, 0x79BA94, y, p.h));
    }
    for (int i = 0; i < 130; i++) {
        const int x = place(lap_paint_hash((uint32_t)i + 551)), y = (int)(lap_paint_hash((uint32_t)i + 82) % (uint32_t)(p.h / 2)) + p.h / 2;
        lap_paint_disc(&p, x, y, 4 + (int)(lap_paint_hash((uint32_t)i + 366) % 12), lap_paint_mix(0x54987A, 0x0D5157, y - p.h / 2, p.h / 2));
    }
}
static void hangers(void)
{
    for (int i = 0; i < 18; i++) {
        const int x = place(lap_paint_hash((uint32_t)i + 19));
        if (iabs(x - p.w * 63 / 100) < p.w / 6) continue;
        const int n = p.h / 9 + (int)(lap_paint_hash((uint32_t)i + 21) % (uint32_t)(p.h / 3));
        for (int j = 0; j < n; j++) {
            const int xx = x + lap_paint_wave(j * 4 + t + 21 * i) / 24;
            lap_paint_dot(&p, xx, j, lap_paint_ink(0x347961));
            if (j % 6 == 0) leaf(xx, j, j % 12 ? 1 : -1, 4, lap_paint_ink(0x276E59), lap_paint_ink(0x4A9968));
        }
    }
}
/* A halo and shafts that come through the canopy, laid over the glade. */
static void light(int bright)
{
    static uint8_t ease[257];
    if (!ease[256]) for (int i = 0; i <= 256; i++) ease[i] = (uint8_t)(((uint32_t)(i * i * (768 - 2 * i)) * 255u + 8388608u) >> 24);
    /* x%, slope%, width, from%, to%, strength */
    static const int16_t PATH[7][6] = { { 21, -23, 6, 5, 60, 49 }, { 30, -18, 3, 8, 78, 30 }, { 58, -34, 9, 2, 80, 68 }, { 66, -29, 4, 6, 86, 55 },
                                        { 72, -17, 3, 4, 56, 22 }, { 82, 19, 7, 5, 75, 62 }, { 89, 26, 3, 1, 53, 45 } };
    static int shaft[256];
    const bool wide = p.w > p.h;
    const int sx = sun_x(), sy = sun_y(), glow = wide ? 38 : 50, w = imin(p.w, 256);
    for (int y = 0; y < p.h; y++) {
        memset(shaft, 0, sizeof(shaft));
        for (int j = 0; j < 7; j++) {
            const int16_t *a = PATH[j];
            const int top = a[3] * p.h / 100 + lap_paint_wave(t / 2 + j * 57) / 28, bottom = a[4] * p.h / 100, in = imax(12, p.h * (12 + (j * 3) % 8) / 100);
            int l = ease[imin(256, imax(0, (y - top) * 256 / in))];
            l = l * ease[imin(256, imax(0, (bottom - y) * 256 / imax(1, bottom - sy)))] / 255;
            if (!l) continue;
            const int b = l * (a[5] + bright + lap_paint_wave(t + j * 83) / 8) / 255;
            const int axis = a[0] * w * 16 / 100 + y * a[1] * (wide ? 28 : 16) / 100 + lap_paint_wave(t / 2 + 37 * j), radius = a[2] * (wide ? 24 : 16) + y * (j % 2 ? 1 : 2);
            for (int x = imax(0, (axis - radius) / 16); x <= imin(w - 1, (axis + radius) / 16); x++)
                shaft[x] += ease[imax(0, 256 - iabs(x * 16 - axis) * 256 / radius)] * b / 255;
        }
        uint16_t *q = &p.px[y * p.w];
        for (int x = 0; x < w; x++, q++) {
            const int d = (x - sx) * (x - sx) + (y - sy) * (y - sy), halo = ease[imax(0, 256 - d * 256 / (glow * glow))] * 61 / 255;
            const int f = imin(96, halo + shaft[x] * (110 - halo) / 110);
            if (f <= 0) continue;
            const int r = ((*q >> 11) * (100 - f) + 31 * f + 50) / 100, g = ((*q >> 5 & 63) * (100 - f) + 62 * f + 50) / 100, c = ((*q & 31) * (100 - f) + 21 * f + 50) / 100;
            *q = (uint16_t)(r << 11 | g << 5 | c);
        }
    }
    lap_paint_disc(&p, sx, sy, 10 + bright / 12, lap_paint_ink(0xFFEF9C));
    lap_paint_disc(&p, sx, sy, 8, lap_paint_ink(0xFFFED4));
}
static void canopy(void)
{
    for (int i = 0; i < 115; i++) {
        const int x = place(lap_paint_hash((uint32_t)i + 301)), lim = 3 + iabs(x - p.w * 63 / 100) / 4;
        const int y = (int)(lap_paint_hash((uint32_t)i + 216) % (uint32_t)lim) - 7, r = 4 + (int)(lap_paint_hash((uint32_t)i + 496) % 11);
        lap_paint_disc(&p, x, y + 3, r, lap_paint_ink(0x589954));
        lap_paint_disc(&p, x, y, r, lap_paint_ink(i % 2 ? 0x10514B : 0x17705A));
        lap_paint_disc(&p, x, y - 4, r, lap_paint_ink(0x0B393F));
        if (i % 4 == 0) leaf(x, y + r + 2, i % 3 ? -1 : 1, 7, lap_paint_ink(0x53A054), lap_paint_ink(0x9ACB66));
    }
}
static void ground(void)
{
    for (int i = 0; i < 90; i++) {
        const int x = (int)(lap_paint_hash((uint32_t)i + 112) % (uint32_t)p.w), y = p.h - 1 - (int)(lap_paint_hash((uint32_t)i + 887) % (uint32_t)(p.h / 9));
        lap_paint_disc(&p, x, y, 5 + (int)(lap_paint_hash((uint32_t)i + 996) % 10), lap_paint_ink(i % 2 ? 0x104544 : 0x0A353B));
    }
}
static void thicket(uint32_t now)
{
    for (int i = SEATS - 1; i >= 0; i--) {
        vine_t *v = &vine[i];
        const uint32_t s = since_heard(v, now);
        const bool blooms = v->used && s < 3600;
        const int index = i % 12, row = i / 12;
        const int root = 12 + (index * 7 + 1) % 12 * (p.w - 26) / 11 + row * 3;
        const int full = p.h * (24 + (int)(lap_paint_hash((uint32_t)i + 372) % 45) / 2 + iabs(root - p.w / 2) * 58 / p.w - row * 13) / 100;
        /* They climb and sink in turns; one that blooms stays up. */
        const int cycle = (t + 37 * i) % 440;
        int rise = imin(100, imin(cycle * 2, (440 - cycle) * 4));
        if (t < 100) rise = imin(rise, 21 + t * 2 + (int)(lap_paint_hash((uint32_t)i) % 40));
        if (blooms) rise = imax(rise, 80);
        v->tall = !serial ? rise : v->tall < rise ? imin(rise, v->tall + 2) : imax(rise, v->tall - 4);
        const int want = blooms ? v->tall : 0;
        v->open = v->open < want ? imin(want, v->open + 4) : imax(want, v->open - 4);
        const int n = imax(6, full * v->tall / 100);
        const uint16_t stem = lap_paint_ink(i % 2 ? 0x0A5141 : 0x115E4D), lit = lap_paint_ink(i % 3 ? 0x91D957 : 0xC2E76A), dark = lap_paint_ink(i % 3 ? 0x2C9853 : 0x289465);
        int x = root;
        for (int j = 0; j < n; j++) {
            const int y = p.h - 1 - j;
            x = root + lap_paint_wave(j * 4 + 57 * i) / 12 + lap_paint_wave(t * 2 + 13 * i + j) * j / (p.h * 11);
            lap_paint_row(&p, x - 1, y, 2, stem);
            lap_paint_dot(&p, x + 1, y, lit);
            if (j % 12 == 5 && j < n - 3) leaf(x, y, j % 24 == 5 ? -1 : 1, 5 + (i + j) % 5, dark, lit);
        }
        v->x = x; v->y = p.h - n;
        const int size = ((v->db > -90 ? 4 : 3) * v->open + 50) / 100;
        if (size) blossom(x, v->y, v->type, v->turn, size);
        else if (v->used && s < 6 * 3600 && !v->open) bud(x, v->y, v->type);
        else leaf(x, v->y + 2, i % 2 ? 1 : -1, 5, dark, lit);
    }
}
static void motes(int pulse)
{
    const uint16_t c = lap_paint_ink(0xFFF7AD);
    for (int i = 0; i < 50; i++)
        if (lap_paint_wave(t * 3 + 39 * i) > 0)
            lap_paint_dot(&p, (int)(lap_paint_hash((uint32_t)i + 99) % (uint32_t)p.w) + lap_paint_wave(t + 9 * i) / 12, p.h - 1 - (int)((lap_paint_hash((uint32_t)i) + (uint32_t)t / 2) % (uint32_t)p.h), c);
    if (pulse < 1 || last < 0 || !vine[last].used) return;
    for (int i = 0; i < 9; i++) {                            /* out of the flower that spoke */
        const int up = (100 - pulse) * (4 + i % 4) / 12;
        lap_paint_dot(&p, vine[last].x + lap_paint_wave(i * 28 + up * 2) * (4 + up / 5) / 64, vine[last].y - up, c);
    }
}
static void words(uint32_t now)
{
    int turn, k, n = 0;
    char a[40] = "EACH FLOWER A MESH NODE", b[40] = "HEARD WITHIN THE HOUR";
    if (!lap_paint_note_due(lap_since(now, opened_ms), &turn, &k)) return;
    for (int i = 0; i < SEATS; i++) n += vine[i].used && since_heard(&vine[i], now) < 3600;
    if (!on) snprintf(b, sizeof(b), "THE MESH IS OFF");
    else if (!n) snprintf(b, sizeof(b), "NOBODY HEARD NOW");
    else if (turn) { snprintf(a, sizeof(a), "%d IN BLOOM", n); snprintf(b, sizeof(b), "%u PACKET%s SINCE", (unsigned)total, total == 1 ? "" : "S"); }
    lap_paint_note(&p, -1, p.h * 30 / 100, k, a, b, 0x0B393F, 0x1B5F55);
}

/* --------------------------------------------------------------- the app */

static void enter(void)
{
    serial = 0; t = 0; last = -1; total = 0;
    last_ms = packet_ms = 0;
    polled = on = false;
    opened_ms = lap_millis();
    memset(vine, 0, sizeof(vine));
    back_w = 0;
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
        t++;
        listen(now);
        if (back_w != p.w || back_h != p.h) {
            glade();
            memcpy(back, px, (size_t)p.w * (size_t)p.h * 2);
            back_w = p.w; back_h = p.h;
        } else memcpy(px, back, (size_t)p.w * (size_t)p.h * 2);
        int pulse = 0;
        if (packet_ms) { const uint32_t ms = lap_since(now, packet_ms); if (ms < 2400) pulse = 100 - (int)ms / 24; else packet_ms = 0; }
        hangers(); light(lap_paint_wave(t * 2) / 10 + 7 + pulse / 4); canopy(); ground();
        thicket(now); motes(pulse); words(now);
        serial++;
    }
    lap_image(0, 0, lap_cols(), lap_rows(), px, p.w, p.h, serial);
}
static bool key(lap_key_t k, char c) { (void)k; (void)c; lap_exit(); return true; }
static bool touch(int x, int y) { (void)x; (void)y; lap_exit(); return true; }

LAP_SCREENSAVER();
LAP_APP(.id = "biome_garden", .name = "SUN GARDEN", .sub = "Every flower a mesh node", .version = "2.0", .author = "LakeShark",
        .color = LAP_GREEN,
        .icon_art = { "  \\|/  @  ", " --O-- \\@/", "  /|\\  |  ", " @  |  @  ", " |\\ | /|  ", "_|_\\|/_|__" },
        .enter = enter, .leave = leave, .draw = draw, .key = key, .touch = touch);
