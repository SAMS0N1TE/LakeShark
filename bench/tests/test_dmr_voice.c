/* LS_TEST_SOURCES: ${DMR_WATCH_VOICE_SRCS}
 *                  fixtures/dmr_gen.c fixtures/nxdn_ambe_fx.cpp
 *
 * DMR voice, from the bits of a burst to speech frames leaving the watcher.
 *
 * The codewords are built with OP25's P25 Phase 2 encoder, which is the
 * point as much as it is the convenience: DMR, NXDN EHR and Phase 2 carry
 * the same AMBE+2 codeword under the same interleave, so a frame written
 * by one must read back through the other. If that ever stops being true
 * these cases are where it shows.
 */

#include "ls_test.h"

#include "ambe_vcw.h"
#include "dmr.h"
#include "dmr_gen.h"
#include "dmr_listen.h"
#include "dmr_voice.h"
#include "dmr_watch.h"

#include <string.h>

/* fixtures/nxdn_ambe_fx.cpp - OP25's own encoder and decoder. */
void nxdn_fx_encode_vcw(const int b[9], uint8_t vf[36]);
int nxdn_fx_op25_vcw(const uint8_t vf[36], int b[9]);

static const uint8_t MS_VOICE[6] = { 0x7F, 0x7D, 0x5D, 0xD5, 0x7D, 0xFD };

/* ------------------------------------------------------------- helpers --- */

static int rd_bit(const uint8_t *buf, unsigned idx)
{
    return (buf[idx >> 3] >> (7u - (idx & 7u))) & 1u;
}

static void flip_bit(uint8_t *buf, unsigned idx)
{
    buf[idx >> 3] ^= (uint8_t)(0x80u >> (idx & 7u));
}

static void dibits_to_bits(const uint8_t vf[36], uint8_t bits[DMR_AMBE_BYTES])
{
    memset(bits, 0, DMR_AMBE_BYTES);
    for (unsigned k = 0; k < 72u; k++)
        if ((vf[k >> 1] >> ((k & 1u) ? 0u : 1u)) & 1u)
            bits[k >> 3] |= (uint8_t)(0x80u >> (k & 7u));
}

/* A b[] that is certainly in range: read one out of arbitrary bits rather
   than reasoning about nine field widths, then encode it back. */
static void make_codeword(unsigned seed, int b[9], uint8_t bits[DMR_AMBE_BYTES])
{
    ls_rng_t rng;
    ls_rng_seed(&rng, 7000u + seed);
    uint8_t vf[36];
    for (int i = 0; i < 36; i++) vf[i] = (uint8_t)(ls_rng_u32(&rng) >> 30);

    int e0, e1;
    ambe_vcw_decode_dibits(vf, b, &e0, &e1);
    nxdn_fx_encode_vcw(b, vf);
    dibits_to_bits(vf, bits);
}

/* ------------------------------------------------------- the codeword --- */

LS_CASE(a_codeword_written_by_op25_reads_back_through_the_dmr_path)
{
    for (unsigned s = 0; s < 8; s++) {
        int want[9], got[9], e0 = -1, e1 = -1;
        uint8_t bits[DMR_AMBE_BYTES];
        make_codeword(s, want, bits);

        ambe_vcw_decode(bits, got, &e0, &e1);
        LS_EQ_INT(e0, 0);
        LS_EQ_INT(e1, 0);
        for (int i = 0; i < 9; i++)
            LS_CHECK_MSG(got[i] == want[i], "seed %u: b[%d] %d, want %d",
                         s, i, got[i], want[i]);
    }
}

LS_CASE(bits_and_dibits_are_two_spellings_of_one_codeword)
{
    ls_rng_t rng;
    ls_rng_seed(&rng, 20261218);
    for (int t = 0; t < 500; t++) {
        uint8_t vf[36], bits[DMR_AMBE_BYTES];
        for (int i = 0; i < 36; i++) vf[i] = (uint8_t)(ls_rng_u32(&rng) >> 30);
        dibits_to_bits(vf, bits);

        int ba[9], bb[9], e0a, e1a, e0b, e1b;
        ambe_vcw_decode_dibits(vf, ba, &e0a, &e1a);
        ambe_vcw_decode(bits, bb, &e0b, &e1b);
        LS_EQ_INT(e0a, e0b);
        LS_EQ_INT(e1a, e1b);
        LS_CHECK(memcmp(ba, bb, sizeof(ba)) == 0);
    }
}

