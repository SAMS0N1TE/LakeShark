/* lib/lap_c.c under other names beside the PC's own C library. */
#define _USE_MATH_DEFINES
#include <ctype.h>
#include <float.h>
#include <limits.h>
#include <math.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static int bad, ran;
#define CHECK(x) do { ran++; if (!(x)) { if (bad++ < 40) printf("line %d: %s\n", __LINE__, #x); } } while (0)
static uint64_t seed = 88172645463325252u;
static uint32_t rnd(void) { seed ^= seed << 13; seed ^= seed >> 7; seed ^= seed << 17; return (uint32_t)(seed >> 11); }

size_t own_strlcpy(char *, const char *, size_t), own_strlcat(char *, const char *, size_t);
size_t own_strcspn(const char *, const char *), own_strspn(const char *, const char *);
char *own_strsep(char **, const char *), *own_strndup(const char *, size_t), *own_strdup(const char *), *own_stpcpy(char *, const char *);
char *own_strpbrk(const char *, const char *), *own_strtok_r(char *, const char *, char **), *own_strncat(char *, const char *, size_t);
void *own_memchr(const void *, int, size_t);
int own_strcasecmp(const char *, const char *), own_strncasecmp(const char *, const char *, size_t);
extern const char own__ctype_[257];
int own_isalpha(int), own_isupper(int), own_islower(int), own_isdigit(int), own_isxdigit(int), own_isspace(int), own_ispunct(int),
    own_isalnum(int), own_isprint(int), own_isgraph(int), own_iscntrl(int), own_isblank(int), own_toupper(int), own_tolower(int);
unsigned long long own_strtoull(const char *, char **, int);
long long own_strtoll(const char *, char **, int), own_atoll(const char *);
double own_strtod(const char *, char **);
void *own_bsearch(const void *, const void *, size_t, size_t, int (*)(const void *, const void *));
int own_sprintf(char *, const char *, ...), own_sscanf(const char *, const char *, ...), own_rand(void);
void own_srand(unsigned);
struct tm *own_gmtime_r(const time_t *, struct tm *);
float own_truncf(float), own_rintf(float), own_ldexpf(float, int), own_frexpf(float, int *), own_modff(float, float *), own_log2f(float),
    own_log10f(float), own_exp2f(float), own_fdimf(float, float), own_cbrtf(float), own_sinhf(float), own_coshf(float), own_tanhf(float);
long own_lrintf(float), own_lroundf(float), own_lround(double);
double own_fmod(double, double), own_trunc(double), own_floor(double), own_ceil(double), own_round(double), own_fmax(double, double), own_fmin(double, double),
    own_modf(double, double *), own_ldexp(double, int), own_sqrt(double), own_hypot(double, double);

int own___clzsi2(uint32_t), own___clzdi2(uint64_t), own___ctzsi2(uint32_t), own___ctzdi2(uint64_t), own___ffssi2(int),
    own___popcountsi2(uint32_t), own___popcountdi2(uint64_t), own___ffsdi2(int64_t);
float own___floatdisf(int64_t), own___floatundisf(uint64_t), own___powisf2(float, int);
int64_t own___fixsfdi(float); uint64_t own___fixunssfdi(float);
double own___powidf2(double, int);
float _Complex own___mulsc3(float, float, float, float), own___divsc3(float, float, float, float);
double _Complex own___muldc3(double, double, double, double), own___divdc3(double, double, double, double);

static int same(double a, double b) { return (isnan(a) && isnan(b)) || (a == b && signbit(a) == signbit(b)); }
static int near(double a, double b, double by) { return same(a, b) || (isfinite(a) && isfinite(b) && fabs(a - b) <= by * fabs(b)); }
static int cmp(const void *a, const void *b) { return *(const int *)a - *(const int *)b; }
static float anyf(void) { union { uint32_t u; float f; } b; b.u = rnd(); return b.f; }
static double anyd(void) { union { uint64_t u; double f; } b; b.u = (uint64_t)rnd() << 32 | rnd(); return b.f; }

