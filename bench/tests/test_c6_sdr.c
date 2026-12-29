/* The Wi-Fi coprocessor as a receiver: the P4 driver, the registry and the
   coprocessor's own session code against a made-up radio and link. */
#include "ls_test.h"
#include "c6_sdr_sim.h"

static ls_radio_session_t *H;
static int16_t IQ[SIM_PAIRS][2];
enum { PIECES = (SIM_PAIRS / 4 * 10 + LS_C6SDR_BODY - 1) / LS_C6SDR_BODY };

static uint32_t ANY_RATE = 16000000;
static ls_radio_err_t take_it(void)
{
    const ls_radio_requirements_t q = {.required_caps = LS_RADIO_RX_IQ_LOOKS, .min_hz = 2400000000u, .max_hz = 2480000000u,
                                       .sample_rate_hz = ANY_RATE};
    return ls_radio_acquire("test", &q, &H);
}
static ls_radio_err_t set(uint64_t hz, uint32_t rate, int gain)
{
    ls_radio_iq_config_t a, q = {.center_hz = hz, .sample_rate_hz = rate,
        .gain_mode = gain < 0 ? LS_RADIO_GAIN_AUTO : LS_RADIO_GAIN_MANUAL, .gain_tenths_db = gain < 0 ? 0 : gain * 10};
    return ls_radio_iq_configure(H, &q, &a);
}
/* A whole look, read in odd bites. */
static ls_radio_err_t look(ls_radio_look_t *l)
{
    for (size_t have = 0;;) {
        size_t got = 0;
        const size_t bite = SIM_PAIRS - have < 2050 ? SIM_PAIRS - have : 2050;
        const ls_radio_err_t e = ls_radio_iq_read_look(H, IQ[have], bite, 1500, &got, l);
        if (e != LS_RADIO_OK) return e;
        if (l->first_pair != have) { ls_fail(__FILE__, __LINE__, "a bite of look %u at %u, not %u", (unsigned)l->look, (unsigned)l->first_pair, (unsigned)have); return LS_RADIO_ERR_IO; }
        have += got;
        if (have >= l->pairs) return LS_RADIO_OK;
    }
}
/* dBFS of the part of the look at hz from the centre, over the whole look. */
static double level(double hz, double rate, unsigned n)
{
    double re = 0, im = 0, sum = 0;
    for (unsigned i = 0; i < n; i++) {
        const double w = 1 - cos(2 * M_PI * i / (n - 1)), a = -2 * M_PI * hz * i / rate, I = IQ[i][0] / 32704., Q = IQ[i][1] / 32704.;
        re += w * (I * cos(a) - Q * sin(a)); im += w * (I * sin(a) + Q * cos(a)); sum += w;
    }
    return 10 * log10((re * re + im * im) / (sum * sum) + 1e-20);
}
static double power(double lo, double hi, double rate)      /* mean of a few bins between lo and hi */
{
    double p = 0; int n = 0;
    for (double f = lo; f <= hi; f += (hi - lo) / 40, n++) p += pow(10, level(f, rate, 2048) / 10);
    return 10 * log10(p / n);
}
static void begin(uint64_t hz, uint32_t rate, int gain)
{
    ls_c6_sdr_tick();
    LS_EQ_INT(take_it(), LS_RADIO_OK);
    LS_EQ_INT(set(hz, rate, gain), LS_RADIO_OK);
    LS_EQ_INT(ls_radio_iq_start(H), LS_RADIO_OK);
}
static void end(void)
{
    if (H) ls_radio_release(H);
    H = NULL;
}
/* The C6 has its radio back as it was and the listeners are on again. */
static void all_back(int line)
{
    if (!(S.radio.monitor && S.radio.channel == 6 && !S.radio.gain_forced && !S.radio.bank && !S.radio.taken))
        ls_fail(__FILE__, line, "the coprocessor's radio did not come back");
    if (!S.listening || S.pauses != S.resumes) ls_fail(__FILE__, line, "listeners: %d pauses, %d resumes", S.pauses, S.resumes);
    if (ls_c6_sdr_pausing()) ls_fail(__FILE__, line, "still says it is pausing");
}
#define ALL_BACK() all_back(__LINE__)

LS_CASE(a_tone_has_its_frequency_level_and_every_sample_in_order)
{
    static const uint32_t RATE[3] = {16000000, 40000000, 80000000};
    for (int r = 0; r < 3; r++) {
        sim_begin();
        S.noise_dbfs = -80;
        S.air[S.airs++] = (air_t){.kind = AIR_TONE, .hz = 2441250000., .dbfs = -20};
        begin(2440000000u, RATE[r], 40);
        ls_radio_look_t l;
        for (int k = 0; k < 6; k++) {
            LS_EQ_INT(look(&l), LS_RADIO_OK);
            LS_EQ_INT(l.look, k);
            LS_EQ_INT(l.lost, 0);
            LS_EQ_INT(l.sample_rate_hz, RATE[r]);
            LS_EQ_INT(l.gain_step, 40);
            LS_CHECK(l.center_hz == 2440000000u);
            const double up = level(1250000, RATE[r], l.pairs), down = level(-1250000, RATE[r], l.pairs);
            LS_CHECK_MSG(fabs(up + 20) < .15, "level %.2f dBFS at %u S/s", up, (unsigned)RATE[r]);
            LS_CHECK_MSG(down < -65, "mirror %.1f dBFS", down);
            /* One missing, doubled or misplaced sample shifts the phase of all
               that follow. */
            double first = 0; int bad = 0;
            for (unsigned i = 0; i < l.pairs; i++) {
                double d = atan2(IQ[i][1], IQ[i][0]) - fmod(2 * M_PI * 1250000. * i / RATE[r], 2 * M_PI);
                if (!i) first = d;
                bad += cos(d - first) < .98;
            }
            LS_EQ_INT(bad, 0);
        }
        LS_EQ_INT(ls_radio_iq_stop(H), LS_RADIO_OK);
        ALL_BACK();
        LS_EQ_INT(S.claims, 1);
        LS_EQ_INT(S.restores, 1);
        end();
    }
}

LS_CASE(the_five_kinds_of_2400_air_look_like_themselves)
{
    ls_radio_look_t l;
    sim_begin();                                             /* nothing on the air */
    begin(2437000000u, 40000000, 40);
    LS_EQ_INT(look(&l), LS_RADIO_OK);
    double sum = 0;
    for (unsigned i = 0; i < l.pairs; i++) sum += pow(IQ[i][0] / 32704., 2) + pow(IQ[i][1] / 32704., 2);
    LS_CHECK_MSG(fabs(10 * log10(sum / l.pairs) + 60) < 1.5, "quiet air reads %.1f dBFS", 10 * log10(sum / l.pairs));
    LS_CHECK(!(l.flags & LS_RADIO_LOOK_CLIPPED));
    end();

    sim_begin();                                             /* Wi-Fi channel 6: 16.6 MHz wide, flat, sharp edges */
    S.air[S.airs++] = (air_t){.kind = AIR_WIFI, .hz = 2437000000., .dbfs = -15};
    begin(2437000000u, 40000000, 40);
    LS_EQ_INT(look(&l), LS_RADIO_OK);
    const double mid = power(-7e6, 7e6, 40e6), out = power(10e6, 17e6, 40e6);
    LS_CHECK_MSG(mid - out > 18, "Wi-Fi %.1f inside, %.1f outside", mid, out);
    end();

    sim_begin();                                             /* ZigBee channel 20, 2 MHz wide */
    S.air[S.airs++] = (air_t){.kind = AIR_ZIGBEE, .hz = 2450000000., .dbfs = -15};
    begin(2446000000u, 16000000, 40);
    LS_EQ_INT(look(&l), LS_RADIO_OK);
    const double zb = power(3.3e6, 4.7e6, 16e6), zo = power(-6e6, -1e6, 16e6);
    LS_CHECK_MSG(zb - zo > 20, "ZigBee %.1f on its channel, %.1f beside it", zb, zo);
    end();

    sim_begin();                                             /* a microwave oven drifts, so looks differ */
    S.air[S.airs++] = (air_t){AIR_OVEN, 2455000000., -10, 0, 16667, 8333};
    begin(2455000000u, 16000000, 40);
    int with = 0, without = 0;
    for (int k = 0; k < 40; k++) {
        LS_EQ_INT(look(&l), LS_RADIO_OK);
        sum = 0;
        for (unsigned i = 0; i < l.pairs; i++) sum += pow(IQ[i][0] / 32704., 2) + pow(IQ[i][1] / 32704., 2);
        const double db = 10 * log10(sum / l.pairs);
        with += db > -20; without += db < -50;
    }
    LS_CHECK_MSG(with > 8 && without > 8, "oven on in %d looks and off in %d of 40", with, without);
    end();

    sim_begin();                                             /* too strong: said, not hidden */
    S.air[S.airs++] = (air_t){.kind = AIR_TONE, .hz = 2441000000., .dbfs = 3};
    begin(2440000000u, 16000000, 40);
    LS_EQ_INT(look(&l), LS_RADIO_OK);
    LS_CHECK(l.flags & LS_RADIO_LOOK_CLIPPED);
    end();
}

