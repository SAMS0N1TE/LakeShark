#include "ln_core.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *const MOD[LN_MODS] = { "unknown", "ook", "2fsk", "gfsk", "4fsk", "lora", "flrc", "fm", "am", "cw", "wide" };
static const char *const MOD_UP[LN_MODS] = { "UNKNOWN", "OOK", "2FSK", "GFSK", "4FSK", "LORA", "FLRC", "FM", "AM", "CW", "WIDE" };
static const char *const STATE[LN_STATES] = { "new", "learning", "known", "steady", "own", "ignored" };
static const char *const STATE_UP[LN_STATES] = { "NEW", "LEARNING", "KNOWN", "STEADY", "OWN", "IGNORED" };
static const char *const TUNE[LN_TUNES] = { "none", "nfm", "wfm", "am", "pager", "p25", "dmr", "ais", "lora", "ook", "fsk", "zigbee", "ble" };

const char *ln_mod_name(int m) { return m >= 0 && m < LN_MODS ? MOD_UP[m] : MOD_UP[0]; }
const char *ln_state_name(int s) { return s >= 0 && s < LN_STATES ? STATE_UP[s] : STATE_UP[0]; }
bool ln_steady(const ln_row_t *r) { return r->state == LN_STEADY || (r->flags & LN_F_TIMED && !r->ms); }
const char *ln_title(const ln_row_t *r) { return r->name[0] ? r->name : r->mod ? MOD_UP[r->mod] : r->ms ? "BURSTS" : ln_steady(r) ? "CARRIER" : "SIGNAL"; }

/* ------------------------------------------------------------- one line -- */

static int word_of(const char *const *list, int n, const char *w)
{
    for (int i = 0; i < n; i++) if (!strcmp(list[i], w)) return i;
    return 0;                           /* a word from a newer 1W */
}

static const char *space(const char *p)
{
    while (*p == ' ' || *p == '\t') p++;
    return p;
}

/* A string into `out`, cut where it is full; NULL when it does not end. */
static const char *text(const char *p, char *out, size_t cap)
{
    size_t k = 0;
    if (*p++ != '"') return NULL;
    while (*p && *p != '"') {
        char c = *p++;
        if (c == '\\') {
            c = *p;
            if (!c) return NULL;
            p++;
            if (c == 'u') {
                for (int i = 0; i < 4; i++, p++) if (!*p || *p == '"') return NULL;
                c = '?';
            } else if (c != '"' && c != '\\' && c != '/') c = ' ';
        }
        if (c < 32 || c > 126) c = '?';
        if (k + 1 < cap) out[k++] = c;
    }
    out[k] = 0;
    return *p == '"' ? p + 1 : NULL;
}

/* A value nobody here asked for, one level of [] or {} at most. */
static const char *skip(const char *p)
{
    int deep = 0;
    char drop[2];
    do {
        if (*p == '"') { p = text(p, drop, sizeof(drop)); if (!p) return NULL; }
        else if (*p == '{' || *p == '[') { deep++; p++; }
        else if (deep && (*p == '}' || *p == ']')) { deep--; p++; }
        else if (!*p) return NULL;
        else if (deep || (*p != ',' && *p != '}')) p++;
        else break;
    } while (deep || (*p != ',' && *p != '}'));
    return p;
}

static const char *number(const char *p, int64_t *v)
{
    const bool minus = *p == '-';
    int64_t x = 0;
    if (minus) p++;
    if (*p < '0' || *p > '9') return NULL;
    while (*p >= '0' && *p <= '9') { if (x < 1000000000000ll) x = x * 10 + *p - '0'; p++; }
    if (*p == '.') { p++; while (*p >= '0' && *p <= '9') p++; }
    *v = minus ? -x : x;
    return p;
}

static uint32_t u32(int64_t v) { return v < 0 ? 0 : v > UINT32_MAX ? UINT32_MAX : (uint32_t)v; }
static int16_t level(int64_t v) { return v < -200 ? -200 : v > 60 ? 60 : (int16_t)v; }

