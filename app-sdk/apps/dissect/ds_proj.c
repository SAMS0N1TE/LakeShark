/* DISSECT projects as plain data. See ds_proj.h. */
#include "ds_proj.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAGIC "DSPROJ1 "

/* ---- text ----------------------------------------------------------------- */

static size_t add(char *out, size_t n, size_t cap, const char *fmt, ...)
{
    if (n >= cap) return cap;
    va_list ap;
    va_start(ap, fmt);
    const int k = vsnprintf(out + n, cap - n, fmt, ap);
    va_end(ap);
    return k < 0 || (size_t)k >= cap - n ? cap : n + (size_t)k;
}

static uint32_t crc32(const char *s, size_t n)
{
    static const uint32_t t[16] = {
        0x00000000, 0x1DB71064, 0x3B6E20C8, 0x26D930AC, 0x76DC4190, 0x6B6B51F4, 0x4DB26158, 0x5005713C,
        0xEDB88320, 0xF00F9344, 0xD6D6A3E8, 0xCB61B38C, 0x9B64C2B0, 0x86D3D2D4, 0xA00AE278, 0xBDBDF21C,
    };
    uint32_t c = 0xFFFFFFFFu;
    for (size_t i = 0; i < n; i++) {
        c ^= (uint8_t)s[i];
        c = t[c & 15] ^ (c >> 4);
        c = t[c & 15] ^ (c >> 4);
    }
    return ~c;
}

/* The app's libc has no scanf, and strtoll is not worth its size here. */
static bool num(const char **at, int64_t *v)
{
    const char *p = *at;
    while (*p == ' ') p++;
    const bool neg = *p == '-';
    if (neg) p++;
    if (*p < '0' || *p > '9') return false;
    int64_t n = 0;
    for (; *p >= '0' && *p <= '9'; p++) {
        if (n > (INT64_MAX - 9) / 10) return false;
        n = n * 10 + (*p - '0');
    }
    if (*p && *p != ' ') return false;
    *at = p;
    *v = neg ? -n : n;
    return true;
}

static bool nums(const char **at, int64_t *v, int n)
{
    while (n--) if (!num(at, v++)) return false;
    if (**at == ' ') ++*at;         /* the rest of the line is a name */
    return true;
}

static bool word(const char **at, const char *w)
{
    const size_t n = strlen(w);
    if (strncmp(*at, w, n) || ((*at)[n] && (*at)[n] != ' ')) return false;
    *at += n;
    if (**at == ' ') ++*at;
    return true;
}

/* Cuts the next line off *at; NULL at the end. */
static char *line(char **at)
{
    char *s = *at;
    if (!*s) return NULL;
    char *e = strchr(s, '\n');
    if (e) { *e = 0; *at = e + 1; } else *at = s + strlen(s);
    const size_t n = strlen(s);
    if (n && s[n - 1] == '\r') s[n - 1] = 0;
    return s;
}

/* ---- the file ------------------------------------------------------------- */

static size_t write_proto(const pj_proto_t *k, char *out, size_t n, size_t cap)
{
    n = add(out, n, cap, "protocol %lu %u %lu %llu %d %d %s\n", (unsigned long)k->id, k->mod,
            (unsigned long)k->baud_milli, (unsigned long long)k->center_hz, k->pick, k->guess, k->name);
    for (int i = 0; i < k->nfield && i < PJ_FIELDS; i++) {
        const lap_sig_field_t *f = &k->field[i];
        n = add(out, n, cap, "field %u %u %u %d %u %u %u %u %u %s\n", f->type, f->show, f->little_endian, f->crc,
                f->start, f->end, f->data_start, f->data_end, (unsigned)(k->manual >> i) & 1u, k->field_name[i]);
    }
    return n;
}

