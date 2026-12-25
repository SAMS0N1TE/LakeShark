/* Phase II from a real call's I/Q, through the production front end.
 *
 * test_p25_phase2_iq modulates known dibits; this takes I/Q off the air. The
 * input is the GopherTrunk issue 1438 archive (2026-12-06, Airspy Mini, KGFR
 * Main, WACN BEE00 / SYSID C48 / NAC C41): 25 kS/s interleaved signed 16-bit
 * I/Q, one 25 kHz slice per call, 2 s before key-up to 2 s after. Those files
 * are not ours to redistribute, so the paths come from the environment:
 *
 *   LS_P25P2_CS16_TS1   a ts1 call (after-B-771.50625-ts1-35s.cs16)
 *   LS_P25P2_CS16_TS2   a ts2 call (after-D-771.50625-ts2-28s.cs16)
 *   LS_P25P2_CS16_IDS   "wacn,sysid,nac" in hex, default "BEE00,C48,C41"
 *   LS_P25P2_CS16_WAV   a folder: each slot's decoded audio goes there as
 *                       <file>.ts1.wav / .ts2.wav (8 kHz mono), to listen to
 *
 * The adapter is the only new part: cs16 at 25 kS/s becomes float I/Q at the
 * 240 kHz the Phase II runtime takes (p25_p2_rx_float), by a 48/5 polyphase
 * windowed sinc, at a fixed level. From there it is the runtime's own path:
 * dsp_process_float_iq in Phase II CQPSK, p25_p2_slice, the decoder on the
 * call's slot. Without the files this says so and passes.
 *
 * What GopherTrunk's replay harness framed on the same files (verify-B.log,
 * verify-D.log): B 315 voice bursts and 752 CRC-valid MAC PDUs, D 287 and
 * 628. A slot's voice superframe is 4V 4V 4V 4V 2V, 18 codewords in 5
 * bursts, so 3.6 codewords a burst: about 1134 for B and 1033 for D.
 */
#include "dsp_pipeline.h"
#include "ls_test.h"
#include "p25_p2_slice.h"
#include "p25_phase2.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void sys_log(unsigned char color, const char *fmt, ...) { (void)color; (void)fmt; }

#define IN_RATE   25000
#define OUT_RATE  DSP_SAMPLE_RATE           /* 240000 */
#define UP        48                        /* 240000 / 25000 = 48 / 5 */
#define DOWN      5
#define HALF_TAPS 16                        /* input samples each side */
#define TAPS      (2 * HALF_TAPS)
#define LEVEL_RMS 0.25f                     /* complex RMS handed to the DSP */

typedef struct { float *iq; size_t pairs; } cs16_t;

/* Interleaved little-endian int16 I/Q, as float. */
static bool load_cs16(const char *path, cs16_t *out)
{
    memset(out, 0, sizeof(*out));
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    fseek(f, 0, SEEK_END);
    long bytes = ftell(f);
    fseek(f, 0, SEEK_SET);
    size_t pairs = bytes > 0 ? (size_t)bytes / 4 : 0;
    int16_t *raw = malloc(pairs * 4);
    out->iq = malloc(pairs * 2 * sizeof(float));
    bool ok = raw && out->iq && fread(raw, 4, pairs, f) == pairs;
    fclose(f);
    if (ok) {
        for (size_t i = 0; i < pairs * 2; i++) out->iq[i] = raw[i];
        out->pairs = pairs;
    }
    free(raw);
    return ok;
}

/* 25 kS/s to 240 kS/s: output n sits at input n*5/48. Its fractional part
   is one of 48 phases, each a 32-tap windowed sinc cut at 0.45 of the input
   rate (11.25 kHz; a Phase II channel is +-6 kHz). Scaled so the complex RMS
   is LEVEL_RMS. */
