#include "ls_test.h"
#include "dwatch.h"
#include <math.h>
#include <stdio.h>
#include <string.h>
/* LakeShark's bench/tests/test_drone_watch.c, the cases about the evidence
 * engine: the radio worker, HackRF, settings and seen-log cases belong to
 * LakeShark's own worker, which the node replaces with node_dwatch.c. The
 * chip survey case becomes dw_link. Same rows, same verdicts. */
static dw_entry_t entries[DW_ENTRIES];
static size_t snapshot(void) { return dw_snapshot(entries, DW_ENTRIES); }
static unsigned notices, approaches;
static void notice(const dw_entry_t *e, bool approaching, void *ctx)
{
    LS_CHECK(e->id && ctx == &notices);
    notices++;
    approaches += approaching;
}
static unsigned hop_ch;
static void reset(void)
{
    dw_reset();
    hop_ch = 0;
    notices = approaches = 0;
    dw_notice_hook(notice, &notices);
}
static void quiet(float *row, size_t n) { for(size_t i = 0; i < n; i++) row[i] = -110; }
static void hopper(unsigned events, bool fixed, int64_t cadence)
{
    float r[71];
    quiet(r, 71); dw_spectrum(DW_HOPPER900, r, 71, 860000000, 930000000, 1000000);
    for(unsigned i = 0; i < events; i++) {
        const int64_t t = 1100000 + i * cadence;
        quiet(r, 71); dw_spectrum(DW_HOPPER900, r, 71, 860000000, 930000000, t - 1000);
        r[fixed ? 30 : (i * 7) % 60] = -55;
        dw_spectrum(DW_HOPPER900, r, 71, 860000000, 930000000, t);
    }
}
/* One ELRS 2.4 hop: the next of the 80 channels, as a real link moves. */
static void hop24(float dbm, int64_t us) { dw_activity(DW_ELRS24, 2400400000u + (hop_ch++ % 80) * 1000000u, dbm, us); }

