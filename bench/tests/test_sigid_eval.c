#include "sigid.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define RATE 125000
#define PAIRS 37500
#define TAU 6.283185307179586

typedef enum { G_FSK2, G_FSK4, G_OOK, G_AFSK, G_FM, G_DBPSK, G_LORA, G_CW, G_FFSK } gen_t;

typedef struct {
    const char *want;
    gen_t gen;
    double mhz;
    unsigned baud, dev, sf, bw;
    double on_ms, off_ms;
    const char *cc;
} case_t;

static const case_t CASES[] = {
    {"pocsag", G_FSK2, 152.2400, 1200, 4500, 0, 0, 0, 0, "US"},
    {"pocsag", G_FSK2, 929.6125, 512, 4500, 0, 0, 0, 0, "US"},
    {"pocsag", G_FSK2, 466.0750, 2400, 4000, 0, 0, 0, 0, "DE"},
    {"flex2", G_FSK2, 929.9375, 1600, 4800, 0, 0, 0, 0, "US"},
    {"flex4", G_FSK4, 931.4375, 3200, 1600, 0, 0, 0, 0, "US"},
    {"p25", G_FSK4, 853.5000, 4800, 600, 0, 0, 0, 0, "US"},
    {"p25", G_FSK4, 155.4750, 4800, 600, 0, 0, 0, 0, "US"},
    {"dmr", G_FSK4, 451.0125, 4800, 648, 0, 0, 27.5, 32.5, "US"},
    {"dmr", G_FSK4, 438.6000, 4800, 648, 0, 0, 27.5, 32.5, "DE"},
    {"nxdn", G_FSK4, 461.5000, 2400, 350, 0, 0, 0, 0, "US"},
    {"dpmr", G_FSK4, 446.1031, 2400, 350, 0, 0, 0, 0, "DE"},
    {"aprs", G_AFSK, 144.3900, 1200, 0, 0, 0, 0, 0, "US"},
    {"aprs", G_AFSK, 144.8000, 1200, 0, 0, 0, 0, 0, "DE"},
    {"noaa", G_FM, 162.5500, 0, 0, 0, 0, 0, 0, "US"},
    {"ais", G_FSK2, 161.9750, 9600, 2400, 0, 0, 26.7, 150, "US"},
    {"dsc", G_FFSK, 156.5250, 1200, 0, 0, 0, 0, 0, "US"},
    {"rail-aar", G_FM, 160.9500, 0, 0, 0, 0, 0, 0, "US"},
    {"frs-gmrs", G_FM, 462.5625, 0, 0, 0, 0, 0, 0, "US"},
    {"pmr446", G_FM, 446.0063, 0, 0, 0, 0, 0, 0, "DE"},
    {"ham-2m", G_FM, 146.5200, 0, 0, 0, 0, 0, 0, "US"},
    {"sigfox-eu", G_DBPSK, 868.1300, 100, 0, 0, 0, 0, 0, "FR"},
    {"sigfox-us", G_DBPSK, 902.2000, 600, 0, 0, 0, 0, 0, "US"},
    {"meshcore", G_LORA, 910.5250, 0, 0, 7, 62500, 0, 0, "US"},
    {"meshcore", G_LORA, 869.6180, 0, 0, 8, 62500, 0, 0, "GB"},
    {"lora-aprs", G_LORA, 433.7750, 0, 0, 12, 125000, 0, 0, "DE"},
    {"lorawan", G_LORA, 903.9000, 0, 0, 7, 125000, 0, 0, "US"},
    {"zwave", G_FSK2, 908.4200, 9600, 20000, 0, 0, 12, 200, "US"},
    {"tpms", G_FSK2, 433.9200, 19200, 25000, 0, 0, 8, 120, "DE"},
    {"tpms", G_FSK2, 315.0000, 9600, 25000, 0, 0, 9, 120, "US"},
    {"weather", G_OOK, 433.9200, 2000, 0, 0, 0, 60, 140, "US"},
    {"key", G_OOK, 315.0000, 3000, 0, 0, 0, 25, 60, "US"},
    {"remote", G_OOK, 433.9200, 1000, 0, 0, 0, 40, 10, "DE"},
    {"ert-scm|meter-ert", G_OOK, 912.6000, 32768, 0, 0, 0, 3, 200, "US"},
    {"wmbus", G_FSK2, 868.3000, 32768, 50000, 0, 0, 10, 200, "DE"},
    {"rs41", G_FSK2, 403.0000, 4800, 2400, 0, 0, 0, 0, "US"},
    {"dfm", G_FSK2, 402.8700, 2500, 3500, 0, 0, 0, 0, "DE"},
    {"atemos", G_FSK2, 169.4375, 2500, 1116, 0, 0, 41.6, 300, "DE"},
    {"smartnet", G_FSK2, 856.2125, 3600, 3000, 0, 0, 0, 0, "US"},
    {"edacs", G_FSK2, 857.4375, 9600, 2400, 0, 0, 0, 0, "US"},
    {"mpt1327", G_FFSK, 165.2500, 1200, 0, 0, 0, 0, 0, "GB"},
    {"noaa-apt", G_FM, 137.6200, 0, 17000, 0, 0, 0, 0, "US"},
    {"cw-beacon", G_CW, 144.2800, 0, 0, 0, 0, 0, 0, "US"},
    {"m17", G_FSK4, 433.4750, 4800, 800, 0, 0, 0, 0, "DE"},
};