static float *resample(const cs16_t *in, size_t *out_pairs)
{
    static float h[UP][TAPS];
    for (int p = 0; p < UP; p++) {
        const double frac = (double)p / UP;
        double sum = 0;
        for (int k = 0; k < TAPS; k++) {
            const double x = (k - (HALF_TAPS - 1)) - frac;      /* input offset */
            const double fc = 0.45;
            const double s = fabs(x) < 1e-9 ? 2 * fc : sin(2 * M_PI * fc * x) / (M_PI * x);
            const double w = 0.42 + 0.5 * cos(M_PI * x / HALF_TAPS) + 0.08 * cos(2 * M_PI * x / HALF_TAPS);
            h[p][k] = (float)(s * (fabs(x) < HALF_TAPS ? w : 0));
            sum += h[p][k];
        }
        for (int k = 0; k < TAPS; k++) h[p][k] = (float)(h[p][k] / sum);   /* unity DC gain */
    }
    double power = 0;
    for (size_t i = 0; i < in->pairs; i++)
        power += (double)in->iq[2 * i] * in->iq[2 * i] + (double)in->iq[2 * i + 1] * in->iq[2 * i + 1];
    const float scale = power > 0 ? LEVEL_RMS / (float)sqrt(power / in->pairs) : 1.0f;

    const size_t n_out = in->pairs > TAPS ? (in->pairs - TAPS) * UP / DOWN : 0;
    float *out = malloc((n_out ? n_out : 1) * 2 * sizeof(float));
    if (!out) { *out_pairs = 0; return NULL; }
    for (size_t n = 0; n < n_out; n++) {
        const size_t pos = n * DOWN;                 /* in units of 1/48 input sample */
        const size_t base = pos / UP;
        const float *hp = h[pos % UP];
        const float *x = in->iq + 2 * base;
        float i = 0, q = 0;
        for (int k = 0; k < TAPS; k++) { i += hp[k] * x[2 * k]; q += hp[k] * x[2 * k + 1]; }
        out[2 * n] = i * scale;
        out[2 * n + 1] = q * scale;
    }
    *out_pairs = n_out;
    return out;
}

typedef struct { size_t samples; FILE *wav; } sink_t;

static void count_audio(const int16_t *pcm, size_t count, void *context)
{
    sink_t *k = context;
    k->samples += count;
    if (k->wav) fwrite(pcm, sizeof(*pcm), count, k->wav);
}

static void put32(FILE *f, uint32_t v) { for (int i = 0; i < 4; i++) fputc((int)(v >> (8 * i)) & 0xff, f); }
static void put16(FILE *f, uint16_t v) { fputc(v & 0xff, f); fputc(v >> 8, f); }

/* A 44-byte PCM header, sizes filled in by wav_close. */
static FILE *wav_open(const char *path, unsigned slot)
{
    const char *dir = getenv("LS_P25P2_CS16_WAV");
    if (!dir) return NULL;
    const char *base = strrchr(path, '/');
    const char *b2 = strrchr(path, '\\');
    if (!base || (b2 && b2 > base)) base = b2;
    base = base ? base + 1 : path;
    char name[1024];
    snprintf(name, sizeof(name), "%s/%s.ts%u.wav", dir, base, slot + 1);
    FILE *f = fopen(name, "wb");
    if (!f) { ls_note("cannot write %s", name); return NULL; }
    fwrite("RIFF", 1, 4, f); put32(f, 0); fwrite("WAVEfmt ", 1, 8, f);
    put32(f, 16); put16(f, 1); put16(f, 1); put32(f, 8000); put32(f, 16000); put16(f, 2); put16(f, 16);
    fwrite("data", 1, 4, f); put32(f, 0);
    ls_note("writing %s", name);
    return f;
}

static void wav_close(FILE *f, size_t samples)
{
    if (!f) return;
    fseek(f, 4, SEEK_SET); put32(f, (uint32_t)(36 + samples * 2));
    fseek(f, 40, SEEK_SET); put32(f, (uint32_t)(samples * 2));
    fclose(f);
}

static void ids(uint32_t *wacn, uint16_t *sys, uint16_t *nac)
{
    unsigned w = 0xBEE00, s = 0xC48, n = 0xC41;
    const char *e = getenv("LS_P25P2_CS16_IDS");
    if (e) sscanf(e, "%x,%x,%x", &w, &s, &n);
    *wacn = w; *sys = (uint16_t)s; *nac = (uint16_t)n;
}

static void note_slot(const char *path, unsigned slot, const p25p2_status_t *st, double secs)
{
    ls_note("%s ts%u: %.1f s, bursts %u, voice codewords %u (audio %u, muted %u), "
            "MAC CRC ok %u (ptt %u end %u active %u idle %u), TG %u src %u alg %02X clear %d, "
            "flips %u mistuned %u",
            path, slot + 1, secs, (unsigned)st->bursts,
            (unsigned)st->voice_frames, (unsigned)st->audio_frames, (unsigned)st->muted_frames,
            (unsigned)st->control_ok, (unsigned)st->mac_opcodes[P25P2_MAC_PTT],
            (unsigned)st->mac_opcodes[P25P2_MAC_END_PTT], (unsigned)st->mac_opcodes[P25P2_MAC_ACTIVE],
            (unsigned)st->mac_opcodes[P25P2_MAC_IDLE], (unsigned)st->talkgroup,
            (unsigned)st->source, (unsigned)st->algorithm, (int)st->clear_confirmed,
            (unsigned)st->polarity_flips, (unsigned)st->mistuned_syncs);
}

