/* HF settings, band plan and routing: which demod a band uses, when AM mode
   hands off to the HF demodulators, the clarifier and step rasters, the NVS
   word, and which signal path an RTL-SDR takes for a frequency. */
#include "ls_test.h"
#include "fm_hf.h"
#include "ls_radio_hf.h"

#include <string.h>

static uint32_t g_tuned;
static int g_changes;
static void on_changed(void) { ++g_changes; }
static void on_tune(uint32_t hz) { g_tuned = hz; }
static const fm_hf_hooks_t HOOKS = { on_changed, on_tune };

static void fresh(void)
{
    const fm_hf_settings_t d = { .demod = FM_HF_AM, .agc = 1, .pitch_hz = 700 };
    fm_hf_load(&d);
    fm_hf_install(&HOOKS);
    g_tuned = 0;
    g_changes = 0;
}

LS_CASE(am_mode_hands_every_demod_to_the_hf_chain_at_any_frequency)
{
    LS_CHECK(fm_hf_chain(true, 7200000, FM_HF_AM));         /* 41 m broadcast */
    LS_CHECK(fm_hf_chain(true, 29999999, FM_HF_AM));
    LS_CHECK(fm_hf_chain(true, 127500000, FM_HF_AM));       /* airband: a real filter now */
    LS_CHECK(fm_hf_chain(true, 144300000, FM_HF_USB));      /* 2 m SSB */
    LS_CHECK(fm_hf_chain(true, 915000000, FM_HF_USB));      /* FT8 on 33 cm */
    LS_CHECK(fm_hf_chain(true, 446000000, FM_HF_DSB));
    LS_CHECK(!fm_hf_chain(false, 7200000, FM_HF_LSB));      /* not in AM mode */
}

LS_CASE(one_mode_list_names_and_parses_every_mode)
{
    fresh();
    const char *want[FM_RX_COUNT] = { "NFM", "WFM", "AM", "SAM", "USB", "LSB", "CW", "DSB" };
    for (int r = 0; r < FM_RX_COUNT; ++r) {
        LS_EQ_STR(want[r], fm_rx_label(r));
        int got = -1;
        LS_CHECK(fm_rx_parse(want[r], 14000000, &got, NULL));
        LS_EQ_INT(r, got);
    }
    LS_EQ_INT(FM_HF_USB, fm_rx_demod(FM_RX_USB));
    LS_EQ_INT(-1, fm_rx_demod(FM_RX_WFM));
    LS_EQ_INT(FM_RX_DSB, fm_rx_of_demod(FM_HF_DSB));
    int rx = -1, lower = -1;
    LS_CHECK(fm_rx_parse("cw-l", 7030000, &rx, &lower)); LS_EQ_INT(FM_RX_CW, rx); LS_EQ_INT(1, lower);
    LS_CHECK(fm_rx_parse("CWU", 7030000, &rx, &lower)); LS_EQ_INT(0, lower);
    lower = 5;
    LS_CHECK(fm_rx_parse("cw", 7030000, &rx, &lower)); LS_EQ_INT(5, lower);   /* side untouched */
    LS_CHECK(fm_rx_parse("fm", 0, &rx, NULL)); LS_EQ_INT(FM_RX_NFM, rx);
    LS_CHECK(fm_rx_parse("am-sync", 0, &rx, NULL)); LS_EQ_INT(FM_RX_SAM, rx);
    LS_CHECK(fm_rx_parse("ssb", 7100000, &rx, NULL)); LS_EQ_INT(FM_RX_LSB, rx);
    LS_CHECK(fm_rx_parse("auto", 98100000, &rx, NULL)); LS_EQ_INT(FM_RX_WFM, rx);
    LS_CHECK(fm_rx_parse("auto", 127500000, &rx, NULL)); LS_EQ_INT(FM_RX_AM, rx);
    LS_CHECK(fm_rx_parse("auto", 14230000, &rx, NULL)); LS_EQ_INT(FM_RX_USB, rx);
    LS_CHECK(!fm_rx_parse("p25", 0, &rx, NULL));
    LS_CHECK(!fm_rx_parse(NULL, 0, &rx, NULL));
    int d = -1;
    LS_CHECK(fm_hf_demod_parse("dsb", 0, &d)); LS_EQ_INT(FM_HF_DSB, d);
    fm_hf_set_cw_lower(true);
    LS_EQ_STR("CW-L", fm_rx_label_now(FM_RX_CW));
    LS_EQ_STR("USB", fm_rx_label_now(FM_RX_USB));
}