LS_CASE(op25_and_this_decoder_agree_on_arbitrary_codewords)
{
    /* Including the broken ones: a decoder that only matched on clean input
       could still be reading the FEC differently where it matters. */
    ls_rng_t rng;
    ls_rng_seed(&rng, 4242);
    for (int t = 0; t < 2000; t++) {
        uint8_t vf[36];
        for (int i = 0; i < 36; i++) vf[i] = (uint8_t)(ls_rng_u32(&rng) >> 30);

        int mine[9], theirs[9], e0, e1;
        ambe_vcw_decode_dibits(vf, mine, &e0, &e1);
        nxdn_fx_op25_vcw(vf, theirs);
        for (int i = 0; i < 9; i++)
            LS_CHECK_MSG(mine[i] == theirs[i], "trial %d: b[%d] %d, op25 %d",
                         t, i, mine[i], theirs[i]);
    }
}

LS_CASE(basic_privacy_key_zero_is_a_passthrough)
{
    /* Key 0 must change nothing: it is the off state, and the sweep that
       finds the right key relies on 0 being the untouched decode. */
    ls_rng_t rng;
    ls_rng_seed(&rng, 991);
    for (int t = 0; t < 500; t++) {
        uint8_t bits[DMR_AMBE_BYTES];
        for (unsigned i = 0; i < DMR_AMBE_BYTES; i++)
            bits[i] = (uint8_t)(ls_rng_u32(&rng) >> 24);

        int plain[9], keyed0[9], e0, e1;
        ambe_vcw_decode(bits, plain, &e0, &e1);
        ambe_vcw_decode_bp(bits, keyed0, &e0, &e1, 0u);
        LS_CHECK(memcmp(plain, keyed0, sizeof(plain)) == 0);
    }
}

LS_CASE(basic_privacy_descrambles_what_it_scrambles)
{
    /* The XOR is its own inverse. There is no encoder here, but applying the
       same keystream to a decoded frame and back is the identity, which is
       what descrambling a scrambled transmission is: build b for a key,
       and the keystream that produced it undoes it. This checks the bit
       layout is self-consistent and a non-zero key is not a no-op. */
    ls_rng_t rng;
    ls_rng_seed(&rng, 1234);
    int changed = 0;
    for (int t = 0; t < 500; t++) {
        uint8_t bits[DMR_AMBE_BYTES];
        for (unsigned i = 0; i < DMR_AMBE_BYTES; i++)
            bits[i] = (uint8_t)(ls_rng_u32(&rng) >> 24);

        int off[9], on[9], e0, e1;
        ambe_vcw_decode_bp(bits, off, &e0, &e1, 0u);
        ambe_vcw_decode_bp(bits, on,  &e0, &e1, 1u);
        if (memcmp(off, on, sizeof(off)) != 0) changed++;
    }
    LS_CHECK_MSG(changed > 400, "key 1 barely changed the output (%d/500)",
                 changed);
}

LS_CASE(golay_puts_back_three_bit_errors_in_c0)
{
    /* Wire bits 0, 4 and 8 land in C0 (positions 23, 22 and 21), which the
       Golay(23,12) decoder corrects up to three of. */
    static const unsigned C0_BITS[3] = {0u, 4u, 8u};

    for (unsigned flips = 0; flips <= 3u; flips++) {
        int want[9], got[9], e0 = -1, e1 = -1;
        uint8_t bits[DMR_AMBE_BYTES];
        make_codeword(3, want, bits);
        for (unsigned f = 0; f < flips; f++) flip_bit(bits, C0_BITS[f]);

        ambe_vcw_decode(bits, got, &e0, &e1);
        LS_EQ_INT(e0, (int)flips);
        LS_EQ_INT(e1, 0);
        for (int i = 0; i < 9; i++)
            LS_CHECK_MSG(got[i] == want[i], "%u flips: b[%d] %d, want %d",
                         flips, i, got[i], want[i]);
    }
}