size_t pj_write(const pj_t *p, uint32_t gen, char *out, size_t cap)
{
    uint32_t top = 0;
    for (int i = 0; i < p->ncaps; i++) if (!(p->cap[i].flags & PJ_RAM) && p->cap[i].id > top) top = p->cap[i].id;
    const pj_listen_t *l = &p->listen;
    size_t n = add(out, 0, cap, MAGIC "%lu\nname %s\nnote %s\nholds %d %lu %llu %lu\n", (unsigned long)gen, p->name, p->note,
                   pj_kept(p), (unsigned long)p->used, (unsigned long long)l->center_hz, (unsigned long)top);
    if (l->center_hz)
        n = add(out, n, cap, "listen %llu %lu %ld %d %u %u %u %lu %s\n", (unsigned long long)l->center_hz,
                (unsigned long)l->bandwidth_hz, (long)l->gain_tenths_db, l->trigger_tenths_db, l->pre_ms, l->hang_ms,
                l->max_ms, (unsigned long)l->min_us, l->radio);
    for (int i = 0; i < p->ngroups; i++) n = add(out, n, cap, "group %u %u %s\n", p->group[i].id, p->group[i].folded, p->group[i].name);
    for (int i = 0; i < p->nprotos; i++) n = write_proto(&p->proto[i], out, n, cap);
    for (int i = 0; i < p->ncaps; i++) {
        const pj_cap_t *c = &p->cap[i];
        if (c->flags & PJ_RAM) continue;
        n = add(out, n, cap, "capture %lu %u %u %u %lu %llu %ld %lu %lu %lu %lu %s\n", (unsigned long)c->id,
                (unsigned)(c->flags & PJ_KEPT_FLAGS), c->group, c->mod, (unsigned long)c->baud_milli,
                (unsigned long long)c->center_hz, (long)c->offset_hz, (unsigned long)c->rate_hz, (unsigned long)c->pairs,
                (unsigned long)c->bits, (unsigned long)c->when, c->name);
        if (c->note[0]) n = add(out, n, cap, "about %s\n", c->note);
    }
    if (n >= cap) return 0;
    const uint32_t crc = crc32(out, n);
    n = add(out, n, cap, "end %lu %lu\n", (unsigned long)n, (unsigned long)crc);
    return n >= cap ? 0 : n;
}

uint32_t pj_check(const char *text, size_t n)
{
    if (n < sizeof(MAGIC) || strncmp(text, MAGIC, sizeof(MAGIC) - 1) || text[n - 1] != '\n') return 0;
    size_t at = n - 1;
    while (at && text[at - 1] != '\n') at--;
    char tail[40];
    if (!at || n - at >= sizeof(tail)) return 0;
    memcpy(tail, text + at, n - at - 1);
    tail[n - at - 1] = 0;
    const char *p = tail;
    int64_t v[2], gen;
    if (!word(&p, "end") || !nums(&p, v, 2) || v[0] != (int64_t)at || v[1] != (int64_t)crc32(text, at)) return 0;
    /* the first line holds the generation alone */
    char first[24];
    size_t k = 0;
    const char *g = text + sizeof(MAGIC) - 1;
    while (k + 1 < sizeof(first) && g[k] && g[k] != '\n') { first[k] = g[k]; k++; }
    first[k] = 0;
    p = first;
    return num(&p, &gen) && gen > 0 && gen <= UINT32_MAX ? (uint32_t)gen : 0;
}

int pj_newest(uint32_t a, uint32_t b) { return !a && !b ? -1 : b > a; }

static void read_listen(pj_listen_t *l, const char *p)
{
    int64_t v[8];
    if (!nums(&p, v, 8) || v[0] <= 0 || v[1] < 0 || v[4] < 0 || v[5] < 0 || v[6] < 0 || v[7] < 0) return;
    *l = (pj_listen_t){ (uint64_t)v[0], (uint32_t)v[1], (int32_t)v[2], (int16_t)v[3],
                        (uint16_t)v[4], (uint16_t)v[5], (uint16_t)v[6], (uint32_t)v[7], "" };
    snprintf(l->radio, sizeof(l->radio), "%s", p);
}