static void text(void)
{
    char a[24], b[24], c[60], d[60];
    for (int i = 0; i < 200000; i++) {
        const int n = rnd() % 12, m = rnd() % 5;
        for (int k = 0; k < n; k++) a[k] = "abAB,; "[rnd() % 7];
        for (int k = 0; k < m; k++) b[k] = "abAB,; "[rnd() % 7];
        a[n] = b[m] = 0;
        CHECK(own_strcspn(a, b) == strcspn(a, b) && own_strspn(a, b) == strspn(a, b) && own_strpbrk(a, b) == strpbrk(a, b));
        const int x = own_strcasecmp(a, b), y = stricmp(a, b), k = rnd() % 6, xn = own_strncasecmp(a, b, k), yn = strnicmp(a, b, k);
        CHECK((x > 0) == (y > 0) && (x < 0) == (y < 0) && (xn > 0) == (yn > 0) && (xn < 0) == (yn < 0));
        CHECK(own_memchr(a, 'b', n) == memchr(a, 'b', n));
        strcpy(c, a); strcpy(d, a);
        char *p = c, *q = NULL, *s = own_strtok_r(c, b, &p), *t = strtok_r(d, b, &q);
        while (s && t) { CHECK(s - c == t - d && !strcmp(s, t)); s = own_strtok_r(NULL, b, &p); t = strtok_r(NULL, b, &q); }
        CHECK(!s && !t);
        strcpy(c, a);
        int parts = 1;
        for (int j = 0; j < n; j++) parts += b[0] && strchr(b, a[j]) != NULL;
        for (p = c; own_strsep(&p, b); ) parts--;
        CHECK(!parts);
        const size_t cap = rnd() % 14;
        memset(c, '#', sizeof(c));
        CHECK(own_strlcpy(c, a, cap) == (size_t)n && (!cap || (!strncmp(c, a, cap - 1) && strlen(c) < cap)) && c[cap] == '#');
        if (cap) {
            snprintf(d, cap, "%s%s", c, b);
            const size_t had = strlen(c);
            CHECK(own_strlcat(c, b, cap) == had + (size_t)m && !strcmp(c, d));
        }
        strcpy(c, a); strcpy(d, a);
        CHECK(!strcmp(own_strncat(c, b, k), strncat(d, b, k)));
        CHECK(own_stpcpy(c, a) == c + n && !strcmp(c, a));
        s = own_strndup(a, k); snprintf(d, (size_t)k + 1, "%s", a); CHECK(!strcmp(s, d)); free(s);
        s = own_strdup(a); CHECK(!strcmp(s, a)); free(s);
    }
    for (int i = 0; i < 128; i++) {
#define SAME(f) CHECK(!own_##f(i) == !f(i))
        SAME(isalpha); SAME(isupper); SAME(islower); SAME(isdigit); SAME(isxdigit); SAME(isspace); SAME(ispunct); SAME(isalnum);
        SAME(isprint); SAME(isgraph); SAME(iscntrl); SAME(isblank);
        CHECK(own_toupper(i) == toupper(i) && own_tolower(i) == tolower(i));
    }
    for (int i = 128; i < 256; i++) CHECK(!own__ctype_[1 + i] && own_toupper(i) == i);
    CHECK(!own__ctype_[0]);
}

