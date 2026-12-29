/* C calls for apps. lap_c.h. What is exact and what is not: docs/C_CALLS.md.
   Tests: tests/test_c_calls.py runs every one against the PC's own C library
   under other names (LAP_C_TEST). */
#include "lap_c.h"

#if defined(LAP_C_TEST) || defined(__riscv) || defined(_WIN32)
#include <ctype.h>
#include <float.h>
#include <limits.h>
#include <math.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* Weak: an app that brings its own keeps it. */
#ifdef LAP_C_TEST
#define N(name) own_##name
#define C
#else
#define N(name) name
#define C __attribute__((weak))
#endif

/* ---- the five a PC lacks as well ---------------------------------------- */

C size_t N(strlcpy)(char *out, const char *in, size_t cap)
{
    const size_t n = strlen(in);
    if (cap) {
        const size_t k = n < cap ? n : cap - 1;
        memcpy(out, in, k);
        out[k] = 0;
    }
    return n;
}

C size_t N(strlcat)(char *out, const char *in, size_t cap)
{
    size_t at = 0;
    while (at < cap && out[at]) at++;
    return at + (at < cap ? N(strlcpy)(out + at, in, cap - at) : strlen(in));
}

static bool in_set(const char *set, char c)
{
    for (; *set; set++) if (*set == c) return true;
    return false;
}

C char *N(strsep)(char **at, const char *set)
{
    char *s = *at, *p = s;
    if (!s) return NULL;
    while (*p && !in_set(set, *p)) p++;
    *at = *p ? p + 1 : NULL;
    *p = 0;
    return s;
}

C char *N(strndup)(const char *s, size_t n)
{
    size_t k = 0;
    while (k < n && s[k]) k++;
    char *out = malloc(k + 1);
    if (out) { memcpy(out, s, k); out[k] = 0; }
    return out;
}

C char *N(stpcpy)(char *out, const char *in)
{
    const size_t n = strlen(in);
    return (char *)memcpy(out, in, n + 1) + n;
}

#if defined(LAP_C_TEST) || defined(__riscv)
/* ---- text ---------------------------------------------------------------- */

#undef toupper
#undef tolower
C int N(toupper)(int c) { return c >= 'a' && c <= 'z' ? c - 32 : c; }
C int N(tolower)(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }

/* What the board's ctype.h macros look things up in: the C locale. */
#ifndef __riscv
#define _U 1
#define _L 2
#define _N 4
#define _S 8
#define _P 16
#define _C 32
#define _X 64
#define _B 128
#endif
#define R4(x) x, x, x, x
#define R8(x) R4(x), R4(x)
#define UP _U
#define LO _L
C const char N(_ctype_)[1 + 256] = {
    0,
    R8(_C), _C, _C | _S, _C | _S, _C | _S, _C | _S, _C | _S, _C, _C, R8(_C), R8(_C),
    (char)(_S | _B), R8(_P), R4(_P), _P, _P, _P,
    R8(_N), _N, _N, _P, _P, _P, _P, _P, _P,
    _P, UP | _X, UP | _X, UP | _X, UP | _X, UP | _X, UP | _X, UP, R8(UP), R8(UP), UP, UP, UP, _P, _P, _P, _P, _P,
    _P, LO | _X, LO | _X, LO | _X, LO | _X, LO | _X, LO | _X, LO, R8(LO), R8(LO), LO, LO, LO, _P, _P, _P, _P, _C,
};
#undef isalpha
#undef isupper
#undef islower
#undef isdigit
#undef isxdigit
#undef isspace
#undef ispunct
#undef isalnum
#undef isprint
#undef isgraph
#undef iscntrl
#undef isblank
#define IS(name, bits) C int N(name)(int c) { return N(_ctype_)[1 + (uint8_t)c] & (bits); }
IS(isalpha, _U | _L)
IS(isupper, _U)
IS(islower, _L)
IS(isdigit, _N)
IS(isxdigit, _X | _N)
IS(isspace, _S)
IS(ispunct, _P)
IS(isalnum, _U | _L | _N)
IS(isprint, _P | _U | _L | _N | _B)
IS(isgraph, _P | _U | _L | _N)
IS(iscntrl, _C)
C int N(isblank)(int c) { return c == ' ' || c == '\t'; }

