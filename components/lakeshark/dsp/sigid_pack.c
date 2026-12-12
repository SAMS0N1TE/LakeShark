#include "sigid.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char builtin[] =
#include "sigid_rows.inc"
;
static const char *const names[] = {
    "unknown", "noise", "CW", "OOK", "2FSK", "4FSK", "LoRa", "FM",
    "AFSK", "DBPSK", "wide", "802.15.4", "ASK"
};
#define NCLASS ((int)(sizeof(names)/sizeof(*names)))
#define ALL_CLASSES ((1u << NCLASS) - 1u)

static const char ITU2[] =
    " AG AI AR AW BB BL BM BO BQ BR BS BZ CA CL CO CR CU CW DM DO EC FK GD GF GL GP GT GY HN HT JM KN KY"
    " LC MF MQ MS MX NI PA PE PM PR PY SR SV SX TC TT UM US UY VC VE VG VI ";
static const char ITU3[] =
    " AF AS AU BD BN BT CC CK CN CX FJ FM GU HK ID IN IO IR JP KH KI KP KR LA LK MH MM MN MO MP MV MY NC"
    " NF NP NR NU NZ PF PG PH PK PN PW SB SG TH TK TL TO TV TW VN VU WF WS ";

const char *sigid_class_name(sigid_class_t type)
{
    return (unsigned)type < (unsigned)NCLASS ? names[type] : "unknown";
}

static bool alpha2(const char *cc)
{
    return cc && cc[0] >= 'A' && cc[0] <= 'Z' && cc[1] >= 'A' && cc[1] <= 'Z' && !cc[2];
}

static bool in_words(const char *list, const char *cc)
{
    char key[5] = {' ', cc[0], cc[1], ' ', 0};
    return strstr(list, key) != NULL;
}

unsigned sigid_itu_region(const char *cc)
{
    if (!alpha2(cc)) return 0;
    if (in_words(ITU2, cc)) return 2;
    if (in_words(ITU3, cc)) return 3;
    return 1;
}

typedef struct {
    float ms[2], gap[2], dev[2], sp[2], sf[2], lbw[2];
    unsigned prior;
    char fam[12], cc[64], itu[8];
    bool has_ms, has_gap, has_dev, has_sp, has_sf, has_lbw;
} ext_t;

static void insert(sigid_result_t *r, const sigid_candidate_t *c)
{
    unsigned at = 0;
    while (at < r->count && r->top[at].confidence >= c->confidence) at++;
    if (at == 3) return;
    if (r->count < 3) r->count++;
    for (unsigned j = r->count-1; j > at; j--) r->top[j] = r->top[j-1];
    r->top[at] = *c;
}

static int list(const char *p, double value, double tolerance, double fraction, double limit, double *span)
{
    if (!strcmp(p, "*")) return 3;
    int match = 0;
    double best = INFINITY;
    for (;;) {
        char *end;
        double low = strtod(p, &end), high = low;
        if (p == end || !isfinite(low) || low <= 0) return -1;
        if (*end == '-') {
            p = end+1;
            high = strtod(p, &end);
            if (p == end || !isfinite(high) || high < low) return -1;
        }
        if (high > limit) return -1;
        double margin = tolerance + fraction*value;
        if (value >= low-margin && value <= high+margin) {
            match = high-low < 1 ? 2 : 1;
            if (high-low < best) best = high-low;
        }
        if (!*end) break;
        if (*end++ != ',') return -1;
        p = end;
    }
    if (span) *span = best;
    return match;
}

static bool range(const char *v, float out[2])
{
    char *end;
    double lo = strtod(v, &end), hi = lo;
    if (end == v || !isfinite(lo) || lo < 0) return false;
    if (*end == '-') {
        const char *p = end+1;
        hi = strtod(p, &end);
        if (end == p || !isfinite(hi) || hi < lo) return false;
    }
    if (*end) return false;
    out[0] = (float)lo;
    out[1] = (float)hi;
    return true;
}

