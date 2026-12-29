/* The FM broadcast extras' shared state: options packed into one word,
   the screen-to-receiver request queue, the published snapshots and the
   rule for trusting RDS clock time. */
#include "ls_test.h"
#include "fm_bcast.h"
#include "fm_state.h"
#include "fm_wx.c"

#include <string.h>
#include <math.h>

static uint32_t s_saved = 0xFFFFFFFFu;
__attribute__((externally_visible)) uint32_t settings_get_fm_bcast(uint32_t fallback) { return s_saved == 0xFFFFFFFFu ? fallback : s_saved; }
__attribute__((externally_visible)) void settings_set_fm_bcast(uint32_t value) { s_saved = value; }

LS_CASE(options_pack_bits_and_the_weather_speaker_without_disturbing_each_other)
{
    s_saved = 0xFFFFFFFFu;
    fm_bcast_load();
    LS_EQ_UINT(fm_bcast_options(), 0);
    fm_bcast_set_opt(FM_BC_DE50, true);
    fm_bcast_load();
    LS_EQ_INT(fm_wfm_us(), 50);
    fm_wfm_set_us(75);
    LS_EQ_INT(fm_wfm_us(), 75);
    fm_wfm_set_us(0);
    LS_EQ_INT(fm_wfm_us(), 50);
    fm_bcast_set_opt(FM_BC_DE50, false);
    fm_bcast_set_opt(FM_BC_MONO, true);
    fm_bcast_set_wx_audio(2);
    fm_bcast_set_opt(FM_BC_SSTV, true);
    LS_CHECK(fm_bcast_opt(FM_BC_MONO));
    LS_CHECK(fm_bcast_opt(FM_BC_SSTV));
    LS_EQ_INT(fm_bcast_wx_audio(), 2);
    fm_bcast_set_wx_audio(1);
    LS_EQ_INT(fm_bcast_wx_audio(), 1);
    LS_CHECK(fm_bcast_opt(FM_BC_MONO) && fm_bcast_opt(FM_BC_SSTV));
    fm_bcast_set_wx_audio(7);                       /* out of range: off */
    LS_EQ_INT(fm_bcast_wx_audio(), 0);
    /* What was saved comes back after a restart. */
    const uint32_t word = s_saved;
    fm_bcast_set_opt(FM_BC_MONO, false);
    s_saved = word;
    fm_bcast_load();
    LS_CHECK(fm_bcast_opt(FM_BC_MONO));
}

LS_CASE(requests_queue_four_in_order_and_refuse_a_fifth)
{
    int req, arg;
    while (fm_air_take(&req, &arg)) {}
    fm_air_request(FM_AIR_REQ_PRESET, AIR_PRESET_AIR833);
    fm_air_request(FM_AIR_REQ_LISTEN, 1234);
    fm_air_request(FM_AIR_REQ_HOLD, 1);
    fm_air_request(FM_AIR_REQ_SKIP, 0);
    fm_air_request(FM_AIR_REQ_LOCKOUT, 0);          /* full: dropped */
    LS_CHECK(fm_air_take(&req, &arg)); LS_EQ_INT(req, FM_AIR_REQ_PRESET); LS_EQ_INT(arg, AIR_PRESET_AIR833);
    LS_CHECK(fm_air_take(&req, &arg)); LS_EQ_INT(req, FM_AIR_REQ_LISTEN); LS_EQ_INT(arg, 1234);
    LS_CHECK(fm_air_take(&req, &arg)); LS_EQ_INT(req, FM_AIR_REQ_HOLD);
    LS_CHECK(fm_air_take(&req, &arg)); LS_EQ_INT(req, FM_AIR_REQ_SKIP);
    LS_CHECK(!fm_air_take(&req, &arg));
}

LS_CASE(rds_clock_is_trusted_only_after_two_groups_a_minute_apart)
{
    fm_ct_trust_t t;
    memset(&t, 0, sizeof(t));
    const int64_t ct = 1793198220;
    LS_CHECK(!fm_ct_trust(&t, ct, 10000000));
    /* The same group again is no news. */
    LS_CHECK(!fm_ct_trust(&t, ct, 12000000));
    /* A minute on, by both clocks: now it is believed. */
    LS_CHECK(fm_ct_trust(&t, ct + 60, 70000000));
    /* A jump the uptime does not agree with starts over. */
    LS_CHECK(!fm_ct_trust(&t, ct + 3600, 130000000));
    LS_CHECK(!fm_ct_trust(&t, ct + 3660, 150000000));       /* 20 s later, not 60 */
}

