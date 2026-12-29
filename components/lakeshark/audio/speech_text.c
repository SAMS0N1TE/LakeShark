#include "speech_text.h"

#include <string.h>

/* ------------------------------------------------------------- characters -- */

static bool dig(char c) { return c >= '0' && c <= '9'; }
static bool up(char c) { return c >= 'A' && c <= 'Z'; }
static bool alpha(char c) { return up(c) || (c >= 'a' && c <= 'z'); }
static char low(char c) { return up(c) ? (char)(c + 32) : c; }
static bool space(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }

/* ----------------------------------------------------------------- output -- */

typedef struct {
    char  *out;
    size_t n, pos;
    bool   full;
} put_t;

/* One word or several, a space before it. All or nothing. */
static void put(put_t *o, const char *w, size_t len)
{
    if (!len || o->full) return;
    const bool gap = o->pos > 0;
    if (o->pos + gap + len + 2 > o->n) { o->full = true; return; }   /* room for a stop too */
    if (gap) o->out[o->pos++] = ' ';
    for (size_t i = 0; i < len; i++) o->out[o->pos++] = low(w[i]);
    o->out[o->pos] = 0;
}
static void puts_(put_t *o, const char *w) { put(o, w, strlen(w)); }

static void stop(put_t *o, char c)
{
    if (!o->pos || o->full) return;
    const char last = o->out[o->pos - 1];
    if (last == '.' || last == '!' || last == '?') return;
    if (last == ',') { o->out[o->pos - 1] = c; return; }
    if (o->pos + 2 > o->n) return;
    o->out[o->pos++] = c;
    o->out[o->pos] = 0;
}

/* ---------------------------------------------------------------- numbers -- */

static const char *const ONES[] = {
    "zero", "one", "two", "three", "four", "five", "six", "seven", "eight", "nine", "ten",
    "eleven", "twelve", "thirteen", "fourteen", "fifteen", "sixteen", "seventeen", "eighteen", "nineteen" };
static const char *const TENS[] = { "", "", "twenty", "thirty", "forty", "fifty", "sixty", "seventy", "eighty", "ninety" };

static void digits(put_t *o, const char *s, size_t len)
{
    for (size_t i = 0; i < len; i++) if (dig(s[i])) puts_(o, ONES[s[i] - '0']);
}

static void under_1000(put_t *o, unsigned v)
{
    if (v >= 100) { puts_(o, ONES[v / 100]); puts_(o, "hundred"); v %= 100; if (!v) return; }
    if (v < 20) { puts_(o, ONES[v]); return; }
    puts_(o, TENS[v / 10]);
    if (v % 10) puts_(o, ONES[v % 10]);
}

static void cardinal(put_t *o, unsigned long v)
{
    if (v >= 1000000) { under_1000(o, (unsigned)(v / 1000000)); puts_(o, "million"); v %= 1000000; if (!v) return; }
    if (v >= 1000) { under_1000(o, (unsigned)(v / 1000)); puts_(o, "thousand"); v %= 1000; if (!v) return; }
    under_1000(o, (unsigned)v);
}

/* ----------------------------------------------------------------- tables --
   "written=said" pairs, one string each, so they stay in flash. */

typedef enum { U_NONE, U_FREQ, U_MEASURE, U_TIME } unit_t;

/* After a number. A leading '*' marks a frequency, '@' a clock. The part
   before '|' is said for exactly 1. */
static const char *const UNIT[] = {
    "mhz=*megahertz", "khz=*kilohertz", "ghz=*gigahertz", "hz=*hertz",
    "dbm=d b m", "db=d b", "%=percent",
    "mi=mile|miles", "nm=nautical mile|nautical miles", "nmi=nautical mile|nautical miles",
    "ft=foot|feet", "feet=feet", "km=kilometer|kilometers", "m=meter|meters", "cm=centimeters", "mm=millimeters",
    "miles=miles", "mile=mile",
    "mph=miles per hour", "kph=kilometers per hour", "km/h=kilometers per hour", "fpm=feet per minute",
    "kt=knots", "kts=knots", "kn=knots", "inhg=inches", "hpa=hectopascals",
    "min=minute|minutes", "mins=minutes", "sec=second|seconds", "secs=seconds", "s=second|seconds",
    "hr=hour|hours", "hrs=hours", "h=hour|hours", "ms=milliseconds",
    "v=volt|volts", "mv=millivolts", "ma=milliamps", "w=watt|watts", "mw=milliwatts",
    "\xC2\xB0=degrees", "\xC2\xB0" "f=degrees", "\xC2\xB0" "c=degrees celsius", "deg=degrees",
    "lb=pound|pounds", "lbs=pounds", "sat=satellite|satellites", "sats=satellites",
    "kb=kilobytes", "mb=megabytes", "gb=gigabytes", "fps=frames per second",
    "am=@ay m", "a.m=@ay m", "pm=@p m", "p.m=@p m", "x=times",
};

