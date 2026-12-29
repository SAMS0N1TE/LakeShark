/* See rt_lang.h. */
#include "rt_lang.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------ the table -- */

#define W RT_C_WHEN
#define I RT_C_IF
#define D RT_C_DO
#define E RT_C_ENDS
#define S RT_C_SCREEN

static const rt_verb_t s_verb[] = {
    { RT_V_BLE_SEEN,      W | E, "ble seen $D [rssi > $R] [for $U]", "A Bluetooth device comes near" },
    { RT_V_BLE_GONE,      W,     "ble gone $D [for $U]",             "A Bluetooth device goes away" },
    { RT_V_WIFI_SEEN,     W | E, "wifi seen $D [rssi > $R]",         "A Wi-Fi network comes in range" },
    { RT_V_WIFI_GONE,     W,     "wifi gone $D [for $U]",            "A Wi-Fi network goes away" },
    { RT_V_WIFI_JOINED,   W | I | E, "wifi joined $D",               "This board joins a network" },
    { RT_V_GPS_ENTER,     W | E, "gps enter $N",                     "You arrive at a place" },
    { RT_V_GPS_EXIT,      W,     "gps exit $N",                      "You leave a place" },
    { RT_V_GPS_MOVED,     W,     "gps moved $K",                     "Each time you go this far" },
    { RT_V_GPS_SPEED,     W | I | E, "gps speed > $S",               "You go faster than this" },
    { RT_V_TIME_AT,       W,     "time at $T",                       "Once a day at this time" },
    { RT_V_TIME_EVERY,    W,     "time every $U",                    "Over and over, this far apart" },
    { RT_V_TIME_BETWEEN,  W | I | E, "time between $T..$T",          "Between two times of day" },
    { RT_V_BOOT,          W,     "boot",                             "The board has started" },
    { RT_V_BATT_BELOW,    W | I | E, "battery below $P",             "The battery is lower than this" },
    { RT_V_BATT_ABOVE,    W | I | E, "battery above $P",             "The battery is higher than this" },
    { RT_V_CHARGING,      W | I | E, "charging",                     "The board is on charge" },
    { RT_V_CARD_IN,       W | I | E, "card in",                      "The memory card is in" },
    { RT_V_CARD_FREE,     W | I | E, "card free below $P",           "The memory card is nearly full" },
    { RT_V_DETECT,        W | E, "detect $C [for $U] [moving]",      "A camera or tracker is near" },
    { RT_V_P25_TG,        W,     "p25 talkgroup $I",                 "A call on this P25 talkgroup" },
    { RT_V_P25_EMERGENCY, W,     "p25 emergency",                    "A P25 call marked emergency" },
    { RT_V_PAGE,          W,     "page contains $Q",                 "A decoded page has these words" },
    { RT_V_AIR_WITHIN,    W | E, "aircraft within $K [below $H] [of $N]", "An aircraft is this close" },
    { RT_V_AIR_SQUAWK,    W | E, "aircraft squawk $O",               "An aircraft sends this code" },
    { RT_V_MESH,          W,     "mesh message contains $Q",         "A mesh message has these words" },
    { RT_V_MESH_HEARD,    W,     "mesh heard $Q [after $U]",         "A mesh node is heard again" },
    { RT_V_WX_ALERT,      W,     "weather alert [with $Q]",          "A weather radio alert comes in" },
    { RT_V_PRESS_FALL,    W | I | E, "pressure falls $M in $U",      "Air pressure drops this much" },
    { RT_V_APP_SAYS,      W,     "app says $V",                      "Another app reports something" },
    { RT_V_ROUTINE,       W,     "routine $Q fired",                 "Another routine has just run" },

    { RT_V_INSIDE,        I,     "inside $N",                        "You are at this place" },
    { RT_V_WIFI_VISIBLE,  I,     "wifi visible $D",                  "This Wi-Fi network is in range" },
    { RT_V_BLE_NEAR,      I,     "ble near $D",                      "This Bluetooth device is near" },
    { RT_V_DAY,           I,     "day $W",                           "It is one of these days" },
    { RT_V_APP_IS,        I,     "app is $A",                        "This app is on the screen" },
    { RT_V_VAR_IS,        I,     "var $N is $B",                     "A switch you named is on or off" },

    { RT_V_NOTIFY,        D,     "notify $Q",                        "Show a banner" },
    { RT_V_ALERT,         D,     "alert $Q [vibrate]",               "Banner with the alert sound" },
    { RT_V_BEEP,          D,     "beep",                             "One short sound" },
    { RT_V_LOG,           D,     "log $N",                           "Add a line to a log file" },
    { RT_V_OPEN,          D | S, "open $A",                          "Open an app" },
    { RT_V_HOME,          D | S | RT_C_STOP, "home",                 "Close the app, go to HOME" },
    { RT_V_P25_PROFILE,   D | S, "p25 profile $F",                   "Open P25 with this profile" },
    { RT_V_SWEEP_START,   D,     "sweep start $C",                   "Turn SWEEP on for these" },
    { RT_V_SWEEP_STOP,    D,     "sweep stop",                       "Turn SWEEP off" },
    { RT_V_WAIT,          D,     "wait $U",                          "Pause before the next step" },
    { RT_V_VAR_SET,       D,     "var $N $B",                        "Turn your own switch on or off" },
    { RT_V_RUN,           D,     "run $Q",                           "Run another routine's steps" },
    { RT_V_APP_DO,        D,     "app do $V",                        "Ask an open app to do something" },

    { RT_V_COOLDOWN,      RT_C_OPT, "$U",       "Rest this long after it runs" },
    { RT_V_HOURS,         RT_C_OPT, "$T..$T",   "Only between these times" },
    { RT_V_RADIO,         RT_C_OPT, "$Y",       "If you are using another app" },
    { RT_V_ENABLED,       RT_C_OPT, "$X",       "Is this routine switched on" },
};
#undef W
#undef I
#undef D
#undef E
#undef S
#define VERBS ((int)(sizeof(s_verb) / sizeof(s_verb[0])))

const rt_verb_t *rt_verbs(int *count) { if (count) *count = VERBS; return s_verb; }
const rt_verb_t *rt_verb(int id)
{
    for (int i = 0; i < VERBS; i++) if (s_verb[i].id == id) return &s_verb[i];
    return NULL;
}

static const char *const KIND[RT_KINDS] = { "WHEN", "IF", "DO", "ON EXIT", "ELSE", "COOLDOWN", "HOURS", "RADIO", "ENABLED", "" };
static const char *const CAT[RT_CATS] = { "camera", "bodycam", "flock", "axon", "tracker", "drone", "police" };
static const char *const DAY[7] = { "sun", "mon", "tue", "wed", "thu", "fri", "sat" };
static const char *const RADIO[4] = { "ask", "take", "wait", "skip" };
static const char *const UNIT[RT_UNITS] = { "", "s", "m", "h", "%", "m", "km", "mi", "ft", "mph", "km/h", "kn", "", "mb" };
/* Words the design names that this version has no step for: said plainly. */
static const struct { uint8_t ctx; const char *word, *why; } LATER[] = {
    { RT_C_WHEN, "key", "a key press can't start a routine yet" },
    { RT_C_DO, "say", "speech is not here yet, use notify or alert" },
    { RT_C_DO, "tune", "tuning is not here yet, use open" },
    { RT_C_DO, "gain", "gain is not here yet" },
    { RT_C_DO, "rec", "recording is not here yet" },
    { RT_C_DO, "wardrive", "WARDRIVE can't be started from a routine yet" },
    { RT_C_DO, "catch", "CATCH can't be started from a routine yet" },
    { RT_C_DO, "mesh", "routines never transmit" },
    { RT_C_DO, "gps", "GPS runs by itself while a routine needs it" },
    { RT_C_DO, "wifi", "routines don't join networks" },
    { RT_C_DO, "call", "named actions are not here yet" },
    { RT_C_DO, "console", "console lines are not allowed in a routine" },
};

