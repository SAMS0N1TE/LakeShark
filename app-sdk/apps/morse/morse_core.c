#include "morse_core.h"
#include <math.h>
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
        const char *code = text[i] == ' ' ? "/" : morse_code_of(text[i]);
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

/* ---- one millisecond of envelope ----------------------------------------- */

void morse_dec_init(morse_dec_t *d)
{
    memset(d, 0, sizeof(*d));
    d->dot_ms = 60;
    morse_dec_tune(d, 55, 10, 0);
}

void morse_dec_tune(morse_dec_t *d, int thr_pct, int snr_db, int fixed_wpm)
{
    if (thr_pct < 20) thr_pct = 20;
    if (thr_pct > 90) thr_pct = 90;
    d->thr_on = (float)thr_pct / 100.0f;
    d->thr_off = d->thr_on - 0.15f;
    if (d->thr_off < 0.05f) d->thr_off = 0.05f;
    d->snr_min = expf((float)snr_db * 0.11512925f);
    d->fixed_dot_ms = fixed_wpm > 0 ? 1200.0f / (float)fixed_wpm : 0;
    if (d->fixed_dot_ms > 0) d->dot_ms = d->fixed_dot_ms;
}

void morse_dec_rest(morse_dec_t *d)
{
    d->floor_e = d->peak_e = 0;
}

static char end_letter(morse_dec_t *d)
{
    if (!d->nsym) return 0;
    d->sym[d->nsym] = 0;
    char c = morse_lookup(d->sym);
    if (!c) c = '*';                 /* heard, but not a letter */
    d->nsym = 0;
    d->sym[0] = 0;
    return c;
}

char morse_dec_ms(morse_dec_t *d, float e)
{
    char out = 0;
    /* Floor: follows quiet quickly, rises slowly. Peak: jumps up, sinks slowly. */
    if (e < d->floor_e || d->floor_e <= 0) d->floor_e = e; else d->floor_e += (e - d->floor_e) * 0.0005f;
    if (e > d->peak_e) d->peak_e = e; else d->peak_e -= (d->peak_e - d->floor_e) * 0.0005f;
    const float thr = d->floor_e + (d->peak_e - d->floor_e) * (d->key ? d->thr_off : d->thr_on);
    const bool snr_ok = d->peak_e > d->floor_e * d->snr_min;
    const bool key = snr_ok && e > thr;
    if (key != d->key) {
        if (d->key) {                /* a mark ended */
            if (d->run_ms >= 12) {
                const bool dash = d->run_ms > 2.0f * d->dot_ms;
                if (d->nsym < 7) {
                    d->sym[d->nsym++] = dash ? '-' : '.';
                    d->sym[d->nsym] = 0;
                }
                if (d->fixed_dot_ms <= 0) {
                    const float unit = dash ? d->run_ms / 3.0f : (float)d->run_ms;
                    d->dot_ms = d->dot_ms * 0.8f + unit * 0.2f;
                    if (d->dot_ms < 20) d->dot_ms = 20;
                    if (d->dot_ms > 300) d->dot_ms = 300;
                }
            }
            d->letter_done = d->word_done = false;
        }
        d->key = key;
        d->run_ms = 0;
    }
    d->run_ms++;
    if (!d->key) {
        if (!d->letter_done && d->run_ms > 2.5f * d->dot_ms) { out = end_letter(d); d->letter_done = true; }
        if (!d->word_done && d->run_ms > 6.0f * d->dot_ms) { if (!out) out = ' '; d->word_done = true; }
    }
    return out;
}

int morse_dec_wpm(const morse_dec_t *d)
{
    return d->dot_ms > 0 ? (int)(1200.0f / d->dot_ms + 0.5f) : 0;
}

float morse_dec_snr_db(const morse_dec_t *d)
{
    return d->floor_e > 0 && d->peak_e > d->floor_e ? 8.6858896f * logf(d->peak_e / d->floor_e) : 0;   /* 20 log10 */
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
        *out = g->m;
        out->wpm = (uint8_t)((g->wpm_sum + g->letters / 2u) / g->letters);
        int snr = g->snr_sum / (int32_t)g->letters;
        out->snr_db = (int8_t)(snr < 0 ? 0 : snr > 127 ? 127 : snr);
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
    const int n = snprintf(out, cap, "time,freq_hz,tone_hz,wpm,snr_db,text\n");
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
        char c = m->text[i];
        if ((unsigned char)c < 32) c = ' ';
        if (c == '"') {
            if ((size_t)n + 2 >= cap) return -1;
            out[n++] = '"';
        }
        if ((size_t)n + 1 >= cap) return -1;
        out[n++] = c;
    }
    if ((size_t)n + 3 > cap) return -1;
    out[n++] = '"';
    out[n++] = '\n';
    out[n] = 0;
    return n;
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