static size_t span(const char *s, const char *set, bool in)
{
    size_t n = 0;
    while (s[n] && in_set(set, s[n]) == in) n++;
    return n;
}
C size_t N(strcspn)(const char *s, const char *set) { return span(s, set, false); }
C size_t N(strspn)(const char *s, const char *set) { return span(s, set, true); }

C char *N(strpbrk)(const char *s, const char *set)
{
    s += span(s, set, false);
    return *s ? (char *)s : NULL;
}

C int N(strncasecmp)(const char *a, const char *b, size_t n)
{
    for (; n; a++, b++, n--) {
        const int d = N(tolower)((uint8_t)*a) - N(tolower)((uint8_t)*b);
        if (d || !*a) return d;
    }
    return 0;
}
C int N(strcasecmp)(const char *a, const char *b) { return N(strncasecmp)(a, b, INT_MAX); }

C char *N(strtok_r)(char *s, const char *set, char **at)
{
    if (!s) s = *at;
    if (!s) return NULL;
    s += span(s, set, true);
    if (!*s) { *at = NULL; return NULL; }
    char *end = s + span(s, set, false);
    *at = *end ? end + 1 : NULL;
    *end = 0;
    return s;
}
C char *N(strtok)(char *s, const char *set) { static char *at; return N(strtok_r)(s, set, &at); }

C char *N(strdup)(const char *s) { return N(strndup)(s, INT_MAX); }

C char *N(strncat)(char *out, const char *in, size_t n)
{
    char *p = out + strlen(out);
    for (; n && *in; n--) *p++ = *in++;
    *p = 0;
    return out;
}

C void *N(memchr)(const void *s, int c, size_t n)
{
    const uint8_t *p = s;
    for (; n; n--, p++) if (*p == (uint8_t)c) return (void *)p;
    return NULL;
}

C int N(strcoll)(const char *a, const char *b) { return strcmp(a, b); }

/* ---- numbers ------------------------------------------------------------- */

static uint64_t whole(const char *s, char **end, int base, bool *neg, bool *over)
{
    const char *p = s, *got = s;
    while (*p == ' ' || (*p >= '\t' && *p <= '\r')) p++;
    *neg = *p == '-';
    *over = false;
    if (*p == '-' || *p == '+') p++;
    if ((base == 0 || base == 16) && p[0] == '0' && (p[1] | 32) == 'x') {
        const char h = p[2] | 32;
        if ((p[2] >= '0' && p[2] <= '9') || (h >= 'a' && h <= 'f')) { p += 2; base = 16; }
    }
    if (!base) base = *p == '0' ? 8 : 10;
    uint64_t v = 0;
    for (;; p++) {
        const char c = *p | 32;
        const int d = *p >= '0' && *p <= '9' ? *p - '0' : c >= 'a' && c <= 'z' ? c - 'a' + 10 : 99;
        if (d >= base) break;
        got = p + 1;
        if (v > (UINT64_MAX - (unsigned)d) / (unsigned)base) *over = true;
        else v = v * (unsigned)base + (unsigned)d;
    }
    if (end) *end = (char *)got;
    return v;
}

C unsigned long long N(strtoull)(const char *s, char **end, int base)
{
    bool neg, over;
    const uint64_t v = whole(s, end, base, &neg, &over);
    return over ? ULLONG_MAX : neg ? 0 - v : v;
}

C long long N(strtoll)(const char *s, char **end, int base)
{
    bool neg, over;
    const uint64_t v = whole(s, end, base, &neg, &over);
    if (neg) return over || v > (uint64_t)LLONG_MAX + 1 ? LLONG_MIN : (long long)(0 - v);
    return over || v > LLONG_MAX ? LLONG_MAX : (long long)v;
}

C long N(atol)(const char *s) { return strtol(s, NULL, 10); }
C long long N(atoll)(const char *s) { return N(strtoll)(s, NULL, 10); }
C long N(labs)(long v) { return v < 0 ? -v : v; }
C long long N(llabs)(long long v) { return v < 0 ? -v : v; }
C div_t N(div)(int a, int b) { return (div_t){a / b, a % b}; }

