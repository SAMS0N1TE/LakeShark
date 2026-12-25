/* BUGHUNT's kept places (app-sdk/apps/bughunt/bh_place.c) on made-up sweeps:
   the same room again says nothing is new, a bug, a tag and a camera put into
   it are named, and the ordinary spread between two sweeps is no difference. */
#include "ls_test.h"
#include "bh_core.h"
#include "bh_place.h"
#include <stdio.h>
#include <string.h>

static bh_t H;
static bh_find_t F[BH_MAX_FIND];
static bhp_t P;
static uint32_t rs = 77;
static int rnd(int n) { rs = rs * 1103515245u + 12345u; return (int)((rs >> 16) % (uint32_t)n); }

static int bug_khz, bug_dbm, room_gain;             /* an extra carrier; how the walk went, dB */
static int level(uint32_t khz, uint32_t t)
{
    if (bug_khz && khz == (uint32_t)bug_khz) return bug_dbm * 10 + rnd(20);
    if (khz == 915250) return -600 + room_gain * 10 + rnd(20);         /* the room's own: a meter that is always on */
    if (khz == 433920 && t % 30000 < 700) return -700 + room_gain * 10 + rnd(20);       /* and a sensor every 30 s */
    return -1100 + rnd(60) - 30;
}
static const uint8_t AP[6] = {0x02, 0xAA, 0, 0, 0, 1}, AP2[6] = {0x10, 0xBB, 0, 0, 0, 2}, HIK[6] = {0x44, 0x19, 0xB6, 1, 2, 3},
                     PHONE[6] = {0x5A, 1, 2, 3, 4, 5};
static size_t airtag(uint8_t *ad)
{
    size_t n = 0;
    ad[n++] = 0x1E; ad[n++] = 0xFF; ad[n++] = 0x4C; ad[n++] = 0; ad[n++] = 0x12; ad[n++] = 0x19; ad[n++] = 0x10;
    for (int i = 0; i < 22; i++) ad[n++] = (uint8_t)(0x40 + i);
    ad[n++] = 1; ad[n++] = 0;
    return n;
}
static void frame(const uint8_t *ta, bool beacon, int rssi, uint32_t t)
{
    uint8_t f[64] = {0};
    f[0] = beacon ? 0x80 : 0x08;
    f[1] = beacon ? 0 : 1;
    memset(f + 4, beacon ? 0xFF : 2, 6);
    memcpy(f + 10, ta, 6);
    memcpy(f + 16, ta, 6);
    if (beacon) { f[32] = 0x64; f[34] = 1; }
    bh_wifi_frame(&H, f, beacon ? 36 : 32, 200, rssi, t);
}
/* A four minute sweep; tags: how many AirTags away from their owners; tile, camera: there or not. */
static int sweep(int tags, bool tile, bool camera, uint8_t first)
{
    uint64_t hz[64];
    uint8_t ad[40];
    static const uint8_t tile_ad[] = {3, 3, 0xED, 0xFE};
    const size_t an = airtag(ad);
    bh_init(&H, BH_ROOM | BH_FINE, BH_REG_US, false, 240000, 0);
    uint32_t t = 0, last = 0;
    while (t < 240000)
        for (int c = 0; c < bh_chunks(&H, 64) && t < 240000; c++) {
            const int n = bh_chunk(&H, c, 64, hz);
            for (int i = 0; i < n; i++, t += 40) {
                bh_rf_sample(&H, hz[i], level((uint32_t)(hz[i] / 1000), t), t);
                H.sweep_ms = 3000;
                if (t - last < 1000) continue;
                last = t;
                bh_tick(&H, t);
                frame(AP, true, -50 + room_gain, t); frame(AP2, true, -62 + room_gain, t); frame(PHONE, false, -60, t);
                if (camera) frame(HIK, false, -48, t);
                for (int k = 0; k < tags; k++) { const uint8_t a[6] = {(uint8_t)(first + k), 2, 3, 4, 5, 0xC6}; bh_ble_advert(&H, a, 1, 3, -60, ad, an, t); }
                if (tile) { const uint8_t a[6] = {9, 8, 7, 6, 5, 0xD4}; bh_ble_advert(&H, a, 1, 0, -65, tile_ad, sizeof(tile_ad), t); }
            }
        }
    bh_tick(&H, t);
    return bhp_new_steps(P.sweeps ? &P : NULL, &H, F, bh_findings(&H, t, F, BH_MAX_FIND), BH_MAX_FIND);
}
static int tally(int n, int want, int *which)
{
    int c = 0, by;
    for (int i = 0; i < n; i++) if (bhp_verdict(&P, &H, &F[i], &by) == want) { c++; if (which) *which = i; }
    return c;
}
static void show(int n)
{
    static const char *const V[] = {"?", "same", "louder", "more", "new"};
    for (int i = 0; i < n; i++) { int by; const int v = bhp_verdict(&P, &H, &F[i], &by); ls_note("  %-6s %3d %s | %s", V[v], by, F[i].title, F[i].detail); }
}

