#include "ls_test.h"
#include "fm_dsp.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

static fm_dsp_t dsp;
static uint8_t iq[4096];
static int16_t audio[8192];

/* Bench measurements on a T-Display-P4 with an RTL-SDR, demod_noise as the
   code sees it: a strong local broadcast 0.28..0.59, dead air 0.81..0.97.
   The cases use those numbers rather than invented ones, because the defect
   this replaced was a test that drove iq_block_peak at 0.30 and 1.00 while
   the hardware never produced more than 0.07. */
#define NFM_SIGNAL  0.47f
#define NFM_HISS    0.90f

LS_CASE(nfm_squelch_rejects_retune_and_short_spikes)
{
    fm_dsp_init(&dsp);
    dsp.demod_noise = NFM_SIGNAL;
    /* The settle window after a retune holds it shut whatever it hears. */
    LS_CHECK(!fm_nfm_squelch(&dsp, 30, 1024));
    LS_CHECK(!fm_nfm_squelch(&dsp, 30, 1024));
    LS_CHECK(!fm_nfm_squelch(&dsp, 30, 1024));
    dsp.demod_noise = NFM_HISS;
    LS_CHECK(!fm_nfm_squelch(&dsp, 30, 1024));
    dsp.demod_noise = NFM_SIGNAL;
    LS_CHECK(!fm_nfm_squelch(&dsp, 30, 1024));
    LS_CHECK(fm_nfm_squelch(&dsp, 30, 1024));
    /* Hiss now has to be sustained to shut it, so one block does not. */
    dsp.demod_noise = NFM_HISS;
    LS_CHECK(fm_nfm_squelch(&dsp, 30, 1024));
    fm_dsp_init(&dsp);
    dsp.demod_noise = NFM_SIGNAL;
    LS_CHECK(!fm_nfm_squelch(&dsp, 30, 1024));
}

LS_CASE(one_noisy_block_inside_a_transmission_does_not_chop_the_audio)
{
    /* The chop, as a case. A solid signal with an occasional noisy block used
       to shut the squelch on that block and then need another 64 ms qualify
       window to reopen, and the player splices a silence in for every gap.
       Hardware showed about 1.6 of those a second on a clean broadcast. */
    fm_dsp_init(&dsp);
    dsp.squelch_settle_samples = 0;
    dsp.demod_noise = NFM_SIGNAL;
    int open = 0;
    for (int i = 0; i < 8; i++) open = fm_nfm_squelch(&dsp, 30, 1024);
    LS_CHECK(open);

    for (int i = 0; i < 6; i++) {
        dsp.demod_noise = NFM_HISS;            /* one bad block */
        LS_CHECK_MSG(fm_nfm_squelch(&dsp, 30, 1024),
                     "a single noisy block shut the squelch at spike %d", i);
        dsp.demod_noise = NFM_SIGNAL;          /* and the signal is back */
        LS_CHECK(fm_nfm_squelch(&dsp, 30, 1024));
    }
}

LS_CASE(sustained_hiss_still_closes_it)
{
    /* Hysteresis must not become a latch: when the transmission really ends,
       the squelch has to shut rather than hold the hiss open. */
    fm_dsp_init(&dsp);
    dsp.squelch_settle_samples = 0;
    dsp.demod_noise = NFM_SIGNAL;
    int open = 0;
    for (int i = 0; i < 8; i++) open = fm_nfm_squelch(&dsp, 30, 1024);
    LS_CHECK(open);

    dsp.demod_noise = NFM_HISS;
    for (int i = 0; i < 40 && open; i++) open = fm_nfm_squelch(&dsp, 30, 1024);
    LS_CHECK_MSG(!open, "sustained hiss never closed the squelch");
}

LS_CASE(the_default_gate_sits_between_measured_signal_and_measured_hiss)
{
    /* The whole defect in one case: at the shipped default, a real signal
       must open and real dead air must not. */
    fm_dsp_init(&dsp);
    dsp.squelch_settle_samples = 0;
    dsp.demod_noise = NFM_SIGNAL;
    int open = 0;
    for (int i = 0; i < 8; i++) open = fm_nfm_squelch(&dsp, 30, 1024);
    LS_CHECK_MSG(open, "a signal at %.2f stays muted at the default gate",
                 (double)NFM_SIGNAL);

    fm_dsp_init(&dsp);
    dsp.squelch_settle_samples = 0;
    dsp.demod_noise = NFM_HISS;
    for (int i = 0; i < 8; i++) open = fm_nfm_squelch(&dsp, 30, 1024);
    LS_CHECK_MSG(!open, "dead air at %.2f opens the squelch at the default gate",
                 (double)NFM_HISS);
}

