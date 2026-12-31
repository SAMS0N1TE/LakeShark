#include "morse_core.h"
#include <stdio.h>
#include <string.h>

/* ---- the alphabet ------------------------------------------------------ */

static const struct { const char *code; char c; } MORSE[] = {
    {".-", 'A'}, {"-...", 'B'}, {"-.-.", 'C'}, {"-..", 'D'}, {".", 'E'}, {"..-.", 'F'}, {"--.", 'G'},
    {"....", 'H'}, {"..", 'I'}, {".---", 'J'}, {"-.-", 'K'}, {".-..", 'L'}, {"--", 'M'}, {"-.", 'N'},
    {"---", 'O'}, {".--.", 'P'}, {"--.-", 'Q'}, {".-.", 'R'}, {"...", 'S'}, {"-", 'T'}, {"..-", 'U'},
    {"...-", 'V'}, {".--", 'W'}, {"-..-", 'X'}, {"-.--", 'Y'}, {"--..", 'Z'},
    {"-----", '0'}, {".----", '1'}, {"..---", '2'}, {"...--", '3'}, {"....-", '4'},
    {".....", '5'}, {"-....", '6'}, {"--...", '7'}, {"---..", '8'}, {"----.", '9'},
    {".-.-.-", '.'}, {"--..--", ','}, {"..--..", '?'}, {"-..-.", '/'}, {"-...-", '='}, {".-.-.", '+'},
    {"-....-", '-'}, {".--.-.", '@'}, {"---...", ':'}, {"-.--.", '('}, {"-.--.-", ')'},
    {".----.", '\''}, {".-..-.", '"'},
};
#define NMORSE (sizeof(MORSE) / sizeof(MORSE[0]))

char morse_lookup(const char *code)
{
    for (unsigned i = 0; i < NMORSE; i++)
        if (!strcmp(MORSE[i].code, code)) return MORSE[i].c;
    return 0;
}