/* The strictest check of order: a whole Bluetooth packet, 240 bits over
   several pieces of a look, demodulated here with its CRC. */
LS_CASE(a_bluetooth_packet_can_be_read_out_of_a_look)
{
    sim_begin();
    S.noise_dbfs = -45;
    S.air[S.airs++] = (air_t){AIR_BLE, 2402000000., -20, 0, 700, 240};
    begin(2403000000u, 16000000, 40);
    int good = 0;
    for (int k = 0; k < 5; k++) {
        ls_radio_look_t l;
        LS_EQ_INT(look(&l), LS_RADIO_OK);
        static double f[SIM_PAIRS];                     /* centre it, 1 us average, phase steps */
        double pr = 0, pi = 0;
        static double cr[SIM_PAIRS + 1], ci[SIM_PAIRS + 1];
        for (unsigned i = 0; i < l.pairs; i++) {
            const double a = 2 * M_PI * 1e6 * i / 16e6;
            cr[i + 1] = cr[i] + IQ[i][0] * cos(a) - IQ[i][1] * sin(a);
            ci[i + 1] = ci[i] + IQ[i][0] * sin(a) + IQ[i][1] * cos(a);
        }
        for (unsigned i = 0; i + 8 < l.pairs; i++) {
            const double r = cr[i + 8] - cr[i], q = ci[i + 8] - ci[i];
            f[i] = q * pr - r * pi; pr = r; pi = q;
        }
        bool found = false;
        for (unsigned at = 0; at + (BLE_BITS + 2) * 16 < l.pairs && !found; at++) {
            uint8_t b[BLE_BITS];
            int same = 0;
            for (int i = 0; i < 40; i++) { b[i] = f[at + i * 16 + 8] > 0; same += b[i] == sim_ble[i]; }
            if (same != 40) continue;
            for (int i = 40; i < BLE_BITS; i++) b[i] = f[at + i * 16 + 8] > 0;
            ble_white(b + 40, 22 * 8 + 24, 37);
            uint32_t crc = 0;
            for (int i = 0; i < 24; i++) crc = crc << 1 | b[40 + 22 * 8 + i];
            uint8_t pdu[22] = {0};
            for (int i = 0; i < 22 * 8; i++) pdu[i / 8] |= (uint8_t)(b[40 + i] << (i % 8));
            found = crc == ble_crc(b + 40, 22 * 8) && !memcmp(pdu, SIM_PDU, 22);
        }
        good += found;
    }
    LS_EQ_INT(good, 5);
    end();
}

LS_CASE(a_wide_row_fits_the_hosted_packets_and_piece_bitmap)
{
    sim_begin();
    LS_CHECK(sizeof(look_message) <= 1440);
    LS_CHECK(PIECES <= 32);
    begin(2414000000u, 80000000, 42);
    LS_EQ_INT(ls_radio_iq_sweep(H, 2414000000u, 28000000, 3), LS_RADIO_OK);
    for (int k = 0; k < 3; k++) {
        ls_radio_look_t l;
        LS_EQ_INT(look(&l), LS_RADIO_OK);
        LS_EQ_INT(l.step, k);
        LS_CHECK(l.center_hz == 2414000000u + 28000000u * k);
        LS_EQ_INT(l.sample_rate_hz, 80000000);
        LS_EQ_INT(l.pairs, SIM_PAIRS);
        LS_EQ_INT(l.lost, 0);
    }
    LS_EQ_INT(ls_radio_iq_stop(H), LS_RADIO_OK);
    ALL_BACK();
    end();
}

LS_CASE(a_sweep_names_the_right_centre_for_every_look)
{
    sim_begin();
    S.air[S.airs++] = (air_t){.kind = AIR_TONE, .hz = 2415000000., .dbfs = -20};
    S.air[S.airs++] = (air_t){.kind = AIR_TONE, .hz = 2470000000., .dbfs = -30};
    begin(2412000000u, 16000000, 40);
    LS_EQ_INT(ls_radio_iq_sweep(H, 2408000000u, 12000000, 7), LS_RADIO_OK);
    for (int k = 0; k < 14; k++) {
        ls_radio_look_t l;
        LS_EQ_INT(look(&l), LS_RADIO_OK);
        LS_EQ_INT(l.step, k % 7);
        LS_CHECK(l.center_hz == 2408000000u + 12000000u * (k % 7));
        for (int t = 0; t < 2; t++) {
            const double off = S.air[t].hz - (double)l.center_hz;
            if (fabs(off) > 7e6) continue;
            LS_CHECK_MSG(fabs(level(off, 16e6, l.pairs) - S.air[t].dbfs) < .3, "step %d, tone %d: %.2f", l.step, t, level(off, 16e6, l.pairs));
        }
    }
    LS_EQ_INT(ls_radio_iq_sweep(H, 1900000000u, 12000000, 7), LS_RADIO_ERR_UNSUPPORTED);
    LS_EQ_INT(ls_radio_iq_sweep(H, 2408000000u, 100000000, 7), LS_RADIO_ERR_UNSUPPORTED);
    /* after a retune nothing of the old centre comes */
    uint64_t got;
    LS_EQ_INT(ls_radio_iq_retune(H, 2470000000u, true, &got), LS_RADIO_OK);
    for (int k = 0; k < 4; k++) {
        ls_radio_look_t l;
        LS_EQ_INT(look(&l), LS_RADIO_OK);
        LS_CHECK(l.center_hz == 2470000000u);
        LS_CHECK(fabs(level(0, 16e6, l.pairs) + 30) < .5);
    }
    LS_EQ_INT(S.claims, 1);
    end();
    ALL_BACK();
}

LS_CASE(the_c5_brings_its_own_bands_rates_and_length)
{
    sim_begin();
    S.about = SIM_C5;
    S.noise_dbfs = -70;
    sim_c6_start();
    S.air[S.airs++] = (air_t){.kind = AIR_TONE, .hz = 5746000000., .dbfs = -20};
    S.air[S.airs++] = (air_t){.kind = AIR_TONE, .hz = 5221000000., .dbfs = -25};
    ANY_RATE = 20000000;
    ls_c6_sdr_tick();
    ls_radio_endpoint_info_t info;
    LS_EQ_INT(ls_radio_endpoint_get(LS_RADIO_ENDPOINT_COPROCESSOR, &info), LS_RADIO_OK);
    LS_EQ_STR(info.name, "ESP32-C5");
    LS_EQ_INT(info.frequency_range_count, 2);
    LS_EQ_INT(info.sample_rate_range_count, 6);
    LS_CHECK(info.sample_rate_ranges[0].min_hz == 4000000 && info.sample_rate_ranges[5].max_hz == 80000000);
    LS_EQ_INT(take_it(), LS_RADIO_OK);
    ANY_RATE = 16000000;
    LS_EQ_INT(set(5745000000u, 16000000, 40), LS_RADIO_ERR_UNSUPPORTED);     /* the C6's rate */
    LS_EQ_INT(set(5805000000u, 20000000, 40), LS_RADIO_ERR_UNSUPPORTED);
    LS_EQ_INT(set(3500000000u, 20000000, 40), LS_RADIO_ERR_UNSUPPORTED);
    /* Automatic gain: as asked at 2.4 GHz, a fixed step above 5.3, and the
       caller is told. */
    ls_radio_iq_config_t a, q = {.center_hz = 2440000000u, .sample_rate_hz = 20000000, .gain_mode = LS_RADIO_GAIN_AUTO};
    LS_EQ_INT(ls_radio_iq_configure(H, &q, &a), LS_RADIO_OK);
    LS_EQ_INT(a.gain_mode, LS_RADIO_GAIN_AUTO);
    LS_EQ_INT(a.bandwidth_hz, 18000000);
    q.center_hz = 5745000000u;
    LS_EQ_INT(ls_radio_iq_configure(H, &q, &a), LS_RADIO_OK);
    LS_EQ_INT(a.gain_mode, LS_RADIO_GAIN_MANUAL);
    LS_EQ_INT(a.gain_tenths_db, 400);
    LS_EQ_INT(ls_radio_iq_start(H), LS_RADIO_OK);
    ls_radio_look_t l;
    for (int k = 0; k < 6; k++) {
        LS_EQ_INT(look(&l), LS_RADIO_OK);
        LS_EQ_INT(l.pairs, 8192);
        LS_EQ_INT(l.gain_step, 40);
        LS_CHECK(l.center_hz == 5745000000u && l.sample_rate_hz == 20000000);
        LS_CHECK(fabs(level(1e6, 20e6, l.pairs) + 20) < .2);
    }
    /* 5180 to 5800 MHz in 32 steps. */
    LS_EQ_INT(ls_radio_iq_sweep(H, 5180000000u, 20000000, 32), LS_RADIO_OK);
    for (int k = 0; k < 64; k++) {
        LS_EQ_INT(look(&l), LS_RADIO_OK);
        LS_EQ_INT(l.step, k % 32);
        LS_EQ_INT(l.gain_step, 40);
        LS_CHECK(l.center_hz == 5180000000u + 20000000u * (uint64_t)(k % 32));
        for (int t = 0; t < 2; t++) {
            const double off = S.air[t].hz - (double)l.center_hz;
            if (fabs(off) < 8e6) LS_CHECK_MSG(fabs(level(off, 20e6, l.pairs) - S.air[t].dbfs) < .3, "step %d tone %d", l.step, t);
        }
    }
    LS_EQ_INT(ls_radio_iq_sweep(H, 2600000000u, 100000000, 30), LS_RADIO_ERR_UNSUPPORTED);   /* over the hole */
    /* Back to 2.4 GHz the wish for automatic gain is still there. */
    uint64_t got;
    LS_EQ_INT(ls_radio_iq_retune(H, 2440000000u, true, &got), LS_RADIO_OK);
    LS_EQ_INT(look(&l), LS_RADIO_OK);
    LS_CHECK(!S.radio.gain_forced);
    LS_EQ_INT(S.claims, 1);
    LS_EQ_INT(ls_radio_iq_stop(H), LS_RADIO_OK);
    ALL_BACK();
    S.bank_in_use = true;                                    /* less memory than a C6: said, nothing taken */
    LS_EQ_INT(ls_radio_iq_start(H), LS_RADIO_ERR_NO_MEMORY);
    LS_EQ_INT(S.claims, 1);
    ALL_BACK();
    end();
    /* The coprocessor itself refuses automatic gain up there, whoever asks. */
    const ls_c6sdr_hdr_t h = {.major = LS_C6SDR_MAJOR, .op = LS_C6SDR_RUN, .bytes = sizeof(ls_c6sdr_run_t), .seq = 1};
    const ls_c6sdr_run_t r = {.run = 7, .start_khz = 5745000, .rate_khz = 20000, .steps = 1, .pairs = 4096, .gain = LS_C6SDR_GAIN_AUTO, .until = 1};
    uint8_t m[sizeof(h) + sizeof(r)];
    memcpy(m, &h, sizeof(h)); memcpy(m + sizeof(h), &r, sizeof(r));
    S.bank_in_use = false;
    ls_c6sdr_message(&S.s, m, sizeof(m));
    LS_CHECK(!S.radio.taken);
}