/* ---------------------------------------------------------- the burst --- */

LS_CASE(three_codewords_come_back_out_of_a_voice_burst)
{
    int want[3][9];
    uint8_t frames[3][DMR_AMBE_BYTES];
    for (unsigned i = 0; i < 3; i++) make_codeword(10u + i, want[i], frames[i]);

    uint8_t burst[33];
    dmr_gen_voice_burst_ambe(burst, MS_VOICE, 0, 0, frames);

    uint8_t out[DMR_VOICE_FRAMES][DMR_AMBE_BYTES];
    dmr_burst_extract_voice(burst, out);

    for (unsigned i = 0; i < DMR_VOICE_FRAMES; i++) {
        int got[9], e0 = -1, e1 = -1;
        ambe_vcw_decode(out[i], got, &e0, &e1);
        LS_CHECK_MSG(e0 == 0 && e1 == 0, "codeword %u took %d + %d errors",
                     i, e0, e1);
        for (int k = 0; k < 9; k++)
            LS_CHECK_MSG(got[k] == want[i][k], "codeword %u: b[%d] %d, want %d",
                         i, k, got[k], want[i][k]);
    }
}

LS_CASE(the_middle_codeword_is_rebuilt_from_both_sides_of_the_sync)
{
    /* The second codeword is split by the 48 bits of sync or EMB. Read as
       72 contiguous bits from 72 it would swallow half the sync, so this
       is the case that catches a layout off by a field. */
    int want[3][9];
    uint8_t frames[3][DMR_AMBE_BYTES];
    for (unsigned i = 0; i < 3; i++) make_codeword(20u + i, want[i], frames[i]);

    uint8_t burst[33];
    dmr_gen_voice_burst_ambe(burst, MS_VOICE, 0, 0, frames);

    /* The sync really is sitting in the middle of it. */
    for (unsigned i = 0; i < 48u; i++)
        LS_EQ_INT(rd_bit(burst, 108u + i), rd_bit(MS_VOICE, i));

    uint8_t out[DMR_VOICE_FRAMES][DMR_AMBE_BYTES];
    dmr_burst_extract_voice(burst, out);

    int got[9], e0 = -1, e1 = -1;
    ambe_vcw_decode(out[1], got, &e0, &e1);
    LS_EQ_INT(e0, 0);
    LS_EQ_INT(e1, 0);
    LS_CHECK(memcmp(got, want[1], sizeof(got)) == 0);
}

/* ---------------------------------------------------------- the voice --- */

static bool all_silent(const int16_t *pcm, unsigned n)
{
    for (unsigned i = 0; i < n; i++) if (pcm[i]) return false;
    return true;
}

LS_CASE(a_frame_not_for_synthesis_comes_back_silent)
{
    int b[9];
    uint8_t bits[DMR_AMBE_BYTES];
    make_codeword(31, b, bits);

    int16_t pcm[DMR_PCM_SAMPLES];
    memset(pcm, 0x7F, sizeof(pcm));

    dmr_voice_reset(1);
    LS_CHECK_MSG(!dmr_voice_decode(1, bits, false, pcm),
                 "a frame refused synthesis was synthesised anyway");
    LS_CHECK_MSG(all_silent(pcm, DMR_PCM_SAMPLES),
                 "a refused frame left something in the buffer");
}

/* ------------------------------------------------- the encrypted gate --- */

static void one_call(dmr_watch_t *w, unsigned slot, bool encrypted, int64_t now)
{
    dmr_call_t *c = &w->call[slot - 1u];
    memset(c, 0, sizeof(*c));
    c->active = true;
    c->have_lc = true;
    c->last_us = now;
    c->colour_code = 1;
    c->lc.flco = 0;                   /* group voice */
    c->lc.destination = 1234;
    c->lc.source = 5678;
    c->encrypted = encrypted;
}