static bool is_ext(const char *s)
{
    if (!strcmp(s, "-")) return true;
    for (const char *p = s; *p;) {
        const char *k = p;
        while (*p >= 'a' && *p <= 'z') p++;
        if (p == k || *p != '=') return false;
        p = strchr(p, ';');
        if (!p) return true;
        p++;
    }
    return true;
}

static void copy_word(char *dst, size_t cap, const char *src)
{
    size_t n = strlen(src);
    if (n >= cap) n = cap-1;
    memcpy(dst, src, n);
    dst[n] = 0;
}

static bool parse_ext(char *s, ext_t *e)
{
    if (!strcmp(s, "-")) return true;
    for (char *item = s, *next; item && *item; item = next) {
        next = strchr(item, ';');
        if (next) *next++ = 0;
        char *eq = strchr(item, '=');
        if (!eq) return false;
        *eq = 0;
        const char *k = item, *v = eq+1;
        if (!strcmp(k, "ms")) { if (!(e->has_ms = range(v, e->ms))) return false; }
        else if (!strcmp(k, "gap")) { if (!(e->has_gap = range(v, e->gap))) return false; }
        else if (!strcmp(k, "dev")) { if (!(e->has_dev = range(v, e->dev))) return false; }
        else if (!strcmp(k, "sp")) { if (!(e->has_sp = range(v, e->sp))) return false; }
        else if (!strcmp(k, "sf")) { if (!(e->has_sf = range(v, e->sf))) return false; }
        else if (!strcmp(k, "lbw")) { if (!(e->has_lbw = range(v, e->lbw))) return false; }
        else if (!strcmp(k, "w")) e->prior = (unsigned)strtoul(v, NULL, 10);
        else if (!strcmp(k, "fam")) copy_word(e->fam, sizeof(e->fam), v);
        else if (!strcmp(k, "cc")) copy_word(e->cc, sizeof(e->cc), v);
        else if (!strcmp(k, "itu")) copy_word(e->itu, sizeof(e->itu), v);
    }
    return true;
}

static int region(const ext_t *e, const char *cc)
{
    if (!e->cc[0] && !e->itu[0]) return 0;
    if (!alpha2(cc)) return 0;
    if (e->cc[0]) {
        const char *p = e->cc;
        bool hit = false;
        while (*p) {
            if (p[0] == cc[0] && p[1] == cc[1] && (!p[2] || p[2] == ',')) hit = true;
            p = strchr(p, ',');
            if (!p) break;
            p++;
        }
        if (hit) return 1;
        if (!e->itu[0]) return -1;
    }
    char want = (char)('0' + sigid_itu_region(cc));
    return strchr(e->itu, want) ? 1 : -1;
}

static void family_of(const char *id, char *out, size_t cap)
{
    size_t n = strcspn(id, "-_");
    if (n >= cap) n = cap-1;
    memcpy(out, id, n);
    out[n] = 0;
}

static const char *site_family(const char *mode)
{
    static const struct { const char *mode, *fam; } M[] = {
        {"P25", "p25"}, {"P25P2", "p25"}, {"DMR", "dmr"}, {"NXDN", "nxdn"}, {"NFM", "nfm"}, {"FM", "nfm"},
        {"AM", "am"}, {"WFM", "wfm"}, {"POCSAG", "pocsag"}, {"FLEX", "flex"}, {"MESHCORE", "meshcore"},
        {"MESHTASTIC", "meshtastic"}, {"LORA", "lora"}, {"AIS", "ais"}, {"APRS", "aprs"}, {"ADSB", "adsb"},
        {"ACARS", "acars"}, {"USB", "ssb"}, {"LSB", "ssb"}, {"PAGER", "pager"}, {"DATA", "data"}, {"DIG", "dig"},
    };
    for (unsigned i = 0; i < sizeof(M)/sizeof(*M); i++) if (!strcmp(M[i].mode, mode)) return M[i].fam;
    return "";
}

