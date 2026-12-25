/* WIFI SURVEY's rooms: levels, before and after, which access point serves
   what. The names and addresses are made up. */
#include "ls_test.h"
#include "rooms.h"
#include <string.h>

static const uint8_t A[6] = {2, 0xaa, 0, 0, 0, 1}, B[6] = {2, 0xaa, 0, 0, 0, 2}, C[6] = {2, 0xaa, 0, 0, 0, 3};
static rooms_t r;

static int measure(const char *name, int room, int a, int b)
{
    static uint32_t now = 1000;
    if (room < 0) room = rooms_add(&r, name);
    rooms_begin(&r, room, now);
    for (int i = 0; i < 9; i++) {
        if (a) rooms_sample(&r, rooms_ap(&r, A, 6, true), a + (i % 3) - 1);
        if (b) rooms_sample(&r, rooms_ap(&r, B, 11, true), b + (i % 3) - 1);
        if (rooms_tick(&r, now += 1000, true)) return -100;
    }
    return rooms_tick(&r, now += 3000, true) ? room : -1;
}
LS_CASE(rooms_say_who_serves_them_and_which_is_worst)
{
    rooms_clear(&r, "TEST-Harbor");
    LS_EQ_INT(measure("KITCHEN", -1, -52, -71), 0);
    LS_EQ_INT(measure("GARAGE", -1, -84, -79), 1);
    LS_EQ_INT(measure("HALL", -1, -40, 0), 2);
    LS_EQ_INT(r.k.room[0].dbm[0], -52);
    LS_EQ_INT(r.k.room[2].dbm[1], ROOMS_NONE);
    LS_EQ_INT(rooms_worst(&r), 1);
    LS_EQ_INT(rooms_served(&r, 0), 2);
    LS_EQ_INT(rooms_served(&r, 1), 1);
    LS_EQ_INT(rooms_change(&r.k.room[1]), ROOMS_NONE);
    LS_EQ_INT(measure(NULL, 1, -84, -66), 1);               /* the second one was moved */
    LS_EQ_INT(rooms_change(&r.k.room[1]), 13);
    LS_EQ_INT(measure("CELLAR", -1, 0, 0), 3);              /* other networks heard, this one not */
    LS_EQ_INT(rooms_best(r.k.room[3].dbm), -1);
    LS_EQ_INT(rooms_worst(&r), 3);
}
LS_CASE(rooms_call_a_change_inside_the_scatter_the_same)
{
    static const struct { int wide, d; bool same; } T[] = {{1, 1, true}, {1, 4, false}, {4, 4, true}, {4, 9, false}, {4, -4, true}, {4, -9, false}};
    for (unsigned k = 0; k < sizeof(T) / sizeof(*T); k++) {
        rooms_clear(&r, "TEST-Harbor");
        rooms_add(&r, "HALL");
        rooms_ap(&r, A, 6, true);
        for (int pass = 0; pass < 2; pass++) {
            rooms_begin(&r, 0, 0);
            for (int i = 0; i < 40; i++) rooms_sample(&r, 0, -60 + pass * T[k].d + (i % 2 ? T[k].wide : -T[k].wide));
            LS_CHECK(rooms_tick(&r, 13000, true));
        }
        LS_EQ_INT(rooms_change(&r.k.room[0]), T[k].d);
        LS_CHECK_MSG(rooms_same(&r.k.room[0]) == T[k].same, "case %u", k);
    }
    rooms_begin(&r, 0, 0);                              /* two scans only: taken to scatter by 5 dB */
    rooms_sample(&r, 0, -57); rooms_sample(&r, 0, -57);
    LS_CHECK(rooms_tick(&r, 13000, true));
    LS_EQ_INT(r.k.room[0].spread[0], 5);
}
LS_CASE(rooms_wait_for_the_radio_and_can_be_left)
{
    rooms_clear(&r, "TEST-Harbor");
    rooms_begin(&r, rooms_add(&r, "HALL"), 0);
    LS_CHECK(!rooms_tick(&r, 60000, false));            /* nothing at all heard is no result */
    rooms_stop(&r);
    LS_EQ_INT(r.k.nrooms, 0);
    LS_EQ_INT(measure("HALL", -1, -50, 0), 0);
    rooms_begin(&r, 0, 0);
    rooms_sample(&r, 0, -90);
    LS_EQ_INT(rooms_level(&r, 0), -90);
    LS_CHECK(!rooms_remove(&r, 0));
    rooms_stop(&r);                                     /* measured before: it keeps what it had */
    LS_EQ_INT(r.k.nrooms, 1);
    LS_EQ_INT(r.k.room[0].dbm[0], -50);
    LS_CHECK(rooms_remove(&r, 0));
}
LS_CASE(rooms_know_an_access_point_by_scan_or_by_beacon)
{
    rooms_clear(&r, "TEST-Harbor");
    LS_EQ_INT(rooms_ap(&r, NULL, 6, false), -1);
    LS_EQ_INT(rooms_ap(&r, NULL, 6, true), 0);
    LS_EQ_INT(rooms_ap(&r, A, 6, true), 0);                 /* the beacon gives it its address */
    LS_EQ_INT(rooms_ap(&r, NULL, 6, true), 0);
    LS_EQ_INT(rooms_ap(&r, B, 6, true), 1);
    LS_EQ_INT(rooms_ap(&r, NULL, 6, true), -1);             /* a scan cannot tell the two apart */
    LS_EQ_INT(rooms_ap(&r, A, 1, true), 0);                 /* it changed its channel */
    for (int i = 0; i < 9; i++) { uint8_t m[6]; memcpy(m, C, 6); m[4] = (uint8_t)(i + 1); (void)rooms_ap(&r, m, 40, true); }
    LS_EQ_INT(r.k.naps, ROOMS_AP);
}
LS_CASE(rooms_names_and_what_is_kept)
{
    rooms_clear(&r, "TEST-Harbor");
    LS_EQ_INT(rooms_add(&r, "BEDROOM"), 0);
    rooms_add(&r, "BEDROOM"); rooms_add(&r, "BEDROOM");
    LS_CHECK(!strcmp(r.k.room[2].name, "BEDROOM 3"));
    while (rooms_add(&r, "LIVING ROOM UPSTAIRS") >= 0) {}
    LS_EQ_INT(r.k.nrooms, ROOMS_N);
    rooms_kept_t k = r.k;
    LS_CHECK(rooms_unpack(&r, &k, sizeof(k)));
    LS_EQ_INT(r.k.nrooms, ROOMS_N);
    k.nrooms = 99;
    LS_CHECK(!rooms_unpack(&r, &k, sizeof(k)));
    LS_EQ_INT(r.k.nrooms, 0);
    LS_CHECK(!rooms_unpack(&r, &k, 5));
}