/* Anywhere. '^' in front: only when it is written in capitals. */
static const char *const WORD[] = {
    "&=and", "+=plus", "@=at", "w/=with", "w/o=without", "vs=versus", "approx=about", "etc=et cetera", "ok=okay",
    "msg=message", "msgs=messages", "sats=satellites", "wx=weather", "rx=receive", "tx=transmit", "freq=frequency",
    "tstm=thunderstorm", "tstms=thunderstorms", "temp=temperature", "batt=battery", "alt=altitude",
    "cnty=county", "cty=county", "disp=dispatch", "hosp=hospital", "sta=station", "hwy=highway", "rd=road",
    "blvd=boulevard", "ave=avenue", "dept=department", "emerg=emergency", "maint=maintenance", "tac=tack",
    "fwy=freeway", "pkwy=parkway", "mtn=mountain", "twp=township", "intl=international", "natl=national",
    "nb=northbound", "sb=southbound", "eb=eastbound", "wb=westbound",
    "pls=please", "plz=please", "thx=thanks", "tmrw=tomorrow", "omw=on my way", "brb=be right back", "idk=i don't know",
    "wifi=wye fye", "wi-fi=wye fye", "bluetooth=blue tooth", "p25=p twenty five", "4g=four g", "5g=five g",
    "ads-b=ay d s b", "^noaa=noah",
    "^ne=north east", "^nw=north west", "^se=south east", "^sw=south west",
    "^nne=north north east", "^ene=east north east", "^ese=east south east", "^sse=south south east",
    "^ssw=south south west", "^wsw=west south west", "^wnw=west north west", "^nnw=north north west",
};

/* Written in capitals and with a vowel, still read letter by letter. */
static const char SPELL[] = " EMS USB UHF UTC EAS SOS IR USA RSSI EMT ETA ATC ADS ADSB ID LED OTA API AIS IP UI UV EVP URL USAF UPS AES AP ";

static bool same(const char *s, size_t len, const char *key, size_t klen)
{
    if (len != klen) return false;
    for (size_t i = 0; i < len; i++) if (low(s[i]) != key[i]) return false;
    return true;
}

static bool all_caps(const char *s, size_t len)
{
    for (size_t i = 0; i < len; i++) if (!up(s[i])) return false;
    return len > 0;
}

static const char *find(const char *const *t, size_t n, const char *s, size_t len)
{
    if (!len) return NULL;
    for (size_t i = 0; i < n; i++) {
        const char *k = t[i];
        const bool caps = *k == '^';
        if (caps) k++;
        const char *eq = strchr(k, '=');
        if (same(s, len, k, (size_t)(eq - k)) && (!caps || all_caps(s, len))) return eq + 1;
    }
    return NULL;
}
#define FIND(t, s, len) find((t), sizeof(t) / sizeof((t)[0]), (s), (len))

/* ------------------------------------------------------------------ words -- */

static void letter(put_t *o, char c)
{
    if (low(c) == 'a') { puts_(o, "ay"); return; }   /* "a" alone is the article */
    put(o, &c, 1);
}

static const char *const NATO[] = {
    "alfa", "bravo", "charlie", "delta", "echo", "foxtrot", "golf", "hotel", "india", "juliett", "kilo", "lima",
    "mike", "november", "oscar", "papa", "quebec", "romeo", "sierra", "tango", "uniform", "victor", "whiskey",
    "xray", "yankee", "zulu" };

/* N123AB, KD2ABC, W4KLM: one or two letters, digits, letters. Not C4FM. */
static bool call_sign(const char *s, size_t len)
{
    size_t a = 0, d = 0, b = 0;
    while (a < len && up(s[a])) a++;
    while (a + d < len && dig(s[a + d])) d++;
    while (a + d + b < len && up(s[a + d + b])) b++;
    if (a + d + b != len || !d) return false;
    if (a == 1 && s[0] == 'N' && len >= 4 && len <= 6 && b <= 2) return true;
    return a >= 1 && a <= 2 && d == 1 && b >= 2 && b <= 3 && !(len == 4 && !strncmp(s, "C4FM", 4));
}

static bool vowel(char c) { return strchr("aeiouy", low(c)) != NULL; }

