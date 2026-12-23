/* A walk for the GPS app, in the simulator only (LSSIM_GPS_WALK=seconds).

   Nothing here fills in a screen. It works out where a handful of real
   constellations would stand over Franklin, New Hampshire, writes the NMEA
   sentences a receiver would send from a person walking there, checksums and
   all, and hands them to the firmware's own parser. LSSIM_GPS_SEARCH does the
   same for a receiver that cannot see enough sky yet. LSSIM_TRACKS=dir also
   writes a few older walks there with the firmware's own GPX writer. */
#define ls_gps_get               board_gps_get
#define ls_gps_running           board_gps_running
#define ls_gps_start             board_gps_start
#define ls_gps_stop              board_gps_stop
#define ls_gps_app_demand        board_gps_app_demand
#define ls_gps_firmware_wanted   board_gps_firmware_wanted
#define ls_gps_factory_reset     board_gps_factory_reset
#define ls_gps_diagnostics       board_gps_diagnostics
#define ls_gps_print_sky         board_gps_print_sky
#define ls_gps_print_raw         board_gps_print_raw
#define ls_gps_scan_baud         board_gps_scan_baud
#define ls_gps_sys_name          board_gps_sys_name
#define ls_gps_antenna_name      board_gps_antenna_name
#define ls_gps_describe_sky      board_gps_describe_sky
/* The parser comes with the driver around it; there is no wire here. */
#include "driver/uart.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "ls_board_hw.h"
#include "ls_uart_claim.h"
#define uart_is_driver_installed(p)          ((void)(p), false)
#define uart_driver_install(...)             ESP_FAIL
#define uart_driver_delete(p)                ((void)(p), ESP_OK)
#define uart_param_config(p, c)              ((void)(p), (void)(c), ESP_FAIL)
#define uart_set_pin(...)                    ESP_FAIL
#define uart_set_baudrate(p, b)              ((void)(p), (void)(b), ESP_FAIL)
#define uart_flush_input(p)                  ((void)(p), ESP_OK)
#define uart_write_bytes(p, d, n)            ((void)(p), (void)(d), (int)(n))
#define uart_wait_tx_done(p, t)              ((void)(p), (void)(t), ESP_OK)
#define uart_read_bytes(p, d, n, t)          ((void)(p), (void)(d), (void)(n), (void)(t), 0)
#define ls_uart_claim_lock(...)              ESP_FAIL
#define ls_uart_claim_unlock(...)            ((void)0)
#define ls_board_hw_gps_wake(...)            ESP_OK
#define xTaskCreate(...)                     pdFALSE
#include "../../components/lakeshark/board/ls_gps.c"

#include <math.h>
#include <stdarg.h>
#include <time.h>
#include <sys/stat.h>
#include "ls_track.h"
#include "ls_tz.h"

void ls_scr_gps_sample(const ls_gps_state_t *g, uint32_t ms);

#define END_UTC 1797965122ll          /* 2026-12-22 18:45:22 UTC, a Tuesday */
static ls_gps_parser_t P;

typedef struct { double lat, lon, alt, mps, course; } spot_t;
/* A walk out of town, over a hill, round a pond and part of the way back,
   with two rests. `s` seconds since it began, `seed` picks another walk. */
static double pace(double s, int seed)
{
    const double t = fmod(s, 2700);
    if (t > 1500 && t < 1740) return 0;
    if (t > 700 && t < 760) return 0;
    return 1.25 + 0.3 * sin(s / 190 + seed) + 0.12 * sin(s / 23);
}
static void walk(spot_t *w, double s, int seed)
{
    const double way = 0.6 + seed * 1.9 + 1.5 * sin(s / 1450 + seed) + 0.75 * sin(s / 410 + seed * 2) + 0.35 * sin(s / 95);
    w->mps = pace(s, seed);
    w->course = fmod(way * 180 / M_PI + 720, 360);
    w->lat += w->mps * cos(way) / 111195;
    w->lon += w->mps * sin(way) / (111195 * cos(w->lat * M_PI / 180));
    w->alt = 128 + 46 * (1 - cos(s / 1300 + seed)) + 11 * sin(s / 330 + seed) + 3 * sin(s / 71);
}

static void say_at(int64_t us, const char *f, ...)
{
    char t[128], out[140];
    va_list v;
    va_start(v, f);
    vsnprintf(t, sizeof(t), f, v);
    va_end(v);
    unsigned c = 0;
    for (const char *p = t; *p; p++) c ^= (unsigned char)*p;
    const int n = snprintf(out, sizeof(out), "$%s*%02X", t, c);
    if (!ls_gps_feed_line(out, n, &P, us)) fprintf(stderr, "lssim: the parser refused %s\n", out);
}