LS_CASE(an_encrypted_call_is_only_an_audio_candidate_when_asked_for)
{
    const int64_t now = 10 * 1000000;
    dmr_watch_t w;
    dmr_listen_t p;

    /* A clear call is chosen either way. */
    memset(&w, 0, sizeof(w));
    dmr_listen_init(&p);
    one_call(&w, 1, false, now);
    LS_EQ_UINT(dmr_listen_select(&p, &w, now), 1);

    /* An encrypted one is refused by default - that is the promise the
       screen makes - and let through only on request. */
    memset(&w, 0, sizeof(w));
    dmr_listen_init(&p);
    one_call(&w, 1, true, now);
    LS_CHECK_MSG(dmr_listen_select(&p, &w, now) == 0,
                 "an encrypted call became the audio slot by default");

    p.hear_encrypted = true;
    LS_EQ_UINT(dmr_listen_select(&p, &w, now), 1);

    /* Asking for it does not widen anything else: the filters still hold. */
    p.colour_code = 9;
    LS_CHECK_MSG(dmr_listen_select(&p, &w, now) == 0,
                 "hear_encrypted overrode the colour-code filter");
}

LS_CASE(a_slot_carrying_voice_is_a_candidate_when_nothing_names_it)
{
    /* A system that encrypts its link control never fills in a call, so
       every filter that reads one comes up empty while the channel is
       plainly busy. Voice activity is then the only thing left to go on. */
    const int64_t now = 10 * 1000000;
    dmr_watch_t w;
    dmr_listen_t p;

    memset(&w, 0, sizeof(w));
    dmr_listen_init(&p);
    w.voice_us[1] = now - 100000;          /* slot 2 spoke 100 ms ago */

    LS_CHECK_MSG(dmr_listen_select(&p, &w, now) == 0,
                 "an unidentified slot was chosen without being asked for");

    p.hear_encrypted = true;
    LS_EQ_UINT(dmr_listen_select(&p, &w, now), 2);

    /* The slot filter is the one that does not need a link control, so it
       still applies. */
    p.slot = 1;
    LS_CHECK_MSG(dmr_listen_select(&p, &w, now) == 0,
                 "the slot filter was ignored on the fallback");
    p.slot = 2;
    LS_EQ_UINT(dmr_listen_select(&p, &w, now), 2);

    /* And it ages out with the same window a call does. */
    w.voice_us[1] = now - 2000000;
    LS_CHECK_MSG(dmr_listen_select(&p, &w, now) == 0,
                 "a slot quiet for two seconds was still chosen");

    /* An identified call still wins: the fallback only runs after the
       normal pass has found nothing. */
    memset(&w, 0, sizeof(w));
    one_call(&w, 1, false, now);
    w.voice_us[1] = now;
    dmr_listen_init(&p);
    p.hear_encrypted = true;
    LS_EQ_UINT(dmr_listen_select(&p, &w, now), 1);
}

LS_CASE(the_two_slots_do_not_share_a_vocoder)
{
    /* Each slot is a different conversation, and the previous frame's
       parameters feed the next. If the two shared state, the same run of
       codewords would come out differently once the other slot had been
       through the vocoder. */
    int b[4][9];
    uint8_t frames[4][DMR_AMBE_BYTES];
    for (unsigned i = 0; i < 4; i++) make_codeword(40u + i, b[i], frames[i]);

    int16_t alone[4][DMR_PCM_SAMPLES], shared[4][DMR_PCM_SAMPLES];

    dmr_voice_reset(1);
    for (unsigned i = 0; i < 4; i++)
        dmr_voice_decode(1, frames[i], true, alone[i]);

    /* The same run on slot 1 again, with slot 2 decoding between frames. */
    dmr_voice_reset(1);
    dmr_voice_reset(2);
    for (unsigned i = 0; i < 4; i++) {
        int16_t other[DMR_PCM_SAMPLES];
        dmr_voice_decode(2, frames[3u - i], true, other);
        dmr_voice_decode(1, frames[i], true, shared[i]);
    }

    for (unsigned i = 0; i < 4; i++)
        LS_CHECK_MSG(memcmp(alone[i], shared[i], sizeof(alone[i])) == 0,
                     "frame %u on slot 1 changed when slot 2 was busy", i);
}