LS_CASE(gain_steps_reach_the_samples)
{
    sim_begin();
    S.air[S.airs++] = (air_t){.kind = AIR_TONE, .hz = 2441000000., .dbfs = -40};
    begin(2440000000u, 16000000, 40);
    int real = 0;
    ls_radio_look_t l;
    LS_EQ_INT(ls_radio_iq_set_gain(H, LS_RADIO_GAIN_MANUAL, 600, &real), LS_RADIO_OK);
    LS_EQ_INT(real, 600);
    LS_EQ_INT(look(&l), LS_RADIO_OK);
    LS_EQ_INT(l.gain_step, 60);
    LS_CHECK(fabs(level(1e6, 16e6, l.pairs) + 20) < .3);     /* the made-up radio has 1 dB a step */
    LS_EQ_INT(ls_radio_iq_set_gain(H, LS_RADIO_GAIN_MANUAL, 5000, &real), LS_RADIO_OK);
    LS_EQ_INT(real, 790);
    end();
    ALL_BACK();
}

LS_CASE(a_lost_or_spoilt_piece_costs_its_look_and_nothing_else)
{
    for (int kind = 0; kind < 3; kind++) {
        sim_begin();
        S.noise_dbfs = -80;
        S.air[S.airs++] = (air_t){.kind = AIR_TONE, .hz = 2441250000., .dbfs = -20};
        if (kind == 0) S.drop_piece = 2 * PIECES + 2;
        if (kind == 1) S.spoil_piece = 2 * PIECES + 2;
        if (kind == 2) S.swap_piece = 2 * PIECES + 1;
        begin(2440000000u, 16000000, 40);
        int lost = 0;
        ls_radio_look_t l;
        for (int k = 0; k < 8; k++) {
            LS_EQ_INT(look(&l), LS_RADIO_OK);
            LS_CHECK(l.look != 2 || kind == 2);
            LS_CHECK(fabs(level(1250000, 16e6, l.pairs) + 20) < .15);
            lost = (int)l.lost;
        }
        LS_EQ_INT(lost, kind == 2 ? 0 : 1);
        ls_c6_sdr_status_t st;
        ls_c6_sdr_status(&st);
        LS_EQ_INT(st.bad_pieces, kind == 1);
        end();
        ALL_BACK();
    }
}

LS_CASE(a_second_of_nothing_is_survived)
{
    sim_begin();
    S.drop_from = 3 * PIECES + 2; S.drop_to = 7 * PIECES - 2;
    begin(2440000000u, 16000000, 40);
    ls_radio_look_t l;
    int got = 0;
    for (int k = 0; k < 20; k++) got += look(&l) == LS_RADIO_OK;
    LS_CHECK_MSG(got >= 19, "%d of 20 looks", got);
    LS_CHECK(l.lost >= 3);
    LS_EQ_INT(S.claims, 1);
    S.lose_credits = 5;
    for (int k = 0; k < 6; k++) LS_EQ_INT(look(&l), LS_RADIO_OK);
    end();
    ALL_BACK();
}

LS_CASE(the_coprocessor_dies_in_the_middle)
{
    sim_begin();
    S.dead_at_piece = 15;
    begin(2440000000u, 16000000, 40);
    ls_radio_look_t l;
    ls_radio_err_t e = LS_RADIO_OK;
    const uint64_t from = S.now;
    for (int k = 0; k < 20 && (e == LS_RADIO_OK || e == LS_RADIO_ERR_TIMEOUT); k++) e = look(&l);
    LS_EQ_INT(e, LS_RADIO_ERR_DISCONNECTED);
    LS_CHECK_MSG(S.now - from < 6000000, "took %u ms to notice", (unsigned)((S.now - from) / 1000));
    LS_CHECK(S.listening && S.pauses == 1 && S.resumes == 1);  /* at once, not when the app lets go */
    LS_CHECK(!ls_c6_sdr_pausing());
    ls_c6_sdr_tick();
    ls_c6_sdr_status_t st;
    ls_c6_sdr_status(&st);
    LS_CHECK(!st.registered);
    LS_EQ_STR(st.why, "the coprocessor does not answer");
    end();
    /* It comes back by itself later, and works, but nothing starts. */
    sim_c6_start();
    for (int k = 0; k < 8; k++) { sim_sleep(1000); ls_c6_sdr_tick(); }
    ls_c6_sdr_status(&st);
    LS_CHECK(st.registered && !st.running);
    LS_EQ_INT(S.claims, 1);
    begin(2440000000u, 16000000, 40);
    LS_EQ_INT(look(&l), LS_RADIO_OK);
    end();
    ALL_BACK();
}

LS_CASE(the_coprocessor_restarts_in_the_middle)
{
    sim_begin();
    S.restart_at_piece = 15;
    begin(2440000000u, 16000000, 40);
    ls_radio_look_t l;
    ls_radio_err_t e = LS_RADIO_OK;
    for (int k = 0; k < 20 && (e == LS_RADIO_OK || e == LS_RADIO_ERR_TIMEOUT); k++) e = look(&l);
    LS_EQ_INT(e, LS_RADIO_ERR_DISCONNECTED);
    ls_c6_sdr_status_t st;
    ls_c6_sdr_status(&st);
    LS_EQ_STR(st.why, "the coprocessor restarted");
    LS_EQ_INT(S.claims, 1);                                  /* the fresh one was never told to run */
    ALL_BACK();
    end();
    for (int k = 0; k < 4; k++) { sim_sleep(1000); ls_c6_sdr_tick(); }
    ls_c6_sdr_status(&st);
    LS_CHECK(st.registered && !st.running);
}

LS_CASE(the_p4_restarts_in_the_middle)
{
    sim_begin();
    begin(2440000000u, 16000000, 40);
    ls_radio_look_t l;
    LS_EQ_INT(look(&l), LS_RADIO_OK);
    LS_CHECK(S.radio.taken);
    /* Power gone: not one more word reaches the C6. */
    S.cable_cut = true;
    end();
    LS_CHECK(S.radio.taken);
    for (int k = 0; k < 24; k++) sim_sleep(100);
    LS_CHECK(!S.radio.taken);                                /* its own two seconds */
    LS_EQ_INT(S.restores, 1);
    ls_radio_endpoint_unregister(LS_RADIO_ENDPOINT_COPROCESSOR);
    S.cable_cut = false;
    ls_c6_sdr_init(&BOARD);
    ls_c6_sdr_tick();
    ls_c6_sdr_status_t st;
    ls_c6_sdr_status(&st);
    LS_CHECK(st.registered && !st.running);
    LS_EQ_INT(S.claims, 1);                                  /* nothing starts by itself */
    LS_CHECK(!ls_c6_sdr_pausing());
    /* A quicker restart finds the old run still on: it is told to stop. */
    begin(2440000000u, 16000000, 40);
    LS_EQ_INT(look(&l), LS_RADIO_OK);
    S.cable_cut = true;
    end();
    ls_radio_endpoint_unregister(LS_RADIO_ENDPOINT_COPROCESSOR);
    S.cable_cut = false;
    LS_CHECK(S.radio.taken);
    ls_c6_sdr_init(&BOARD);
    ls_c6_sdr_tick();
    LS_CHECK(!S.radio.taken);
    LS_EQ_INT(S.claims, 2);
    LS_EQ_INT(S.restores, 2);
}

