/* The vocoder's 8 kHz to the player's 16 kHz (audio_voice_up.h): the voice
 * comes through as it was, without its mirror above 4 kHz, and it does not
 * matter how it was cut into pieces.
 */
#include "ls_test.h"
#include "audio_voice_up.h"

#include <stdlib.h>

#define N 4096
static int16_t s_in[N], s_out[2 * N], s_cut[2 * N];
static audio_voice_up_t s_up;

static void up(int16_t *out, int piece)
{
    memset(&s_up, 0, sizeof(s_up));
    for (int i = 0; i < N; i += piece)
        audio_voice_up(&s_up, s_in + i, N - i < piece ? N - i : piece, out + 2 * i);
}

/* Level of one tone in the output, against the tone put in, in dB. */
static float level(float hz, float amp)
{
    double a = 0, b = 0;
    const int from = 512, n = 6400;
    for (int i = 0; i < n; i++) {
        const double p = 2.0 * 3.14159265358979 * hz * i / 16000.0;
        a += s_out[from + i] * cos(p);
        b += s_out[from + i] * sin(p);
    }
    return (float)(20.0 * log10(2.0 * sqrt(a * a + b * b) / n / amp + 1e-9));
}

LS_CASE(a_tone_keeps_its_level_and_leaves_no_mirror)
{
    static const float HZ[] = { 200, 500, 1000, 2000, 3000, 3400 };
    for (unsigned t = 0; t < sizeof(HZ) / sizeof(HZ[0]); t++) {
        for (int i = 0; i < N; i++)
            s_in[i] = (int16_t)lrint(10000.0 * sin(2.0 * 3.14159265358979 * HZ[t] * i / 8000.0));
        up(s_out, 160);
        const float is = level(HZ[t], 10000.0f), mirror = level(8000.0f - HZ[t], 10000.0f);
        ls_note("%4.0f Hz: %.2f dB, mirror %.1f dB", (double)HZ[t], (double)is, (double)mirror);
        LS_CHECK_MSG(fabsf(is) < 0.2f, "%.0f Hz came out at %.2f dB", (double)HZ[t], (double)is);
        LS_CHECK_MSG(mirror < -40.0f, "%.0f Hz mirrored at %.1f dB", (double)HZ[t], (double)mirror);
    }
}

LS_CASE(the_pieces_it_is_cut_into_do_not_show)
{
    ls_rng_t rng;
    ls_rng_seed(&rng, 7);
    for (int i = 0; i < N; i++) s_in[i] = (int16_t)(ls_rng_u32(&rng) >> 9);
    up(s_out, 160);
    static const int PIECE[] = { 1, 7, 61, 62, 63, 512 };
    for (unsigned p = 0; p < sizeof(PIECE) / sizeof(PIECE[0]); p++) {
        up(s_cut, PIECE[p]);
        LS_CHECK_MSG(!memcmp(s_out, s_cut, sizeof(s_out)), "pieces of %d differ", PIECE[p]);
    }
    /* The samples themselves pass untouched, 30 later. */
    for (int i = 0; i + 30 < N; i++)
        if (s_out[2 * (i + 30) + 1] != s_in[i]) { LS_CHECK_MSG(0, "sample %d changed", i); break; }
}

LS_CASE(full_scale_is_held_not_wrapped)
{
    for (int i = 0; i < N; i++) s_in[i] = (i / 3) & 1 ? 32767 : -32768;
    up(s_out, 160);
    for (int i = 200; i < 2 * N - 1; i++)
        if (abs(s_out[i] - s_out[i - 1]) > 50000) { LS_CHECK_MSG(0, "wrapped at %d", i); break; }
}
