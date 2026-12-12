#include "ls_chandb.h"

#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define CHECK(expr) do { if (!(expr)) { \
    fprintf(stderr, "line %d: %s\n", __LINE__, #expr); return false; \
} } while (0)

static const uint64_t base = 460000000;
static const double home_lat = 27.95, home_lon = -82.45;

static ls_chan_obs_t observation(uint64_t hz, uint8_t mode, bool placed)
{
    ls_chan_obs_t o = { .hz = hz, .mode = mode, .source = LS_CHS_DECODER,
                        .rssi10 = INT16_MIN, .have_pos = placed,
                        .lat = home_lat, .lon = home_lon };
    return o;
}

static int at(uint64_t hz, ls_chan_t *out, int cap)
{
    return ls_chandb_at(hz, 0, false, 0, 0, 0, out, cap);
}

static bool merge_near(void)
{
    ls_chan_obs_t o = observation(base, LS_CH_LORA, true);
    o.rssi10 = -673;
    o.unix_s = 200;
    o.have = LS_CHO_LORA;
    o.sf = 9;
    o.bw_hz = 125000;
    CHECK(ls_chandb_observe(&o));
    uint32_t rev = ls_chandb_rev();
    o.hz += LS_CHANDB_MERGE_HZ;
    o.have = 0;
    o.lat += 0.012;
    o.lon += 0.024;
    o.unix_s = 180;
    o.rssi10 = -703;
    CHECK(!ls_chandb_observe(&o));
    CHECK(ls_chandb_count() == 1 && ls_chandb_rev() != rev && ls_chandb_dirty());
    ls_chan_t r;
    CHECK(at(base, &r, 1) == 1 && r.hits == 2 && r.seq);
    CHECK(r.lat_e5 == 2795600 && r.lon_e5 == -8243800);
    CHECK(r.first_s == 180 && r.last_s == 200);
    CHECK(r.last_rssi10 == -703 && r.best_rssi10 == -673);
    CHECK(r.sf == 9 && r.bw_hz == 125000);
    ++o.hz;
    CHECK(ls_chandb_observe(&o));
    return true;
}

static bool distinct_places(void)
{
    ls_chan_obs_t o = observation(base, LS_CH_NFM, false);
    CHECK(ls_chandb_observe(&o));
    o.have_pos = true;
    CHECK(ls_chandb_observe(&o));
    o.lat += 0.1;
    CHECK(ls_chandb_observe(&o));
    o.mode = LS_CH_AM;
    CHECK(ls_chandb_observe(&o));
    o.lat = NAN;
    CHECK(!ls_chandb_observe(&o) && ls_chandb_count() == 4);
    o.hz++;
    o.mode = LS_CH_LORA;
    o.lat = 0;
    o.lon = 179.99;
    CHECK(ls_chandb_observe(&o));
    o.lon = -179.99;
    CHECK(!ls_chandb_observe(&o));
    ls_chan_t r;
    CHECK(at(o.hz, &r, 1) == 1 && abs(r.lon_e5) == 18000000);
    return true;
}

static bool p25_systems(void)
{
    ls_chan_obs_t o = observation(base, LS_CH_P25, true);
    o.have = LS_CHO_NAC;
    CHECK(ls_chandb_observe(&o));
    o.have = LS_CHO_WACN | LS_CHO_SYSID | LS_CHO_SITE;
    o.wacn = 0xbee00;
    o.sysid = 0x123;
    o.site = 11;
    o.rfss = 1;
    CHECK(!ls_chandb_observe(&o));
    ls_chan_t r;
    CHECK(at(base, &r, 1) == 1 && (r.flags & LS_CHF_P25IDS) && r.rfss == 1 && r.site == 11);
    o.have |= LS_CHO_NAC;
    o.nac = 1;
    CHECK(ls_chandb_observe(&o));
    o.wacn++;
    CHECK(ls_chandb_observe(&o));
    o.sysid++;
    CHECK(ls_chandb_observe(&o));
    CHECK(!ls_chandb_observe(&o) && ls_chandb_count() == 4);
    return true;
}