LS_CASE(an_app_that_stops_reading_lets_the_radio_go)
{
    sim_begin();
    begin(2440000000u, 16000000, 40);
    ls_radio_look_t l;
    for (int k = 0; k < 3; k++) LS_EQ_INT(look(&l), LS_RADIO_OK);
    sim_sleep(4000);
    LS_CHECK(!S.radio.taken);
    LS_EQ_INT(S.restores, 1);
    /* The app comes back to it: the run goes on, without old samples. */
    for (int k = 0; k < 8; k++) LS_EQ_INT(look(&l), LS_RADIO_OK);
    ls_c6_sdr_status_t st;
    ls_c6_sdr_status(&st);
    LS_EQ_INT(st.restarts, 1);
    /* One that hangs for longer loses the run, and Remote ID hears again
       while it still hangs. */
    for (int k = 0; k < 7; k++) { sim_sleep(1000); ls_c6_sdr_tick(); }
    LS_CHECK(S.listening && !S.radio.taken && !ls_c6_sdr_pausing());
    LS_EQ_INT(look(&l), LS_RADIO_ERR_STOPPED);
    S.claim = LS_C6_SDR_ASK; S.who = "Remote ID";
    LS_EQ_INT(ls_radio_iq_stop(H), LS_RADIO_OK);
    LS_EQ_INT(ls_radio_iq_start(H), LS_RADIO_ERR_BUSY);      /* not behind its back */
    LS_CHECK(S.listening);
    end();
    ALL_BACK();
}

/* Whatever an old P4 firmware or a broken link sends: no radio is taken, and
   nothing here writes past its end. */
LS_CASE(rubbish_on_the_link_starts_nothing)
{
    sim_begin();
    ls_c6_sdr_tick();
    static uint8_t m[LS_C6SDR_MSG_MAX];
    for (int k = 0; k < 20000; k++) {
        const size_t n = sim_rand() % (k % 50 ? 200 : sizeof(m));
        for (size_t i = 0; i < n; i++) m[i] = (uint8_t)sim_rand();
        if (n > 8 && k % 4) {                                /* a header that fits, any op but a good RUN */
            m[0] = (uint8_t)(k % 8 ? LS_C6SDR_MAJOR : k);
            const uint16_t b = (uint16_t)(n - 8);
            memcpy(m + 2, &b, 2);
            if (k % 3) m[1] = (uint8_t)(k % 40);
        }
        ls_c6sdr_message(&S.s, m, n);
        ls_c6_sdr_rx(m, n);
        ls_c6sdr_step(&S.s);
        for (unsigned i = 0; i < S.out_n; i++) free(S.to_p4[i].m);
        S.out_n = 0;
    }
    LS_EQ_INT(S.claims, 0);
    LS_CHECK(S.listening && !ls_c6_sdr_pausing());
    begin(2440000000u, 16000000, 40);                        /* and it still works */
    ls_radio_look_t l;
    LS_EQ_INT(look(&l), LS_RADIO_OK);
    /* Rubbish between good pieces of a run. */
    for (int k = 0; k < 40; k++) {
        for (int j = 0; j < 50; j++) {
            const size_t n = 8 + sim_rand() % 600;
            for (size_t i = 0; i < n; i++) m[i] = (uint8_t)sim_rand();
            const ls_c6sdr_hdr_t h = {.major = LS_C6SDR_MAJOR, .op = LS_C6SDR_LOOK, .bytes = (uint16_t)(n - 8)};
            memcpy(m, &h, sizeof(h));
            ls_c6_sdr_rx(m, n);
        }
        LS_EQ_INT(look(&l), LS_RADIO_OK);
    }
    end();
    ALL_BACK();
}

LS_CASE(the_sd_card_shares_the_controller)
{
    /* A quarter second out of every third of a second belongs to the card. */
    sim_begin();
    S.noise_dbfs = -80;
    S.air[S.airs++] = (air_t){.kind = AIR_TONE, .hz = 2441250000., .dbfs = -20};
    S.stall_every = 333000; S.stall_len = 250000;
    begin(2440000000u, 40000000, 40);
    ls_radio_look_t l;
    const uint64_t from = S.now;
    for (int k = 0; k < 60; k++) {
        LS_EQ_INT(look(&l), LS_RADIO_OK);
        LS_CHECK(fabs(level(1250000, 40e6, l.pairs) + 20) < .15);
    }
    LS_EQ_INT(l.lost, 0);
    LS_EQ_INT(S.claims, 1);
    ls_note("with the card busy: %.0f looks a second", 60e6 / (double)(S.now - from));
    /* And one stall longer than the time that makes this side ask. */
    S.stall_every = 5000000; S.stall_len = 1800000;
    for (int k = 0; k < 400; k++) LS_CHECK(look(&l) == LS_RADIO_OK);
    ls_c6_sdr_status_t st;
    ls_c6_sdr_status(&st);
    LS_CHECK(st.running && S.claims == 1);
    end();
    ALL_BACK();
}

LS_CASE(refusals_leave_everything_as_it_was)
{
    sim_begin();
    ls_c6_sdr_tick();
    LS_EQ_INT(take_it(), LS_RADIO_OK);
    LS_EQ_INT(set(2440000000u, 20000000, 40), LS_RADIO_ERR_UNSUPPORTED);
    LS_EQ_INT(set(1850000000u, 16000000, 40), LS_RADIO_ERR_UNSUPPORTED);   /* not received by a C6 in anyone's test */
    LS_EQ_INT(set(2440000000u, 16000000, 40), LS_RADIO_OK);
    S.bank_in_use = true;
    LS_EQ_INT(ls_radio_iq_start(H), LS_RADIO_ERR_NO_MEMORY);
    LS_EQ_INT(S.claims, 0);
    ALL_BACK();
    S.bank_in_use = false;
    S.fail_tune = true;
    LS_EQ_INT(ls_radio_iq_start(H), LS_RADIO_OK);
    ls_radio_look_t l;
    ls_radio_err_t e = LS_RADIO_ERR_TIMEOUT;
    for (int k = 0; k < 8 && e == LS_RADIO_ERR_TIMEOUT; k++) e = look(&l);
    LS_EQ_INT(e, LS_RADIO_ERR_IO);                           /* tried a few times, then says so */
    end();
    ALL_BACK();
    S.fail_tune = false;
    /* The answer to RUN gets lost twice: still one run. */
    S.lose_run_answers = 2;
    const int claims = S.claims;
    const long sent = S.looks_msgs;
    begin(2440000000u, 16000000, 40);
    LS_EQ_INT(look(&l), LS_RADIO_OK);
    LS_EQ_INT(S.claims, claims + 1);
    LS_CHECK_MSG(S.looks_msgs - sent <= 4 * PIECES, "%ld pieces: recorded again for every repeat", S.looks_msgs - sent);
    end();
    /* Lost for good: the start fails and the C6 does not keep the radio. */
    S.lose_run_answers = 9;
    ls_c6_sdr_tick();
    LS_EQ_INT(take_it(), LS_RADIO_OK);
    LS_EQ_INT(set(2440000000u, 16000000, 40), LS_RADIO_OK);
    LS_EQ_INT(ls_radio_iq_start(H), LS_RADIO_ERR_TIMEOUT);
    ALL_BACK();
    end();
}

LS_CASE(background_listeners_are_paused_only_by_a_person)
{
    sim_begin();
    ls_c6_sdr_tick();
    LS_EQ_INT(take_it(), LS_RADIO_OK);
    LS_EQ_INT(set(2440000000u, 16000000, 40), LS_RADIO_OK);
    ls_c6_sdr_status_t st;
    S.claim = LS_C6_SDR_ASK; S.who = "Remote ID";
    LS_EQ_INT(ls_radio_iq_start(H), LS_RADIO_ERR_BUSY);
    ls_c6_sdr_status(&st);
    LS_EQ_STR(st.why, "in use by Remote ID");
    LS_CHECK(S.listening && S.pauses == 0 && S.claims == 0);
    ls_c6_sdr_consent();
    LS_EQ_INT(ls_radio_iq_start(H), LS_RADIO_OK);
    LS_CHECK(!S.listening && ls_c6_sdr_pausing());           /* what DRONES and WARDRIVE show */
    ls_c6_sdr_status(&st);
    const uint64_t since = st.paused_us;
    LS_CHECK(since != 0);
    sim_sleep(300);
    ls_c6_sdr_status(&st);
    LS_CHECK(st.paused_us == since || !st.paused_us);        /* the start, not the last look */
    LS_EQ_INT(ls_radio_iq_stop(H), LS_RADIO_OK);
    ALL_BACK();
    ls_c6_sdr_status(&st);
    LS_CHECK(!st.paused_us);
    LS_EQ_INT(ls_radio_iq_start(H), LS_RADIO_ERR_BUSY);      /* one yes, one start */
    ls_c6_sdr_consent();
    sim_sleep(31000);
    LS_EQ_INT(ls_radio_iq_start(H), LS_RADIO_ERR_BUSY);      /* an old yes is none */
    S.claim = LS_C6_SDR_NO; S.who = "the hotspot";
    ls_c6_sdr_consent();
    LS_EQ_INT(ls_radio_iq_start(H), LS_RADIO_ERR_BUSY);
    LS_EQ_INT(S.claims, 1);
    end();
}

