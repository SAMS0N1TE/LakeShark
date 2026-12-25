#include "ls_coords.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif
#define RAD (M_PI / 180.0)

/* Transverse Mercator by Krueger's series in the third flattening, to the
   fourth order: well under a millimetre inside a zone. */
#define WGS_A 6378137.0
#define WGS_F (1.0 / 298.257223563)
#define K0    0.9996
typedef struct { double r, e, al[4], be[4]; } tm_t;
static void tm_const(tm_t *t)
{
    const double n = WGS_F / (2 - WGS_F), n2 = n * n, n3 = n2 * n, n4 = n3 * n;
    t->r = K0 * WGS_A / (1 + n) * (1 + n2 / 4 + n4 / 64);
    t->e = sqrt(WGS_F * (2 - WGS_F));
    t->al[0] = n / 2 - 2 * n2 / 3 + 5 * n3 / 16 + 41 * n4 / 180;
    t->al[1] = 13 * n2 / 48 - 3 * n3 / 5 + 557 * n4 / 1440;
    t->al[2] = 61 * n3 / 240 - 103 * n4 / 140;
    t->al[3] = 49561 * n4 / 161280;
    t->be[0] = n / 2 - 2 * n2 / 3 + 37 * n3 / 96 - n4 / 360;
    t->be[1] = n2 / 48 + n3 / 15 - 437 * n4 / 1440;
    t->be[2] = 17 * n3 / 480 - 37 * n4 / 840;
    t->be[3] = 4397 * n4 / 161280;
}

static const char BANDS[] = "CDEFGHJKLMNPQRSTUVWX";
static int band_of(double lat)
{
    const int i = (int)floor((lat + 80) / 8);
    return i < 0 ? 0 : i > 19 ? 19 : i;
}
static bool place_ok(double lat, double lon)
{
    return isfinite(lat) && isfinite(lon) && lat >= -90 && lat <= 90 && lon >= -180 && lon <= 180;
}

bool ls_utm_from(double lat, double lon, ls_utm_t *out)
{
    if (!out || !place_ok(lat, lon) || lat < -80 || lat > 84) return false;
    int zone = (int)floor((lon + 180) / 6) + 1;
    if (zone > 60) zone = 60;
    /* Norway's south west and Svalbard have wider zones. */
    if (lat >= 56 && lat < 64 && lon >= 3 && lon < 12) zone = 32;
    if (lat >= 72 && lon >= 0 && lon < 42) zone = lon < 9 ? 31 : lon < 21 ? 33 : lon < 33 ? 35 : 37;
    tm_t t;
    tm_const(&t);
    const double phi = lat * RAD, lam = (lon - (zone * 6 - 183)) * RAD, s = sin(phi);
    const double tau = sinh(atanh(s) - t.e * atanh(t.e * s));
    const double xi1 = atan2(tau, cos(lam)), eta1 = asinh(sin(lam) / hypot(tau, cos(lam)));
    double xi = xi1, eta = eta1;
    for (int j = 1; j <= 4; j++) {
        xi += t.al[j - 1] * sin(2 * j * xi1) * cosh(2 * j * eta1);
        eta += t.al[j - 1] * cos(2 * j * xi1) * sinh(2 * j * eta1);
    }
    out->zone = zone;
    out->band = BANDS[band_of(lat)];
    out->north = lat >= 0;
    out->easting = 500000 + t.r * eta;
    out->northing = t.r * xi + (lat < 0 ? 10000000 : 0);
    return true;
}

