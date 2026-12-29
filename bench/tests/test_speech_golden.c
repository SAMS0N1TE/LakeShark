/* The four voices as they were on 2026-12-24, with the old reading. A new
   voice or a better reading must not move a single sample of them.

   The reference is exact where this machine's maths library gives the same
   last digits as the one that made it. Elsewhere the length must match and
   the level in each eighth of the clip must be within 2 %. */
#include "ls_test.h"
#include "speech_engine.h"

#include <stdint.h>
#include <stdlib.h>

#define READY "RECEIVER READY."
#define GA    "NEW CONTACT. NOVEMBER ONE TWO THREE ALFA BRAVO . GENERAL AVIATION."
#define F433  "Signal on 433.920 MHz, -62 dBm"

static const struct {
    int voice; const char *text; int n; uint64_t hash; int level[8];
} WANT[] = {
    { 0, READY,  24880, 0xa363c15b60e3241cull, { 6605, 4557, 6766, 6967, 5911, 5622, 4641, 0 } },
    { 0, GA   , 113360, 0xfb04a877b68cee01ull, { 6239, 4642, 6627, 5323, 6204, 4296, 6645, 5097 } },
    { 0, F433 ,  99120, 0x4eadfeed38256f83ull, { 6048, 6461, 5527, 6212, 6560, 6285, 2639, 5162 } },
    { 1, READY,  24880, 0xea84ce193344717dull, { 7143, 4814, 6903, 6978, 6128, 5854, 5393, 0 } },
    { 1, GA   , 113360, 0xa82fcaf8810586efull, { 6791, 5015, 7007, 5799, 6681, 4464, 7046, 5434 } },
    { 1, F433 ,  99120, 0xaf93cd2780fccc92ull, { 6327, 6926, 5787, 6670, 7005, 6517, 2664, 5425 } },
    { 2, READY,  23680, 0x804b900684a199d5ull, { 2875, 1351, 2079, 5443, 4378, 3524, 1935, 0 } },
    { 2, GA   , 108720, 0x3ef8d49853630140ull, { 3576, 2959, 4521, 2514, 4677, 3138, 4234, 2544 } },
    { 2, F433 ,  93280, 0xb17be144c315832bull, { 3682, 4221, 2563, 3314, 3554, 3914, 1802, 2006 } },
    { 3, READY,  27360, 0xe5448df9ce8033e3ull, { 3620, 1542, 2122, 4420, 4812, 3015, 2173, 0 } },
    { 3, GA   , 124880, 0xdabd0a9d53e54655ull, { 3618, 2715, 4133, 2958, 4311, 3196, 4225, 2931 } },
    { 3, F433 , 107280, 0xa74ebfac9351f074ull, { 4092, 3650, 3569, 3592, 3681, 3856, 2173, 2233 } },
};

static uint8_t s_arena[64 * 1024];
static int16_t s_pcm[16 * SPEECH_RATE_HZ];
static int     s_n;

static bool sink(const int16_t *pcm, int n, void *ctx)
{
    (void)ctx;
    for (int i = 0; i < n && s_n < (int)(sizeof(s_pcm) / sizeof(s_pcm[0])); i++) s_pcm[s_n++] = pcm[i];
    return true;
}

static uint64_t fnv(const void *p, size_t n)
{
    const uint8_t *b = p;
    uint64_t h = 0xcbf29ce484222325ull;
    while (n--) h = (h ^ *b++) * 0x100000001b3ull;
    return h;
}

/* The functions the synthesizer uses, over a range, as one number. */
static uint64_t maths(void)
{
    static float f[4 * 256];
    for (int i = 0; i < 256; i++) {
        volatile float x = 0.0173f * (float)(i + 1);
        f[4 * i] = sinf(x); f[4 * i + 1] = cosf(x); f[4 * i + 2] = expf(-x); f[4 * i + 3] = powf(x, 2.0f / 3.0f);
    }
    return fnv(f, sizeof(f));
}
#define MATHS_OF_REFERENCE 0x11fb3e3ea9646b8dull

LS_CASE(the_four_voices_have_not_changed)
{
    LS_EQ_INT(speech_engine_init(), SPEECH_ENGINE_OK);
    const uint64_t here = maths();
    const bool exact = here == MATHS_OF_REFERENCE;
    if (!exact) ls_note("other maths library (0x%016llx): comparing levels", (unsigned long long)here);
    for (size_t i = 0; i < sizeof(WANT) / sizeof(WANT[0]); i++) {
        s_n = 0;
        LS_EQ_INT(speech_engine_say((speech_voice_t)WANT[i].voice, WANT[i].text, s_arena, sizeof(s_arena), sink, NULL, NULL),
                  SPEECH_ENGINE_OK);
        LS_EQ_INT(s_n, WANT[i].n);
        const uint64_t h = fnv(s_pcm, (size_t)s_n * sizeof(s_pcm[0]));
        if (exact) {
            LS_CHECK_MSG(h == WANT[i].hash, "voice %d no longer says \"%s\" as it did", WANT[i].voice, WANT[i].text);
            continue;
        }
        for (int k = 0; k < 8; k++) {
            const int a = (int)((long long)s_n * k / 8), b = (int)((long long)s_n * (k + 1) / 8);
            double e = 0;
            for (int j = a; j < b; j++) e += (double)s_pcm[j] * s_pcm[j];
            const double rms = sqrt(e / (b - a));
            LS_CHECK_MSG(fabs(rms - WANT[i].level[k]) <= 2 + 0.02 * WANT[i].level[k],
                         "voice %d, \"%s\", part %d: level %.0f, was %d", WANT[i].voice, WANT[i].text, k, rms, WANT[i].level[k]);
        }
    }
}

/* Going back to the old reading gives the old sound back. */
LS_CASE(the_word_table_is_only_used_when_asked)
{
    static const char T[] = "MESSAGE FROM LAKE COUNTY.";
    uint64_t h[3];
    LS_EQ_INT(speech_engine_init(), SPEECH_ENGINE_OK);
    for (int k = 0; k < 3; k++) {
        speech_engine_clear_words(k == 1);
        s_n = 0;
        speech_engine_say(SPEECH_VOICE_CALM, T, s_arena, sizeof(s_arena), sink, NULL, NULL);
        h[k] = fnv(s_pcm, (size_t)s_n * sizeof(s_pcm[0]));
    }
    speech_engine_clear_words(false);
    LS_CHECK(h[0] == h[2]);
    LS_CHECK(h[0] != h[1]);
}