static bool id_ring(void)
{
    ls_chan_obs_t o = observation(base, LS_CH_DMR, false);
    o.have = LS_CHO_CC | LS_CHO_ID;
    o.cc = 0;
    const uint32_t reports[] = {0, 1, 2, 3, 4, 5, 1, 6, 0};
    for (unsigned i = 0; i < sizeof(reports)/sizeof(*reports); ++i) {
        o.id = reports[i];
        CHECK(ls_chandb_observe(&o) == (i == 0));
    }
    ls_chan_t r;
    const uint32_t expected[] = {0, 6, 1, 5, 4, 3};
    CHECK(at(base, &r, 1) == 1 && r.ids_seen == 8 && r.n_ids == 6);
    CHECK(!memcmp(expected, r.ids, sizeof(expected)) && (r.flags & LS_CHF_CC));
    return true;
}

static bool eviction(void)
{
    ls_chan_obs_t o = observation(base, LS_CH_NFM, false);
    for (int i = 0; i < LS_CHANDB_MAX; ++i) {
        o.hz = base + i * 2000u;
        o.unix_s = i < 4 ? 100 : 101;
        o.source = i == 1 ? LS_CHS_USER : LS_CHS_DECODER;
        CHECK(ls_chandb_observe(&o));
        if (i == 2) CHECK(!ls_chandb_observe(&o));
    }
    CHECK(ls_chandb_set_fav(base, o.mode, true));
    o.hz += 2000;
    CHECK(ls_chandb_observe(&o) && ls_chandb_count() == LS_CHANDB_MAX);
    ls_chan_t r;
    CHECK(at(base, &r, 1) == 1 && (r.flags & LS_CHF_FAV));
    CHECK(at(base + 2000, &r, 1) == 1 && (r.flags & LS_CHF_USER));
    CHECK(at(base + 4000, &r, 1) == 1 && r.hits == 2);
    CHECK(at(base + 6000, &r, 1) == 0);
    return true;
}

static bool all_protected(void)
{
    ls_chan_obs_t o = observation(base, LS_CH_DMR, false);
    o.source = LS_CHS_IMPORT;
    for (unsigned i = 0; i < LS_CHANDB_MAX; ++i) {
        o.hz = base + i * 2000;
        CHECK(ls_chandb_observe(&o));
    }
    uint32_t rev = ls_chandb_rev();
    o.hz += 2000;
    CHECK(!ls_chandb_observe(&o) && ls_chandb_rev() == rev);
    char note[128];
    const char csv[] = "freq,mode\n146.52,FM\n460,DMR";
    CHECK(ls_chandb_import_text(csv, strlen(csv), false, 0, 0, note, sizeof(note)) == 1);
    CHECK(strstr(note, "1 skipped (line 2: no channel slot)") && ls_chandb_count() == LS_CHANDB_MAX);
    ls_chan_t r;
    CHECK(at(base, &r, 1) && r.hits == 2);
    return true;
}

static bool age_on_load(void)
{
    ls_chan_obs_t o = observation(base, LS_CH_P25, false);
    uint32_t now = (uint32_t)time(NULL);
    o.unix_s = now - LS_CHANDB_MAX_AGE_S - 30;
    CHECK(ls_chandb_observe(&o));
    o.hz += 2000;
    CHECK(ls_chandb_observe(&o) && ls_chandb_set_fav(o.hz, o.mode, true));
    o.hz += 2000;
    o.source = LS_CHS_IMPORT;
    CHECK(ls_chandb_observe(&o));
    o.hz += 2000;
    o.unix_s = now - LS_CHANDB_MAX_AGE_S + 60;
    o.source = LS_CHS_DECODER;
    CHECK(ls_chandb_observe(&o));
    o.hz += 2000;
    o.unix_s = 0;
    CHECK(ls_chandb_observe(&o));
    CHECK(ls_chandb_save() && ls_chandb_load() && ls_chandb_dirty());
    ls_chan_t r;
    CHECK(ls_chandb_count() == 4 && !at(base, &r, 1));
    CHECK(at(base + 2000, &r, 1) && (r.flags & LS_CHF_FAV));
    CHECK(at(base + 4000, &r, 1) && (r.flags & LS_CHF_USER));
    CHECK(ls_chandb_save() && ls_chandb_load() && !ls_chandb_dirty());
    return true;
}

