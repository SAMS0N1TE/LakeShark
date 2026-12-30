/* SPDX-License-Identifier: MIT. See lap_sgp4.LICENSE.
 * Original near-Earth implementation of the SGP4 equations.
 * Model credit: Hoots and Roehrich, Spacetrack Report No. 3 (1980);
 * corrections, conventions and verification: Vallado, Crawford, Hujsak
 * and Kelso, Revisiting Spacetrack Report #3, AIAA 2006-6753.
 */
#include "lap_sgp4.h"

#include <math.h>
#include <string.h>

#define PI 3.14159265358979323846
#define TAU (2.0 * PI)
#define DEG (PI / 180.0)
#define RE 6378.135
#define XKE 0.0743669161331734132
#define J2 0.001082616
#define J3 (-0.00000253881)
#define J4 (-0.00000165597)
#define J3J2 (J3 / J2)

static double sq(double x) { return x * x; }
static double cube(double x) { return x * x * x; }
static double wrap(double x) { return x - TAU * floor(x / TAU); }

/* The LAP ABI has single-precision trig. Keep propagation in double, with
   quadrant reduction and polynomials on [-pi/4, pi/4]. */
static void trig(double angle, double *s, double *c)
{
    angle = wrap(angle);
    const int quadrant = (int)(angle / (PI / 2) + 0.5);
    const double x = angle - quadrant * (PI / 2), z = x * x;
    const double sin_x = x * (1 + z * (-1.0/6 + z * (1.0/120 + z *
        (-1.0/5040 + z * (1.0/362880 + z * (-1.0/39916800 + z / 6227020800.0))))));
    const double cos_x = 1 + z * (-1.0/2 + z * (1.0/24 + z *
        (-1.0/720 + z * (1.0/40320 + z * (-1.0/3628800 + z / 479001600.0)))));
    switch (quadrant & 3) {
    case 0: *s = sin_x; *c = cos_x; break;
    case 1: *s = cos_x; *c = -sin_x; break;
    case 2: *s = -sin_x; *c = -cos_x; break;
    default: *s = -cos_x; *c = sin_x; break;
    }
}

static double angle_of(double y, double x)
{
    const double ax = fabs(x), ay = fabs(y);
    if (ax == 0 && ay == 0) return 0;
    double ratio = (ay > ax ? ax / ay : ay / ax), base = 0;
    if (ratio > 0.41421356237309505) {
        ratio = (ratio - 1) / (ratio + 1);
        base = PI / 4;
    }
    const double z = -ratio * ratio;
    double a = 1.0 / 29;
    for (int k = 27; k > 1; k -= 2) a = 1.0 / k + z * a;
    a = base + ratio * (1 + z * a);
    if (ay > ax) a = PI / 2 - a;
    if (x < 0) a = PI - a;
    return y < 0 ? -a : a;
}

/* Only used on XKE / mean motion, near unity in the supported domain. */
static double two_thirds(double x)
{
    double root = 1;
    for (int k = 0; k < 9; ++k) root = (2 * root + x / sq(root)) / 3;
    return sq(root);
}

static bool digit(char c) { return c >= '0' && c <= '9'; }
static bool upper(char c) { return c >= 'A' && c <= 'Z'; }

static bool digits(const char *s, int n, int *out)
{
    int value = 0;
    for (int i = 0; i < n; ++i) {
        if (!digit(s[i])) return false;
        value = 10 * value + s[i] - '0';
    }
    *out = value;
    return true;
}

/* A fixed decimal point and decimal digits. Only leading columns can be blank. */
static bool decimal(const char *s, int whole, int frac, double *out)
{
    int value = 0, tail;
    if (s[whole] != '.' || !digits(s + whole + 1, frac, &tail)) return false;
    int i = 0;
    while (i + 1 < whole && s[i] == ' ') ++i;
    if (!digits(s + i, whole - i, &value)) return false;
    double scale = 1;
    for (i = 0; i < frac; ++i) scale *= 0.1;
    *out = value + tail * scale;
    return true;
}

