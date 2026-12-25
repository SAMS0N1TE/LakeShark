/* The Astronomical Almanac's low-precision formulae for the sun and the moon,
   J2000 places for the stars. Checked against ls_sun.c and published almanac
   values in tests/test_stars.c. */
#include "lap_stars.h"
#include <math.h>

#define RAD (3.14159265f / 180.0f)

/* Only this and the day count need doubles (thousands of turns since 2000); an
   angle inside one turn is good to a hundredth of a second as a float. */
static float wrap(double d, double m) { d -= (int)(d / m) * m; return (float)(d < 0 ? d + m : d); }
static double days(int64_t utc) { return (double)utc / 86400.0 + 2440587.5 - 2451545.0; }

/* Right ascension and declination (radians) to where it stands. */
static lap_stars_pos_t place(double n, double lat, double lon, float ra, float dec)
{
    const float turn = wrap((18.697374558 + 24.06570982441908 * n) * 15.0 + lon, 360.0);
    const float ha = turn * RAD - ra, phi = (float)lat * RAD;
    const float up = sinf(phi) * sinf(dec) + cosf(phi) * cosf(dec) * cosf(ha);
    const float east = -sinf(ha) * cosf(dec), north = sinf(dec) * cosf(phi) - cosf(dec) * sinf(phi) * cosf(ha);
    lap_stars_pos_t p = { wrap(atan2f(east, north) / RAD, 360.0), atan2f(up, sqrtf(east * east + north * north)) / RAD };
    return p;
}

/* Air lifts what is low by up to half a degree. */
static float lifted(float el)
{
    if (el < -1.0f) return el;
    return el + 1.02f / tanf((el + 10.3f / (el + 5.11f)) * RAD) / 60;
}

/* The sun's ecliptic longitude, degrees. */
static float sun_lambda(double n)
{
    const float g = wrap(357.528 + 0.9856003 * n, 360.0) * RAD;
    return wrap(280.460 + 0.9856474 * n + (double)(1.915f * sinf(g) + 0.020f * sinf(2 * g)), 360.0);
}

static void equatorial(double n, float lambda, float beta, float *ra, float *dec)
{
    const float eps = (23.439f - 0.0000004f * (float)n) * RAD;
    *ra = atan2f(sinf(lambda) * cosf(eps) - tanf(beta) * sinf(eps), cosf(lambda));
    *dec = asinf(sinf(beta) * cosf(eps) + cosf(beta) * sinf(eps) * sinf(lambda));
}

/* Without the air, as almanacs give the height of sunrise. */
static lap_stars_pos_t sun(int64_t utc, double lat, double lon)
{
    const double n = days(utc);
    float ra, dec;
    equatorial(n, sun_lambda(n) * RAD, 0, &ra, &dec);
    return place(n, lat, lon, ra, dec);
}

lap_stars_pos_t lap_stars_sun(int64_t utc, double lat, double lon)
{
    lap_stars_pos_t p = sun(utc, lat, lon);
    p.el = lifted(p.el);
    return p;
}

lap_stars_moon_t lap_stars_moon(int64_t utc, double lat, double lon)
{
    const double n = days(utc), t = n / 36525.0;
#define S(a, b) sinf(wrap((a) + (b) * t, 360.0) * RAD)
#define C(a, b) cosf(wrap((a) + (b) * t, 360.0) * RAD)
    const float lambda = wrap(218.32 + 481267.881 * t + (double)(6.29f * S(135.0, 477198.87) - 1.27f * S(259.3, -413335.36)
        + 0.66f * S(235.7, 890534.22) + 0.21f * S(269.9, 954397.74) - 0.19f * S(357.5, 35999.05) - 0.11f * S(186.5, 966404.03)), 360.0);
    const float beta = 5.13f * S(93.3, 483202.02) + 0.28f * S(228.2, 960400.89) - 0.28f * S(318.3, 6003.15) - 0.17f * S(217.6, -407332.21);
    const float par = 0.9508f + 0.0518f * C(135.0, 477198.87) + 0.0095f * C(259.3, -413335.36)
        + 0.0078f * C(235.7, 890534.22) + 0.0028f * C(269.9, 954397.74);
#undef S
#undef C
    float ra, dec;
    equatorial(n, lambda * RAD, beta * RAD, &ra, &dec);
    const lap_stars_pos_t p = place(n, lat, lon, ra, dec);
    const float ahead = wrap((double)(lambda - sun_lambda(n)), 360.0);
    lap_stars_moon_t m;
    m.az = p.az;
    m.el = lifted(p.el - par * cosf(p.el * RAD));   /* it is near: seen from here it hangs lower */
    m.lit = (1 - cosf(ahead * RAD) * cosf(beta * RAD)) / 2;
    m.waxing = ahead < 180;
    return m;
}