static bool spelled(const char *s, size_t len)
{
    if (!all_caps(s, len) || len > 6 || len < 2) return false;
    bool v = false;
    for (size_t i = 0; i < len; i++) v |= vowel(s[i]);
    if (!v) return len <= 5;
    char key[9] = " ";
    memcpy(key + 1, s, len);
    key[len + 1] = ' ';
    key[len + 2] = 0;
    return strstr(SPELL, key) != NULL;
}

/* Letters, digits and marks that are none of the shapes below. */
static void plain(put_t *o, const char *s, size_t len)
{
    size_t i = 0;
    while (i < len && !o->full) {
        size_t j = i;
        if (dig(s[i])) {
            while (j < len && dig(s[j])) j++;
            if (j - i > 2 || (s[i] == '0' && j - i > 1)) digits(o, s + i, j - i);
            else cardinal(o, (unsigned long)(j - i == 2 ? (s[i] - '0') * 10 + s[i + 1] - '0' : s[i] - '0'));
        } else if (alpha(s[i])) {
            while (j < len && (alpha(s[j]) || (s[j] == '\'' && j + 1 < len && alpha(s[j + 1])))) j++;
            const char *w = j - i == len ? NULL : FIND(WORD, s + i, j - i);
            if (w) puts_(o, w);
            else if (spelled(s + i, j - i)) for (size_t k = i; k < j; k++) letter(o, s[k]);
            else if (j - i == 1) letter(o, s[i]);
            else put(o, s + i, j - i);
        } else {
            j = i + 1;
            if (s[i] == '%') puts_(o, "percent");
            else if (s[i] == '\xC2' && i + 1 < len && s[i + 1] == '\xB0') { puts_(o, "degrees"); j++; }
            else if (s[i] == '&') puts_(o, "and");
            else if (s[i] == '#') puts_(o, "number");
            else if (s[i] == '=') puts_(o, "equals");
        }
        i = j;
    }
}

/* What the token before this one was. */
typedef struct {
    unit_t unit;       /* a number with this kind of unit */
    bool   number;     /* a number */
    bool   as_digits;  /* bearing, squawk, code: numbers digit by digit */
    bool   wind;       /* wind, from, heading: one compass letter may follow */
    bool   word;       /* any word at all */
} prev_t;

static bool in_list(const char *list, const char *s, size_t len)
{
    char key[16] = " ";
    if (len > 12) return false;
    for (size_t i = 0; i < len; i++) key[i + 1] = low(s[i]);
    key[len + 1] = ' ';
    key[len + 2] = 0;
    return strstr(list, key) != NULL;
}

/* 6:30, 07:05, 21:45:10, with an optional AM/PM stuck to it. */
static size_t clock_len(const char *s, size_t len, unsigned *h, unsigned *m)
{
    size_t i = 0;
    *h = *m = 0;
    while (i < len && i < 2 && dig(s[i])) *h = *h * 10 + (unsigned)(s[i++] - '0');
    if (!i || i + 2 >= len || s[i] != ':' || !dig(s[i + 1]) || !dig(s[i + 2])) return 0;
    *m = (unsigned)(s[i + 1] - '0') * 10 + (unsigned)(s[i + 2] - '0');
    if (*h > 24 || *m > 59) return 0;
    i += 3;
    if (i + 2 < len && s[i] == ':' && dig(s[i + 1]) && dig(s[i + 2])) i += 3;
    if (i < len && !alpha(s[i])) return 0;
    return i;
}

/* A number, its unit (stuck to it, or the next token), and how to read it.
   Returns how much of `next` was used up. */
