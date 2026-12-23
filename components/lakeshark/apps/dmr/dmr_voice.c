#include "dmr_voice.h"

#include <math.h>
#include <string.h>

#include "../../audio/ambe_vcw.h"
#include "../../../p25_phase2/upstream/mbelib.h"
#include "../../../p25_phase2/upstream/ambe.h"

#if defined(ESP_PLATFORM)
#include "esp_attr.h"
#define DMR_WORK EXT_RAM_BSS_ATTR
#else
#define DMR_WORK
#endif

/* Above this the channel is too rough for the result to be speech. The
   vocoder keeps the estimate itself (0.95 decay, 0.001064 a bit error),
   and 0.096 is where DSD and OP25 both stop. */
#define MAX_REPEATS 3          /* erasures repeated before the slot goes quiet */
#define AGC_FRAMES  25          /* half a second of peaks decides the gain */

/* Shared by both slots: BP is a channel setting, not a per-call one. */
static unsigned s_bp_key;

void dmr_voice_set_bp_key(unsigned key) { s_bp_key = key & 0xFFu; }
unsigned dmr_voice_bp_key(void) { return s_bp_key; }

typedef struct {
    ls_p2_mbe_parms cur, prev, enhanced;
    ls_p2_mbe_errs  errs;
    float           er;
    float           peak[AGC_FRAMES];   /* loudest sample of recent frames */
    uint8_t         peak_at;
    float           gain;
    uint8_t         repeats;        /* concealed frames since the last good */
    bool            have_good;
    bool            ready;
} slot_voice_t;

/* The parameter sets are large and never touched from an interrupt, so on
   the device they live in PSRAM. */
static DMR_WORK slot_voice_t s_slot[2];

static dmr_voice_stats_t s_stats;
void dmr_voice_get_stats(dmr_voice_stats_t *out) { if (out) *out = s_stats; }

static slot_voice_t *bind(unsigned slot)
{
    if (slot != 1u && slot != 2u) return NULL;
    slot_voice_t *v = &s_slot[slot - 1u];
    if (!v->ready) {
        ls_p2_mbe_initMbeParms(&v->cur, &v->prev, &v->enhanced);
        ls_p2_mbe_initErrParms(&v->errs);
        v->er = 0.0f;
        memset(v->peak, 0, sizeof(v->peak));
        v->peak_at = 0;
        v->gain = 1.0f;
        v->repeats = 0;
        v->have_good = false;
        v->ready = true;
    }
    return v;
}

static void silence(int16_t pcm[DMR_PCM_SAMPLES])
{
    memset(pcm, 0, DMR_PCM_SAMPLES * sizeof(pcm[0]));
}

/* The vocoder's own scale is quiet, and sending it to the speaker untouched
   is why this sounded like nothing else that decodes DMR. This is the gain
   DSD uses - so dsd-fme and the P25 path in this repo use it too: the
   loudest sample of the last twenty-five frames sets it, it climbs a tenth
   of the way at a time and drops the moment it has to, and it never goes
   under unity. Each slot keeps its own, because the two are different
   conversations at different strengths.

   The vocoder can also overshoot and can produce a NaN; clamp rather than
   wrap, and write silence rather than let one reach the codec. */
static void emit(slot_voice_t *v, const float *f, int16_t pcm[DMR_PCM_SAMPLES])
{
    float amax = 0.0f;
    for (unsigned i = 0; i < DMR_PCM_SAMPLES; i++) {
        const float a = fabsf(f[i]);
        if (isfinite(a) && a > amax) amax = a;
    }
    v->peak[v->peak_at] = amax;
    if (++v->peak_at >= AGC_FRAMES) v->peak_at = 0;

    amax = 0.0f;
    for (unsigned i = 0; i < AGC_FRAMES; i++)
        if (v->peak[i] > amax) amax = v->peak[i];

    float gain = amax > 0.0f ? 22937.0f / amax : 50.0f;
    if (gain > 200.0f) gain = 200.0f;
    if (gain < 1.0f)   gain = 1.0f;
    /* Up slowly, down at once: a frame that suddenly gets loud must not be
       clipped while the gain takes its time coming back. */
    if (gain > v->gain) gain = v->gain + (gain - v->gain) * 0.1f;
    v->gain = gain;

    for (unsigned i = 0; i < DMR_PCM_SAMPLES; i++) {
        const float s = f[i] * gain;
        if (!isfinite(s)) { pcm[i] = 0; continue; }
        pcm[i] = (int16_t)(s > 32760.0f ? 32760.0f : s < -32760.0f ? -32760.0f : s);
    }
}

static bool synth(slot_voice_t *v, int16_t pcm[DMR_PCM_SAMPLES])
{
    float f[DMR_PCM_SAMPLES];
    ls_p2_mbe_spectralAmpEnhance(&v->cur);
    ls_p2_mbe_synthesizeSpeechf(f, &v->cur, &v->prev, 3);
    emit(v, f, pcm);
    ls_p2_mbe_moveMbeParms(&v->cur, &v->prev);
    return true;
}

void dmr_voice_reset(unsigned slot)
{
    if (slot != 1u && slot != 2u) return;
    s_slot[slot - 1u].ready = false;
    (void)bind(slot);
}

bool dmr_voice_decode(unsigned slot, const uint8_t frame[DMR_AMBE_BYTES],
                      bool synthesise, int16_t pcm[DMR_PCM_SAMPLES])
{
    slot_voice_t *v = bind(slot);
    if (!v || !frame || !pcm) { if (pcm) silence(pcm); return false; }

    int b[9];
    const int n = ambe_vcw_decode_bp(frame, b, &v->errs.E0, &v->errs.E1, s_bp_key);
    s_stats.frames++;
    s_stats.bits_fixed += (uint32_t)n;
    v->er = 0.95f * v->er + 0.001064f * (float)n;   /* shown, no longer gates */

    if (!synthesise) {
        /* The frame counted towards the error estimate - it is still a
           measurement of the channel - but nothing is synthesised and the
           vocoder's history is left where it was. */
        silence(pcm);
        return false;
    }

    /* No running-error slot mute. dsd-fme does not have one on the DMR voice
       path - it counts errors for the stats and synthesises every frame - and
       the one here was carried over from the NXDN code, where it silenced a
       whole slot on a rough patch that the per-frame handling would have
       carried through. The caller asked for every frame it can get, true or
       false; the only gate left is the vocoder's own erasure handling. */
    const int rc = ls_p2_mbe_dequantizeAmbe2250Parms(&v->cur, &v->prev, &v->errs, b);

    /* 1 is an erasure, 3 a tone frame: in both the parameters were not
       trusted, so the vocoder repeats the last good ones rather than
       synthesise noise - up to three times, then silence, which is what
       mbelib's own process function does. A clean frame resets the run. */
    if (rc != 0) return dmr_voice_conceal(slot, pcm);

    v->repeats = 0;
    v->have_good = true;
    return synth(v, pcm);
}

bool dmr_voice_conceal(unsigned slot, int16_t pcm[DMR_PCM_SAMPLES])
{
    slot_voice_t *v = bind(slot);
    if (!v || !pcm) { if (pcm) silence(pcm); return false; }

    if (!v->have_good || v->repeats >= MAX_REPEATS) {
        silence(pcm);
        s_stats.silent++;
        return false;
    }
    v->repeats++;
    s_stats.repeated++;
    ls_p2_mbe_useLastMbeParms(&v->cur, &v->prev);
    return synth(v, pcm);
}

float dmr_voice_error_rate(unsigned slot)
{
    const slot_voice_t *v = bind(slot);
    return v ? v->er : 0.0f;
}