LS_CASE(the_wfm_history_stands_still_without_publishes_and_clears_on_idle)
{
    static fm_wfm_status_t s;
    memset(&s, 0, sizeof(s));
    s.running = true;
    s.stereo = true;
    static uint8_t l[FM_WFM_HIST], r[FM_WFM_HIST], q[FM_WFM_HIST];
    static bool mono[FM_WFM_HIST];
    s.running = false;
    fm_wfm_publish(&s);
    LS_EQ_INT(fm_wfm_history(l, r, q, mono, FM_WFM_HIST), 0);
    s.running = true;
    for (int i = 0; i < 10; ++i) {
        s.lvl_l = 0.5f; s.lvl_r = 0.01f;
        s.rds.blocks_ok += 4;
        if (i == 5) s.rds.blocks_bad += 3;
        fm_wfm_publish(&s);
    }
    LS_EQ_INT(fm_wfm_history(l, r, q, mono, FM_WFM_HIST), 10);
    LS_CHECK(l[9] > r[9]);
    LS_EQ_INT(q[9], 1);
    LS_EQ_INT(q[5], 2);
    LS_CHECK(!mono[9]);
    fm_wfm_status_t back;
    fm_wfm_status(&back);
    LS_CHECK(back.running && back.pubs >= 11);
    s.running = false;
    fm_wfm_publish(&s);
    LS_EQ_INT(fm_wfm_history(l, r, q, mono, FM_WFM_HIST), 0);
}

/* Ten minutes of who talked: shares of five second slots, quiet told apart
   from not scanned, and a new plan starting clean. */
LS_CASE(airband_talk_history_keeps_shares_quiet_and_gaps_apart)
{
    static uint8_t lv[8];
    uint8_t t[FM_AIR_SLOTS];
    fm_air_status_t s;
    memset(&s, 0, sizeof(s));
    s.preset = AIR_PRESET_AIR25; s.nch = 8;
    int64_t now = FM_AIR_SLOT_US * 1000;
    /* One slot hopping, one with channel 3 talking for half of it, one all of it. */
    for (int i = 0; i < 300; ++i, now += 50000) {
        const int slot = i / 100;
        const bool on = slot == 2 || (slot == 1 && i % 100 < 50);
        s.now_us = now; s.phase = on ? AIR_PH_LISTEN : AIR_PH_HOP;
        s.listen_ch = on ? 3 : -1; s.carrier = on;
        lv[3] = on ? 25 : 0;
        fm_air_publish(&s, lv, 8);
    }
    fm_air_talk(3, t);
    LS_EQ_INT(t[FM_AIR_SLOTS - 1], FM_AIR_FULL);
    LS_CHECK(t[FM_AIR_SLOTS - 2] >= FM_AIR_FULL / 2 - 1 && t[FM_AIR_SLOTS - 2] <= FM_AIR_FULL / 2 + 1);
    LS_EQ_INT(t[FM_AIR_SLOTS - 3], 1);
    LS_EQ_INT(t[FM_AIR_SLOTS - 4], 0);
    fm_air_talk(5, t);                              /* watched, never heard */
    LS_EQ_INT(t[FM_AIR_SLOTS - 1], 1);
    uint8_t tr[FM_AIR_TRACE];
    fm_air_trace(tr);
    LS_EQ_INT(tr[FM_AIR_TRACE - 1], 25);
    /* Stopped for a minute, from a slot's first moment: twelve stay empty and
       the busy one is thirteen back. */
    now += 60000000; s.now_us = now; s.phase = AIR_PH_HOP; s.listen_ch = -1; s.carrier = false;
    fm_air_publish(&s, lv, 8);
    fm_air_talk(3, t);
    LS_EQ_INT(t[FM_AIR_SLOTS - 5], 0);
    LS_EQ_INT(t[FM_AIR_SLOTS - 1 - 13], FM_AIR_FULL);
    /* Another plan has its own channel numbers. */
    s.preset = AIR_PRESET_CB_AM; s.now_us = now + 50000;
    fm_air_publish(&s, lv, 8);
    fm_air_talk(3, t);
    LS_EQ_INT(t[FM_AIR_SLOTS - 1 - 13], 0);
}