static void numbers(void)
{
    char s[80], *e, *g;
    static const char *const ODD[] = {"", " ", "-", "+5x", "0x", "0x1G", "0b1", "09", "  -0x7fffffffffffffff", "9223372036854775807", "9223372036854775808",
        "-9223372036854775808", "-9223372036854775809", "18446744073709551615", "18446744073709551616", "-1", "zz", ".", "1.", ".5", "1e", "1e+", "1e5",
        "-0", "-0.0", "1e400", "1e-400", "1.7976931348623157e308", "2.2250738585072014e-308", "nan", "inf", "-INF", "infinit", "infinity", "1..2", "1.5.2",
        "123456789012345678901234567890", "0.000000000000000000000000001", "-81.380012345678", "28.54001234567891", "1,5", "1e-5e3"};
    for (size_t i = 0; i < sizeof(ODD) / sizeof(*ODD); i++) {
        static const int BASES[] = {0, 8, 10, 16, 36, 2};
        for (int b = 0; b < 6; b++) {
            if (!strncmp(ODD[i], "0b", 2)) continue;    /* newer C reads it as binary */
            if (!strcmp(ODD[i], "0x") && (!BASES[b] || BASES[b] == 16)) {   /* the PC's stops before the 0, C says after it */
                CHECK(own_strtoll("0x", &e, BASES[b]) == 0 && *e == 'x');
                continue;
            }
            CHECK(own_strtoll(ODD[i], &e, BASES[b]) == strtoll(ODD[i], &g, BASES[b]) && e == g);
            CHECK(own_strtoull(ODD[i], &e, BASES[b]) == strtoull(ODD[i], &g, BASES[b]) && e == g);
        }
        if ((ODD[i][1] | 32) == 'x' || strstr(ODD[i], "0x")) continue;
        const double x = own_strtod(ODD[i], &e), y = strtod(ODD[i], &g);
        CHECK(e == g && near(x, y, 4e-16));
    }
    for (int i = 0; i < 200000; i++) {
        const long long v = (long long)((uint64_t)rnd() << 32 | rnd()) >> rnd() % 64;
        snprintf(s, sizeof(s), "%lld", v);
        CHECK(own_atoll(s) == v);
        double d = (double)(int)rnd() / 1e7;            /* a position, a frequency */
        snprintf(s, sizeof(s), "%.7f", d);
        CHECK(own_strtod(s, &e) == strtod(s, NULL) && !*e);
        d = anyd();
        if (!isfinite(d) || fabs(d) < DBL_MIN) continue;
        snprintf(s, sizeof(s), "%.17g", d);
        CHECK(near(own_strtod(s, NULL), d, 3e-15));
    }
    int sorted[50];
    for (int n = 0; n < 50; n++) {
        for (int k = 0; k < n; k++) sorted[k] = k * 2;
        for (int k = -1; k < 2 * n + 1; k++) CHECK(own_bsearch(&k, sorted, n, sizeof(int), cmp) == bsearch(&k, sorted, n, sizeof(int), cmp));
    }
    own_srand(7);
    const int first = own_rand();
    int least = INT_MAX, most = 0, low = 0;
    for (int i = 0; i < 100000; i++) { const int r = own_rand(); if (r < least) least = r; if (r > most) most = r; low += r % 6 == 0; }
    own_srand(7);
    CHECK(own_rand() == first && least >= 0 && most > INT_MAX - 100000 && low > 16000 && low < 17400);
    CHECK(own_sprintf(s, "%d %s %.2f", 5, "x", 1.5) == 8 && !strcmp(s, "5 x 1.50"));
}

static void bits(void)
{
    for (int i = 0; i < 200000; i++) {
        const uint64_t x = ((uint64_t)rnd() << 32 | rnd()) >> rnd() % 64;
        const uint32_t u = (uint32_t)x;
        CHECK(own___popcountdi2(x) == __builtin_popcountll(x) && own___popcountsi2(u) == __builtin_popcount(u) && own___ffssi2((int)u) == __builtin_ffs((int)u));
        if (x) CHECK(own___clzdi2(x) == __builtin_clzll(x) && own___ctzdi2(x) == __builtin_ctzll(x));
        if (u) CHECK(own___clzsi2(u) == __builtin_clz(u) && own___ctzsi2(u) == __builtin_ctz(u));
    }
}

static void scan(void)
{
#define BOTH(src, fmt, type, ...) do { type a[4], b[4]; memset(a, 7, sizeof(a)); memset(b, 7, sizeof(b)); \
    { type *v = a; ra = own_sscanf(src, fmt, __VA_ARGS__); } { type *v = b; rb = sscanf(src, fmt, __VA_ARGS__); } \
    ran++; if (ra != rb || memcmp(a, b, sizeof(a))) { bad++; printf("line %d: \"%s\" \"%s\": %d and %d\n", __LINE__, src, fmt, ra, rb); } } while (0)
    int ra, rb;
    static const char *const SRC[] = {"", "  ", "12", "12,-34", " 12 , 34", "0x1f,010", "abc", "12abc", "- 1", "7 8 9 10", "12:34:56", "100%,5", "3000000000", "+4"};
    for (size_t i = 0; i < sizeof(SRC) / sizeof(*SRC); i++) {
        BOTH(SRC[i], "%d", int, &v[0]);
        BOTH(SRC[i], "%d,%d", int, &v[0], &v[1]);
        BOTH(SRC[i], "%d ,%d", int, &v[0], &v[1]);
        BOTH(SRC[i], "%i,%i", int, &v[0], &v[1]);
        BOTH(SRC[i], "%x%n", int, &v[0], &v[1]);
        BOTH(SRC[i], "%*d %d", int, &v[0]);
        BOTH(SRC[i], "%1d%2d%n", int, &v[0], &v[1], &v[2]);
        BOTH(SRC[i], "%d:%d:%d", int, &v[0], &v[1], &v[2]);
        BOTH(SRC[i], "%d%%,%d", int, &v[0], &v[1]);
        BOTH(SRC[i], "%o", unsigned, &v[0]);
        BOTH(SRC[i], "%hd", short, &v[0]);
        BOTH(SRC[i], "%lld", long long, &v[0]);
        BOTH(SRC[i], "%f", float, &v[0]);
        if (i != 5) BOTH(SRC[i], "%lf,%lf", double, &v[0], &v[1]);
    }
    static const char *const WORDS[] = {"", " one two", "one", "$GPGGA,123519,4807.038", "a]b", "key = some value", "K1ABC>APRS:hi", "x", "ab"};
    for (size_t i = 0; i < sizeof(WORDS) / sizeof(*WORDS); i++) {
        typedef char word[24];
        BOTH(WORDS[i], "%s", word, v[0]);
        BOTH(WORDS[i], "%3s%s", word, v[0], v[1]);
        BOTH(WORDS[i], "%23[^,],%23[0-9],%23[0-9.]", word, v[0], v[1], v[2]);
        BOTH(WORDS[i], "%[a-z] = %[^\n]", word, v[0], v[1]);
        BOTH(WORDS[i], "%[]a]%[^]]", word, v[0], v[1]);
        BOTH(WORDS[i], "%c%2c", word, v[0], v[1]);
        BOTH(WORDS[i], "%[^>]>%*[^:]:%s", word, v[0], v[1]);
    }
}