static pj_proto_t *read_proto(pj_t *p, const char *s)
{
    int64_t v[6];
    if (p->nprotos == PJ_PROTOS || !nums(&s, v, 6) || v[0] <= 0 || v[0] > UINT32_MAX || v[1] < LAP_SIG_OOK ||
        v[1] > LAP_SIG_CHIRP || v[2] < 0 || v[2] > UINT32_MAX || v[3] <= 0 || v[4] < -1 || v[4] >= LAP_SIG_CHAINS_N ||
        v[5] < 0 || v[5] >= LAP_SIG_CHAINS_N || pj_proto(p, (uint32_t)v[0])) return NULL;
    pj_proto_t *k = &p->proto[p->nprotos++];
    memset(k, 0, sizeof(*k));
    k->id = (uint32_t)v[0]; k->mod = (uint8_t)v[1]; k->baud_milli = (uint32_t)v[2]; k->center_hz = (uint64_t)v[3];
    k->pick = (int8_t)v[4]; k->guess = (int8_t)v[5];
    snprintf(k->name, sizeof(k->name), "%s", s);
    return k;
}

static void read_field(pj_proto_t *k, const char *s)
{
    int64_t v[9];
    if (!k || k->nfield == PJ_FIELDS || !nums(&s, v, 9)) return;
    for (int i = 4; i < 8; i++) if (v[i] < 0 || v[i] > UINT16_MAX) return;
    const int f = k->nfield++;
    k->field[f] = (lap_sig_field_t){ (uint8_t)v[0], (uint8_t)v[1], (uint8_t)v[2], (int8_t)v[3], (uint16_t)v[4],
                                     (uint16_t)v[5], (uint16_t)v[6], (uint16_t)v[7], 0.0f };
    if (v[8]) k->manual |= (uint16_t)(1u << f);
    snprintf(k->field_name[f], sizeof(k->field_name[f]), "%s", s);
}

static pj_cap_t *read_cap(pj_t *p, const char *s)
{
    int64_t v[11];
    if (!nums(&s, v, 11) || v[0] <= 0 || v[0] >= UINT32_MAX || pj_cap(p, (uint32_t)v[0])) return NULL;
    pj_cap_t *c = pj_add(p, (uint32_t)v[0]);
    if (!c) return NULL;
    c->flags = (uint8_t)v[1] & PJ_KEPT_FLAGS;
    c->group = pj_group(p, (int)v[2]) ? (uint8_t)v[2] : 0;
    c->mod = (uint8_t)v[3]; c->baud_milli = (uint32_t)v[4]; c->center_hz = (uint64_t)v[5]; c->offset_hz = (int32_t)v[6];
    c->rate_hz = (uint32_t)v[7]; c->pairs = (uint32_t)v[8]; c->bits = (uint32_t)v[9]; c->when = (uint32_t)v[10];
    snprintf(c->name, sizeof(c->name), "%s", s);
    return c;
}

bool pj_read(pj_t *p, char *text, size_t n)
{
    memset(p, 0, sizeof(*p));
    const uint32_t gen = pj_check(text, n);
    if (!gen) return false;
    text[n - 1] = 0;            /* the last newline: every line below ends in NUL */
    char *at = text;
    pj_proto_t *proto = NULL;
    pj_cap_t *cap = NULL;
    for (char *l; (l = line(&at)) != NULL;) {
        const char *s = l;
        int64_t v[4];
        if (word(&s, "name")) (void)pj_clean(p->name, sizeof(p->name), s);
        else if (word(&s, "note")) snprintf(p->note, sizeof(p->note), "%s", s);
        else if (word(&s, "holds")) { if (nums(&s, v, 4)) p->used = (uint32_t)v[1]; }
        else if (word(&s, "listen")) read_listen(&p->listen, s);
        else if (word(&s, "group")) {
            if (nums(&s, v, 2) && v[0] > 0 && v[0] < 255 && p->ngroups < PJ_GROUPS && !pj_group(p, (int)v[0])) {
                pj_group_t *g = &p->group[p->ngroups++];
                g->id = (uint8_t)v[0]; g->folded = v[1] != 0;
                snprintf(g->name, sizeof(g->name), "%s", s);
            }
        }
        else if (word(&s, "protocol")) proto = read_proto(p, s);
        else if (word(&s, "field")) read_field(proto, s);
        else if (word(&s, "capture")) cap = read_cap(p, s);
        else if (word(&s, "about")) { if (cap) snprintf(cap->note, sizeof(cap->note), "%s", s); }
    }
    p->gen = gen;
    return true;
}