static size_t number(put_t *o, const char *s, size_t len, const char *next, size_t next_len,
                     bool stopped, prev_t *was)
{
    size_t i = 0, whole, frac = 0, dots = 0;
    const bool neg = s[0] == '-', pos = s[0] == '+';
    if (neg || pos) i++;
    const size_t start = i;
    while (i < len && (dig(s[i]) || ((s[i] == '.' || s[i] == ',') && i + 1 < len && dig(s[i + 1]) && i > start))) {
        if (s[i] == '.') { if (!dots) frac = i + 1; dots++; }
        i++;
    }
    whole = (frac ? frac - 1 : i) - start;

    const char *unit = NULL;
    size_t used = 0;
    if (i < len) {
        if (same(s + i, len - i, "f", 1)) unit = "degrees";
        else if (same(s + i, len - i, "c", 1)) unit = "degrees celsius";
        else if (same(s + i, len - i, "\"", 1)) unit = "inches";
        else unit = FIND(UNIT, s + i, len - i);
        if (!unit && same(s + i, len - i, "in", 2)) unit = "inches";
    } else if (next_len && !stopped) {
        unit = FIND(UNIT, next, next_len);
        /* "4 x", "3 s" and "2 h" are units; "2 m" too. Capitals of a name are not. */
        if (unit) used = next_len;
    }
    const bool freq = unit && *unit == '*', clock = unit && *unit == '@';
    if (freq || clock) unit++;

    if (neg) puts_(o, "minus");
    if (pos) puts_(o, "plus");

    if (dots > 1) {                                   /* a version: 3.7.0 */
        size_t a = start;
        while (a < i) {
            size_t b = a;
            while (b < i && s[b] != '.') b++;
            if (a > start) puts_(o, "point");
            plain(o, s + a, b - a);
            a = b + 1;
        }
    } else {
        unsigned long v = 0;
        size_t nd = 0;
        for (size_t k = start; k < start + whole; k++) if (dig(s[k])) { v = v * 10 + (unsigned long)(s[k] - '0'); nd++; }
        const bool grouped = memchr(s + start, ',', whole) != NULL;
        const bool one_by_one = nd > 9 ||
            (!grouped && (freq || was->as_digits || (nd > 1 && s[start] == '0') ||
                          (frac ? nd >= 3 && !unit : nd >= 4 && !unit)));
        if (one_by_one) digits(o, s + start, whole); else cardinal(o, v);
        bool zeros = frac != 0;
        for (size_t k = frac; frac && k < i; k++) if (dig(s[k]) && s[k] != '0') zeros = false;
        if (frac && !(freq && zeros)) { puts_(o, "point"); digits(o, s + frac, i - frac); }

        if (unit) {
            const char *bar = strchr(unit, '|');
            if (bar && v == 1 && !frac) put(o, unit, (size_t)(bar - unit));
            else puts_(o, bar ? bar + 1 : unit);
        } else if (i < len) {
            plain(o, s + i, len - i);                 /* 4A, 3rd */
        }
    }
    const bool measure = unit != NULL;
    *was = (prev_t){ .unit = freq ? U_FREQ : clock ? U_TIME : measure ? U_MEASURE : U_NONE,
                     .number = true, .word = true, .wind = measure };
    return used;
}

/* --------------------------------------------------------------- sentence -- */

static size_t token(const char *p) { size_t n = 0; while (p[n] && !space(p[n])) n++; return n; }

