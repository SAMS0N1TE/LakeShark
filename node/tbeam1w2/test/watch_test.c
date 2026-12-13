#include "watch_core.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static const uint8_t tag[6] = {0xf2, 0x10, 0x20, 0x30, 0x40, 0x50};
static const uint8_t tile[] = {3, 3, 0xed, 0xfe};
static const uint8_t dult_away[] = {5, 0x16, 0xb2, 0xfc, 0, 0};
static const uint8_t dult_near[] = {5, 0x16, 0xb2, 0xfc, 0, 1};

static nc_match_t ble(const uint8_t *ad, size_t n) { return nc_ble(tag, true, ad, n, NULL, 0); }

static unsigned replay(watch_core_t *w, const uint8_t *ad, size_t n, uint32_t t,
                       const watch_place_t *p, watch_row_t *r)
{
    return watch_note(w, ble(ad, n), tag, WATCH_BLE, 1, t < 600 ? -82 : -46, t, p, r);
}

static void signatures(void)
{
    const uint8_t local[] = {0x02, 0, 0, 0, 0, 0}, axon[] = {0, 0x25, 0xdf, 0, 0, 0};
    const uint8_t flock[] = {0xb4, 0x1e, 0x52, 0, 0, 0};
    nc_match_t m = nc_wifi(local, "flock-00aB23");
    assert(nc_category(m.id) == NC_FLOCK && m.hint);
    assert(!nc_wifi(local, "Flock-Q0AB23").id);
    assert(!nc_wifi(local, "Flock-######").id);
    assert(nc_category(nc_wifi(flock, "hidden").id) == NC_FLOCK);
    assert(nc_category(nc_wifi(axon, "other").id) == NC_POLICE);
    assert(!nc_ble(axon, true, NULL, 0, NULL, 0).id);
    assert(nc_category(nc_ble(axon, false, NULL, 0, NULL, 0).id) == NC_POLICE);
    const uint8_t pwn[] = {0xde, 0xad, 0xbe, 0xef, 0xde, 0xad};
    assert(nc_category(nc_wifi(pwn, "other").id) == NC_HACKTOOL);
    const uint8_t bodycam[] = {8, 9, 'b','O','d','y','C','a','m'};
    m = ble(bodycam, sizeof(bodycam));
    assert(nc_category(m.id) == NC_POLICE && m.hint);
    const uint8_t truncated[] = {8, 9,'b','o','d','y','c','a','m', 4, 0xff, 0x4c};
    assert(!ble(truncated, sizeof(truncated)).id);
    const uint8_t skimmer[] = {6, 9, 'H','C','-','0','5'};
    m = ble(skimmer, sizeof(skimmer));
    assert(nc_category(m.id) == NC_SKIMMER && m.hint);
    assert(ble(tile, sizeof(tile)).id == NC_TILE);
    const uint8_t samsung[] = {3, 0xff, 0x75, 0, 9, 9, 'S','m','a','r','t','T','a','g'};
    m = ble(samsung, sizeof(samsung));
    assert(m.id == NC_SMARTTAG && !m.hint);
    const uint8_t phone[] = {4, 0xff, 0x4c, 0, 0x10};
    assert(ble(phone, sizeof(phone)).id == NC_APPLE);
    const uint8_t broken_findmy[] = {5, 0xff, 0x4c, 0, 0x12, 0x19};
    assert(ble(broken_findmy, sizeof(broken_findmy)).id == NC_APPLE);
    uint8_t apple[31] = {30, 0xff, 0x4c, 0, 0x12, 25};
    m = ble(apple, sizeof(apple));
    assert(m.id == NC_FINDMY && m.owner == NC_SEPARATED);
    apple[6] = 4;
    assert(ble(apple, sizeof(apple)).owner == NC_NEAR);
    uint8_t google[25] = {24, 0x16, 0xaa, 0xfe, 0x41};
    m = ble(google, sizeof(google));
    assert(m.id == NC_FINDHUB && m.owner == NC_SEPARATED);
    google[4] = 0x40;
    assert(ble(google, sizeof(google)).owner == NC_NEAR);
    const uint8_t rid[] = {6, 0x16, 0xfa, 0xff, 0x0d, 0, 0};
    m = ble(rid, sizeof(rid));
    assert(m.id == NC_RID && m.hint);
    puts("Classifier fixture: Flock, Axon, Bodycam, skimmer, Pwnagotchi, trackers, Apple, Remote ID, malformed AD");
}