const char *morse_code_of(char c)
{
    if (c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A');
    for (unsigned i = 0; i < NMORSE; i++)
        if (MORSE[i].c == c) return MORSE[i].code;
    return NULL;
}

int morse_tape(const char *text, int len, char *out, size_t cap)
{
    size_t n = 0;
    if (!cap) return 0;
    for (int i = 0; i < len; i++) {
        const char *code = text[i] == ' ' ? "/" : morse_code_of(morse_plain(text[i]));
        if (!code) code = "*";
        const size_t k = strlen(code);
        if (n + k + (n ? 1 : 0) + 1 > cap) break;
        if (n) out[n++] = ' ';
        memcpy(out + n, code, k);
        n += k;
    }
    out[n] = 0;
    return (int)n;
}

/* ---- a doubtful letter, and who is calling ----------------------------- */

char morse_plain(char c) { return (char)(c & 0x7F); }
bool morse_doubtful(char c) { return (c & MORSE_DOUBT) != 0; }

static bool letter(char c) { return c >= 'A' && c <= 'Z'; }
static bool digit(char c) { return c >= '0' && c <= '9'; }

/* One or two characters with a letter among them, a figure, one to four letters:
   one like Q1ABC, 2Q1XY or QA5Z. What stands before or behind a stroke does not count. */
static bool is_call(const char *t, int n)
{
    if (n < 3 || n > 7) return false;
    for (int i = 0; i < n; i++) if (!letter(t[i]) && !digit(t[i])) return false;
    int tail = 0;
    while (tail < n && letter(t[n - 1 - tail])) tail++;
    const int fig = n - 1 - tail;
    if (tail < 1 || tail > 4 || fig < 1 || fig > 2) return false;
    return fig == 1 ? letter(t[0]) : letter(t[0]) || letter(t[1]);
}

int morse_call(const char *text, int len, char *out, size_t cap)
{
    /* after DE it is the one who sends; else a call that came twice */
    int at = 0, best = -1, best_n = 0;
    bool de = false, sure_one = false;
    while (at < len) {
        while (at < len && text[at] == ' ') at++;
        int n = 0;
        while (at + n < len && text[at + n] != ' ') n++;
        int k0 = 0, k = 0;                              /* the longest piece between strokes */
        for (int i = 0, from = 0; i <= n; i++)
            if (i == n || text[at + i] == '/') { if (i - from > k) { k0 = from; k = i - from; } from = i + 1; }
        /* one that ends with the text may still be going on */
        const bool whole = at + n < len;
        if (whole && is_call(text + at + k0, k)) {
            bool twice = de;
            for (int p = 0; !twice && p + n < at; p++)
                twice = !memcmp(text + p, text + at, (size_t)n) && (!p || text[p - 1] == ' ') && text[p + n] == ' ';
            if (de || (twice && !sure_one)) { best = at; best_n = n; sure_one |= de; }
        }
        de = n == 2 && text[at] == 'D' && text[at + 1] == 'E';
        at += n;
    }
    if (best < 0 || (size_t)best_n >= cap) { if (cap) out[0] = 0; return 0; }
    memcpy(out, text + best, (size_t)best_n);
    out[best_n] = 0;
    return best_n;
}

void morse_seg_reset(morse_seg_t *g)
{
    memset(g, 0, sizeof(*g));
}

bool morse_seg_empty(const morse_seg_t *g)
{
    return g->letters == 0;
}

bool morse_seg_full(const morse_seg_t *g)
{
    return g->m.len >= MORSE_MSG_MAX;
}

bool morse_seg_add(morse_seg_t *g, char c, uint32_t now_ms, int wpm, int snr_db)
{
    if (g->m.len >= MORSE_MSG_MAX) return false;
    if (c == ' ') {
        if (!g->letters || g->m.text[g->m.len - 1] == ' ') return false;
    } else {
        g->last_ms = now_ms;
        g->wpm_sum += wpm > 0 ? (uint32_t)wpm : 0;
        g->snr_sum += snr_db;
        g->letters++;
        g->sure += !morse_doubtful(c);
    }
    g->m.text[g->m.len++] = c;
    g->m.text[g->m.len] = 0;
    return true;
}

bool morse_seg_due(const morse_seg_t *g, uint32_t now_ms, uint32_t gap_ms, bool keyed)
{
    return g->letters && !keyed && now_ms - g->last_ms >= gap_ms;
}

int morse_seg_take(morse_seg_t *g, morse_msg_t *out)
{
    while (g->m.len && g->m.text[g->m.len - 1] == ' ') g->m.text[--g->m.len] = 0;
    const int n = g->letters ? g->m.len : 0;
    if (n) {
        g->m.text[n] = ' ';               /* the message is over: its last word is whole */
        morse_call(g->m.text, n + 1, g->m.call, sizeof(g->m.call));
        g->m.text[n] = 0;
        *out = g->m;
        out->wpm = (uint8_t)((g->wpm_sum + g->letters / 2u) / g->letters);
        int snr = g->snr_sum / (int32_t)g->letters;
        out->sure = (uint8_t)(100u * g->sure / g->letters);
        out->snr_db = (int8_t)(snr < -99 ? -99 : snr > 127 ? 127 : snr);
    }
    morse_seg_reset(g);
    return n;
}

void morse_ring_init(morse_ring_t *r, morse_msg_t *store, int cap)
{
    r->m = store;
    r->cap = store && cap > 0 ? cap : 0;
    r->head = r->count = 0;
    r->total = 0;
}

void morse_ring_clear(morse_ring_t *r)
{
    r->head = r->count = 0;
}

const morse_msg_t *morse_ring_push(morse_ring_t *r, const morse_msg_t *m)
{
    if (!r->cap) return NULL;
    morse_msg_t *d = &r->m[r->head];
    *d = *m;
    d->seq = r->total++;
    r->head = (r->head + 1) % r->cap;
    if (r->count < r->cap) r->count++;
    return d;
}

const morse_msg_t *morse_ring_at(const morse_ring_t *r, int k)
{
    if (k < 0 || k >= r->count) return NULL;
    return &r->m[(r->head - 1 - k + 2 * r->cap) % r->cap];
}

static int u64_text(char *out, size_t cap, uint64_t v)
{
    if (v >= 1000000u)
        return snprintf(out, cap, "%lu%06lu", (unsigned long)(v / 1000000u), (unsigned long)(v % 1000000u));
    return snprintf(out, cap, "%lu", (unsigned long)v);
}

int morse_csv_header(char *out, size_t cap)
{
    const int n = snprintf(out, cap, "time,freq_hz,tone_hz,wpm,snr_db,text,sure,call\n");
    return n < 0 || (size_t)n >= cap ? -1 : n;
}

int morse_csv_line(char *out, size_t cap, const morse_msg_t *m)
{
    char hz[24];
    u64_text(hz, sizeof(hz), m->freq_hz);
    int n = snprintf(out, cap, "%04d-%02d-%02d %02d:%02d:%02d,%s,%ld,%d,%d,\"", m->year, m->month, m->day,
                     m->hour, m->minute, m->second, hz, (long)m->tone_hz, m->wpm, m->snr_db);
    if (n < 0 || (size_t)n >= cap) return -1;
    for (int i = 0; i < m->len; i++) {
        char c = morse_plain(m->text[i]);
        if (morse_doubtful(m->text[i]) && letter(c)) c = (char)(c - 'A' + 'a');      /* a small letter is a doubtful one */
        if ((unsigned char)c < 32) c = ' ';
        if (c == '"') {
            if ((size_t)n + 2 >= cap) return -1;
            out[n++] = '"';
        }
        if ((size_t)n + 1 >= cap) return -1;
        out[n++] = c;
    }
    const int k = snprintf(out + n, cap - (size_t)n, "\",%u,%s\n", (unsigned)m->sure, m->call);
    return k < 0 || (size_t)(n + k) >= cap ? -1 : n + k;
}

int morse_csv_path(char *out, size_t cap, const char *dir, const char *stem, int year, int month, int day,
                   int hour, int minute, int second)
{
    const int n = second >= 0
        ? snprintf(out, cap, "%s/%s-%04d%02d%02d-%02d%02d%02d.csv", dir, stem, year, month, day, hour, minute, second)
        : snprintf(out, cap, "%s/%s-%04d%02d%02d-%02d%02d.csv", dir, stem, year, month, day, hour, minute);
    return n < 0 || (size_t)n >= cap ? -1 : n;
}

int morse_wrap(const char *text, int len, int width, int *start, int *count, int max)
{
    int n = 0, at = 0;
    if (width < 1) return 0;
    while (at < len && n < max) {
        while (at < len && text[at] == ' ') at++;
        if (at >= len) break;
        int take = len - at;
        if (take > width) {
            int cut = width;
            while (cut > 0 && text[at + cut] != ' ') cut--;
            take = cut > 0 ? cut : width;
        }
        start[n] = at;
        count[n] = take;
        n++;
        at += take;
    }
    return n;
}
