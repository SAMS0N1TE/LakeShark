#include "ls_test.h"

#include <stdlib.h>
#include <string.h>

#include "dsp_pipeline.h"
#include "nxdn.h"
#include "nxdn_gen.h"
#include "nxdn_vcw.h"
#include "nxdn_voice.h"
#include "nxdn_watch.h"
#include "p25_demod_control.h"

void nxdn_fx_encode_vcw(const int b[9], uint8_t vf[36]);
int nxdn_fx_op25_vcw(const uint8_t vf[36], int b[9]);

int p25_qual_protocol_score(const void *a, const void *b);
int p25_qual_protocol_score(const void *a, const void *b)
{
    (void)a;
    (void)b;
    return 0;
}

void sys_log(unsigned char color, const char *fmt, ...);
void sys_log(unsigned char color, const char *fmt, ...)
{
    (void)color;
    (void)fmt;
}

#define DIBITS_MAX (192 * 160)
#define PAIRS_MAX (DIBITS_MAX * 100 + 4096)
#define AUDIO_MAX (PAIRS_MAX / 5 + 4096)
#define VCW_MAX 1024

static uint8_t s_dibits[DIBITS_MAX];
static float s_dev[DIBITS_MAX];
static float s_iq[2 * PAIRS_MAX];
static int16_t s_audio[AUDIO_MAX];
static uint8_t s_sent[VCW_MAX][36];
static int s_n_sent;
static uint8_t s_got[VCW_MAX][36];
static int s_n_got, s_clear;
static int s_preamble = 24;
static void (*s_fill)(uint8_t out[36], ls_rng_t *rng);
static int s_bs[VCW_MAX][9], s_bg[VCW_MAX][9];

static void on_pcm(const uint8_t d[36], bool clear, void *ctx)
{
    (void)ctx;
    if (s_n_got < VCW_MAX) memcpy(s_got[s_n_got++], d, 36);
    if (clear) s_clear++;
}

typedef struct {
    int frames_sent, calls_sent;
    nxdn_watch_t w;
    int vcw_exact;
} result_t;

static int build(int baud, int calls, int voice_frames, ls_rng_t *rng, int *frames)
{
    int at = 0;
    const int gap = baud == 2400 ? 60 : 120;
    s_n_sent = 0;
    *frames = 0;
    for (int c = 0; c < calls; c++) {
        for (int i = 0; i < gap; i++) s_dibits[at + i] = 0xFF;
        at += gap;
        nxdn_gen_call_t cl = {.ran = 21, .src = 1000 + c, .dst = 200 + c, .call_type = 1,
                              .voice_frames = voice_frames, .outbound = 1,
                              .preamble = s_preamble, .vcw_fill = s_fill};
        at = nxdn_gen_call(s_dibits, at, DIBITS_MAX, &cl, rng, s_sent, &s_n_sent, VCW_MAX);
        if (at < 0) return 0;
        *frames += voice_frames + 2;
    }
    for (int i = 0; i < gap; i++) s_dibits[at + i] = 0xFF;
    return at + gap;
}

static int render(int n, const nxdn_iq_channel_t *ch, ls_rng_t *rng)
{
    nxdn_iq_dev(s_dibits, n, ch->baud, s_dev);
    for (int i = 0; i < n; i++)
        if (s_dibits[i] == 0xFF) s_dev[i] = 1e9f;
    const int pairs = nxdn_iq_render(s_dev, n, ch, rng, s_iq, PAIRS_MAX);
    dsp_state_t dsp;
    dsp_init(&dsp);
    dsp_select_mode(&dsp, DEMOD_C4FM, p25_demod_output_gain(DEMOD_C4FM, false));
    int n_audio = 0;
    for (int off = 0; off < pairs && n_audio < AUDIO_MAX; off += 2048) {
        const int take = (pairs - off) < 2048 ? (pairs - off) : 2048;
        n_audio += dsp_process_float_iq(&dsp, s_iq + 2 * off, take, s_audio + n_audio, AUDIO_MAX - n_audio);
    }
    return n_audio;
}

