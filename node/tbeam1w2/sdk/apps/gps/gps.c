/* GPS: the receiver's own view, from its lines (napp_nmea).
 *
 *   SKY   north up: the horizon and the 45 degree ring, every satellite in
 *         view where it is (a lit square is used in the fix, an open one is
 *         only heard), and a bar per satellite on the right for its signal
 *         (C/N0, dB-Hz). Satellites move on the plot only when the receiver
 *         says they moved.
 *   DATA  position, altitude, speed, course, satellites used / in view,
 *         HDOP / PDOP, UTC, and how old the last line is.
 *
 * Keys: LEFT / RIGHT switch the view. Console: app do (one GS line per
 * satellite, then the fix). */
#include "napp.h"

/* ------------------------------------------------------------ satellites */
#define SATS 40
typedef struct { char sys; uint8_t prn, el, snr; uint16_t az; bool used; uint32_t seen; } sat_t;
static sat_t sat[SATS];             /* written on the GPS task, under mx */
static uint8_t used_prn[4][12];     /* the last GSA's list per system (GP, GL, BD, GA) */
static float pdop, vdop;
static uint32_t lines, last_line_ms;
static void *mx;

static int sys_ix(char s) { return s == 'P' ? 0 : s == 'L' ? 1 : s == 'B' ? 2 : 3; }
static char talker_sys(const char *l)
{
    /* $GPGSV GPS, $GLGSV GLONASS, $BDGSV / $GBGSV BeiDou, $GAGSV Galileo */
    if(l[1] == 'B' || l[2] == 'B') return 'B';
    if(l[2] == 'L') return 'L';
    if(l[2] == 'A') return 'A';
    return 'P';
}
static bool sum_ok(const char *s)
{
    if(s[0] != '$') return false;
    uint8_t c = 0;
    const char *p = s + 1;
    for(; *p && *p != '*'; p++) c ^= (uint8_t)*p;
    if(*p != '*') return false;
    return strtoul(p + 1, NULL, 16) == c;
}
static int split(char *s, char **f, int max)
{
    int n = 0;
    f[n++] = s;
    for(; *s && n < max; s++) if(*s == ',' || *s == '*') { *s = 0; f[n++] = s + 1; }
    return n;
}
static sat_t *slot(char sys, uint8_t prn)
{
    sat_t *free_s = NULL, *oldest = &sat[0];
    for(int i = 0; i < SATS; i++) {
        if(sat[i].prn == prn && sat[i].sys == sys) return &sat[i];
        if(!sat[i].prn && !free_s) free_s = &sat[i];
        if(sat[i].seen < oldest->seen) oldest = &sat[i];
    }
    return free_s ? free_s : oldest;
}
static bool is_used(char sys, uint8_t prn)
{
    const uint8_t *u = used_prn[sys_ix(sys)];
    for(int i = 0; i < 12; i++) if(u[i] && u[i] == prn) return true;
    return false;
}

static void nmea(const char *line)
{
    if(!sum_ok(line)) return;
    char b[100];
    snprintf(b, sizeof(b), "%s", line);
    char *f[24];
    const int n = split(b, f, 24);
    const uint32_t now = napp_ms();
    napp_mutex_take(mx);
    lines++;
    last_line_ms = now;
    if(n >= 4 && !strcmp(f[0] + 3, "GSV")) {
        const char sys = talker_sys(f[0]);
        for(int k = 4; k + 3 < n; k += 4) {
            const int prn = atoi(f[k]);
            if(prn <= 0 || prn > 255) continue;
            sat_t *s = slot(sys, (uint8_t)prn);
            if(s->prn != prn || s->sys != sys) memset(s, 0, sizeof(*s));
            s->sys = sys; s->prn = (uint8_t)prn;
            s->el = (uint8_t)atoi(f[k + 1]);
            s->az = (uint16_t)atoi(f[k + 2]);
            s->snr = (uint8_t)atoi(f[k + 3]);
            s->used = is_used(sys, s->prn);
            s->seen = now;
        }
    } else if(n >= 18 && !strcmp(f[0] + 3, "GSA")) {
        /* $GNGSA,A,3,p1..p12,pdop,hdop,vdop[,system id] */
        char sys = talker_sys(f[0]);
        if(n >= 19 && f[18][0]) { const int id = atoi(f[18]); sys = id == 2 ? 'L' : id == 3 ? 'A' : id == 4 ? 'B' : 'P'; }
        uint8_t *u = used_prn[sys_ix(sys)];
        for(int i = 0; i < 12; i++) u[i] = (uint8_t)atoi(f[3 + i]);
        pdop = (float)atof(f[15]);
        vdop = (float)atof(f[17]);
        for(int i = 0; i < SATS; i++) if(sat[i].prn && sat[i].sys == sys) sat[i].used = is_used(sys, sat[i].prn);
    }
    napp_mutex_give(mx);
}