static bool hex8(const char *w, uint32_t *id)
{
    uint32_t v = 0;
    int i = 0;
    for (; w[i]; i++) {
        const char c = w[i];
        const int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if (d < 0 || i >= 8) return false;
        v = v << 4 | (unsigned)d;
    }
    *id = v;
    return i == 8 && v;
}

ln_kind_t ln_parse(const char *p, ln_msg_t *m)
{
    char key[12], w[32], type[8] = "";
    ln_row_t *r = &m->row;
    int64_t ver = 0, clock = 1;
    bool id = false, max = false, heard = false;
    memset(m, 0, sizeof(*m));
    p = space(p);
    if (*p++ != '{') return LN_BAD;
    for (p = space(p); *p != '}'; ) {
        p = text(p, key, sizeof(key));
        if (!p) return LN_BAD;
        p = space(p);
        if (*p++ != ':') return LN_BAD;
        p = space(p);
        if (*p == '"') {
            if (!(p = text(p, w, sizeof(w)))) return LN_BAD;
            if (!strcmp(key, "t")) snprintf(type, sizeof(type), "%.7s", w);
            else if (!strcmp(key, "id")) { if (!(id = hex8(w, &r->id))) return LN_BAD; }
            else if (!strcmp(key, "into")) hex8(w, &m->into);
            else if (!strcmp(key, "mod")) r->mod = (uint8_t)word_of(MOD, LN_MODS, w);
            else if (!strcmp(key, "state")) r->state = (uint8_t)word_of(STATE, LN_STATES, w);
            else if (!strcmp(key, "tune")) r->tune = (uint8_t)word_of(TUNE, LN_TUNES, w);
            else if (!strcmp(key, "name")) snprintf(r->name, sizeof(r->name), "%.*s", LN_NAME - 1, w);
            else if (!strcmp(key, "tab")) { if (!hex8(w, &m->tab)) m->tab = 0; }
            else if (!strcmp(key, "hrs") && strlen(w) == 24 && strspn(w, "0123456789") == 24) {
                m->hours = true;
                for (int i = 0; i < 24; i++) r->hour[i] = (uint8_t)(w[i] - '0');
            }
        } else if (*p == '-' || (*p >= '0' && *p <= '9')) {
            int64_t v;
            if (!(p = number(p, &v))) return LN_BAD;
            if (!strcmp(key, "v")) ver = v;
            else if (!strcmp(key, "hz")) r->hz = u32(v);
            else if (!strcmp(key, "bw")) r->bw = u32(v);
            else if (!strcmp(key, "span")) r->span = u32(v);
            else if (!strcmp(key, "bd")) r->bd = u32(v);
            else if (!strcmp(key, "dev")) r->dev = u32(v);
            else if (!strcmp(key, "seq")) { r->seq = u32(v); m->seq = r->seq; }
            else if (!strcmp(key, "n")) { r->n = u32(v); m->n = r->n; }
            else if (!strcmp(key, "n0")) r->n0 = u32(v);
            else if (!strcmp(key, "ms")) { r->ms = u32(v); r->flags |= LN_F_TIMED; }
            else if (!strcmp(key, "every")) r->every = u32(v);
            else if (!strcmp(key, "first")) r->first = u32(v);
            else if (!strcmp(key, "last")) r->last = u32(v);
            else if (!strcmp(key, "conf")) r->conf = v < 0 ? 0 : v > 100 ? 100 : (uint8_t)v;
            else if (!strcmp(key, "dbm")) { r->dbm = level(v); r->flags |= LN_F_DBM; }
            else if (!strcmp(key, "max")) { r->max = level(v); max = true; }
            else if (!strcmp(key, "more")) m->more = v != 0;
            else if (!strcmp(key, "heard")) { heard = true; if (!v) r->flags |= LN_F_UNHEARD; }
            else if (!strcmp(key, "test")) m->test = v != 0;
            else if (!strcmp(key, "up")) clock = 0;
            else if (!strcmp(key, "told")) { if (v) r->flags |= LN_F_TOLD; }
            else if (!strcmp(key, "sv")) { if (v) r->flags |= LN_F_SAVED; }
            else if (!strcmp(key, "ig")) { if (v) r->flags |= LN_F_IGNORE; }
        } else if (!(p = skip(p))) return LN_BAD;
        p = space(p);
        if (*p == ',') { p = space(p + 1); if (*p != '"') return LN_BAD; }
        else if (*p != '}') return LN_BAD;
    }
    if (*space(p + 1)) return LN_BAD;
    if (ver != 1) return ver > 1 ? LN_OTHER : LN_BAD;
    if (!strcmp(type, "end")) return LN_END;
    if (!strcmp(type, "finds")) return m->n ? LN_FINDS : LN_BAD;
    if (!strcmp(type, "gone")) return id ? LN_GONE : LN_BAD;
    const bool find = !strcmp(type, "find");
    if (!find && strcmp(type, "sig")) return type[0] ? LN_OTHER : LN_BAD;
    if (!id || r->hz < 100000u) return LN_BAD;
    if (!clock || r->first < 1600000000u) r->first = 0;
    if (!clock || r->last < 1600000000u) r->last = 0;
    if (!max || r->max < r->dbm) r->max = r->dbm;
    /* From before the 1W said it, on the card too: nothing is known of it but
       that something was there. */
    if (!heard && !find && r->state == LN_NEW && !r->mod && !r->name[0] && !r->conf && !(r->flags & LN_F_TIMED)) r->flags |= LN_F_UNHEARD;
    return find ? LN_FIND : LN_SIG;
}