bool ls_utm_to(const ls_utm_t *u, double *lat, double *lon)
{
    if (!u || !lat || !lon || u->zone < 1 || u->zone > 60 || !isfinite(u->easting) || !isfinite(u->northing) ||
        u->easting < 0 || u->easting > 1000000 || u->northing < 0 || u->northing > 10000000) return false;
    tm_t t;
    tm_const(&t);
    const double xi = (u->northing - (u->north ? 0 : 10000000)) / t.r, eta = (u->easting - 500000) / t.r;
    double x1 = xi, e1 = eta;
    for (int j = 1; j <= 4; j++) {
        x1 -= t.be[j - 1] * sin(2 * j * xi) * cosh(2 * j * eta);
        e1 -= t.be[j - 1] * cos(2 * j * xi) * sinh(2 * j * eta);
    }
    const double tc = sin(x1) / hypot(sinh(e1), cos(x1));       /* tan of the conformal latitude */
    /* Back to the geographic one: a few steps of the fixed point settle it. */
    double s = tc / sqrt(1 + tc * tc);
    const double q = asinh(tc);
    for (int i = 0; i < 6; i++) s = tanh(q + t.e * atanh(t.e * s));
    *lat = asin(s) / RAD;
    *lon = u->zone * 6 - 183 + atan2(sinh(e1), cos(x1)) / RAD;
    return place_ok(*lat, *lon);
}

static const char ROWS[] = "ABCDEFGHJKLMNPQRSTUV";
static const char *const COLS[3] = { "ABCDEFGH", "JKLMNPQR", "STUVWXYZ" };

bool ls_mgrs_from(double lat, double lon, int digits, char *out, size_t cap)
{
    ls_utm_t u;
    if (!out || !cap || digits < 1 || digits > 5 || !ls_utm_from(lat, lon, &u)) return false;
    const int col = (int)(u.easting / 100000) - 1;
    const long nk = (long)(u.northing / 100000);
    if (col < 0 || col > 7) return false;
    long div = 1;
    for (int i = digits; i < 5; i++) div *= 10;
    const long e = (long)fmod(u.easting, 100000) / div, n = (long)fmod(u.northing, 100000) / div;
    return snprintf(out, cap, "%d%c%c%c%0*ld%0*ld", u.zone, u.band, COLS[(u.zone - 1) % 3][col],
                    ROWS[(nk + (u.zone % 2 ? 0 : 5)) % 20], digits, e, digits, n) < (int)cap;
}

bool ls_maidenhead_from(double lat, double lon, int pairs, char *out, size_t cap)
{
    if (!out || !place_ok(lat, lon) || pairs < 1 || pairs > 5 || cap < (size_t)pairs * 2 + 1) return false;
    /* The pole and the date line belong to the last square, not to one past it. */
    double x = lon + 180, y = lat + 90;
    if (x >= 360) x = 360 - 1e-9;
    if (y >= 180) y = 180 - 1e-9;
    x /= 20; y /= 10;
    for (int p = 0; p < pairs; p++) {
        const int base = p == 0 ? 18 : p & 1 ? 10 : 24;
        int i = (int)x, j = (int)y;
        if (i >= base) i = base - 1;
        if (j >= base) j = base - 1;
        out[p * 2] = (char)((p & 1 ? '0' : p ? 'a' : 'A') + i);
        out[p * 2 + 1] = (char)((p & 1 ? '0' : p ? 'a' : 'A') + j);
        const int next = p & 1 ? 24 : 10;
        x = (x - i) * next;
        y = (y - j) * next;
    }
    out[pairs * 2] = 0;
    return true;
}

static const char *const NAMES[LS_COORD_FORMATS] = { "DECIMAL", "DEG MIN", "DEG MIN SEC", "MGRS", "UTM", "LOCATOR" };
const char *ls_coord_name(ls_coord_fmt_t f) { return (unsigned)f < LS_COORD_FORMATS ? NAMES[f] : "?"; }

/* One axis in degrees and minutes, carried so 59.9999 never prints as 60. */
static void ddm(double v, const char *hemi, char *out, size_t n)
{
    const long t = lround(fabs(v) * 60000);
    snprintf(out, n, "%ld %02ld.%03ld %c", t / 60000, t / 1000 % 60, t % 1000, hemi[v < 0]);
}
static void dms(double v, const char *hemi, char *out, size_t n)
{
    const long t = lround(fabs(v) * 36000);
    snprintf(out, n, "%ld %02ld %02ld.%ld %c", t / 36000, t / 600 % 60, t / 10 % 60, t % 10, hemi[v < 0]);
}