bool pj_head(pj_head_t *h, char *text, size_t n)
{
    memset(h, 0, sizeof(*h));
    if (n < sizeof(MAGIC) || strncmp(text, MAGIC, sizeof(MAGIC) - 1)) return false;
    text[n - 1] = 0;
    char *at = text;
    const char *s = line(&at) + sizeof(MAGIC) - 1;
    int64_t v[4];
    if (!num(&s, v) || v[0] <= 0) return false;
    h->gen = (uint32_t)v[0];
    for (char *l; (l = line(&at)) != NULL;) {
        s = l;
        if (word(&s, "name")) (void)pj_clean(h->name, sizeof(h->name), s);
        else if (word(&s, "note")) snprintf(h->note, sizeof(h->note), "%s", s);
        else if (word(&s, "holds")) {
            if (!nums(&s, v, 4)) return false;
            h->ncaps = (int)v[0]; h->used = (uint32_t)v[1]; h->center_hz = (uint64_t)v[2]; h->max_id = (uint32_t)v[3];
            return h->name[0] != 0;
        }
    }
    return false;
}

static int unhex(char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1; }

bool pj_facts(pj_cap_t *c, const char *text, size_t n)
{
    char l[160];
    bool ok = false, first = true;
    for (size_t at = 0; at < n && text[at];) {
        size_t k = 0;
        while (at < n && text[at] && text[at] != '\n') { if (k + 1 < sizeof(l)) l[k++] = text[at]; at++; }
        at++;
        l[k] = 0;
        const char *s = l;
        int64_t v[9];
        if (first) { if (strcmp(l, "DISSECT1")) return false; first = false; }
        else if (word(&s, "name")) {
            size_t i = 0;
            while (i + 1 < sizeof(c->name) && s[0] && s[1] && unhex(s[0]) >= 0 && unhex(s[1]) >= 0) {
                c->name[i++] = (char)(unhex(s[0]) * 16 + unhex(s[1]));
                s += 2;
            }
            c->name[i] = 0;
        } else if (word(&s, "capture")) {
            if (!nums(&s, v, 6) || v[0] <= 0 || v[1] <= 0 || v[2] <= 0) return false;
            c->center_hz = (uint64_t)v[0]; c->rate_hz = (uint32_t)v[1]; c->pairs = (uint32_t)v[2];
            ok = true;
        } else if (word(&s, "facts")) {         /* measured: the capture's own numbers win over its protocol's */
            if (nums(&s, v, 5) && v[0]) { c->mod = (uint8_t)v[0]; c->baud_milli = (uint32_t)v[1]; c->offset_hz = (int32_t)v[2]; c->bits = (uint32_t)v[4]; }
        } else if (word(&s, "protocol")) {
            if (nums(&s, v, 6) && !c->mod) {
                c->mod = (uint8_t)v[1]; c->baud_milli = (uint32_t)v[2];
                if (ok) c->offset_hz = (int32_t)(v[3] - (int64_t)c->center_hz);
            }
        }
    }
    if (ok) c->flags &= (uint8_t)~PJ_BARE;
    return ok;
}

/* ---- what the card holds -------------------------------------------------- */

