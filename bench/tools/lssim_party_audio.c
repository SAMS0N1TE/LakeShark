#include "party/party_io.h"
#include <stdlib.h>

static unsigned phase;
static int active;
void (*lssim_party_speaker)(const int16_t *, int);

uint8_t party_io_voice_caps(void)
{
    return PARTY_CAP_VOICE | (getenv("LSSIM_PARTY_NO_MIC") ? 0 : PARTY_CAP_TALK);
}
bool party_io_voice_begin(bool capture)
{
    if (active) return false;
    active = capture ? 1 : 2;
    phase = 0;
    return true;
}
void party_io_voice_end(void) { active = 0; }
int party_io_voice_read(int16_t *pcm, int n)
{
    if (active != 1) return -1;
    for (int i = 0; i < n; i++, phase++) {
        int ramp = phase % 64;
        pcm[i] = ((ramp < 32 ? ramp : 63-ramp) - 16) * 600;
    }
    return n;
}
void party_io_voice_play(const int16_t *pcm, int n)
{
    if (active == 2 && lssim_party_speaker) lssim_party_speaker(pcm, n);
}