LS_CASE(other_versions_show_no_receiver_and_touch_nothing)
{
    ls_c6_sdr_status_t st;
    sim_begin();                                             /* a released image: no such message */
    S.no_looks_code = true;
    const uint64_t from = S.now;
    unsigned asked = 0, before = 0;
    for (int k = 0; k < 300; k++) { before = S.in_n; ls_c6_sdr_tick(); asked += S.in_n > before; sim_sleep(1000); }
    ls_c6_sdr_status(&st);
    LS_CHECK(!st.answers && !st.registered && !st.older);
    LS_EQ_INT(take_it(), LS_RADIO_ERR_UNAVAILABLE);
    LS_CHECK_MSG(asked <= 12, "asked %u times in %u s", asked, (unsigned)((S.now - from) / 1000000));
    for (int v = 0; v < 3; v += 2) {                         /* another major version, below and above */
        sim_begin();
        S.major = (uint8_t)v;
        ls_c6_sdr_tick();
        ls_c6_sdr_status(&st);
        LS_CHECK(st.answers && !st.registered && st.older == (v == 0) && st.newer == (v == 2));
    }
    sim_begin();                                             /* first image: reports memory, takes no looks */
    S.about.caps = LS_C6SDR_CAP_MEMORY | LS_C6SDR_CAP_TRIAL;
    S.about.trial = 1;
    sim_c6_start();
    ls_c6_sdr_tick();
    ls_c6_sdr_status(&st);
    LS_CHECK(st.answers && !st.registered && st.trial);
    ls_c6sdr_memory_t m;
    LS_EQ_INT(ls_c6_sdr_memory(&m), LS_RADIO_OK);
    LS_CHECK(m.buffer_at != 0);
    LS_EQ_INT(ls_c6_sdr_confirm(), LS_RADIO_OK);
    LS_EQ_INT(S.confirms, 1);
    ls_c6_sdr_status(&st);
    LS_CHECK(!st.trial);
    LS_EQ_INT(S.claims, 0);
}

LS_CASE(no_stream_receiver_is_ever_given_looks)
{
    sim_begin();
    ls_c6_sdr_tick();
    const ls_radio_requirements_t stream = {.required_caps = LS_RADIO_RX_IQ_U8, .min_hz = 2440000000u, .max_hz = 2440000000u};
    LS_CHECK(!ls_radio_endpoint_available(&stream));
    ls_radio_session_t *h = NULL;
    LS_CHECK(ls_radio_acquire("fm", &stream, &h) != LS_RADIO_OK);
    LS_EQ_INT(take_it(), LS_RADIO_OK);
    LS_EQ_INT(set(2440000000u, 16000000, 40), LS_RADIO_OK);
    LS_EQ_INT(ls_radio_iq_start(H), LS_RADIO_OK);
    uint8_t b[64]; size_t n;
    LS_EQ_INT(ls_radio_iq_read(H, b, sizeof(b), 10, &n), LS_RADIO_ERR_UNSUPPORTED);
    end();
    ALL_BACK();
}

/* ---- one start for a new image ----------------------------------------- */
static struct {
    int boot, restarts, selections;
    bool other_ok, save_ok, read_failed, marked;
    ls_c6boot_count_t record;
} T;

static ls_c6boot_state_t t_load(void *c, ls_c6boot_count_t *count)
{
    (void)c;
    if (T.read_failed) return LS_C6_BOOT_UNREADABLE;
    *count = T.record;
    return T.marked ? LS_C6_BOOT_KEPT : LS_C6_BOOT_TRIAL;
}

static bool t_save(void *c, ls_c6boot_count_t count)
{
    (void)c;
    if (T.save_ok) T.record = count;
    return T.save_ok;
}

static bool t_other(void *c)
{
    (void)c;
    T.selections++;
    if (T.other_ok) T.boot = 0;
    return T.other_ok;
}

static bool t_keep(void *c)
{
    if (!t_save(c, (ls_c6boot_count_t){0})) return false;
    T.marked = true;
    T.boot = 1;
    return true;
}

static void t_restart(void *c) { (void)c; T.restarts++; }
static const ls_c6trial_ops_t TOPS = {.load = t_load, .save = t_save,
    .select_other = t_other, .keep = t_keep, .restart = t_restart};

static void trial_reset(bool marked)
{
    memset(&T, 0, sizeof(T));
    T.boot = 1;
    T.other_ok = T.save_ok = true;
    T.marked = marked;
}

LS_CASE(a_new_image_has_one_start_until_it_is_confirmed)
{
    ls_c6trial_t t;
    trial_reset(false);
    ls_c6trial_begin(&t, &TOPS, 1000, false);
    LS_EQ_INT(T.boot, 0);                                    /* a crash from here on starts the old image */
    /* An old P4 firmware: it links up and never confirms. */
    ls_c6trial_link(&t, 5000);
    ls_c6trial_tick(&t, 5000 + LS_C6TRIAL_LINK_MS - 1);
    LS_EQ_INT(T.restarts, 0);
    ls_c6trial_link(&t, 60000);                              /* a second link does not buy time */
    ls_c6trial_tick(&t, 5000 + LS_C6TRIAL_LINK_MS);
    LS_EQ_INT(T.restarts, 1);
    LS_EQ_INT(T.boot, 0);
    /* No link at all. */
    T.restarts = 0; T.boot = 1;
    ls_c6trial_begin(&t, &TOPS, 0, false);
    ls_c6trial_tick(&t, LS_C6TRIAL_START_MS - 1);
    LS_EQ_INT(T.restarts, 0);
    ls_c6trial_tick(&t, LS_C6TRIAL_START_MS);
    LS_EQ_INT(T.restarts, 1);
    /* Confirmed in time: stays, now and at the next start. */
    T.restarts = 0; T.boot = 1;
    ls_c6trial_begin(&t, &TOPS, 0, false);
    ls_c6trial_link(&t, 100);
    LS_CHECK(ls_c6trial_confirm(&t));
    LS_EQ_INT(T.boot, 1);
    ls_c6trial_tick(&t, 10000000);
    ls_c6trial_begin(&t, &TOPS, 0, false);
    ls_c6trial_tick(&t, 10000000);
    LS_CHECK(!t.on && T.restarts == 0 && T.boot == 1);
    /* Nothing to go back to: no restart loop. */
    trial_reset(false);
    T.other_ok = false;
    ls_c6trial_begin(&t, &TOPS, 0, false);
    ls_c6trial_tick(&t, 10000000);
    LS_CHECK(t.no_way_back && T.restarts == 0 && T.boot == 1);
    LS_CHECK(!ls_c6trial_confirm(&t));                       /* could not be written: not confirmed */
}


LS_CASE(kept_image_retries_twice_then_selects_the_forwarder)
{
    ls_c6trial_t t;
    trial_reset(true);
    for (int attempt = 1; attempt <= 3; attempt++) {
        ls_c6trial_begin(&t, &TOPS, 0, false);
        LS_EQ_INT(T.record.starts, attempt);
        LS_CHECK(T.record.pending);
        LS_CHECK(ls_c6boot_tick(&t, LS_C6TRIAL_START_MS - 1, 0));
        LS_EQ_INT(T.restarts, attempt - 1);
        LS_CHECK(!ls_c6boot_tick(&t, LS_C6TRIAL_START_MS, 0));
        LS_CHECK(!T.record.pending);
        LS_EQ_INT(T.restarts, attempt);
        LS_EQ_INT(T.boot, attempt < 3);
    }
    LS_EQ_INT(T.selections, 1);
}

LS_CASE(only_faults_count_when_the_previous_start_was_interrupted)
{
    ls_c6trial_t t;
    trial_reset(true);
    for (int i = 0; i < 6; i++) {
        ls_c6trial_begin(&t, &TOPS, 0, false);
        LS_EQ_INT(T.record.starts, 1);
        LS_EQ_INT(T.restarts, 0);
    }
    ls_c6trial_begin(&t, &TOPS, 0, true);
    LS_EQ_INT(T.record.starts, 2);
    ls_c6trial_begin(&t, &TOPS, 0, true);
    LS_EQ_INT(T.record.starts, 3);
    ls_c6trial_begin(&t, &TOPS, 0, true);
    LS_EQ_INT(T.boot, 0);
    LS_EQ_INT(T.restarts, 1);
}