static bool sign_column(char c) { return c == ' ' || c == '+' || c == '-'; }

static bool packed_exp(const char *s, double *out)
{
    int mantissa, exponent;
    if (!sign_column(s[0]) || !digits(s + 1, 5, &mantissa) ||
        (s[6] != '+' && s[6] != '-') || !digits(s + 7, 1, &exponent)) return false;
    double scale = 0.00001;
    for (int i = 0; i < exponent; ++i) scale *= s[6] == '-' ? 0.1 : 10;
    *out = (s[0] == '-' ? -mantissa : mantissa) * scale;
    return true;
}

static bool line_shape(const char *s, char number)
{
    if (!s) return false;
    for (int i = 0; i < 69; ++i) if (s[i] < ' ' || s[i] > '~') return false;
    return (s[69] == 0 || (s[69] == '\r' && s[70] == 0)) &&
        s[0] == number && s[1] == ' ' && digit(s[68]);
}

static bool checksum(const char *s)
{
    int sum = 0;
    for (int i = 0; i < 68; ++i) sum += digit(s[i]) ? s[i] - '0' : s[i] == '-';
    return sum % 10 == s[68] - '0';
}

static bool leap(int year) { return year % 4 == 0 && (year % 100 != 0 || year % 400 == 0); }

static lap_sgp4_result_t read_elements(lap_sgp4_t *m, const char *a, const char *b)
{
    if (!line_shape(a, '1') || !line_shape(b, '2')) return LAP_SGP4_FORMAT;
    if (!checksum(a) || !checksum(b)) return LAP_SGP4_CHECKSUM;
    if (memcmp(a + 2, b + 2, 5) != 0) return LAP_SGP4_CATALOG;
    if (!((upper(a[2]) && a[2] != 'I' && a[2] != 'O') || digit(a[2]) || a[2] == ' '))
        return LAP_SGP4_FORMAT;
    for (int i = 3; i < 7; ++i) {
        if (digit(a[i])) continue;
        if (a[i] != ' ' || a[i - 1] != ' ' || i == 6) return LAP_SGP4_FORMAT;
    }
    if (!upper(a[7]) || a[8] != ' ' || a[17] != ' ' || a[32] != ' ' || a[43] != ' ' ||
        a[52] != ' ' || a[61] != ' ' || a[63] != ' ' || b[7] != ' ' || b[16] != ' ' ||
        b[25] != ' ' || b[33] != ' ' || b[42] != ' ' || b[51] != ' ') return LAP_SGP4_FORMAT;

    double day, revs, unused;
    int year, ecc, ndot;
    if (!digits(a + 18, 2, &year) || !decimal(a + 20, 3, 8, &day) ||
        !digit(a[20]) || !digit(a[21]) || !sign_column(a[33]) || a[34] != '.' ||
        !digits(a + 35, 8, &ndot) || !packed_exp(a + 44, &unused) ||
        !packed_exp(a + 53, &m->bstar) || !digit(a[62]) ||
        !decimal(b + 8, 3, 4, &m->i) || !decimal(b + 17, 3, 4, &m->node) ||
        !digits(b + 26, 7, &ecc) || !decimal(b + 34, 3, 4, &m->arg) ||
        !decimal(b + 43, 3, 4, &m->mean) || !decimal(b + 52, 2, 8, &revs))
        return LAP_SGP4_FORMAT;
    if (a[62] != '0' && a[62] != '2') return LAP_SGP4_EPHEMERIS;
    year += year < 57 ? 2000 : 1900;
    if (day < 1 || day >= 366 + leap(year) || m->i > 180 || m->node > 360 ||
        m->arg > 360 || m->mean > 360 || revs <= 0 || revs > 20) return LAP_SGP4_RANGE;
    if (revs < 6) return LAP_SGP4_DEEP_SPACE; /* below the boundary even after un-Kozai */

    int days = 0;
    for (int y = 1970; y < year; ++y) days += 365 + leap(y);
    for (int y = year; y < 1970; ++y) days -= 365 + leap(y);
    m->epoch = (days + day - 1) * 86400;
    memcpy(m->catalog, a + 2, 5);
    m->i *= DEG;
    m->node *= DEG;
    m->arg *= DEG;
    m->mean *= DEG;
    m->e = ecc * 1e-7;
    m->n = revs * TAU / 1440;
    return LAP_SGP4_OK;
}

