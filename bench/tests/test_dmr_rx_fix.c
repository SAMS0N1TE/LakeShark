/* LS_TEST_SOURCES: ${DMR_RX_FIX_SRCS}
 *
 * The receive corrections `dmr fix` switches, on what they are for: a
 * repeater with speech in both slots. A payload is random symbols, and a run
 * of inner ones with the signs of a sync reads as a sync a third as tall;
 * taken for one, it ends the superframe being counted out, and up to five
 * bursts of speech go with it. Voice frames are compared with the ones sent.
 */
#include "ls_test.h"

#include "dmr.h"
#include "dmr_watch.h"
#include "dmr_voice.h"
#include "dmr_gen.h"
#include "dmr_iq_gen.h"
#include "dsp_pipeline.h"
#include "p25_demod_control.h"

#include <string.h>

int p25_qual_protocol_score(const void *a, const void *b);
int p25_qual_protocol_score(const void *a, const void *b)
{
    (void)a; (void)b; return 0;
}
void sys_log(unsigned char color, const char *fmt, ...)
{
    (void)color; (void)fmt;
}

static const uint8_t BS_VOICE[6] = { 0x75, 0x5F, 0xD7, 0xDF, 0x75, 0xF7 };
static const uint8_t BS_DATA [6] = { 0xDF, 0xF5, 0x7D, 0x75, 0xDF, 0x5D };
static const uint8_t CACH[2][3] = { {0x80, 0x02, 0x02}, {0x88, 0x00, 0x20} };

#define SUPERFRAMES 24
#define SENT        (SUPERFRAMES * 18)
#define SYM_MAX     (SUPERFRAMES * 6 * 288 + 4 * 288 + 200)
#define PAIRS_MAX   (SYM_MAX * 51)

static float   s_dev[SYM_MAX];
static float   s_fiq[PAIRS_MAX * 2];
static int16_t s_audio[SYM_MAX * 11];
static uint8_t s_sent[SENT][DMR_AMBE_BYTES], s_heard[2 * SENT][DMR_AMBE_BYTES];
static int     s_n_heard;

/* The vocoder's place: every codeword the receiver hands on is kept. */
void dmr_voice_reset(unsigned slot) { (void)slot; }
void dmr_voice_set_bp_key(unsigned key) { (void)key; }
unsigned dmr_voice_bp_key(void) { return 0; }
float dmr_voice_error_rate(unsigned slot) { (void)slot; return 0.0f; }
bool dmr_voice_conceal(unsigned slot, int16_t pcm[DMR_PCM_SAMPLES])
{
    (void)slot; memset(pcm, 0, DMR_PCM_SAMPLES * sizeof(pcm[0])); return false;
}
bool dmr_voice_decode(unsigned slot, const uint8_t frame[DMR_AMBE_BYTES],
                      bool synthesise, int16_t pcm[DMR_PCM_SAMPLES])
{
    (void)slot; (void)synthesise;
    memset(pcm, 0, DMR_PCM_SAMPLES * sizeof(pcm[0]));
    if (s_n_heard < 2 * SENT) memcpy(s_heard[s_n_heard++], frame, DMR_AMBE_BYTES);
    return true;
}
static void sink(const dmr_voice_info_t *info, const int16_t *pcm, int n, void *ctx)
{
    (void)info; (void)pcm; (void)n; (void)ctx;
}

static int build(unsigned seed)
{
    ls_rng_t rng;
    ls_rng_seed(&rng, seed);
    dmr_lc_t lc;
    memset(&lc, 0, sizeof(lc));
    lc.destination = 3172;
    lc.source = 2621441;
    uint8_t lc9[9], hdr[33], b[33];
    uint32_t part[4];
    dmr_lc_pack(&lc, lc9);
    dmr_emb_lc_encode(lc9, part);
    dmr_gen_burst(hdr, BS_DATA, 7, 1, &lc);
    int n = 0;
    for (int i = 0; i < 4; i++) {
        n = dmr_iq_dev_bits(s_dev, n, SYM_MAX, CACH[i & 1], 24);
        n = i & 1 ? dmr_iq_dev_random(s_dev, n, SYM_MAX, 132, &rng)
                  : dmr_iq_dev_bits(s_dev, n, SYM_MAX, hdr, DMR_BURST_BITS);
    }
    static const uint8_t lcss[4] = { DMR_LCSS_FIRST, DMR_LCSS_CONT, DMR_LCSS_CONT, DMR_LCSS_LAST };
    int sent = 0;
    for (int i = 0; i < SUPERFRAMES * 6; i++) {
        const int k = i % 6;
        uint8_t f[3][9];
        for (int j = 0; j < 27; j++) f[j / 9][j % 9] = (uint8_t)(ls_rng_u32(&rng) >> 11);
        memcpy(s_sent[sent], f, sizeof(f));
        sent += 3;
        dmr_gen_voice_burst_ambe(b, k ? NULL : BS_VOICE,
            k ? dmr_emb_encode(7, false, k < 5 ? lcss[k - 1] : DMR_LCSS_SINGLE) : 0,
            k && k < 5 ? part[k - 1] : 0, f);
        n = dmr_iq_dev_bits(s_dev, n, SYM_MAX, CACH[0], 24);
        n = dmr_iq_dev_bits(s_dev, n, SYM_MAX, b, DMR_BURST_BITS);
        n = dmr_iq_dev_bits(s_dev, n, SYM_MAX, CACH[1], 24);
        n = dmr_iq_dev_random(s_dev, n, SYM_MAX, 132, &rng);
    }
    return dmr_iq_dev_idle(s_dev, n, SYM_MAX, 60);
}