/* Right to the last bit up to 15 digits and 10^22, a few units of the last
   place beyond. No hexadecimal floats. */
C double N(strtod)(const char *s, char **end)
{
    const char *p = s;
    while (*p == ' ' || (*p >= '\t' && *p <= '\r')) p++;
    const bool neg = *p == '-';
    if (*p == '-' || *p == '+') p++;
    if (!N(strncasecmp)(p, "inf", 3) || !N(strncasecmp)(p, "nan", 3)) {
        const double v = (*p | 32) == 'i' ? (double)INFINITY : (double)NAN;
        p += !N(strncasecmp)(p, "infinity", 8) ? 8 : 3;
        if (end) *end = (char *)p;
        return neg ? -v : v;
    }
    uint64_t m = 0;
    int e = 0;
    bool any = false, dot = false;
    for (;; p++) {
        if (*p == '.' && !dot) { dot = true; continue; }
        if (*p < '0' || *p > '9') break;
        any = true;
        if (m < (UINT64_MAX - 9) / 10) { m = m * 10 + (unsigned)(*p - '0'); e -= dot; }
        else e += !dot;
    }
    if (!any) { if (end) *end = (char *)s; return 0; }
    if ((*p | 32) == 'e') {
        const char *q = p + 1;
        const bool down = *q == '-';
        if (*q == '-' || *q == '+') q++;
        if (*q >= '0' && *q <= '9') {
            int x = 0;
            for (; *q >= '0' && *q <= '9'; q++) if (x < 10000) x = x * 10 + (*q - '0');
            e += down ? -x : x;
            p = q;
        }
    }
    if (end) *end = (char *)p;
    double v = (double)m;
    if (m) {
        while (e >= 22) { v *= 1e22; e -= 22; if (v > DBL_MAX) break; }
        while (e <= -22) { v /= 1e22; e += 22; if (v == 0) break; }
        double t = 1;
        for (int i = e < 0 ? -e : e; i > 0 && i < 22; i--) t *= 10;
        v = e < 0 ? v / t : v * t;
    }
    return neg ? -v : v;
}
C double N(atof)(const char *s) { return N(strtod)(s, NULL); }

C void *N(bsearch)(const void *key, const void *base, size_t n, size_t size, int (*cmp)(const void *, const void *))
{
    const char *at = base;
    while (n) {
        const char *mid = at + n / 2 * size;
        const int d = cmp(key, mid);
        if (!d) return (void *)mid;
        if (d > 0) { at = mid + size; n -= n / 2 + 1; }
        else n /= 2;
    }
    return NULL;
}

/* Repeatable, as C has it. lap_random() is the board's real one. */
static uint64_t s_rand = 1;
C void N(srand)(unsigned seed) { s_rand = seed; }
C int N(rand)(void)
{
    s_rand = s_rand * 6364136223846793005u + 1;
    return (int)(s_rand >> 33);
}

/* ---- printing and reading ------------------------------------------------ */

C int N(vsprintf)(char *out, const char *f, va_list ap) { return vsnprintf(out, INT_MAX, f, ap); }
C int N(sprintf)(char *out, const char *f, ...)
{
    va_list ap;
    va_start(ap, f);
    const int n = vsnprintf(out, INT_MAX, f, ap);
    va_end(ap);
    return n;
}

/* d i u x X o p, a A e E f F g G, c s [ n and %%, with *, a width and hh h l
   ll j z t. No long double. A number is read to 63 characters. */