/* Release the coefficient calculation's stack frame before the epoch
   propagation. Both use software double arithmetic on the P4. */
#if defined(__GNUC__)
__attribute__((noinline))
#endif
static lap_sgp4_result_t coefficients(lap_sgp4_t *m)
{
    /* Recover the un-Kozai mean motion before picking the SGP4 branch. */
    trig(m->i, &m->sin_i, &m->cos_i);
    const double cos2 = sq(m->cos_i), con41 = 3 * cos2 - 1;
    const double e2 = sq(m->e), beta2 = 1 - e2, beta = sqrt(beta2);
    const double ak = two_thirds(XKE / m->n);
    const double d1 = 0.75 * J2 * con41 / (beta * beta2);
    double d = d1 / sq(ak);
    const double adel = ak * (1 - d * (1.0/3 + d * (1 + 134.0/81 * d)));
    d = d1 / sq(adel);
    m->n /= 1 + d;
    m->period_minutes = TAU / m->n;
    if (!isfinite(m->period_minutes) || m->period_minutes <= 0) return LAP_SGP4_NUMERIC;
    if (m->period_minutes >= 225) return LAP_SGP4_DEEP_SPACE;
    m->a = two_thirds(XKE / m->n);
    const double rp = m->a * (1 - m->e);
    if (rp < 1) return LAP_SGP4_DECAYED;

    /* Atmospheric coefficients use the lower perigee adjustments of SGP4. */
    const double perigee = (rp - 1) * RE;
    m->simple = perigee < 220;
    const double skm = perigee < 156 ? fmax(20, perigee - 78) : 78;
    const double sf = 1 + skm / RE;
    const double q = sq(sq((120 - skm) / RE));
    const double pinv = 1 / sq(m->a * beta2);
    const double tsi = 1 / (m->a - sf);
    m->eta = m->a * m->e * tsi;
    const double eta2 = sq(m->eta), eeta = m->e * m->eta, psi = fabs(1 - eta2);
    if (!isfinite(tsi) || tsi <= 0 || psi < 1e-12) return LAP_SGP4_NUMERIC;
    const double coef = q * sq(sq(tsi)), coef1 = coef / (cube(psi) * sqrt(psi));
    const double c2 = coef1 * m->n * (m->a * (1 + 1.5 * eta2 + eeta * (4 + eta2)) +
        0.375 * J2 * tsi / psi * con41 * (8 + 3 * eta2 * (8 + eta2)));
    m->c1 = m->bstar * c2;
    const double c3 = m->e > 1e-4 ? -2 * coef * tsi * J3J2 * m->n * m->sin_i / m->e : 0;
    double s, c;
    trig(2 * m->arg, &s, &c);
    m->c4 = 2 * m->n * coef1 * m->a * beta2 *
        (m->eta * (2 + 0.5 * eta2) + m->e * (0.5 + 2 * eta2) -
         J2 * tsi / (m->a * psi) *
         (-3 * con41 * (1 - 2 * eeta + eta2 * (1.5 - 0.5 * eeta)) +
          0.75 * (1 - cos2) * (2 * eta2 - eeta * (1 + eta2)) * c));
    m->c5 = 2 * coef1 * m->a * beta2 * (1 + 2.75 * (eta2 + eeta) + eeta * eta2);

    const double cos4 = sq(cos2), t1 = 1.5 * J2 * pinv * m->n;
    const double t2 = 0.5 * t1 * J2 * pinv, t3 = -0.46875 * J4 * sq(pinv) * m->n;
    m->mean_rate = m->n + 0.5 * t1 * beta * con41 +
        0.0625 * t2 * beta * (13 - 78 * cos2 + 137 * cos4);
    m->arg_rate = -0.5 * t1 * (1 - 5 * cos2) + 0.0625 * t2 * (7 - 114 * cos2 + 395 * cos4) +
        t3 * (3 - 36 * cos2 + 49 * cos4);
    m->node_rate = -t1 * m->cos_i +
        (0.5 * t2 * (4 - 19 * cos2) + 2 * t3 * (3 - 7 * cos2)) * m->cos_i;
    trig(m->arg, &s, &c);
    m->arg_drag = m->bstar * c3 * c;
    m->mean_drag = m->e > 1e-4 ? -(2.0/3) * coef * m->bstar / eeta : 0;
    m->node_drag = -3.5 * beta2 * t1 * m->cos_i * m->c1;
    m->t2 = 1.5 * m->c1;
    m->xl = -0.25 * J3J2 * m->sin_i * (3 + 5 * m->cos_i) / fmax(1.5e-12, 1 + m->cos_i);
    m->ay = -0.5 * J3J2 * m->sin_i;
    trig(m->mean, &m->epoch_sin, &c);
    m->epoch_eta3 = cube(1 + m->eta * c);
    if (!m->simple) {
        const double c1sq = sq(m->c1);
        m->d2 = 4 * m->a * tsi * c1sq;
        const double t = m->d2 * tsi * m->c1 / 3;
        m->d3 = (17 * m->a + sf) * t;
        m->d4 = 0.5 * t * m->a * tsi * (221 * m->a + 31 * sf) * m->c1;
        m->t3 = m->d2 + 2 * c1sq;
        m->t4 = 0.25 * (3 * m->d3 + m->c1 * (12 * m->d2 + 10 * c1sq));
        m->t5 = 0.2 * (3 * m->d4 + 12 * m->c1 * m->d3 + 6 * sq(m->d2) +
                       15 * c1sq * (2 * m->d2 + c1sq));
    }
    return LAP_SGP4_OK;
}