static bool save_load(void)
{
    ls_chan_obs_t o = observation(base, LS_CH_P25P2, true);
    o.have = LS_CHO_NAC | LS_CHO_ID;
    o.nac = 0;
    o.id = UINT32_MAX;
    o.rssi10 = -502;
    o.unix_s = (uint32_t)time(NULL);
    o.label = "123456789012345678901234567890";
    CHECK(ls_chandb_observe(&o) && ls_chandb_save() && !ls_chandb_dirty());
    ls_chan_t before, after;
    CHECK(at(base, &before, 1) && strlen(before.label) == 23);
    CHECK(ls_chandb_set_label(base, o.mode, "Edited"));
    CHECK(ls_chandb_forget(base, o.mode) && !ls_chandb_count());
    CHECK(ls_chandb_load() && at(base, &after, 1));
    before.seq = 0;
    CHECK(!memcmp(&before, &after, sizeof(before)) && !ls_chandb_dirty());
    CHECK(ls_chandb_save());
    o.nac = 1;
    CHECK(ls_chandb_observe(&o) && ls_chandb_count() == 2);
    CHECK(ls_chandb_set_label(base, o.mode, "Site"));
    ls_chan_t rows[2];
    CHECK(at(base, rows, 2) == 2 && !strcmp(rows[0].label, "Site") && !strcmp(rows[1].label, "Site"));
    CHECK(ls_chandb_forget(base, o.mode) && !ls_chandb_count());
    return true;
}

static bool save_retry(void)
{
    ls_chan_obs_t o = observation(base, LS_CH_NFM, false);
    CHECK(ls_chandb_observe(&o) && ls_chandb_save());
    CHECK(!ls_chandb_observe(&o));
    ls_chandb_set_path(CHANDB_TEST_PATH "/missing.bin");
    CHECK(!ls_chandb_save() && ls_chandb_dirty());
    ls_chandb_set_path(CHANDB_TEST_PATH);
    CHECK(ls_chandb_save() && !ls_chandb_dirty());
    ls_chan_t before, after;
    CHECK(at(base, &before, 1) && ls_chandb_load() && at(base, &after, 1));
    CHECK(after.hits == 2 && after.seq == 0 && after.up_s == before.up_s);
    ls_chandb_clear();
    CHECK(ls_chandb_save() && ls_chandb_load() && !ls_chandb_count());
    CHECK(remove(CHANDB_TEST_PATH) == 0 && ls_chandb_save() && !fopen(CHANDB_TEST_PATH, "rb"));
    return true;
}

static void *report_many(void *arg)
{
    const ls_chan_obs_t *o = arg;
    for (int i = 0; i < 1000; ++i) ls_chandb_observe(o);
    return NULL;
}

static bool concurrent_observations(void)
{
    pthread_t threads[4];
    ls_chan_obs_t observations[4];
    uint32_t rev = ls_chandb_rev();
    int started = 0;
    for (; started < 4; ++started) {
        observations[started] = observation(base, LS_CH_DMR, false);
        observations[started].have = LS_CHO_ID;
        observations[started].id = (uint32_t)started;
        if (pthread_create(&threads[started], NULL, report_many, &observations[started])) break;
    }
    bool saved = ls_chandb_save();
    for (int i = 0; i < started; ++i) CHECK(!pthread_join(threads[i], NULL));
    CHECK(started == 4 && saved && ls_chandb_rev() - rev == 4000);
    CHECK(ls_chandb_save() && ls_chandb_load());
    ls_chan_t r;
    CHECK(at(base, &r, 1) && r.hits == 4000 && r.ids_seen == 4 && r.n_ids == 4);
    return true;
}

static bool damaged_file(int damage)
{
    ls_chan_obs_t o = observation(base, LS_CH_NFM, false);
    CHECK(ls_chandb_observe(&o) && ls_chandb_save());
    FILE *f = fopen(CHANDB_TEST_PATH, damage == 0 ? "wb" : "r+b");
    CHECK(f);
    if (damage == 0) CHECK(fwrite("LCD", 1, 3, f) == 3);
    if (damage == 1) CHECK(fwrite("NODE", 1, 4, f) == 4);
    if (damage == 2) {
        CHECK(!fseek(f, -1, SEEK_END));
        int c = fgetc(f);
        CHECK(c != EOF && !fseek(f, -1, SEEK_END) && fputc(c ^ 1, f) != EOF);
    }
    CHECK(!fclose(f));
    CHECK(!ls_chandb_load() && !ls_chandb_count());
    f = fopen(CHANDB_TEST_PATH ".old", "rb");
    CHECK(f && !fseek(f, 0, SEEK_END));
    CHECK(ftell(f) == (damage ? (long)sizeof(ls_chan_t) + 16 : 3));
    CHECK(!fclose(f) && !fopen(CHANDB_TEST_PATH, "rb"));
    return true;
}