C int N(vsscanf)(const char *s, const char *f, va_list ap)
{
    const char *const from = s;
    int got = 0;
#define SPACE(c) ((c) == ' ' || ((c) >= '\t' && (c) <= '\r'))
    for (; *f; f++) {
        if (SPACE(*f)) { while (SPACE(*s)) s++; continue; }
        if (*f != '%' || f[1] == '%') {
            if (*f == '%') { f++; while (SPACE(*s)) s++; }
            if (*s != *f) return *s || got ? got : EOF;
            s++;
            continue;
        }
        f++;
        const bool skip = *f == '*';
        if (skip) f++;
        size_t width = 0;
        while (*f >= '0' && *f <= '9') width = width * 10 + (size_t)(*f++ - '0');
        int size = 0;           /* -2 hh, -1 h, 1 l, 2 ll */
        for (;; f++) {
            if (*f == 'h') size--;
            else if (*f == 'l') size++;
            else if (*f == 'j') size = 2;
            else if (*f == 'z' || *f == 't') size = sizeof(size_t) > sizeof(long) ? 2 : 1;
            else break;
        }
        const char k = *f;
        if (k == 'n') {
            if (!skip) *va_arg(ap, int *) = (int)(s - from);
            continue;
        }
        if (k != 'c' && k != '[') while (SPACE(*s)) s++;
        if (!*s) return got ? got : EOF;
        if (k == 'c' || k == 's' || k == '[') {
            const char *set = f + 1, *stop = set;
            bool not = false;
            if (k == '[') {
                if (*set == '^') { not = true; set++; }
                stop = set + (*set == ']');
                while (*stop && *stop != ']') stop++;
                if (!*stop) return got;
                f = stop;
            }
            char *out = skip ? NULL : va_arg(ap, char *);
            size_t n = 0;
            const size_t most = width ? width : k == 'c' ? 1 : SIZE_MAX;
            for (; n < most && s[n]; n++) {
                if (k == 's' && SPACE(s[n])) break;
                if (k == '[') {
                    bool in = false;
                    for (const char *q = set; q < stop; q++) {
                        if (q + 2 < stop && q[1] == '-') {
                            in |= (uint8_t)s[n] >= (uint8_t)q[0] && (uint8_t)s[n] <= (uint8_t)q[2];
                            q += 2;
                        } else in |= *q == s[n];
                    }
                    if (in == not) break;
                }
                if (out) out[n] = s[n];
            }
            if (!n || (k == 'c' && n < most)) return got ? got : k == 'c' && n ? EOF : got;
            if (out && k != 'c') out[n] = 0;
            s += n;
        } else {
            char part[64];
            size_t n = 0;
            for (; n < sizeof(part) - 1 && (!width || n < width) && s[n]; n++) part[n] = s[n];
            part[n] = 0;
            char *end = part;
            if (k == 'd' || k == 'i' || k == 'u' || k == 'x' || k == 'X' || k == 'o' || k == 'p') {
                const int base = k == 'i' ? 0 : k == 'o' ? 8 : k == 'd' || k == 'u' ? 10 : 16;
                const unsigned long long v = k == 'd' || k == 'i' ? (unsigned long long)N(strtoll)(part, &end, base)
                                                                  : N(strtoull)(part, &end, base);
                if (end == part) return got;
                if (skip) { }
                else if (k == 'p') *va_arg(ap, void **) = (void *)(uintptr_t)v;
                else if (size <= -2) *va_arg(ap, char *) = (char)v;
                else if (size == -1) *va_arg(ap, short *) = (short)v;
                else if (size == 0) *va_arg(ap, int *) = (int)v;
                else if (size == 1) *va_arg(ap, long *) = (long)v;
                else *va_arg(ap, long long *) = (long long)v;
            } else if (k && in_set("aAeEfFgG", k)) {
                const double v = N(strtod)(part, &end);
                if (end == part) return got;
                if (skip) { }
                else if (size == 0) *va_arg(ap, float *) = strtof(part, NULL);
                else *va_arg(ap, double *) = v;
            } else return got;
            s += end - part;
        }
        got += !skip;
    }
    return got;
#undef SPACE
}
C int N(sscanf)(const char *s, const char *f, ...)
{
    va_list ap;
    va_start(ap, f);
    const int n = N(vsscanf)(s, f, ap);
    va_end(ap);
    return n;
}

/* ---- the calendar, UTC (lap_time() has the seconds) ---------------------- */