lap_sgp4_result_t lap_sgp4_init(lap_sgp4_t *m, const char *a, const char *b)
{
    if (!m) return LAP_SGP4_FORMAT;
    memset(m, 0, sizeof(*m));
    lap_sgp4_result_t r = read_elements(m, a, b);
    if (r != LAP_SGP4_OK) return r;
    r = coefficients(m);
    if (r != LAP_SGP4_OK) return r;
    m->ready = true;
    lap_sgp4_teme_t check;
    const lap_sgp4_result_t propagated = lap_sgp4_teme(m, m->epoch, &check);
    m->ready = propagated == LAP_SGP4_OK;
    return propagated;
}

lap_sgp4_result_t lap_sgp4_teme(const lap_sgp4_t *m, double utc, lap_sgp4_teme_t *out)
{
    if (!m || !m->ready || !out || !isfinite(utc)) return LAP_SGP4_RANGE;
    const double t = (utc - m->epoch) / 60;
    if (fabs(t) > 365 * 1440) return LAP_SGP4_RANGE;
    double mean = m->mean + m->mean_rate * t, arg = m->arg + m->arg_rate * t;
    const double node = wrap(m->node + t * (m->node_rate + t * m->node_drag));
    double drag_a = 1 - m->c1 * t, drag_e = m->bstar * m->c4 * t, drag_l = m->t2 * sq(t);
    double s, c;
    if (!m->simple) {
        trig(mean, &s, &c);
        const double shift = m->arg_drag * t + m->mean_drag * (cube(1 + m->eta * c) - m->epoch_eta3);
        mean += shift;
        arg -= shift;
        trig(mean, &s, &c);
        drag_a -= sq(t) * (m->d2 + t * (m->d3 + t * m->d4));
        drag_e += m->bstar * m->c5 * (s - m->epoch_sin);
        drag_l += cube(t) * (m->t3 + t * (m->t4 + t * m->t5));
    }
    const double a = m->a * sq(drag_a);
    const double raw_e = m->e - drag_e;
    if (!isfinite(a) || a <= 0 || drag_a <= 0 || !isfinite(raw_e) || raw_e >= 1 || raw_e < -0.001)
        return LAP_SGP4_NUMERIC;
    const double n = XKE / (a * sqrt(a)), e = fmax(1e-6, raw_e);
    arg = wrap(arg);
    trig(arg, &s, &c);
    const double tmp = 1 / (a * (1 - sq(e)));
    const double ax = e * c, ay = e * s + tmp * m->ay;
    const double u = wrap(mean + arg + m->n * drag_l + tmp * m->xl * ax);

    /* Solve the nonsingular form of Kepler's equation. */
    double epw = u;
    bool converged = false;
    for (int i = 0; i < 10; ++i) {
        trig(epw, &s, &c);
        const double correction = (u - ay * c + ax * s - epw) / (1 - ax * c - ay * s);
        if (fabs(correction) < 1e-12) {
            converged = true;
            break;
        }
        epw += fmax(-0.95, fmin(0.95, correction));
    }
    if (!converged) return LAP_SGP4_NUMERIC;
    const double ecos = ax * c + ay * s, esin = ax * s - ay * c;
    const double el2 = sq(ax) + sq(ay), p = a * (1 - el2), r = a * (1 - ecos);
    if (!(p > 0 && r > 0)) return LAP_SGP4_NUMERIC;
    const double beta = sqrt(1 - el2), f = esin / (1 + beta);
    const double sin_u = (a / r) * (s - ay - ax * f);
    const double cos_u = (a / r) * (c - ax + ay * f);
    const double sin2u = 2 * cos_u * sin_u, cos2u = 1 - 2 * sq(sin_u);
    const double h1 = 0.5 * J2 / p, h2 = h1 / p;
    const double cos2 = sq(m->cos_i), con41 = 3 * cos2 - 1, sin2 = 1 - cos2;
    const double radius = r * (1 - 1.5 * h2 * beta * con41) + 0.5 * h1 * sin2 * cos2u;
    if (!isfinite(radius)) return LAP_SGP4_NUMERIC;
    if (radius < 1) return LAP_SGP4_DECAYED;
    const double node1 = node + 1.5 * h2 * m->cos_i * sin2u;
    const double i1 = m->i + 1.5 * h2 * m->cos_i * m->sin_i * cos2u;
    const double radial = sqrt(a) * esin / r - n * h1 * sin2 * sin2u / XKE;
    const double transverse = sqrt(p) / r + n * h1 * (sin2 * cos2u + 1.5 * con41) / XKE;

    double sn, cn, si, ci, sd, cd;
    trig(-0.25 * h2 * (7 * cos2 - 1) * sin2u, &sd, &cd);
    s = sin_u * cd + cos_u * sd;
    c = cos_u * cd - sin_u * sd;
    trig(node1, &sn, &cn);
    trig(i1, &si, &ci);
    const double x[3] = {cn * c - sn * ci * s, sn * c + cn * ci * s, si * s};
    const double v[3] = {-cn * s - sn * ci * c, -sn * s + cn * ci * c, si * c};
    for (int j = 0; j < 3; ++j) {
        out->position_km[j] = RE * radius * x[j];
        out->velocity_km_s[j] = (RE * XKE / 60) * (radial * x[j] + transverse * v[j]);
    }
    return LAP_SGP4_OK;
}

