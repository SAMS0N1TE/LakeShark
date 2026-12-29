#include "speech_words.h"

#include <string.h>

/* The file: "LSWD", version, words, blocks, bytes; 64 + 64 code lengths; one
   uint32 bit offset per block and one for the end; then the bits. 32 words to a
   block, each: letters shared with the word before (6 bits, 0 for the first),
   its other letters, an end, its signs, an end. Letters: 0 end, 1..26, 27 '. */
#define HEAD 20
#define PER  32

static uint32_t u32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

bool sw_add(sw_t *w, sw_read_fn read, void *ctx, uint32_t bytes)
{
    if (w->lists >= SW_LISTS || !read || bytes < HEAD + 128 + 8) return false;
    sw_list_t *l = &w->list[w->lists];
    uint8_t h[HEAD];
    if (!read(ctx, 0, h, HEAD) || memcmp(h, "LSWD", 4) || u32(h + 4) != 1 || u32(h + 16) != bytes) return false;
    l->words = u32(h + 8);
    l->blocks = u32(h + 12);
    if (!l->words || l->words > UINT32_MAX - PER || l->blocks != (l->words + PER - 1) / PER || l->blocks > (bytes - HEAD - 128) / 4 - 1) return false;
    if (!read(ctx, HEAD, l->len, 128)) return false;
    for (int k = 0; k < 2; k++) for (int i = 0; i < 64; i++) if (l->len[k][i] > 15) return false;
    memset(l->top, 0, sizeof(l->top));
    for (int i = 0; i < SW_HELD; i++) if (w->held[i].l == l) w->held[i].l = NULL;
    l->read = read;
    l->ctx = ctx;
    l->bytes = bytes;
    l->index = HEAD + 128;
    l->body = l->index + 4 * (l->blocks + 1);
    w->lists++;
    return true;
}
static bool from_mem(void *ctx, uint32_t off, void *to, uint32_t n) { memcpy(to, (const uint8_t *)ctx + off, n); return true; }
bool sw_add_mem(sw_t *w, const void *list, uint32_t bytes) { return sw_add(w, from_mem, (void *)(uintptr_t)list, bytes); }

typedef struct { const uint8_t *p; uint32_t at, end; bool bad; } bits_t;
static unsigned bit(bits_t *b)
{
    if (b->at >= b->end) { b->bad = true; return 0; }
    const unsigned v = b->p[b->at >> 3] >> (7 - (b->at & 7)) & 1;
    b->at++;
    return v;
}
/* Canonical code: shorter codes first, equal lengths by value. */
typedef struct { uint16_t count[16]; uint8_t sym[64]; } code_t;
static void code(code_t *c, const uint8_t len[64])
{
    memset(c, 0, sizeof(*c));
    int n = 0;
    for (int l = 1; l < 16; l++)
        for (int i = 0; i < 64; i++) if (len[i] == l) { c->count[l]++; c->sym[n++] = (uint8_t)i; }
}
static int symbol(bits_t *b, const code_t *c)
{
    int v = 0, first = 0, index = 0;
    for (int l = 1; l < 16; l++) {
        v |= (int)bit(b);
        const int n = c->count[l];
        if (v - n < first) return c->sym[index + v - first];
        index += n;
        first = (first + n) << 1;
        v <<= 1;
    }
    b->bad = true;
    return 0;
}

static bool open_block(sw_t *w, const sw_list_t *l, uint32_t i, bits_t *b)
{
    uint8_t o[8];
    int at_held = 0;
    for (int k = 0; k < SW_HELD; k++) {
        if (w->held[k].l == l && w->held[k].i == i) {
            w->held[k].used = ++w->clock;
            *b = (bits_t){ w->held[k].b, w->held[k].from, w->held[k].from + w->held[k].bits, false };
            return true;
        }
        if (w->held[k].used < w->held[at_held].used) at_held = k;
    }
    if (!l->read(l->ctx, l->index + 4 * i, o, 8)) return false;
    const uint32_t from = u32(o), to = u32(o + 4), at = l->body + from / 8, n = (to + 7) / 8 - from / 8;
    if (to <= from || n > SW_BLOCK || at + n > l->bytes) return false;
    w->held[at_held].l = NULL;
    if (!l->read(l->ctx, at, w->held[at_held].b, n)) return false;
    w->held[at_held].l = l;
    w->held[at_held].i = i;
    w->held[at_held].bits = to - from;
    w->held[at_held].from = from & 7;
    w->held[at_held].used = ++w->clock;
    w->reads++;
    *b = (bits_t){ w->held[at_held].b, from & 7, (from & 7) + (to - from), false };
    return true;
}
/* Key of the next word in the block, as letter codes with a 0 behind. */
static bool next_key(bits_t *b, const code_t *c, uint8_t key[SW_WORD])
{
    int n = 0;
    for (int i = 0; i < 6; i++) n = n << 1 | (int)bit(b);
    while (!b->bad && n < SW_WORD) {
        const int s = symbol(b, c);
        key[n++] = (uint8_t)s;
        if (!s) return !b->bad;
    }
    return false;
}