bool speech_text_next(const char **pp, char *out, size_t n)
{
    if (!pp || !*pp || !out || n < 32) return false;
    const char *p = *pp;
    put_t o = { .out = out, .n = n };
    prev_t was = { 0 };
    out[0] = 0;

    for (;;) {
        while (space(*p)) p++;
        if (!*p) break;
        const char *s = p;
        size_t len = token(p);
        p += len;

        /* Marks around the word, and whether the sentence ends here. */
        while (len && strchr("(\"'[{<*_~", s[0])) { s++; len--; }
        char end = 0;
        while (len && strchr(".,!?;:)]}>\"'*_~", s[len - 1])) {
            const char c = s[len - 1];
            if (c == '"' && len > 1 && dig(s[len - 2])) break;            /* inches */
            if (c == '.' || c == '!' || c == '?') end = c;
            else if (!end && (c == ',' || c == ';' || c == ':')) end = ',';
            len--;
        }
        if (len == 1 && s[0] == '-') { stop(&o, ','); continue; }

        const size_t mark = o.pos;
        const prev_t before = was;
        if (len) {
            const char *next = p;
            while (space(*next)) next++;
            size_t next_len = token(next);
            while (next_len && strchr(".,!?;:)", next[next_len - 1])) next_len--;
            unsigned h, m;
            size_t c = clock_len(s, len, &h, &m);
            const bool is_num = dig(s[0]) || ((s[0] == '-' || s[0] == '+') && len > 1 && dig(s[1]));
            size_t slash = 0;
            for (size_t i = 1; i + 1 < len; i++) if ((s[i] == '/' || s[i] == '-') && dig(s[i - 1]) && dig(s[i + 1])) { slash = i; break; }

            if (c) {
                const char *ap = c < len ? FIND(UNIT, s + c, len - c) : (end && end != ',') ? NULL : FIND(UNIT, next, next_len);
                if (ap && *ap != '@') ap = NULL;
                if (s[0] == '0' && h == 0) puts_(&o, "zero"); else cardinal(&o, h);
                if (m >= 10) cardinal(&o, m);
                else if (m) { puts_(&o, "oh"); cardinal(&o, m); }
                else if (!ap) puts_(&o, h > 12 || s[0] == '0' ? "hundred" : "o'clock");
                if (ap) { puts_(&o, ap + 1); if (c == len) p = next + next_len; }
                else if (c < len) plain(&o, s + c, len - c);
                was = (prev_t){ .unit = U_TIME, .number = true, .word = true };
                if (ap && c == len && !end) {                              /* the stop after "PM." */
                    for (; *p && !space(*p); p++) if (strchr(".!?", *p)) end = *p; else if (*p == ',') end = ',';
                }
            } else if (is_num && call_sign(s, len)) {
                plain(&o, s, len);
            } else if (is_num && slash && s[0] != '-') {
                if (s[slash] == '-' && slash <= 3 && len - slash <= 4) {   /* a range: 3-5 */
                    prev_t none = { 0 };
                    number(&o, s, slash, "", 0, true, &none);
                    puts_(&o, "to");
                    const size_t used = number(&o, s + slash + 1, len - slash - 1, next, next_len, end && end != ',', &was);
                    if (used) p = next + used;
                } else {
                    plain(&o, s, len);
                    was = (prev_t){ .word = true };
                }
            } else if (is_num) {
                const size_t used = number(&o, s, len, next, next_len, end && end != ',', &was);
                if (used) {
                    p = next + used;
                    for (; *p && !space(*p); p++) if (strchr(".!?", *p)) end = *p; else if (*p == ',' || *p == ';') end = ',';
                }
            } else {
                const char *w = FIND(WORD, s, len);
                const bool dir = len == 1 && (was.wind || was.unit == U_MEASURE) && strchr("NSEW", s[0]);
                if (was.unit == U_FREQ && same(s, len, "usb", 3)) w = "upper side band";
                else if (was.unit == U_FREQ && same(s, len, "lsb", 3)) w = "lower side band";
                else if (was.unit == U_FREQ && same(s, len, "am", 2)) w = "ay m";
                else if (dir) w = s[0] == 'N' ? "north" : s[0] == 'S' ? "south" : s[0] == 'E' ? "east" : "west";
                else if (len == 2 && !strncmp(s, "Co", 2) && was.word) w = "county";
                else if (len == 1 && s[0] == 'u') w = "you";
                else if (len == 1 && s[0] == 'r') w = "are";
                else if (len == 1 && low(s[0]) == 'a')          /* the article, or the letter */
                    w = s[0] == 'A' && (end || !next_len || (next_len == 1 && alpha(next[0]))) ? "ay" : "a";
                if (w) puts_(&o, w);
                else if (call_sign(s, len)) {
                    for (size_t i = 0; i < len; i++) puts_(&o, dig(s[i]) ? ONES[s[i] - '0'] : NATO[s[i] - 'A']);
                } else if (low(s[0]) == 'v' && len > 1 && dig(s[1])) {
                    prev_t none = { 0 };
                    puts_(&o, "version");
                    number(&o, s + 1, len - 1, "", 0, true, &none);
                } else plain(&o, s, len);
                was = (prev_t){ .word = true,
                    .as_digits = in_list(" squawk bearing heading course code talkgroup tg id pin ", s, len),
                    .wind = in_list(" wind winds bearing heading from ", s, len) || (w && strstr(w, "north")) };
            }
        }

        if (o.full) {                                 /* back to the last whole word */
            if (!mark) {
                /* A single long serial number can expand past the buffer.
                   Consume a bounded prefix so its digits survive the split. */
                size_t k = 0;
                while (k < len && dig(s[k]) && k < (n - 2) / 6) k++;
                if (k) {
                    o.pos = 0;
                    o.full = false;
                    digits(&o, s, k);
                    *pp = s + k;
                    return true;
                }
                o = (put_t){ .out = out, .n = n };
                out[0] = 0;
                was = (prev_t){ 0 };
                continue;
            }
            o.pos = mark;
            out[mark] = 0;
            was = before;
            /* The word goes to the next stretch: find its start again. */
            *pp = s;
            return true;
        }
        if (end) {
            stop(&o, end);
            if (end != ',' && o.pos) { *pp = p; return true; }
        }
    }
    while (o.pos && out[o.pos - 1] == ',') out[--o.pos] = 0;
    *pp = p;
    return o.pos > 0;
}

void speech_text(const char *text, char *out, size_t n)
{
    if (!out || !n) return;
    out[0] = 0;
    size_t pos = 0;
    char part[256];
    const char *p = text;
    while (speech_text_next(&p, part, sizeof(part))) {
        const size_t len = strlen(part);
        if (pos + len + 2 > n) return;
        if (pos) out[pos++] = ' ';
        memcpy(out + pos, part, len + 1);
        pos += len;
    }
}