int pj_file(const char *name, uint32_t *id)
{
    *id = 0;
    if (pj_same(name, "project.a") || pj_same(name, "project.b")) return PJ_F_PROJECT;
    uint64_t n = 0;
    const char *p = name;
    for (; *p >= '0' && *p <= '9'; p++) { n = n * 10 + (uint64_t)(*p - '0'); if (n >= UINT32_MAX) return 0; }
    if (p == name || !n || *name == '0') return 0;
    *id = (uint32_t)n;
    return pj_same(p, ".txt") ? PJ_F_INFO : pj_same(p, ".iq") ? PJ_F_IQ : pj_same(p, ".lsc") ? PJ_F_BUNDLE : 0;
}

int pj_reconcile(pj_t *p, int files, const char *(*name)(void *ctx, int i), void *ctx, bool whole)
{
    static uint8_t seen[PJ_ROOM];       /* PJ_F_* found for each capture */
    int left_out = 0;
    memset(seen, 0, sizeof(seen));
    for (int pass = 0; pass < 2; pass++) {      /* the sidecars first: they make a capture */
        for (int i = 0; i < files; i++) {
            uint32_t id;
            const int kind = pj_file(name(ctx, i), &id);
            if (!id || (kind == PJ_F_IQ) != (pass == 1)) continue;
            pj_cap_t *c = pj_cap(p, id);
            if (!c && kind != PJ_F_IQ) {
                const int at_most = p->ncaps;
                c = pj_kept(p) < PJ_CAPS ? pj_add(p, id) : NULL;
                if (!c) { left_out++; continue; }
                memmove(seen + (c - p->cap) + 1, seen + (c - p->cap), (size_t)(at_most - (c - p->cap)));
                seen[c - p->cap] = 0;
                c->flags = PJ_BARE;
            }
            if (!c || (c->flags & PJ_RAM)) continue;
            seen[c - p->cap] |= (uint8_t)kind;
            if (kind == PJ_F_BUNDLE) c->flags |= PJ_BUNDLE;
        }
    }
    for (int i = p->ncaps - 1; i >= 0 && whole; i--)
        if (!seen[i] && !(p->cap[i].flags & PJ_RAM)) {
            memmove(seen + i, seen + i + 1, (size_t)(p->ncaps - i - 1));
            pj_drop(p, p->cap[i].id);
        }
    return left_out;
}

/* ---- names ---------------------------------------------------------------- */

bool pj_clean(char *out, size_t cap, const char *in)
{
    size_t n = 0;
    while (*in == ' ' || *in == '\t') in++;
    for (; *in && n + 1 < cap; in++) out[n++] = (uint8_t)*in < ' ' || *in == 127 ? ' ' : *in;
    while (n && out[n - 1] == ' ') n--;
    out[n] = 0;
    return n != 0;
}

static char upper(char c) { return c >= 'a' && c <= 'z' ? (char)(c - 32) : c; }

bool pj_same(const char *a, const char *b)
{
    while (*a && upper(*a) == upper(*b)) { a++; b++; }
    return upper(*a) == upper(*b);
}

static int cmp(const char *a, const char *b)
{
    while (*a && upper(*a) == upper(*b)) { a++; b++; }
    return (int)(uint8_t)upper(*a) - (int)(uint8_t)upper(*b);
}