LS_CASE(hosted_link_clears_the_count_only_after_it_has_had_time_to_work)
{
    ls_c6trial_t t;
    trial_reset(true);
    T.record.starts = 2;
    ls_c6trial_begin(&t, &TOPS, 0, false);
    LS_EQ_INT(T.record.starts, 3);
    LS_CHECK(ls_c6boot_tick(&t, 2000 + LS_C6_BOOT_GOOD_MS - 1, 2000));
    LS_EQ_INT(T.record.starts, 3);
    LS_CHECK(!ls_c6boot_tick(&t, 2000 + LS_C6_BOOT_GOOD_MS, 2000));
    LS_EQ_INT(T.record.starts, 0);
    LS_CHECK(!T.record.pending);
    LS_EQ_INT(T.restarts, 0);
    ls_c6trial_begin(&t, &TOPS, 0, false);
    LS_EQ_INT(T.record.starts, 1);
    LS_EQ_INT(T.boot, 1);
}

LS_CASE(boot_record_failures_and_missing_return_slot_do_not_create_restart_loops)
{
    ls_c6trial_t t;
    trial_reset(true);
    T.read_failed = true;
    ls_c6trial_begin(&t, &TOPS, 0, false);
    LS_CHECK(!t.on && T.boot == 1);
    LS_CHECK(!ls_c6boot_tick(&t, LS_C6TRIAL_START_MS, 0));
    LS_EQ_INT(T.restarts, 0);

    trial_reset(false);
    T.save_ok = false;
    ls_c6trial_begin(&t, &TOPS, 0, false);
    LS_CHECK(!ls_c6trial_confirm(&t));
    LS_EQ_INT(T.boot, 0);

    trial_reset(true);
    T.save_ok = false;
    ls_c6trial_begin(&t, &TOPS, 0, false);
    LS_CHECK(!ls_c6boot_tick(&t, LS_C6TRIAL_START_MS, 0));
    LS_CHECK(T.boot == 1 && T.restarts == 0);
    T.save_ok = true;
    ls_c6trial_begin(&t, &TOPS, 0, false);
    T.save_ok = false;
    LS_CHECK(!ls_c6boot_tick(&t, LS_C6TRIAL_START_MS, 0));
    LS_CHECK(T.record.pending && T.restarts == 0);
    LS_EQ_INT(T.record.starts, 1);

    T.save_ok = true;
    T.other_ok = false;
    T.record = (ls_c6boot_count_t){.starts = 2};
    ls_c6trial_begin(&t, &TOPS, 0, false);
    LS_CHECK(!ls_c6boot_tick(&t, LS_C6TRIAL_START_MS, 0));
    LS_CHECK(T.boot == 1 && T.restarts == 0);
    LS_EQ_INT(T.selections, 1);
    ls_c6trial_begin(&t, &TOPS, 0, false);
    LS_EQ_INT(T.selections, 2);
    LS_CHECK(!ls_c6boot_tick(&t, 2000 + LS_C6_BOOT_GOOD_MS, 2000));
    LS_EQ_INT(T.record.starts, 0);
    LS_EQ_INT(T.restarts, 0);
}

LS_CASE(a_healthy_link_retries_a_failed_count_clear)
{
    ls_c6trial_t t;
    trial_reset(true);
    T.record.starts = 1;
    ls_c6trial_begin(&t, &TOPS, 0, false);
    T.save_ok = false;
    LS_CHECK(ls_c6boot_tick(&t, 2000 + LS_C6_BOOT_GOOD_MS, 2000));
    LS_CHECK(T.record.pending);
    LS_EQ_INT(T.record.starts, 2);
    T.save_ok = true;
    LS_CHECK(!ls_c6boot_tick(&t, 3000 + LS_C6_BOOT_GOOD_MS, 2000));
    LS_CHECK(!T.record.pending);
    LS_EQ_INT(T.record.starts, 0);
    LS_EQ_INT(T.restarts, 0);
}

LS_CASE(ten_bit_samples_survive_the_trip)
{
    for (int a = -512; a < 512; a++) {
        const int16_t v[8] = {(int16_t)a, (int16_t)(-a - 1), 511, -512, 0, (int16_t)a, -1, (int16_t)(a ^ 1)};
        uint8_t p[10]; int16_t b[8];
        ls_c6sdr_pack10(p, v);
        ls_c6sdr_unpack10(b, p);
        for (int i = 0; i < 8; i++) LS_EQ_INT(b[i], v[i] * 64);
    }
}

static unsigned arm_cost;
static int armed_capture(void *ctx, uint32_t rate, unsigned n, const uint32_t **words, uint32_t *at)
{
    S.c6 += arm_cost;
    int32_t remaining = (int32_t)(*at - (uint32_t)S.c6);
    if (remaining > 0) S.c6 += remaining;
    return c6_capture(ctx, rate, n, words, at);
}

LS_CASE(register_setup_precedes_the_requested_edge_but_late_samples_still_fail)
{
    sim_begin();
    begin(2440000000u, 16000000, 40);
    ls_c6sdr_hw_t hw = C6_HW;
    hw.arm_us = 200;
    hw.capture = armed_capture;
    S.s.hw = &hw;
    ls_radio_look_t l;
    arm_cost = 27;
    uint32_t first = (uint32_t)S.c6 + 60000;
    LS_EQ_INT(ls_radio_iq_timing(H, true, first, 0, 0), LS_RADIO_OK);
    LS_EQ_INT(look(&l), LS_RADIO_OK);
    LS_EQ_INT(l.device_us, first);
    arm_cost = 221;
    LS_EQ_INT(ls_radio_iq_timing(H, true, (uint32_t)S.c6 + 60000, 0, 0), LS_RADIO_OK);
    LS_EQ_INT(look(&l), LS_RADIO_ERR_IO);
    LS_EQ_INT(S.s.stats.late_us, 21);
    end();
    S.s.hw = &C6_HW;
    ALL_BACK();
}

LS_CASE(device_deadlines_wrap_and_no_late_or_extra_look_is_returned)
{
    sim_begin();
    S.now = S.c6 = UINT32_MAX - 30000ULL;
    begin(2440000000u, 16000000, 40);
    ls_radio_look_t l;
    uint32_t first = (uint32_t)S.c6 + 60000;
    LS_EQ_INT(ls_radio_iq_timing(H, true, first, 0, 0), LS_RADIO_OK);
    LS_EQ_INT(look(&l), LS_RADIO_OK);
    LS_EQ_INT(l.device_us, first);
    size_t got;
    LS_EQ_INT(ls_radio_iq_read_look(H, IQ[0], SIM_PAIRS, 50, &got, &l), LS_RADIO_ERR_TIMEOUT);
    first = (uint32_t)S.c6 + 60000;
    LS_EQ_INT(ls_radio_iq_timing(H, true, first, 40000, 0), LS_RADIO_OK);
    for (int i=0; i<3; i++) {
        LS_EQ_INT(look(&l), LS_RADIO_OK);
        LS_EQ_INT(l.device_us, first + i*40000u);
    }
    LS_EQ_INT(ls_radio_iq_timing(H, true, (uint32_t)S.c6-1, 0, 0), LS_RADIO_OK);
    LS_EQ_INT(look(&l), LS_RADIO_ERR_IO);
    end();
    ALL_BACK();
}

#include "c6_client.h"
#include "esp_timer.h"
LS_CASE(mailbox_has_one_owner_and_releases_an_abandoned_view)
{
    sim_begin();
    ls_c6_sdr_tick();
    ls_shim_time_set(1000000);
    LS_CHECK(!ls_c6_serve());
    lap_c6_plan_t p={.center_hz=2414000000u,.steps=3,.step_hz=28000000,.rate_hz=80000000,.gain=40};
    LS_EQ_INT(ls_c6_request(C6_FALLS,&p),0);
    LS_EQ_INT(ls_c6_request(C6_SWEEP,&p),LAP_RX_EBUSY);
    for(unsigned i=0;i<6;i++){
        lap_c6_look_t l;
        int n=0;
        for(int j=0;j<5 && !n;j++){
            LS_CHECK(ls_c6_serve());
            n=ls_c6_poll(C6_FALLS,IQ[0],&l);
        }
        LS_EQ_INT(n,LAP_C6_PAIRS);
        LS_CHECK(l.center_hz==p.center_hz+i%3*p.step_hz);
    }
    ls_c6_close(C6_SWEEP);
    LS_CHECK(ls_c6_serve());
    ls_shim_time_advance(3100000);
    LS_CHECK(!ls_c6_serve());
    ALL_BACK();
    p.steps=20;
    LS_EQ_INT(ls_c6_request(0,&p),LAP_RX_EINVAL);
}

