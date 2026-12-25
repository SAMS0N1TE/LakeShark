#include "ls_test.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static unsigned g_reads;
static size_t g_bytes;
static size_t counted_fread(void *p, size_t s, size_t n, FILE *f)
{
    g_reads++;
    g_bytes += s*n;
    return fread(p, s, n, f);
}
#define fread counted_fread
#include "../../components/lakeshark/core/ls_uls.c"
#undef fread

#define ORL_LAT 28.54
#define ORL_LON -81.38

static int find(uint64_t hz, uint32_t tol, double lat, double lon, ls_uls_hit_t *h, int cap)
{
    return ls_uls_find(ULS_FIXTURE, hz, tol, lat, lon, 120.0f, h, cap);
}

static double now_us(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec*1e6 + t.tv_nsec/1e3;
}

static uint32_t s_rng = 12345;
static uint32_t rnd(void)
{
    s_rng ^= s_rng << 13;
    s_rng ^= s_rng >> 17;
    s_rng ^= s_rng << 5;
    return s_rng;
}

static uint8_t *slurp(const char *path, size_t *n)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    *n = (size_t)ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *b = malloc(*n ? *n : 1);
    if (b && fread(b, 1, *n, f) != *n) { free(b); b = NULL; }
    fclose(f);
    return b;
}

static void spill(const char *path, const void *b, size_t n)
{
    FILE *f = fopen(path, "wb");
    if (!f) return;
    fwrite(b, 1, n, f);
    fclose(f);
}

LS_CASE(uls_fixture_names_known_licences)
{
    ls_uls_hit_t h[4];
    char who[32], note[24];
    LS_EQ_INT(find(851012500, 1500, ORL_LAT, ORL_LON, h, 4), 1);
    LS_EQ_STR(h[0].call, "WQAA001");
    LS_EQ_STR(h[0].name, "ORANGE COUNTY BOCC");
    LS_EQ_STR(h[0].city, "ORLANDO");
    LS_EQ_STR(h[0].svc, "PW");
    LS_EQ_STR(ls_uls_mode_name(h[0].mode), "P25");
    LS_EQ_INT(h[0].cls, 0);
    LS_CHECK(h[0].km < 0.5f);
    ls_uls_words(&h[0], who, sizeof who, note, sizeof note);
    LS_EQ_STR(who, "ORANGE COUNTY BOCC");
    LS_EQ_STR(note, "WQAA001");
    LS_EQ_INT(find(852012500, 0, ORL_LAT, ORL_LON, h, 4), 1);
    LS_EQ_STR(ls_uls_mode_name(h[0].mode), "P25P2");

    LS_EQ_INT(find(464500000, 1500, ORL_LAT, ORL_LON, h, 4), 2);
    LS_EQ_INT(h[0].individual, 1);
    LS_EQ_STR(h[0].call, "");
    LS_EQ_STR(h[0].name, "");
    ls_uls_words(&h[0], who, sizeof who, note, sizeof note);
    LS_EQ_STR(who, "individual licence");
    LS_EQ_STR(note, "service IG");
    LS_NEAR(h[0].km, 4.9, 0.5);
    LS_EQ_STR(h[1].call, "WQAA002");
    LS_EQ_STR(h[1].name, "ACME SECURITY INC");
    LS_NEAR(h[1].km, 18.7, 1.0);
    LS_EQ_INT(h[0].others, 1);
    LS_EQ_STR(ls_uls_mode_name(h[1].mode), "NFM");

    LS_EQ_INT(find(469500000, 1500, ORL_LAT, ORL_LON, h, 4), 1);
    LS_EQ_STR(h[0].call, "WQAA002");
    LS_EQ_INT(h[0].cls, 2);
    LS_EQ_INT(h[0].radius_km, 30);

    LS_EQ_INT(find(151625000, 1500, ORL_LAT, ORL_LON, h, 4), 1);
    LS_EQ_STR(h[0].call, "WQAA006");
    LS_NEAR(h[0].km, 17.4, 1.0);

    LS_EQ_INT(find(152240000, 1500, ORL_LAT, ORL_LON, h, 4), 1);
    LS_EQ_STR(h[0].call, "KNKA008");
    LS_EQ_STR(h[0].name, "GULF PAGING CO");
    LS_EQ_STR(ls_uls_mode_name(h[0].mode), "PAGER");

    LS_EQ_INT(find(453100000, 1500, ORL_LAT, ORL_LON, h, 4), 1);
    LS_EQ_STR(h[0].name, "ORLANDO CITY");
    LS_EQ_STR(ls_uls_mode_name(h[0].mode), "DMR");
    LS_EQ_INT(find(458100000, 1500, ORL_LAT, ORL_LON, h, 4), 1);
    LS_EQ_INT(h[0].cls, 1);
}