/* Circles at the constellations' real heights, tilts and planes. */
static const struct { const char *talk; int sysid, first, planes, each; double km, tilt, hours; } SYS[] = {
    {"GP", 1, 1, 6, 5, 26560, 55, 11.967}, {"GL", 2, 65, 3, 8, 25510, 64.8, 11.26},
    {"GA", 3, 1, 3, 8, 29600, 56, 14.08}, {"GB", 4, 19, 3, 8, 27906, 55, 12.89},
};
typedef struct { int prn, el, az, snr; bool used; } sat_t;
static int sky(int k, int64_t utc, const spot_t *w, sat_t *out, bool poor)
{
    int n = 0;
    const double th = 2 * M_PI * fmod(utc / 86164.1, 1), la = w->lat * M_PI / 180, lo = w->lon * M_PI / 180;
    for (int p = 0; p < SYS[k].planes; p++) for (int i = 0; i < SYS[k].each; i++) {
        const double om = 2 * M_PI * p / SYS[k].planes + k * 0.4 - th, inc = SYS[k].tilt * M_PI / 180;
        const double u = 2 * M_PI * (i / (double)SYS[k].each + p * 0.13 + utc / (SYS[k].hours * 3600));
        const double x = SYS[k].km * (cos(u) * cos(om) - sin(u) * cos(inc) * sin(om));
        const double y = SYS[k].km * (cos(u) * sin(om) + sin(u) * cos(inc) * cos(om)), z = SYS[k].km * sin(u) * sin(inc);
        const double e = -sin(lo) * x + cos(lo) * y, nn = -sin(la) * cos(lo) * x - sin(la) * sin(lo) * y + cos(la) * z;
        const double up = cos(la) * cos(lo) * x + cos(la) * sin(lo) * y + sin(la) * z - 6371;
        const double el = atan2(up, sqrt(e * e + nn * nn)) * 180 / M_PI, az = fmod(atan2(e, nn) * 180 / M_PI + 360, 360);
        if (el < 4 || n >= 16) continue;
        const int prn = SYS[k].first + p * SYS[k].each + i;
        /* louder the higher it stands; trees to the north-west take ten off */
        double db = 24 + 22 * sin(el * M_PI / 180) + 3 * sin(prn * 2.7 + utc / 40.0);
        if (az > 280 && az < 340 && el < 40) db -= 11;
        if (poor) db -= el > 60 ? 12 : 26;
        const int snr = db < 12 ? 0 : (int)db;
        out[n++] = (sat_t){prn, (int)el, (int)az, snr, !poor && snr >= 27 && el > 9};
    }
    return n;
}
static void deg(double v, char *out, size_t n, bool lat)
{
    const double a = fabs(v);
    const int d = (int)a;
    snprintf(out, n, lat ? "%02d%08.5f,%c" : "%03d%08.5f,%c", d, (a - d) * 60, lat ? v < 0 ? 'S' : 'N' : v < 0 ? 'W' : 'E');
}
static void second(int64_t us, int64_t utc, const spot_t *w, bool poor)
{
    const time_t t = (time_t)utc;
    struct tm tm = *gmtime(&t);
    char la[24], lo[24];
    deg(w->lat, la, sizeof(la), true);
    deg(w->lon, lo, sizeof(lo), false);
    sat_t s[4][16];
    int n[4], used = 0;
    for (int k = 0; k < 4; k++) { n[k] = sky(k, utc, w, s[k], poor); for (int i = 0; i < n[k]; i++) used += s[k][i].used; }
    const double hdop = 0.62 + 6.0 / (used + 4);
    if (poor) {
        say_at(us, "GNGGA,,,,,,0,00,99.99,,,,,,");
        say_at(us, "GNRMC,%02d%02d%02d.00,V,,,,,,,%02d%02d%02d,,,N", tm.tm_hour, tm.tm_min, tm.tm_sec, tm.tm_mday, tm.tm_mon + 1, tm.tm_year % 100);
    } else {
        say_at(us, "GNGGA,%02d%02d%02d.00,%s,%s,1,%02d,%.1f,%.1f,M,-33.0,M,,", tm.tm_hour, tm.tm_min, tm.tm_sec, la, lo, used, hdop, w->alt);
        say_at(us, "GNRMC,%02d%02d%02d.00,A,%s,%s,%.2f,%.1f,%02d%02d%02d,,,A", tm.tm_hour, tm.tm_min, tm.tm_sec, la, lo, w->mps / 0.514444, w->course, tm.tm_mday, tm.tm_mon + 1, tm.tm_year % 100);
    }
    for (int k = 0; k < 4; k++) {
        char g[96];
        int at = snprintf(g, sizeof(g), "GNGSA,A,%d", poor ? 1 : 3), c = 0;
        for (int i = 0; i < n[k] && c < 12; i++) if (s[k][i].used) { at += snprintf(g + at, sizeof(g) - (size_t)at, ",%02d", s[k][i].prn); c++; }
        while (c++ < 12) at += snprintf(g + at, sizeof(g) - (size_t)at, ",");
        say_at(us, "%s,1.4,%.1f,1.1,%d", g, hdop, SYS[k].sysid);
    }
    for (int k = 0; k < 4; k++) {
        const int parts = (n[k] + 3) / 4;
        for (int p = 0; p < parts; p++) {
            char g[120];
            int at = snprintf(g, sizeof(g), "%sGSV,%d,%d,%02d", SYS[k].talk, parts, p + 1, n[k]);
            for (int i = p * 4; i < n[k] && i < p * 4 + 4; i++) {
                at += snprintf(g + at, sizeof(g) - (size_t)at, ",%02d,%02d,%03d,", s[k][i].prn, s[k][i].el, s[k][i].az);
                if (s[k][i].snr) at += snprintf(g + at, sizeof(g) - (size_t)at, "%02d", s[k][i].snr);
            }
            say_at(us, "%s", g);
        }
    }
    P.st.bytes += 1400;
}