LS_CASE(the_control_still_runs_the_right_way_round)
{
    /* Higher is more squelch. 0 opens on anything, 100 opens on nothing. */
    fm_dsp_init(&dsp);
    dsp.squelch_settle_samples = 0;
    dsp.demod_noise = NFM_HISS;
    int open = 0;
    for (int i = 0; i < 8; i++) open = fm_nfm_squelch(&dsp, 0, 1024);
    LS_CHECK_MSG(open, "squelch 0 should pass even hiss");

    fm_dsp_init(&dsp);
    dsp.squelch_settle_samples = 0;
    dsp.demod_noise = 0.0f;
    for (int i = 0; i < 8; i++) open = fm_nfm_squelch(&dsp, 100, 1024);
    LS_CHECK_MSG(!open, "squelch 100 should pass nothing");
}

LS_CASE(nfm_current_level_does_not_retain_previous_peak)
{
    static float demod[1100];
    fm_dsp_init(&dsp);
    memset(iq, 250, sizeof(iq));
    fm_demod_iq(&dsp, iq, sizeof(iq), demod, 1100);
    LS_CHECK(dsp.iq_block_peak > 0.9f);
    memset(iq, 128, sizeof(iq));
    fm_demod_iq(&dsp, iq, sizeof(iq), demod, 1100);
    LS_CHECK(dsp.iq_block_peak < 0.02f);
    LS_CHECK(dsp.iq_peak > 0.9f);
}

/* An FM discriminator reads phase, so how loud the carrier is must not change
   what comes out of it.  That is the property this pins, and it is the one
   that broke: fast_atan2_i multiplied by 4096 in an int, so once the dot
   product of two consecutive IQ samples passed INT_MAX/4096 the product
   wrapped and the angle came back wrong - on strong signals only, which is
   why it survived every quiet bench run.

   The two amplitudes are chosen to sit either side of that: at 20 the
   narrowband chain's three interpolation passes leave the product well
   inside an int, and at 120 they do not. */
static float tone_at(int amplitude, double step)
{
    fm_dsp_init(&dsp);
    static float demod[4096];
    double total = 0;
    int counted = 0;
    for (int block = 0; block < 4; ++block) {
        for (int i = 0; i < 2048; ++i) {
            const double phase = (block * 2048 + i) * step;
            iq[i * 2]     = (uint8_t)lround(127 + amplitude * cos(phase));
            iq[i * 2 + 1] = (uint8_t)lround(127 + amplitude * sin(phase));
        }
        const int n = fm_demod_iq(&dsp, iq, sizeof(iq), demod, 4096);
        /* The first block carries the filter histories' settling. */
        if (block == 0) continue;
        for (int i = 0; i < n; ++i) { total += demod[i]; counted++; }
    }
    return counted ? (float)(total / counted) : 0.0f;
}

LS_CASE(nfm_demod_does_not_depend_on_how_loud_the_carrier_is)
{
    /* Eight input samples per output sample, so a 0.03125 rad step per input
       sample is a 0.25 rad step per output sample. */
    const double step = 0.25 / 8.0;
    const float quiet = tone_at(20, step);
    const float loud  = tone_at(120, step);

    /* The band, not the number: fast_atan2_i is a piecewise approximation
       and reads a true 0.25 rad as about 0.32, so pinning it to atan2 would
       be pinning its error rather than its behaviour.  What has to hold is
       that it lands somewhere sane at all - a wrapped multiply does not. */
    LS_CHECK(quiet > 0.15f && quiet < 0.50f);
    LS_CHECK(loud  > 0.15f && loud  < 0.50f);

    /* The actual regression: same phase step, different carrier level, same
       answer. */
    LS_NEAR(quiet, loud, 0.01f);
}

static int receive(float depth)
{
    fm_dsp_init(&dsp);
    int total = 0;
    for (int block = 0; block < 64; ++block) {
        for (int i = 0; i < 2048; ++i) {
            const double t = (block * 2048 + i) / 256000.0;
            const double amplitude = 64 * (1 + depth * sin(6.28318530718 * 1000 * t));
            iq[i * 2] = (uint8_t)lround(127 + amplitude * cos(6.28318530718 * 4000 * t));
            iq[i * 2 + 1] = (uint8_t)lround(127 + amplitude * sin(6.28318530718 * 4000 * t));
        }
        total += fm_demod_am(&dsp, iq, sizeof(iq), audio + total, 8192 - total);
    }
    return total;
}

LS_CASE(am_recovers_the_modulation_tone)
{
    LS_EQ_INT(8192, receive(0.5f));
    double real = 0, imag = 0, energy = 0;
    for (int i = 4096; i < 8192; ++i) {
        real += audio[i] * cos(6.28318530718 * 1000 * i / 16000);
        imag += audio[i] * sin(6.28318530718 * 1000 * i / 16000);
        energy += (double)audio[i] * audio[i];
    }
    LS_CHECK(energy > 1000000);
    LS_CHECK(2 * (real * real + imag * imag) / (4096 * energy) > 0.90);
}