static result_t run(const nxdn_iq_channel_t *ch, int calls, int voice_frames, unsigned seed)
{
    result_t r;
    memset(&r, 0, sizeof(r));
    ls_rng_t rng;
    ls_rng_seed(&rng, seed);
    const int n = build(ch->baud, calls, voice_frames, &rng, &r.frames_sent);
    r.calls_sent = calls;
    const int n_audio = render(n, ch, &rng);
    s_n_got = s_clear = 0;
    nxdn_watch_reset();
    nxdn_watch_on_voice(on_pcm, NULL);
    for (int off = 0; off < n_audio; off += 1024)
        nxdn_watch_samples(s_audio + off, n_audio - off < 1024 ? n_audio - off : 1024);
    nxdn_watch_get(&r.w);
    for (int i = 0; i < s_n_sent; i++)
        for (int j = 0; j < s_n_got; j++)
            if (!memcmp(s_sent[i], s_got[j], 36)) { r.vcw_exact++; break; }
    return r;
}

static nxdn_iq_channel_t chan(int baud, float cn)
{
    nxdn_iq_channel_t ch;
    memset(&ch, 0, sizeof(ch));
    ch.baud = baud;
    ch.cn_db = cn;
    ch.start_sym = 0.37f;
    return ch;
}

LS_CASE(nxdn48_clean_call_decodes)
{
    nxdn_iq_channel_t ch = chan(2400, 99.0f);
    result_t r = run(&ch, 2, 8, 1);
    char line[400];
    nxdn_watch_format(&r.w, line, sizeof(line));
    ls_note("%s", line);
    LS_EQ_INT(r.w.rate, 4800);
    LS_EQ_INT(r.w.rx.calls, 2);
    LS_EQ_INT(r.w.rx.ran, 21);
    LS_EQ_INT(r.w.rx.call.src, 1001);
    LS_EQ_INT(r.w.rx.call.dst, 201);
    LS_CHECK(r.w.rx.call.group);
    LS_EQ_INT(r.vcw_exact, s_n_sent);
    LS_EQ_INT((int)r.w.rx.sacch_ok, r.frames_sent);
}

LS_CASE(nxdn96_clean_call_decodes)
{
    nxdn_iq_channel_t ch = chan(4800, 99.0f);
    result_t r = run(&ch, 2, 8, 2);
    char line[400];
    nxdn_watch_format(&r.w, line, sizeof(line));
    ls_note("%s", line);
    LS_EQ_INT(r.w.rate, 9600);
    LS_EQ_INT(r.w.rx.calls, 2);
    LS_EQ_INT(r.w.rx.call.src, 1001);
    LS_EQ_INT(r.vcw_exact, s_n_sent);
    LS_EQ_INT((int)r.w.rx.sacch_ok, r.frames_sent);
}

LS_CASE(offset_clock_and_inversion)
{
    static const struct { int baud; float off, ppm; int inv; } CASES[] = {
        {2400, 600.0f, 0.0f, 0}, {2400, -900.0f, 40.0f, 1}, {4800, 1500.0f, -40.0f, 0}, {4800, -2000.0f, 20.0f, 1},
    };
    for (unsigned i = 0; i < sizeof(CASES) / sizeof(CASES[0]); i++) {
        nxdn_iq_channel_t ch = chan(CASES[i].baud, 25.0f);
        ch.freq_off_hz = CASES[i].off;
        ch.clock_ppm = CASES[i].ppm;
        ch.invert = CASES[i].inv;
        result_t r = run(&ch, 2, 8, 30 + i);
        char line[400];
        nxdn_watch_format(&r.w, line, sizeof(line));
        ls_note("baud %d off %+.0f ppm %+.0f inv %d: vcw exact %d/%d %s", CASES[i].baud, CASES[i].off,
                CASES[i].ppm, CASES[i].inv, r.vcw_exact, s_n_sent, line);
        LS_EQ_INT(r.w.rx.calls, 2);
        LS_EQ_INT(r.w.inverted, CASES[i].inv);
        LS_EQ_INT(r.w.frames, r.frames_sent);
        LS_EQ_INT(r.w.muted, 0);
        LS_EQ_INT(r.vcw_exact, s_n_sent);
    }
}