LS_CASE(each_mode_keeps_its_own_filter_and_the_ends_hold)
{
    fresh();
    LS_EQ_UINT(8000, fm_rx_filter_hz(FM_RX_AM));
    LS_EQ_UINT(2800, fm_rx_filter_hz(FM_RX_USB));
    LS_EQ_UINT(500, fm_rx_filter_hz(FM_RX_CW));
    LS_EQ_UINT(6000, fm_rx_filter_hz(FM_RX_DSB));
    LS_EQ_UINT(25000, fm_rx_filter_hz(FM_RX_NFM));
    LS_EQ_INT(1, fm_rx_filter_count(FM_RX_WFM));
    char l[12];
    fm_rx_filter_label(fm_rx_filter_hz(FM_RX_WFM), l, sizeof l); LS_EQ_STR("WIDE", l);
    fm_rx_filter_label(2400, l, sizeof l); LS_EQ_STR("2.4k", l);
    fm_rx_filter_label(250, l, sizeof l); LS_EQ_STR("250Hz", l);
    fm_rx_filter_label(12500, l, sizeof l); LS_EQ_STR("12.5k", l);
    fm_rx_step_label(6250, l, sizeof l); LS_EQ_STR("6.25k", l);
    fm_rx_step_label(1000000, l, sizeof l); LS_EQ_STR("1M", l);
    /* USB narrower twice, CW wider once: neither touches the other. */
    fm_rx_filter_move(FM_RX_USB, -1); fm_rx_filter_move(FM_RX_USB, -1);
    LS_EQ_UINT(2100, fm_rx_filter_hz(FM_RX_USB));
    fm_rx_filter_move(FM_RX_CW, 1);
    LS_EQ_UINT(800, fm_rx_filter_hz(FM_RX_CW));
    LS_EQ_UINT(2100, fm_rx_filter_hz(FM_RX_USB));
    LS_EQ_UINT(2800, fm_rx_filter_hz(FM_RX_LSB));                       /* LSB its own */
    for (int i = 0; i < 10; ++i) fm_rx_filter_move(FM_RX_USB, -1);
    LS_EQ_UINT(1800, fm_rx_filter_hz(FM_RX_USB));                       /* held */
    const int g = g_changes;
    fm_rx_filter_move(FM_RX_USB, -1);
    LS_EQ_INT(g, g_changes);                                            /* no write at the end */
    fm_rx_set_filter_hz(FM_RX_AM, 6200);
    LS_EQ_UINT(6000, fm_rx_filter_hz(FM_RX_AM));
    fm_rx_set_filter_index(FM_RX_NFM, 0);
    LS_EQ_UINT(12500, fm_rx_filter_hz(FM_RX_NFM));
    /* The demod runs the width of its own mode. */
    fm_hf_set_demod(FM_HF_CW);
    LS_EQ_UINT(800, fm_hf_filter_hz(fm_hf_get()));
    LS_EQ_INT(0, fm_hf_get()->narrow);
    fm_hf_set_demod(FM_HF_USB);
    LS_EQ_UINT(1800, fm_hf_filter_hz(fm_hf_get()));
    LS_EQ_INT(1, fm_hf_get()->narrow);
}