bool ls_coord_pair(ls_coord_fmt_t f, double lat, double lon, char *a, size_t an, char *b, size_t bn)
{
    if (!a || !b || !an || !bn) return false;
    a[0] = b[0] = 0;
    if (!place_ok(lat, lon)) return false;
    char t[24];
    ls_utm_t u;
    switch (f) {
    case LS_COORD_DECIMAL:
        snprintf(a, an, "%.5f %c", fabs(lat), lat < 0 ? 'S' : 'N');
        snprintf(b, bn, "%.5f %c", fabs(lon), lon < 0 ? 'W' : 'E');
        return true;
    case LS_COORD_DDM: ddm(lat, "NS", a, an); ddm(lon, "EW", b, bn); return true;
    case LS_COORD_DMS: dms(lat, "NS", a, an); dms(lon, "EW", b, bn); return true;
    case LS_COORD_MGRS: {
        if (!ls_mgrs_from(lat, lon, 5, t, sizeof(t))) return false;
        const int z = (int)strlen(t) - 12;                      /* the zone's own digits */
        snprintf(a, an, "%.*s %.2s", z, t, t + z);
        snprintf(b, bn, "%.5s %.5s", t + z + 2, t + z + 7);
        return true;
    }
    case LS_COORD_UTM:
        if (!ls_utm_from(lat, lon, &u)) return false;
        snprintf(a, an, "%d%c %.0f", u.zone, u.band, u.easting);
        snprintf(b, bn, "%.0f", u.northing);
        return true;
    case LS_COORD_GRID:
        if (!ls_maidenhead_from(lat, lon, 5, t, sizeof(t))) return false;
        snprintf(a, an, "%.6s", t);
        snprintf(b, bn, "%.4s", t + 6);
        return true;
    default: return false;
    }
}

bool ls_coord_text(ls_coord_fmt_t f, double lat, double lon, char *out, size_t cap)
{
    if (!out || !cap) return false;
    out[0] = 0;
    if (f == LS_COORD_DECIMAL) {
        if (!place_ok(lat, lon)) return false;
        snprintf(out, cap, "%.5f, %.5f", lat, lon);
        return true;
    }
    char a[24], b[24];
    if (!ls_coord_pair(f, lat, lon, a, sizeof(a), b, sizeof(b))) return false;
    snprintf(out, cap, f == LS_COORD_GRID ? "%s%s" : "%s %s", a, b);
    return true;
}

/* ---- reading ---- */

static bool parse_grid(const char *t, int n, double *lat, double *lon)
{
    if (n < 4 || n > 10 || n & 1) return false;
    double x = 0, y = 0, sx = 20, sy = 10;
    for (int p = 0; p < n / 2; p++) {
        const int base = p == 0 ? 18 : p & 1 ? 10 : 24;
        const int i = t[p * 2] - (p & 1 ? '0' : 'A'), j = t[p * 2 + 1] - (p & 1 ? '0' : 'A');
        if (i < 0 || j < 0 || i >= base || j >= base) return false;
        if (p) { sx /= base; sy /= base; }
        x += i * sx;
        y += j * sy;
    }
    *lon = x + sx / 2 - 180;
    *lat = y + sy / 2 - 90;
    return true;
}

/* "19TBJ8572313912", blanks already out. */
static bool parse_mgrs(const char *t, double *lat, double *lon)
{
    int i = 0, zone = 0;
    while (isdigit((unsigned char)t[i]) && i < 2) zone = zone * 10 + t[i++] - '0';
    const char *band = i && t[i] ? strchr(BANDS, t[i]) : NULL;
    if (!band || zone < 1 || zone > 60 || !t[i + 1]) return false;
    const char *col = strchr(COLS[(zone - 1) % 3], t[i + 1]);
    const char *row = t[i + 2] ? strchr(ROWS, t[i + 2]) : NULL;
    const char *num = t + i + 3;
    if (!col || !row) return false;
    const int digits = (int)strlen(num);
    if (digits < 2 || digits > 10 || digits & 1 || strspn(num, "0123456789") != (size_t)digits) return false;
    long e = 0, n = 0, unit = 100000;
    for (int k = 0; k < digits / 2; k++) { e = e * 10 + num[k] - '0'; n = n * 10 + num[digits / 2 + k] - '0'; unit /= 10; }
    ls_utm_t u = { .zone = zone, .band = *band, .north = *band >= 'N' };
    u.easting = (double)(col - COLS[(zone - 1) % 3] + 1) * 100000 + e * unit + unit / 2.0;
    const int r = (int)((row - ROWS) + 20 - (zone % 2 ? 0 : 5)) % 20;
    /* The rows repeat every 2,000 km: the one whose latitude is in the band. */
    const double lo = (band - BANDS) * 8 - 80, hi = *band == 'X' ? 84 : lo + 8;
    for (int k = 0; k < 5; k++) {
        u.northing = k * 2000000.0 + r * 100000.0 + n * unit + unit / 2.0;
        double la, lo2;
        if (ls_utm_to(&u, &la, &lo2) && la >= lo - 0.02 && la < hi + 0.02) { *lat = la; *lon = lo2; return true; }
    }
    return false;
}