LS_CASE(an_active_view_gives_back_the_radio_if_only_control_replies_arrive)
{
    sim_begin();
    ls_c6_sdr_tick();
    ls_shim_time_set(1000000);
    LS_CHECK(!ls_c6_serve());
    S.drop_from=0;S.drop_to=1000000;
    lap_c6_plan_t p={.center_hz=2414000000u,.steps=3,.step_hz=28000000,.rate_hz=80000000,.gain=42,.jitter_us=500};
    LS_EQ_INT(ls_c6_request(C6_FALLS,&p),0);
    lap_c6_look_t l;
    int n=0;
    for(int k=0;k<65 && !n;k++){
        LS_CHECK(ls_c6_serve());
        n=ls_c6_poll(C6_FALLS,IQ[0],&l);
        if(k<60)LS_EQ_INT(n,0);
        ls_shim_time_advance(50000);
    }
    LS_CHECK(S.looks_msgs>=3*PIECES);
    LS_EQ_INT(n,LAP_RX_EIO);
    LS_CHECK(!ls_c6_serve());
    ALL_BACK();
    S.drop_to=0;
    LS_EQ_INT(ls_c6_request(C6_SWEEP,&p),0);
    LS_CHECK(ls_c6_serve());
    LS_EQ_INT(ls_c6_poll(C6_SWEEP,IQ[0],&l),LAP_C6_PAIRS);
    ls_c6_close(C6_SWEEP);
    LS_CHECK(!ls_c6_serve());
    ALL_BACK();
}

LS_CASE(lost_scheduled_look_releases_wireless_even_while_the_app_polls)
{
    sim_begin();
    ls_c6_sdr_tick();
    ls_shim_time_set(1000000);
    LS_CHECK(!ls_c6_serve());
    S.drop_from=0; S.drop_to=1000000;
    lap_c6_plan_t p={.center_hz=2150000000u,.steps=1,.rate_hz=16000000,.gain=49,
                     .timed=1,.first_us=(uint32_t)S.c6+60000};
    LS_EQ_INT(ls_c6_request(0,&p),0);
    lap_c6_look_t look;
    int n=0;
    for(int i=0; i<70 && !n; i++){
        LS_CHECK(ls_c6_serve());
        n=ls_c6_poll(0,IQ[0],&look);
        ls_shim_time_advance(50000);
    }
    LS_CHECK(S.looks_msgs>=PIECES);
    LS_EQ_INT(n,LAP_RX_EIO);
    LS_CHECK(!ls_c6_serve());
    ALL_BACK();
}

LS_CASE(one_shot_lends_only_until_delivery)
{
    const unsigned delivered = ls_c6_delivered();
    sim_begin();
    ls_c6_sdr_tick();
    ls_c6_serve();
    lap_c6_plan_t p={.center_hz=2150000000u,.steps=1,.rate_hz=16000000,.gain=49,
                     .timed=1,.first_us=(uint32_t)S.c6+60000};
    LS_EQ_INT(ls_c6_request(0,&p),0);
    for(int i=0;i<5;i++)ls_c6_serve();
    ALL_BACK();
    lap_c6_look_t l;
    LS_EQ_INT(ls_c6_poll(0,IQ[0],&l),LAP_C6_PAIRS);
    LS_EQ_INT(l.device_us,p.first_us);
    LS_EQ_INT(ls_c6_poll(0,IQ[0],&l),LAP_RX_EAGAIN);
    LS_EQ_INT(ls_c6_delivered(),delivered+1);
    LS_CHECK(!ls_c6_serve());
    ALL_BACK();
}

LS_CASE(tone_uses_maximum_attenuation_for_zeroed_calibration)
{
    for (unsigned db = 16; db <= 20; ++db) {
        LS_EQ_INT(ls_c6sdr_tone_qdb(db*4, 1, 0, 0, 0, 0, 0), 127);
        for (unsigned q = 1; q < 256; ++q) {
            const int expected = q >= db*4 && q < 128 ? (int)q : -1;
            LS_EQ_INT(ls_c6sdr_tone_qdb(db*4, 1, 0, q, 0, 0, 0), expected);
        }
    }
    LS_EQ_INT(ls_c6sdr_tone_qdb(80, 0, 0, 0, 0, 0, 0), -1);
    LS_EQ_INT(ls_c6sdr_tone_qdb(80, 1, 1, 0, 0, 0, 0), -1);
    LS_EQ_INT(ls_c6sdr_tone_qdb(80, 1, 0, 0, 1, 0, 0), -1);
    LS_EQ_INT(ls_c6sdr_tone_qdb(80, 1, 0, 0, 0, 1, 0), -1);
    LS_EQ_INT(ls_c6sdr_tone_qdb(80, 1, 0, 0, 0, 0, 1), -1);
}

static lap_c6_tx_t tx_setup(void)
{
    sim_begin();
    S.about.caps |= LS_C6SDR_CAP_TX;
    sim_c6_start();
    ls_c6_sdr_tick();
    ls_c6_serve();
    return (lap_c6_tx_t){.channel=1,.steps=1,.dwell_us=10000,.repeats=1,.backoff_db=20};
}
static int send_plan(lap_c6_tx_t p,lap_c6_result_t *r)
{
    int e=ls_c6_send(3,&p);
    if(e)return e;
    ls_c6_serve();
    return ls_c6_result(3,r);
}
static int slow_claim(void *ctx)
{
    S.c6 += LS_C6_TX_LEASE + 10000;
    return c6_claim(ctx);
}
static bool fresh_pulse(void *ctx, uint32_t run)
{
    (void)ctx;
    return !S.drop_pulses && run == S.s.plan.run;
}
LS_CASE(slow_wifi_handoff_requires_a_new_heartbeat)
{
    for (int k=0; k<3; k++) {
        lap_c6_tx_t a=tx_setup();
        ls_c6sdr_hw_t hw=C6_HW;
        hw.claim=slow_claim;
        hw.tx_ready=k ? fresh_pulse : NULL;
        S.s.hw=&hw;
        S.drop_pulses=k==1;
        struct {ls_c6sdr_hdr_t h;ls_c6sdr_tx_t t;} m={0};
        m.h=(ls_c6sdr_hdr_t){LS_C6SDR_MAJOR,LS_C6SDR_TX,sizeof(m.t),27};
        m.t.boot=S.s.about.boot;m.t.run=27;
        memcpy(&m.t.wave,&a,sizeof(a));
        m.t.sum=ls_c6sdr_sum(0,&m.t,offsetof(ls_c6sdr_tx_t,sum));
        ls_c6sdr_message(&S.s,&m,sizeof(m));
        LS_EQ_INT(ls_c6sdr_step(&S.s),k==2);
        LS_EQ_INT(S.tones,k==2);
        if (k==2) {
            m.h=(ls_c6sdr_hdr_t){LS_C6SDR_MAJOR,LS_C6SDR_STOP,0,27};
            ls_c6sdr_message(&S.s,&m,sizeof(m.h));
        }
        LS_EQ_INT(S.s.stats.error,k==2?LS_C6SDR_E_STOPPED:LS_C6SDR_E_LEASE);
        LS_CHECK(!S.carrier && !S.s.claimed);
        S.s.hw=&C6_HW;
    }
}
LS_CASE(burst_wrap_sweep_return_and_cooldown)
{
    lap_c6_tx_t p=tx_setup();
    S.c6=S.now=UINT32_MAX-20000ull;
    p.first_us=30000;
    p.steps=13;p.listen=1;
    lap_c6_result_t r;
    LS_EQ_INT(send_plan(p,&r),1);
    LS_EQ_INT(S.tones,13);
    LS_EQ_INT(r.bursts,13);
    LS_EQ_INT(S.channel,13);
    LS_EQ_INT(S.backoff,20);
    LS_EQ_INT(r.first_us,30000);
    LS_EQ_INT(r.rx_us-r.off_us,3500);
    lap_c6_look_t l;
    LS_EQ_INT(ls_c6_poll(3,IQ[0],&l),16380);
    LS_EQ_INT(l.device_us,r.rx_us);
    LS_CHECK(l.center_hz==2472000000u);
    LS_CHECK(!S.carrier);
    p.first_us=0;
    LS_EQ_INT(send_plan(p,&r),LAP_RX_EBUSY);
    ALL_BACK();
}
LS_CASE(memory_envelope_and_owner_stop)
{
    lap_c6_tx_t p=tx_setup();
    p.count=32;p.dwell_us=1024;p.repeats=3;p.envelope[31]=17;
    lap_c6_result_t r;
    LS_EQ_INT(ls_c6_send(3,&p),0);
    LS_EQ_INT(ls_c6_send(4,&p),LAP_RX_EBUSY);
    ls_c6_close(3);
    ls_c6_serve();
    LS_EQ_INT(S.tones,0);
    LS_EQ_INT(send_plan(p,&r),1);
    LS_EQ_INT(S.tones,3);
    LS_EQ_INT(S.points,96);
    LS_EQ_INT(S.extra,17);
    LS_CHECK(!S.carrier);
    ALL_BACK();
}
static int slow_last_point(void *ctx, unsigned extra)
{
    int e=sim_point(ctx,extra);
    if (S.points==31) S.c6+=2400;
    return e;
}
LS_CASE(envelope_switches_off_before_returning_to_the_queue)
{
    for(int late=0;late<2;late++){
        lap_c6_tx_t a=tx_setup();
        a.count=31;a.dwell_us=992;
        ls_c6sdr_hw_t hw=C6_HW;
        if(late)hw.attenuate=slow_last_point;
        S.s.hw=&hw;
        struct {ls_c6sdr_hdr_t h;ls_c6sdr_tx_t t;} m={0};
        m.h=(ls_c6sdr_hdr_t){LS_C6SDR_MAJOR,LS_C6SDR_TX,sizeof(m.t),14};
        m.t.boot=S.s.about.boot;m.t.run=14;
        memcpy(&m.t.wave,&a,sizeof(a));
        m.t.sum=ls_c6sdr_sum(0,&m.t,offsetof(ls_c6sdr_tx_t,sum));
        ls_c6sdr_message(&S.s,&m,sizeof(m));
        LS_CHECK(!ls_c6sdr_step(&S.s));
        LS_CHECK(!S.carrier && !S.s.claimed);
        LS_EQ_INT(S.points,31);
        LS_EQ_INT(S.s.report.status,late?LS_C6SDR_E_RADIO:LS_C6SDR_OK);
        LS_EQ_INT(S.s.report.bursts,!late);
        if(!late)LS_EQ_INT(S.s.report.off_us-S.s.report.first_us,992);
        S.s.hw=&C6_HW;
    }
}
LS_CASE(tx_link_loss_stop_and_fault)
{
    for(int k=0;k<6;k++){
        lap_c6_tx_t a=tx_setup();
        a.dwell_us=50000;a.repeats=5;
        ls_c6sdr_wave_t w;
        memcpy(&w,&a,sizeof(w));
        uint32_t cancel=0;
        S.fail_tx=k==0;
        S.drop_pulses=k==1;
        if(k==2)S.cancel_at_tone=&cancel;
        S.drop_report=k==3;
        if(k==4)w.first_us=(uint32_t)S.c6-1;
        if(k==5)S.claim=LS_C6_SDR_NO;
        ls_c6sdr_report_t r;
        LS_CHECK(ls_c6_sdr_send(&w,&r,NULL,NULL,&cancel,0)!=LS_RADIO_OK);
        LS_EQ_INT(S.tones,k>=4?0:k==1?2:k==3?5:1);
        LS_CHECK(!S.carrier);
        ALL_BACK();
    }
}
LS_CASE(c6_rechecks_wire_before_claim)
{
    lap_c6_tx_t a=tx_setup();
    for(unsigned i=0;i<13;i++){
        struct {ls_c6sdr_hdr_t h;ls_c6sdr_tx_t t;} msg={0};
        ls_c6sdr_tx_t *t=&msg.t;
        t->boot=S.s.about.boot;t->run=i+1;
        msg.h=(ls_c6sdr_hdr_t){LS_C6SDR_MAJOR,LS_C6SDR_TX,sizeof(*t),t->run};
        memcpy(&t->wave,&a,sizeof(a));
        switch(i){
        case 0:t->wave.channel=14;break;
        case 1:t->wave.channel=0;break;
        case 2:t->wave.channel=13;t->wave.steps=2;break;
        case 3:t->wave.channel=255;t->wave.steps=255;break;
        case 4:t->wave.repeats=0;break;
        case 5:t->wave.dwell_us=0;break;
        case 6:t->wave.backoff_db=15;break;
        case 7:t->wave.count=33;break;
        case 8:t->wave.dwell_us=50000;t->wave.repeats=6;break;
        case 9:t->boot++;break;
        case 10:t->wave.count=1;t->wave.envelope[0]=25;t->wave.dwell_us=32;break;
        case 11:msg.h.bytes--;break;
        }
        t->sum=ls_c6sdr_sum(0,t,offsetof(ls_c6sdr_tx_t,sum))+(i==12);
        ls_c6sdr_message(&S.s,&msg,sizeof(msg));
        LS_CHECK(!ls_c6sdr_step(&S.s));
        LS_EQ_INT(S.claims,0);
        LS_EQ_INT(S.tones,0);
    }
}