void pj_fat(char *out, size_t cap, const char *in)
{
    size_t n = 0;
    for (; *in && n + 5 < cap; in++) {
        const char c = *in;
        const bool ok = (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '-' || c == '_' || c == '.';
        const char put = ok ? c : c == ' ' ? ' ' : '_';
        if (put == ' ' && (!n || out[n - 1] == ' ')) continue;
        if (put == '.' && (!n || out[n - 1] == '.')) continue;      /* no hidden files, no ".." */
        out[n++] = put;
    }
    while (n && (out[n - 1] == ' ' || out[n - 1] == '.')) n--;
    out[n] = 0;
    bool any = false;
    for (size_t i = 0; i < n; i++) if (out[i] != '_' && out[i] != '-') any = true;
    if (!any) { snprintf(out, cap, "unnamed"); return; }
    /* DOS devices: a PC cannot open a folder called CON, or CON.1 */
    static const char *const dev[] = { "CON", "PRN", "AUX", "NUL", "COM", "LPT" };
    const size_t stem = strcspn(out, ".");
    for (int i = 0; i < 6; i++) {
        const size_t k = i < 4 ? 3 : 4;
        if (stem != k || (i >= 4 && (out[3] < '0' || out[3] > '9'))) continue;
        char three[4] = { out[0], out[1], out[2], 0 };
        if (!pj_same(three, dev[i])) continue;
        memmove(out + 1, out, n + 1);
        out[0] = '_';
        break;
    }
}

bool pj_free_name(char *out, size_t cap, bool (*taken)(void *ctx, const char *name), void *ctx)
{
    if (!taken(ctx, out)) return true;
    char stem[64], ext[24];
    const char *dot = strrchr(out, '.');
    if (dot == out) dot = NULL;
    snprintf(ext, sizeof(ext), "%s", dot ? dot : "");
    snprintf(stem, sizeof(stem), "%.*s", (int)(dot ? (size_t)(dot - out) : strlen(out)), out);
    for (int i = 2; i < 1000; i++) {
        char tail[8];
        const int t = snprintf(tail, sizeof(tail), " %d", i);
        const int room = (int)cap - 1 - t - (int)strlen(ext);
        if (room < 1) return false;
        int keep = (int)strlen(stem) < room ? (int)strlen(stem) : room;
        while (keep > 1 && stem[keep - 1] == ' ') keep--;
        snprintf(out, cap, "%.*s%s%s", keep, stem, tail, ext);
        if (!taken(ctx, out)) return true;
    }
    return false;
}

/* ---- captures and groups -------------------------------------------------- */

pj_cap_t *pj_cap(pj_t *p, uint32_t id)
{
    for (int i = 0; i < p->ncaps; i++) if (p->cap[i].id == id) return &p->cap[i];
    return NULL;
}

pj_cap_t *pj_add(pj_t *p, uint32_t id)
{
    if (!id || p->ncaps == PJ_ROOM || pj_cap(p, id)) return NULL;
    int at = p->ncaps++;
    for (; at && p->cap[at - 1].id > id; at--) p->cap[at] = p->cap[at - 1];
    memset(&p->cap[at], 0, sizeof(p->cap[at]));
    p->cap[at].id = id;
    return &p->cap[at];
}

void pj_drop(pj_t *p, uint32_t id)
{
    pj_cap_t *c = pj_cap(p, id);
    if (!c) return;
    memmove(c, c + 1, (size_t)(p->cap + --p->ncaps - c) * sizeof(*c));
}

int pj_kept(const pj_t *p)
{
    int n = 0;
    for (int i = 0; i < p->ncaps; i++) n += !(p->cap[i].flags & PJ_RAM);
    return n;
}

pj_group_t *pj_group(pj_t *p, int id)
{
    for (int i = 0; i < p->ngroups && id > 0; i++) if (p->group[i].id == id) return &p->group[i];
    return NULL;
}

static pj_group_t *group_named(pj_t *p, const char *name)
{
    for (int i = 0; i < p->ngroups; i++) if (pj_same(p->group[i].name, name)) return &p->group[i];
    return NULL;
}

int pj_group_add(pj_t *p, const char *name)
{
    char n[PJ_NAME];
    if (!pj_clean(n, sizeof(n), name)) return 0;
    const pj_group_t *old = group_named(p, n);
    if (old) return old->id;
    if (p->ngroups == PJ_GROUPS) return 0;
    int id = 1;
    while (pj_group(p, id)) id++;
    pj_group_t *g = &p->group[p->ngroups++];
    *g = (pj_group_t){ .id = (uint8_t)id };
    memcpy(g->name, n, sizeof(n));
    return id;
}

bool pj_group_name(pj_t *p, int id, const char *name)
{
    char n[PJ_NAME];
    pj_group_t *g = pj_group(p, id);
    if (!g || !pj_clean(n, sizeof(n), name)) return false;
    const pj_group_t *other = group_named(p, n);
    if (other && other != g) return false;
    memcpy(g->name, n, sizeof(n));
    return true;
}

void pj_group_drop(pj_t *p, int id)
{
    pj_group_t *g = pj_group(p, id);
    if (!g) return;
    for (int i = 0; i < p->ncaps; i++) if (p->cap[i].group == id) p->cap[i].group = 0;
    memmove(g, g + 1, (size_t)(p->group + --p->ngroups - g) * sizeof(*g));
}

pj_proto_t *pj_proto(pj_t *p, uint32_t id)
{
    for (int i = 0; i < p->nprotos; i++) if (p->proto[i].id == id) return &p->proto[i];
    return NULL;
}

bool pj_proto_worked(const pj_proto_t *k) { return k->manual || k->pick >= 0 || strncmp(k->name, "PROTO ", 6); }

pj_proto_t *pj_proto_slot(pj_t *p, uint32_t id)
{
    pj_proto_t *k = pj_proto(p, id);
    if (k) return k;
    if (p->nprotos == PJ_PROTOS) {
        for (int i = 0; i < p->nprotos; i++) if (!pj_proto_worked(&p->proto[i])) { pj_proto_drop(p, p->proto[i].id); break; }
        if (p->nprotos == PJ_PROTOS) return NULL;
    }
    k = &p->proto[p->nprotos++];
    memset(k, 0, sizeof(*k));
    k->id = id;
    return k;
}

void pj_proto_drop(pj_t *p, uint32_t id)
{
    pj_proto_t *k = pj_proto(p, id);
    if (k) memmove(k, k + 1, (size_t)(p->proto + --p->nprotos - k) * sizeof(*k));
}

/* ---- the list on the page -------------------------------------------------- */

static uint64_t carrier(const pj_cap_t *c) { return c->center_hz + (uint64_t)(int64_t)c->offset_hz; }

/* Newest first; names and modulations from A, frequencies from the lowest. */
static int order(const pj_cap_t *a, const pj_cap_t *b, int sort)
{
    int d = 0;
    if (sort == PJ_BY_NAME) d = cmp(a->name, b->name);
    else if (sort == PJ_BY_FREQ) d = (carrier(a) > carrier(b)) - (carrier(a) < carrier(b));
    else if (sort == PJ_BY_MOD) {
        d = (int)a->mod - (int)b->mod;
        if (!d) d = (a->baud_milli > b->baud_milli) - (a->baud_milli < b->baud_milli);
    }
    return d ? d : (a->id < b->id) - (a->id > b->id);
}

static int put_caps(const pj_t *p, pj_row_t *out, int n, int cap, int group, int sort, bool reverse, int depth)
{
    const int first = n;
    for (int i = 0; i < p->ncaps && n < cap; i++) {
        const pj_cap_t *c = &p->cap[i];
        if (c->group != group) continue;
        int at = n++;
        for (; at > first; at--) {
            const int d = order(&p->cap[out[at - 1].count], c, sort);
            if (reverse ? d >= 0 : d <= 0) break;
            out[at] = out[at - 1];
        }
        out[at] = (pj_row_t){ PJR_CAP, (uint8_t)depth, (uint16_t)i, c->id };     /* count: its place, until sorted */
    }
    return n;
}

int pj_rows(const pj_t *p, pj_row_t *out, int cap, int sort, bool reverse, bool protos_open)
{
    int n = 0;
    uint8_t by[PJ_GROUPS];
    for (int i = 0; i < p->ngroups; i++) {
        int at = i;
        for (; at && cmp(p->group[by[at - 1]].name, p->group[i].name) > 0; at--) by[at] = by[at - 1];
        by[at] = (uint8_t)i;
    }
    for (int i = 0; i < p->ngroups && n < cap; i++) {
        const pj_group_t *g = &p->group[by[i]];
        uint16_t in = 0;
        for (int k = 0; k < p->ncaps; k++) in += p->cap[k].group == g->id;
        out[n++] = (pj_row_t){ PJR_GROUP, 0, in, g->id };
        if (!g->folded) n = put_caps(p, out, n, cap, g->id, sort, reverse, 1);
    }
    n = put_caps(p, out, n, cap, 0, sort, reverse, 0);
    if (p->nprotos && n < cap) {
        out[n++] = (pj_row_t){ PJR_PROTOS, 0, (uint16_t)p->nprotos, 0 };
        for (int i = 0; i < p->nprotos && protos_open && n < cap; i++) out[n++] = (pj_row_t){ PJR_PROTO, 1, p->proto[i].nfield, p->proto[i].id };
    }
    return n;
}

/* ---- several at once ------------------------------------------------------- */

static int pick_at(const pj_pick_t *s, uint32_t id)
{
    for (int i = 0; i < s->n; i++) if (s->id[i] == id) return i;
    return -1;
}

bool pj_picked(const pj_pick_t *s, uint32_t id) { return pick_at(s, id) >= 0; }

void pj_pick(pj_pick_t *s, uint32_t id, bool on)
{
    const int at = pick_at(s, id);
    if (on && at < 0 && s->n < PJ_ROOM) s->id[s->n++] = id;
    if (!on && at >= 0) memmove(s->id + at, s->id + at + 1, (size_t)(--s->n - at) * sizeof(s->id[0]));
}

void pj_pick_sync(pj_pick_t *s, pj_t *p)
{
    for (int i = s->n - 1; i >= 0; i--) if (!pj_cap(p, s->id[i])) pj_pick(s, s->id[i], false);
}

/* ---- a finger on a list ---------------------------------------------------- */

static int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

int ds_slide(ds_slide_t *s, const ds_finger_t *f, const ds_rows_t *r, int *top, uint32_t now)
{
    if (!f->down) { s->was = false; s->mode = DS_SLIDE_NONE; return -1; }
    if (!s->was || f->x0 != s->x0 || f->y0 != s->y0) {          /* a new touch */
        s->was = true;
        s->moved = false;
        s->x0 = (int16_t)f->x0; s->y0 = (int16_t)f->y0;
        s->down_ms = s->edge_ms = now;
        const int rows = r->total < r->shown ? r->total : r->shown;
        const bool mine = r->row_h > 0 && rows > 0 && f->x0 >= r->x && f->x0 < r->x + r->w &&
                          f->y0 >= r->y && f->y0 < r->y + rows * r->row_h;
        s->mode = mine ? DS_SLIDE_WAIT : DS_SLIDE_LET;
    }
    if (s->mode == DS_SLIDE_LET || s->mode == DS_SLIDE_NONE || r->row_h <= 0 || r->shown <= 0 || r->total <= 0) return -1;
    const int dx = abs(f->x - f->x0), dy = abs(f->y - f->y0), slop = r->row_h * 2 / 3;
    if (dx >= slop || dy >= slop) s->moved = true;
    if (s->mode == DS_SLIDE_WAIT) {
        if (!s->moved) {
            if (r->across || now - s->down_ms < DS_HOLD_MS) return -1;
        } else if (dx >= dy || (r->total > r->shown && !r->across)) { s->mode = DS_SLIDE_LET; return -1; }   /* turns the page, or scrolls */
        s->mode = DS_SLIDE_PICK;
        s->edge_ms = now;
    }
    const int smax = r->total > r->shown ? r->total - r->shown : 0;
    const int at = f->y < r->y ? -1 : (f->y - r->y) / r->row_h;
    const int on = clampi(at, 0, (r->total < r->shown ? r->total : r->shown) - 1);
    /* the first or the last row moves the list on, once the finger came there */
    const int way = at <= 0 ? -1 : at >= r->shown - 1 ? 1 : 0;
    if (!way || !s->moved) s->edge_ms = now;
    else if (now - s->edge_ms >= DS_EDGE_MS) {
        *top += way;
        s->edge_ms = now;
    }
    *top = clampi(*top, 0, smax);
    return *top + on;
}