static unsigned state;
static int16_t iq[2*PAIRS];

static unsigned rnd(void) { state = 1664525u*state + 1013904223u; return state; }
static double noise(void) { return ((rnd() >> 8)/16777216.0 - 0.5) + ((rnd() >> 8)/16777216.0 - 0.5); }

static void make(const case_t *c, unsigned variant)
{
    state = 777 + variant*31 + (unsigned)(c->mhz*1000);
    unsigned last = ~0u, symbol = 0;
    int sign = 1;
    double phase = 0.3, audio = 0, shaped = 0, cfo = variant%2 ? -2100.0 : 1800.0;
    for (unsigned k = 0; k < PAIRS; k++) {
        double t = (double)k/RATE, hz = cfo, amp = 11000;
        unsigned index = (unsigned)(t*(c->baud ? c->baud : 1));
        if (index != last) {
            symbol = rnd() >> 28;
            if (c->gen == G_DBPSK && (symbol&1)) sign = -sign;
            last = index;
        }
        if (c->on_ms > 0) {
            double period = c->on_ms + c->off_ms, at = fmod(t*1000.0 + 7.0, period);
            if (at >= c->on_ms) amp = 0;
        }
        switch (c->gen) {
        case G_FSK2: shaped += ((symbol&1 ? 1.0 : -1.0)*c->dev - shaped)*0.6; hz += shaped; break;
        case G_FSK4: shaped += ((2.0*(symbol%4)-3.0)*c->dev - shaped)*0.6; hz += shaped; break;
        case G_OOK: if (!(symbol&1)) amp = 0; break;
        case G_AFSK: audio += TAU*(symbol&1 ? 1200 : 2200)/RATE; hz += 3000*sin(audio); break;
        case G_FFSK: audio += TAU*(symbol&1 ? 1200 : 1800)/RATE; hz += 3000*sin(audio); break;
        case G_DBPSK: amp *= sign; break;
        case G_FM: hz += (c->dev ? c->dev/2400.0 : 1.0)*(1500*sin(TAU*(520*t+30*t*t)) + 800*sin(TAU*940*t)) + 1050*sin(TAU*1740*t); break;
        case G_LORA: {
            double pos = fmod(t*c->bw/(1u<<c->sf)+0.23, 1.0);
            hz += (pos-0.5)*c->bw;
            break;
        }
        case G_CW: break;
        }
        phase += TAU*hz/RATE;
        iq[2*k] = (int16_t)(amp*cos(phase) + noise()*(60+variant*40));
        iq[2*k+1] = (int16_t)(amp*sin(phase) + noise()*(60+variant*40));
    }
}

static char *slurp(const char *path, size_t *n)
{
    FILE *f = path ? fopen(path, "rb") : NULL;
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long len = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *b = malloc((size_t)len + 1);
    *n = b ? fread(b, 1, (size_t)len, f) : 0;
    fclose(f);
    return b;
}

static bool is(const char *want, const char *id)
{
    for (const char *p = want; *p;) {
        size_t n = strcspn(p, "|");
        if (!strncmp(p, id, n) && (!id[n] || id[n] == '-' || id[n] == '_')) return true;
        p += n;
        if (*p) p++;
    }
    return false;
}