static bool torn_file(void) { return damaged_file(0); }
static bool foreign_magic(void) { return damaged_file(1); }
static bool corrupt_crc(void) { return damaged_file(2); }

static bool nearby(void)
{
    ls_chan_obs_t o = observation(base, LS_CH_NFM, true);
    for (int i = 0; i < 7; ++i) {
        o.hz = base + 2000u * i;
        o.mode = i == 3 ? LS_CH_DMR : LS_CH_NFM;
        o.have_pos = i != 4;
        CHECK(ls_chandb_observe(&o));
        if (i == 0) CHECK(!ls_chandb_observe(&o));
    }
    CHECK(ls_chandb_set_fav(base + 2000, LS_CH_NFM, true));
    CHECK(ls_chandb_set_hidden(base + 4000, LS_CH_NFM, true));
    ls_chan_t rows[8];
    uint32_t mask = 1u << LS_CH_NFM;
    CHECK(ls_chandb_near(true, home_lat, home_lon, 5, mask, rows, 8) == 4);
    CHECK(rows[0].hz == base + 2000 && rows[1].hz == base);
    CHECK(rows[2].hz == base + 12000 && rows[3].hz == base + 10000);
    CHECK(ls_chandb_near(true, home_lat, home_lon, 5, 0, rows, 1) == 1 && rows[0].hz == base + 2000);
    CHECK(ls_chandb_near(false, 0, 0, 5, mask, rows, 8) == 5);
    CHECK(ls_chandb_near(true, 0, 0, 0, 0, rows, 8) == 6);
    CHECK(ls_chandb_near(true, 0, 0, 5, 0, rows, 8) == 0);
    return true;
}

static bool tune_lookup(void)
{
    ls_chan_obs_t o = observation(base - 1000, LS_CH_NFM, true);
    CHECK(ls_chandb_observe(&o));
    o.hz += 2000;
    o.have_pos = false;
    CHECK(ls_chandb_observe(&o));
    o.have_pos = true;
    o.lat++;
    CHECK(ls_chandb_observe(&o));
    ls_chan_t rows[3];
    CHECK(ls_chandb_at(base, 999, false, 0, 0, 0, rows, 3) == 0);
    CHECK(ls_chandb_at(base, 1000, true, home_lat, home_lon, 5, rows, 3) == 2);
    CHECK(ls_chandb_at(base, 1000, false, 0, 0, 5, rows, 3) == 3);
    o.hz = UINT64_MAX;
    CHECK(ls_chandb_observe(&o));
    CHECK(ls_chandb_at(o.hz - 1, 2, false, 0, 0, 0, rows, 3) == 1);
    return true;
}

static int fixture(const char *name, char note[128])
{
    char path[512], data[4096];
    snprintf(path, sizeof(path), "%s/%s", CHANDB_FIXTURES, name);
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    size_t n = fread(data, 1, sizeof(data), f);
    bool ok = feof(f) && !ferror(f);
    fclose(f);
    return ok ? ls_chandb_import_text(data, n, true, home_lat, home_lon, note, 128) : -1;
}

static bool chirp_csv(void)
{
    char note[128];
    CHECK(fixture("chirp_sample.csv", note) == 9);
    CHECK(!strcmp(note, "9 channels from CHIRP, 1 skipped (line 7: bad frequency)"));
    ls_chan_t r;
    CHECK(at(453412500, &r, 1) && r.mode == LS_CH_DMR && r.source == LS_CHS_IMPORT);
    CHECK((r.flags & (LS_CHF_USER | LS_CHF_POS)) == (LS_CHF_USER | LS_CHF_POS));
    CHECK(at(145110000, &r, 1) && !strcmp(r.label, "Club, east") && r.mode == LS_CH_NFM);
    CHECK(at(444600000, &r, 1) && r.mode == LS_CH_NFM);
    CHECK(at(91700000, &r, 1) && r.mode == LS_CH_WFM);
    CHECK(at(7205000, &r, 1) && r.mode == LS_CH_LSB);
    return true;
}