/* a copy for drawing: satellites heard in the last 10 s, used first, then loudest */
static int snapshot(sat_t *out, uint32_t now)
{
    int n = 0;
    napp_mutex_take(mx);
    for(int i = 0; i < SATS; i++) if(sat[i].prn && now - sat[i].seen < 10000) out[n++] = sat[i];
    napp_mutex_give(mx);
    for(int i = 1; i < n; i++)
        for(int j = i; j > 0; j--) {
            const sat_t *a = &out[j - 1], *b = &out[j];
            const int ka = a->used * 1000 + a->snr, kb = b->used * 1000 + b->snr;
            if(kb <= ka) break;
            const sat_t t = out[j]; out[j] = out[j - 1]; out[j - 1] = t;
        }
    return n;
}

/* ------------------------------------------------------------ views */
enum { V_SKY, V_DATA };
static int view = V_SKY;

/* sin/cos of whole degrees, from the exported libm */
static void azel_xy(int cx, int cy, int r, int az, int el, int *x, int *y)
{
    const double rr = (double)r * (90 - (el > 90 ? 90 : el)) / 90.0;
    const double a = az * 3.14159265358979 / 180.0;
    *x = cx + (int)lround(rr * sin(a));
    *y = cy - (int)lround(rr * cos(a));
}

static void draw_sky(uint32_t now)
{
    clear();
    sat_t s[SATS];
    const int n = snapshot(s, now);
    napp_gps_t g;
    napp_gps_info(&g);
    /* the sky: 25 px round, the 45 degree ring, N at the top */
    const int cx = 28, cy = 29, R = 25;
    circle(cx, cy, R, true);
    circle(cx, cy, R / 2, true);
    hline(cx - 2, cx + 2, cy, true);
    vline(cx, cy - 2, cy + 2, true);
    fill(cx - 3, 0, cx + 3, 7, false);
    small(cx - 1, 1, "N", true);
    int used = 0;
    for(int i = n - 1; i >= 0; i--) {   /* loudest last, on top */
        int x, y;
        azel_xy(cx, cy, R, s[i].az, s[i].el, &x, &y);
        if(s[i].used) { fill(x - 2, y - 2, x + 2, y + 2, true); used++; }
        else { fill(x - 2, y - 2, x + 2, y + 2, false); rframe(x - 2, y - 2, x + 2, y + 2, true); }
    }
    /* signal bars, one per satellite, used ones solid, 0..50 dB-Hz */
    const int bx = 62, base = 54, top = 12;
    int shown = n > 16 ? 16 : n;
    for(int i = 0; i < shown; i++) {
        const int x = bx + i * 4;
        const int snr = s[i].snr > 50 ? 50 : s[i].snr;
        const int h = snr * (base - top) / 50;
        if(h < 1) continue;   /* heard, no signal figure: the baseline only */
        if(s[i].used) fill(x, base - h, x + 2, base, true);
        else { rframe(x, base - h, x + 2, base, true); }
    }
    hline(bx - 1, 127, base + 1, true);
    char t[24], b[40];
    snprintf(t, sizeof(t), "%d/%d", used ? used : g.sats, n);
    small(127 - small_w(t), 3, t, true);
    small(bx, 3, g.fix ? "FIX" : "NO FIX", true);
    if(!n) {
        small(bx, 26, "NO SATELLITES", true);
        small(bx, 34, "HEARD YET", true);
    }
    napp_time_t T;
    if(napp_utc(&T)) snprintf(b, sizeof(b), "%02u:%02u:%02u UTC  HDOP %.1f", T.hour, T.min, T.sec, (double)g.hdop);
    else snprintf(b, sizeof(b), "NO TIME  HDOP %.1f", (double)g.hdop);
    strip(b, NULL);
}