static unsigned failed;

static void check(bool ok, const char *what)
{
    if (!ok) failed++;
    printf("%s %s\n", ok ? "PASS" : "FAIL", what);
}

static const sigid_candidate_t *find(const sigid_result_t *r, const char *id)
{
    for (unsigned k = 0; k < r->count; k++)
        if (!strcmp(r->top[k].id, id)) return &r->top[k];
    return NULL;
}

static void site_checks(const char *pack, size_t pack_n, void *work)
{
#ifdef SIGID_CONTEXT_CC
    const case_t p25 = {"p25", G_FSK4, 853.5000, 4800, 600, 0, 0, 0, 0, "US"};
    const case_t fm = {"nfm", G_FM, 155.4750, 0, 0, 0, 0, 0, 0, "US"};
    const case_t odd = {"site", G_FSK4, 173.2375, 4800, 648, 0, 0, 27.5, 32.5, "US"};
    const case_t pg = {"pocsag", G_FSK2, 152.2400, 1200, 4500, 0, 0, 0, 0, "US"};
    sigid_site_t sites[4] = {
        {.hz = 853500000, .km = 0, .mode = "P25", .name = "", .note = "NAC 293 SYS 1A2", .learned = 1},
        {.hz = 155475000, .km = 12, .mode = "NFM", .name = "North County Fire", .note = "WQAB123"},
        {.hz = 173237500, .km = 4, .mode = "DMR", .name = "Acme Utilities", .note = "ch"},
        {.hz = 152240000, .km = 7, .mode = "PAGER", .name = "Gulf Paging", .note = "KNKA200"},
    };
    sigid_result_t r;
    make(&p25, 0);
    sigid_context_t ctx = {.frequency_hz = 853500000, .cc = "US", .sites = sites, .nsites = 4};
    sigid_classify(iq, PAIRS, RATE, ctx.frequency_hz, &ctx, pack, pack_n, work, &r);
    const sigid_candidate_t *c = r.count ? &r.top[0] : NULL;
    check(c && !strncmp(c->id, "p25", 3) && (c->evidence & SIGID_LEARNED) && strstr(c->why, "NAC 293"),
          "learned P25 site raises p25 and says its NAC");
    if (c) printf("   %s %u [%s] who [%s]\n", c->id, c->confidence, c->why, c->who);

    make(&fm, 0);
    ctx.frequency_hz = 155475000;
    sigid_classify(iq, PAIRS, RATE, ctx.frequency_hz, &ctx, pack, pack_n, work, &r);
    c = r.count ? &r.top[0] : NULL;
    check(c && (c->evidence & SIGID_LICENSED) && !strcmp(c->who, "North County Fire") && strstr(c->why, "licensed WQAB123 12 km"),
          "licensed FM site names its licensee");
    if (c) printf("   %s %u [%s] who [%s]\n", c->id, c->confidence, c->why, c->who);

    make(&odd, 0);
    ctx.frequency_hz = 173237500;
    sigid_classify(iq, PAIRS, RATE, ctx.frequency_hz, &ctx, pack, pack_n, work, &r);
    const sigid_candidate_t *d = find(&r, "dmr");
    check(d && (d->evidence & SIGID_LICENSED) && !strcmp(d->who, "Acme Utilities"), "licensed DMR site lifts dmr");
    if (r.count) printf("   %s %u [%s] who [%s]\n", r.top[0].id, r.top[0].confidence, r.top[0].why, r.top[0].who);

    make(&pg, 0);
    ctx.frequency_hz = 152240000;
    sigid_classify(iq, PAIRS, RATE, ctx.frequency_hz, &ctx, pack, pack_n, work, &r);
    c = find(&r, "pocsag");
    check(c && (c->evidence & SIGID_LICENSED) && !strcmp(c->who, "Gulf Paging") && strstr(c->why, "KNKA200"),
          "licensed paging site names the pocsag carrier");
    if (c) printf("   %s %u [%s] who [%s]\n", c->id, c->confidence, c->why, c->who);

    make(&p25, 0);
    sigid_context_t far = {.frequency_hz = 853500000, .cc = "DE"};
    sigid_classify(iq, PAIRS, RATE, far.frequency_hz, &far, pack, pack_n, work, &r);
    check(!find(&r, "p25"), "p25 rows drop outside their region");

    char bad[] = "ok|Fine row|100-200|1000-20000|FM|*|any|-|src\nbroken|row\n" "nope|X|1-2|1-2|NOTACLASS|*|any|-|src\n";
    sigid_context_t plain = {.frequency_hz = 155475000};
    make(&fm, 0);
    sigid_classify(iq, PAIRS, RATE, plain.frequency_hz, &plain, bad, strlen(bad), work, &r);
    check(r.custom_pack && r.pack_skipped == 2 && find(&r, "ok"), "bad rows are skipped and counted, good rows kept");
#endif
}

