/* Pulses for fixed-code keys.

   The frame layouts and time elements are those of the encoders in
   flipperzero-firmware, lib/subghz/protocols (Copyright (C) Flipper Devices
   Inc. and contributors, GPL-3.0), which is what wrote the files. The code is
   our own: one table and two frame shapes in place of a file a protocol. */
#include "subghz_keys.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* SPACE: a long space, a start mark, then each bit as a space and a mark.
   MARK:  each bit as a mark and a space; then either a stop mark and the
          guard (stop), or the guard takes the place of the last space.
   The rest have a layout of their own. */
enum { SPACE, MARK, INTERTECHNO, MEGACODE, HORMANN, DOOYA, CHAMBERLAIN, BINRAW };

typedef struct {
    const char *name;
    uint8_t  shape;
    uint16_t te;                    /* the unit the rest count in, us           */
    bool     file_te;               /* the file may bring its own               */
    uint8_t  lo, hi;                /* bits it may have                         */
    uint16_t one[2], zero[2];       /* us per bit: space,mark or mark,space     */
    uint16_t head;                  /* SPACE: the long space, in te             */
    uint16_t start;                 /* SPACE: start mark; MARK: stop mark, us   */
    uint32_t guard1, guard0;        /* MARK: the last space after a 1, a 0, us  */
} format_t;

static const format_t FORMAT[] = {
    {"Princeton",     MARK,  390, true,  1, 64, {1170, 390}, {390, 1170}, 0, 390, 0, 0},
    {"SMC5326",       MARK,  300, true, 25, 25, {900, 300}, {300, 900}, 0, 300, 0, 0},
    {"CAME",          SPACE, 320, false, 1, 64, {640, 320}, {320, 640}, 16, 320, 0, 0},
    {"Nice FLO",      SPACE, 700, false, 1, 64, {1400, 700}, {700, 1400}, 36, 700, 0, 0},
    {"Holtek",        SPACE, 430, false, 40, 40, {870, 430}, {430, 870}, 36, 430, 0, 0},
    {"Holtek_HT12X",  SPACE, 320, true, 12, 12, {640, 320}, {320, 640}, 36, 320, 0, 0},
    {"GateTX",        SPACE, 350, false, 24, 24, {700, 350}, {350, 700}, 49, 700, 0, 0},
    {"Ansonic",       SPACE, 555, false, 12, 12, {555, 1111}, {1111, 555}, 35, 555, 0, 0},
    {"Doitrand",      SPACE, 400, false, 37, 37, {1100, 400}, {400, 1100}, 62, 700, 0, 0},
    {"Linear",        MARK,  500, false, 10, 10, {1500, 500}, {500, 1500}, 0, 0, 21000, 22000},
    {"LinearDelta3",  MARK,  500, false, 8, 8, {500, 3500}, {2000, 2000}, 0, 0, 36500, 35000},
    {"Clemsa",        MARK,  385, false, 18, 18, {2695, 385}, {385, 2695}, 0, 0, 19250, 21560},
    {"BETT",          MARK,  340, false, 18, 18, {2000, 340}, {340, 2000}, 0, 0, 14340, 16000},
    {"Intertechno_V3", INTERTECHNO, 275, false, 32, 36, {0, 0}, {0, 0}, 0, 0, 0, 0},
    {"MegaCode",      MEGACODE, 1000, false, 24, 24, {0, 0}, {0, 0}, 0, 0, 0, 0},
    {"Hormann HSM",   HORMANN, 500, false, 44, 44, {1000, 500}, {500, 1000}, 0, 0, 0, 0},
    {"Dooya",         DOOYA, 366, false, 40, 40, {733, 366}, {366, 733}, 0, 0, 0, 0},
    {"Cham_Code",     CHAMBERLAIN, 1000, false, 7, 9, {0, 0}, {0, 0}, 0, 0, 0, 0},
    {"BinRAW",        BINRAW, 0, true, 0, 0, {0, 0}, {0, 0}, 0, 0, 0, 0},
};