LS_CASE(each_mode_keeps_its_own_step_with_sensible_automatic_ones)
{
    fresh();
    LS_EQ_UINT(12500, fm_rx_step_at(FM_RX_NFM, 462000000));
    LS_EQ_UINT(100000, fm_rx_step_at(FM_RX_WFM, 98100000));
    LS_EQ_UINT(25000, fm_rx_step_at(FM_RX_AM, 127500000));
    LS_EQ_UINT(10000, fm_rx_step_at(FM_RX_AM, 1000000));                /* MW */
    LS_EQ_UINT(10000, fm_rx_step_at(FM_RX_AM, 27185000));               /* CB */
    LS_EQ_UINT(1000, fm_rx_step_at(FM_RX_AM, 14230000));                /* AM in a ham band */
    LS_EQ_UINT(100, fm_rx_step_at(FM_RX_USB, 14230000));
    LS_EQ_UINT(100, fm_rx_step_at(FM_RX_USB, 1000000));                 /* not MW's 10k */
    LS_EQ_UINT(100, fm_rx_step_at(FM_RX_USB, 915000000));
    LS_EQ_UINT(50, fm_rx_step_at(FM_RX_CW, 7030000));
    /* Chosen per mode. */
    fm_rx_set_step(FM_RX_USB, 10);
    LS_EQ_UINT(10, fm_rx_step_at(FM_RX_USB, 14230000));
    LS_EQ_UINT(100, fm_rx_step_at(FM_RX_LSB, 7100000));
    fm_rx_set_step(FM_RX_USB, 7);                                       /* refused */
    LS_EQ_UINT(10, fm_rx_step_chosen(FM_RX_USB));
    fm_rx_set_step(FM_RX_USB, 0);                                       /* automatic again */
    LS_EQ_UINT(0, fm_rx_step_chosen(FM_RX_USB));
    /* < > walk the table and hold at its ends. */
    fm_rx_step_move(FM_RX_NFM, 0, 1);
    LS_EQ_UINT(25000, fm_rx_step_at(FM_RX_NFM, 0));
    fm_rx_step_move(FM_RX_NFM, 0, -1); fm_rx_step_move(FM_RX_NFM, 0, -1);
    LS_EQ_UINT(10000, fm_rx_step_at(FM_RX_NFM, 0));
    for (int i = 0; i < 20; ++i) fm_rx_step_move(FM_RX_CW, 0, -1);
    LS_EQ_UINT(10, fm_rx_step_at(FM_RX_CW, 0));
    for (int i = 0; i < 20; ++i) fm_rx_step_move(FM_RX_WFM, 0, 1);
    LS_EQ_UINT(1000000, fm_rx_step_at(FM_RX_WFM, 0));
    /* '/' cycles the mode's own short list. */
    fm_rx_set_step(FM_RX_AM, 0);
    fm_rx_step_cycle(FM_RX_AM, 127500000);                              /* 25k wraps to 1k */
    LS_EQ_UINT(1000, fm_rx_step_at(FM_RX_AM, 127500000));
    fm_rx_step_cycle(FM_RX_AM, 127500000);
    LS_EQ_UINT(5000, fm_rx_step_at(FM_RX_AM, 127500000));
    /* The demod's step is what the older calls see. */
    fm_hf_set_demod(FM_HF_CW);
    LS_EQ_UINT(10, fm_hf_get()->step_hz);
    LS_EQ_UINT(10, fm_hf_step_at(7030000));
}

LS_CASE(the_mode_word_round_trips_and_a_v1_unit_keeps_its_choices)
{
    fresh();
    fm_rx_set_filter_index(FM_RX_USB, 0);
    fm_rx_set_filter_index(FM_RX_CW, 5);
    fm_rx_set_filter_index(FM_RX_NFM, 0);
    fm_hf_set_cw_lower(true);
    fm_rx_set_step(FM_RX_NFM, 6250);
    fm_rx_set_step(FM_RX_DSB, 1000000);
    const fm_hf_settings_t a = *fm_hf_get();
    fm_hf_settings_t b;
    memset(&b, 0, sizeof(b));
    LS_CHECK(fm_hf_unpack_rx(fm_hf_pack_rx(&a), &b));
    LS_CHECK(!memcmp(a.width, b.width, sizeof(a.width)));
    LS_CHECK(!memcmp(a.step, b.step, sizeof(a.step)));
    LS_EQ_INT(1, b.cw_lower);
    LS_EQ_INT(1, b.nfm_narrow);
    const fm_hf_settings_t before = b;
    LS_CHECK(!fm_hf_unpack_rx(0, &b));                                  /* never saved */
    LS_CHECK(!fm_hf_unpack_rx(fm_hf_pack_rx(&a) | 1u, &b));              /* low byte set */
    LS_CHECK(!fm_hf_unpack_rx((fm_hf_pack_rx(&a) & ~0xf0000000ull) | 0x20000000ull, &b));
    LS_CHECK(!fm_hf_unpack_rx(fm_hf_pack_rx(&a) | (7ull << 10), &b));   /* width 7 */
    LS_CHECK(!memcmp(&before, &b, sizeof(b)));
    /* A unit that only ever saved the v1 word: narrow and its HF step carry
       over to every AM-family mode. */
    const fm_hf_settings_t v1 = { .demod = FM_HF_LSB, .narrow = 1, .agc = 1,
                                  .pitch_hz = 700, .step_hz = 500 };
    fm_hf_settings_t c;
    memset(&c, 0, sizeof(c));
    LS_CHECK(fm_hf_unpack(fm_hf_pack(&v1), &c));
    fm_hf_load(&c);
    LS_EQ_UINT(2400, fm_rx_filter_hz(FM_RX_LSB));
    LS_EQ_UINT(250, fm_rx_filter_hz(FM_RX_CW));
    LS_EQ_UINT(6000, fm_rx_filter_hz(FM_RX_AM));
    LS_EQ_UINT(500, fm_rx_step_at(FM_RX_USB, 14230000));
    LS_EQ_UINT(12500, fm_rx_step_at(FM_RX_NFM, 462000000));            /* not HF's */
    LS_EQ_UINT(fm_hf_pack(&v1), fm_hf_pack(fm_hf_get()));              /* v1 word unchanged */
}