const char *lap_sgp4_message(lap_sgp4_result_t r)
{
    switch (r) {
    case LAP_SGP4_OK: return "Elements accepted";
    case LAP_SGP4_FORMAT: return "Malformed TLE";
    case LAP_SGP4_CHECKSUM: return "Bad TLE checksum";
    case LAP_SGP4_CATALOG: return "TLE catalog mismatch";
    case LAP_SGP4_RANGE: return "TLE or time out of range";
    case LAP_SGP4_DEEP_SPACE: return "Deep-space TLE unsupported";
    case LAP_SGP4_EPHEMERIS: return "Ephemeris type unsupported";
    case LAP_SGP4_DECAYED: return "Orbit below Earth surface";
    default: return "Propagation did not converge";
    }
}

bool lap_sgp4_site_valid(const lap_sgp4_site_t *site)
{
    return site && fabs(site->lat_deg) <= 90 && fabs(site->lon_deg) <= 180 &&
        site->altitude_m >= -500 && site->altitude_m <= 10000;
}

static void prepare_site(lap_sgp4_scan_t *scan, const lap_sgp4_site_t *site)
{
    const double e2 = 0.0066943799901413165; /* WGS-84 */
    double sp, cp, sl, cl;
    trig(site->lat_deg * DEG, &sp, &cp);
    trig(site->lon_deg * DEG, &sl, &cl);
    const double normal = 6378.137 / sqrt(1 - e2 * sq(sp));
    const double alt = site->altitude_m * 0.001;
    scan->ecef[0] = (normal + alt) * cp * cl;
    scan->ecef[1] = (normal + alt) * cp * sl;
    scan->ecef[2] = (normal * (1 - e2) + alt) * sp;
    scan->east[0] = -sl;     scan->east[1] = cl;       scan->east[2] = 0;
    scan->north[0] = -sp*cl; scan->north[1] = -sp*sl;  scan->north[2] = cp;
    scan->up[0] = cp*cl;     scan->up[1] = cp*sl;      scan->up[2] = sp;
}