/* Right ascension and declination in hundredths of a degree, magnitude in
   hundredths. */
typedef struct { const char *name; uint16_t ra; int16_t dec, mag; uint8_t warm; } star_t;
static const star_t STAR[] = {
    /* 0  the Dipper */
    { "DUBHE", 16593, 6175, 179, 1 }, { "MERAK", 16546, 5638, 237, 0 }, { "PHECDA", 17846, 5369, 244, 0 },
    { "MEGREZ", 18386, 5703, 331, 0 }, { "ALIOTH", 19351, 5596, 177, 0 }, { "MIZAR", 20098, 5493, 223, 0 },
    { "ALKAID", 20689, 4931, 186, 2 },
    /* 7  the Little Dipper's ends */
    { "POLARIS", 3795, 8926, 198, 0 }, { "KOCHAB", 22268, 7416, 208, 1 },
    /* 9  Cassiopeia */
    { "CAPH", 229, 5915, 227, 0 }, { "SCHEDAR", 1013, 5654, 224, 1 }, { "NAVI", 1418, 6072, 247, 2 },
    { "RUCHBAH", 2145, 6024, 268, 0 }, { "SEGIN", 2860, 6367, 337, 2 },
    /* 14 Orion */
    { "BETELGEUSE", 8879, 741, 50, 1 }, { "RIGEL", 7863, -820, 13, 2 }, { "BELLATRIX", 8128, 635, 164, 2 },
    { "SAIPH", 8694, -967, 209, 2 }, { "MINTAKA", 8300, -30, 223, 2 }, { "ALNILAM", 8405, -120, 169, 2 },
    { "ALNITAK", 8519, -194, 177, 2 },
    /* 21 the winter stars */
    { "SIRIUS", 10129, -1672, -146, 0 }, { "PROCYON", 11483, 522, 34, 0 }, { "POLLUX", 11633, 2803, 114, 1 },
    { "CASTOR", 11365, 3189, 158, 0 }, { "ALDEBARAN", 6898, 1651, 85, 1 }, { "CAPELLA", 7917, 4600, 8, 0 },
    { "ELNATH", 8157, 2861, 165, 2 }, { "ALHENA", 9943, 1640, 193, 0 }, { "MENKALINAN", 8988, 4495, 190, 0 },
    { "ALCYONE", 5687, 2411, 287, 2 }, { "MIRFAK", 5108, 4986, 179, 0 }, { "ALGOL", 4704, 4096, 212, 2 },
    { "ADHARA", 10466, -2897, 150, 2 }, { "MIRZAM", 9567, -1796, 198, 2 }, { "WEZEN", 10710, -2639, 184, 0 },
    /* 36 Leo, Virgo, Bootes */
    { "REGULUS", 15209, 1197, 135, 2 }, { "ALGIEBA", 15499, 1984, 208, 1 }, { "DENEBOLA", 17726, 1457, 213, 0 },
    { "ZOSMA", 16853, 2052, 256, 0 }, { "SPICA", 20130, -1116, 97, 2 }, { "ARCTURUS", 21392, 1918, -5, 1 },
    { "IZAR", 22125, 2707, 237, 1 }, { "ALPHECCA", 23367, 2671, 223, 0 }, { "ALPHARD", 14190, -866, 198, 1 },
    /* 45 the summer triangle */
    { "VEGA", 27923, 3878, 3, 0 }, { "DENEB", 31036, 4528, 125, 0 }, { "ALTAIR", 29770, 887, 76, 0 },
    { "SADR", 30556, 4026, 220, 0 }, { "ALBIREO", 29268, 2796, 308, 1 }, { "GIENAH", 31155, 3397, 246, 1 },
    { "FAWARIS", 29624, 4513, 287, 0 }, { "RASALHAGUE", 26373, 1256, 207, 0 },
    /* 53 Scorpius and Sagittarius */
    { "ANTARES", 24735, -2643, 96, 1 }, { "DSCHUBBA", 24008, -2262, 232, 2 }, { "SHAULA", 26340, -3710, 163, 2 },
    { "SARGAS", 26433, -4300, 187, 0 }, { "LARAWAG", 25254, -3429, 229, 1 }, { "KAUS AUSTRALIS", 27604, -3438, 185, 0 },
    { "NUNKI", 28382, -2630, 202, 2 },
    /* 60 Pegasus, Andromeda, the autumn */
    { "ALPHERATZ", 210, 2909, 206, 2 }, { "SCHEAT", 34594, 2808, 242, 1 }, { "MARKAB", 34619, 1521, 248, 0 },
    { "ALGENIB", 331, 1518, 283, 2 }, { "MIRACH", 1743, 3562, 205, 1 }, { "ALMACH", 3097, 4233, 226, 1 },
    { "HAMAL", 3179, 2346, 200, 1 }, { "DIPHDA", 1090, -1799, 204, 1 }, { "FOMALHAUT", 34441, -2962, 116, 0 },
    /* 69 the south */
    { "CANOPUS", 9599, -5270, -74, 0 }, { "ACHERNAR", 2443, -5724, 46, 2 }, { "RIGIL KENT", 21990, -6083, -27, 0 },
    { "HADAR", 21096, -6037, 61, 2 }, { "ACRUX", 18665, -6310, 76, 2 }, { "MIMOSA", 19193, -5969, 125, 2 },
    { "GACRUX", 18779, -5711, 164, 1 }, { "IMAI", 18379, -5875, 279, 2 },
};
#define N ((int)(sizeof(STAR) / sizeof(STAR[0])))