LS_CASE(hopper_requires_bursts_cadence_and_many_channels)
{
    reset(); hopper(12, true, 20000); LS_EQ_INT(snapshot(), 0);
    reset(); hopper(12, false, 20000); LS_EQ_INT(snapshot(), 1);
    LS_EQ_INT(entries[0].source, DW_HOPPER900); LS_EQ_INT(entries[0].confidence, DW_POSSIBLE);
    reset();
    float r[71];
    quiet(r, 71); dw_spectrum(DW_HOPPER900, r, 71, 860000000, 930000000, 1000000);
    r[20] = -50;
    for(unsigned i = 0; i < 30; i++) dw_spectrum(DW_HOPPER900, r, 71, 860000000, 930000000, 1100000 + i * 20000);
    LS_EQ_INT(snapshot(), 0);   /* one steady LoRa node */
    reset();
    int64_t t = 1100000;
    quiet(r, 71); dw_spectrum(DW_HOPPER900, r, 71, 860000000, 930000000, 1000000);
    for(unsigned i = 0; i < 20; i++) {
        quiet(r, 71); dw_spectrum(DW_HOPPER900, r, 71, 860000000, 930000000, t - 1000);
        r[i * 3 % 65] = -50; dw_spectrum(DW_HOPPER900, r, 71, 860000000, 930000000, t);
        t += i % 2 ? 10000 : 90000;
    }
    LS_EQ_INT(snapshot(), 0);   /* no steady cadence */
}
static void wide(unsigned start, unsigned width, int64_t cadence)
{
    float r[84];
    quiet(r, 84); dw_spectrum(DW_WIDE24, r, 84, 2400000000u, 2483500000u, 1000000);
    for(unsigned k = 0; k < 12; k++) {
        const int64_t t = 1100000 + k * cadence;
        quiet(r, 84); dw_spectrum(DW_WIDE24, r, 84, 2400000000u, 2483500000u, t - 1000);
        for(unsigned i = start; i < start + width; i++) r[i] = -60;
        dw_spectrum(DW_WIDE24, r, 84, 2400000000u, 2483500000u, t);
    }
}
LS_CASE(wifi_beacons_and_occupied_wifi_channels_do_not_warn)
{
    reset(); wide(2, 22, 102400); LS_EQ_INT(snapshot(), 0);
    reset(); wide(28, 22, 102400); LS_EQ_INT(snapshot(), 0);
    reset(); wide(53, 22, 102400); LS_EQ_INT(snapshot(), 0);
    reset(); wide(8, 15, 23000); LS_EQ_INT(snapshot(), 0);
}
LS_CASE(repeated_digital_wide_bursts_warn_as_possible_only)
{
    reset(); wide(48, 18, 33000); LS_EQ_INT(snapshot(), 1);
    LS_EQ_INT(entries[0].source, DW_WIDE24); LS_EQ_INT(entries[0].confidence, DW_POSSIBLE);
    reset(); wide(48, 3, 33000); LS_EQ_INT(snapshot(), 0);
}
LS_CASE(elrs24_single_channel_or_weak_hits_never_make_a_link)
{
    reset();
    for(unsigned i = 0; i < 20; i++) dw_activity(DW_ELRS24, 2412400000u, -60, 1000000 + i * 10000);
    LS_EQ_INT(snapshot(), 0);
    reset();
    for(unsigned i = 0; i < 10; i++) hop24(-95, 1000000 + i * 10000);
    LS_EQ_INT(snapshot(), 0);
    reset();
    for(unsigned i = 0; i < 3; i++) hop24(-70, 1000000 + i * 10000);
    LS_EQ_INT(snapshot(), 1); LS_EQ_INT(entries[0].confidence, DW_POSSIBLE);
    for(unsigned i = 0; i < 3; i++) hop24(-70, 1100000 + i * 10000);
    LS_EQ_INT(snapshot(), 1); LS_EQ_INT(entries[0].confidence, DW_LIKELY);
}
LS_CASE(elrs24_activity_and_disabled_source)
{
    reset();
    for(unsigned i = 0; i < 3; i++) hop24(-66, 1000000 + i * 1000);
    LS_EQ_INT(snapshot(), 1);
    const uint64_t id = entries[0].id;
    hop24(-60, 2000000);
    LS_EQ_INT(snapshot(), 1); LS_CHECK(entries[0].id == id && entries[0].peak_dbm == -60);
    LS_CHECK(entries[0].confidence != DW_CONFIRMED);
    dw_source_enable(DW_ELRS24, false);
    hop24(-60, 3000000); LS_EQ_INT(snapshot(), 1);
    dw_activity(DW_ELRS24, 2300000000u, -60, 3000000); LS_EQ_INT(snapshot(), 1);
}
LS_CASE(trend_history_rate_and_alert_cooldown)
{
    reset();
    for(unsigned i = 0; i < 45; i++) hop24(-100 + (int)i, 1000000 + (int64_t)i * 1000000);
    LS_EQ_INT(snapshot(), 1);
    LS_CHECK(entries[0].db_per_10s > 9 && entries[0].db_per_10s < 11);
    LS_EQ_INT(entries[0].trend, DW_APPROACHING); LS_EQ_INT(entries[0].history_count, DW_HISTORY);
    LS_EQ_INT(notices, 2); LS_EQ_INT(approaches, 1);
    LS_CHECK(entries[0].hits_per_second >= 1 && entries[0].hits_per_second <= 2);
    for(unsigned i = 0; i < 20; i++) hop24(-60 - (int)i, 50000000 + (int64_t)i * 1000000);
    LS_EQ_INT(snapshot(), 1); LS_EQ_INT(entries[0].trend, DW_RECEDING);
    LS_EQ_INT(notices, 2);
}
LS_CASE(alerts_off_say_nothing)
{
    reset(); dw_alerts(false);
    for(unsigned i = 0; i < 3; i++) hop24(-60, 1000000 + i * 1000);
    LS_EQ_INT(snapshot(), 1); LS_EQ_INT(notices, 0);
    dw_alerts(true); hop24(-60, 2000000); LS_EQ_INT(notices, 1);
}
LS_CASE(link_windows_count_only_hopping_verdicts)
{
    reset();
    lr_link_result_t r = {.kind = LR_LINK_FIXED, .confidence = 80};
    dw_link(&r, 915, 913100000, 4, 10000000); LS_EQ_INT(snapshot(), 0);
    r = (lr_link_result_t){.kind = LR_LINK_HOPPING, .type = LR_LINK_ELRS_CAD, .rate_hz = 100, .confidence = 86,
                           .channels = 5, .hits = 18};
    dw_link(&r, 915, 913100000, 4, 10500000);
    LS_EQ_INT(snapshot(), 1); LS_EQ_INT(entries[0].confidence, DW_LIKELY);
    LS_CHECK(entries[0].link_rate_hz == 100 && entries[0].link_score == 86 && entries[0].channel_hits == 4);
    LS_CHECK(!entries[0].level && entries[0].band_mhz == 915);
    r.type = LR_LINK_CROSSFIRE_BURST; r.confidence = 72; r.rate_hz = 150;
    dw_link(&r, 915, 905000000, 2, 11000000);
    LS_EQ_INT(snapshot(), 1); LS_EQ_INT(entries[0].confidence, DW_POSSIBLE);
    LS_EQ_STR(entries[0].channel, "Crossfire-like");
    LS_EQ_INT(notices, 1);
    r.type = LR_LINK_ELRS_BURST; r.rate_hz = 1000;
    dw_link(&r, 868, 866000000, 3, 11500000);
    LS_EQ_INT(snapshot(), 2);
}
LS_CASE(remote_id_is_confirmed_and_keeps_its_id)
{
    reset();
    dw_rid(0x1234, -52, "AIRCRAFT-123", 1000000);
    LS_EQ_INT(snapshot(), 1); LS_EQ_INT(entries[0].source, DW_RID); LS_EQ_INT(entries[0].confidence, DW_CONFIRMED);
    LS_EQ_STR(entries[0].identity, "AIRCRAFT-123"); LS_CHECK(entries[0].centre_hz == 0);
    const uint64_t id = entries[0].id;
    dw_rid(0x1234, -50, "AIRCRAFT-123", 2000000);
    LS_EQ_INT(notices, 1); LS_CHECK(snapshot() == 1 && entries[0].id == id);
    dw_rid(0, -50, "X", 3000000); LS_EQ_INT(snapshot(), 1);
}
LS_CASE(table_bound_and_expiry)
{
    reset();
    for(unsigned i = 0; i < 100; i++) dw_rid(i + 1, -60, "A", 1000000 + i * 1000);
    LS_EQ_INT(snapshot(), DW_ENTRIES);
    const uint32_t g = dw_generation();
    dw_expire(1000000 + 99 * 1000 + 59000000); LS_EQ_INT(snapshot(), DW_ENTRIES);
    dw_expire(70000000); LS_EQ_INT(snapshot(), 0); LS_CHECK(dw_generation() != g);
}
LS_CASE(rssi_fallback_requires_repeated_narrow_hops_and_stays_possible)
{
    reset();
    float r[84];
    quiet(r, 84); dw_spectrum(DW_ELRS24, r, 84, 2400000000u, 2483500000u, 1000000);
    for(unsigned i = 0; i < 12; i++) {
        const int64_t t = 1100000 + i * 20000;
        quiet(r, 84); dw_spectrum(DW_ELRS24, r, 84, 2400000000u, 2483500000u, t - 1000);
        r[i * 6] = -55; dw_spectrum(DW_ELRS24, r, 84, 2400000000u, 2483500000u, t);
    }
    LS_EQ_INT(snapshot(), 1); LS_EQ_INT(entries[0].confidence, DW_POSSIBLE);
    LS_EQ_STR(entries[0].channel, "RSSI fallback");
}
LS_CASE(out_of_band_rows_and_bad_levels_are_ignored)
{
    reset();
    float r[71];
    quiet(r, 71);
    dw_spectrum(DW_HOPPER900, r, 71, 850000000, 930000000, 1000000);
    r[3] = NAN;
    for(unsigned i = 0; i < 20; i++) dw_spectrum(DW_HOPPER900, r, 71, 860000000, 930000000, 1100000 + i * 20000);
    dw_spectrum(DW_RID, r, 71, 860000000, 930000000, 3000000);
    LS_EQ_INT(snapshot(), 0);
}