const char *rt_cat_word(int bit) { return bit >= 0 && bit < RT_CATS ? CAT[bit] : ""; }
const char *rt_kind_word(int kind) { return kind >= 0 && kind < RT_KINDS ? KIND[kind] : ""; }

/* ------------------------------------------------------------ small bits -- */

static bool fail(rt_err_t *e, int line, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
static bool fail(rt_err_t *e, int line, const char *fmt, ...)
{
    if (e) {
        va_list ap;
        e->line = line;
        va_start(ap, fmt);
        vsnprintf(e->msg, sizeof(e->msg), fmt, ap);
        va_end(ap);
    }
    return false;
}

typedef struct { const char *p; int len; bool quoted; } tok_t;
#define TOKS 24

static bool is(const tok_t *t, const char *w)
{
    const int n = (int)strlen(w);
    if (t->quoted || t->len != n) return false;
    for (int i = 0; i < n; i++)
        if (tolower((unsigned char)t->p[i]) != w[i]) return false;
    return true;
}

/* Splits a line. -1: a quote is not closed; -2: too many words. */
static int split(const char *s, int len, tok_t *t)
{
    int n = 0, i = 0;
    while (i < len) {
        while (i < len && (s[i] == ' ' || s[i] == '\t')) i++;
        if (i >= len) break;
        if (n >= TOKS) return -2;
        if (s[i] == '"') {
            const int a = ++i;
            while (i < len && s[i] != '"') i++;
            if (i >= len) return -1;
            t[n++] = (tok_t){ s + a, i - a, true };
            i++;
        } else {
            const int a = i;
            while (i < len && s[i] != ' ' && s[i] != '\t' && s[i] != '"') i++;
            t[n++] = (tok_t){ s + a, i - a, false };
        }
    }
    return n;
}

bool rt_mac(const char *text, uint8_t mac[6])
{
    if (strlen(text) != 17) return false;
    for (int i = 0; i < 17; i++)
        if (i % 3 == 2 ? text[i] != ':' : !isxdigit((unsigned char)text[i])) return false;
    if (mac) for (int i = 0; i < 6; i++) mac[i] = (uint8_t)strtoul((const char[]){ text[3 * i], text[3 * i + 1], 0 }, NULL, 16);
    return true;
}

bool rt_word_ok(const char *s, size_t cap)
{
    const size_t n = strlen(s);
    if (!n || n >= cap) return false;
    for (size_t i = 0; i < n; i++)
        if (!isalnum((unsigned char)s[i]) && s[i] != '_' && s[i] != '-' && s[i] != '.') return false;
    /* Names become file names: never one that climbs out of its folder. */
    return s[0] != '.' && !strstr(s, "..");
}

/* ----------------------------------------------------------------- slots -- */

/* "7:30", "07:30": minutes, or -1. */
static int clock_of(const char *p, int len)
{
    int h = 0, m = 0, i = 0;
    while (i < len && isdigit((unsigned char)p[i]) && i < 2) h = h * 10 + p[i++] - '0';
    if (!i || i >= len || p[i] != ':' || len - i != 3) return -1;
    if (!isdigit((unsigned char)p[i + 1]) || !isdigit((unsigned char)p[i + 2])) return -1;
    m = (p[i + 1] - '0') * 10 + p[i + 2] - '0';
    return h < 24 && m < 60 ? h * 60 + m : -1;
}

/* A number with at most one decimal and one of the units allowed. */
static bool number_of(const tok_t *t, const char *units, rt_num_t *out)
{
    int32_t v = 0;
    int i = 0, digits = 0;
    if (t->quoted) return false;
    for (; i < t->len && isdigit((unsigned char)t->p[i]); i++, digits++) {
        if (digits > 6) return false;
        v = v * 10 + t->p[i] - '0';
    }
    if (!digits) return false;
    v *= 10;
    if (i < t->len && t->p[i] == '.') {
        if (i + 1 >= t->len || !isdigit((unsigned char)t->p[i + 1])) return false;
        v += t->p[i + 1] - '0';
        i += 2;
    }
    const tok_t rest = { t->p + i, t->len - i, false };
    for (const char *u = units; *u; u++)
        if (is(&rest, UNIT[(int)*u])) { *out = (rt_num_t){ v, (uint8_t)*u }; return true; }
    return false;
}
static const char U_TIME[] = { RT_U_S, RT_U_MIN, RT_U_H, 0 };
static const char U_DIST[] = { RT_U_M, RT_U_KM, RT_U_MI, RT_U_FT, 0 };
static const char U_SPEED[] = { RT_U_MPH, RT_U_KMH, RT_U_KN, 0 };
static const char U_HIGH[] = { RT_U_FT, RT_U_M, 0 };
static const char U_PRESS[] = { RT_U_MB, 0 };
static const char U_PCT[] = { RT_U_PCT, 0 };

int32_t rt_secs(const rt_num_t *n)
{
    const int64_t mul = n->unit == RT_U_H ? 3600 : n->unit == RT_U_MIN ? 60 : 1;
    return (int32_t)((int64_t)n->v * mul / 10);
}
float rt_metres(const rt_num_t *n)
{
    const float v = n->v / 10.0f;
    return n->unit == RT_U_KM ? v * 1000.0f : n->unit == RT_U_MI ? v * 1609.344f : n->unit == RT_U_FT ? v * 0.3048f : v;
}
float rt_kmh(const rt_num_t *n)
{
    const float v = n->v / 10.0f;
    return n->unit == RT_U_MPH ? v * 1.609344f : n->unit == RT_U_KN ? v * 1.852f : v;
}

static bool copy(rt_stmt_t *s, const tok_t *t)
{
    if (t->len >= RT_TEXT_CAP) return false;
    memcpy(s->text, t->p, t->len);
    s->text[t->len] = 0;
    return true;
}

/* Which words a slot's letter reads, for the messages. */
static const char *slot_wants(char c)
{
    switch (c) {
    case 'D': return "a name in quotes, an address like 1A:2B:3C:4D:5E:6F, or a kind such as tracker";
    case 'Q': return "words in quotes, like \"Hello\"";
    case 'N': return "a short name with no spaces, like downtown";
    case 'A': return "an app's name, like p25";
    case 'F': return "a file name, like p25_profile_city.txt";
    case 'T': return "a time like 07:30";
    case 'U': return "a length of time, like 30s, 10m or 2h";
    case 'P': return "a percent, like 20%";
    case 'K': return "a distance, like 3mi, 500ft or 5km";
    case 'H': return "a height above the sea, like 2000ft or 600m";
    case 'M': return "a pressure drop, like 2mb";
    case 'V': return "an app and its word, like timer/done";
    case 'S': return "a speed, like 40mph or 60km/h";
    case 'R': return "a signal strength, like -70";
    case 'I': return "a whole number";
    case 'O': return "a four digit code, like 7700";
    case 'C': return "what to look for: camera, bodycam, flock, axon, tracker, drone or police";
    case 'W': return "days, like mon tue wed";
    case 'B': return "on or off";
    case 'X': return "yes or no";
    case 'Y': return "ask, take, wait or skip";
    default:  return "something";
    }
}

/* Reads slot `c` from t[*at]; `num` is the slot's place in n[]. */
static bool slot(char c, const tok_t *t, int n, int *at, rt_stmt_t *s, int num, char *why, size_t cap)
{
    why[0] = 0;
    if (*at >= n) return false;
    const tok_t *k = &t[*at];
    char w[RT_TEXT_CAP] = "";
    if (k->len < RT_TEXT_CAP) { memcpy(w, k->p, k->len); w[k->len] = 0; }
    rt_num_t *v = &s->n[num];
    switch (c) {
    case 'D':
        if (k->quoted) {
            s->by = RT_BY_NAME;
            if (!k->len) { snprintf(why, cap, "put a name between the quotes"); return false; }
            if (!copy(s, k) || k->len > 32) { snprintf(why, cap, "names are 32 letters at most"); return false; }
            break;
        }
        if (rt_mac(w, NULL)) { s->by = RT_BY_MAC; copy(s, k); break; }
        for (int i = 0; i < RT_CATS; i++)
            if (is(k, CAT[i])) { s->by = RT_BY_CAT; snprintf(s->text, sizeof(s->text), "%s", CAT[i]); (*at)++; return true; }
        if (k->len && k->len <= 32 && w[0]) snprintf(why, cap, "put the name in quotes: \"%.32s\"", w);
        return false;
    case 'Q':
        if (!k->quoted) { if (w[0] && k->len <= 32) snprintf(why, cap, "put the words in quotes: \"%.32s ...\"", w); return false; }
        if (!k->len) { snprintf(why, cap, "put some words between the quotes"); return false; }
        if (!copy(s, k)) { snprintf(why, cap, "that is too long, %d letters at most", RT_TEXT_CAP - 1); return false; }
        break;
    case 'N': case 'A': case 'F':
        if (k->quoted || !rt_word_ok(w, c == 'F' ? 48 : 24)) {
            if (k->len) snprintf(why, cap, c == 'F' ? "a file name has only letters, digits, _ - and . and is 47 at most"
                                                    : "names have only letters, digits, _ - and . and are 23 at most");
            return false;
        }
        copy(s, k);
        break;
    case 'T': {
        const int m = k->quoted ? -1 : clock_of(k->p, k->len);
        if (m < 0) return false;
        *v = (rt_num_t){ m, RT_U_CLOCK };
        break;
    }
    case 'U':
        if (!number_of(k, U_TIME, v)) return false;
        if (rt_secs(v) < 1 || rt_secs(v) > 7 * 86400) { snprintf(why, cap, "from 1s to 168h"); return false; }
        break;
    case 'P':
        if (!number_of(k, U_PCT, v)) return false;
        if (v->v < 10 || v->v > 990 || v->v % 10) { snprintf(why, cap, "from 1%% to 99%%, whole numbers"); return false; }
        break;
    case 'K':
        if (!number_of(k, U_DIST, v)) return false;
        if (rt_metres(v) < 20.0f || rt_metres(v) > 2.0e6f) { snprintf(why, cap, "from 70ft (20m) to 1200mi"); return false; }
        break;
    case 'H':
        if (!number_of(k, U_HIGH, v)) return false;
        if (rt_metres(v) < 30.0f || rt_metres(v) > 20000.0f) { snprintf(why, cap, "from 100ft (30m) to 65000ft"); return false; }
        break;
    case 'M':
        if (!number_of(k, U_PRESS, v)) return false;
        if (v->v < 5 || v->v > 500) { snprintf(why, cap, "from 0.5mb to 50mb"); return false; }
        break;
    case 'V': {
        char *cut = strchr(w, '/');
        if (!cut || k->quoted) return false;
        *cut = 0;
        if (!rt_word_ok(w, 24) || !rt_word_ok(cut + 1, 24)) { snprintf(why, cap, "names have only letters, digits, _ - and . and are 23 at most"); return false; }
        copy(s, k);
        break;
    }
    case 'S':
        if (!number_of(k, U_SPEED, v)) return false;
        if (rt_kmh(v) < 1.0f || rt_kmh(v) > 2000.0f) { snprintf(why, cap, "that speed is out of range"); return false; }
        break;
    case 'R': {
        int d = 0, i = 1;
        if (k->quoted || k->len < 2 || k->len > 4 || k->p[0] != '-') return false;
        for (; i < k->len; i++) { if (!isdigit((unsigned char)k->p[i])) return false; d = d * 10 + k->p[i] - '0'; }
        if (d < 1 || d > 120) { snprintf(why, cap, "from -120 to -1"); return false; }
        *v = (rt_num_t){ -d, RT_U_NONE };
        break;
    }
    case 'I': {
        int32_t d = 0;
        if (k->quoted || !k->len || k->len > 8) return false;
        for (int i = 0; i < k->len; i++) { if (!isdigit((unsigned char)k->p[i])) return false; d = d * 10 + k->p[i] - '0'; }
        if (!d) { snprintf(why, cap, "0 is not a talkgroup"); return false; }
        *v = (rt_num_t){ d, RT_U_NONE };
        break;
    }
    case 'O': {
        int32_t d = 0;
        if (k->quoted || k->len != 4) return false;
        for (int i = 0; i < 4; i++) { if (k->p[i] < '0' || k->p[i] > '7') return false; d = d * 10 + k->p[i] - '0'; }
        *v = (rt_num_t){ d, RT_U_NONE };
        break;
    }
    case 'C': case 'W': {
        const int words = c == 'C' ? RT_CATS : 7;
        int32_t mask = 0;
        while (*at < n) {
            int b = 0;
            while (b < words && !is(&t[*at], c == 'C' ? CAT[b] : DAY[b])) b++;
            if (b == words) break;
            mask |= 1 << b;
            (*at)++;
        }
        if (!mask) return false;
        *v = (rt_num_t){ mask, RT_U_NONE };
        return true;
    }
    case 'B': if (!is(k, "on") && !is(k, "off")) return false; *v = (rt_num_t){ is(k, "on"), RT_U_NONE }; break;
    case 'X': if (!is(k, "yes") && !is(k, "no")) return false; *v = (rt_num_t){ is(k, "yes"), RT_U_NONE }; break;
    case 'Y': {
        int b = 0;
        while (b < 4 && !is(k, RADIO[b])) b++;
        if (b == 4) return false;
        *v = (rt_num_t){ b, RT_U_NONE };
        break;
    }
    default: return false;
    }
    (*at)++;
    return true;
}
static bool numeric(char c) { return !strchr("DQNAFV", c); }

/* ------------------------------------------------------- matching a line -- */

/* One word of a pattern: a literal, a slot, or the T..T pair. */
typedef struct { char lit[14]; char slot; bool pair, open, close; } pw_t;
static const char *next_pw(const char *p, pw_t *w)
{
    memset(w, 0, sizeof(*w));
    while (*p == ' ') p++;
    if (!*p) return NULL;
    if (*p == '[') { w->open = true; p++; }
    if (*p == '$') {
        w->slot = p[1];
        p += 2;
        if (!strncmp(p, "..$", 3)) { w->pair = true; p += 4; }
    } else {
        int i = 0;
        while (*p && *p != ' ' && *p != ']') { if (i < (int)sizeof(w->lit) - 1) w->lit[i++] = *p; p++; }
    }
    if (*p == ']') { w->close = true; p++; }
    return p;
}

/* How far a verb's pattern got into the tokens, and what stopped it. */
typedef struct { bool ok; int at; char want; char lit[14]; char why[88]; bool extra; } match_t;

static match_t match(const rt_verb_t *v, const tok_t *t, int n, rt_stmt_t *s)
{
    match_t m = { 0 };
    const char *p = v->pat;
    pw_t w;
    int num = 0, group = -1;
    bool skipping = false;
    while ((p = next_pw(p, &w)) != NULL) {
        if (w.open) {
            group++;
            skipping = m.at >= n || !is(&t[m.at], w.lit);
            if (!skipping) s->opts |= (uint8_t)(1 << group);
        }
        const bool counts = w.slot && numeric(w.slot);
        if (!skipping) {
            if (w.lit[0]) {
                if (m.at >= n || !is(&t[m.at], w.lit)) { snprintf(m.lit, sizeof(m.lit), "%s", w.lit); return m; }
                m.at++;
            } else if (w.pair) {
                /* 22:00..06:00, also with a dash */
                int a = -1, b = -1;
                if (m.at < n && !t[m.at].quoted) {
                    const char *k = t[m.at].p;
                    const int len = t[m.at].len;
                    for (int i = 1; i < len && a < 0; i++) {
                        const int gap = k[i] == '-' ? 1 : i + 1 < len && k[i] == '.' && k[i + 1] == '.' ? 2 : 0;
                        if (gap) { a = clock_of(k, i); b = clock_of(k + i + gap, len - i - gap); break; }
                    }
                }
                if (a < 0 || b < 0) { m.want = 'T'; snprintf(m.why, sizeof(m.why), "write two times like 22:00..06:00"); return m; }
                if (a == b) { m.want = 'T'; snprintf(m.why, sizeof(m.why), "the two times are the same"); return m; }
                s->n[0] = (rt_num_t){ a, RT_U_CLOCK };
                s->n[1] = (rt_num_t){ b, RT_U_CLOCK };
                m.at++;
            } else if (!slot(w.slot, t, n, &m.at, s, num, m.why, sizeof(m.why))) {
                m.want = w.slot;
                return m;
            }
        }
        if (counts) num++;
        if (w.close) skipping = false;
    }
    if (m.at < n) { m.extra = true; return m; }
    m.ok = true;
    return m;
}

/* How many letters apart, up to 3, for "did you mean". */
static int apart(const tok_t *t, const char *w)
{
    const int a = t->len, b = (int)strlen(w);
    int row[16];
    if (a > 14 || b > 14 || a < 1) return 9;
    for (int j = 0; j <= b; j++) row[j] = j;
    for (int i = 1; i <= a; i++) {
        int diag = row[0];
        row[0] = i;
        for (int j = 1; j <= b; j++) {
            const int up = row[j], cost = tolower((unsigned char)t->p[i - 1]) != w[j - 1];
            int v = diag + cost;
            if (up + 1 < v) v = up + 1;
            if (row[j - 1] + 1 < v) v = row[j - 1] + 1;
            diag = up;
            row[j] = v;
        }
    }
    return row[b];
}

static int ctx_of(int kind)
{
    return kind == RT_WHEN ? RT_C_WHEN : kind == RT_IF ? RT_C_IF : kind == RT_DO ? RT_C_DO : RT_C_OPT;
}
static bool belongs(const rt_verb_t *v, int kind)
{
    if (!(v->ctx & ctx_of(kind))) return false;
    return kind == RT_COOLDOWN ? v->id == RT_V_COOLDOWN : kind == RT_HOURS ? v->id == RT_V_HOURS
         : kind == RT_RADIO ? v->id == RT_V_RADIO : kind == RT_ENABLED ? v->id == RT_V_ENABLED : true;
}

/* The nth word of a pattern when it is a plain word. */
static bool literal(const rt_verb_t *v, int n, char *out, size_t cap)
{
    pw_t w = { 0 };
    const char *p = v->pat;
    for (int i = 0; i <= n; i++) if (!(p = next_pw(p, &w))) return false;
    if (!w.lit[0] || w.open) return false;
    snprintf(out, cap, "%s", w.lit);
    return true;
}
static bool agrees(const rt_verb_t *v, const tok_t *t, int n)
{
    char w[14];
    for (int i = 0; i < n; i++) if (!literal(v, i, w, sizeof(w)) || !is(&t[i], w)) return false;
    return true;
}

/* The words that can stand at place `at` after the ones already read. */
static void choices(int kind, const tok_t *t, int at, char *out, size_t cap, char pick[14])
{
    size_t n = 0;
    int best = 3;
    out[0] = 0;
    pick[0] = 0;
    for (int i = 0; i < VERBS; i++) {
        char w[14], had[16];
        if (!belongs(&s_verb[i], kind) || !agrees(&s_verb[i], t, at) || !literal(&s_verb[i], at, w, sizeof(w))) continue;
        const int d = apart(&t[at], w);
        if (d < best && d < (int)strlen(w)) { best = d; snprintf(pick, 14, "%s", w); }
        snprintf(had, sizeof(had), " %s,", w);
        if (strstr(out, had) || n + strlen(had) + 1 >= cap) continue;
        n += (size_t)snprintf(out + n, cap - n, "%s", had);
    }
    if (n) out[n - 1] = 0;
}

static bool clause(tok_t *t, int n, int kind, int line, rt_stmt_t *s, rt_err_t *err)
{
    const char *kw = KIND[kind];
    tok_t two[TOKS + 1];
    memset(s, 0, sizeof(*s));
    s->kind = (uint8_t)kind;
    s->line = (uint8_t)line;
    if (kind == RT_IF && n && is(&t[0], "not")) { s->negate = true; t++; n--; }
    if (!n) return fail(err, line, kind == RT_WHEN ? "WHEN needs something to wait for, like: time at 07:30"
                                 : kind == RT_IF ? "IF needs something to check, like: battery above 30%%"
                                 : kind == RT_DO ? "DO needs something to do, like: notify \"Hello\""
                                 : "%s needs %s", kw, slot_wants(kind == RT_COOLDOWN ? 'U' : kind == RT_HOURS ? 'T' : kind == RT_RADIO ? 'Y' : 'X'));
    /* Two other ways people write it: wifi "HOME" seen, time 06:00..23:30. */
    if (n >= 3 && n < TOKS && !t[0].quoted && t[1].quoted && !t[2].quoted && (is(&t[0], "wifi") || is(&t[0], "ble"))) {
        memcpy(two, t, sizeof(tok_t) * (size_t)n);
        const tok_t q = two[1];
        two[1] = two[2]; two[2] = q;
        t = two;
    } else if (n == 2 && is(&t[0], "time") && !t[1].quoted && t[1].len && isdigit((unsigned char)t[1].p[0])) {
        two[0] = t[0];
        two[1] = (tok_t){ memchr(t[1].p, '.', t[1].len) || memchr(t[1].p, '-', t[1].len) ? "between" : "at", 0, false };
        two[1].len = (int)strlen(two[1].p);
        two[2] = t[1];
        t = two;
        n = 3;
    }

    match_t far = { .at = -1 };
    const rt_verb_t *who = NULL;
    for (int i = 0; i < VERBS; i++) {
        if (!belongs(&s_verb[i], kind)) continue;
        rt_stmt_t tmp = *s;
        const match_t m = match(&s_verb[i], t, n, &tmp);
        if (m.ok) {
            tmp.verb = s_verb[i].id;
            *s = tmp;
            if (tmp.verb == RT_V_TIME_EVERY && rt_secs(&tmp.n[0]) < 60) return fail(err, line, "time every: 1m is the shortest");
            if (tmp.verb == RT_V_WAIT && rt_secs(&tmp.n[0]) > 600) return fail(err, line, "wait: 10m is the longest");
            return true;
        }
        /* The one that got furthest is the one that was meant. */
        if (m.at > far.at || (m.at == far.at && far.lit[0] && !m.lit[0])) { far = m; who = &s_verb[i]; }
    }

    char bad[40];
    const int at = far.at < 0 ? 0 : far.at;
    if (at < n) snprintf(bad, sizeof(bad), "%.*s", t[at].len < 36 ? t[at].len : 36, t[at].p);
    else bad[0] = 0;
    if (far.extra) return fail(err, line, "I don't know what to do with \"%s\" at the end", bad);
    if (far.lit[0]) {
        char list[90];
        char meant[14];
        if (at == 0) {
            for (size_t i = 0; i < sizeof(LATER) / sizeof(LATER[0]); i++)
                if (LATER[i].ctx == ctx_of(kind) && is(&t[0], LATER[i].word))
                    return fail(err, line, "\"%s\": %s", LATER[i].word, LATER[i].why);
            /* Right word, wrong line: a trigger under IF, an action under WHEN. */
            for (int i = 0; i < VERBS; i++) {
                char w0[14];
                if ((s_verb[i].ctx & RT_C_OPT) || belongs(&s_verb[i], kind)) continue;
                if (!literal(&s_verb[i], 0, w0, sizeof(w0)) || !is(&t[0], w0)) continue;
                return fail(err, line, "\"%s\" goes on a %s line, not %s", w0,
                            s_verb[i].ctx & RT_C_DO ? "DO" : s_verb[i].ctx & RT_C_WHEN ? "WHEN" : "IF", kw);
            }
        }
        const tok_t none = { "", 0, false };
        tok_t t2[TOKS + 1];
        memcpy(t2, t, sizeof(tok_t) * (size_t)n);
        t2[n] = none;
        choices(kind, t2, at, list, sizeof(list), meant);
        if (at < n && meant[0]) return fail(err, line, "I don't know \"%s\". Did you mean %s?", bad, meant);
        if (at < n && !at) return fail(err, line, "I don't know \"%s\". %s can start with%s", bad, kw, list);
        char so[48] = "";
        for (int i = 0, k = 0; i < at && k < (int)sizeof(so) - 16; i++) k += snprintf(so + k, sizeof(so) - k, i ? " %.*s" : "%.*s", t[i].len > 14 ? 14 : t[i].len, t[i].p);
        if (list[0]) return fail(err, line, "after \"%s\" comes%s", so, list);
        return fail(err, line, "after \"%s\" comes %s", so, far.lit);
    }
    char head[24] = "";
    if (who && !(who->ctx & RT_C_OPT)) literal(who, 0, head, sizeof(head));
    if (far.why[0]) return fail(err, line, "%s: %s", head[0] ? head : kw, far.why);
    if (bad[0]) return fail(err, line, "%s needs %s, not \"%s\"", head[0] ? head : kw, slot_wants(far.want), bad);
    return fail(err, line, "%s needs %s", head[0] ? head : kw, slot_wants(far.want));
}

static bool tokens(const char *s, int len, int line, tok_t *t, int *n, rt_err_t *err)
{
    for (int i = 0; i < len; i++)
        if ((unsigned char)s[i] < 32 && s[i] != '\t') return fail(err, line, "there is a character here that isn't text");
    *n = split(s, len, t);
    if (*n == -1) return fail(err, line, "a quote is opened but not closed");
    if (*n == -2) return fail(err, line, "this line has too many words");
    return true;
}

bool rt_parse_line(const char *line, int kind, rt_stmt_t *out, rt_err_t *err)
{
    tok_t t[TOKS + 1];
    int n;
    if (kind == RT_ON_EXIT || kind == RT_ELSE || kind == RT_NOTE || kind < 0 || kind >= RT_KINDS) return fail(err, 0, "nothing goes on that line");
    if (!tokens(line, (int)strlen(line), 0, t, &n, err)) return false;
    return clause(t, n, kind, 0, out, err);
}

/* ------------------------------------------------------------ whole files -- */

int rt_section_of(const rt_routine_t *r, int index)
{
    if (index < 0 || index >= r->lines || r->st[index].kind != RT_DO) return -1;
    int sec = 0;
    for (int i = 0; i < index; i++)
        if (r->st[i].kind == RT_ON_EXIT) sec = 1;
        else if (r->st[i].kind == RT_ELSE) sec = 2;
    return sec;
}
int rt_find(const rt_routine_t *r, int kind)
{
    for (int i = 0; i < r->lines; i++) if (r->st[i].kind == kind) return i;
    return -1;
}
int rt_count(const rt_routine_t *r, int kind)
{
    int n = 0;
    for (int i = 0; i < r->lines; i++) n += r->st[i].kind == kind;
    return n;
}
bool rt_enabled(const rt_routine_t *r)
{
    const int i = rt_find(r, RT_ENABLED);
    return i < 0 || r->st[i].n[0].v;
}

/* A slot the editor left empty ("?") or a quote with nothing in it. */
static const char *hole(const rt_stmt_t *s)
{
    const rt_verb_t *v = rt_verb(s->verb);
    pw_t w;
    if (!v) return "a step";
    bool out = false;
    int group = -1;
    for (const char *p = v->pat; (p = next_pw(p, &w)) != NULL;) {
        if (w.open) out = !(s->opts & (1 << ++group));
        const bool skip = out;
        if (w.close) out = false;
        if (skip) continue;
        if (w.slot && !numeric(w.slot) && !s->text[0]) return slot_wants(w.slot);
        if ((w.slot == 'C' || w.slot == 'W') && !s->n[0].v) return slot_wants(w.slot);
        if (w.slot == 'I' && !s->n[0].v) return "a talkgroup number";
    }
    return NULL;
}

bool rt_check(const rt_routine_t *r, rt_err_t *err)
{
    int acts[3] = { 0 }, stmts = 0, when = -1;
    if (!r->name[0]) return fail(err, 1, "the first line must be: ROUTINE and a name");
    for (int i = 0; i < r->lines; i++) {
        const rt_stmt_t *s = &r->st[i];
        const int line = s->line ? s->line : i + 2;
        if (s->kind == RT_NOTE) continue;
        if (++stmts > RT_STMTS_MAX) return fail(err, line, "a routine has %d lines at most", RT_STMTS_MAX);
        if (s->kind == RT_ON_EXIT || s->kind == RT_ELSE) continue;
        if (s->verb == RT_V_PRESS_FALL && (rt_secs(&s->n[1]) < 600 || rt_secs(&s->n[1]) > 8 * 3600)) return fail(err, line, "pressure: from 10m to 8h");
        const char *h = hole(s);
        if (h) return fail(err, line, "%s is not finished: it needs %s", KIND[s->kind], h);
        if (s->kind == RT_WHEN) {
            if (when >= 0) return fail(err, line, "only one WHEN: make a second routine for the other");
            when = i;
        }
        if (s->kind == RT_DO && ++acts[rt_section_of(r, i)] > RT_ACTS_MAX)
            return fail(err, line, "%d steps at most", RT_ACTS_MAX);
        if (s->kind >= RT_COOLDOWN && s->kind <= RT_ENABLED && rt_count(r, s->kind) > 1)
            for (int j = 0; j < i; j++) if (r->st[j].kind == s->kind) return fail(err, line, "%s is here twice", KIND[s->kind]);
        if ((s->verb == RT_V_ROUTINE || s->verb == RT_V_RUN) && !strcmp(s->text, r->name))
            return fail(err, line, "a routine can't start itself");
    }
    if (when < 0) return fail(err, 0, "there is no WHEN line, so it would never run");
    if (!acts[0]) return fail(err, 0, "there is no DO line, so it would do nothing");
    const int ex = rt_find(r, RT_ON_EXIT), el = rt_find(r, RT_ELSE);
    if (rt_count(r, RT_ON_EXIT) > 1) return fail(err, 0, "ON EXIT is here twice");
    if (rt_count(r, RT_ELSE) > 1) return fail(err, 0, "ELSE is here twice");
    if (ex >= 0 && !acts[1]) return fail(err, r->st[ex].line ? r->st[ex].line : ex + 2, "ON EXIT needs a DO line under it");
    if (el >= 0 && !acts[2]) return fail(err, r->st[el].line ? r->st[el].line : el + 2, "ELSE needs a DO line under it");
    if (ex >= 0 && !(rt_verb(r->st[when].verb)->ctx & RT_C_ENDS))
        return fail(err, r->st[ex].line ? r->st[ex].line : ex + 2, "ON EXIT won't run: this WHEN is over at once. Use seen, enter or between");
    if (el >= 0 && rt_find(r, RT_IF) < 0)
        return fail(err, r->st[el].line ? r->st[el].line : el + 2, "ELSE needs an IF line above it");
    return true;
}

bool rt_parse(const char *text, size_t len, rt_routine_t *out, rt_err_t *err)
{
    rt_err_t own;
    if (!err) err = &own;
    *err = (rt_err_t){ 0 };
    memset(out, 0, sizeof(*out));
    if (len > RT_FILE_MAX) return fail(err, 0, "the file is too big, %d bytes at most", RT_FILE_MAX);
    size_t at = 0;
    if (len >= 3 && !memcmp(text, "\xEF\xBB\xBF", 3)) at = 3;     /* Notepad's mark */
    int line = 0, notes = 0, stmts = 0, blanks = 0;
    bool body = false;                      /* past WHEN and IF */
    while (at < len) {
        size_t end = at;
        while (end < len && text[end] != '\n') end++;
        int n = (int)(end - at);
        const char *s = text + at;
        at = end + 1;
        if (++line > 200) return fail(err, 0, "the file has too many lines");
        while (n && (s[n - 1] == '\r' || s[n - 1] == ' ' || s[n - 1] == '\t')) n--;
        while (n && (*s == ' ' || *s == '\t')) { s++; n--; }
        if (!n) { if (out->name[0]) blanks++; continue; }

        tok_t t[TOKS + 1];
        int k = 0;
        if (s[0] != '#' && !tokens(s, n, line, t, &k, err)) return false;
        if (!out->name[0]) {
            if (s[0] == '#') return fail(err, line, "the first line must be: ROUTINE and a name");
            if (!is(&t[0], "routine")) return fail(err, line, "the first line must be: ROUTINE and a name");
            const char *nm = s + 7;
            int nl = n - 7;
            while (nl && (*nm == ' ' || *nm == '\t')) { nm++; nl--; }
            if (nl > 1 && nm[0] == '"' && nm[nl - 1] == '"') { nm++; nl -= 2; }
            if (!nl) return fail(err, line, "ROUTINE needs a name");
            if (nl >= RT_NAME_CAP) return fail(err, line, "the name is too long, %d letters at most", RT_NAME_CAP - 1);
            if (memchr(nm, '"', (size_t)nl)) return fail(err, line, "a name can't have a quote in it");
            if (nm[0] == ' ' || nm[nl - 1] == ' ') return fail(err, line, "ROUTINE needs a name");
            memcpy(out->name, nm, (size_t)nl);
            continue;
        }
        /* Blank lines inside the rule are kept; ones at the end are not. */
        rt_stmt_t st = { 0 };
        for (; blanks; blanks--) {
            if (++notes > RT_NOTES_MAX) return fail(err, line, "too many notes and empty lines, %d at most", RT_NOTES_MAX);
            out->st[out->lines++] = (rt_stmt_t){ .kind = RT_NOTE };
        }
        if (s[0] == '#') {
            if (n >= RT_TEXT_CAP) return fail(err, line, "a note is %d letters at most", RT_TEXT_CAP - 1);
            if (++notes > RT_NOTES_MAX) return fail(err, line, "too many notes and empty lines, %d at most", RT_NOTES_MAX);
            for (int i = 0; i < n; i++) if ((unsigned char)s[i] < 32 && s[i] != '\t') return fail(err, line, "there is a character here that isn't text");
            st = (rt_stmt_t){ .kind = RT_NOTE, .line = (uint8_t)line };
            memcpy(st.text, s, (size_t)n);
            out->st[out->lines++] = st;
            continue;
        }
        if (++stmts > RT_STMTS_MAX) return fail(err, line, "a routine has %d lines at most", RT_STMTS_MAX);
        int kind = -1, skip = 1;
        if (k >= 2 && is(&t[0], "on") && is(&t[1], "exit")) { kind = RT_ON_EXIT; skip = 2; }
        else for (int i = 0; i < RT_NOTE; i++) {
            char low[12];
            int j = 0;
            for (; KIND[i][j] && j < 11; j++) low[j] = (char)tolower((unsigned char)KIND[i][j]);
            low[j] = 0;
            if (is(&t[0], low)) kind = i;
        }
        if (kind < 0) {
            char bad[24];
            snprintf(bad, sizeof(bad), "%.*s", t[0].len < 20 ? t[0].len : 20, t[0].p);
            if (is(&t[0], "routine")) return fail(err, line, "one routine in a file: ROUTINE is here twice");
            return fail(err, line, "I don't know \"%s\". A line starts with WHEN, IF, DO, ON EXIT, ELSE, COOLDOWN, HOURS, RADIO or ENABLED", bad);
        }
        if (kind == RT_ON_EXIT || kind == RT_ELSE) {
            if (k > skip) return fail(err, line, "put %s on a line by itself, and DO lines under it", KIND[kind]);
            st = (rt_stmt_t){ .kind = (uint8_t)kind, .line = (uint8_t)line };
            body = true;
        } else {
            if ((kind == RT_WHEN || kind == RT_IF) && body) return fail(err, line, "%s goes above the DO lines", KIND[kind]);
            if (kind == RT_DO) body = true;
            if (!clause(t + skip, k - skip, kind, line, &st, err)) return false;
        }
        out->st[out->lines++] = st;
    }
    if (!out->name[0]) return fail(err, 0, "the file is empty");
    return rt_check(out, err);
}

/* --------------------------------------------------------------- writing -- */

typedef struct { char *p; size_t cap, n; bool full; } buf_t;
static void put(buf_t *b, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void put(buf_t *b, const char *fmt, ...)
{
    va_list ap;
    if (b->full || b->n >= b->cap) { b->full = true; return; }
    va_start(ap, fmt);
    const int k = vsnprintf(b->p + b->n, b->cap - b->n, fmt, ap);
    va_end(ap);
    if (k < 0 || (size_t)k >= b->cap - b->n) { b->full = true; b->p[b->n] = 0; return; }
    b->n += (size_t)k;
}

static void put_num(buf_t *b, const rt_num_t *n)
{
    if (n->unit == RT_U_CLOCK) { put(b, "%02d:%02d", (int)(n->v / 60), (int)(n->v % 60)); return; }
    if (n->unit == RT_U_NONE) { put(b, "%d", (int)n->v); return; }
    if (n->v % 10) put(b, "%d.%d%s", (int)(n->v / 10), (int)(n->v % 10), UNIT[n->unit < RT_UNITS ? n->unit : 0]);
    else put(b, "%d%s", (int)(n->v / 10), UNIT[n->unit < RT_UNITS ? n->unit : 0]);
}

static void put_slot(buf_t *b, const rt_stmt_t *s, char slot, int num)
{
    switch (slot) {
    case 'Q': put(b, "\"%s\"", s->text); break;
    case 'D': put(b, s->by == RT_BY_NAME ? "\"%s\"" : "%s", s->text); break;
    case 'N': case 'A': case 'F': case 'V': put(b, "%s", s->text[0] ? s->text : "?"); break;
    case 'O': put(b, "%04d", (int)s->n[num].v); break;
    case 'C': case 'W': {
        bool any = false;
        for (int i = 0; i < (slot == 'C' ? RT_CATS : 7); i++)
            if (s->n[num].v & (1 << i)) { put(b, any ? " %s" : "%s", slot == 'C' ? CAT[i] : DAY[i]); any = true; }
        if (!any) put(b, "?");
        break;
    }
    case 'B': put(b, "%s", s->n[num].v ? "on" : "off"); break;
    case 'X': put(b, "%s", s->n[num].v ? "yes" : "no"); break;
    case 'Y': put(b, "%s", RADIO[s->n[num].v & 3]); break;
    default: put_num(b, &s->n[num]); break;
    }
}

static void put_clause(buf_t *b, const rt_stmt_t *s)
{
    const rt_verb_t *v = rt_verb(s->verb);
    pw_t w;
    int num = 0, group = -1;
    bool skip = false, first = true;
    if (!v) { put(b, "?"); return; }
    if (s->negate) { put(b, "not"); first = false; }
    for (const char *p = v->pat; (p = next_pw(p, &w)) != NULL;) {
        if (w.open) skip = !(s->opts & (1 << ++group));
        if (!skip) {
            if (!first) put(b, " ");
            first = false;
            if (w.lit[0]) put(b, "%s", w.lit);
            else if (w.pair) { put_num(b, &s->n[0]); put(b, ".."); put_num(b, &s->n[1]); }
            else put_slot(b, s, w.slot, num);
        }
        if (w.slot && numeric(w.slot)) num++;
        if (w.close) skip = false;
    }
}

size_t rt_write_clause(const rt_stmt_t *s, char *out, size_t cap)
{
    buf_t b = { out, cap, 0, false };
    if (cap) out[0] = 0;
    if (s->kind == RT_NOTE) put(&b, "%s", s->text);
    else if (s->kind != RT_ON_EXIT && s->kind != RT_ELSE) put_clause(&b, s);
    return b.full ? 0 : b.n;
}
size_t rt_write_line(const rt_stmt_t *s, char *out, size_t cap)
{
    buf_t b = { out, cap, 0, false };
    if (cap) out[0] = 0;
    if (s->kind == RT_NOTE) put(&b, "%s", s->text);
    else {
        put(&b, "%s", rt_kind_word(s->kind));
        if (s->kind != RT_ON_EXIT && s->kind != RT_ELSE) { put(&b, " "); put_clause(&b, s); }
    }
    return b.full ? 0 : b.n;
}
size_t rt_write(const rt_routine_t *r, char *out, size_t cap)
{
    buf_t b = { out, cap, 0, false };
    char line[160];
    if (cap) out[0] = 0;
    put(&b, "ROUTINE %s\n", r->name);
    for (int i = 0; i < r->lines; i++) {
        rt_write_line(&r->st[i], line, sizeof(line));
        put(&b, "%s\n", line);
    }
    return b.full ? 0 : b.n;
}

/* --------------------------------------------------------------- editing -- */

int rt_pieces(const rt_stmt_t *s, rt_piece_t *out, int cap)
{
    const rt_verb_t *v = rt_verb(s->verb);
    char words[24] = "";
    pw_t w;
    int num = 0, group = -1, n = 0;
    bool in = false;
    if (!v) return 0;
    for (const char *p = v->pat; (p = next_pw(p, &w)) != NULL && n < cap;) {
        if (w.open) { group++; in = true; words[0] = 0; }
        if (w.lit[0]) {
            const size_t k = strlen(words);
            snprintf(words + k, sizeof(words) - k, "%s%s", k ? " " : "", w.lit);
        }
        for (int half = 0; half < (w.pair ? 2 : 1); half++) {
            if (!w.slot && !w.close) break;
            rt_piece_t *q = &out[n];
            buf_t b = { q->value, sizeof(q->value), 0, false };
            if (n >= cap) break;
            memset(q, 0, sizeof(*q));
            snprintf(q->words, sizeof(q->words), "%s", words);
            q->slot = w.slot;
            q->num = (uint8_t)(num + half);
            q->group = in ? (int8_t)group : -1;
            q->on = !in || (s->opts & (1 << group));
            if (w.slot) put_slot(&b, s, w.slot, num + half);
            n++;
        }
        if (w.slot) words[0] = 0;
        if (w.slot && numeric(w.slot)) num += w.pair ? 2 : 1;
        if (w.close) in = false;
    }
    return n;
}

bool rt_piece_set(rt_stmt_t *s, const rt_piece_t *q, const char *text, rt_err_t *err)
{
    tok_t t[TOKS + 1];
    rt_stmt_t tmp = *s;
    char b[RT_TEXT_CAP + 2], why[88] = "";
    int n = 0, at = 0;
    if (strlen(text) >= RT_TEXT_CAP) return fail(err, 0, "%d letters at most", RT_TEXT_CAP - 1);
    if (strchr(text, '"')) return fail(err, 0, "it can't have a quote in it");
    uint8_t mac[6];
    const bool quote = q->slot == 'Q' || (q->slot == 'D' && !rt_mac(text, mac));
    snprintf(b, sizeof(b), quote ? "\"%s\"" : "%s", text);
    if (!tokens(b, (int)strlen(b), 0, t, &n, err)) return false;
    if (!n || !slot(q->slot, t, n, &at, &tmp, q->num, why, sizeof(why)) || at != n)
        return fail(err, 0, "%s", why[0] ? why : "I can't read that");
    if (q->group >= 0) tmp.opts |= (uint8_t)(1 << q->group);
    *s = tmp;
    return true;
}

void rt_stmt_new(rt_stmt_t *s, int kind, int verb, bool imperial)
{
    const rt_verb_t *v = rt_verb(verb);
    pw_t w;
    int num = 0;
    memset(s, 0, sizeof(*s));
    s->kind = (uint8_t)kind;
    s->verb = (uint8_t)verb;
    if (!v) return;
    for (const char *p = v->pat; (p = next_pw(p, &w)) != NULL;) {
        rt_num_t *n = &s->n[num < RT_NUMS ? num : 0];
        if (w.pair) { s->n[0] = (rt_num_t){ 8 * 60, RT_U_CLOCK }; s->n[1] = (rt_num_t){ 20 * 60, RT_U_CLOCK }; }
        else switch (w.slot) {
        case 'T': *n = (rt_num_t){ 7 * 60 + 30, RT_U_CLOCK }; break;
        case 'U': *n = verb == RT_V_WAIT ? (rt_num_t){ 50, RT_U_S } : verb == RT_V_COOLDOWN ? (rt_num_t){ 300, RT_U_MIN }
                     : verb == RT_V_TIME_EVERY ? (rt_num_t){ 150, RT_U_MIN } : verb == RT_V_DETECT ? (rt_num_t){ 100, RT_U_MIN }
                     : verb == RT_V_BLE_SEEN ? (rt_num_t){ 300, RT_U_S } : verb == RT_V_MESH_HEARD ? (rt_num_t){ 10, RT_U_H }
                     : verb == RT_V_PRESS_FALL ? (rt_num_t){ 30, RT_U_H } : (rt_num_t){ 20, RT_U_MIN }; break;
        case 'P': *n = (rt_num_t){ verb == RT_V_BATT_BELOW ? 200 : verb == RT_V_CARD_FREE ? 100 : 300, RT_U_PCT }; break;
        case 'K': *n = imperial ? (rt_num_t){ 30, RT_U_MI } : (rt_num_t){ 50, RT_U_KM }; break;
        case 'H': *n = imperial ? (rt_num_t){ 20000, RT_U_FT } : (rt_num_t){ 6000, RT_U_M }; break;
        case 'M': *n = (rt_num_t){ 20, RT_U_MB }; break;
        case 'S': *n = imperial ? (rt_num_t){ 400, RT_U_MPH } : (rt_num_t){ 600, RT_U_KMH }; break;
        case 'R': *n = (rt_num_t){ -70, RT_U_NONE }; break;
        case 'O': *n = (rt_num_t){ 7700, RT_U_NONE }; break;
        case 'C': *n = (rt_num_t){ RT_CAT_TRACKER, RT_U_NONE }; break;
        case 'W': *n = (rt_num_t){ 0x3E, RT_U_NONE }; break;            /* mon to fri */
        case 'B': case 'X': *n = (rt_num_t){ 1, RT_U_NONE }; break;
        default: break;
        }
        if (w.slot && numeric(w.slot)) num++;
    }
}

void rt_new(rt_routine_t *r, const char *name)
{
    memset(r, 0, sizeof(*r));
    snprintf(r->name, sizeof(r->name), "%s", name);
}

void rt_remove(rt_routine_t *r, int index)
{
    if (index < 0 || index >= r->lines) return;
    const int kind = r->st[index].kind;
    int n = 1;
    /* A section goes with its lines, so none slide into the one above. */
    if (kind == RT_ON_EXIT || kind == RT_ELSE)
        while (index + n < r->lines && r->st[index + n].kind == RT_DO) n++;
    memmove(&r->st[index], &r->st[index + n], sizeof(rt_stmt_t) * (size_t)(r->lines - index - n));
    r->lines = (uint8_t)(r->lines - n);
    memset(&r->st[r->lines], 0, sizeof(rt_stmt_t) * (size_t)n);
}

static bool insert(rt_routine_t *r, int at, const rt_stmt_t *s)
{
    if (r->lines >= RT_LINES_MAX) return false;
    memmove(&r->st[at + 1], &r->st[at], sizeof(rt_stmt_t) * (size_t)(r->lines - at));
    r->st[at] = *s;
    r->lines++;
    return true;
}

bool rt_add(rt_routine_t *r, const rt_stmt_t *s, int section)
{
    int stmts = r->lines - rt_count(r, RT_NOTE);
    int body = r->lines;                    /* first DO, ON EXIT or ELSE */
    for (int i = 0; i < r->lines; i++)
        if (r->st[i].kind == RT_DO || r->st[i].kind == RT_ON_EXIT || r->st[i].kind == RT_ELSE) { body = i; break; }
    if (stmts >= RT_STMTS_MAX) return false;
    if (s->kind == RT_WHEN) {
        const int w = rt_find(r, RT_WHEN);
        if (w >= 0) { r->st[w] = *s; return true; }
        return insert(r, 0, s);
    }
    if (s->kind == RT_IF) {
        int at = body;
        for (int i = 0; i < body; i++) if (r->st[i].kind == RT_WHEN || r->st[i].kind == RT_IF) at = i + 1;
        return insert(r, at, s);
    }
    if (s->kind >= RT_COOLDOWN && s->kind <= RT_ENABLED) {
        const int i = rt_find(r, s->kind);
        if (i >= 0) { r->st[i] = *s; return true; }
        return insert(r, r->lines, s);
    }
    if (s->kind != RT_DO) return false;
    int count = 0, last = -1, mark = -1;
    for (int i = 0; i < r->lines; i++) {
        if (rt_section_of(r, i) == section) { count++; last = i; }
        if (r->st[i].kind == (section == 1 ? RT_ON_EXIT : RT_ELSE)) mark = i;
    }
    if (count >= RT_ACTS_MAX) return false;
    if (last >= 0) return insert(r, last + 1, s);
    if (section == 0) {
        int at = 0;
        for (int i = 0; i < r->lines; i++) if (r->st[i].kind == RT_WHEN || r->st[i].kind == RT_IF) at = i + 1;
        return insert(r, at, s);
    }
    if (mark >= 0) return insert(r, mark + 1, s);
    if (stmts + 2 > RT_STMTS_MAX || r->lines + 2 > RT_LINES_MAX) return false;
    const rt_stmt_t head = { .kind = section == 1 ? RT_ON_EXIT : RT_ELSE };
    return insert(r, r->lines, &head) && insert(r, r->lines, s);
}

void rt_set_enabled(rt_routine_t *r, bool on)
{
    const int i = rt_find(r, RT_ENABLED);
    if (on) { if (i >= 0) rt_remove(r, i); return; }     /* on is how a file without the line reads */
    if (i >= 0) { r->st[i].n[0].v = 0; return; }
    rt_stmt_t s;
    rt_stmt_new(&s, RT_ENABLED, RT_V_ENABLED, true);
    s.n[0].v = 0;
    /* Always room: a full routine would otherwise not switch off. */
    if (r->lines < RT_LINES_MAX) insert(r, r->lines, &s);
}

/* ---------------------------------------------------------------- places -- */

int rt_places_parse(const char *text, size_t len, rt_place_t *out, int cap, rt_err_t *err)
{
    int n = 0, line = 0;
    size_t at = 0;
    if (err) *err = (rt_err_t){ 0 };
    if (len >= 3 && !memcmp(text, "\xEF\xBB\xBF", 3)) at = 3;
    while (at < len) {
        size_t end = at;
        while (end < len && text[end] != '\n') end++;
        char s[120];
        const size_t k = end - at;
        const char *p = text + at;
        at = end + 1;
        line++;
        if (k >= sizeof(s)) { if (err && !err->line) fail(err, line, "this line is too long"); continue; }
        memcpy(s, p, k);
        s[k] = 0;
        tok_t t[TOKS + 1];
        int w = (int)k;
        while (w && (s[w - 1] == '\r' || s[w - 1] == ' ')) s[--w] = 0;
        if (!w || s[0] == '#') continue;
        const int c = split(s, w, t);
        rt_place_t q = { 0 };
        char *e1 = NULL, *e2 = NULL;
        if (c != 4 || t[0].quoted || t[0].len >= (int)sizeof(q.name)) { if (err && !err->line) fail(err, line, "a place is: name latitude longitude radius"); continue; }
        memcpy(q.name, t[0].p, (size_t)t[0].len);
        if (!rt_word_ok(q.name, sizeof(q.name))) { if (err && !err->line) fail(err, line, "a place name has only letters, digits, _ and -"); continue; }
        q.lat = strtod(t[1].p, &e1);
        q.lon = strtod(t[2].p, &e2);
        if (e1 != t[1].p + t[1].len || e2 != t[2].p + t[2].len || !(q.lat >= -90 && q.lat <= 90) || !(q.lon >= -180 && q.lon <= 180)) {
            if (err && !err->line) fail(err, line, "that is not a latitude and longitude, like 26.6406 -81.8723");
            continue;
        }
        if (!number_of(&t[3], U_DIST, &q.r) || rt_metres(&q.r) < 20.0f || rt_metres(&q.r) > 200000.0f) {
            if (err && !err->line) fail(err, line, "the radius is like 800m, 0.5mi or 300ft");
            continue;
        }
        bool twice = false;
        for (int i = 0; i < n; i++) twice |= !strcmp(out[i].name, q.name);
        if (twice) { if (err && !err->line) fail(err, line, "\"%s\" is here twice", q.name); continue; }
        if (n >= cap) { if (err && !err->line) fail(err, line, "%d places at most", cap); break; }
        out[n++] = q;
    }
    return n;
}

size_t rt_places_write(const rt_place_t *p, int n, char *out, size_t cap)
{
    buf_t b = { out, cap, 0, false };
    if (cap) out[0] = 0;
    for (int i = 0; i < n; i++) {
        put(&b, "%s %.5f %.5f ", p[i].name, p[i].lat, p[i].lon);
        put_num(&b, &p[i].r);
        put(&b, "\n");
    }
    return b.full ? 0 : b.n;
}