static double dot(const double a[3], const double b[3])
{
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

static lap_sgp4_result_t look(const lap_sgp4_scan_t *scan, double utc, lap_sgp4_look_t *out)
{
    lap_sgp4_teme_t teme;
    const lap_sgp4_result_t r = lap_sgp4_teme(scan->model, utc, &teme);
    if (r != LAP_SGP4_OK) return r;

    /* TEME to PEF with GMST (UT1 approximated by UTC), zero polar motion. */
    const double d = (utc - 946728000) / 86400, t = d / 36525;
    double s, c;
    trig((280.460618375 + 360.9856473662862 * d +
          t * t * (0.000387933 - t / 38710000)) * DEG, &s, &c);
    const double *p = teme.position_km, *v = teme.velocity_km_s;
    const double px = c * p[0] + s * p[1], py = -s * p[0] + c * p[1];
    const double rel[3] = {px - scan->ecef[0], py - scan->ecef[1], p[2] - scan->ecef[2]};
    const double east = dot(scan->east, rel), north = dot(scan->north, rel), up = dot(scan->up, rel);
    out->el_deg = angle_of(up, sqrt(sq(east) + sq(north))) / DEG;
    out->az_deg = wrap(angle_of(east, north)) / DEG;
    out->range_km = sqrt(dot(rel, rel));
    const double omega = 7.29211514670698e-5;
    const double rotated_v[3] = {c*v[0] + s*v[1] + omega*py, -s*v[0] + c*v[1] - omega*px, v[2]};
    out->range_rate_km_s = out->range_km > 0 ? dot(rel, rotated_v) / out->range_km : 0;
    return LAP_SGP4_OK;
}

lap_sgp4_result_t lap_sgp4_look(const lap_sgp4_t *m, const lap_sgp4_site_t *site,
                              double utc, lap_sgp4_look_t *out)
{
    if (!out || !lap_sgp4_site_valid(site)) return LAP_SGP4_RANGE;
    lap_sgp4_scan_t scan = {.model = m};
    prepare_site(&scan, site);
    return look(&scan, utc, out);
}

lap_sgp4_result_t lap_sgp4_scan_start(lap_sgp4_scan_t *scan, const lap_sgp4_t *m,
                                    const lap_sgp4_site_t *site, double start, double end,
                                    double mask)
{
    if (!scan || !isfinite(end) || !(end > start && end - start <= 7 * 86400) ||
        !(mask >= 0 && mask <= 89) || !lap_sgp4_site_valid(site))
        return LAP_SGP4_RANGE;
    *scan = (lap_sgp4_scan_t){.model = m, .cursor = start, .end = end, .mask = mask};
    prepare_site(scan, site);
    lap_sgp4_look_t a;
    const lap_sgp4_result_t r = look(scan, start, &a);
    if (r != LAP_SGP4_OK) {
        scan->done = true;
        return r;
    }
    scan->best_el = a.el_deg;
    scan->rise = scan->best_time = start;
    scan->above = scan->ongoing = a.el_deg >= mask;
    return LAP_SGP4_OK;
}

static lap_sgp4_result_t crossing(const lap_sgp4_scan_t *scan, double low, double high,
                                 bool rising, double *time)
{
    while (high - low > 0.05) {
        const double mid = (low + high) * 0.5;
        lap_sgp4_look_t a;
        const lap_sgp4_result_t r = look(scan, mid, &a);
        if (r != LAP_SGP4_OK) return r;
        if ((a.el_deg >= scan->mask) == rising) high = mid;
        else low = mid;
    }
    *time = (high + low) * 0.5;
    return LAP_SGP4_OK;
}

#define SCAN_SECS 20

static lap_sgp4_result_t peak(const lap_sgp4_scan_t *scan, lap_sgp4_pass_t *pass)
{
    double low = fmax(pass->rise, scan->best_time - SCAN_SECS);
    double high = fmin(pass->set, scan->best_time + SCAN_SECS);
    while (high - low > 0.1) {
        const double x = low + (high - low) / 3, y = high - (high - low) / 3;
        lap_sgp4_look_t a, b;
        lap_sgp4_result_t r = look(scan, x, &a);
        if (r == LAP_SGP4_OK) r = look(scan, y, &b);
        if (r != LAP_SGP4_OK) return r;
        if (a.el_deg < b.el_deg) low = x;
        else high = y;
    }
    pass->peak = (low + high) * 0.5;
    lap_sgp4_look_t a;
    const lap_sgp4_result_t r = look(scan, pass->peak, &a);
    if (r == LAP_SGP4_OK) {
        pass->peak_deg = a.el_deg;
        if (scan->best_el > a.el_deg) {
            pass->peak = scan->best_time;
            pass->peak_deg = scan->best_el;
        }
    }
    return r;
}

int lap_sgp4_scan_step(lap_sgp4_scan_t *scan, unsigned budget, lap_sgp4_pass_t *out)
{
    if (!scan || !out || !scan->model) return -LAP_SGP4_RANGE;
    if (scan->done) return 2;
    while (budget-- && scan->cursor < scan->end) {
        const double prev = scan->cursor;
        const double next = fmin(prev + SCAN_SECS, scan->end);
        lap_sgp4_look_t a;
        lap_sgp4_result_t r = look(scan, next, &a);
        if (r != LAP_SGP4_OK) {
            scan->done = true;
            return -(int)r;
        }
        scan->cursor = next;
        const bool above = a.el_deg >= scan->mask;
        if (above && !scan->above) {
            r = crossing(scan, prev, next, true, &scan->rise);
            scan->best_time = next;
            scan->best_el = a.el_deg;
        }
        if (above && a.el_deg > scan->best_el) {
            scan->best_time = next;
            scan->best_el = a.el_deg;
        }
        if (!above && scan->above) {
            lap_sgp4_pass_t pass = {.rise = scan->rise, .ongoing = scan->ongoing};
            r = crossing(scan, prev, next, false, &pass.set);
            if (r == LAP_SGP4_OK) r = peak(scan, &pass);
            scan->above = scan->ongoing = false;
            if (r == LAP_SGP4_OK) {
                *out = pass;
                return 1;
            }
        }
        if (r != LAP_SGP4_OK) {
            scan->done = true;
            return -(int)r;
        }
        scan->above = above;
    }
    scan->done = scan->cursor >= scan->end;
    return scan->done ? 2 : 0;
}