static const char *const ROLLING[] = {
    "KeeLoq", "Star Line", "Nice FloR-S", "Nice One", "Somfy Telis", "Somfy Keytis", "Security+ 1.0",
    "Security+ 2.0", "CAME Atomo", "Faac SLH", "Alutech AT-4N", "KingGates Stylo4k", "Scher-Khan", "KIA Seed",
    "BFT Mitto", "Jarolift", "Ditec GOL4", "Beninca ARC", "Hormann BiSecur", "Honda", "Ford V0", "Subaru",
};

static const format_t *format_of(const char *proto)
{
    for (size_t i = 0; i < sizeof(FORMAT) / sizeof(FORMAT[0]); i++)
        if (!strcmp(proto, FORMAT[i].name)) return &FORMAT[i];
    return NULL;
}

sgk_class_t sgk_class(const char *proto)
{
    if (!strcmp(proto, "RAW") || !strcmp(proto, "LR2021_IQ")) return SGK_RAW;
    for (size_t i = 0; i < sizeof(ROLLING) / sizeof(ROLLING[0]); i++)
        if (!strcmp(proto, ROLLING[i])) return SGK_ROLLING;
    return format_of(proto) ? SGK_FIXED : SGK_OTHER;
}

static const char *value_of(const char *line, const char *key)
{
    const size_t n = strlen(key);
    if (strncmp(line, key, n) || line[n] != ':') return NULL;
    line += n + 1;
    while (*line == ' ') line++;
    return line;
}

/* The next hex byte at *p, -1 at the end or at anything else. */
static int hex_byte(const char **p)
{
    while (**p == ' ') (*p)++;
    int v = 0;
    for (int i = 0; i < 2; i++, (*p)++) {
        const char c = **p;
        if (!isxdigit((unsigned char)c)) return -1;
        v = v * 16 + (c <= '9' ? c - '0' : (c | 32) - 'a' + 10);
    }
    return v;
}

void sgk_line(sgk_key_t *k, const char *line)
{
    const char *v;
    if ((v = value_of(line, "Protocol"))) {
        snprintf(k->proto, sizeof(k->proto), "%.*s", (int)strcspn(v, "\r\n"), v);
        k->cls = (uint8_t)sgk_class(k->proto);
    } else if ((v = value_of(line, "Bit"))) {
        const unsigned long n = strtoul(v, NULL, 10);
        k->bits = n > 0xffff ? 0 : (uint16_t)n;
    } else if ((v = value_of(line, "TE"))) {
        k->te = (uint32_t)strtoul(v, NULL, 10);
    } else if ((v = value_of(line, "Guard_time"))) {
        const unsigned long n = strtoul(v, NULL, 10);
        k->guard = n > 1000 ? 0 : (uint16_t)n;
    } else if ((v = value_of(line, "Repeat"))) {
        const unsigned long n = strtoul(v, NULL, 10);
        k->repeat = n > 20 ? 20 : (uint16_t)n;
    } else if ((v = value_of(line, "Key"))) {
        uint64_t key = 0;
        int n = 0;
        for (int b; n < 8 && (b = hex_byte(&v)) >= 0; n++) key = key << 8 | (unsigned)b;
        k->key = key;
        k->has_key = n == 8;
    }
}

const char *sgk_refusal(const sgk_key_t *k)
{
    if (k->cls == SGK_ROLLING) return "Rolling code: this press is used up";
    if (k->cls == SGK_RAW) return NULL;
    const format_t *f = format_of(k->proto);
    if (!f) return k->proto[0] ? "No pulse timings for this protocol" : "No protocol in the file";
    if (f->file_te && k->te && (k->te < 30 || k->te > 5000)) return "The time element makes no sense";
    if (f->shape == BINRAW) return k->te ? NULL : "No time element in the file";
    if (!k->has_key) return "No key in the file";
    if (k->bits < f->lo || k->bits > f->hi || (f->shape == INTERTECHNO && k->bits != 32 && k->bits != 36))
        return "Not a length this protocol has";
    return NULL;
}

/* Pulses being laid down: two of one level become one. */
typedef struct { int32_t *e; int n, cap; bool full; } lay_t;
static void put(lay_t *l, int32_t v)
{
    if (!v || l->full) return;
    if (l->n && (l->e[l->n - 1] > 0) == (v > 0)) {
        if (labs((long)l->e[l->n - 1]) < 10000000L) l->e[l->n - 1] += v;
        return;
    }
    if (l->n >= l->cap) { l->full = true; return; }
    l->e[l->n++] = v;
}