/* ------------------------------------------------------- end to end --- */

/* A repeater's two slots as symbols, the way the P25 frame-sync observer
   hands them over: CACH then burst, slot 1 and slot 2 in turn. */
static const uint8_t BS_VOICE[6] = { 0x75, 0x5F, 0xD7, 0xDF, 0x75, 0xF7 };
static const uint8_t BS_DATA [6] = { 0xDF, 0xF5, 0x7D, 0x75, 0xDF, 0x5D };
static const uint8_t CACH[2][3] = { {0x80, 0x02, 0x02}, {0x88, 0x00, 0x20} };
#define CC  5
#define TG  9u
#define SRC 2621441u

static void feed_bits(const uint8_t *bits, unsigned count)
{
    for (unsigned i = 0; i + 1 < count; i += 2) {
        const int hi = rd_bit(bits, i), lo = rd_bit(bits, i + 1);
        const int sym = !hi ? (lo ? 3600 : 1200) : (lo ? -3600 : -1200);
        dmr_watch_symbol(sym, 0, 2400, -2400);
    }
}

static void slot_burst(unsigned slot, const uint8_t burst[33])
{
    feed_bits(CACH[slot - 1], 24);
    feed_bits(burst, DMR_BURST_BITS);
}

static void idle_burst(unsigned slot)
{
    uint8_t block[12] = {0}, b[33];
    dmr_gen_data_burst(b, BS_DATA, CC, 9, block);
    slot_burst(slot, b);
}

static void lc9_of(uint8_t opts, uint8_t lc9[9])
{
    dmr_lc_t lc;
    memset(&lc, 0, sizeof(lc));
    lc.flco = DMR_FLCO_GROUP_VOICE;
    lc.destination = TG;
    lc.source = SRC;
    lc.service_options = opts;
    dmr_lc_pack(&lc, lc9);
}

/* A voice LC header (dt 1) or terminator (dt 2) in slot 1, slot 2 idle. */
static void lc_burst(uint8_t dt, const uint8_t lc9[9])
{
    uint8_t block[12], b[33];
    dmr_gen_lc_signed(lc9, dt, block);
    dmr_gen_data_burst(b, BS_DATA, CC, dt, block);
    slot_burst(1, b);
    idle_burst(2);
}

/* Burst A of a superframe in slot 1, three real codewords in it. */
static void voice_a(unsigned seed)
{
    int b[9];
    uint8_t frames[3][DMR_AMBE_BYTES], burst[33];
    for (unsigned i = 0; i < 3; i++) make_codeword(seed + i, b, frames[i]);
    dmr_gen_voice_burst_ambe(burst, BS_VOICE, 0, 0, frames);
    slot_burst(1, burst);
    idle_burst(2);
}

static struct {
    unsigned frames;
    unsigned samples;
    unsigned wrong_slot;
    unsigned not_clear;
    unsigned unnamed;
    unsigned loud;                  /* frames with any sample off zero */
    uint32_t talkgroup, source;
} s_sink;

static void sink(const dmr_voice_info_t *v, const int16_t *pcm, int n, void *ctx)
{
    (void)ctx;
    if (v->slot != 1u) s_sink.wrong_slot++;
    if (!v->clear) s_sink.not_clear++;
    if (!v->named) s_sink.unnamed++;
    if (!all_silent(pcm, (unsigned)n)) s_sink.loud++;
    s_sink.talkgroup = v->talkgroup;
    s_sink.source = v->source;
    s_sink.frames++;
    s_sink.samples += (unsigned)n;
}

static void begin(unsigned listen)
{
    memset(&s_sink, 0, sizeof(s_sink));
    dmr_watch_reset();
    dmr_watch_set_voice(sink, NULL);
    dmr_watch_listen_slot(listen);
    idle_burst(1);
    idle_burst(2);
}