static bool family_hears(const char *fam, sigid_class_t m)
{
    if (!strcmp(fam, "p25") || !strcmp(fam, "dmr") || !strcmp(fam, "nxdn")) return m == SIGID_FSK4;
    if (!strcmp(fam, "nfm")) return m == SIGID_FM || m == SIGID_AFSK || m == SIGID_CW;
    if (!strcmp(fam, "wfm")) return m == SIGID_FM;
    if (!strcmp(fam, "pocsag") || !strcmp(fam, "flex") || !strcmp(fam, "pager") || !strcmp(fam, "data")) return m == SIGID_FSK2 || m == SIGID_FSK4;
    if (!strcmp(fam, "dig")) return m == SIGID_FSK4;
    if (!strcmp(fam, "meshcore") || !strcmp(fam, "meshtastic") || !strcmp(fam, "lora")) return m == SIGID_LORA;
    if (!strcmp(fam, "ais")) return m == SIGID_FSK2;
    if (!strcmp(fam, "aprs")) return m == SIGID_AFSK;
    if (!strcmp(fam, "am")) return m == SIGID_CW || m == SIGID_UNKNOWN;
    return false;
}

static const sigid_site_t *site_for(const sigid_result_t *r, const char *fam)
{
    const sigid_site_t *best = NULL;
    for (unsigned i = 0; fam[0] && i < r->context.nsites && r->context.sites; i++) {
        const sigid_site_t *s = &r->context.sites[i];
        uint64_t d = s->hz > r->context.frequency_hz ? s->hz - r->context.frequency_hz : r->context.frequency_hz - s->hz;
        const char *sf = site_family(s->mode);
        if (d > 3000 || (strcmp(sf, fam) && (strcmp(sf, "pager") || (strcmp(fam, "pocsag") && strcmp(fam, "flex"))))) continue;
        if (!best || s->learned > best->learned || (s->learned == best->learned && s->km < best->km)) best = s;
    }
    return best;
}

static void add_why(char *why, size_t cap, const char *fmt, const char *a, double x)
{
    size_t n = strlen(why);
    if (n + 3 >= cap) return;
    if (n) { why[n++] = ','; why[n++] = ' '; why[n] = 0; }
    char t[64];
    snprintf(t, sizeof(t), fmt, a ? a : "", x);
    copy_word(why+n, cap-n, t);
}

static void site_words(const sigid_site_t *s, char *why, size_t cap, char *who, size_t who_cap)
{
    char t[48];
    if (s->learned) snprintf(t, sizeof(t), "heard here before%s%s", s->note[0] ? ": " : "", s->note);
    else snprintf(t, sizeof(t), "licensed%s%s %.0f km away", s->note[0] ? " " : "", s->note, (double)s->km);
    add_why(why, cap, "%s", t, 0);
    if (s->name[0]) snprintf(who, who_cap, "%s", s->name);
    else if (s->note[0]) snprintf(who, who_cap, "%s", s->note);
}

static unsigned classes(const char *field, bool *any)
{
    *any = false;
    if (!strcmp(field, "*")) { *any = true; return ALL_CLASSES; }
    unsigned mask = 0;
    const char *p = field;
    while (*p) {
        size_t n = strcspn(p, ",");
        if (n == 1 && *p == '*') { *any = true; p += 1; if (*p) p++; continue; }
        int k = 0;
        while (k < NCLASS && (strlen(names[k]) != n || strncmp(names[k], p, n))) k++;
        if (k == NCLASS) return 0;
        mask |= 1u << k;
        p += n;
        if (*p) p++;
    }
    return mask ? mask : (*any ? ALL_CLASSES : 0);
}