C struct tm *N(gmtime_r)(const time_t *at, struct tm *out)
{
    int64_t days = (int64_t)*at / 86400;
    int32_t sec = (int32_t)((int64_t)*at % 86400);
    if (sec < 0) { sec += 86400; days--; }
    memset(out, 0, sizeof(*out));
    out->tm_hour = sec / 3600;
    out->tm_min = sec / 60 % 60;
    out->tm_sec = sec % 60;
    const int64_t week = (days + 4) % 7;
    out->tm_wday = (int)(week < 0 ? week + 7 : week);
    const int64_t z = days + 719468, era = (z >= 0 ? z : z - 146096) / 146097;     /* years from March */
    const uint32_t doe = (uint32_t)(z - era * 146097);
    const uint32_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const uint32_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100), mp = (5 * doy + 2) / 153;
    const int64_t y = (int64_t)yoe + era * 400 + (mp >= 10);
    const bool leap = (y % 4 == 0 && y % 100) || y % 400 == 0;
    out->tm_mday = (int)(doy - (153 * mp + 2) / 5) + 1;
    out->tm_mon = (int)(mp < 10 ? mp + 2 : mp - 10);
    out->tm_year = (int)(y - 1900);
    out->tm_yday = (int)(mp >= 10 ? doy - 306 : doy + 59 + leap);
    return out;
}

/* ---- arithmetic ---------------------------------------------------------- */

/* What __builtin_clz, ctz, popcount and ffs call: libgcc's own cannot be
   linked into an app (its tables are not position independent). */
C int N(__clzsi2)(uint32_t x)
{
    int n = 0;
    for (int k = 16; k; k /= 2) if (!(x >> (32 - k))) { n += k; x <<= k; }
    return n;
}
C int N(__clzdi2)(uint64_t x) { return x >> 32 ? N(__clzsi2)((uint32_t)(x >> 32)) : 32 + N(__clzsi2)((uint32_t)x); }
C int N(__ctzsi2)(uint32_t x) { return 31 - N(__clzsi2)(x & -x); }
C int N(__ctzdi2)(uint64_t x) { return (uint32_t)x ? N(__ctzsi2)((uint32_t)x) : 32 + N(__ctzsi2)((uint32_t)(x >> 32)); }
C int N(__ffssi2)(int x) { return x ? N(__ctzsi2)((uint32_t)x) + 1 : 0; }
C int N(__popcountsi2)(uint32_t x)
{
    x -= x >> 1 & 0x55555555u;
    x = (x & 0x33333333u) + (x >> 2 & 0x33333333u);
    return (int)(((x + (x >> 4)) & 0x0f0f0f0fu) * 0x01010101u >> 24);
}
C int N(__popcountdi2)(uint64_t x) { return N(__popcountsi2)((uint32_t)x) + N(__popcountsi2)((uint32_t)(x >> 32)); }

typedef union { float f; uint32_t u; } bits_t;
typedef union { double d; uint64_t u; } dbits_t;

C float N(truncf)(float x)
{
    bits_t b = {x};
    const int e = (int)(b.u >> 23 & 255) - 127;
    if (e >= 23) return x;
    b.u &= e < 0 ? 0x80000000u : ~(0x7fffffu >> e);
    return b.f;
}
C float N(rintf)(float x)         /* halves to the even one */
{
    if (!(fabsf(x) < 8388608.0f)) return x;
    const volatile float up = x + copysignf(8388608.0f, x);
    return copysignf(up - copysignf(8388608.0f, x), x);
}
C float N(nearbyintf)(float x) { return N(rintf)(x); }
C long N(lrintf)(float x) { return (long)N(rintf)(x); }
C long N(lroundf)(float x) { return (long)roundf(x); }

