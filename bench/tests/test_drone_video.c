/* The search for digital video links (components/apps/tui/ls_drone_video.c) in a made-up 2.4 GHz band.
 *
 *     test_drone_video                a short check of each case
 *     test_drone_video table N        found and false alarms against level, N turns or trials a line */
#include "../../components/apps/tui/ls_drone_video.c"
#include "../../app-sdk/lib/lap_drone.h"
#include "../fixtures/ofdm_scene.h"
#include <assert.h>

int64_t esp_timer_get_time(void) { return 0; }
void ls_drone_watch_video24(unsigned key, uint64_t hz, float db, const char *channel, int64_t us)
{ (void)key; (void)hz; (void)db; (void)channel; (void)us; }
const char *ls_tr(const char *s) { return s; }

#define LOOK_US 7000
static ls_dv_search_t S;
static int16_t iq[2 * 16384];
static bool folded;

/* Turns until the search is sure, 0 when it never is. */
static int hunt(const air_sender_t *s, int n, int turns, ls_dv_contact_t *what)
{
    int64_t now = 1000000;
    for (int t = 1; t <= turns; t++) {
        ls_dv_turn(&S, now);
        for (unsigned step = 0; !ls_dv_over(&S, now); now += LOOK_US) {
            const lap_c6_look_t l = { .pairs = 16380, .step = step % S.plan.steps, .rate_hz = S.plan.rate_hz,
                                      .center_hz = S.plan.centre_hz + step % S.plan.steps * S.plan.step_hz };
            const unsigned serial = S.serial;
            air_scene(s, n, l.center_hz / 1e6, l.rate_hz, folded, 16380, iq);
            const ls_dv_contact_t *c = ls_dv_look(&S, iq, &l, now);
            if (c) { *what = *c; return t; }
            step = S.serial == serial ? step + 1 : 0;
        }
        now += LS_DV_REST_US;
    }
    return 0;
}
static int trial(air_kind_t kind, double mhz, double db, double duty, int turns, ls_dv_contact_t *c)
{
    const air_sender_t s = { kind, mhz, db, duty };
    memset(&S, 0, sizeof(S));
    return hunt(&s, 1, turns, c);
}

/* What a home has: three networks, headphones, a phone, a Zigbee lamp, the oven. */
static const air_sender_t HOME[] = {
    { AIR_AX, 2412, 0, .5 }, { AIR_WIFI, 2437, 0, .5 }, { AIR_WIFI40, 2452, -3, .3 }, { AIR_BARKER, 2462, 0, .1 },
    { AIR_CCK, 2437, -3, .1 }, { AIR_BT, 0, 0, .4 }, { AIR_BLE, 0, -5, .2 }, { AIR_ZIGBEE, 2425, 0, .2 },
    { AIR_OVEN, 2455, 0, .5 }, { AIR_TONE, 2475, 0, 1 },
};
#define HOME_N ((int)(sizeof(HOME) / sizeof(HOME[0])))
static int home(double db, air_sender_t *out)
{
    for (int i = 0; i < HOME_N; i++) { out[i] = HOME[i]; out[i].db += db; }
    return HOME_N;
}