static bool generic_csv(void)
{
    char note[128];
    CHECK(fixture("chandb_generic.csv", note) == 3 && strstr(note, "2 skipped (line 5: bad position)"));
    ls_chan_t r;
    CHECK(at(161975000, &r, 1) && r.mode == LS_CH_AIS);
    CHECK(!strcmp(r.label, "Harbor, \"West\"") && r.lat_e5 == 2794752 && r.lon_e5 == -8245843);
    CHECK(at(915000000, &r, 1) && r.mode == LS_CH_MESHTASTIC);
    CHECK(at(101000000, &r, 1) && r.lat_e5 == 2795000);
    const char bounded[] = "freq,mode\r\n145,unknown\r\n999,USB";
    CHECK(ls_chandb_import_text(bounded, sizeof(bounded) - 8, false, 0, 0, NULL, 0) == 1);
    CHECK(at(145000000, &r, 1) && !(r.flags & LS_CHF_POS) && r.mode == LS_CH_UNKNOWN);
    return true;
}

static bool exact_frequencies(void)
{
    ls_chandb_clear();
    char note[128];
    const char csv[] = "freq,mode\n146.5200004,FM\n146.5300005,FM\n1.2.3,FM\n.,FM\n462.5625,FM\n";
    CHECK(ls_chandb_import_text(csv, strlen(csv), false, 0, 0, note, sizeof(note)) == 3);
    CHECK(strstr(note, "2 skipped"));
    ls_chan_t r;
    CHECK(at(146520000, &r, 1) && r.hz == 146520000);
    CHECK(at(146530001, &r, 1) && r.hz == 146530001);
    CHECK(at(462562500, &r, 1) && r.hz == 462562500);
    const char hz[] = "freq_hz,mode\n851012500.4,P25\n851025000.5,P25\n";
    CHECK(ls_chandb_import_text(hz, strlen(hz), false, 0, 0, note, sizeof(note)) == 2);
    CHECK(at(851012500, &r, 1) && r.hz == 851012500);
    CHECK(at(851025001, &r, 1) && r.hz == 851025001);
    ls_chandb_clear();
    return true;
}

static bool reimport(void)
{
    char note[128];
    CHECK(fixture("chirp_sample.csv", note) == 9 && fixture("chirp_sample.csv", note) == 9);
    CHECK(fixture("chandb_generic.csv", note) == 3 && fixture("chandb_generic.csv", note) == 3);
    CHECK(ls_chandb_count() == 12);
    return true;
}

static bool export_round_trip(void)
{
    ls_chan_obs_t o = observation(base, LS_CH_P25, true);
    o.label = "Dispatch,\n\"South\"";
    o.have = LS_CHO_NAC | LS_CHO_WACN | LS_CHO_SYSID | LS_CHO_ID;
    o.unix_s = 200;
    o.sysid = 123;
    o.wacn = 456;
    CHECK(ls_chandb_observe(&o));
    o.id = UINT32_MAX;
    o.unix_s++;
    CHECK(!ls_chandb_observe(&o));
    o.nac = 1;
    CHECK(ls_chandb_observe(&o));
    o = observation(UINT64_MAX, LS_CH_DMR, false);
    o.have = LS_CHO_CC;
    CHECK(ls_chandb_observe(&o));
    o = observation(999, LS_CH_USB, false);
    CHECK(ls_chandb_observe(&o));
    char csv[1024], page[175];
    int next = 0, pages = 0;
    size_t used = 0;
    CHECK(ls_chandb_export_csv(page, 10, 0, &next) == -1 && !next);
    do {
        int start = next;
        int n = ls_chandb_export_csv(page, sizeof(page), start, &next);
        CHECK(n > 0 && (size_t)n == strlen(page) && used + n < sizeof(csv));
        CHECK(next == -1 || next > start);
        memcpy(csv + used, page, n);
        used += n;
        ++pages;
    } while (next >= 0);
    csv[used] = 0;
    const char *header = "freq_hz,mode,label,lat,lon,hits,first,last,nac,wacn,sysid,cc,ids\n";
    CHECK(pages >= 2 && !strncmp(csv, header, strlen(header)) && !strstr(csv + 1, header));
    ls_chandb_clear();
    char note[100];
    CHECK(ls_chandb_import_text(csv, used, false, 0, 0, note, sizeof(note)) == 4);
    ls_chan_t r[2];
    CHECK(at(base, r, 2) == 2 && r[0].hits == 2 && r[0].nac == 0 && r[1].nac == 1);
    CHECK(!strcmp(r[0].label, "Dispatch,\n\"South\"") && r[0].flags & LS_CHF_P25IDS);
    CHECK(r[0].wacn == 456 && r[0].sysid == 123 && r[0].lat_e5 == 2795000);
    CHECK(r[0].n_ids == 2 && r[0].ids[0] == UINT32_MAX && r[0].ids[1] == 0);
    CHECK(r[0].first_s == 200 && r[0].last_s == 201);
    CHECK(at(UINT64_MAX, r, 1) && r[0].cc == 0 && (r[0].flags & LS_CHF_CC));
    CHECK(at(999, r, 1) && r[0].mode == LS_CH_USB);
    return true;
}