LS_CASE(band_search_recognises_a_weak_pilot_at_both_rates)
{
    for (int lr = 0; lr < 2; ++lr) {
        ls_rng_t rng;
        ls_rng_seed(&rng, 35);
        fm_band_request(true);
        uint32_t hz = fm_band_poll(98500000, 0, true);
        for (int ch = 0; ch < 4; ++ch) {
            int16_t disc[512];
            const double tone = ch == 1 ? 19002 : ch == 2 ? 18500 : 0;
            for (int off = 0; off < 24576; off += 512) {
                for (int i = 0; i < 512; ++i) {
                    double t = (off+i)/(lr ? 250000.0 : 256000.0);
                    int noise = (int)(ls_rng_u32(&rng) % 10001) - 5000;
                    disc[i] = (int16_t)(noise + 550*sin(6.283185307179586*t*tone));
                }
                fm_band_measure(hz, disc, 512, .82f, lr);
            }
            hz = fm_band_poll(hz, (ch+1)*120, true);
        }
        fm_band_t band;
        fm_band_snapshot(&band);
        for (int i = 0; i < 4; ++i) LS_EQ_INT(band.quality[i] > 0, i == 1);
        fm_band_request(false);
        LS_EQ_UINT(fm_band_poll(hz, 500, true), 98500000);
    }
}

LS_CASE(band_search_rejects_dc_noise_and_adjacent_channels)
{
    uint32_t start = 98500000, ms = 0;
    fm_band_request(true);
    uint32_t hz = fm_band_poll(start, ms, true);
    int16_t disc[512];
    for (int ch = 0; ch < FM_BAND_COUNT; ++ch) {
        LS_EQ_UINT(hz, FM_BAND_HZ(ch));
        for (int i = 0; i < 512; ++i)
            disc[i] = ch == 1 ? 0 : (ch == 2 ? 11000 : 0) + (i & 8 ? 3000 : -3000);
        for (int off = 0; off < 24576; ) {
            /* The settle boundary can fall in the middle of a block. */
            int n = 24576 - off;
            if (n > 509) n = 509;
            fm_band_measure(hz, disc, n, ch < 4 || ch == 205 ? .1f : .94f, false);
            off += n;
        }
        ms += 100;
        hz = fm_band_poll(hz, ms, true);
    }
    LS_EQ_UINT(hz, start);
    fm_band_t band;
    fm_band_snapshot(&band);
    LS_CHECK(!band.failed && !band.running && band.checked == 206);
    for (int i = 0; i < FM_BAND_COUNT; ++i)
        LS_EQ_INT(band.quality[i] > 0, i == 0 || i == 3 || i == 205);
    fm_band_request(true);
    hz = fm_band_poll(start, ms, true);
    LS_EQ_UINT(fm_band_poll(hz, ms + 1600, true), start);
    fm_band_snapshot(&band);
    LS_CHECK(band.failed && !band.running);
    fm_band_request(true);
    hz = fm_band_poll(start, ms, true);
    LS_EQ_UINT(fm_band_poll(start + 1, ms + 1, true), 0);
    LS_CHECK(!fm_band_busy());
}

fm_state_t FM;
static int writes, cuts;
void audio_out_ensure_unmuted(void) {}
void audio_out_squelch_close(void) { cuts++; }
bool scan_engine_audio_open(void) { return true; }
void audio_write_mono(const int16_t *p, int n) { if (n && p[0]) writes++; }

LS_CASE(weather_speaker_uses_nfm_gate_only_for_continuous_audio)
{
    static fm_dsp_t dsp;
    const int16_t pcm[] = { 123, 234 };
    fm_dsp_init(&dsp);
    fm_bcast_set_wx_audio(FM_WX_AUDIO_ON);
    dsp.demod_noise = 0.96f;
    FM.squelch_tenths = 0;
    fm_wx_audio(&dsp, 1024, pcm, 2);
    LS_EQ_INT(1, writes);
    FM.squelch_tenths = 1;
    fm_wx_audio(&dsp, 1024, pcm, 2);
    LS_CHECK(!FM.squelch_open && cuts == 1 && writes == 1);
    dsp.demod_noise = 0.35f;
    for (int i = 0; i < 8; i++) fm_wx_audio(&dsp, 1024, pcm, 2);
    LS_CHECK(FM.squelch_open && writes > 1);
    const int before = writes;
    FM.squelch_tenths = 100;
    fm_wx_audio(&dsp, 1024, pcm, 2);
    LS_CHECK(!FM.squelch_open && cuts == 2);
    FM.squelch_tenths = 0;
    fm_bcast_set_wx_audio(FM_WX_AUDIO_ALERTS);
    fm_wx_audio(&dsp, 1024, pcm, 2);
    fm_bcast_set_wx_audio(FM_WX_AUDIO_OFF);
    fm_wx_audio(&dsp, 1024, pcm, 2);
    LS_CHECK(!FM.squelch_open && before == writes);
}