static uint32_t unit_of(const format_t *f, const sgk_key_t *k)
{
    return f->file_te && k->te ? k->te : f->te;
}
/* A time in the table, in the file's own time element when it has one. */
static int32_t us(const format_t *f, uint32_t te, uint32_t t)
{
    return (int32_t)(te == f->te ? t : t * te / f->te);
}

static uint16_t came_head(uint16_t bits)
{
    return bits == 24 || bits == 42 ? 76 : bits == 12 || bits == 18 ? 47 : bits == 25 ? 36 : 16;
}

static uint64_t nibbles(uint64_t key, int bits)
{
    uint64_t v = 0;
    for (int i = bits; i-- > 0;) v = v << 4 | (key >> i & 1 ? 3 : 7);
    return v;
}

static void frame(const format_t *f, const sgk_key_t *k, lay_t *l)
{
    const uint32_t te = unit_of(f, k);
    const int32_t t = (int32_t)te;
#define BIT(i) ((k->key >> (i)) & 1u)
    switch (f->shape) {
    case SPACE: {
        const int32_t head = f->head == 16 ? came_head(k->bits) : f->head;
        put(l, us(f, te, f->start));
        for (int i = k->bits; i-- > 0;) {
            const uint16_t *b = BIT(i) ? f->one : f->zero;
            put(l, -us(f, te, b[0]));
            put(l, us(f, te, b[1]));
        }
        put(l, -t * head);
        break;
    }
    case MARK:
        for (int i = k->bits; i-- > 0;) {
            const uint16_t *b = BIT(i) ? f->one : f->zero;
            put(l, us(f, te, b[0]));
            if (i || f->start) put(l, -us(f, te, b[1]));
            else put(l, -(int32_t)(BIT(0) ? f->guard1 : f->guard0));
        }
        if (f->start) {
            put(l, us(f, te, f->start));
            put(l, -t * (k->guard ? k->guard : f->hi == 25 ? 25 : 30));
        }
        break;
    case INTERTECHNO:                       /* a bit is two pairs: 1 long-short, 0 short-long */
        put(l, t); put(l, -t * 10);
        for (int i = k->bits; i-- > 0;) {
            const bool dim = k->bits == 36 && i == 8;
            put(l, t); put(l, !dim && BIT(i) ? -t * 5 : -t);
            put(l, t); put(l, dim || BIT(i) ? -t : -t * 5);
        }
        put(l, t); put(l, -t * 38);
        break;
    case MEGACODE: {                        /* one mark in six units, at the sixth for a 1, the third for a 0 */
        for (int i = k->bits; i-- > 0;) {
            put(l, t);
            if (i) put(l, -t * (BIT(i) ? BIT(i - 1) ? 5 : 2 : BIT(i - 1) ? 8 : 5));
        }
        put(l, -t * (BIT(0) ? 11 : 14));
        break;
    }
    case HORMANN:
        put(l, t * 24); put(l, -t);
        for (int i = k->bits; i-- > 0;) { put(l, BIT(i) ? 2 * t : t); put(l, BIT(i) ? -t : -2 * t); }
        break;
    case DOOYA:
        put(l, t * 13); put(l, -1466);
        for (int i = k->bits; i-- > 0;) { put(l, BIT(i) ? 733 : 366); put(l, BIT(i) ? -366 : -733); }
        put(l, -733 * 12 - (BIT(0) ? 733 : 366));
        break;
    case CHAMBERLAIN: {                     /* four units a bit, the mark last */
        uint64_t v = nibbles(k->key, k->bits);
        const int n = k->bits == 8 ? 40 : 44;
        if (k->bits == 7) v = (v >> 4) << 16 | (v & 0xF) << 4 | 0x10000001101ull;
        else if (k->bits == 8) v = (v >> 12) << 16 | (v & 0xFF) << 4 | 0x1000001001ull;
        else v = v << 4 | 0x10000000001ull;
        for (int i = n; i-- > 0;) if (l->n || (v >> i & 1)) put(l, v >> i & 1 ? t : -t);
        put(l, -t * 39);
        break;
    }
    default: break;
    }
#undef BIT
}

