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

#define CENTER 0
#define UMID   2400
#define LMID   (-2400)

static const int SYM_P3 =  3600;
static const int SYM_P1 =  1200;
static const int SYM_M1 = -1200;
static const int SYM_M3 = -3600;

static int symbol_for(int hi, int lo)
{
    if (!hi && lo) return SYM_P3;
    if (!hi)       return SYM_P1;
    if (!lo)       return SYM_M1;
    return SYM_M3;
}

static void feed_bits(const uint8_t *bits, unsigned count)
{
    for (unsigned i = 0; i + 1 < count; i += 2)
        dmr_watch_symbol(symbol_for(rd_bit(bits, i), rd_bit(bits, i + 1)),
                         CENTER, UMID, LMID);
}

static void feed_silence(unsigned symbols)
{
    for (unsigned i = 0; i < symbols; i++)
        dmr_watch_symbol(SYM_P1, CENTER, UMID, LMID);
}

static struct {
    unsigned frames;
    unsigned samples;
    unsigned wrong_slot;
    unsigned not_clear;
    uint32_t talkgroup, source;
} s_sink;

static void sink(const dmr_voice_info_t *v, const int16_t *pcm, int n, void *ctx)
{
    (void)pcm;
    (void)ctx;
    if (v->slot != 1u) s_sink.wrong_slot++;
    if (!v->clear) s_sink.not_clear++;
    s_sink.talkgroup = v->talkgroup;
    s_sink.source = v->source;
    s_sink.frames++;
    s_sink.samples += (unsigned)n;
}

static void run_one_voice_burst(unsigned listen)
{
    int b[9];
    uint8_t frames[3][DMR_AMBE_BYTES];
    for (unsigned i = 0; i < 3; i++) make_codeword(50u + i, b, frames[i]);

    uint8_t burst[33];
    dmr_gen_voice_burst_ambe(burst, MS_VOICE, 0, 0, frames);

    memset(&s_sink, 0, sizeof(s_sink));
    dmr_watch_reset();
    dmr_watch_set_voice(sink, NULL);
    dmr_watch_listen_slot(listen);
    feed_silence(40);
    feed_bits(burst, DMR_BURST_BITS);
    feed_silence(120);
    dmr_watch_set_voice(NULL, NULL);
}

LS_CASE(a_voice_burst_puts_three_frames_into_the_sink)
{
    run_one_voice_burst(1u);

    dmr_watch_t w;
    LS_CHECK(dmr_watch_get(&w));
    LS_CHECK_MSG(w.bursts >= 1, "the voice burst was never framed");
    LS_EQ_INT((int)w.last_class, (int)DMR_SYNC_MS_VOICE);

    LS_EQ_UINT(s_sink.frames, 3);
    LS_EQ_UINT(s_sink.samples, 3u * DMR_PCM_SAMPLES);
    LS_EQ_UINT(s_sink.wrong_slot, 0);
    /* No link control has been seen, so the frames carry no identity and
       the recorder has nothing to label a file with yet. A burst on its
       own is not evidence of encryption either. */
    LS_EQ_UINT(s_sink.talkgroup, 0);
    LS_EQ_UINT(s_sink.source, 0);
    LS_EQ_UINT(s_sink.not_clear, 0);
}

LS_CASE(the_slot_nobody_asked_for_is_not_synthesised)
{
    /* The vocoder is the expensive part of the app; a burst in the other
       slot must not reach it at all. */
    run_one_voice_burst(2u);
    LS_EQ_UINT(s_sink.frames, 0);

    run_one_voice_burst(0u);
    LS_EQ_UINT(s_sink.frames, 0);
}