C float N(ldexpf)(float x, int n)
{
    for (; n > 127; n -= 127) { x *= 0x1p127f; if (n > 400) n = 400; }
    for (; n < -126; n += 126) { x *= 0x1p-126f; if (n < -400) n = -400; }
    return x * ((bits_t){.u = (uint32_t)(n + 127) << 23}).f;
}
C float N(frexpf)(float x, int *n)
{
    *n = 0;
    if (x == 0 || !isfinite(x)) return x;
    if (fabsf(x) < FLT_MIN) { x *= 0x1p25f; *n = -25; }
    bits_t b = {x};
    *n += (int)(b.u >> 23 & 255) - 126;
    b.u = (b.u & 0x807fffffu) | 126u << 23;
    return b.f;
}
C float N(modff)(float x, float *whole_part)
{
    *whole_part = N(truncf)(x);
    return copysignf(isinf(x) ? 0 : x - *whole_part, x);
}
C float N(log2f)(float x)
{
    int n;
    const float m = N(frexpf)(x, &n);
    if (m == 0.5f) return (float)(n - 1);
    return !isfinite(x) || x <= 0 ? logf(x) : (float)((double)n + (double)logf(m) * 1.4426950408889634);
}
C float N(log10f)(float x)
{
    const float y = (float)((double)logf(x) * 0.43429448190325183), w = roundf(y);
    if (fabsf(y - w) < 1e-5f && w >= 0 && w < 11) {        /* a power of ten is that power */
        double t = 1;
        for (int i = (int)w; i; i--) t *= 10;
        if ((double)x == t) return w;
    }
    return y;
}
C float N(exp2f)(float x) { return powf(2, x); }
C float N(fdimf)(float a, float b) { return a > b ? a - b : a <= b ? 0 : a + b; }
C float N(cbrtf)(float x)
{
    if (x == 0 || !isfinite(x)) return x;
    const double a = fabsf(x);
    double y = powf((float)a, 1.0f / 3.0f);
    y -= (y * y * y - a) / (3 * y * y);
    return copysignf((float)y, x);
}
C float N(sinhf)(float x)
{
    const double e = expf(fabsf(x));
    if (fabsf(x) < 0.5f) return (float)(x * (1.0 + (double)x * x / 6 * (1.0 + (double)x * x / 20 * (1.0 + (double)x * x / 42))));
    return copysignf((float)((e - 1 / e) / 2), x);
}
C float N(coshf)(float x) { const double e = expf(fabsf(x)); return (float)((e + 1 / e) / 2); }
C float N(tanhf)(float x)
{
    if (isnan(x)) return x;
    return fabsf(x) > 10 ? copysignf(1, x) : (float)((double)N(sinhf)(x) / (double)N(coshf)(x));
}

/* Subtract whole binary multiples, largest first. Dividing and truncating
   the quotient would lose low bits for long intervals and small periods. */
C double N(fmod)(double x, double y)
{
    if (!isfinite(x) || isnan(y) || y == 0) return NAN;
    double r = fabs(x), unit = fabs(y);
    if (r < unit) return x;
    int shifts = 0;
    while (unit <= DBL_MAX / 2 && unit * 2 <= r) {
        unit *= 2;
        ++shifts;
    }
    for (;;) {
        if (r >= unit) r -= unit;
        if (!shifts || r == 0) break;
        unit *= .5;
        --shifts;
    }
    return copysign(r, x);
}

C double N(trunc)(double x)
{
    dbits_t b = {x};
    const int e = (int)(b.u >> 52 & 2047) - 1023;
    if (e >= 52) return x;
    b.u &= e < 0 ? 1ull << 63 : ~(0xfffffffffffffull >> e);
    return b.d;
}
C double N(floor)(double x) { const double t = N(trunc)(x); return t > x ? t - 1 : t; }
C double N(ceil)(double x) { const double t = N(trunc)(x); return t < x ? copysign(t + 1, x) : t; }
C double N(round)(double x)
{
    const double t = N(trunc)(x);
    return fabs(x - t) >= 0.5 ? t + copysign(1, x) : t;
}
C long N(lround)(double x) { return (long)N(round)(x); }
C double N(fmax)(double a, double b) { return isnan(a) ? b : isnan(b) || a > b ? a : b; }
C double N(fmin)(double a, double b) { return isnan(a) ? b : isnan(b) || a < b ? a : b; }
C double N(modf)(double x, double *whole_part)
{
    *whole_part = N(trunc)(x);
    return copysign(isinf(x) ? 0 : x - *whole_part, x);
}
C double N(ldexp)(double x, int n)
{
    for (; n > 1023; n -= 1023) { x *= 0x1p1023; if (n > 4000) n = 4000; }
    for (; n < -1022; n += 1022) { x *= 0x1p-1022; if (n < -4000) n = -4000; }
    return x * ((dbits_t){.u = (uint64_t)(n + 1023) << 52}).d;
}
C double N(sqrt)(double x)
{
    if (!(x > 0) || isinf(x)) return x == 0 || x > 0 ? x : (double)NAN;
    dbits_t b = {x};
    int e = (int)(b.u >> 52) - 1023;
    if (e == -1023) { b.d = x * 0x1p54; e = (int)(b.u >> 52) - 1023 - 54; }
    if (e & 1) e--;
    const int in = (int)(b.u >> 52 & 1) ? 1023 : 1024;     /* 1 to 4, so the float below holds it */
    b.u = (b.u & 0xfffffffffffffull) | (uint64_t)in << 52;
    double y = sqrtf((float)b.d);
    y = (y + b.d / y) / 2;
    y = (y + b.d / y) / 2;
    return N(ldexp)(y, e / 2);
}
C double N(hypot)(double a, double b)
{
    a = fabs(a);
    b = fabs(b);
    if (a < b) { const double t = a; a = b; b = t; }
    if (b == 0 || isinf(a)) return a;
    b /= a;
    return a * N(sqrt)(1 + b * b);
}
#endif