LS_CASE(uls_fixture_leaves_out_gmrs_expired_and_misplaced)
{
    ls_uls_hit_t h[4];
    LS_EQ_INT(find(462562500, 1500, ORL_LAT, ORL_LON, h, 4), 0);
    LS_EQ_INT(find(154540000, 1500, 31.0, -100.0, h, 4), 0);
    LS_EQ_INT(find(154540000, 1500, ORL_LAT, ORL_LON, h, 4), 0);
    LS_EQ_INT(find(154600000, 1500, ORL_LAT, ORL_LON, h, 4), 0);
    LS_EQ_INT(find(464500000, 1500, 30.33, -81.65, h, 4), 1);
    LS_EQ_STR(h[0].call, "WQAA005");
    LS_EQ_INT(ls_uls_find(ULS_FIXTURE, 464500000, 1500, ORL_LAT, ORL_LON, 300.0f, h, 4), 3);
    LS_EQ_STR(h[2].call, "WQAA005");
}

LS_CASE(uls_tolerance_and_bad_arguments)
{
    ls_uls_hit_t h[4];
    LS_EQ_INT(find(464501500, 1500, ORL_LAT, ORL_LON, h, 4), 2);
    LS_EQ_UINT(h[0].hz, 464500000u);
    LS_EQ_INT(find(464502000, 1500, ORL_LAT, ORL_LON, h, 4), 0);
    LS_EQ_INT(find(464498500, 1500, ORL_LAT, ORL_LON, h, 4), 2);
    LS_EQ_INT(find(0, 1500, ORL_LAT, ORL_LON, h, 4), 0);
    LS_EQ_INT(find(5000000000ull, 1500, ORL_LAT, ORL_LON, h, 4), 0);
    LS_EQ_INT(find(464500000, 1500, ORL_LAT, ORL_LON, h, 0), 0);
    LS_EQ_INT(find(464500000, 1500, ORL_LAT, ORL_LON, NULL, 4), 0);
    LS_EQ_INT(ls_uls_find("no_such_pack.bin", 464500000, 1500, ORL_LAT, ORL_LON, 120, h, 4), 0);
    LS_EQ_INT(ls_uls_find(NULL, 464500000, 1500, ORL_LAT, ORL_LON, 120, h, 4), 0);
    LS_EQ_INT(find(464500000, 1500, ORL_LAT, ORL_LON, h, 1), 1);
    LS_EQ_INT(h[0].individual, 1);
}

LS_CASE(uls_damaged_packs_never_crash)
{
    size_t n = 0;
    uint8_t *good = slurp(ULS_FIXTURE, &n);
    LS_CHECK(good && n > 64);
    if (!good) return;
    uint8_t *b = malloc(n);
    static const uint32_t freqs[] = { 851012500, 464500000, 152240000, 469500000, 1, 4000000000u };
    unsigned hits = 0;
    const char *tmp = "test_ls_uls_damaged.bin";
    for (int round = 0; round < 5000; round++) {
        size_t len = n;
        memcpy(b, good, n);
        if (round % 5 == 4) len = rnd() % n;
        else for (int k = 1 + rnd() % 8; k > 0; k--) b[rnd() % n] = (uint8_t)rnd();
        if (round % 7 == 3) b[rnd() % 64] = (uint8_t)rnd();
        spill(tmp, b, len);
        for (unsigned i = 0; i < sizeof freqs/sizeof *freqs; i++) {
            ls_uls_hit_t h[4];
            const int got = ls_uls_find(tmp, freqs[i], 100000, ORL_LAT, ORL_LON, 1e6f, h, 4);
            LS_CHECK(got >= 0 && got <= 4);
            for (int j = 0; j < got; j++) {
                LS_CHECK(strlen(h[j].name) < sizeof h[j].name && strlen(h[j].city) < sizeof h[j].city);
                LS_CHECK(strlen(h[j].call) < sizeof h[j].call && h[j].mode < 16 && h[j].cls < 4);
            }
            hits += (unsigned)got;
        }
    }
    memcpy(b, good, n);
    b[0] = 'X';
    spill(tmp, b, n);
    ls_uls_hit_t h[4];
    LS_EQ_INT(ls_uls_find(tmp, 851012500, 1500, ORL_LAT, ORL_LON, 120, h, 4), 0);
    remove(tmp);
    ls_note("5000 damaged packs, %u hits, no crash", hits);
    free(b);
    free(good);
}