static int find(sw_t *w, const uint8_t *key, uint8_t *said)
{
    code_t letters, signs;
    for (int k = 0; k < w->lists; k++) {
        sw_list_t *l = &w->list[k];
        uint8_t have[SW_WORD] = { 0 };
        bits_t b;
        code(&letters, l->len[0]);
        uint32_t lo = 0, hi = l->blocks;        /* the last block whose first word is not behind the key */
        for (uint32_t node = 1; hi - lo > 1; ) {
            const uint32_t mid = (lo + hi) / 2;
            uint8_t *top = node < SW_TOP ? l->top[node] : NULL;
            int c = top && top[0] ? strncmp((const char *)top, (const char *)key, sizeof(l->top[0])) : 0;
            if (!c) {                           /* not met yet, or the same as far as it was kept */
                if (!open_block(w, l, mid, &b) || !next_key(&b, &letters, have)) return 0;
                if (top) memcpy(top, have, sizeof(l->top[0]));
                c = strcmp((const char *)have, (const char *)key);
            }
            if (c <= 0) lo = mid; else hi = mid;
            if (node < SW_TOP) node = 2 * node + (c <= 0);
        }
        if (!open_block(w, l, lo, &b)) return 0;
        code(&signs, l->len[1]);
        memset(have, 0, sizeof(have));
        const uint32_t last = lo + 1 == l->blocks ? l->words - lo * PER : PER;
        for (uint32_t i = 0; i < last; i++) {
            if (!next_key(&b, &letters, have)) return 0;
            const int c = strcmp((const char *)have, (const char *)key);
            int n = 0, s;
            while ((s = symbol(&b, &signs)) && !b.bad) if (n < SW_SAID) said[n++] = (uint8_t)s;
            if (b.bad) return 0;
            if (c == 0) return n;
            if (c > 0) break;
        }
    }
    return 0;
}

/* The signs, by the numbers the small voices give them. */
enum { SPACE = 3, S_A = 13, S_I, S_O, S_T, S_W, S_Y, S_b, S_d, S_f, S_h, S_i, S_j, S_k, S_l, S_m, S_n, S_p, S_s, S_t, S_u, S_v, S_w, S_z,
       S_ae, S_dh, S_ng, S_uh0, S_ah, S_aw, S_schwa, S_eh, S_er, S_g, S_ih, S_r, S_sh, S_oo, S_uh, S_zh, S_dj, S_tsh, FIRST, SECOND, S_th, S_l0, S_i0 };
static bool in(uint8_t s, const uint8_t *set, int n) { return memchr(set, s, (size_t)n) != NULL; }
#define IN(s, ...) in(s, (const uint8_t[]){ __VA_ARGS__ }, (int)sizeof((const uint8_t[]){ __VA_ARGS__ }))
#define AFTER_VOWEL(s) IN(s, S_A, S_I, S_O, S_W, S_Y, S_i, S_u, S_ae, S_ah, S_schwa, S_eh, S_ih, S_r, S_oo, S_uh)