static int put_n(char *out, size_t n, int k, const char *key, uint32_t v)
{
    if (v && k < (int)n) k += snprintf(out + k, n - (size_t)k, ",\"%s\":%lu", key, (unsigned long)v);
    return k;
}

int ln_format(const ln_row_t *r, char *out, size_t n)
{
    int k = snprintf(out, n, "{\"v\":1,\"t\":\"sig\",\"seq\":%lu,\"id\":\"%08lx\",\"hz\":%lu", (unsigned long)r->seq, (unsigned long)r->id, (unsigned long)r->hz);
    k = put_n(out, n, k, "bw", r->bw);
    k = put_n(out, n, k, "span", r->span);
    if (r->mod && k < (int)n) k += snprintf(out + k, n - (size_t)k, ",\"mod\":\"%s\"", MOD[r->mod % LN_MODS]);
    k = put_n(out, n, k, "bd", r->bd);
    k = put_n(out, n, k, "dev", r->dev);
    if (r->name[0] && k < (int)n) {
        k += snprintf(out + k, n - (size_t)k, ",\"name\":\"");
        for (const char *p = r->name; *p && k + 4 < (int)n; p++) {
            if (*p == '"' || *p == '\\') out[k++] = '\\';
            out[k++] = *p;
        }
        if (k < (int)n) k += snprintf(out + k, n - (size_t)k, "\"");
    }
    k = put_n(out, n, k, "conf", r->conf);
    if (r->flags & LN_F_DBM && k < (int)n) k += snprintf(out + k, n - (size_t)k, ",\"dbm\":%d,\"max\":%d", r->dbm, r->max);
    k = put_n(out, n, k, "n", r->n);
    if (r->flags & LN_F_UNHEARD && k < (int)n) k += snprintf(out + k, n - (size_t)k, ",\"heard\":0");
    k = put_n(out, n, k, "n0", r->n0);
    if (r->flags & LN_F_TIMED && k < (int)n) k += snprintf(out + k, n - (size_t)k, ",\"ms\":%lu", (unsigned long)r->ms);
    k = put_n(out, n, k, "every", r->every);
    k = put_n(out, n, k, "first", r->first);
    k = put_n(out, n, k, "last", r->last);
    char hr[25] = "";
    bool any = false;
    for (int i = 0; i < 24; i++) { hr[i] = (char)('0' + r->hour[i] % 10); any = any || r->hour[i]; }
    hr[24] = 0;
    if (any && k < (int)n) k += snprintf(out + k, n - (size_t)k, ",\"hrs\":\"%s\"", hr);
    k = put_n(out, n, k, "told", r->flags & LN_F_TOLD ? 1 : 0);
    k = put_n(out, n, k, "sv", r->flags & LN_F_SAVED ? 1 : 0);
    k = put_n(out, n, k, "ig", r->flags & LN_F_IGNORE ? 1 : 0);
    if (k < (int)n) k += snprintf(out + k, n - (size_t)k, ",\"state\":\"%s\",\"tune\":\"%s\"}", STATE[r->state % LN_STATES], TUNE[r->tune % LN_TUNES]);
    return k < (int)n ? k : 0;
}

