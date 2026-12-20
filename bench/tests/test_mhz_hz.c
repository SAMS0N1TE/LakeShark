/* LS_TEST_SOURCES: (header only: components/apps/tui/ls_mhz.h)
 *
 * MHz to Hz for the fm.freq and p25.freq actions, whose argument is a float.
 * A typed 851.0125 has to tune 851 012 500 Hz, and a frequency that went out
 * as MHz and comes back in has to land on the same Hz it left from. */

#include "ls_test.h"

#include "ls_mhz.h"

#include <stdint.h>

/* What the actions did before: a float product, then a double product of
   the float argument. Kept here to show what the cases below guard. */
static uint32_t float_product(float mhz) { return (uint32_t)(mhz * 1e6f + 0.5f); }
static uint32_t double_product(float mhz) { return (uint32_t)((double)mhz * 1e6 + 0.5); }

LS_CASE(a_typed_channel_tunes_to_the_hz_it_names)
{
    static const struct { float mhz; uint32_t hz; } T[] = {
        { 851.0125f, 851012500u },     /* 800 MHz trunking  */
        { 935.0125f, 935012500u },     /* 900 MHz trunking  */
        { 154.785f,  154785000u },     /* VHF conventional  */
        { 462.5625f, 462562500u },     /* UHF, 12.5k raster */
        { 769.40625f, 769406250u },    /* 700 MHz, 6.25k    */
        { 162.55f,   162550000u },     /* NOAA weather      */
        { 24.0f,     24000000u },      /* the tuner floor   */
        { 1766.0f,   1766000000u },    /* and its ceiling   */
    };
    for (unsigned i = 0; i < sizeof(T) / sizeof(T[0]); i++)
        LS_CHECK_MSG(ls_mhz_to_hz(T[i].mhz) == T[i].hz, "%.6f MHz -> %u Hz, want %u",
                     (double)T[i].mhz, (unsigned)ls_mhz_to_hz(T[i].mhz), (unsigned)T[i].hz);

    /* Neither product gets there. */
    LS_CHECK(float_product(851.0125f) != 851012500u);
    LS_CHECK(double_product(851.0125f) != 851012500u);
    LS_CHECK(double_product(935.0125f) != 935012500u);
}

static unsigned round_trip_misses(uint32_t lo, uint32_t hi, uint32_t step, uint32_t *worst)
{
    unsigned misses = 0;
    for (uint32_t hz = lo; hz <= hi; hz += step) {
        const uint32_t back = ls_mhz_to_hz((float)((double)hz / 1e6));
        if (back != hz) {
            misses++;
            const uint32_t d = back > hz ? back - hz : hz - back;
            if (d > *worst) *worst = d;
        }
    }
    return misses;
}

LS_CASE(hz_out_as_mhz_and_back_is_unchanged)
{
    /* Every 12.5 kHz and 5 kHz channel in the bands P25, DMR and NXDN use,
       and every 1 kHz step up to the 1 GHz the float still resolves to a
       few tens of Hz. */
    static const struct { uint32_t lo, hi, step; } BAND[] = {
        { 136000000u, 174000000u, 2500u },
        { 380000000u, 520000000u, 12500u },
        { 764000000u, 870000000u, 12500u },
        { 896000000u, 941000000u, 12500u },
        { 24000000u, 999999000u, 5000u },
        { 24000000u, 99999000u, 1000u },
    };
    for (unsigned i = 0; i < sizeof(BAND) / sizeof(BAND[0]); i++) {
        uint32_t worst = 0;
        const unsigned misses = round_trip_misses(BAND[i].lo, BAND[i].hi, BAND[i].step, &worst);
        LS_CHECK_MSG(misses == 0, "%u..%u step %u: %u miss(es), worst %u Hz",
                     (unsigned)BAND[i].lo, (unsigned)BAND[i].hi, (unsigned)BAND[i].step,
                     misses, (unsigned)worst);
    }
}

LS_CASE(a_value_finer_than_the_float_stays_within_one_float_step)
{
    /* 6.25 kHz channels name eight digits, one more than a float holds:
       some cannot come back exactly whatever is done with the float. They
       must still come back within one step of it - 61 Hz below 1024 MHz -
       which is what the plain product managed. */
    uint32_t worst = 0;
    round_trip_misses(450000000u, 470000000u, 6250u, &worst);
    round_trip_misses(764000000u, 806000000u, 6250u, &worst);
    LS_CHECK_MSG(worst <= 61u, "a 6.25 kHz channel came back %u Hz off", (unsigned)worst);
}