LS_CASE(first_frame_survives_2khz_offset)
{
    static const struct { int baud; float off; int inv; } CASES[] = {
        {4800, -2000.0f, 1}, {4800, -2000.0f, 0}, {4800, 2000.0f, 1}, {4800, 2000.0f, 0},
        {2400, -1000.0f, 1}, {2400, 1000.0f, 0},
    };
    int lost = 0, muted = 0, runs = 0;
    for (unsigned i = 0; i < sizeof(CASES) / sizeof(CASES[0]); i++)
        for (unsigned seed = 0; seed < 4; seed++) {
            nxdn_iq_channel_t ch = chan(CASES[i].baud, 25.0f);
            ch.freq_off_hz = CASES[i].off;
            ch.clock_ppm = 20.0f;
            ch.invert = CASES[i].inv;
            result_t r = run(&ch, 2, 8, 60 + 10 * i + seed);
            runs++;
            lost += r.frames_sent - (int)r.w.frames;
            muted += (int)r.w.muted;
            if ((int)r.w.frames < r.frames_sent || r.w.muted)
                ls_note("baud %d off %+.0f inv %d seed %u: frames %u/%d muted %u", CASES[i].baud, CASES[i].off,
                        CASES[i].inv, seed, (unsigned)r.w.frames, r.frames_sent, (unsigned)r.w.muted);
        }
    ls_note("first frames at 1 or 2 kHz offset: %d runs, %d frames lost, %d codewords muted", runs, lost, muted);
    LS_EQ_INT(lost, 0);
    LS_EQ_INT(muted, 0);
}

LS_CASE(noise_alone_finds_nothing)
{
    nxdn_iq_channel_t ch = chan(2400, 10.0f);
    memset(s_dibits, 0xFF, 192 * 120);
    ls_rng_t rng;
    ls_rng_seed(&rng, 77);
    const int n_audio = render(192 * 120, &ch, &rng);
    nxdn_watch_reset();
    nxdn_watch_samples(s_audio, n_audio);
    nxdn_watch_t w;
    nxdn_watch_get(&w);
    ls_note("noise: syncs %lu frames %lu sacch_ok %lu", (unsigned long)w.syncs, (unsigned long)w.frames,
            (unsigned long)w.rx.sacch_ok);
    LS_EQ_INT(w.frames, 0);
    LS_EQ_INT(w.rx.calls, 0);
}

LS_CASE(decode_rate_against_cn)
{
    static const float CN[] = {6.0f, 8.0f, 10.0f, 12.0f, 14.0f, 16.0f, 20.0f, 30.0f};
    for (int b = 0; b < 2; b++) {
        const int baud = b ? 4800 : 2400;
        ls_note("NXDN%d C/N dB in %s: frames sacch_ok facch_ok vcw_exact calls", b ? 96 : 48,
                b ? "12.5 kHz" : "6.25 kHz");
        for (unsigned i = 0; i < sizeof(CN) / sizeof(CN[0]); i++) {
            nxdn_iq_channel_t ch = chan(baud, CN[i]);
            ch.freq_off_hz = b ? 700.0f : -300.0f;
            ch.clock_ppm = 10.0f;
            result_t r = run(&ch, 6, 12, 100 + i + 20u * (unsigned)b);
            const int facch_sent = 2 * 2 * r.calls_sent;
            ls_note("  %4.1f  %3d%%  %3d%%  %3d%%  %3d%%  %d/%d", CN[i],
                    (int)(100 * r.w.frames / r.frames_sent), (int)(100 * r.w.rx.sacch_ok / r.frames_sent),
                    (int)(100 * r.w.rx.facch_ok / facch_sent), s_n_sent ? 100 * r.vcw_exact / s_n_sent : 0,
                    (int)r.w.rx.calls, r.calls_sent);
            if (CN[i] >= 14.0f) {
                LS_CHECK(r.w.rx.sacch_ok * 100 >= (unsigned)r.frames_sent * 97);
                LS_EQ_INT(r.w.rx.calls, r.calls_sent);
            }
        }
    }
}

LS_CASE(no_preamble_first_frame)
{
    static const float CN[] = {12.0f, 20.0f, 30.0f};
    s_preamble = 0;
    for (int b = 0; b < 2; b++) {
        const int baud = b ? 4800 : 2400;
        for (unsigned i = 0; i < sizeof(CN) / sizeof(CN[0]); i++) {
            nxdn_iq_channel_t ch = chan(baud, CN[i]);
            ch.freq_off_hz = b ? 700.0f : -300.0f;
            ch.clock_ppm = 10.0f;
            result_t r = run(&ch, 6, 12, 200 + i + 20u * (unsigned)b);
            ls_note("no preamble NXDN%d %4.1f dB: frames %3d%% facch %3d%% vcw %3d%% calls %d/%d", b ? 96 : 48, CN[i],
                    (int)(100 * r.w.frames / r.frames_sent), (int)(100 * r.w.rx.facch_ok / (4 * r.calls_sent)),
                    s_n_sent ? 100 * r.vcw_exact / s_n_sent : 0, (int)r.w.rx.calls, r.calls_sent);
            LS_EQ_INT(r.w.rx.calls, r.calls_sent);
        }
    }
    s_preamble = 24;
}