/* 4C 9D, type 8, hops, sender (4), number (2), then id, hz, bw/100, mod,
   conf, dbm, name[12], little endian. */
bool ln_frame(const uint8_t *b, size_t n, ln_row_t *r)
{
    if (n != 10 + 25 || b[0] != 0x4c || b[1] != 0x9d || b[2] != 8) return false;
    b += 10;
    memset(r, 0, sizeof(*r));
    r->id = b[0] | b[1] << 8 | b[2] << 16 | (uint32_t)b[3] << 24;
    r->hz = b[4] | b[5] << 8 | b[6] << 16 | (uint32_t)b[7] << 24;
    r->bw = (b[8] | b[9] << 8) * 100u;
    r->mod = b[10] < LN_MODS ? b[10] : LN_UNKNOWN;       /* unknown is 0, the rest in the format's order */
    r->conf = b[11] > 100 ? 100 : b[11];
    r->dbm = r->max = (int8_t)b[12];
    r->flags = LN_F_DBM;
    for (int i = 0; i < 12 && b[13 + i]; i++) r->name[i] = b[13 + i] < 32 || b[13 + i] > 126 ? '?' : (char)b[13 + i];
    return r->id && r->hz >= 100000u;
}

/* --------------------------------------------------------------- words -- */

/* kHz, up to here; the United States */
static const struct { uint32_t to; const char *use; } USE[] = {
    { 150000, "" }, { 150800, "land mobile band" }, { 152000, "public safety band" }, { 152855, "pager band" }, { 156000, "public safety band" },
    { 157450, "marine band" }, { 157750, "land mobile band" }, { 158115, "pager band" }, { 160200, "public safety band" }, { 161575, "railroad band" },
    { 162025, "marine band" }, { 162375, "government band" }, { 162575, "weather radio band" }, { 174000, "government band" },
    { 300000, "" }, { 320000, "garage and car remotes" }, { 344000, "military air band" }, { 346000, "alarm sensor band" }, { 350000, "military air band" },
    { 420000, "" }, { 433050, "amateur radio band" }, { 434790, "ISM, remotes and sensors" }, { 450000, "amateur radio band" },
    { 454000, "business radio band" }, { 455000, "pager band" }, { 462537, "business radio band" }, { 462737, "FRS and GMRS band" }, { 463000, "pager band" },
    { 467537, "business radio band" }, { 467725, "FRS and GMRS band" }, { 470000, "business radio band" },
    { 851000, "" }, { 869000, "trunked radio band" }, { 894000, "cellular band" },
    { 902000, "" }, { 928000, "ISM, meters and sensors" }, { 929000, "utility telemetry band" }, { 932000, "pager band" }, { 935000, "fixed link band" },
    { 940000, "business radio band" }, { 942000, "fixed link band" }, { 2400000, "" }, { 2483500, "ISM, Wi-Fi and Bluetooth" },
};
const char *ln_band_use(uint32_t hz)
{
    for (size_t i = 0; i < sizeof(USE) / sizeof(USE[0]); i++) if (hz / 1000u < USE[i].to) return USE[i].use;
    return "";
}

void ln_mhz(uint32_t hz, char *out, size_t n)
{
    int k = snprintf(out, n, "%lu.%06lu", (unsigned long)(hz / 1000000u), (unsigned long)(hz % 1000000u));
    if (k <= 0 || (size_t)k >= n) return;
    /* down to a tenth of a kHz, and no zeros after the third place */
    out[k - 2] = 0;
    if (out[k - 3] == '0') out[k - 3] = 0;
}

