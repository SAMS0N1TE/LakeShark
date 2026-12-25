/* WIFI ENERGY's engine on a made-up band (air24.h): what is there is named,
   what is not there is never named, and the free channel is the free one. */
#include "ls_test.h"
#include "energy.h"
#include "air24.h"

static energy_t E;
static double t;
static void run(const air24_t *a, double secs)
{
    static int bin;
    for (const double end = t + secs; t < end; t += 0.0031, bin = (bin + 1) % EN_BINS) {
        double when;
        const int v = air24_look(a, t, EN_MHZ[bin], &when);
        en_look(&E, bin, (int16_t)v, (uint32_t)(uint64_t)(when * 1e6), (uint32_t)t);
        en_tick(&E, (uint32_t)t);
    }
}
static void fresh(const uint8_t *nets, int n) { t = 1000; en_init(&E, 10); static const int8_t dbm[8] = { -50, -45, -60, -48, -70, -70, -70, -70 }; en_networks(&E, nets, dbm, n); }
static const en_source_t *is(int kind) { for (int i = 0; i < EN_LANES; i++) if (E.lane[i].used && E.lane[i].now && E.lane[i].kind == kind) return &E.lane[i]; return NULL; }
static unsigned kinds(void) { unsigned m = 0; for (int i = 0; i < EN_LANES; i++) if (E.lane[i].used) m |= 1u << E.lane[i].kind; return m; }

LS_CASE(an_empty_band_has_no_names)
{
    fresh(NULL, 0);
    const air24_t a = { .quiet = -104 };
    run(&a, 2);
    LS_EQ_INT(en_freest(&E, 11), 0);                      /* not enough yet */
    run(&a, 120);
    LS_EQ_INT((int)kinds(), 0);
    LS_CHECK(en_freest(&E, 11) > 0 && en_busy(&E, 6) < 0.01f);
    LS_CHECK(fabsf(E.band_quiet + 103) < 3);
}

LS_CASE(the_free_channel_is_found_and_wifi_is_named)
{
    static const uint8_t nets[] = { 1, 6, 6, 11 };
    fresh(nets, 4);
    const air24_t a = { .quiet = -104, .wifi = { { 1, -75, .15f }, { 6, -65, .3f }, { 11, -80, .02f } }, .ble = 8, .ble_dbm = -60 };
    run(&a, 60);
    LS_EQ_INT(en_freest(&E, 11), 11);
    ls_note("busy: 1 %.2f, 6 %.2f, 11 %.2f", en_busy(&E, 1), en_busy(&E, 6), en_busy(&E, 11));
    LS_EQ_INT((int)kinds(), 1 << EN_WIFI | 1 << EN_BLE);
    LS_CHECK(is(EN_BLE) && is(EN_WIFI));
    int wifi = 0;
    for (int i = 0; i < EN_LANES; i++) if (E.lane[i].used && E.lane[i].kind == EN_WIFI) wifi++;
    LS_EQ_INT(wifi, 3);
}

LS_CASE(an_oven_is_named_by_the_mains)
{
    static const uint8_t nets[] = { 1, 6, 11 };
    for (int hz = 50; hz <= 60; hz += 10) {
        fresh(nets, 3);
        air24_t a = { .quiet = -104, .wifi = { { 1, -75, .15f }, { 6, -50, .3f }, { 11, -70, .1f } }, .ble = 5, .ble_dbm = -65 };
        run(&a, 40);
        LS_CHECK(!is(EN_OVEN));
        a.oven_hz = hz; a.oven_dbm = -45; a.oven_from = 2436; a.oven_to = 2473;
        const double on = t;
        while (!is(EN_OVEN) && t < on + 30) run(&a, 1);
        const en_source_t *o = is(EN_OVEN);
        LS_CHECK(o && o->hz == hz);
        if (o) ls_note("%d Hz: named %.0f s after it went on, %.0f to %.0f MHz, free now: %d", hz, t - on, o->lo_mhz, o->hi_mhz, en_freest(&E, 11));
        run(&a, 25);
        LS_EQ_INT(en_freest(&E, 11), 1);
        a.oven_hz = 0;
        run(&a, 30);
        LS_CHECK(!is(EN_OVEN));
    }
}

LS_CASE(a_signal_that_never_stops)
{
    fresh(NULL, 0);
    const air24_t a = { .quiet = -104, .still_dbm = -62, .still_lo = 2430, .still_hi = 2440 };
    run(&a, 60);
    const en_source_t *c = is(EN_CONSTANT);
    LS_CHECK(c && c->lo_mhz >= 2430 && c->hi_mhz <= 2440);
    LS_EQ_INT((int)kinds(), 1 << EN_CONSTANT);
    LS_CHECK(en_freest(&E, 11) != 6 && en_busy(&E, 6) > 0.9f);
}

LS_CASE(hoppers_and_strangers)
{
    fresh(NULL, 0);
    air24_t a = { .quiet = -104, .hop_dbm = -60, .hop_duty = .6f };
    run(&a, 90);
    LS_EQ_INT((int)kinds(), 1 << EN_HOPPER);
    fresh(NULL, 0);
    a = (air24_t){ .quiet = -104, .burst_dbm = -70, .burst_mhz = 2467, .burst_duty = .2f };
    run(&a, 90);
    const en_source_t *u = is(EN_UNKNOWN);
    LS_CHECK(u && u->lo_mhz >= 2464 && u->hi_mhz <= 2470);
    LS_EQ_INT((int)kinds(), 1 << EN_UNKNOWN);
}

LS_CASE(busy_wifi_is_never_an_oven)
{
    static const uint8_t nets[] = { 1, 6, 9, 11 };
    fresh(nets, 4);
    for (int k = 0; k < 20; k++) {
        const air24_t a = { .quiet = -104, .wifi = { { 1, -65, .05f * (float)k }, { 6, -58, .5f }, { 9, -70, .3f }, { 11, -55, 1 - .05f * (float)k } }, .ble = k, .ble_dbm = -55, .hop_dbm = -50, .hop_duty = .03f * (float)k };
        run(&a, 15);
        LS_CHECK_MSG(!(kinds() & ~(1u << EN_WIFI | 1u << EN_BLE | 1u << EN_HOPPER)), "step %d: %x", k, kinds());
    }
}