static void tracker_with_gps(void)
{
    watch_core_t w = {0};
    watch_row_t r;
    const watch_place_t a = {41000000, -81000000}, b = {41001300, -81000000}, c = {41002600, -81000000};
    assert(!replay(&w, dult_away, sizeof(dult_away), 0, &a, &r));
    assert(!replay(&w, dult_away, sizeof(dult_away), 100, &a, &r)); /* stationary */
    assert(!replay(&w, dult_away, sizeof(dult_away), 200, &b, &r));
    assert(!replay(&w, dult_away, sizeof(dult_away), 400, &a, &r)); /* same place again */
    assert(!replay(&w, dult_away, sizeof(dult_away), 599, &c, &r));
    assert(replay(&w, dult_away, sizeof(dult_away), 600, &c, &r) == WATCH_FOLLOW);
    assert(r.first == 0 && r.last == 600 && r.count == 6 && r.best == -46);
    assert(r.placed && r.place.lat == c.lat && r.place.lon == c.lon);
    assert(!replay(&w, dult_away, sizeof(dult_away), 601, &c, &r));
    puts("Replay: third distinct GPS place and 600 s produced one TRACKER FOLLOWS alert");
}

static void tracker_without_gps(void)
{
    watch_core_t w = {0};
    watch_row_t r;
    for(uint32_t t = 0; t < 900; t += 60)
        assert(!replay(&w, tile, sizeof(tile), t, NULL, &r));
    assert(!replay(&w, tile, sizeof(tile), 899, NULL, &r));
    assert(replay(&w, tile, sizeof(tile), 900, NULL, &r) == WATCH_FOLLOW);
    assert(!r.placed && r.first == 0 && r.last == 900);
    assert(!replay(&w, tile, sizeof(tile), 901, NULL, &r));
    memset(&w, 0, sizeof(w));
    for(uint32_t t = 0; t <= 900; t += 60)
        assert(!replay(&w, dult_near, sizeof(dult_near), t, NULL, &r));
    assert(!replay(&w, dult_away, sizeof(dult_away), 901, NULL, &r));
    assert(!replay(&w, dult_away, sizeof(dult_away), 1210, NULL, &r));
    const watch_place_t a = {41000000, -81000000};
    for(uint32_t t = 1300; t <= 2400; t += 110) {
        assert(!replay(&w, dult_away, sizeof(dult_away), t, &a, &r));
        assert(!replay(&w, dult_away, sizeof(dult_away), t + 1, NULL, &r));
    }
    watch_break_presence(&w);
    assert(!replay(&w, dult_away, sizeof(dult_away), 2500, NULL, &r));
    puts("Replay: 900 s without GPS alerted once; owner-near, gaps and intermittent fix stayed below threshold");
}

static void immediate_and_repeat(void)
{
    watch_core_t w = {0};
    watch_row_t r;
    const watch_place_t a = {41000000, -81000000}, b = {41001300, -81000000};
    const nc_match_t flock = nc_wifi(tag, "Flock-ABCDEF");
    assert(watch_note(&w, flock, tag, WATCH_WIFI, 0, -61, 1, &a, &r) == WATCH_FLOCK && r.hint);
    assert(!watch_note(&w, flock, tag, WATCH_WIFI, 0, -40, 2, &a, &r));
    const uint8_t axon[] = {3, 0xff, 0x4d, 3};
    assert(replay(&w, axon, sizeof(axon), 2, &a, &r) == WATCH_POLICE && !r.hint);
    const nc_match_t vehicle = nc_wifi(tag, "OBDII");
    assert(!watch_note(&w, vehicle, tag, WATCH_WIFI, 0, -55, 3, &a, &r));
    assert(!watch_note(&w, vehicle, tag, WATCH_WIFI, 0, -52, 4, &a, &r));
    assert(watch_note(&w, vehicle, tag, WATCH_WIFI, 0, -61, 5, &b, &r) == WATCH_REPEAT);
    assert(r.first == 3 && r.last == 5 && r.count == 3 && r.best == -52);
    puts("Replay: immediate Flock and police findings; repeated vehicle kept identity and best RSSI");
}

int main(void)
{
    signatures();
    tracker_with_gps();
    tracker_without_gps();
    immediate_and_repeat();
    return 0;
}