void ln_khz(uint32_t hz, char *out, size_t n)
{
    if (hz >= 1000000u) snprintf(out, n, "%lu.%lu MHz", (unsigned long)(hz / 1000000u), (unsigned long)(hz / 100000u % 10u));
    else if (hz >= 1000u && hz % 1000u >= 100u && hz < 100000u) snprintf(out, n, "%lu.%lu kHz", (unsigned long)(hz / 1000u), (unsigned long)(hz / 100u % 10u));
    else if (hz >= 1000u) snprintf(out, n, "%lu kHz", (unsigned long)((hz + 500u) / 1000u));
    else snprintf(out, n, "%lu Hz", (unsigned long)hz);
}

void ln_span(uint32_t ms, char *out, size_t n)
{
    if (ms < 1000u) snprintf(out, n, "%lu ms", (unsigned long)ms);
    else if (ms < 10000u && ms % 1000u >= 100u) snprintf(out, n, "%lu.%lu s", (unsigned long)(ms / 1000u), (unsigned long)(ms / 100u % 10u));
    else if (ms < 120000u) snprintf(out, n, "%lu s", (unsigned long)(ms / 1000u));
    else if (ms < 7200000u) snprintf(out, n, "%lu min", (unsigned long)(ms / 60000u));
    else if (ms < 172800000u) snprintf(out, n, "%lu h", (unsigned long)(ms / 3600000u));
    else snprintf(out, n, "%lu days", (unsigned long)(ms / 86400000u));
}

/* --------------------------------------------------------------- table -- */

ln_row_t *ln_find(ln_store_t *s, uint32_t id)
{
    for (int i = 0; i < s->n; i++) if (s->row[i].id == id) return &s->row[i];
    return NULL;
}

/* Which row goes when the table is full: one the user did not save, understood
   ones first, the one not heard for the longest. */
static int least(const ln_store_t *s)
{
    int at = 0;
    uint64_t worst = UINT64_MAX;
    for (int i = 0; i < s->n; i++) {
        const ln_row_t *r = &s->row[i];
        const uint64_t worth = (uint64_t)((r->flags & LN_F_SAVED ? 4 : 0) + (r->state <= LN_LEARNING ? 1 : 0)) << 40 | (r->last ? r->last : r->seq & 0xffffff);
        if (worth < worst) { worst = worth; at = i; }
    }
    return at;
}

ln_row_t *ln_put(ln_store_t *s, const ln_msg_t *m)
{
    const ln_row_t *in = &m->row;
    if (!in->id) return NULL;
    ln_row_t *r = ln_find(s, in->id);
    if (r && in->seq && in->seq < r->seq) return r;      /* older than what is here */
    const ln_row_t was = r ? *r : (ln_row_t){ .id = in->id };
    if (!r) {
        r = &s->row[s->n < LN_ROWS ? s->n++ : least(s)];
        memset(r, 0, sizeof(*r));
    }
    *r = *in;
    r->flags = (uint8_t)(in->flags | (was.flags & (LN_F_TOLD | LN_F_SAVED | LN_F_IGNORE)));
    if (was.flags & LN_F_IGNORE) {
        if ((in->state == LN_IGNORED) == (was.state == LN_IGNORED)) r->flags &= (uint8_t)~LN_F_IGNORE;
        else r->state = was.state;      /* it has not been told yet */
    }
    if (!in->seq) r->seq = was.seq;
    /* A find may say less than a row already here. */
    if (!in->first || (was.first && was.first < in->first)) r->first = was.first;
    if (!in->last) r->last = was.last;
    if (was.n0) r->n0 = was.n0;
    r->n = in->n ? was.n0 + in->n : was.n;
    if (!in->name[0]) memcpy(r->name, was.name, sizeof(r->name));
    if (!m->hours) {
        /* Count the hours here from when it was last heard, the fullest at 9. */
        memcpy(r->hour, was.hour, sizeof(r->hour));
        if (r->last && r->last != was.last) {
            uint8_t *h = &r->hour[r->last / 3600u % 24u];
            if (*h >= 9) for (int i = 0; i < 24; i++) r->hour[i] = (uint8_t)((r->hour[i] + 1) / 2);
            ++*h;
        }
    }
    s->change++;
    return r;
}