static const uint8_t LINE[][2] = {
    { 0, 1 }, { 1, 2 }, { 2, 3 }, { 3, 0 }, { 3, 4 }, { 4, 5 }, { 5, 6 },
    { 9, 10 }, { 10, 11 }, { 11, 12 }, { 12, 13 },
    { 14, 16 }, { 14, 20 }, { 16, 18 }, { 18, 19 }, { 19, 20 }, { 18, 15 }, { 20, 17 },
    { 23, 24 }, { 26, 29 }, { 29, 27 }, { 25, 27 }, { 21, 34 }, { 21, 35 }, { 35, 33 },
    { 36, 37 }, { 37, 39 }, { 39, 38 }, { 38, 36 }, { 41, 42 },
    { 46, 48 }, { 48, 49 }, { 48, 50 }, { 48, 51 },
    { 54, 53 }, { 53, 57 }, { 57, 56 }, { 56, 55 }, { 58, 59 },
    { 60, 61 }, { 61, 62 }, { 62, 63 }, { 63, 60 }, { 60, 64 }, { 64, 65 },
    { 73, 75 }, { 74, 76 }, { 71, 72 },
};
bool lap_stars_line(int i, uint8_t *a, uint8_t *b)
{
    if (i < 0 || i >= (int)(sizeof(LINE) / sizeof(LINE[0]))) return false;
    *a = LINE[i][0]; *b = LINE[i][1];
    return true;
}

int lap_stars_up(int64_t utc, double lat, double lon, lap_star_t *out, int max)
{
    const double n = days(utc);
    int k = 0;
    for (int i = 0; i < N; i++) {
        const star_t *s = &STAR[i];
        const lap_stars_pos_t p = place(n, lat, lon, s->ra / 100.0f * RAD, s->dec / 100.0f * RAD);
        const float el = lifted(p.el);
        if (el <= 0) continue;
        const lap_star_t v = { s->name, p.az, el, s->mag / 100.0f, s->warm, (uint8_t)i };
        int at = k;
        while (at > 0 && out[at - 1].mag > v.mag) at--;
        if (at >= max) continue;
        if (k < max) k++;
        for (int j = k - 1; j > at; j--) out[j] = out[j - 1];
        out[at] = v;
    }
    return k;
}

int64_t lap_stars_sun_at(int64_t utc, double lat, double lon, float el, bool rising)
{
    float last = sun(utc, lat, lon).el - el;
    for (int64_t t = utc + 300; t <= utc + 86400 + 300; t += 300) {
        const float now = sun(t, lat, lon).el - el;
        if (rising ? last < 0 && now >= 0 : last > 0 && now <= 0)
            return t - (int)(300 * now / (now - last));
        last = now;
    }
    return 0;
}