static void old_tracks(const char *dir)
{
    static const struct { const char *name; int seed, secs, days, alt; } T[] = {
        {"Ridge loop", 3, 7600, 1, 90}, {"To the dam", 5, 2100, 4, 0}, {"Snow, long way round", 8, 11800, 6, 160},
        {"", 11, 1500, 9, 0}, {"Night fox hunt", 13, 5200, 13, 20}, {"Mill pond", 17, 2900, 20, 0}, {"Fire tower", 21, 9400, 31, 210},
        {"", 24, 900, 38, 0}, {"County line", 29, 6400, 52, 60},
    };
#ifdef _WIN32
    mkdir(dir);
#else
    mkdir(dir, 0755);
#endif
    for (int i = 0; i < (int)(sizeof(T) / sizeof(T[0])); i++) {
        char path[200], t[400];
        snprintf(path, sizeof(path), "%s/track-%02d.gpx", dir, 40 - i);
        FILE *f = fopen(path, "wb");
        if (!f) return;
        spot_t w = {43.4445 + 0.004 * i, -71.6473 - 0.003 * i, 0, 0, 0};
        fwrite(t, 1, (size_t)ls_track_gpx_header(t, sizeof(t), T[i].name[0] ? T[i].name : "LakeShark track"), f);
        fwrite(t, 1, (size_t)ls_track_gpx_trk_open(t, sizeof(t), T[i].name[0] ? T[i].name : "track"), f);
        const int64_t from = END_UTC - T[i].days * 86400ll - (i * 4127) % 20000;
        for (int s = 0; s < T[i].secs; s++) {
            walk(&w, s, T[i].seed);
            if (s % 10) continue;
            const ls_track_pt_t p = {.t = (uint32_t)(from + s), .lat_e7 = (int32_t)lround(w.lat * 1e7), .lon_e7 = (int32_t)lround(w.lon * 1e7),
                                     .alt_m = (int16_t)(w.alt + T[i].alt * (1 - cos(s * 6.28 / T[i].secs)) / 2), .sats = 11, .flags = LS_TRACK_F_EPOCH};
            fwrite(t, 1, (size_t)ls_track_gpx_point(t, sizeof(t), &p), f);
        }
        fwrite(t, 1, (size_t)ls_track_gpx_trk_close(t, sizeof(t)), f);
        fwrite(t, 1, (size_t)ls_track_gpx_footer(t, sizeof(t)), f);
        fclose(f);
    }
}

/* The fixture's position, taken over while the walk is on. */
bool lssim_gps_walk(ls_gps_state_t *out)
{
    static int on = -1;
    static bool poor;
    static int64_t next;
    static int64_t utc;
    static double s;
    static spot_t w = {43.4445, -71.6473, 130, 0, 0};
    if (on < 0) {
        const char *e = getenv("LSSIM_GPS_WALK"), *q = getenv("LSSIM_GPS_SEARCH"), *d = getenv("LSSIM_TRACKS");
        const int secs = q ? atoi(q) : e ? atoi(e) : 0;
        on = secs > 0;
        poor = q != NULL;
        if (d && *d) old_tracks(d);
        if (on) {
            ls_tz_apply();                  /* LSSIM_TZ_POS */
            next = esp_timer_get_time() + 1000000;      /* the board has been on that long */
            ls_shim_time_advance((secs + 1) * 1000000ll);
            utc = END_UTC - secs;
            P.st.start_us = next;
        }
    }
    if (!on) return false;
    while (next <= esp_timer_get_time()) {
        walk(&w, s, 1);
        second(next, utc, &w, poor);
        static ls_gps_state_t seen;
        seen = P.st;
        ls_gps_expire(&seen, next, true);
        ls_scr_gps_sample(&seen, (uint32_t)(next / 1000));
        next += 1000000;
        utc++;
        s++;
    }
    *out = P.st;
    ls_gps_expire(out, esp_timer_get_time(), true);
    return true;
}
bool lssim_gps_recording(void) { return getenv("LSSIM_GPS_REC") != NULL; }