static int row(char *line, sigid_result_t *r, unsigned why)
{
    char *fields[9] = {line};
    int nf = 1;
    for (; nf < 9; nf++) {
        char *sep = strchr(fields[nf-1], '|');
        if (!sep) break;
        *sep = 0;
        fields[nf] = sep+1;
    }
    if (nf < 8) return 0;
    for (int i = 0; i < 7; i++) if (!*fields[i]) return 0;
    ext_t e = {0};
    if (nf == 9 && is_ext(fields[7])) {
        if (!parse_ext(fields[7], &e)) return 0;
    } else if (nf == 9) {
        fields[8][-1] = '|';
    }
    if (!*fields[7]) return 0;
    sigid_candidate_t c = {0};
    if (strlen(fields[0]) >= sizeof c.id || strlen(fields[1]) >= sizeof c.label) return 0;
    bool any = false;
    const unsigned mask = classes(fields[4], &any);
    if (!mask) return 0;
    const sigid_features_t *f = &r->features;
    const double lbw = f->sf ? f->lora_bw_hz : f->bw20_hz;
    double span = INFINITY, ignore;
    int freq = list(fields[2], r->context.frequency_hz/1e6, 0.005, 0, 6000, &span);
    int bw = list(fields[3], lbw, f->resolution_hz, 0, 100000000, &ignore);
    int clock = list(fields[5], f->symbol_hz, 0, 0.15, 10000000, &ignore);
    bool burst = !strcmp(fields[6], "burst"), cont = !strcmp(fields[6], "continuous");
    if (freq < 0 || bw < 0 || clock < 0 || (!burst && !cont && strcmp(fields[6], "any"))) return 0;
    r->pack_rows++;
    const bool vague = r->modulation == SIGID_UNKNOWN && !f->continuous && f->bursts && f->bw20_hz > 0 &&
                       r->context.frequency_hz && mask != ALL_CLASSES;
    const bool wild = mask == ALL_CLASSES || (any && !(mask & (1u << r->modulation)));
    const bool wide = r->modulation == SIGID_WIDE && (mask & ((1u << SIGID_154) | (1u << SIGID_WIDE)));
    if (!vague && wild && (r->modulation == SIGID_NOISE || r->modulation == SIGID_UNKNOWN)) return 1;
    if (!vague && !wild && !wide && !(mask & (1u << r->modulation))) return 1;
    if (!freq && r->context.frequency_hz) return 1;
    if (!wide && !bw && lbw) return 1;
    if (!vague && !wild && !wide && !clock && f->symbol_hz) return 1;
    const int where = region(&e, r->context.cc);
    if (where < 0) return 1;
    if (f->sf && e.has_sf && (f->sf < e.sf[0] || f->sf > e.sf[1])) return 1;
    if (f->sf && e.has_lbw && (f->lora_bw_hz < e.lbw[0]*0.9f || f->lora_bw_hz > e.lbw[1]*1.1f)) return 1;

    copy_word(c.id, sizeof c.id, fields[0]);
    copy_word(c.label, sizeof c.label, fields[1]);
    c.modulation = wide ? ((mask & (1u << SIGID_154)) ? SIGID_154 : SIGID_WIDE) : r->modulation;
    if (vague)
        for (unsigned k = 0; k < 32; k++)
            if (mask & (1u << k)) { c.modulation = (sigid_class_t)k; break; }
    c.evidence = why;
    int score = vague ? 4 : wide ? 16 : wild ? 12 : 30;
    if (vague) add_why(c.why, sizeof c.why, "%sclass unclear", "", 0);
    if (f->symbol_hz > 0 && clock > 0 && clock != 3 && !wild && !wide && !vague) {
        double tight = 0;
        int t3 = list(fields[5], f->symbol_hz, 0, 0.03, 10000000, &tight);
        int t8 = list(fields[5], f->symbol_hz, 0, 0.08, 10000000, &tight);
        score += t3 > 0 ? 18 : t8 > 0 ? 14 : 8;
        c.evidence |= SIGID_CLOCK;
        add_why(c.why, sizeof c.why, "%s%.0f Bd", "", f->symbol_hz);
    }
    if (f->sf && (e.has_sf || e.has_lbw)) {
        score += 12;
        c.evidence |= SIGID_CLOCK;
        char t[24];
        snprintf(t, sizeof t, "SF%u %.1f kHz", f->sf, f->lora_bw_hz/1000.0);
        add_why(c.why, sizeof c.why, "%s", t, 0);
    }
    if ((freq == 1 || freq == 2) && r->context.frequency_hz) {
        c.evidence |= SIGID_BAND;
        if (span < 0.03) { score += 18; add_why(c.why, sizeof c.why, "%son its channel", "", 0); }
        else if (span <= 2) { score += 12; add_why(c.why, sizeof c.why, "%sin its band", "", 0); }
        else if (span <= 20) { score += 8; add_why(c.why, sizeof c.why, "%sin its band", "", 0); }
        else score += 4;
    }
    if (!wide && bw > 0 && bw != 3 && lbw) { score += 8; c.evidence |= SIGID_WIDTH; }
    if ((cont && f->continuous) || (burst && !f->continuous)) {
        score += 6;
        c.evidence |= SIGID_PATTERN;
        add_why(c.why, sizeof c.why, "%s", cont ? "continuous" : "bursts", 0);
    } else if (cont || burst) score -= 6;
    if (e.has_ms && !f->continuous && f->bursts && r->modulation != SIGID_OOK) {
        if (f->burst_ms >= e.ms[0]*0.8f && f->burst_ms <= e.ms[1]*1.2f) {
            score += 10;
            c.evidence |= SIGID_TIMING;
            add_why(c.why, sizeof c.why, "%s%.0f ms long", "", f->burst_ms);
        } else score -= 12;
    }
    if (e.has_gap && !f->continuous && f->gap_ms > 0) {
        if (f->gap_ms >= e.gap[0]*0.7f && f->gap_ms <= e.gap[1]*1.3f) score += 4;
        else score -= 4;
    }
    const bool fsk = r->modulation == SIGID_FSK2 || r->modulation == SIGID_FSK4;
    if (e.has_dev && fsk && f->deviation_hz > 0) {
        if (f->deviation_hz >= e.dev[0]*0.9f && f->deviation_hz <= e.dev[1]*1.1f) {
            score += 6;
            c.evidence |= SIGID_SHIFT;
            add_why(c.why, sizeof c.why, "%s+-%.1f kHz", "", f->deviation_hz/1000.0);
        } else score -= 8;
    }
    if (e.has_sp && f->tones > 1 && f->spacing_hz > 0) {
        if (f->spacing_hz >= e.sp[0]*0.8f && f->spacing_hz <= e.sp[1]*1.2f) { score += 6; c.evidence |= SIGID_SHIFT; }
        else score -= 8;
    }
    if (where > 0) {
        score += 6;
        c.evidence |= SIGID_REGION;
        add_why(c.why, sizeof c.why, "%s", r->context.cc, 0);
    }
    score += (int)(e.prior < 12 ? e.prior : 12);
    char fam[12];
    if (e.fam[0]) copy_word(fam, sizeof fam, e.fam);
    else family_of(c.id, fam, sizeof fam);
    const sigid_site_t *s = site_for(r, fam);
    if (s) {
        score += s->learned ? 20 : 16;
        c.evidence |= s->learned ? SIGID_LEARNED : SIGID_LICENSED;
        site_words(s, c.why, sizeof c.why, c.who, sizeof c.who);
    }
    if (score < 1) score = 1;
    if (score > 97) score = 97;
    c.confidence = (unsigned)score;
    insert(r, &c);
    return 1;
}