static void table(int n, int from, int to)
{
    static const struct { air_kind_t kind; const char *name; double duty, half; } L[] = {
        { AIR_LINK10, "10 MHz link", .8, 5 }, { AIR_LINK20, "20 MHz link", .8, 10 }, { AIR_BURSTS, "9 symbol bursts", .3, 5 } };
    ls_dv_contact_t c;
    for (int k = from; k < 3 && k < to; k++) for (int db = -12; db <= 21; db += db < 0 ? 3 : 7) {
        int hits = 0, turns = 0, right = 0;
        for (int i = 0; i < n; i++) {
            const double mhz = 2400 + L[k].half + air_rand() * (83.5 - 2 * L[k].half);
            const int t = trial(L[k].kind, mhz, db, L[k].duty, 6, &c);
            hits += t > 0; turns += t;
            right += t && fabs(c.mhz - mhz) < 1 && ls_dv_channel_mhz(c.width) == (int)(2 * L[k].half);
        }
        printf("%-16s %4d dB  found %3d of %3d within 6 turns, %.1f turns, place and width right %d\n", L[k].name, db, hits, n,
               hits ? (double)turns / hits : 0., right);
        fflush(stdout);
    }
    for (int k = 3; k < 5 && k < to; k++) for (int db = 0; k >= from && db <= 30; db += 10) {
        air_sender_t s[HOME_N + 1];
        int m = home(db, s);
        if (k == 4) s[m++] = (air_sender_t){ AIR_LINK10, 2420, 6, .8 };
        memset(&S, 0, sizeof(S));
        int alarms = 0;
        for (int i = 0; i < n; i++) {
            if (k == 4) memset(&S, 0, sizeof(S));
            if (hunt(s, m, k == 4 ? 6 : 1, &c)) alarms++;
        }
        printf(k == 4 ? "10 MHz link, 6 dB, in a home at %d dB: found %d of %d\n" : "home %2d dB: %d alarms in %d turns", db, alarms, n);
        if (k == 3) printf(", %u looks, %u stood out, %u visits borne out\n", S.looks, S.candidates, S.visits);
        fflush(stdout);
    }
}

int main(int argc, char **argv)
{
    if (argc > 2 && !strcmp(argv[1], "table")) {
        if (argc > 4) air_seed ^= (uint64_t)atoi(argv[4]) * 0x9E3779B97F4A7C15ull;
        const int k = argc > 3 ? atoi(argv[3]) : -1;
        table(atoi(argv[2]), k < 0 ? 0 : k, k < 0 ? 5 : k + 1);
        return 0;
    }
    ls_dv_contact_t c;
    /* Every kind of link, at the band's edges and between two steps of the sweep. */
    assert(trial(AIR_LINK10, 2405, 3, .8, 4, &c) && fabs(c.mhz - 2405) < 1 && ls_dv_channel_mhz(c.width) == 10 && c.turns >= 2 && !c.sync);
    assert(trial(AIR_LINK10, 2414, 3, .8, 4, &c) && fabs(c.mhz - 2414) < 1 && ls_dv_channel_mhz(c.width) == 10);
    assert(trial(AIR_LINK10, 2478, 3, .8, 4, &c) && fabs(c.mhz - 2478) < 1);
    assert(trial(AIR_LINK20, 2449.5, 6, .8, 4, &c) && fabs(c.mhz - 2449.5) < 1 && ls_dv_channel_mhz(c.width) == 20);
    assert(trial(AIR_BURSTS, 2429.5, 13, .5, 4, &c) && fabs(c.mhz - 2429.5) < 1 && c.sync);
    /* Outside the band there are cells with the same symbols: heard as they are, and folded in. */
    assert(!trial(AIR_LINK10, 2489, 13, 1, 3, &c));
    folded = true;
    assert(!trial(AIR_LINK10, 2500, 13, 1, 3, &c));
    assert(!trial(AIR_LINK20, 2506, 13, 1, 3, &c));
    folded = false;
    /* Everything else, all at once. */
    air_sender_t s[HOME_N];
    memset(&S, 0, sizeof(S));
    assert(!hunt(s, home(15, s), 3, &c));
    assert(S.looks > 300);
    /* It is probable, never more, and says why. */
    ls_dv_contact_t *k = keep(&S, &(lap_ofdm_say_t){ .mhz = 2440, .width = 9 }, 9, 0);
    assert(k->turns == 1 && keep(&S, &(lap_ofdm_say_t){ .mhz = 2440.4f, .width = 9 }, 9, 10000) == k && k->turns == 1);
    assert(lap_drone_group(LAP_DRONE_VIDEO24, true, true) == LAP_DRONE_PROBABLE);
    puts("test_drone_video: OK");
    return 0;
}