LS_CASE(packet_bytes_stay_in_the_data_field)
{
    lap_c6_tx_t p=tx_setup();
    p.backoff_db=0;p.dwell_us=0;p.packet_bytes=32;p.power_dbm=2;p.repeats=3;
    for(unsigned i=0;i<32;i++)p.payload[i]=(uint8_t)(255-i);
    lap_c6_result_t r;
    p.channel=12;
    LS_EQ_INT(send_plan(p,&r),LAP_RX_ERANGE);
    p.channel=11;p.power_dbm=10;
    LS_EQ_INT(send_plan(p,&r),LAP_RX_ERANGE);
    p.power_dbm=2;p.packet_bytes=33;
    LS_EQ_INT(send_plan(p,&r),LAP_RX_ERANGE);
    p.packet_bytes=32;
    LS_EQ_INT(send_plan(p,&r),1);
    LS_EQ_INT(S.packets,3);
    LS_EQ_INT(S.tones,0);
    LS_CHECK(!memcmp(S.payload,p.payload,32));
    ALL_BACK();
}

#include "../../app-sdk/lib/lap_c6_envelope.h"
LS_CASE(measured_envelope_rejects_noise_clip_and_mistuning)
{
    lap_c6_tx_t p=tx_setup();
    lap_c6_look_t l={.rate_hz=16000000,.center_hz=2412000000u,.pairs=LAP_C6_PAIRS};
    static int16_t raw[2*LAP_C6_PAIRS];
    for(int i=0;i<2*LAP_C6_PAIRS;i++)raw[i]=100;
    LS_CHECK(!lap_c6_envelope(&p,raw,&l,NULL));
    for(int i=0;i<1024;i++)raw[1024+i]=-1000;
    l.clipped=1;
    LS_CHECK(!lap_c6_envelope(&p,raw,&l,NULL));
    l.clipped=0;l.center_hz++;
    LS_CHECK(!lap_c6_envelope(&p,raw,&l,NULL));
    l.center_hz--;
    float span;
    LS_CHECK(lap_c6_envelope(&p,raw,&l,&span));
    LS_CHECK(fabsf(span-20)<0.1f);
    LS_EQ_INT(p.envelope[1],0);
    LS_EQ_INT(p.envelope[2],20);
    lap_c6_result_t r;
    LS_EQ_INT(send_plan(p,&r),1);
    LS_EQ_INT(S.points,31);
    LS_CHECK(!S.carrier);
    ALL_BACK();
}

LS_CASE(malformed_or_late_pulse_cannot_extend_tx)
{
    for(int k=0;k<3;k++){
        lap_c6_tx_t a=tx_setup();
        struct {ls_c6sdr_hdr_t h;ls_c6sdr_tx_t t;} m={0};
        m.h=(ls_c6sdr_hdr_t){LS_C6SDR_MAJOR,LS_C6SDR_TX,sizeof(m.t),27};
        m.t.boot=S.s.about.boot;m.t.run=27;
        memcpy(&m.t.wave,&a,sizeof(a));
        m.t.sum=ls_c6sdr_sum(0,&m.t,offsetof(ls_c6sdr_tx_t,sum));
        ls_c6sdr_message(&S.s,&m,sizeof(m));
        LS_CHECK(ls_c6sdr_step(&S.s) && S.carrier);
        m.h=(ls_c6sdr_hdr_t){LS_C6SDR_MAJOR,LS_C6SDR_PULSE,k==1?1:0,27};
        if(k==2)S.c6+=LS_C6_TX_LEASE;
        ls_c6sdr_message(&S.s,&m,k?sizeof(m.h):2);
        LS_CHECK(!S.carrier && !S.s.transmitting);
        ALL_BACK();
    }
}

LS_CASE(four_pairs_take_one_packet_and_no_extra_credit)
{
    sim_begin();
    ls_c6_sdr_tick();
    LS_EQ_INT(take_it(),LS_RADIO_OK);
    LS_EQ_INT(set(2440000000u,16000000,-1),LS_RADIO_OK);
    LS_EQ_INT(ls_c6_sdr_limit(3,1),LS_RADIO_ERR_INVALID);
    LS_EQ_INT(ls_c6_sdr_limit(4,1),LS_RADIO_OK);
    LS_EQ_INT(ls_radio_iq_start(H),LS_RADIO_OK);
    LS_EQ_INT(ls_c6_sdr_limit(8,2),LS_RADIO_ERR_BUSY);
    ls_radio_look_t l;
    size_t n = 0;
    LS_EQ_INT(ls_radio_iq_read_look(H,IQ[0],4,500,&n,&l),LS_RADIO_OK);
    LS_EQ_INT(n,4);
    LS_EQ_INT(l.pairs,4);
    sim_sleep(100);
    end();
    ls_c6sdr_stats_t a;
    LS_EQ_INT(ls_c6_sdr_stats(&a),LS_RADIO_OK);
    LS_EQ_INT(a.tuned,1);
    LS_EQ_INT(a.valid,1);
    LS_EQ_INT(a.queued,1);
    LS_EQ_INT(a.sent,1);
    ls_c6_sdr_status_t b;
    ls_c6_sdr_status(&b);
    LS_EQ_INT(b.pieces,1);
    LS_EQ_INT(b.looks,1);
    LS_EQ_INT(b.reads,1);
    ALL_BACK();
}