LS_CASE(bands_carry_the_mode_their_users_transmit)
{
    LS_EQ_INT(FM_HF_LSB, fm_hf_auto_demod(7150000));        /* 40 m */
    LS_EQ_INT(FM_HF_AM, fm_hf_auto_demod(7300000));         /* 41 m broadcast */
    LS_EQ_INT(FM_HF_USB, fm_hf_auto_demod(14230000));
    LS_EQ_INT(FM_HF_USB, fm_hf_auto_demod(5357000));        /* 60 m is USB */
    LS_EQ_INT(FM_HF_CW, fm_hf_auto_demod(10120000));
    LS_EQ_INT(FM_HF_AM, fm_hf_auto_demod(27185000));        /* CB */
    LS_EQ_INT(FM_HF_AM, fm_hf_auto_demod(12345));           /* nothing: AM */
    LS_EQ_INT(FM_HF_LSB, fm_hf_auto_sideband(3800000));
    LS_EQ_INT(FM_HF_USB, fm_hf_auto_sideband(5357000));
    LS_EQ_INT(FM_HF_USB, fm_hf_auto_sideband(21300000));
    /* Time stations win inside the broadcast and ham bands around them. */
    const int wwv = fm_hf_band_find(10000000);
    LS_CHECK(wwv >= 0);
    LS_EQ_STR("WWV 10", fm_hf_band(wwv)->name);
    LS_EQ_STR("CHU 7.85", fm_hf_band(fm_hf_band_find(7850000))->name);
    for (int i = 0; i < fm_hf_band_count(); ++i) {
        const fm_hf_band_t *b = fm_hf_band(i);
        LS_CHECK(b->dial_hz >= b->lo_hz && b->dial_hz <= b->hi_hz);
        LS_CHECK(b->dial_hz >= LS_HF_MIN_HZ && b->dial_hz < LS_HF_TOP_HZ);
        /* A band's own dial finds its own band, so its step is its own. */
        LS_EQ_STR(b->name, fm_hf_band(fm_hf_band_find(b->dial_hz))->name);
    }
}

LS_CASE(the_time_stations_and_cb_are_all_there)
{
    const uint32_t want[] = { 2500000, 5000000, 10000000, 15000000, 20000000,
                              3330000, 7850000, 14670000 };
    for (unsigned i = 0; i < sizeof(want) / sizeof(want[0]); ++i) {
        const int b = fm_hf_band_find(want[i]);
        LS_CHECK(b >= 0);
        LS_EQ_INT(FM_HF_KIND_TIME, fm_hf_band(b)->kind);
        LS_EQ_UINT(want[i], fm_hf_band(b)->dial_hz);
    }
    const int cb = fm_hf_band_find(26965000);
    LS_EQ_INT(FM_HF_KIND_CB, fm_hf_band(cb)->kind);
    LS_EQ_UINT(10000, fm_hf_band(cb)->step_hz);
}