static void calendar(void)
{
    for (int i = 0; i < 300000; i++) {
        const time_t t = i < 200000 ? (time_t)(rnd() % 4000000000u) + (time_t)(rnd() % 8) * 4000000000 : (time_t)i * 86400 - (i & 1);
        struct tm a;
        const struct tm *b = gmtime(&t);
        own_gmtime_r(&t, &a);
        if (!b) continue;
        CHECK(a.tm_year == b->tm_year && a.tm_mon == b->tm_mon && a.tm_mday == b->tm_mday && a.tm_hour == b->tm_hour && a.tm_min == b->tm_min &&
              a.tm_sec == b->tm_sec && a.tm_wday == b->tm_wday && a.tm_yday == b->tm_yday);
    }
    const time_t before = -1;
    struct tm a;
    own_gmtime_r(&before, &a);
    CHECK(a.tm_year == 69 && a.tm_mon == 11 && a.tm_mday == 31 && a.tm_sec == 59 && a.tm_wday == 3 && a.tm_yday == 364);
}

static void maths(void)
{
    static const double ODD[] = {0, -0.0, 0.5, -0.5, 1.5, 2.5, -2.5, 0.49999999999999994, 1, -1, 1e300, -1e-300, INFINITY, -INFINITY, NAN, 4503599627370497.5, 1e-310};
    for (int i = 0; i < 1000000; i++) {
        const int k = i < 17 ? i : -1;
        const float f = k >= 0 ? (float)ODD[k] : i & 1 ? anyf() : (float)(int)rnd() / 65536.0f;
        const double d = k >= 0 ? ODD[k] : i & 1 ? anyd() : (double)(int)rnd() / 65536.0;
        CHECK(same(own_truncf(f), truncf(f)) && same(own_rintf(f), rintf(f)));
        CHECK(same(own_trunc(d), trunc(d)) && same(own_floor(d), floor(d)) && same(own_ceil(d), ceil(d)));
        CHECK(same(own_round(d), round(d)));
        if (i < 10000) {
            const double y = ODD[i % 17];
            CHECK(same(own_fmod(d, y), fmod(d, y)));
            CHECK(same(own_fmod(d, 10000.), fmod(d, 10000.)));
        }
        if (fabsf(f) < 2e9f) CHECK(own_lrintf(f) == lrintf(f) && own_lroundf(f) == lroundf(f));
        float wf, xf; double wd, xd; int n, m;
        CHECK(same(own_modff(f, &wf), modff(f, &xf)) && same(wf, xf));
        CHECK(same(own_modf(d, &wd), modf(d, &xd)) && same(wd, xd));
        CHECK(same(own_frexpf(f, &n), frexpf(f, &m)) && (n == m || !isfinite(f)));
        if (i % 4) continue;
        CHECK(near(own_sqrt(fabs(d)), sqrt(fabs(d)), 3e-16) && (d >= 0 || isnan(d) || isnan(own_sqrt(d)) || d == 0));
        CHECK(near(own_hypot(d / 4, f), hypot(d / 4, f), 1e-15));
        CHECK(near(own_ldexp(d, (int)(rnd() % 40) - 20), ldexp(d, 0), 1.1e6));
        if (f > 0) CHECK(near(own_log2f(f), log2f(f), 2e-6) || fabsf(own_log2f(f) - log2f(f)) < 2e-7f);
        if (f > 0) CHECK(near(own_log10f(f), log10f(f), 3e-7) || fabsf(own_log10f(f) - log10f(f)) < 2e-7f);
        const float s = (float)((int)(rnd() % 200001) - 100000) / 2000.0f;
        CHECK(near(own_cbrtf(s), cbrtf(s), 2e-7) && near(own_sinhf(s), sinhf(s), 4e-6) && near(own_coshf(s), coshf(s), 4e-6));
        CHECK(near(own_tanhf(s), tanhf(s), 4e-7) && near(own_exp2f(s / 2), exp2f(s / 2), 4e-6));
        CHECK(same(own_fdimf(s, 3), fdimf(s, 3)) && own_fmax(s, 3) == fmax(s, 3) && own_fmin(NAN, s) == s);
    }
    float p = 1;
    for (int i = 0; i <= 10; i++, p *= 10) CHECK(own_log10f(p) == (float)i);
    for (int i = -140; i < 128; i++) CHECK(own_log2f(ldexpf(1, i)) == (float)i && own_ldexpf(1, i) == ldexpf(1, i) && (i < -110 || own_ldexpf(3e-3f, i) == ldexpf(3e-3f, i)));
    for (int i = -1000; i < 1024; i++) CHECK(own_ldexp(0.75, i) == ldexp(0.75, i));
}