/* ---- what the compiler itself calls -------------------------------------- */

/* Its own library (libgcc) is made for code at a fixed address: the parts that use a table or another function do not
   link into an app. These are the ones C code runs into without naming them: 64-bit numbers to and from float, powers
   with a whole exponent, the lowest bit of 64, and complex numbers. Tests: tests/test_c_calls.py. */
#if defined(__riscv) || defined(LAP_C_TEST)
C float N(__floatundisf)(uint64_t v)
{
    if (v >> 53) return (float)(double)(v >> 11 | ((v & 2047) != 0)) * 2048.0f;     /* what falls off still rounds */
    return (float)(double)v;
}
C float N(__floatdisf)(int64_t v)
{
    return v < 0 ? -N(__floatundisf)(0 - (uint64_t)v) : N(__floatundisf)((uint64_t)v);
}
/* volatile: without it the compiler sees float to int64 again and calls this very function, without end. */
C int64_t N(__fixsfdi)(float f) { const volatile double d = f; return (int64_t)d; }
C uint64_t N(__fixunssfdi)(float f) { const volatile double d = f; return (uint64_t)d; }
C int N(__ffsdi2)(int64_t v) { return v ? __builtin_ctzll((uint64_t)v) + 1 : 0; }
C double N(__powidf2)(double x, int n)
{
    unsigned k = n < 0 ? 0u - (unsigned)n : (unsigned)n;
    double y = k & 1 ? x : 1;
    while (k >>= 1) { x *= x; if (k & 1) y *= x; }
    return n < 0 ? 1 / y : y;
}
C float N(__powisf2)(float x, int n)
{
    unsigned k = n < 0 ? 0u - (unsigned)n : (unsigned)n;
    float y = k & 1 ? x : 1;
    while (k >>= 1) { x *= x; if (k & 1) y *= x; }
    return n < 0 ? 1 / y : y;
}
/* Finite numbers; an infinite part comes out as not-a-number, where a PC may still say infinite. */
#define COMPLEX(T, MUL, DIV, ABS) \
C _Complex T N(MUL)(T a, T b, T c, T d) \
{ \
    _Complex T r; \
    __real__ r = a * c - b * d; \
    __imag__ r = a * d + b * c; \
    return r; \
} \
C _Complex T N(DIV)(T a, T b, T c, T d) \
{ \
    _Complex T r; \
    if (ABS(c) < ABS(d)) { \
        const T k = c / d, n = c * k + d; \
        __real__ r = (a * k + b) / n; \
        __imag__ r = (b * k - a) / n; \
    } else { \
        const T k = d / c, n = d * k + c; \
        __real__ r = (b * k + a) / n; \
        __imag__ r = (b - a * k) / n; \
    } \
    return r; \
}
COMPLEX(float, __mulsc3, __divsc3, __builtin_fabsf)
COMPLEX(double, __muldc3, __divdc3, __builtin_fabs)
#undef COMPLEX
#endif
#endif