typedef struct { uint32_t hz; int16_t la, lo; uint32_t meta; } wrec_t;

static int by_rec(const void *a, const void *b)
{
    const wrec_t *x = a, *y = b;
    if (x->hz != y->hz) return x->hz < y->hz ? -1 : 1;
    if (x->la != y->la) return x->la < y->la ? -1 : 1;
    return (x->lo > y->lo) - (x->lo < y->lo);
}

static void put32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }

static size_t big_pack(const char *path, uint32_t nrec, uint32_t nsite, uint32_t nlic, uint32_t hot, wrec_t **keep,
                       int32_t (**site_ll)[2])
{
    wrec_t *r = malloc(sizeof *r*nrec);
    int32_t (*ll)[2] = malloc(sizeof *ll*nsite);
    for (uint32_t s = 0; s < nsite; s++) {
        ll[s][0] = (int32_t)(2650000 + rnd() % 400000);
        ll[s][1] = (int32_t)(-8350000 + rnd() % 400000);
    }
    for (uint32_t i = 0; i < nrec; i++) {
        const uint32_t s = rnd() % nsite;
        const bool uhf = rnd() & 1;
        const uint32_t hz = i < hot ? 464500000u : uhf ? 450000000u + (rnd() % 3200)*6250u : 150000000u + (rnd() % 3840)*6250u;
        r[i].hz = hz;
        r[i].la = (int16_t)lround(ll[s][0]/1000.0);
        r[i].lo = (int16_t)lround(ll[s][1]/1000.0);
        r[i].meta = s | 1u << 20;
    }
    qsort(r, nrec, sizeof *r, by_rec);
    const uint32_t npage = (nrec + 255) >> 8;
    const uint32_t off_page = 64, off_rec = off_page + 4*npage, off_site = off_rec + 12*nrec;
    const uint32_t off_lic = off_site + 16*nsite, off_str = off_lic + 20*nlic;
    char *str = malloc(64u*nlic + 64);
    uint32_t sn = 1;
    str[0] = 0;
    uint32_t *name_off = malloc(sizeof *name_off*nlic);
    for (uint32_t l = 0; l < nlic; l++) {
        name_off[l] = sn;
        sn += (uint32_t)sprintf(str + sn, "LICENSEE NUMBER %u", l) + 1;
    }
    const uint32_t city = sn;
    sn += (uint32_t)sprintf(str + sn, "SOMEWHERE") + 1;
    const size_t total = off_str + sn;
    uint8_t *b = calloc(1, total);
    memcpy(b, "LSUL", 4);
    b[4] = 1; b[5] = 8; b[6] = 64;
    const uint32_t hv[11] = { 20261211, nrec, nsite, nlic, sn, off_page, npage, off_rec, off_site, off_lic, off_str };
    for (int i = 0; i < 11; i++) put32(b + 8 + 4*i, hv[i]);
    for (uint32_t p = 0; p < npage; p++) put32(b + off_page + 4*p, r[p << 8].hz);
    for (uint32_t i = 0; i < nrec; i++) {
        uint8_t *q = b + off_rec + 12*i;
        put32(q, r[i].hz);
        q[4] = (uint8_t)r[i].la; q[5] = (uint8_t)((uint16_t)r[i].la >> 8);
        q[6] = (uint8_t)r[i].lo; q[7] = (uint8_t)((uint16_t)r[i].lo >> 8);
        put32(q + 8, r[i].meta);
    }
    for (uint32_t s = 0; s < nsite; s++) {
        uint8_t *q = b + off_site + 16*s;
        put32(q, (uint32_t)ll[s][0]);
        put32(q + 4, (uint32_t)ll[s][1]);
        put32(q + 8, (s % nlic) | 30u << 20);
        put32(q + 12, city);
    }
    for (uint32_t l = 0; l < nlic; l++) {
        uint8_t *q = b + off_lic + 20*l;
        snprintf((char *)q, 11, "WQ%06u", l);
        q[10] = 'I'; q[11] = 'G';
        put32(q + 14, name_off[l]);
    }
    memcpy(b + off_str, str, sn);
    spill(path, b, total);
    free(b);
    free(str);
    free(name_off);
    *keep = r;
    *site_ll = ll;
    return total;
}