static bool scanner_conversion(void)
{
    ls_chan_t rows[LS_CH_COUNT + 1] = {0};
    for (int i = 0; i < LS_CH_COUNT; ++i) {
        rows[i].mode = i;
        rows[i].hz = base + i * 1000000u;
    }
    rows[LS_CH_COUNT].mode = LS_CH_P25;
    rows[LS_CH_COUNT].hz = (uint64_t)UINT32_MAX + 1;
    strcpy(rows[LS_CH_P25].label, "County");
    rows[LS_CH_P25].flags = LS_CHF_POS;
    rows[LS_CH_P25].lat_e5 = 2795000;
    rows[LS_CH_P25].lon_e5 = -8245000;
    scan_channel_t out[LS_CH_COUNT + 1];
    CHECK(ls_chandb_to_scan(rows, LS_CH_COUNT + 1, out, LS_CH_COUNT + 1) == 7);
    const int modes[] = {0, 0, 1, 1, 1, 2, 1};
    for (int i = 0; i < 7; ++i) {
        CHECK(out[i].freq_hz == rows[i + 1].hz && out[i].mode == modes[i]);
        CHECK(out[i].flags == SCAN_FLAG_ENABLED && !out[i].zone && !out[i].rsv);
    }
    CHECK(!strcmp(out[0].name, "County") && out[0].lat_e7 == 279500000 &&
          out[0].lon_e7 == -824500000 && out[0].radius_m == 25000);
    CHECK(!strcmp(out[1].name, "P25P2 462.0000") && out[1].radius_m == 0);
    CHECK(ls_chandb_to_scan(rows, LS_CH_COUNT, out, 1) == 1);
    return true;
}

int main(void)
{
    static const struct { const char *name; bool (*run)(void); } cases[] = {
        {"merge near", merge_near}, {"distinct places and modes", distinct_places},
        {"P25 NAC and system splits", p25_systems}, {"distinct recent ID ring", id_ring},
        {"protected eviction", eviction}, {"all slots protected", all_protected},
        {"age on load", age_on_load}, {"save/load round trip", save_load},
        {"failed save and retry", save_retry}, {"concurrent observations", concurrent_observations},
        {"torn file", torn_file},
        {"foreign magic", foreign_magic}, {"damaged CRC", corrupt_crc},
        {"near sort, mask and hidden", nearby}, {"at tolerance", tune_lookup},
        {"CHIRP import", chirp_csv}, {"generic CSV import", generic_csv},
        {"exact decimal frequencies", exact_frequencies},
        {"re-import", reimport}, {"paged export round trip", export_round_trip},
        {"scanner conversion", scanner_conversion}
    };
    remove(CHANDB_TEST_PATH);
    ls_chandb_set_path(CHANDB_TEST_PATH);
    ls_chandb_init();
    int total = (int)(sizeof(cases)/sizeof(*cases)), passed = 0;
    for (int i = 0; i < total; ++i) {
        ls_chandb_clear();
        bool ok = cases[i].run();
        printf("%s %s\n", ok ? "PASS" : "FAIL", cases[i].name);
        passed += ok;
    }
    remove(CHANDB_TEST_PATH);
    remove(CHANDB_TEST_PATH ".old");
    printf("%d/%d cases pass\n", passed, total);
    return passed == total ? 0 : 1;
}