typedef struct { int lost, wrong; dmr_watch_t w; } heard_t;

/* Frames of the ones sent that never arrived, and wrong bits in the rest. */
static heard_t hear(int n_audio, unsigned fix)
{
    heard_t r;
    memset(&r, 0, sizeof(r));
    dmr_watch_reset();
    dmr_watch_set_fix(fix);
    dmr_watch_set_voice(sink, NULL);
    dmr_watch_listen_slot(1);
    dmr_watch_hear_encrypted(true);
    s_n_heard = 0;
    for (int i = 0; i < n_audio; i += 480)
        dmr_watch_samples(s_audio + i, n_audio - i < 480 ? n_audio - i : 480);
    int next = 0, got = 0;
    for (int h = 0; h < s_n_heard; h++) {
        for (int s = next; s < SENT; s++) {
            int d = 0;
            for (unsigned i = 0; i < DMR_AMBE_BYTES; i++)
                d += __builtin_popcount(s_heard[h][i] ^ s_sent[s][i]);
            if (d > 15) continue;          /* unrelated frames differ in 36 */
            r.wrong += d;
            next = s + 1;
            got++;
            break;
        }
    }
    r.lost = SENT - got;
    dmr_watch_get(&r.w);
    dmr_watch_set_fix(DMR_FIX_SYNC);
    return r;
}

static int receive(const dmr_iq_channel_t *ch, unsigned seed)
{
    const int n_sym = build(seed);
    LS_CHECK(n_sym > 0);
    ls_rng_t rng;
    ls_rng_seed(&rng, seed + 1);
    const int pairs = dmr_iq_render_stream(s_dev, n_sym, ch, &rng, s_fiq, PAIRS_MAX);
    LS_CHECK(pairs > 0);
    static dsp_state_t dsp;
    dsp_init(&dsp);
    dsp_set_mode(&dsp, DEMOD_C4FM);
    dsp_set_gain(&dsp, p25_demod_output_gain(DEMOD_C4FM, false));
    int n = 0;
    const int max = (int)(sizeof(s_audio) / sizeof(s_audio[0]));
    for (int at = 0; at < pairs; at += 1200)
        n += dsp_process_float_iq(&dsp, s_fiq + 2 * at, pairs - at < 1200 ? pairs - at : 1200,
                                  s_audio + n, max - n);
    return n;
}

LS_CASE(speech_in_the_other_slot_does_not_cost_bursts)
{
    const dmr_iq_channel_t ch = { .shape = DMR_IQ_RRC, .cn_db = 25.0f };
    int lost_before = 0;
    for (unsigned seed = 1; seed <= 4; seed++) {
        const int n = receive(&ch, 100 * seed);
        const heard_t was = hear(n, 0), is = hear(n, DMR_FIX_SYNC);
        ls_note("seed %u: lost %d -> %d frames, false syncs %u/%u, counted lost %u -> %u", seed,
                was.lost, is.lost, (unsigned)was.w.false_sync, (unsigned)is.w.false_sync,
                (unsigned)was.w.voice_lost, (unsigned)is.w.voice_lost);
        lost_before += was.lost;
        LS_EQ_INT(is.lost, 0);
        LS_EQ_UINT(is.w.voice_lost, 0);
        LS_CHECK_MSG(!was.lost || was.w.voice_lost, "lost speech was not counted");
    }
    LS_CHECK_MSG(lost_before > 0, "no false sync in this signal: the case tests nothing");
}

LS_CASE(false_syncs_are_refused_from_the_start)
{
    LS_EQ_UINT(dmr_watch_fix(), DMR_FIX_SYNC);
}

LS_CASE(bursts_b_to_f_cut_by_their_own_symbols_have_fewer_errors)
{
    const dmr_iq_channel_t ch = { .shape = DMR_IQ_RRC, .cn_db = 9.0f };
    int was_wrong = 0, is_wrong = 0;
    for (unsigned seed = 1; seed <= 3; seed++) {
        const int n = receive(&ch, 100 * seed);
        const heard_t was = hear(n, DMR_FIX_SYNC), is = hear(n, DMR_FIX_SYNC | DMR_FIX_FIT);
        ls_note("seed %u: wrong bits %d -> %d, lost %d -> %d frames", seed,
                was.wrong, is.wrong, was.lost, is.lost);
        was_wrong += was.wrong;
        is_wrong += is.wrong;
        LS_CHECK(is.lost <= was.lost);
    }
    LS_CHECK_MSG(is_wrong < was_wrong, "%d wrong bits with the fit, %d without", is_wrong, was_wrong);
}
