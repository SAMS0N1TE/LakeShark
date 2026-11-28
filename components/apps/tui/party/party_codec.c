#include "party_codec.h"

static const int step_size[89] = {
    7,8,9,10,11,12,13,14,16,17,19,21,23,25,28,31,34,37,41,45,50,55,60,66,
    73,80,88,97,107,118,130,143,157,173,190,209,230,253,279,307,337,371,
    408,449,494,544,598,658,724,796,876,963,1060,1166,1282,1411,1552,1707,
    1878,2066,2272,2499,2749,3024,3327,3660,4026,4428,4871,5358,5894,6484,
    7132,7845,8630,9493,10442,11487,12635,13899,15289,16818,18500,20350,
    22385,24623,27086,29794,32767
};

static int16_t advance(party_ima_t *s, int code)
{
    static const int8_t adjust[] = {-1,-1,-1,-1,2,4,6,8};
    int step = step_size[s->index];
    int delta = (step >> 3) + ((code & 4) ? step : 0) +
                ((code & 2) ? step >> 1 : 0) + ((code & 1) ? step >> 2 : 0);
    int p = s->predictor + ((code & 8) ? -delta : delta);
    int index = s->index + adjust[code & 7];
    s->index = index < 0 ? 0 : index > 88 ? 88 : index;
    return s->predictor = p < -32768 ? -32768 : p > 32767 ? 32767 : p;
}

static int nibble(party_ima_t *s, int sample)
{
    int diff = sample - s->predictor, code = 0, step = step_size[s->index];
    if (diff < 0) { code = 8; diff = -diff; }
    for (int bit = 4; bit; bit >>= 1, step >>= 1)
        if (diff >= step) { code |= bit; diff -= step; }
    advance(s, code);
    return code;
}

void party_ima_encode(party_ima_t *s, const int16_t *pcm, uint8_t *out, int bytes)
{
    for (int i = 0; i < bytes; i++) {
        int low = nibble(s, *pcm++);
        out[i] = low | (nibble(s, *pcm++) << 4);
    }
}

void party_ima_decode(party_ima_t s, const uint8_t *data, int16_t *out, int bytes)
{
    for (int i = 0; i < bytes; i++) {
        *out++ = advance(&s, data[i] & 15);
        *out++ = advance(&s, data[i] >> 4);
    }
}

int16_t party_decimate(party_decim_t *s, int16_t a, int16_t b)
{
    /* Blackman-windowed sinc, 3.5 kHz cutoff at a 16 kHz input rate. */
    static const int16_t taps[31] = {0, 1, -11, -25, 41, 125, -45, -377, -115, 819, 730, -1376, -2455, 1857, 10048, 14336, 10048, 1857, -2455, -1376, 730, 819, -115, -377, -45, 125, 41, -25, -11, 1, 0};
    s->history[s->at++ & 31] = a;
    s->history[s->at++ & 31] = b;
    int32_t sum = 0;
    for (unsigned i = 0; i < 31; i++) sum += taps[i] * s->history[(s->at - 1 - i) & 31];
    int value = sum >> 15;
    return value < -32768 ? -32768 : value > 32767 ? 32767 : value;
}