static int put(uint8_t *said, int n, int s) { if (n < SW_SAID) said[n++] = (uint8_t)s; return n; }
static int end_s(uint8_t *said, int n)
{
    const uint8_t s = said[n - 1];
    if (IN(s, S_p, S_t, S_k, S_f, S_th)) return put(said, n, S_s);
    if (IN(s, S_s, S_z, S_sh, S_zh, S_tsh, S_dj)) n = put(said, n, S_i0);
    return put(said, n, S_z);
}
static int end_ed(uint8_t *said, int n)
{
    const uint8_t s = said[n - 1];
    if (IN(s, S_p, S_k, S_f, S_th, S_sh, S_s, S_tsh)) return put(said, n, S_t);
    if (s == S_t && n > 1 && AFTER_VOWEL(said[n - 2])) said[n - 1] = S_T;
    if (s == S_t || s == S_d) n = put(said, n, S_i0);
    return put(said, n, S_d);
}
static int end_ing(uint8_t *said, int n)
{
    if (said[n - 1] == S_t && n > 1 && AFTER_VOWEL(said[n - 2])) said[n - 1] = S_T;
    return put(said, put(said, n, S_ih), S_ng);
}

#define L(c) ((c) - 'a' + 1)
/* key without its last `cut` letters, `more` put behind. */
static int stem(sw_t *w, const uint8_t *key, int len, int cut, int more, uint8_t *said)
{
    uint8_t k[SW_WORD + 1];
    int n = len - cut;
    if (n < 2) return 0;
    memcpy(k, key, (size_t)n);
    if (more) k[n++] = (uint8_t)more;
    k[n] = 0;
    return find(w, k, said);
}
static int ending(sw_t *w, const uint8_t *k, int len, uint8_t *said)
{
    int n = 0;
    const uint8_t a = k[len - 1], b = len > 1 ? k[len - 2] : 0, c = len > 2 ? k[len - 3] : 0;
    if (len > 2 && b == 27 && a == L('s')) return (n = stem(w, k, len, 2, 0, said)) ? end_s(said, n) : 0;
    if (len > 2 && a == 27 && b == L('s')) return stem(w, k, len, 1, 0, said);
    if (len > 3 && a == L('s') && b != L('s')) {
        if (c == L('i') && b == L('e')) n = stem(w, k, len, 3, L('y'), said);
        if (!n) n = stem(w, k, len, 1, 0, said);
        if (!n && b == L('e')) n = stem(w, k, len, 2, 0, said);
        if (n) return end_s(said, n);
    }
    if (len > 4 && a == L('d') && b == L('e')) {
        if (c == L('i')) n = stem(w, k, len, 3, L('y'), said);
        if (!n) n = stem(w, k, len, 1, 0, said);
        if (!n && c != L('e')) n = stem(w, k, len, 2, 0, said);
        if (!n && c == k[len - 4]) n = stem(w, k, len, 3, 0, said);
        if (n) return end_ed(said, n);
    }
    if (len > 5 && a == L('g') && b == L('n') && c == L('i')) {
        n = stem(w, k, len, 3, 0, said);
        if (!n) n = stem(w, k, len, 3, L('e'), said);
        if (!n && k[len - 4] == k[len - 5]) n = stem(w, k, len, 4, 0, said);
        if (n) return end_ing(said, n);
    }
    return 0;
}

static int one(sw_t *w, const uint8_t *k, int len, uint8_t *said)
{
    const int n = find(w, k, said);
    return n ? n : ending(w, k, len, said);
}

sw_how_t sw_word(sw_t *w, const char *word, uint8_t said[SW_SAID], int *out)
{
    uint8_t k[SW_WORD + 1];
    int n = 0, len = 0;
    bool vowel = false;
    *out = 0;
    for (const char *p = word; *p; p++) {
        const char c = *p >= 'A' && *p <= 'Z' ? (char)(*p + 32) : *p;
        if (c == '\'' ? len == 0 : c < 'a' || c > 'z') continue;
        if (len >= SW_WORD - 1) return SW_NONE;
        if (strchr("aeiouy", c)) vowel = true;
        k[len++] = c == '\'' ? 27 : (uint8_t)L(c);
    }
    k[len] = 0;
    if (!len) return SW_NONE;
    if ((*out = find(w, k, said))) return SW_LISTED;
    if (len > 1 && k[len - 1] == 27 && k[len - 2] != L('s')) { k[--len] = 0; if ((*out = find(w, k, said))) return SW_LISTED; }
    if ((*out = ending(w, k, len, said))) return SW_ENDING;
    if (!vowel && len <= 6) {
        for (int i = 0; i < len; i++) {
            uint8_t s[SW_SAID];
            const uint8_t letter[2] = { k[i], 0 };
            const int m = k[i] == 27 ? 0 : find(w, letter, s);
            if (n && m) n = put(said, n, SPACE);
            for (int j = 0; j < m; j++) n = put(said, n, s[j]);
        }
        *out = n;
        return n ? SW_LETTERS : SW_NONE;
    }
    for (int i = w->join ? len - 3 : 0; i >= 4; i--) {        /* pine + grove: the longest first part */
        uint8_t head[SW_WORD + 1], tail[SW_SAID];
        memcpy(head, k, (size_t)i);
        head[i] = 0;
        const int m = one(w, k + i, len - i, tail);
        if (!m || memchr(tail, SPACE, (size_t)m) || !(n = find(w, head, said))) continue;
        for (int j = 0; j < m; j++) n = put(said, n, tail[j] == FIRST ? SECOND : tail[j]);
        *out = n;
        return SW_JOINED;
    }
    return SW_NONE;
}