/* The runtime's Phase II path (p25_p2_runtime.c: p2_begin, p2_decode), with
   one decoder per slot on the same symbols: the runtime follows one slot,
   GopherTrunk's counts cover the carrier. st[0] is ts1, st[1] ts2. */
static bool decode_call(const char *env, p25p2_status_t st[2], sink_t pcm[2])
{
    const char *path = getenv(env);
    memset(st, 0, 2 * sizeof(*st));
    memset(pcm, 0, 2 * sizeof(*pcm));
    if (!path) { ls_skip("no P25 Phase II I/Q recording (%s, the GopherTrunk issue 1438 archive)", env); return false; }
    cs16_t in;
    LS_CHECK_MSG(load_cs16(path, &in), "cannot read %s", path);
    if (!in.pairs) return false;
    size_t pairs = 0;
    float *iq = resample(&in, &pairs);
    free(in.iq);
    LS_CHECK(iq && pairs > 0);
    if (!iq) return false;

    uint32_t wacn; uint16_t sys, nac;
    ids(&wacn, &sys, &nac);
    p25p2_decoder_t *dec[2];
    for (unsigned s = 0; s < 2; s++) {
        pcm[s].wav = wav_open(path, s);
        dec[s] = p25p2_create(count_audio, &pcm[s]);
        LS_CHECK(dec[s] && p25p2_configure(dec[s], wacn, sys, nac, s));
    }
    static dsp_state_t dsp;
    dsp_init(&dsp);
    dsp.phase2 = true;
    dsp_set_gain(&dsp, fabsf(dsp.demod_gain));
    dsp_set_mode(&dsp, DEMOD_CQPSK);
    dsp_reset_cqpsk_loops(&dsp);
    static int16_t audio[8192];
    static uint8_t sym[1024];
    for (size_t pos = 0; dec[0] && dec[1] && pos < pairs; pos += 8192) {
        const int len = (int)(pairs - pos < 8192 ? pairs - pos : 8192);
        const int count = dsp_process_float_iq(&dsp, iq + 2 * pos, len, audio, 8192);
        const int k = p25_p2_slice(audio, count, dsp.demod_gain, sym, 1024);
        for (unsigned s = 0; s < 2; s++) p25p2_push(dec[s], sym, (size_t)k);
    }
    for (unsigned s = 0; s < 2; s++) {
        if (!dec[s]) continue;
        p25p2_status(dec[s], &st[s]);
        p25p2_destroy(dec[s]);
        note_slot(path, s, &st[s], (double)pairs / OUT_RATE);
        ls_note("  ts%u audio out: %.1f s at 8 kHz", s + 1, pcm[s].samples / 8000.0);
        wav_close(pcm[s].wav, pcm[s].samples);
    }
    free(iq);
    return true;
}

/* GopherTrunk's counts for the same file (see the top) cover both slots;
   the call itself is on call_slot. */
static void check_against(const p25p2_status_t st[2], unsigned call_slot,
                          unsigned ref_voice_bursts, unsigned ref_mac)
{
    const unsigned voice = st[0].voice_frames + st[1].voice_frames;
    const unsigned mac = st[0].control_ok + st[1].control_ok;
    const unsigned want_codewords = ref_voice_bursts * 18 / 5;
    ls_note("carrier: voice codewords %u of GopherTrunk's ~%u, MAC CRC ok %u of %u",
            voice, want_codewords, mac, ref_mac);
    LS_CHECK_MSG(voice >= want_codewords * 9 / 10,
                 "voice codewords %u, want at least 90%% of %u", voice, want_codewords);
    LS_CHECK_MSG(mac >= ref_mac * 8 / 10, "MAC CRC ok %u, want at least 80%% of %u", mac, ref_mac);
    const p25p2_status_t *c = &st[call_slot];
    LS_CHECK(c->mac_opcodes[P25P2_MAC_PTT] > 0);
    LS_CHECK(c->talkgroup != 0);
    LS_CHECK(c->audio_frames > 0);
}

LS_CASE(real_phase2_call_ts1_frames_its_voice)
{
    p25p2_status_t st[2];
    sink_t pcm[2];
    if (!decode_call("LS_P25P2_CS16_TS1", st, pcm)) return;
    check_against(st, 0, 315, 752);
}

LS_CASE(real_phase2_call_ts2_frames_its_voice)
{
    p25p2_status_t st[2];
    sink_t pcm[2];
    if (!decode_call("LS_P25P2_CS16_TS2", st, pcm)) return;
    check_against(st, 1, 287, 628);
}