LS_CASE(choosing_a_band_sets_its_demod_and_tunes_its_dial)
{
    fresh();
    int i = -1;
    for (int j = 0; j < fm_hf_band_count(); ++j)
        if (!strcmp(fm_hf_band(j)->name, "20m ham")) i = j;
    LS_CHECK(i >= 0);
    LS_CHECK(fm_hf_band_apply(i));
    LS_EQ_UINT(14230000, g_tuned);
    LS_EQ_INT(FM_HF_USB, fm_hf_get()->demod);
    LS_EQ_UINT(100, fm_hf_step_at(14230000));
    LS_CHECK(g_changes > 0);
    LS_CHECK(!fm_hf_band_apply(-1));
    LS_CHECK(!fm_hf_band_apply(fm_hf_band_count()));
    /* A chosen step overrides the band's. */
    fm_hf_set_step(10);
    LS_EQ_UINT(10, fm_hf_step_at(14230000));
    fm_hf_set_step(7);                                      /* not a raster */
    LS_EQ_UINT(10, fm_hf_get()->step_hz);
    fm_hf_tune(7300000, FM_HF_DEMOD_COUNT);                 /* the plan picks */
    LS_EQ_INT(FM_HF_AM, fm_hf_get()->demod);
    LS_EQ_UINT(7300000, g_tuned);
}

LS_CASE(the_clarifier_moves_in_tens_and_stops_at_its_reach)
{
    fresh();
    fm_hf_rit_step(1);
    LS_EQ_INT(10, fm_hf_get()->rit_hz);
    fm_hf_rit_step(-1); fm_hf_rit_step(-1);
    LS_EQ_INT(-10, fm_hf_get()->rit_hz);
    fm_hf_set_rit(124);
    LS_EQ_INT(120, fm_hf_get()->rit_hz);
    fm_hf_set_rit(-126);
    LS_EQ_INT(-130, fm_hf_get()->rit_hz);
    fm_hf_set_rit(99999);
    LS_EQ_INT(FM_HF_RIT_MAX_HZ, fm_hf_get()->rit_hz);
    /* A new frequency starts with the clarifier centred. */
    fm_hf_tune(7100000, FM_HF_LSB);
    LS_EQ_INT(0, fm_hf_get()->rit_hz);
}

LS_CASE(filters_and_steps_follow_the_rasters_asked_for)
{
    fresh();
    const int demods[] = { FM_HF_AM, FM_HF_SAM, FM_HF_USB, FM_HF_LSB, FM_HF_CW };
    const uint32_t wide[] = { 8000, 8000, 2800, 2800, 500 };
    const uint32_t narrow[] = { 6000, 6000, 2400, 2400, 250 };
    for (int i = 0; i < 5; ++i) {
        fm_hf_set_demod(demods[i]);
        fm_hf_set_narrow(false);
        LS_EQ_UINT(wide[i], fm_hf_filter_hz(fm_hf_get()));
        fm_hf_set_narrow(true);
        LS_EQ_UINT(narrow[i], fm_hf_filter_hz(fm_hf_get()));
    }
    uint32_t s = 10, seen = 0;
    const uint32_t ladder[] = { 10, 50, 100, 500, 1000, 5000, 9000, 10000 };
    for (int i = 0; i < 8; ++i) { LS_EQ_UINT(ladder[i], s); s = fm_hf_step_next(s); ++seen; }
    LS_EQ_UINT(10, s);                                      /* wraps */
    LS_EQ_UINT(8, seen);
}

LS_CASE(the_nvs_word_round_trips_and_refuses_garbage)
{
    const fm_hf_settings_t a = { .demod = FM_HF_CW, .narrow = 1, .agc = 0, .nb = 2,
                                 .rit_hz = 0, .pitch_hz = 650, .step_hz = 50 };
    fm_hf_settings_t b;
    memset(&b, 0x55, sizeof(b));
    LS_CHECK(fm_hf_unpack(fm_hf_pack(&a), &b));
    LS_EQ_INT(a.demod, b.demod); LS_EQ_INT(a.narrow, b.narrow);
    LS_EQ_INT(a.agc, b.agc); LS_EQ_INT(a.nb, b.nb);
    LS_EQ_INT(a.pitch_hz, b.pitch_hz); LS_EQ_UINT(a.step_hz, b.step_hz);
    LS_EQ_INT(0, b.rit_hz);
    const fm_hf_settings_t before = b;
    LS_CHECK(!fm_hf_unpack(0, &b));                         /* never saved */
    LS_CHECK(!fm_hf_unpack(0x20000000u, &b));               /* a later version */
    LS_CHECK(!fm_hf_unpack(fm_hf_pack(&a) | 0x0e000000u, &b));   /* demod 7 */
    LS_CHECK(!memcmp(&before, &b, sizeof(b)));
}