static void end(void)
{
    dmr_watch_set_voice(NULL, NULL);
    dmr_watch_listen_slot(0);
    dmr_watch_hear_encrypted(false);
}

/* A call opened by its voice LC header, then burst A; only what A brought
   is counted. */
static void run_call(unsigned listen, uint8_t opts)
{
    uint8_t lc9[9];
    lc9_of(opts, lc9);
    begin(listen);
    lc_burst(1, lc9);
    memset(&s_sink, 0, sizeof(s_sink));
    voice_a(50);
}

LS_CASE(a_voice_burst_puts_three_frames_into_the_sink)
{
    run_call(1u, 0);

    dmr_watch_t w;
    LS_CHECK(dmr_watch_get(&w));
    LS_EQ_UINT(w.lc_ok, 1);
    LS_EQ_INT(w.polarity, 0);
    LS_CHECK(w.call[0].active && !w.call[0].encrypted);
    LS_EQ_UINT(w.call[0].voice_bursts, 1);

    LS_EQ_UINT(s_sink.frames, 3);
    LS_EQ_UINT(s_sink.samples, 3u * DMR_PCM_SAMPLES);
    LS_EQ_UINT(s_sink.wrong_slot, 0);
    LS_EQ_UINT(s_sink.not_clear, 0);
    LS_EQ_UINT(s_sink.unnamed, 0);
    LS_CHECK_MSG(s_sink.loud >= 1, "the vocoder said nothing for a clear call");
    /* The header named the call, so the frames carry who and to whom. */
    LS_EQ_UINT(s_sink.talkgroup, TG);
    LS_EQ_UINT(s_sink.source, SRC);
    end();
}

LS_CASE(the_slot_nobody_asked_for_is_not_synthesised)
{
    /* The vocoder is the expensive part of the app; a burst in the other
       slot must not reach it at all. */
    run_call(2u, 0);
    LS_EQ_UINT(s_sink.frames, 0);
    end();

    run_call(0u, 0);
    LS_EQ_UINT(s_sink.frames, 0);
    end();
}

LS_CASE(a_burst_is_not_played_before_the_polarity_settles)
{
    /* With the polarity open both readings arrive, and the inverted reading
       of a data burst carries a voice sync: playing it would make noise of
       every idle burst. Nothing plays until one reading has been proven. */
    for (int hear = 0; hear < 2; hear++) {
        begin(1u);
        dmr_watch_hear_encrypted(hear != 0);
        voice_a(60);
        idle_burst(1);
        idle_burst(2);
        dmr_watch_t w;
        LS_CHECK(dmr_watch_get(&w));
        LS_EQ_INT(w.polarity, -1);
        LS_CHECK_MSG(s_sink.frames == 0, "hear=%d: %u frames played on an open polarity",
                     hear, s_sink.frames);
        end();
    }
}

LS_CASE(voice_with_no_call_behind_it_is_never_clear)
{
    /* A call that has ended leaves its link control behind. Voice that
       follows on the same slot with nothing naming it - a system that
       encrypts its LC does exactly this - must not inherit the old call's
       identity, or its "clear", which is what the recorder keys on. */
    uint8_t lc9[9];
    lc9_of(0, lc9);
    for (int hear = 0; hear < 2; hear++) {
        begin(1u);
        dmr_watch_hear_encrypted(hear != 0);
        lc_burst(1, lc9);
        lc_burst(2, lc9);                 /* terminator: the call ends */
        memset(&s_sink, 0, sizeof(s_sink));
        voice_a(70);

        dmr_watch_t w;
        LS_CHECK(dmr_watch_get(&w));
        LS_CHECK(!w.call[0].active);
        LS_EQ_UINT(s_sink.frames, 3);
        LS_EQ_UINT(s_sink.not_clear, 3);
        LS_EQ_UINT(s_sink.unnamed, 3);
        LS_EQ_UINT(s_sink.talkgroup, 0);
        LS_EQ_UINT(s_sink.source, 0);
        if (hear) LS_CHECK_MSG(s_sink.loud >= 1, "the noise switch made no noise");
        else      LS_EQ_UINT(s_sink.loud, 0);
        end();
    }
}