/* A press of a real remote says its frame several times and a receiver wants
   two or three the same. Ten, as a Flipper sends, or what fits in 3 s and
   the edges there are. */
static int repeat_frames(sgk_key_t *k, lay_t *l, int first)
{
    const int one = l->n - first;
    uint64_t span = 0;
    for (int i = first; i < l->n; i++) span += (uint64_t)labs((long)l->e[i]);
    if (l->full || one < 2 || !span) return 0;
    const int want = k->repeat ? k->repeat : 10;
    int n = 1;
    while (n < want && l->n + one <= l->cap && span * (unsigned)(n + 1) <= 3000000u) {
        memcpy(l->e + l->n, l->e + first, (size_t)one * sizeof(l->e[0]));
        l->n += one;
        n++;
    }
    k->frames = n;
    return l->n;
}

int sgk_build(sgk_key_t *k, int32_t *edges, int cap)
{
    const format_t *f = format_of(k->proto);
    if (!f || f->shape == BINRAW || sgk_refusal(k)) return 0;
    lay_t l = {.e = edges, .cap = cap > 4096 ? 4096 : cap};
    frame(f, k, &l);
    int n = repeat_frames(k, &l, 0);
    if (n && f->shape == HORMANN && n + 2 <= l.cap) {       /* the sync mark ends the last one too */
        put(&l, 12000); put(&l, -500);
        n = l.n;
    }
    return n;
}

bool sgk_load(const char *path, subghz_file_t *f, sgk_key_t *k, int32_t *edges,
              int cap, char *line, size_t line_len)
{
    memset(k, 0, sizeof(*k));
    FILE *in = f->filetype_ok && !f->invalid ? fopen(path, "r") : NULL;
    if (!in) return false;
    lay_t l = {.e = edges, .cap = cap > 4096 ? 4096 : cap};
    unsigned left = 0, block = 0;
    bool bad = false;
    while (fgets(line, (int)line_len, in)) {
        const char *v;
        sgk_line(k, line);
        if ((v = value_of(line, "Bit_RAW"))) {
            block = left = (unsigned)strtoul(v, NULL, 10);
            if (block > 65535) bad = true;
        } else if (!bad && left && (v = value_of(line, "Data_RAW"))) {
            /* The bits stand at the right of their bytes: skip the filling. */
            unsigned skip = (8 - block % 8) % 8;
            for (int b; left && (b = hex_byte(&v)) >= 0;)
                for (int i = 7; i >= 0 && left; i--) {
                    if (skip) { skip--; continue; }
                    left--;
                    if (l.n || (b >> i & 1)) put(&l, b >> i & 1 ? (int32_t)k->te : -(int32_t)k->te);
                }
            if (left) bad = true;
        }
    }
    fclose(in);
    if (bad || sgk_refusal(k) || k->cls != SGK_FIXED) return false;
    int n;
    if (format_of(k->proto)->shape == BINRAW) {
        if (l.n && l.e[l.n - 1] > 0) put(&l, -(int32_t)k->te * 20);
        n = repeat_frames(k, &l, 0);
    } else n = sgk_build(k, edges, cap);
    if (n < 2) return false;
    f->edges = f->edges_total = n;
    f->span_us = subghz_span_us(edges, (size_t)n);
    f->bitrate = f->deviation_hz = 0;       /* a comment's words, not the key's */
    strcpy(f->protocol, "RAW");
    return true;
}

void sgk_text(const sgk_key_t *k, char *out, size_t n)
{
    /* Some files have a start bit or all ones above the code: never sent. */
    const uint64_t key = k->bits && k->bits < 64 ? k->key & ((1ull << k->bits) - 1) : k->key;
    if (!k->has_key) snprintf(out, n, "%s", k->proto);
    else if (key >> 32)
        snprintf(out, n, "%s, %u bits, %lX%08lX", k->proto, k->bits, (unsigned long)(key >> 32), (unsigned long)(key & 0xffffffffu));
    else snprintf(out, n, "%s, %u bits, %0*lX", k->proto, k->bits, (k->bits + 3) / 4 > 8 ? 8 : (k->bits + 3) / 4, (unsigned long)key);
}