static bool rows(const char *data, size_t bytes, sigid_result_t *r, unsigned why)
{
    if (!data || !bytes || bytes > SIGID_PACK_MAX || memchr(data, 0, bytes)) return false;
    while (bytes) {
        const char *end = memchr(data, '\n', bytes);
        size_t len = end ? (size_t)(end-data) : bytes;
        size_t consumed = len + (end != NULL);
        if (len && data[len-1] == '\r') len--;
        if (len && *data != '#') {
            char line[512];
            if (len < sizeof line) {
                memcpy(line, data, len);
                line[len] = 0;
                if (!row(line, r, why)) r->pack_skipped++;
            } else r->pack_skipped++;
        }
        data += consumed;
        bytes -= consumed;
    }
    return r->pack_rows > 0;
}

static bool has_family(const sigid_result_t *r, const char *fam)
{
    for (unsigned k = 0; k < r->count; k++) {
        char f[12];
        family_of(r->top[k].id, f, sizeof f);
        if (!strcmp(f, fam) || (r->top[k].evidence & (SIGID_LICENSED | SIGID_LEARNED))) return true;
    }
    return false;
}

static void site_candidates(sigid_result_t *r, unsigned why)
{
    for (unsigned i = 0; i < r->context.nsites && r->context.sites; i++) {
        const sigid_site_t *s = &r->context.sites[i];
        const char *fam = site_family(s->mode);
        uint64_t d = s->hz > r->context.frequency_hz ? s->hz - r->context.frequency_hz : r->context.frequency_hz - s->hz;
        if (d > 3000 || !fam[0] || !family_hears(fam, r->modulation) || has_family(r, fam)) continue;
        if (site_for(r, fam) != s) continue;
        sigid_candidate_t c = {.modulation = r->modulation, .evidence = why | (s->learned ? SIGID_LEARNED : SIGID_LICENSED)};
        snprintf(c.id, sizeof c.id, "site-%s", fam);
        snprintf(c.label, sizeof c.label, "%s channel", s->mode);
        c.confidence = s->learned ? 66 : 58;
        site_words(s, c.why, sizeof c.why, c.who, sizeof c.who);
        insert(r, &c);
    }
}

