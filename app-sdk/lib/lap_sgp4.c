/* SPDX-License-Identifier: MIT. See lap_sgp4.LICENSE.
 * SGP4 and SDP4 propagation.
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
#define EARTH_ROTATION 4.37526908801129966e-3 /* radians per minute */
#define SOLAR_RATE 1.19459e-5
#define LUNAR_RATE 1.5835218e-4
#define SOLAR_E 0.01675
#define LUNAR_E 0.05490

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

/* Keep the initial cube-root estimate close for long orbital periods. */
static double two_thirds(double x)
{
    double root = 1, scale = 1;
    while (x > 8) {
        x *= 0.125;
        scale *= 4;
    }
    for (int k = 0; k < 9; ++k) root = (2 * root + x / sq(root)) / 3;
    return scale * sq(root);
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

enum { BODY_E, BODY_I, BODY_MEAN, BODY_ARG, BODY_NODE };

/* Solar and lunar contributions share the same disturbing-function expansion.
   Angles orient the third body's orbit relative to the satellite's node. */
static void third_body(lap_sgp4_t *m, lap_sgp4_third_body_t *body,
                       double sg, double cg, double si, double ci, double sh, double ch,
                       double strength, double rate, double eccentricity)
{
    double sw, cw;
    trig(m->arg, &sw, &cw);
    const double a1 = cg * ch + sg * ci * sh, a3 = -sg * ch + cg * ci * sh;
    const double a7 = -cg * sh + sg * ci * ch, a8 = sg * si;
    const double a9 = sg * sh + cg * ci * ch, a10 = cg * si;
    const double a2 = m->cos_i * a7 + m->sin_i * a8;
    const double a4 = m->cos_i * a9 + m->sin_i * a10;
    const double a5 = -m->sin_i * a7 + m->cos_i * a8;
    const double a6 = -m->sin_i * a9 + m->cos_i * a10;
    const double x1 = a1 * cw + a2 * sw, x2 = a3 * cw + a4 * sw;
    const double x3 = a2 * cw - a1 * sw, x4 = a4 * cw - a3 * sw;
    const double x5 = a5 * sw, x6 = a6 * sw, x7 = a5 * cw, x8 = a6 * cw;
    const double e2 = sq(m->e), beta = sqrt(1 - e2);
    const double z31 = 12 * sq(x1) - 3 * sq(x3);
    const double z32 = 24 * x1 * x2 - 6 * x3 * x4;
    const double z33 = 12 * sq(x2) - 3 * sq(x4);
    const double z1 = 6 * (sq(a1) + sq(a2)) + (1 + e2) * z31;
    const double z2 = 12 * (a1 * a3 + a2 * a4) + (1 + e2) * z32;
    const double z3 = 6 * (sq(a3) + sq(a4)) + (1 + e2) * z33;
    const double z11 = -6 * a1 * a5 - e2 * (24 * x1 * x7 + 6 * x3 * x5);
    const double z12 = -6 * (a1 * a6 + a3 * a5) -
        e2 * (24 * (x1 * x8 + x2 * x7) + 6 * (x3 * x6 + x4 * x5));
    const double z13 = -6 * a3 * a6 - e2 * (24 * x2 * x8 + 6 * x4 * x6);
    const double z21 = 6 * a2 * a5 + e2 * (24 * x1 * x5 - 6 * x3 * x7);
    const double z22 = 6 * (a4 * a5 + a2 * a6) +
        e2 * (24 * (x1 * x6 + x2 * x5) - 6 * (x3 * x8 + x4 * x7));
    const double z23 = 6 * a4 * a6 + e2 * (24 * x2 * x6 - 6 * x4 * x8);
    const double s3 = strength / m->n, s2 = -0.5 * s3 / beta;
    const double s4 = s3 * beta, s1 = -15 * m->e * s4;
    const double terms[5][3] = {
        [BODY_E] = {2 * s1 * (x2 * x3 + x1 * x4), 2 * s1 * (x2 * x4 - x1 * x3), 0},
        [BODY_I] = {2 * s2 * z12, 2 * s2 * (z13 - z11), 0},
        [BODY_MEAN] = {-2 * s3 * z2, -2 * s3 * (z3 - z1), 2 * s3 * (21 + 9 * e2) * eccentricity},
        [BODY_ARG] = {2 * s4 * z32, 2 * s4 * (z33 - z31), -18 * s4 * eccentricity},
        [BODY_NODE] = {-2 * s2 * z22, -2 * s2 * (z23 - z21), 0},
    };
    memcpy(body->terms, terms, sizeof(terms));

    const bool inclined = m->i >= 5.2359877e-2 && m->i <= PI - 5.2359877e-2;
    const double node_rate = inclined ? -rate * s2 * (z21 + z23) / m->sin_i : 0;
    m->deep_e_rate += rate * s1 * (x1 * x3 + x2 * x4);
    m->deep_i_rate += rate * s2 * (z11 + z13);
    m->deep_mean_rate -= rate * s3 * (z1 + z3 - 14 - 6 * e2);
    m->deep_arg_rate += rate * s4 * (z31 + z33 - 6) - m->cos_i * node_rate;
    m->deep_node_rate += node_rate;
}

#if defined(__GNUC__)
__attribute__((noinline))
#endif
static void half_day_coefficients(lap_sgp4_t *m)
{
    const double e = m->e, e2 = sq(e), e3 = e * e2;
    const double g201 = -0.306 - 0.440 * (e - 0.64);
    double g211, g310, g322, g410, g422, g520;
    if (e <= 0.65) {
        g211 = 3.616 - 13.2470 * e + 16.2900 * e2;
        g310 = -19.302 + 117.3900 * e - 228.4190 * e2 + 156.5910 * e3;
        g322 = -18.9068 + 109.7927 * e - 214.6334 * e2 + 146.5816 * e3;
        g410 = -41.122 + 242.6940 * e - 471.0940 * e2 + 313.9530 * e3;
        g422 = -146.407 + 841.8800 * e - 1629.014 * e2 + 1083.4350 * e3;
        g520 = -532.114 + 3017.977 * e - 5740.032 * e2 + 3708.2760 * e3;
    } else {
        g211 = -72.099 + 331.819 * e - 508.738 * e2 + 266.724 * e3;
        g310 = -346.844 + 1582.851 * e - 2415.925 * e2 + 1246.113 * e3;
        g322 = -342.585 + 1554.908 * e - 2366.899 * e2 + 1215.972 * e3;
        g410 = -1052.797 + 4758.686 * e - 7193.992 * e2 + 3651.957 * e3;
        g422 = -3581.690 + 16178.110 * e - 24462.770 * e2 + 12422.520 * e3;
        g520 = e > 0.715 ? -5149.66 + 29936.92 * e - 54087.36 * e2 + 31324.56 * e3
                         : 1464.74 - 4664.75 * e + 3763.64 * e2;
    }
    const double g521 = e < 0.7 ? -822.71072 + 4568.6173 * e - 8491.4146 * e2 + 5337.524 * e3
        : -51752.104 + 218913.95 * e - 309468.16 * e2 + 146349.42 * e3;
    const double g532 = e < 0.7 ? -853.666 + 4690.25 * e - 8624.77 * e2 + 5341.4 * e3
        : -40023.880 + 170470.89 * e - 242699.48 * e2 + 115605.82 * e3;
    const double g533 = e < 0.7 ? -919.22770 + 4988.6100 * e - 9064.7700 * e2 + 5542.21 * e3
        : -37995.780 + 161616.52 * e - 229838.20 * e2 + 109377.94 * e3;

    const double c = m->cos_i, s = m->sin_i, c2 = sq(c), s2 = sq(s);
    const double plus = 1 + 2 * c - 3 * c2, minus = 1 - 2 * c - 3 * c2;
    const double f220 = 0.75 * sq(1 + c), f221 = 1.5 * s2;
    const double f321 = 1.875 * s * minus, f322 = -1.875 * s * plus;
    const double f441 = 35 * s2 * f220, f442 = 39.375 * sq(s2);
    const double f522 = 9.84375 * s * (s2 * (1 - 2 * c - 5 * c2) - 0.66666666 * minus);
    const double f523 = s * (4.92187512 * s2 * (-2 - 4 * c + 10 * c2) + 6.56250012 * plus);
    const double f542 = 29.53125 * s * (2 - 8 * c + c2 * (-12 + 8 * c + 10 * c2));
    const double f543 = 29.53125 * s * (-2 - 8 * c + c2 * (12 + 8 * c - 10 * c2));
    const double scale22 = 3 * sq(m->n / m->a), scale32 = scale22 / m->a;
    const double scale44 = scale32 / m->a, scale52 = scale44 / m->a;
    /* d2201, d2211, d3210, d3222, d4410, d4422, d5220, d5232, d5421, d5433. */
    const double terms[] = {
        scale22 * 1.7891679e-6 * f220 * g201, scale22 * 1.7891679e-6 * f221 * g211,
        scale32 * 3.7393792e-7 * f321 * g310, scale32 * 3.7393792e-7 * f322 * g322,
        scale44 * 2 * 7.3636953e-9 * f441 * g410, scale44 * 2 * 7.3636953e-9 * f442 * g422,
        scale52 * 1.1428639e-7 * f522 * g520, scale52 * 1.1428639e-7 * f523 * g532,
        scale52 * 2 * 2.1765803e-9 * f542 * g521, scale52 * 2 * 2.1765803e-9 * f543 * g533,
    };
    memcpy(m->resonance, terms, sizeof(terms));
    m->resonance_terms = sizeof(terms) / sizeof(terms[0]);
    m->resonance_phase = wrap(m->mean + 2 * (m->node - m->sidereal_epoch));
    m->resonance_drift = m->mean_rate + m->deep_mean_rate - m->n +
        2 * (m->node_rate + m->deep_node_rate - EARTH_ROTATION);
}

#if defined(__GNUC__)
__attribute__((noinline))
#endif
static void deep_coefficients(lap_sgp4_t *m)
{
    /* Days since JD 2415020.0 (1900 Jan 0 at noon). */
    const double day = m->epoch / 86400 + 25567.5;
    double sn, cn, sm, cm, sg, cg;
    trig(m->node, &sn, &cn);
    const double lunar_node = 4.5236020 - 9.2422029e-4 * day;
    trig(lunar_node, &sm, &cm);
    const double ci = 0.91375164 - 0.03568096 * cm, si = sqrt(1 - sq(ci));
    const double sh = 0.089683511 * sm / si, ch = sqrt(1 - sq(sh));
    const double gam = 5.8351514 + 0.0019443680 * day;
    const double lunar_arg = gam + angle_of(0.39785416 * sm / si, ch * cm + 0.91744867 * sh * sm) -
        lunar_node;
    trig(lunar_arg, &sg, &cg);
    m->solar.phase = wrap(6.2565837 + 0.017201977 * day);
    m->lunar.phase = wrap(4.7199672 + 0.22997150 * day - gam);
    third_body(m, &m->solar, -0.98088458, 0.1945905, 0.39785416, 0.91744867, sn, cn,
               2.9864797e-6, SOLAR_RATE, SOLAR_E);
    third_body(m, &m->lunar, sg, cg, si, ci, sn * ch - cn * sh, cn * ch + sn * sh,
               4.7968065e-7, LUNAR_RATE, LUNAR_E);

    const double centuries = (m->epoch - 946728000) / (86400 * 36525.0);
    m->sidereal_epoch = wrap((67310.54841 + centuries * (3164400184.812866 +
        centuries * (0.093104 - 6.2e-6 * centuries))) * (TAU / 86400));
    if (m->n >= 8.26e-3 && m->n <= 9.24e-3 && m->e >= 0.5) {
        half_day_coefficients(m);
    } else if (m->n > 0.0034906585 && m->n < 0.0052359877) {
        const double e2 = sq(m->e), c = m->cos_i, s2 = sq(m->sin_i);
        const double scale = 3 * sq(m->n / m->a);
        const double f311 = 0.9375 * s2 * (1 + 3 * c) - 0.75 * (1 + c);
        m->resonance[0] = scale * f311 * (1 + 2 * e2) * 2.1460748e-6 / m->a;
        m->resonance[1] = 2 * scale * 0.75 * sq(1 + c) * (1 + e2 * (-2.5 + 0.8125 * e2)) * 1.7891679e-6;
        m->resonance[2] = 3 * scale * 1.875 * cube(1 + c) * (1 + e2 * (-6 + 6.60937 * e2)) * 2.2123015e-7 / m->a;
        m->resonance_terms = 3;
        m->resonance_phase = wrap(m->mean + m->node + m->arg - m->sidereal_epoch);
        m->resonance_drift = m->mean_rate + m->arg_rate + m->node_rate - EARTH_ROTATION - m->n +
            m->deep_mean_rate + m->deep_arg_rate + m->deep_node_rate;
    }
}

static void deep_secular(const lap_sgp4_t *m, double t, double *e, double *i,
                         double *mean, double *arg, double *node, double *n,
                         lap_sgp4_resonance_t *checkpoint)
{
    *e += m->deep_e_rate * t;
    *i += m->deep_i_rate * t;
    *mean += m->deep_mean_rate * t;
    *arg += m->deep_arg_rate * t;
    *node += m->deep_node_rate * t;
    if (!m->resonance_terms) return;

    /* Harmonic orders in resonant longitude and argument of perigee. */
    struct harmonic { int longitude, perigee; double phase; };
    static const struct harmonic synchronous[] = {
        {1, 0, 0.13130908}, {2, 0, 2 * 2.8843198}, {3, 0, 3 * 0.37448087},
    }, half_day[] = {
        {1, 2, 5.7686396}, {1, 0, 5.7686396}, {1, 1, 0.95240898}, {1, -1, 0.95240898},
        {2, 2, 1.8014998}, {2, 0, 1.8014998}, {1, 1, 1.0508330}, {1, -1, 1.0508330},
        {2, 1, 4.4108898}, {2, -1, 4.4108898},
    };
    const bool is_half_day = m->resonance_terms == 10;
    const struct harmonic *terms = is_half_day ? half_day : synchronous;
    const double step = t < 0 ? -720 : 720;
    lap_sgp4_resonance_t state = {0, m->resonance_phase, m->n};
    if (checkpoint && checkpoint->minutes != 0 &&
        (checkpoint->minutes > 0 ? t >= checkpoint->minutes : t <= checkpoint->minutes))
        state = *checkpoint;
    /* Euler-Maclaurin integration uses 720-minute steps and a final remainder.
       A scan can reuse the last complete step. Point queries start at epoch. */
    for (;; state.minutes += step) {
        const double perigee = m->arg + m->arg_rate * state.minutes;
        const double longitude_rate = state.motion + m->resonance_drift;
        double motion_rate = 0, motion_accel = 0;
        for (unsigned j = 0; j < m->resonance_terms; ++j) {
            const int k = terms[j].longitude;
            const double phase = terms[j].perigee * perigee - terms[j].phase;
            double s, c;
            trig(k * state.longitude + phase, &s, &c);
            motion_rate += m->resonance[j] * s;
            motion_accel += k * m->resonance[j] * c;
        }
        motion_accel *= longitude_rate;
        const double remaining = t - state.minutes;
        const bool final = fabs(remaining) < 720;
        if (final && checkpoint) *checkpoint = state;
        const double dt = final ? remaining : step;
        state.longitude += dt * (longitude_rate + 0.5 * dt * motion_rate);
        state.motion += dt * (motion_rate + 0.5 * dt * motion_accel);
        if (final) break;
    }
    const double theta = wrap(m->sidereal_epoch + t * EARTH_ROTATION);
    *mean = state.longitude + (is_half_day ? 2 * (theta - *node) : theta - *node - *arg);
    *n = state.motion;
}

static void body_periodics(const lap_sgp4_third_body_t *body, double phase, double eccentricity,
                           double correction[5])
{
    double s, c;
    trig(phase, &s, &c);
    trig(phase + 2 * eccentricity * s, &s, &c);
    const double f2 = 0.5 * sq(s) - 0.25, f3 = -0.5 * s * c;
    for (int j = 0; j < 5; ++j)
        correction[j] += body->terms[j][0] * f2 + body->terms[j][1] * f3 + body->terms[j][2] * s;
}

static void deep_periodics(const lap_sgp4_t *m, double t, double *e, double *i,
                           double *mean, double *arg, double *node)
{
    double correction[5] = {0};
    body_periodics(&m->solar, m->solar.phase + SOLAR_RATE * t, SOLAR_E, correction);
    body_periodics(&m->lunar, m->lunar.phase + LUNAR_RATE * t, LUNAR_E, correction);
    *e += correction[BODY_E];
    *i += correction[BODY_I];
    double s, c;
    trig(*i, &s, &c);
    *mean += correction[BODY_MEAN];
    if (*i >= 0.2) {
        const double dn = correction[BODY_NODE] / s;
        *node += dn;
        *arg += correction[BODY_ARG] - c * dn;
    } else {
        /* Lyddane variables avoid division by sin(inclination) near the equator. */
        double sn, cn;
        trig(*node, &sn, &cn);
        const double di = correction[BODY_I], ph = correction[BODY_NODE];
        const double old_node = *node;
        *node = angle_of((s + di * c) * sn + ph * cn, (s + di * c) * cn - ph * sn);
        if (*node - old_node > PI) *node -= TAU;
        if (old_node - *node > PI) *node += TAU;
        *arg += correction[BODY_ARG] + c * (old_node - *node) - di * old_node * s;
    }
    if (*i < 0) {
        *i = -*i;
        *node += PI;
        *arg -= PI;
    }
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
    m->deep = m->period_minutes >= 225;
    m->a = two_thirds(XKE / m->n);
    const double rp = m->a * (1 - m->e);
    if (rp < 1) return LAP_SGP4_DECAYED;

    /* Atmospheric coefficients use the lower perigee adjustments of SGP4. */
    const double perigee = (rp - 1) * RE;
    m->simple = m->deep || perigee < 220;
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
    /* The P4 uses software doubles. Finish the near-Earth setup before
       the lunar and solar terms need their own stack frame. */
    if (m->deep) deep_coefficients(m);
    m->ready = true;
    lap_sgp4_teme_t check;
    const lap_sgp4_result_t propagated = lap_sgp4_teme(m, m->epoch, &check);
    m->ready = propagated == LAP_SGP4_OK;
    return propagated;
}

static lap_sgp4_result_t propagate(const lap_sgp4_t *m, double utc, lap_sgp4_teme_t *out,
                                   lap_sgp4_resonance_t *checkpoint)
{
    if (!m || !m->ready || !out || !isfinite(utc)) return LAP_SGP4_RANGE;
    const double t = (utc - m->epoch) / 60;
    if (fabs(t) > 365 * 1440) return LAP_SGP4_RANGE;
    double mean = m->mean + m->mean_rate * t, arg = m->arg + m->arg_rate * t;
    double node = m->node + t * (m->node_rate + t * m->node_drag);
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
    double motion = m->n, e = m->e, inclination = m->i;
    double axis = m->a;
    if (m->deep) {
        deep_secular(m, t, &e, &inclination, &mean, &arg, &node, &motion, checkpoint);
        const double ratio = XKE / motion;
        if (!(motion > 0) || !isfinite(ratio)) return LAP_SGP4_NUMERIC;
        axis = two_thirds(ratio);
    }
    const double a = axis * sq(drag_a);
    const double raw_e = e - drag_e;
    if (!isfinite(a) || a <= 0 || drag_a <= 0 || !isfinite(raw_e) || raw_e >= 1 || raw_e < -0.001)
        return LAP_SGP4_NUMERIC;
    const double n = XKE / (a * sqrt(a));
    double sin_i = m->sin_i, cos_i = m->cos_i, long_ay = m->ay, long_xl = m->xl;
    e = fmax(1e-6, raw_e);
    arg = wrap(arg);
    double mean_longitude;
    if (m->deep) {
        /* Lyddane uses the signed modulo of the secular node. */
        node = node < 0 ? -wrap(-node) : wrap(node);
        mean += m->n * drag_l;
        deep_periodics(m, t, &e, &inclination, &mean, &arg, &node);
        if (!(e >= 0 && e < 1) || !isfinite(node) || !isfinite(arg)) return LAP_SGP4_NUMERIC;
        mean_longitude = mean + arg;
        trig(inclination, &sin_i, &cos_i);
        long_ay = -0.5 * J3J2 * sin_i;
        long_xl = -0.25 * J3J2 * sin_i * (3 + 5 * cos_i) / fmax(1.5e-12, 1 + cos_i);
    } else {
        node = wrap(node);
        mean_longitude = mean + arg + m->n * drag_l;
    }
    trig(arg, &s, &c);
    const double tmp = 1 / (a * (1 - sq(e)));
    const double ax = e * c, ay = e * s + tmp * long_ay;
    const double u = wrap(mean_longitude + tmp * long_xl * ax);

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
    const double cos2 = sq(cos_i), con41 = 3 * cos2 - 1, sin2 = 1 - cos2;
    const double radius = r * (1 - 1.5 * h2 * beta * con41) + 0.5 * h1 * sin2 * cos2u;
    if (!isfinite(radius)) return LAP_SGP4_NUMERIC;
    if (radius < 1) return LAP_SGP4_DECAYED;
    const double node1 = node + 1.5 * h2 * cos_i * sin2u;
    const double i1 = inclination + 1.5 * h2 * cos_i * sin_i * cos2u;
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

lap_sgp4_result_t lap_sgp4_teme(const lap_sgp4_t *m, double utc, lap_sgp4_teme_t *out)
{
    return propagate(m, utc, out, NULL);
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

static lap_sgp4_result_t look(const lap_sgp4_scan_t *scan, double utc, lap_sgp4_look_t *out,
                              lap_sgp4_resonance_t *checkpoint)
{
    lap_sgp4_teme_t teme;
    const lap_sgp4_result_t r = propagate(scan->model, utc, &teme, checkpoint);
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
    return look(&scan, utc, out, NULL);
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
    const lap_sgp4_result_t r = look(scan, start, &a, &scan->resonance);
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
        const lap_sgp4_result_t r = look(scan, mid, &a, NULL);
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
        lap_sgp4_result_t r = look(scan, x, &a, NULL);
        if (r == LAP_SGP4_OK) r = look(scan, y, &b, NULL);
        if (r != LAP_SGP4_OK) return r;
        if (a.el_deg < b.el_deg) low = x;
        else high = y;
    }
    pass->peak = (low + high) * 0.5;
    lap_sgp4_look_t a;
    const lap_sgp4_result_t r = look(scan, pass->peak, &a, NULL);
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
        lap_sgp4_result_t r = look(scan, next, &a, &scan->resonance);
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
