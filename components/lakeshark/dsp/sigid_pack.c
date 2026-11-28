#include "sigid.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

static const char builtin[] =
#include "sigid_rows.inc"
;
static const char *const names[] = {
    "unknown", "noise", "CW", "OOK", "2FSK", "4FSK", "LoRa", "FM",
    "AFSK", "DBPSK", "wide", "802.15.4", "ASK"
};

const char *sigid_class_name(sigid_class_t type)
{
    return (unsigned)type < sizeof(names)/sizeof(*names) ? names[type] : "unknown";
}

static void insert(sigid_result_t *r, const sigid_candidate_t *c)
{
    unsigned at = 0;
    while (at < r->count && r->top[at].confidence >= c->confidence) at++;
    if (at == 3) return;
    if (r->count < 3) r->count++;
    for (unsigned j = r->count-1; j > at; j--) r->top[j] = r->top[j-1];
    r->top[at] = *c;
}

/* -1 malformed, 0 outside, 1 broad match, 2 narrow match, 3 wildcard. */
static int matches(const char *p, double value, double tolerance, double fraction, double limit)
{
    if (!strcmp(p, "*")) return 3;
    int match = 0;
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
        if (value >= low-margin && value <= high+margin) match = high-low < 1 ? 2 : 1;
        if (!*end) return match;
        if (*end++ != ',') return -1;
        p = end;
    }
}

static bool row(char *line, sigid_result_t *r, unsigned why)
{
    char *fields[8] = {line};
    for (int i = 1; i < 8; i++) {
        char *sep = strchr(fields[i-1], '|');
        if (!sep || sep == fields[i-1]) return false;
        *sep = 0;
        fields[i] = sep+1;
    }
    sigid_candidate_t c = {0};
    if (!*fields[7] || strlen(line) >= sizeof c.id || strlen(fields[1]) >= sizeof c.label) return false;
    int type = SIGID_UNKNOWN;
    while (type <= SIGID_ASK && strcmp(names[type], fields[4])) type++;
    if (type > SIGID_ASK) return false;
    const sigid_features_t *f = &r->features;
    int freq = matches(fields[2], r->context.frequency_hz/1e6, 0.005, 0, 6000);
    int bw = matches(fields[3], f->sf ? f->lora_bw_hz : f->bw20_hz, f->resolution_hz, 0, 100000000);
    int clock = matches(fields[5], f->symbol_hz, 0, 0.15, 10000000);
    bool burst = !strcmp(fields[6], "burst"), cont = !strcmp(fields[6], "continuous");
    if (freq < 0 || bw < 0 || clock < 0 || (!burst && !cont && strcmp(fields[6], "any"))) return false;
    r->pack_rows++;
    bool wide = r->modulation == SIGID_WIDE && (type == SIGID_154 || type == SIGID_WIDE);
    if ((!wide && type != (int)r->modulation) || (!freq && r->context.frequency_hz)) return true;
    if (!wide && ((!bw && f->bw20_hz) || (!clock && f->symbol_hz))) return true;

    strcpy(c.id, line);
    strcpy(c.label, fields[1]);
    c.modulation = (sigid_class_t)type;
    c.evidence = why;
    c.confidence = wide ? 16 : 36;
    if (freq == 1 || freq == 2) {
        c.evidence |= SIGID_BAND;
        c.confidence += freq == 2 ? 14 : 8;
    }
    if (!wide && bw > 0 && bw != 3 && f->bw20_hz) { c.confidence += 9; c.evidence |= SIGID_WIDTH; }
    if (!wide && clock > 0 && clock != 3 && f->symbol_hz) { c.confidence += 14; c.evidence |= SIGID_CLOCK; }
    if ((cont && f->continuous) || (burst && !f->continuous)) {
        c.confidence += 6;
        c.evidence |= SIGID_PATTERN;
    } else if (cont || burst) c.confidence -= 4;
    insert(r, &c);
    return true;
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
            if (len >= sizeof line) return false;
            memcpy(line, data, len);
            line[len] = 0;
            if (!row(line, r, why)) return false;
        }
        data += consumed;
        bytes -= consumed;
    }
    return r->pack_rows > 0;
}

void sigid_rank(sigid_result_t *r, unsigned why, const char *pack, size_t bytes)
{
    sigid_candidate_t base = {.modulation = r->modulation, .evidence = why, .confidence = 54};
    strcpy(base.id, sigid_class_name(r->modulation));
    strcpy(base.label, base.id);
    if (r->modulation == SIGID_UNKNOWN) base.confidence = 0;
    if (r->modulation == SIGID_LORA) base.confidence = 85;
    if (r->modulation == SIGID_WIDE) {
        strcpy(base.label, "Wideband burst (partial channel)");
        base.confidence = 45;
    }
    r->custom_pack = rows(pack, bytes, r, why);
    if (!r->custom_pack) {
        r->count = r->pack_rows = 0;
        rows(builtin, sizeof(builtin)-1, r, why);
    }
    insert(r, &base);
}

bool sigid_confirm_phy(sigid_result_t *r, sigid_class_t phy)
{
    if (!r || !((phy == SIGID_LORA && r->modulation == SIGID_LORA) ||
                (phy == SIGID_154 && r->modulation == SIGID_WIDE))) return false;
    sigid_candidate_t c = {.modulation = phy, .evidence = SIGID_NATIVE, .confidence = 96};
    strcpy(c.id, sigid_class_name(phy));
    strcpy(c.label, phy == SIGID_154 ? "802.15.4 (valid FCS)" : "LoRa (CAD)");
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