static void close_call(sigid_result_t *r)
{
    if (r->count < 2) return;
    char lead[12], other[12];
    family_of(r->top[0].id, lead, sizeof lead);
    const unsigned best = r->top[0].confidence;
    int rival = -1;
    for (unsigned k = 1; k < r->count && r->top[k].confidence + 2 >= best; k++) {
        family_of(r->top[k].id, other, sizeof other);
        if (strcmp(lead, other)) { rival = (int)k; break; }
    }
    if (rival < 0) return;
    add_why(r->top[0].why, sizeof r->top[0].why, "also fits %s", r->top[rival].id, 0);
    for (unsigned k = 0; k < r->count; k++)
        if (r->top[k].confidence + 2 >= best) r->top[k].confidence = r->top[k].confidence > 8 ? r->top[k].confidence - 8 : 1;
}

void sigid_rank(sigid_result_t *r, unsigned why, const char *pack, size_t bytes)
{
    sigid_candidate_t base = {.modulation = r->modulation, .evidence = why, .confidence = 44};
    copy_word(base.id, sizeof base.id, sigid_class_name(r->modulation));
    copy_word(base.label, sizeof base.label, base.id);
    if (r->modulation == SIGID_UNKNOWN) base.confidence = 0;
    if (r->modulation == SIGID_NOISE) base.confidence = 54;
    if (r->modulation == SIGID_LORA) base.confidence = 60;
    if (r->modulation == SIGID_WIDE) {
        copy_word(base.label, sizeof base.label, "Wideband burst (partial channel)");
        base.confidence = 45;
    }
    r->custom_pack = rows(pack, bytes, r, why);
    if (!r->custom_pack) {
        r->count = r->pack_rows = r->pack_skipped = 0;
        rows(builtin, sizeof(builtin)-1, r, why);
    }
    site_candidates(r, why);
    close_call(r);
    insert(r, &base);
}

bool sigid_confirm_phy(sigid_result_t *r, sigid_class_t phy)
{
    if (!r || !((phy == SIGID_LORA && r->modulation == SIGID_LORA) ||
                (phy == SIGID_154 && r->modulation == SIGID_WIDE))) return false;
    sigid_candidate_t c = {.modulation = phy, .evidence = SIGID_NATIVE, .confidence = 96};
    copy_word(c.id, sizeof c.id, sigid_class_name(phy));
    copy_word(c.label, sizeof c.label, phy == SIGID_154 ? "802.15.4 (valid FCS)" : "LoRa (CAD)");
    for (unsigned k = 0; k < r->count; k++) {
        if ((phy == SIGID_154 && r->top[k].modulation == phy) || !strcmp(c.id, r->top[k].id)) {
            c.evidence |= r->top[k].evidence;
            memmove(r->top+k, r->top+k+1, (r->count-k-1)*sizeof(c));
            r->count--;
            break;
        }
    }
    insert(r, &c);
    return true;
}