LS_CASE(uls_big_pack_lookup_is_quick_and_right)
{
    const char *tmp = "test_ls_uls_big.bin";
    wrec_t *r = NULL;
    int32_t (*ll)[2] = NULL;
    const uint32_t nrec = 125000, nsite = 40000, nlic = 9000, hot = 4000;
    const size_t bytes = big_pack(tmp, nrec, nsite, nlic, hot, &r, &ll);
    ls_uls_hit_t h[4];
    unsigned right = 0, tries = 0, reads = 0;
    size_t moved = 0;
    double t0 = now_us();
    for (int k = 0; k < 2000; k++) {
        const wrec_t *x = &r[hot + rnd() % (nrec - hot)];
        const uint32_t s = x->meta & 0xFFFFF;
        g_reads = 0; g_bytes = 0;
        const int got = ls_uls_find(tmp, x->hz, 1500, ll[s][0]/1e5, ll[s][1]/1e5, 120.0f, h, 3);
        reads += g_reads; moved += g_bytes;
        tries++;
        right += got > 0 && h[0].km < 0.5f && h[0].hz == x->hz;
    }
    const double per = (now_us() - t0)/2000;
    t0 = now_us();
    unsigned hot_reads = 0;
    size_t hot_bytes = 0;
    for (int k = 0; k < 200; k++) {
        g_reads = 0; g_bytes = 0;
        LS_EQ_INT(ls_uls_find(tmp, 464500000, 1500, 28.6, -83.3, 120.0f, h, 3), 3);
        hot_reads += g_reads; hot_bytes += g_bytes;
    }
    const double hot_per = (now_us() - t0)/200;
    LS_EQ_INT(right, tries);
    LS_CHECK(reads/2000 <= 40);
    LS_CHECK(per < 20000);
    ls_note("%u records, %zu bytes: %.0f us a lookup, %u reads %zu bytes; a channel with %u co-channel records: %.0f us, "
            "%u reads %zu bytes", nrec, bytes, per, reads/2000, moved/2000, hot, hot_per, hot_reads/200, hot_bytes/200);
    remove(tmp);
    free(r);
    free(ll);
}

static int by_km(const void *a, const void *b)
{
    const float x = ((const ls_uls_hit_t *)a)->km, y = ((const ls_uls_hit_t *)b)->km;
    return x < y ? -1 : x > y;
}

LS_CASE(uls_real_pack_known_licences)
{
    const char *packs = getenv("LS_ULS_PACK"), *list = getenv("LS_ULS_LIST");
    if (!packs || !list) LS_SKIP("no licence packs and list to check against (LS_ULS_PACK, LS_ULS_LIST)");
    char names[8][300];
    int np = 0;
    for (const char *p = packs; *p && np < 8;) {
        size_t k = strcspn(p, ";");
        if (k && k < sizeof(names[0])) { memcpy(names[np], p, k); names[np++][k] = 0; }
        p += k + (p[k] == ';');
    }
    FILE *f = fopen(list, "r");
    LS_CHECK(f != NULL && np > 0);
    if (!f) return;
    char line[160], call[16];
    unsigned n = 0, top1 = 0, top3 = 0, reads = 0, max_reads = 0;
    double lat, lon, us = 0, worst = 0;
    unsigned long long hz;
    while (fgets(line, sizeof line, f)) {
        if (sscanf(line, "%llu %lf %lf %15s", &hz, &lat, &lon, call) != 4) continue;
        ls_uls_hit_t h[24];
        int got = 0;
        g_reads = 0;
        const double t0 = now_us();
        for (int i = 0; i < np; i++) got += ls_uls_find(names[i], hz, 3000, lat, lon, 80.0f, h + got, 3);
        qsort(h, (size_t)got, sizeof(h[0]), by_km);
        const double dt = now_us() - t0;
        us += dt;
        worst = dt > worst ? dt : worst;
        reads += g_reads;
        max_reads = g_reads > max_reads ? g_reads : max_reads;
        n++;
        for (int i = 0; i < got && i < 3; i++) {
            if (strcmp(h[i].call, call)) continue;
            top1 += i == 0;
            top3++;
            break;
        }
    }
    fclose(f);
    LS_CHECK(n > 0);
    ls_note("%s: %u known licences, top1 %u (%.1f%%), top3 %u (%.1f%%), %.0f us avg, %.0f us worst, %.1f reads avg, %u max",
            list, n, top1, 100.0*top1/(n ? n : 1), top3, 100.0*top3/(n ? n : 1), us/(n ? n : 1), worst,
            (double)reads/(n ? n : 1), max_reads);
}
