/* DETECTOR's NOW and TRY (app-sdk/apps/detector/det_try.c): the reason given
   for a thing agrees with what the engine did with it, on many made-up rules
   and sightings; thresholds tried on what was seen; the kept values' file. */
#include "ls_test.h"
#include "det.h"
#include "det_try.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static det_t *d;
static det_things_t *m;
static uint8_t deliver(det_t *x, det_event_t *e, uint8_t sinks) { (void)x; (void)e; return sinks; }
static void fresh(const char *json)
{
    if (!d) { d = malloc(sizeof(*d)); m = malloc(sizeof(*m)); }
    memset(d, 0, sizeof(*d));
    memset(m, 0, sizeof(*m));
    d->deliver = deliver;
    det_init(d);
    if (json) LS_CHECK_MSG(det_parse(d, json, strlen(json)), "%s", d->error);
}
static uint32_t rnd(uint32_t n) { static uint32_t x = 2463534242u; x ^= x << 13; x ^= x >> 17; x ^= x << 5; return x % n; }
static bool some(void) { return rnd(3) == 0; }

static det_rule_t a_rule(unsigned source)
{
    det_rule_t r;
    memset(&r, 0, sizeof(r));
    strcpy(r.id, "made-up");
    r.enabled = true;
    r.sources = (uint16_t)source;
    r.sinks = DET_BANNER;
    if (source == DET_ADSB) {
        r.air_mask = (uint8_t)(1 + rnd(127));
        r.air_squawks = 2; r.air_squawk[0] = 7700; r.air_squawk[1] = 1200;
        r.air_calls = 1; strcpy(r.air_call[0], "TE");
        r.air_icaos = 1; r.air_icao_lo[0] = 0x100; r.air_icao_hi[0] = 0x104;
        r.air_cats = (uint16_t)(1 + rnd(255));
        r.air_km = (uint16_t)(1 + rnd(30));
        r.air_alt_below_ft = (int32_t)rnd(20000);
    } else if (source & (DET_SIGNALS)) {
        r.sig_mask = (uint8_t)(rnd(64) & rnd(64));
        r.num_key = (uint8_t)(1 + rnd(3));
        r.nums = 2; r.num[0] = 3; r.num[1] = 5;
        r.words = 2; strcpy(r.word[0], "FIRE"); strcpy(r.word[1], "TEST");
        r.khz_lo = 433000; r.khz_hi = 434000;
        r.events = (uint8_t)(1 + rnd(3));
    } else {
        if (some()) r.categories = (uint8_t)(1 + rnd(31));
        if (some()) r.bands = (uint8_t)(1 + rnd(3));
        if (some()) { r.has_min_rssi = true; r.min_rssi_dbm = (int8_t)-(int)(40 + rnd(60)); }
        if (some()) r.min_hits_per_min = rnd(6);
        if (some()) r.sections = (uint8_t)(1 + rnd(7));
        if (some()) { r.has_validated = true; r.validated = rnd(2); }
    }
    return r;
}
LS_CASE(try_reason_agrees_with_the_engine)
{
    int fired = 0, held = 0;
    for (int k = 0; k < 60000; k++) {
        const unsigned source = 1u << rnd(12);
        fresh(NULL);
        d->sources = DET_SOURCES;
        d->sinks = 127;
        d->n_rules = 1;
        d->rules[0] = a_rule(source);
        const det_thing_t *t;
        const int64_t now = 5000000;
        if (source == DET_ADSB) {
            det_air_t a = {.icao = 0x100 + rnd(8), .emergency = (uint8_t)(rnd(4) == 0), .category = (int8_t)((int)rnd(9) - 1),
                           .squawk = (uint16_t[]){0, 1200, 7700, 4321}[rnd(4)], .altitude_ft = rnd(4) ? (int32_t)rnd(20000) : INT32_MIN,
                           .distance_x10_km = rnd(4) ? (uint16_t)rnd(400) : DET_NO_DISTANCE};
            strcpy(a.callsign, rnd(2) ? "TEST1" : "");
            t = det_things_air(m, &a, now);
            det_air(d, &a, now);
        } else if (source & DET_SIGNALS) {
            det_signal_t g;
            memset(&g, 0, sizeof(g));
            g.source = (uint16_t)source;
            g.kind = source == DET_MESH_PEER ? (uint8_t)rnd(2) : 0;
            g.flag = (uint8_t)rnd(2);
            g.a = source & (DET_REC | DET_CATCH) ? 432500000u + rnd(2000000) : rnd(8);
            g.b = rnd(8);
            strcpy(g.text, rnd(2) ? "a test page" : "nothing");
            t = det_things_signal(m, d, &g, now);
            det_signal(d, &g, now);
            LS_CHECK(source != DET_POCSAG || !t->u.sig.text[0]);        /* the page itself is not kept */
        } else {
            det_obs_t o = {.entity = 9, .source = (uint16_t)source, .category = (uint8_t[]){0, 1, 2, 3, 4, 255}[rnd(6)],
                           .section = (uint8_t[]){0, 1, 2, 255}[rnd(4)], .rssi = (int8_t)-(int)(40 + rnd(60)), .validated = rnd(2),
                           .band = rnd(2) ? 868 : 915, .hits_per_min = rnd(6)};
            if (source == DET_DRONE_WATCH) o.category = DET_CAT_DRONE;
            t = det_things_obs(m, &o, now);
            if (source == DET_DRONE_WATCH) det_drone_watch(d, &o, now); else det_observe(d, &o, now);
        }
        const bool did = d->history_n && (d->history[0].rules & 1);
        const uint32_t why = det_why(d, 0, t);
        uint32_t near;
        const int which = det_nearest(d, t, &near);
        LS_CHECK_MSG(did == !why, "case %d source %s: engine %d, why %x", k, det_source_name(source), did, (unsigned)why);
        if (did) { LS_EQ_INT(which, 0); LS_EQ_INT((int)near, 0); LS_CHECK(det_wait_s(d, 0, t, now) == d->rules[0].cooldown_s); fired++; }
        else {
            char w[80];
            det_why_text(d, 0, t, why, k & 1, w, sizeof(w));
            LS_CHECK(w[0]);
            det_why_brief(d, 0, t, why, k & 1, w, sizeof(w));
            LS_CHECK_MSG(w[0] && strlen(w) < 26, "%s", w);
            if (d->history_n) LS_CHECK(which >= DET_RULES);             /* a built-in rule took it */
            held++;
        }
        if (did == !!why) return;
    }
    LS_CHECK_MSG(fired > 9000 && held > 9000, "%d took, %d did not", fired, held);
}
static det_obs_t ble(uint64_t who, int cat, int sect, int dbm)
{
    return (det_obs_t){.entity = who, .source = DET_BLE, .category = (uint8_t)cat, .section = (uint8_t)sect, .rssi = (int8_t)dbm};
}
LS_CASE(try_names_the_nearest_rule_and_the_wait)
{
    char w[80];
    uint32_t why;
    fresh(NULL);
    det_obs_t o = ble(1, DET_CAT_TRACKER, 1, -60);
    det_thing_t *t = det_things_obs(m, &o, 1000000);
    int r = det_nearest(d, t, &why);
    LS_EQ_STR(d->rules[r].id, "with-you-trackers");
    det_why_text(d, (unsigned)r, t, why, false, w, sizeof(w));
    LS_EQ_STR(w, "wants WITH YOU, is NEW");
    o = ble(2, DET_CAT_BODYCAM, 1, -60);                /* taken, by a rule that is off */
    t = det_things_obs(m, &o, 2000000);
    r = det_nearest(d, t, &why);
    LS_EQ_STR(d->rules[r].id, "bodycam-example");
    LS_CHECK(!why && !d->rules[r].enabled);
    o = ble(3, DET_CAT_CAMERA, 1, -60);
    t = det_things_obs(m, &o, 3000000);
    det_observe(d, &o, 3000000);
    r = det_nearest(d, t, &why);
    LS_EQ_STR(d->rules[r].id, "cameras");
    LS_EQ_INT((int)det_wait_s(d, (unsigned)r, t, 13000000), 110);       /* the rule's own window, 120 s */
    det_air_t a = {.icao = 5, .category = -1, .squawk = 1200, .altitude_ft = 3500, .distance_x10_km = 240};
    t = det_things_air(m, &a, 4000000);
    for (unsigned i = 0; i < d->n_rules; i++) {
        if (!strcmp(d->rules[i].id, "air-nearby")) { det_why_text(d, i, t, det_why(d, i, t), false, w, sizeof(w)); LS_EQ_STR(w, "wants 6.2 mi, is 15"); }
        if (!strcmp(d->rules[i].id, "air-low")) { det_why_text(d, i, t, det_why(d, i, t), false, w, sizeof(w)); LS_EQ_STR(w, "wants under 1500 ft, is 3500"); }
    }
    uint8_t order[DET_THINGS];
    LS_EQ_INT(det_things_order(m, order), 4);
    LS_EQ_INT(m->t[order[0]].source, DET_ADSB);
    for (int i = 0; i < 100; i++) { o = ble(100 + (unsigned)i, 0, 1, -50); det_things_obs(m, &o, 5000000 + i); }
    LS_EQ_INT(det_things_order(m, order), DET_THINGS);
    LS_EQ_INT((int)m->t[order[0]].entity, 199);
}
LS_CASE(try_a_level_on_what_was_seen_and_keep_it)
{
    fresh(NULL);
    static det_tuned_t k;
    det_tuned_start(&k, d);
    unsigned cam = 0, low = 0;
    while (strcmp(d->rules[cam].id, "cameras")) cam++;
    while (strcmp(d->rules[low].id, "air-low")) low++;
    for (int i = 0; i < 6; i++) { det_obs_t o = ble((unsigned)i + 1, DET_CAT_CAMERA, 1, -90 + i * 10); det_things_obs(m, &o, i); o.rssi = -99; det_things_obs(m, &o, i); }
    det_obs_t o = ble(9, DET_CAT_TRACKER, 0, -50);
    det_things_obs(m, &o, 9);
    int all;
    LS_EQ_INT(det_tune_get(&d->rules[cam]), DET_ANY_DBM);
    LS_EQ_INT(det_try(d, cam, DET_ANY_DBM, m, &all), 6);
    LS_EQ_INT(det_try(d, cam, -70, m, &all), 4);        /* by the strongest each was */
    LS_EQ_INT(all, 6);
    LS_CHECK(!d->rules[cam].has_min_rssi);              /* only tried */
    det_tuned_keep(&k, d, cam, -70);
    det_tuned_keep(&k, d, low, 3000);
    char file[DET_TUNED_BYTES];
    const size_t n = det_tuned_write(&k, d, file, sizeof(file));
    LS_EQ_STR(file, "cameras -70\nair-low 3000\n");
    fresh(NULL);                                        /* the next start: rules.json again, then the file */
    det_tuned_start(&k, d);
    LS_EQ_INT(det_tuned_read(&k, d, file, n), 2);
    LS_CHECK(d->rules[cam].has_min_rssi && d->rules[cam].min_rssi_dbm == -70 && d->rules[low].air_alt_below_ft == 3000);
    det_tuned_drop(&k, d, cam);
    LS_CHECK(!d->rules[cam].has_min_rssi && !k.on[cam]);
    LS_EQ_INT((int)det_tuned_write(&k, d, file, sizeof(file)), 13);
    static const char bad[] = "cameras\ncameras 5\nnobody -70\nair-low x\nremote-id -60 \nair-low 99999999999999999999\ncameras -64\r\n";
    LS_EQ_INT(det_tuned_read(&k, d, bad, sizeof(bad) - 1), 1);
    LS_CHECK(d->rules[cam].min_rssi_dbm == -64);
}
