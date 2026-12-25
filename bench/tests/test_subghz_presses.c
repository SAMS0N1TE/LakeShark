/* SUB-GHZ's comparison of presses, on made-up remotes: 24-bit fixed codes and 66-bit hopping ones (32 bits new with
   every press, 34 that stay), edges off by up to 32 us, half of the captures cut into at both ends. */
#include "ls_test.h"
#include "subghz_presses.h"
#include "lap_bits.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int32_t pulse[16][1024], work[REC_WATCH_EDGES];
static rec_watch_event_t ev[16];
static int n;                                   /* captures so far */
static uint64_t ms;

static int pulses(uint32_t id, int32_t *out)
{
    memcpy(out, pulse[id - 1], ev[id - 1].edges * sizeof(*out));
    return ev[id - 1].edges;
}
static void clear(void) { n = 0; ms = 60000; memset(ev, 0, sizeof(ev)); }
static void put(int us)
{
    rec_watch_event_t *e = &ev[n];
    if (e->edges >= 1024) return;
    const int off = rand() % 65 - 32;
    pulse[n][e->edges++] = us < 0 ? us - off : us + off;
}
/* A press done: filed `wait` ms after the last one, held for `held` ms. */
static void press(int held, int wait, bool cut)
{
    rec_watch_event_t *e = &ev[n];
    if (cut) {
        const int front = 1 + rand() % 40, tail = rand() % 30;
        memmove(pulse[n], pulse[n] + front, (e->edges - front - tail) * sizeof(int32_t));
        e->edges = (uint16_t)(e->edges - front - tail);
        if (pulse[n][0] < 0) { memmove(pulse[n], pulse[n] + 1, (--e->edges) * sizeof(int32_t)); }
    }
    ms += (uint64_t)wait;
    e->id = (uint32_t)n + 1; e->frequency = 433920000; e->count = 1 + (uint32_t)held / 100;
    e->first_boot = e->last_boot = 77; e->first_ms = ms; e->last_ms = ms += (uint64_t)held;
    e->order = (uint64_t)n + 1;
    n++;
}
static void fixed24(uint32_t code, int t)
{
    for (int k = 0; k < 6; k++) {
        for (int i = 23; i >= 0; i--) { const int one = code >> i & 1; put(t * (one ? 3 : 1)); put(-t * (one ? 1 : 3)); }
        put(t); put(-31 * t);
    }
}
static uint32_t r32(void) { return (uint32_t)rand() << 17 ^ (uint32_t)rand() << 8 ^ (uint32_t)rand(); }
static void hopping(uint32_t serial, int t)
{
    const uint32_t hop = r32();
    for (int k = 0; k < 4; k++) {
        for (int i = 0; i < 23; i++) put(i & 1 ? -t : t);
        put(-10 * t);
        for (int i = 0; i < 66; i++) {
            const int one = i < 32 ? hop >> i & 1 : i < 64 ? serial >> (i - 32) & 1 : 1;
            put(t * (one ? 1 : 2)); put(-t * (one ? 2 : 1));
        }
        pulse[n][ev[n].edges - 1] = -40 * t;
    }
}
static press_set_t set;
static press_verdict_t look(int slot)
{
    subghz_presses(&set, ev, n, slot, pulses, work);
    char line[80];
    subghz_presses_why(&set, line, sizeof(line));
    LS_CHECK(line[0] && strlen(line) <= 60 && subghz_presses_word(&set)[0]);
    return set.verdict;
}