static int nearc(double _Complex a, double _Complex b, double by)
{
    const double size = hypot(__real__ b, __imag__ b);
    return hypot(__real__ a - __real__ b, __imag__ a - __imag__ b) <= by * size;
}

/* What the compiler calls by itself. */
static void compiler(void)
{
    static const int64_t EDGE[] = { 0, 1, -1, 16777215, 16777216, 16777217, 16777219, (1ll << 53) - 1, 1ll << 53, (1ll << 53) + 1,
        (1ll << 54) + (1ll << 30) + 1, (1ll << 60) + (1ll << 36), (1ll << 60) + (1ll << 36) + 1, (1ll << 60) + (3ll << 36) - 1, INT64_MAX, INT64_MIN, INT64_MIN + 1 };
    for (int i = 0; i < 400000; i++) {
        const int k = (int)(rnd() & 63);
        const int64_t v = i < (int)(sizeof(EDGE) / sizeof(*EDGE)) ? EDGE[i] : (int64_t)(((uint64_t)rnd() << 32 | rnd()) >> k);
        CHECK(own___floatdisf(v) == (float)v && own___floatundisf((uint64_t)v) == (float)(uint64_t)v);
        CHECK(own___ffsdi2(v) == __builtin_ffsll(v));
        const float f = ldexpf((float)((int)rnd() >> 8), (int)(rnd() % 38));
        if (fabsf(f) < 9e18f) CHECK(own___fixsfdi(f) == (int64_t)f);
        if (f >= 0 && f < 1.8e19f) CHECK(own___fixunssfdi(f) == (uint64_t)f);
        const double a = (int)rnd() / 1e8, b = (int)rnd() / 1e8, c = (int)rnd() / 1e8 + .001, d = (int)rnd() / 1e8;
        const int n = (int)(rnd() % 21) - 10;
        CHECK(near(own___powidf2(c, n), pow(c, n), 1e-14) && near(own___powisf2((float)c, n), pow((float)c, n), 2e-6));
        double _Complex p, q; __real__ p = a; __imag__ p = b; __real__ q = c; __imag__ q = d;
        CHECK(nearc(own___muldc3(a, b, c, d), p * q, 1e-15) && nearc(own___divdc3(a, b, c, d), p / q, 1e-14));
        CHECK(nearc(own___mulsc3((float)a, (float)b, (float)c, (float)d), p * q, 1e-6) && nearc(own___divsc3((float)a, (float)b, (float)c, (float)d), p / q, 1e-6));
    }
}

int main(void)
{
    text(); numbers(); bits(); scan(); calendar(); maths(); compiler();
    printf("%d checks, %d bad\n", ran, bad);
    return bad != 0;
}