static void draw_data(uint32_t now)
{
    clear();
    napp_gps_t g;
    napp_gps_info(&g);
    char b[40], a[12];
    header("GPS", g.fix ? "FIX" : "NO FIX");
    if(g.fix) {
        snprintf(b, sizeof(b), "%9.5f %c", g.lat < 0 ? -g.lat : g.lat, g.lat < 0 ? 'S' : 'N');
        text(0, 11, b, false);
        snprintf(b, sizeof(b), "%9.5f %c", g.lon < 0 ? -g.lon : g.lon, g.lon < 0 ? 'W' : 'E');
        text(0, 20, b, false);
        if(g.metric) snprintf(b, sizeof(b), "ALT %.0f M  %.1f KM/H  %03.0f", (double)g.alt, (double)g.kmh, (double)g.course);
        else snprintf(b, sizeof(b), "ALT %.0f FT  %.1f MPH  %03.0f", (double)g.alt * 3.28084, (double)g.kmh * 0.621371, (double)g.course);
        small(0, 30, b, true);
    } else {
        text(0, 11, "no fix yet", false);
        small(0, 22, "THE RECEIVER NEEDS OPEN SKY", true);
    }
    napp_mutex_take(mx);
    const float pd = pdop;
    const uint32_t ll = last_line_ms, nl = lines;
    napp_mutex_give(mx);
    snprintf(b, sizeof(b), "SATS %u USED  %u HEARD", g.sats, g.view);
    small(0, 38, b, true);
    snprintf(b, sizeof(b), "HDOP %.1f  PDOP %.1f  PPS %s", (double)g.hdop, (double)pd, g.pps ? "ON" : "NONE");
    small(0, 46, b, true);
    napp_time_t T;
    age_str(a, sizeof(a), ll ? now - ll : 0);
    if(napp_utc(&T)) snprintf(b, sizeof(b), "%04u-%02u-%02u %02u:%02u:%02u", T.year, T.mon, T.day, T.hour, T.min, T.sec);
    else snprintf(b, sizeof(b), "NO TIME");
    char tag[16];
    snprintf(tag, sizeof(tag), "%lu L", (unsigned long)nl);
    strip(b, ll ? a : tag);
}

/* ------------------------------------------------------------ the app */
static void draw(uint32_t now) { if(view == V_DATA) draw_data(now); else draw_sky(now); }
static bool key(int k, uint32_t now)
{
    (void)now;
    if(k == UI_LEFT || k == UI_RIGHT) { view = view == V_SKY ? V_DATA : V_SKY; return true; }
    return false;
}
static int cmd(int argc, char **argv)
{
    (void)argc; (void)argv;
    sat_t s[SATS];
    const int n = snapshot(s, napp_ms());
    for(int i = 0; i < n; i++)
        node_emit("GS %c%u el=%u az=%u snr=%u%s", s[i].sys, s[i].prn, s[i].el, s[i].az, s[i].snr, s[i].used ? " used" : "");
    napp_gps_t g;
    napp_gps_info(&g);
    node_emit("GS fix=%d used=%u heard=%d lines=%lu pdop=%.1f hdop=%.1f", g.fix, g.sats, n, (unsigned long)lines, (double)pdop, (double)g.hdop);
    return 0;
}
static void close_app(void) { napp_nmea(NULL); }

static const napp_t APP = {NAPP_API, "GPS", draw, key, NULL, NULL, cmd, close_app};

int napp_main(int argc, char **argv)
{
    (void)argc; (void)argv;
    mx = napp_mutex_new();
    napp_nmea(nmea);
    napp_register(&APP);
    return 0;
}