int main(int argc, char **argv)
{
    void *work = malloc(sigid_workspace_bytes());
    size_t pack_n = 0;
    char *pack = argc > 1 ? slurp(argv[1], &pack_n) : NULL;
    const unsigned ncase = sizeof(CASES)/sizeof(*CASES), variants = 3;
    unsigned top1 = 0, top3 = 0, total = 0, rows = 0;
    for (unsigned i = 0; i < ncase; i++) {
        const case_t *c = &CASES[i];
        unsigned h1 = 0, h3 = 0;
        char got[40] = "";
        for (unsigned v = 0; v < variants; v++) {
            make(c, v);
            sigid_context_t ctx = {.frequency_hz = (uint64_t)llround(c->mhz*1e6)};
#ifdef SIGID_CONTEXT_CC
            if (!getenv("SIGID_EVAL_NOCC")) snprintf(ctx.cc, sizeof(ctx.cc), "%s", c->cc);
#endif
            sigid_result_t r;
            if (!sigid_classify(iq, PAIRS, RATE, ctx.frequency_hz, &ctx, pack, pack_n, work, &r)) continue;
            rows = r.pack_rows;
            bool one = r.count && is(c->want, r.top[0].id), three = false;
            for (unsigned k = 0; k < r.count; k++) three |= is(c->want, r.top[k].id);
            h1 += one; h3 += three;
            if (!one && !got[0]) snprintf(got, sizeof(got), "%s/%s", sigid_class_name(r.modulation), r.count ? r.top[0].id : "-");
        }
        top1 += h1; top3 += h3; total += variants;
        printf("%-16s %9.4f %s  top1 %u/%u top3 %u/%u %s\n", c->want, c->mhz, c->cc, h1, variants, h3, variants, got);
        if (getenv("SIGID_EVAL_DETAIL") && strstr(getenv("SIGID_EVAL_DETAIL"), c->want)) {
            make(c, 0);
            sigid_context_t ctx = {.frequency_hz = (uint64_t)llround(c->mhz*1e6)};
#ifdef SIGID_CONTEXT_CC
            snprintf(ctx.cc, sizeof(ctx.cc), "%s", c->cc);
#endif
            sigid_result_t r;
            sigid_classify(iq, PAIRS, RATE, ctx.frequency_hz, &ctx, pack, pack_n, work, &r);
            const sigid_features_t *f = &r.features;
            printf("   bw20 %.0f clock %.0f dev %.0f burst %.1f ms gap %.1f ms bursts %u cont %d duty %.2f\n", f->bw20_hz,
                   f->symbol_hz, f->deviation_hz, f->burst_ms, f->gap_ms, (unsigned)f->bursts, f->continuous, f->duty);
            for (unsigned k = 0; k < r.count; k++)
#ifdef SIGID_CONTEXT_CC
                printf("   %u. %s %u [%s]\n", k+1, r.top[k].id, r.top[k].confidence, r.top[k].why);
#else
                printf("   %u. %s %u\n", k+1, r.top[k].id, r.top[k].confidence);
#endif
        }
    }
    printf("pack rows %u: top1 %u/%u (%.0f%%), top3 %u/%u (%.0f%%)\n", rows, top1, total, 100.0*top1/total,
           top3, total, 100.0*top3/total);
    site_checks(pack, pack_n, work);
    const char *floor = getenv("SIGID_EVAL_FLOOR");
    if (argc > 2) floor = argv[2];
    if (floor && 100.0*top1/total < atof(floor)) {
        printf("FAIL top1 %.0f%% under the floor %s%%\n", 100.0*top1/total, floor);
        failed++;
    }
    printf("%u failed checks\n", failed);
    free(pack);
    free(work);
    return failed ? 1 : 0;
}