/* The 1W found that a row is part of another one, a hopper's channel for
   instance. What was done with it here goes along. */
void ln_gone(ln_store_t *s, uint32_t id, uint32_t into)
{
    ln_row_t *r = ln_find(s, id), *to = into && into != id ? ln_find(s, into) : NULL;
    if (!r) return;
    if (to) to->flags |= r->flags & LN_F_SAVED;
    *r = s->row[--s->n];
    s->change++;
}

/* An ignored row stays so until the 1W's own line of it came: then it is
   either agreed on or told to the 1W (seq 0: no line yet). */
void ln_restart(ln_store_t *s)
{
    s->seq = 0;
    for (int i = 0; i < s->n; i++) {
        s->row[i].seq = 0;
        if (s->row[i].state == LN_IGNORED) s->row[i].flags |= LN_F_IGNORE;
    }
}

bool ln_other_table(const ln_store_t *s, uint32_t tab, uint32_t seq, uint32_t from)
{
    return (tab && s->tab && tab != s->tab) || seq < from;
}

void ln_new_table(ln_store_t *s, uint32_t tab)
{
    for (int i = 0; i < s->n; i++) { s->row[i].flags |= LN_F_TOLD; s->row[i].n0 = s->row[i].n; }
    ln_restart(s);
    s->tab = tab;
    s->change++;
}

bool ln_was_told(ln_store_t *s, uint32_t id)
{
    for (unsigned i = 0; i < LN_TOLD; i++) if (s->told[i] == id) return true;
    const ln_row_t *r = ln_find(s, id);
    return r && r->flags & LN_F_TOLD;
}

void ln_tell(ln_store_t *s, uint32_t id)
{
    ln_row_t *r = ln_find(s, id);
    if (ln_was_told(s, id)) return;
    if (r) r->flags |= LN_F_TOLD;
    s->told[s->told_n++ % LN_TOLD] = id;
    s->change++;
}

bool ln_tellable(const ln_row_t *r) { return r->state != LN_OWN && r->state != LN_IGNORED; }

/* ---------------------------------------------------------------- order -- */

/* The whole key in one number, the biggest first, so that qsort needs nothing
   but the array. The row number is in the low bits. */
static int down(const void *a, const void *b)
{
    const uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return x < y ? 1 : x > y ? -1 : 0;
}

static uint32_t key_of(const ln_row_t *r, ln_sort_t by)
{
    switch (by) {
    case LN_BY_STRONG: return r->flags & LN_F_DBM ? (uint32_t)(r->dbm + 256) : 0;
    case LN_BY_RARE: {
        /* Bursts an hour over the time it was watched, fewest first. */
        if (r->state == LN_STEADY || !r->n) return 0;
        const uint32_t span = r->last > r->first && r->first ? r->last - r->first : 0;
        const uint64_t rate = (uint64_t)r->n * 3600000u / (span + 3600u);
        return UINT32_MAX - (uint32_t)(rate < UINT32_MAX ? rate : UINT32_MAX - 1);
    }
    case LN_BY_SEEN: return r->last;
    default: return r->first ? r->first : 1;
    }
}

int ln_order(const ln_store_t *s, ln_sort_t by, bool all, uint16_t *out, int max)
{
    int n = 0;
    uint64_t *k = malloc(sizeof(*k) * (size_t)(s->n ? s->n : 1));
    if (!k) return 0;
    for (int i = 0; i < s->n; i++) {
        const ln_row_t *r = &s->row[i];
        if (!all && !ln_tellable(r)) continue;
        const uint32_t tie = r->seq < 0x3fffffu ? r->seq : 0x3fffffu;
        k[n++] = (uint64_t)key_of(r, by) << 32 | (uint64_t)tie << 10 | (unsigned)i;
    }
    qsort(k, (size_t)n, sizeof(*k), down);
    if (n > max) n = max;
    for (int i = 0; i < n; i++) out[i] = (uint16_t)(k[i] & 1023u);
    free(k);
    return n;
}
