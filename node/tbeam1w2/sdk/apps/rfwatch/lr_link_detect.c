#include "lr_link_detect.h"

#include <string.h>

void lr_link_init(lr_link_detect_t *s, unsigned sf)
{
    /* ExpressLRS common.cpp gives the on-air interval, including repeated sends. */
    static const uint16_t rates[][LR_LINK_RATES] = {
        {50, 150, 1000}, {200, 250}, {100, 200}, {100}, {50}, {25}
    };
    memset(s, 0, sizeof(*s));
    s->last_us = -1;
    if (sf && (sf < 5 || sf > 9)) return;
    memcpy(s->rates, rates[sf ? sf - 4 : 0], sizeof(s->rates));
    /* A preamble can trigger several CAD passes on the same channel. */
    s->blank_us = sf ? (sf >= 8 ? 10u : 8u) * (2u << sf) : 450;
}

void lr_link_hit(lr_link_detect_t *s, unsigned ch, int64_t us)
{
    if (ch >= LR_LINK_CHANNELS || us <= s->last_us) return;
    if (s->hits[ch] && us - s->channel_us[ch] < s->blank_us) return;
    if (s->last_us >= 0) {
        int64_t gap = us - s->last_us;
        s->changes += ch != s->last_channel;
        /* Discard long blind intervals between visits to this profile. */
        if (gap <= 1500000) {
            s->intervals++;
            for (unsigned i = 0; i < LR_LINK_RATES && s->rates[i]; i++) {
                int64_t cycles = gap * s->rates[i];
                int64_t whole = (cycles + 500000) / 1000000;
                int64_t error = cycles - whole * 1000000;
                if (whole && error >= -145000 && error <= 145000) {
                    s->matches[i]++;
                    s->hop_matches[i] += ch != s->last_channel;
                    /* Common multiples alone could be a much slower transmitter. */
                    unsigned a = s->cycle_gcd[i], b = (unsigned)whole;
                    while (b) {
                        unsigned rem = a % b;
                        a = b;
                        b = rem;
                    }
                    s->cycle_gcd[i] = a;
                }
            }
        }
    }
    s->last_us = s->channel_us[ch] = us;
    s->last_channel = ch;
    s->hits[ch]++;
}

lr_link_result_t lr_link_result(const lr_link_detect_t *s)
{
    lr_link_result_t r = {0};
    unsigned strongest = 0, best = LR_LINK_RATES;
    for (unsigned i = 0; i < LR_LINK_CHANNELS; i++) {
        r.hits += s->hits[i];
        r.channels += s->hits[i] != 0;
        if (s->hits[i] > strongest) strongest = s->hits[i];
    }
    if (!r.hits) return r;
    r.kind = LR_LINK_ACTIVITY;
    if (r.hits >= 5 && strongest * 100ull >= 90ull * r.hits) {
        r.kind = LR_LINK_FIXED;
        r.confidence = 60 + (r.hits > 30 ? 30 : r.hits);
        return r;
    }
    if (r.channels < 4 || s->changes < 4 || s->intervals < 8 || strongest * 2u > r.hits) return r;
    /* Prefer the fundamental when every missed packet also fits its harmonic. */
    for (unsigned i = 0; i < LR_LINK_RATES && s->rates[i]; i++) {
        if (s->cycle_gcd[i] != 1 || s->hop_matches[i] < 3) continue;
        if (best == LR_LINK_RATES || s->matches[i] > s->matches[best] + s->intervals / 16) best = i;
    }
    if (best == LR_LINK_RATES) return r;
    unsigned fit = (unsigned)(100ull * s->matches[best] / s->intervals);
    if (fit >= 72) {
        r.kind = LR_LINK_HOPPING;
        r.cadence_percent = fit;
        r.rate_hz = s->rates[best];
        r.confidence = fit / 2 + (r.channels < 12 ? r.channels : 12) +
                       (s->intervals < 32 ? s->intervals : 32);
        r.type = LR_LINK_ELRS_CAD;
        if (s->rates[2] == 1000) {
            r.type = r.rate_hz == 1000 ? LR_LINK_ELRS_BURST : LR_LINK_CROSSFIRE_BURST;
            if (r.confidence > 75) r.confidence = 75;
        }
    }
    return r;
}

bool lr_link_burst(lr_burst_t *b, float dbm, int64_t us, int64_t *edge_us)
{
    if (dbm <= -90) {
        int64_t width = us - b->start_us;
        bool hit = b->start_us && width >= 100 && width <= 14000;
        *edge_us = b->start_us;
        b->start_us = 0;
        b->armed = true;
        return hit;
    }
    if (dbm >= -78 && b->armed) {
        b->start_us = us;
        b->armed = false;
    }
    return false;
}