LS_CASE(place_same_room_again_is_nothing_new)
{
    memset(&P, 0, sizeof(P));
    bug_khz = room_gain = 0;
    int n = sweep(1, true, false, 20), by;
    LS_CHECK(n >= 3);
    for (int i = 0; i < n; i++) LS_EQ_INT(bhp_verdict(&P, &H, &F[i], &by), BHP_UNKNOWN);    /* nothing kept yet */
    bhp_keep(&P, &H, "TEST ROOM", 1000);
    LS_CHECK(bhp_valid(&P, sizeof(P)) && P.sweeps == 1 && P.nstep == H.nstep && !bhp_valid(&P, 10));
    /* another day: the tag has another address, the walk was 6 dB closer */
    room_gain = 6;
    n = sweep(1, true, false, 90);
    show(n);
    LS_EQ_INT(tally(n, BHP_SAME, NULL), n);
    LS_EQ_INT(bhp_like(&P, &H), 100);
}
LS_CASE(place_names_what_was_added)
{
    int k = 0, by;
    memset(&P, 0, sizeof(P));
    bug_khz = room_gain = 0;
    sweep(1, true, false, 20);
    bhp_keep(&P, &H, "TEST ROOM", 1000);
    bug_khz = 420250;                                   /* an audio bug, */
    bug_dbm = -55;
    int n = sweep(2, true, true, 90);                   /* a second tag and a camera */
    show(n);
    LS_EQ_INT(tally(n, BHP_NEW, NULL), 2);
    LS_EQ_INT(tally(n, BHP_MORE, &k), 2);               /* which of the two tags it is, nobody can say */
    LS_EQ_INT(bhp_verdict(&P, &H, &F[k], &by), BHP_MORE);
    LS_EQ_INT(by, 1);
    /* kept along, it belongs to the place; put 25 dB closer it is louder, not new */
    bhp_keep(&P, &H, NULL, 2000);
    LS_CHECK(P.sweeps == 2 && !strcmp(P.name, "TEST ROOM"));
    n = sweep(2, true, true, 40);
    LS_EQ_INT(tally(n, BHP_SAME, NULL), n);
    bug_dbm = -30;
    n = sweep(2, true, true, 40);
    LS_CHECK(tally(n, BHP_LOUDER, &k) >= 1);
    for (int i = 0; i < n; i++) if (F[i].khz == 420250) LS_EQ_INT(bhp_verdict(&P, &H, &F[i], &by), BHP_LOUDER);
    LS_EQ_INT(tally(n, BHP_NEW, NULL), 0);
}
LS_CASE(place_adds_a_weak_new_signal_the_verdicts_leave_out)
{
    memset(&P, 0, sizeof(P));
    bug_khz = room_gain = 0;
    sweep(0, false, false, 0);
    bhp_keep(&P, &H, "TEST ROOM", 0);
    bug_khz = 921750;                                   /* in a band whose verdict goes to the meter */
    bug_dbm = -80;
    const int n = sweep(0, false, false, 0);
    show(n);
    { const int s = bh_step_of(&H, 921750000ull); ls_note("step %d visits %d floor %d peak %d ref %d kept top %d", s, s < 0 ? 0 : H.step[s].visits, s < 0 ? 0 : H.step[s].floor, s < 0 ? 0 : H.step[s].peak, H.ref, bhp_step_top(&P, 921750)); }
    int k = -1;
    LS_EQ_INT(tally(n, BHP_NEW, &k), 1);
    if (k >= 0) { LS_EQ_INT(F[k].kind, BH_F_NEW); LS_EQ_INT(F[k].khz, 921750); }
}
LS_CASE(place_somewhere_else_is_not_taken_for_it)
{
    memset(&P, 0, sizeof(P));
    sweep(0, false, false, 0);
    bhp_keep(&P, &H, "TEST ROOM", 0);
    bh_init(&H, BH_ROOM, BH_REG_US, false, 240000, 0);
    LS_EQ_INT(bhp_like(&P, &H), 0);
    frame(AP, true, -50, 1000);
    LS_EQ_INT(bhp_like(&P, &H), 0);                     /* one known network is not enough */
    /* a phone's made-up address is not kept */
    for (int i = 0; i < P.naddr; i++) LS_CHECK(memcmp(P.addr[i].a, PHONE, 6) != 0);
}