LS_CASE(one_press_and_the_same_code_later)
{
    srand(1);
    clear(); fixed24(0x5A3C96, 350); press(2500, 0, false);
    LS_CHECK(look(0) == PRESS_ONE); LS_CHECK(set.cols == 25 && set.codes == 1 && !set.changes);
    ev[0].last_ms += 600000;
    LS_CHECK(look(0) == PRESS_FIXED);
    ev[0].last_ms = ev[0].first_ms; ev[0].last_boot = 5;            /* again after a restart */
    LS_CHECK(look(0) == PRESS_FIXED);
}
LS_CASE(four_buttons_of_one_remote)
{
    srand(2);
    clear();
    static const uint32_t KEY[4] = { 1, 2, 4, 8 };
    for (int i = 0; i < 4; i++) { fixed24(0x5A3C90 | KEY[i], 350); press(300, 4000, false); }
    LS_CHECK(look(2) == PRESS_FEW);
    LS_CHECK(set.codes == 4 && set.changes == 4 && set.first == 20 && set.last == 23 && set.stays == 21);
}
LS_CASE(a_hopping_remote)
{
    srand(3);
    int right = 0, wrong = 0, stays = 0, moved = 0;
    for (int k = 0; k < 500; k++) {
        clear();
        const uint32_t serial = r32();
        for (int i = 0; i < 4; i++) { hopping(serial, 360 + rand() % 60); press(300, 3000, k & 1); }
        const press_verdict_t v = look(rand() % n);
        right += v == PRESS_ROLLING;
        wrong += v == PRESS_FIXED || v == PRESS_FEW;
        stays += set.stays;
        for (int i = 0; i < set.shown; i++) moved += set.code[i].at != set.code[0].at;
    }
    printf("[hopping] 500 remotes, 4 presses each: rolling %d, called fixed %d, bits that stay %.1f (34 do), misplaced %d\n", right, wrong, stays / 500.0, moved);
    LS_CHECK(right >= 490); LS_CHECK(!wrong); LS_CHECK(!moved);
    /* two presses are not enough to say it, and one that comes back is not one */
    clear(); hopping(9, 400); press(300, 0, false); hopping(9, 400); press(300, 3000, false);
    LS_CHECK(look(0) == PRESS_DIFFERENT); LS_CHECK(set.codes == 2);
    hopping(9, 400); press(300, 3000, false);
    LS_CHECK(look(0) == PRESS_ROLLING);
    ev[0].last_ms = ms + 1000;
    LS_CHECK(look(0) == PRESS_DIFFERENT);
}
/* A long code that never changes, with bit `bad` read wrong in every frame of the burst; -1: none. */
static void fixed66(uint32_t a, uint32_t b, int t, int bad)
{
    for (int k = 0; k < 4; k++) {
        for (int i = 0; i < 66; i++) {
            const int one = (int)((i < 32 ? a >> i : i < 64 ? b >> (i - 32) : 1) & 1) ^ (i == bad);
            put(t * (one ? 1 : 2)); put(-t * (one ? 2 : 1));
        }
        pulse[n][ev[n].edges - 1] = -40 * t;
    }
}
LS_CASE(fixed_codes_damaged_by_noise)
{
    srand(7);
    int v[2][6] = { { 0 } };
    for (int k = 0; k < 1000; k++) {
        /* The catalogue keeps one entry for the clean code; each damaged press is one more. */
        clear();
        const bool is_long = k & 1;
        const uint32_t a = r32(), b = r32();
        const int damaged = 1 + rand() % 5, clean = rand() % 2;
        for (int i = 0; i < damaged + clean; i++) {
            const int bad = i < damaged ? rand() % (is_long ? 65 : 24) : -1;
            if (is_long) fixed66(a, b, 360 + rand() % 60, bad);
            else fixed24((a & 0xFFFFFF) ^ (bad < 0 ? 0 : 1u << bad), 350);
            press(300, 15000, k & 2);
        }
        v[is_long][look(rand() % n)]++;
    }
    static const char *const KIND[2] = { "24 bits", "66 bits" };
    for (int i = 0; i < 2; i++)
        printf("[fixed, one bit wrong in up to 5 presses] %s, 500: rolling %d, a few bits %d, one press %d, different %d\n",
               KIND[i], v[i][PRESS_ROLLING], v[i][PRESS_FEW], v[i][PRESS_ONE], v[i][PRESS_DIFFERENT]);
    LS_CHECK(!v[0][PRESS_ROLLING] && !v[1][PRESS_ROLLING]);
    LS_CHECK(v[1][PRESS_DIFFERENT] < 5);
    /* clean ones come as one entry, whatever their length */
    clear(); fixed66(1, 2, 400, -1); press(300, 0, false); ev[0].last_ms += 3600000; ev[0].count = 9;
    LS_CHECK(look(0) == PRESS_FIXED);
}
LS_CASE(neighbours_with_the_same_make)
{
    srand(4);
    int rolling = 0, few = 0;
    for (int k = 0; k < 500; k++) {
        clear();
        for (int i = 0; i < 4; i++) { fixed24(r32() & 0xFFFFFF, 350); press(300, 60000, false); }
        const press_verdict_t v = look(0);
        rolling += v == PRESS_ROLLING; few += v == PRESS_FEW;
    }
    printf("[neighbours] 500 times four short codes: called rolling %d, called one sender %d\n", rolling, few);
    LS_CHECK(!rolling); LS_CHECK(few < 5);
}
LS_CASE(two_hopping_remotes_of_one_kind)
{
    srand(8);
    int right = 0, rolling = 0, lost = 0, kept = 0, near = 0;
    for (int k = 0; k < 1000; k++) {
        clear();
        const uint32_t a = r32(), b = r32();
        for (int i = 0; i < 6; i++) { hopping(i & 1 ? b : a, 360 + rand() % 60); press(300, 3000, k & 1); }
        rolling += look(5) == PRESS_ROLLING;
        for (int i = 0; i < set.shown; i++) kept += !(set.code[i].id & 1) ? 0 : 1;      /* ids 1, 3, 5 are the other one's */
        right += set.others == 3;
        lost += set.others > 3;
        clear();                /* numbers next to each other: nothing here can tell them apart from two buttons */
        for (int i = 0; i < 4; i++) { hopping(i & 1 ? a ^ 1 : a, 360 + rand() % 60); press(300, 3000, false); }
        look(3); near += set.others;
    }
    printf("[two remotes] 1000 pairs, 3 presses each: parted right %d, rolling said of the opened one %d, own press lost %d, foreign kept %d of 3000; next numbers parted %d\n", right, rolling, lost, kept, near);
    LS_CHECK(right >= 970); LS_CHECK(rolling >= 970); LS_CHECK(lost < 5); LS_CHECK(!near);
}
LS_CASE(a_sensor_whose_reading_moves_stays_one)
{
    srand(9);
    int parted = 0;
    for (int k = 0; k < 1000; k++) {
        clear();
        const uint32_t id = r32();
        for (int i = 0; i < 4; i++) {       /* 16 bits of number, 24 of readings of which the low ones move, 8 fixed, a checksum */
            fixed66((id & 0xFFFF) | (0x5A0 + (uint32_t)rand() % 32) << 16, (0x3C0 + (uint32_t)rand() % 16) | 0x2B00000u | (r32() & 0xFF) << 12, 400, -1);
            press(300, 60000, false);
        }
        look(0); parted += set.others != 0;
    }
    printf("[sensor] 1000 with moving readings: taken for several senders %d\n", parted);
    LS_CHECK(parted < 10);
}
LS_CASE(other_senders_stay_out)
{
    srand(5);
    clear();
    fixed24(0x5A3C96, 350); press(300, 0, false);
    hopping(7, 400); press(300, 5000, false);
    fixed24(0x5A3C96, 700); press(300, 5000, false);                /* twice as slow */
    LS_CHECK(look(0) == PRESS_ONE); LS_CHECK(set.codes == 1);
    for (int i = 0; i < 40; i++) put(20 + rand() % 4000), put(-20 - rand() % 4000);
    press(0, 1000, false);
    LS_CHECK(look(3) == PRESS_NOTHING);
    subghz_presses(&set, ev, n, -1, pulses, work); LS_CHECK(set.verdict == PRESS_NOTHING && !set.shown);
}
LS_CASE(bits_that_begin_late)
{
    srand(6);
    int right = 0;
    for (int k = 0; k < 2000; k++) {
        uint8_t a[66], b[66];
        for (int i = 0; i < 66; i++) { a[i] = rand() >> 5 & 1; b[i] = i < 32 ? rand() >> 5 & 1 : a[i]; }
        const int late = rand() % 13;
        int alike, over;
        right += lap_bits_lay(a, 66, b + late, 66 - late, 12, &alike, &over) == late && alike <= over;
    }
    printf("[late] 2000 presses missing up to 12 of their first bits: laid right %d\n", right);
    LS_CHECK(right >= 1980);
    uint8_t tally[4] = { 0 };
    static const uint8_t X[3] = { 1, 0, 1 }, Y[3] = { 1, 1, 1 };
    lap_bits_add(tally, 4, X, 3, 0); lap_bits_add(tally, 4, Y, 3, 2);
    LS_CHECK(tally[0] == LAP_BITS_ONE && tally[1] == LAP_BITS_ZERO && tally[2] == LAP_BITS_ONE && tally[3] == LAP_BITS_ONE);
}