LS_CASE(am_rejects_an_unmodulated_carrier)
{
    LS_EQ_INT(8192, receive(0));
    double energy = 0;
    for (int i = 4096; i < 8192; ++i) energy += (double)audio[i] * audio[i];
    LS_CHECK(sqrt(energy / 4096) < 200);
}

LS_CASE(am_respects_output_capacity)
{
    fm_dsp_init(&dsp);
    memset(iq, 160, sizeof(iq));
    int16_t out[9];
    for (int i = 0; i < 9; ++i) out[i] = 1234;
    LS_EQ_INT(7, fm_demod_am(&dsp, iq, sizeof(iq), out, 7));
    LS_EQ_INT(1234, out[7]);
    LS_EQ_INT(1234, out[8]);
}


LS_CASE(fm_noise_gates_are_monotone_and_invert_the_meter)
{
    for (int wide = 0; wide <= 1; ++wide) {
        float last = 100.0f;
        for (int sql = 0; sql <= 100; ++sql) {
            float gate = wide ? fm_wfm_squelch_gate(sql) : fm_nfm_squelch_gate(sql);
            LS_CHECK(gate < last);
            LS_EQ_INT(sql, fm_squelch_setting(wide, gate));
            last = gate;
        }
    }
    LS_NEAR(0.70f, fm_nfm_squelch_gate(30), 0.0001f);
}

LS_CASE(wfm_low_and_middle_hold_noisy_input_and_reject_hiss)
{
    const int settings[] = { 1, 33, 50, 75 };
    for (int i = 0; i < 4; ++i) {
        fm_dsp_init(&dsp);
        int sql = settings[i];
        for (int block = 0; block < 12000; ++block) {
            dsp.demod_noise = block < 6000 ? 0.96f : (block % 2 ? 0.51f : 0.58f);
            int open = fm_wfm_squelch(&dsp, sql, FM_AUDIO_RATE / 100);
            if (block < 6000 || sql == 75) LS_CHECK(!open);
            else if (block >= 6020) LS_CHECK(open);
        }
        dsp.demod_noise = 0.96f;
        for (int j = 0; j < 20; ++j) fm_wfm_squelch(&dsp, sql, FM_AUDIO_RATE / 100);
        LS_CHECK(!dsp.squelch_is_open);
    }
}

/* Optional unsigned I/Q replay. The recordings contain unrelated carriers.
   Exercise the endpoints on intact blocks, then break time correlation
   for the noise floor and mix in a known FM signal. */
LS_CASE(fm_recorded_and_generated_iq)
{
    static uint8_t block[16384], input[16384];
    static float demod[1024];
    const char *file = getenv("FM_NOISE_IQ");
    const int gains[] = { 12, 3, 25, 80 };
    for (int wide = 0; wide <= 1; ++wide) {
        for (int g = 0; g < 4; ++g) {
            FILE *in = file ? fopen(file, "rb") : NULL;
            if (file && !in) { LS_CHECK(in != NULL); return; }
            ls_rng_t rng; ls_rng_seed(&rng, 42);
            fm_dsp_init(&dsp);
            int open = 0;
            for (int b = -4; b < 24; ++b) {
                if (in) LS_EQ_INT(sizeof(input), fread(input, 1, sizeof(input), in));
                for (int i = 0; i < 8192; ++i) {
                    const double t = (b * 8192 + i) * (6.283185307 / FM_RTL_RATE);
                    const double phase = (wide ? 36 : 2) * sin(1000 * t);
                    for (int k = 0; k < 2; ++k) {
                        int j = 2 * i + k;
                        if (in && b < 0) { block[j] = input[j]; continue; }
                        const double noise = in ? (input[ls_rng_u32(&rng) % sizeof(input)] - 128.5) / 8.0 :
                            ((double)ls_rng_u32(&rng) / 2147483648.0 - 1.0);
                        const double v = b < 12 ? noise : (k ? sin(phase) : cos(phase)) + 0.02 * noise;
                        int a = (int)lround(127.5 + gains[g] * v);
                        block[j] = a < 0 ? 0 : a > 255 ? 255 : a;
                    }
                }
                const int sql = b < -2 ? 0 : b < 0 ? 100 : 30;
                if (wide) {
                    int n = fm_demod_wide(&dsp, block, sizeof(block), audio, 600);
                    open = fm_wfm_squelch(&dsp, sql, n);
                } else {
                    int n = fm_demod_iq(&dsp, block, sizeof(block), demod, 1024);
                    open = fm_nfm_squelch(&dsp, sql, n);
                }
                if (b < 0) LS_EQ_INT(sql == 0, open);
                if (b == 11) LS_CHECK_MSG(!open, "wide %d gain %d noise %.3f", wide, g, dsp.demod_noise);
            }
            LS_CHECK_MSG(open, "wide %d gain %d signal %.3f", wide, g, dsp.demod_noise);
            if (in) fclose(in);
        }
    }
}