static void valid_vcw(uint8_t out[36], ls_rng_t *rng)
{
    uint8_t raw[36];
    int b[9];
    for (int i = 0; i < 36; i++) raw[i] = (uint8_t)(ls_rng_u32(rng) >> 30);
    nxdn_voice_params(raw, b);
    nxdn_fx_encode_vcw(b, out);
}

static int params_ok(void)
{
    for (int i = 0; i < s_n_sent; i++) nxdn_voice_params(s_sent[i], s_bs[i]);
    for (int j = 0; j < s_n_got; j++) nxdn_voice_params(s_got[j], s_bg[j]);
    int ok = 0;
    for (int i = 0; i < s_n_sent; i++)
        for (int j = 0; j < s_n_got; j++)
            if (!memcmp(s_bs[i], s_bg[j], sizeof(s_bs[i]))) { ok++; break; }
    return ok;
}

LS_CASE(voice_params_after_fec_against_cn)
{
    static const float CN[] = {6.0f, 8.0f, 10.0f, 12.0f, 14.0f, 16.0f, 20.0f, 30.0f};
    s_fill = valid_vcw;
    nxdn_voice_reset();
    for (int b = 0; b < 2; b++) {
        const int baud = b ? 4800 : 2400;
        ls_note("NXDN%d voice C/N dB: vcw_exact params_after_fec", b ? 96 : 48);
        for (unsigned i = 0; i < sizeof(CN) / sizeof(CN[0]); i++) {
            nxdn_iq_channel_t ch = chan(baud, CN[i]);
            ch.freq_off_hz = b ? 700.0f : -300.0f;
            ch.clock_ppm = 10.0f;
            result_t r = run(&ch, 6, 12, 300 + i + 20u * (unsigned)b);
            const int ok = params_ok();
            ls_note("  %4.1f  %3d%%  %3d%%", CN[i], s_n_sent ? 100 * r.vcw_exact / s_n_sent : 0,
                    s_n_sent ? 100 * ok / s_n_sent : 0);
            if (CN[i] >= 12.0f) LS_EQ_INT(r.w.muted, 0);
            if (CN[i] >= 14.0f) LS_CHECK(ok * 100 >= s_n_sent * 99);
            if (CN[i] >= 30.0f) {
                int spoken = 0;
                for (int j = 0; j < s_n_got; j++) {
                    int16_t pcm[NXDN_PCM_SAMPLES];
                    if (!nxdn_voice_decode(s_got[j], true, pcm)) continue;
                    long e = 0;
                    for (int k = 0; k < NXDN_PCM_SAMPLES; k++) e += labs((long)pcm[k]);
                    if (e) spoken++;
                }
                ls_note("  pcm frames with sound %d/%d", spoken, s_n_got);
                LS_CHECK(spoken * 2 >= s_n_got);
            }
        }
    }
    s_fill = NULL;
}

LS_CASE(vcw_decode_matches_op25)
{
    ls_rng_t rng;
    ls_rng_seed(&rng, 9);
    int same = 0, fixed = 0, count_same = 0;
    const int n = 20000;
    for (int i = 0; i < n; i++) {
        uint8_t vf[36];
        int b[9], ref[9], e0, e1;
        if (i & 1) {
            int p[9];
            for (int k = 0; k < 36; k++) vf[k] = (uint8_t)(ls_rng_u32(&rng) >> 30);
            nxdn_vcw_decode(vf, p, &e0, &e1);
            nxdn_fx_encode_vcw(p, vf);
            const int flips = (int)(ls_rng_u32(&rng) % 4u);
            for (int f = 0; f < flips; f++) vf[ls_rng_u32(&rng) % 36u] ^= (uint8_t)(1u + (ls_rng_u32(&rng) >> 31));
        } else {
            for (int k = 0; k < 36; k++) vf[k] = (uint8_t)(ls_rng_u32(&rng) >> 30);
        }
        const int mine = nxdn_vcw_decode(vf, b, &e0, &e1);
        const int theirs = nxdn_fx_op25_vcw(vf, ref);
        if (!memcmp(b, ref, sizeof(b))) same++;
        if (mine == theirs) count_same++;
        if (mine) fixed++;
    }
    ls_note("vcw decode against OP25 process_vcw: params %d/%d equal, error counts %d/%d, %d with corrections", same, n,
            count_same, n, fixed);
    LS_EQ_INT(same, n);
}