static const char *const IPA[SW_SIGNS] = {
    [SPACE] = " ", [S_A] = "e\xC9\xAA", [S_I] = "a\xC9\xAA", [S_O] = "o\xCA\x8A", [S_T] = "t", [S_W] = "a\xCA\x8A", [S_Y] = "\xC9\x94\xC9\xAA",
    [S_b] = "b", [S_d] = "d", [S_f] = "f", [S_h] = "h", [S_i] = "i", [S_j] = "j", [S_k] = "k", [S_l] = "l", [S_m] = "m", [S_n] = "n", [S_p] = "p",
    [S_s] = "s", [S_t] = "t", [S_u] = "u", [S_v] = "v", [S_w] = "w", [S_z] = "z", [S_ae] = "\xC3\xA6", [S_dh] = "\xC3\xB0", [S_ng] = "\xC5\x8B",
    [S_uh0] = "\xC9\x99", [S_ah] = "\xC9\x91", [S_aw] = "\xC9\x94", [S_schwa] = "\xC9\x99", [S_eh] = "\xC9\x9B", [S_er] = "\xC9\x9D",
    [S_g] = "\xC9\xA1", [S_ih] = "\xC9\xAA", [S_r] = "\xC9\xB9", [S_sh] = "\xCA\x83", [S_oo] = "\xCA\x8A", [S_uh] = "\xCA\x8C", [S_zh] = "\xCA\x92",
    [S_dj] = "d\xCA\x92", [S_tsh] = "t\xCA\x83", [FIRST] = "\xCB\x88", [SECOND] = "\xCB\x8C", [S_th] = "\xCE\xB8", [S_l0] = "\xC9\x99", [S_i0] = "\xC9\xAA",
};

int sw_ipa(const uint8_t *said, int n, char *out, size_t cap)
{
    size_t at = 0;
    if (!cap) return 0;
    for (int i = 0; i < n; i++) {
        const char *s = said[i] < SW_SIGNS ? IPA[said[i]] : NULL;
        if (!s) continue;
        const uint8_t next = i + 1 < n ? said[i + 1] : 0;
        if (said[i] == S_schwa && next == S_r) { s = "\xC9\x9A"; i++; }     /* the voices have one sound for these two */
        else if (said[i] == S_er && next == S_r) i++;
        const size_t m = strlen(s);
        if (at + m >= cap) break;
        memcpy(out + at, s, m);
        at += m;
    }
    out[at] = 0;
    return (int)at;
}

int sw_from_ipa(const char *p, uint8_t *said, int cap)
{
    int n = 0;
    while (*p && n + 1 < cap) {
        int best = 0;
        size_t len = 0;
        if (!strncmp(p, "\xC9\x9A", 2)) { said[n++] = S_schwa; said[n++] = S_r; p += 2; continue; }
        if (!strncmp(p, "\xC9\x9D", 2)) { said[n++] = S_er; said[n++] = S_r; p += 2; continue; }
        for (int i = 0; i < SW_SIGNS; i++) {
            const size_t m = IPA[i] ? strlen(IPA[i]) : 0;
            if (m > len && !strncmp(p, IPA[i], m)) { best = i == S_T ? S_t : i == S_l0 || i == S_uh0 ? S_schwa : i == S_i0 ? S_ih : i; len = m; }
        }
        if (!len) { p++; continue; }
        if (*p != ' ' || (n && said[n - 1] != SPACE)) said[n++] = (uint8_t)best;
        p += len;
    }
    return n;
}