LS_CASE(demod_words_parse_and_ssb_picks_the_sideband)
{
    int d = -1;
    LS_CHECK(fm_hf_demod_parse("usb", 7000000, &d)); LS_EQ_INT(FM_HF_USB, d);
    LS_CHECK(fm_hf_demod_parse("SAM", 7000000, &d)); LS_EQ_INT(FM_HF_SAM, d);
    LS_CHECK(fm_hf_demod_parse("ssb", 7000000, &d)); LS_EQ_INT(FM_HF_LSB, d);
    LS_CHECK(fm_hf_demod_parse("ssb", 14000000, &d)); LS_EQ_INT(FM_HF_USB, d);
    LS_CHECK(fm_hf_demod_parse("auto", 10120000, &d)); LS_EQ_INT(FM_HF_CW, d);
    LS_CHECK(!fm_hf_demod_parse("fm", 7000000, &d));
    LS_CHECK(!fm_hf_demod_parse(NULL, 7000000, &d));
    LS_EQ_STR("LSB", fm_hf_demod_label(FM_HF_LSB));
    LS_EQ_STR("?", fm_hf_demod_label(9));
}

LS_CASE(an_rtl_reaches_hf_by_direct_sampling_or_the_v4_upconverter)
{
    /* Plain R820T: the tuner from 24 MHz, direct sampling below. */
    LS_EQ_INT(LS_RTL_PATH_DIRECT_Q, ls_rtl_path_for(500000, false));
    LS_EQ_INT(LS_RTL_PATH_DIRECT_Q, ls_rtl_path_for(23999999, false));
    LS_EQ_INT(LS_RTL_PATH_TUNER, ls_rtl_path_for(24000000, false));
    LS_EQ_INT(LS_RTL_PATH_TUNER, ls_rtl_path_for(27185000, false));   /* CB on the tuner */
    /* Blog V4: never direct sampling; its upconverter below 28 MHz. */
    LS_EQ_INT(LS_RTL_PATH_UPCONVERT, ls_rtl_path_for(500000, true));
    LS_EQ_INT(LS_RTL_PATH_UPCONVERT, ls_rtl_path_for(27999999, true));
    LS_EQ_INT(LS_RTL_PATH_TUNER, ls_rtl_path_for(28000000, true));
    LS_EQ_INT(LS_RTL_PATH_TUNER, ls_rtl_path_for(144000000, true));
    LS_EQ_STR("direct-Q", ls_rtl_path_name(LS_RTL_PATH_DIRECT_Q));
    LS_EQ_STR("none", ls_rtl_path_name(LS_RTL_PATH_NONE));
    /* No gap: the tuner takes over before direct sampling runs out. */
    LS_CHECK(LS_RTL_TUNER_MIN_HZ < LS_RTL_DIRECT_MAX_HZ);
}

LS_CASE(an_rtl_endpoint_starts_where_its_dongle_can_tune)
{
    /* R820T dongles reach HF by direct sampling and the Blog V4 by its
       upconverter; a plain R828D stops at its tuner. */
    LS_EQ_UINT(LS_HF_MIN_HZ, ls_rtl_floor_hz(false, false));
    LS_EQ_UINT(LS_HF_MIN_HZ, ls_rtl_floor_hz(true, true));
    LS_EQ_UINT(LS_RTL_TUNER_MIN_HZ, ls_rtl_floor_hz(true, false));
    /* FM and REC ask a receiver for 24 MHz up. An R828D that advertised its
       28.8 MHz upconverter crossover instead was never handed to them: with
       a Blog V4 attached, FM had no audio and no spectrum. */
    LS_CHECK(ls_rtl_floor_hz(false, false) <= LS_RTL_TUNER_MIN_HZ);
    LS_CHECK(ls_rtl_floor_hz(true, true) <= LS_RTL_TUNER_MIN_HZ);
    LS_CHECK(ls_rtl_floor_hz(true, false) <= LS_RTL_TUNER_MIN_HZ);
}