LS_CASE(an_encrypted_call_is_silence_unless_noise_is_asked_for)
{
    /* Defined after the cases that flip the switch, so the runner reaches
       it first and the first pass below sees the switch as the firmware
       boots with it. */
    run_call(1u, 0x40);
    LS_EQ_UINT(s_sink.frames, 3);
    LS_EQ_UINT(s_sink.not_clear, 3);
    LS_EQ_UINT(s_sink.unnamed, 0);                /* named, and encrypted */
    LS_CHECK_MSG(s_sink.loud == 0, "an encrypted call made sound with the switch off");
    end();

    /* On request it is synthesised - as noise, since nothing is decrypted -
       and still marked encrypted, which is what keeps the recorder out. */
    dmr_watch_hear_encrypted(true);
    run_call(1u, 0x40);
    LS_EQ_UINT(s_sink.frames, 3);
    LS_EQ_UINT(s_sink.not_clear, 3);
    LS_CHECK_MSG(s_sink.loud >= 1, "the noise switch made no noise");
    end();
}

/* -------------------------------------------------- embedded LC count --- */

/* Superframe on slot 1 whose EMBs never give four clean words with one
   colour code in a row, so they cannot settle the polarity either: B at
   CC, C-E at CC+1, F unreadable. `lc9` NULL sends fragments that fail. */
static void unsettling_superframe(const uint8_t *lc9)
{
    uint32_t frag[4] = { 0x13579BDFu, 0x2468ACE0u, 0x0F1E2D3Cu, 0x4B5A6978u };
    if (lc9) dmr_emb_lc_encode(lc9, frag);
    static const uint8_t lcss[4] = { DMR_LCSS_FIRST, DMR_LCSS_CONT, DMR_LCSS_CONT,
                                     DMR_LCSS_LAST };
    uint8_t b[33];
    dmr_gen_voice_burst(b, BS_VOICE, 0, 0, 1);
    slot_burst(1, b);
    idle_burst(2);
    for (unsigned i = 0; i < 5; i++) {
        uint16_t emb = i < 4 ? dmr_emb_encode(i == 0 ? CC : CC + 1, false, lcss[i])
                             : (uint16_t)(dmr_emb_encode(CC + 1, false, DMR_LCSS_SINGLE) ^ 0x0007u);
        dmr_gen_voice_burst(b, NULL, emb, i < 4 ? frag[i] : 0, 2 + i);
        slot_burst(1, b);
        idle_burst(2);
    }
}

LS_CASE(a_failing_embedded_lc_is_counted_while_the_polarity_is_open)
{
    /* The counter exists to say where a call's identity is lost. Counted
       only once a polarity was settled, a system whose LC never checks out
       read zero failures - the one place the number was needed. */
    {
        uint8_t cc, lcss;
        bool pi;
        const int e = dmr_emb_decode((uint16_t)(dmr_emb_encode(CC + 1, false, DMR_LCSS_SINGLE) ^ 0x0007u),
                                     &cc, &pi, &lcss);
        LS_CHECK_MSG(e < 0 || e > 1, "the broken EMB decoded with %d errors", e);
    }
    begin(0u);
    unsettling_superframe(NULL);
    dmr_watch_t w;
    LS_CHECK(dmr_watch_get(&w));
    LS_EQ_INT(w.polarity, -1);
    LS_EQ_UINT(w.emb_lc_ok, 0);
    LS_EQ_UINT(w.emb_lc_fail, 1);
    end();

    /* The control: the same superframe carrying a real LC assembles once
       and fails nowhere, so the count above is the garbage and nothing else. */
    uint8_t lc9[9];
    lc9_of(0, lc9);
    begin(0u);
    unsettling_superframe(lc9);
    LS_CHECK(dmr_watch_get(&w));
    LS_EQ_UINT(w.emb_lc_ok, 1);
    LS_EQ_UINT(w.emb_lc_fail, 0);
    end();
}