LS_CASE(low_gain_quantised_hiss_does_not_look_like_a_carrier)
{
    ls_rng_t rng; ls_rng_seed(&rng, 5);
    static float d[256];
    fm_dsp_init(&dsp);
    for (int block = 0; block < 50; ++block) {
        for (unsigned i = 0; i < sizeof(iq); ++i)
            iq[i] = 127 + (ls_rng_u32(&rng) >> 31);
        int n = fm_demod_iq(&dsp, iq, sizeof(iq), d, 256);
        LS_CHECK(!fm_nfm_squelch(&dsp, 30, n));
    }
    LS_CHECK(dsp.demod_noise > 0.80f);
}

LS_CASE(full_scale_level_cannot_override_shut)
{
    LS_CHECK(fm_level_squelch(0.0f, 0));
    LS_CHECK(fm_level_squelch(0.1f, 99));
    LS_CHECK(!fm_level_squelch(0.1f, 100));
    LS_CHECK(!fm_level_squelch(1.0f, 100));
}

#include "fm_pan.h"
#include <time.h>

LS_CASE(pan_carrier_survives_block_boundaries)
{
    const int offsets[] = {-119731,-51000,17125,51817,119731};
    const int rate=256000;
    const double tau=6.283185307179586;
    static float disc[256];
    for (int mode=0;mode<3;mode++) for (int pos=0;pos<5;pos++) {
        int offset=offsets[pos];
        if (mode==1 && abs(offset)>60000) continue;
        fm_rotor_t rot={0};
        fm_dsp_init(&dsp);
        double energy=0, re=0, im=0;
        int samples=0;
        for (int b=0;b<48;b++) {
            for (int j=0;j<2048;j++) {
                double t=(b*2048+j)/(double)rate, m=sin(tau*1000*t);
                double phase=tau*offset*t + (mode==2 ? 0 : mode==1 ? 35 : 2)*m;
                double amp=65+(mode==2 ? 30*m : 0);
                iq[j*2]=(uint8_t)(128+amp*cos(phase));
                iq[j*2+1]=(uint8_t)(128+amp*sin(phase));
            }
            fm_translate(&rot,iq,iq,sizeof(iq),offset,rate,false);
            int n=mode==2 ? fm_demod_am(&dsp,iq,sizeof(iq),audio,512) :
                  mode==1 ? fm_demod_wide(&dsp,iq,sizeof(iq),audio,512) :
                            fm_demod_iq(&dsp,iq,sizeof(iq),disc,256);
            if (b<8) continue;
            for (int j=0;j<n;j++,samples++) {
                double v=mode ? audio[j] : disc[j];
                double a=tau*1000*samples/(mode ? 16000 : 32000);
                energy+=v*v;
                re+=v*cos(a); im+=v*sin(a);
            }
        }
        double ratio=2*(re*re+im*im)/(energy*samples);
        LS_CHECK_MSG(ratio>.75,"mode %d offset %d audio tone power %.4f",mode,offset,ratio);
    }
    LS_CHECK(fm_in_band(-128000,rate) && fm_in_band(127999,rate));
    LS_CHECK(!fm_in_band(128000,rate) && !fm_in_band(-128001,rate));
    LS_CHECK(!fm_in_band(62500,125000) && fm_in_band(-62500,125000));
}

LS_CASE(pan_recording_round_trip)
{
    const char *path=getenv("FM_NOISE_IQ");
    if (!path) return;
    FILE *fp=fopen(path,"rb");
    LS_CHECK(fp!=NULL);
    static uint8_t copy[sizeof(iq)];
    int count=0;
    fm_rotor_t up={0},down={0};
    while (fread(iq,1,sizeof(iq),fp)==sizeof(iq)) {
        fm_translate(&up,copy,iq,sizeof(iq),-51025,256000,false);
        fm_translate(&down,copy,copy,sizeof(copy),51025,256000,false);
        for (unsigned i=0;i<sizeof(iq);i+=2) {
            if (abs(iq[i]-128)+abs(iq[i+1]-128)>120) continue;
            LS_CHECK(abs(copy[i]-iq[i])<=2 && abs(copy[i+1]-iq[i+1])<=2);
            ++count;
        }
    }
    fclose(fp);
    LS_CHECK(count>1024);
}