bool ls_coord_parse(const char *text, double *lat, double *lon)
{
    if (!text || !lat || !lon) return false;
    char up[64], tight[64];
    int n = 0, m = 0;
    for (const unsigned char *p = (const unsigned char *)text; *p && n < 63; p++) {
        /* a degree sign, primes and commas only separate */
        const char c = isalnum(*p) || *p == '.' || *p == '-' || *p == '+' ? (char)toupper(*p) : ' ';
        up[n++] = c;
        if (c != ' ') tight[m++] = c;
    }
    up[n] = tight[m] = 0;
    int letters = 0;
    for (int i = 0; i < m; i++) letters += isalpha((unsigned char)tight[i]) != 0;
    if (letters >= 2 && isalpha((unsigned char)tight[0]) && isalpha((unsigned char)tight[1]) &&
        isdigit((unsigned char)tight[2])) return parse_grid(tight, m, lat, lon);
    if (letters == 3 && isdigit((unsigned char)tight[0])) return parse_mgrs(tight, lat, lon);

    /* Numbers with their hemispheres, in the order they came. */
    double v[6];
    int nv = 0, end[2] = { 0, 0 }, nend = 0;
    char hemi[2] = { 0, 0 };
    for (char *p = up; *p;) {
        if (*p == ' ') { p++; continue; }
        if (isalpha((unsigned char)*p)) {
            if (nend == 2) return false;
            hemi[nend] = *p;
            end[nend++] = nv;
            p++;
            continue;
        }
        char *q;
        if (nv == 6) return false;
        v[nv++] = strtod(p, &q);
        if (q == p) return false;
        p = q;
    }
    /* "19T 285723 4813912" */
    if (letters == 1 && nv == 3 && v[1] >= 100000 && v[0] == floor(v[0]) && strchr(BANDS, hemi[0])) {
        const ls_utm_t u = { .zone = (int)v[0], .band = hemi[0], .north = hemi[0] >= 'N', .easting = v[1], .northing = v[2] };
        return ls_utm_to(&u, lat, lon);
    }
    if (letters && letters != 2) return false;
    if (nv < 2 || nv & 1) return false;
    /* A letter in front of its numbers, or behind them. */
    const bool front = letters == 2 && end[0] == 0;
    if (letters == 2 && (front ? end[1] != nv / 2 : end[0] != nv / 2 || end[1] != nv)) return false;
    double out[2];
    for (int k = 0; k < 2; k++) {
        const double *d = v + k * (nv / 2);
        double a = fabs(d[0]);
        for (int j = 1; j < nv / 2; j++) {
            if (d[j] < 0 || d[j] >= 60) return false;
            a += d[j] / (j == 1 ? 60 : 3600);
        }
        out[k] = d[0] < 0 || signbit(d[0]) ? -a : a;
        if (letters == 2) {
            if (d[0] < 0 || !strchr("NSEW", hemi[k])) return false;
            if (hemi[k] == 'S' || hemi[k] == 'W') out[k] = -a;
        }
    }
    bool swap = false;
    if (letters == 2) {
        const bool e0 = hemi[0] == 'E' || hemi[0] == 'W', e1 = hemi[1] == 'E' || hemi[1] == 'W';
        if (e0 == e1) return false;
        swap = e0;
    }
    const double la = out[swap], lo = out[!swap];
    if (!place_ok(la, lo)) return false;
    *lat = la;
    *lon = lo;
    return true;
}
