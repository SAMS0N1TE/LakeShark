#include "lr_link_detect.h"
#undef NDEBUG
#include <assert.h>
#include <stdio.h>

static void hopping(unsigned sf, unsigned rate, unsigned channels, unsigned packets_per_hop)
{
    lr_link_detect_t s;
    lr_link_init(&s, sf);
    unsigned accepted = 0;
    /* One eight-channel bank at a time, skipped packets and CAD arrival jitter. */
    for (unsigned packet = 0; packet < 2000; packet++) {
        unsigned ch = ((packet / packets_per_hop) * 7 + 3) % channels;
        unsigned bank = (packet / 53) % ((channels + 7) / 8);
        if (ch / 8 != bank || packet % 11 == 0) continue;
        int64_t t = 100 + packet * 1000000ll / rate + (packet * 13) % 51;
        lr_link_hit(&s, ch, t);
        lr_link_hit(&s, ch, t + 80);  /* second look at the same preamble */
        accepted++;
    }
    lr_link_result_t r = lr_link_result(&s);
    assert(r.kind == LR_LINK_HOPPING && r.rate_hz == rate && r.channels >= 4);
    assert(r.cadence_percent >= 72 && r.cadence_percent <= 100);
    assert(r.type == (sf ? LR_LINK_ELRS_CAD : rate == 1000 ? LR_LINK_ELRS_BURST : LR_LINK_CROSSFIRE_BURST));
    if (!sf) assert(r.confidence <= 75);
    assert(r.confidence >= 60 && r.confidence <= 100 && r.hits == accepted);
}

int main(void)
{
    hopping(5, 250, 40, 4);
    hopping(5, 200, 13, 4);
    hopping(6, 100, 40, 4);
    hopping(6, 200, 40, 2);
    hopping(7, 100, 13, 4);
    hopping(8, 50, 40, 4);
    hopping(9, 25, 13, 2);
    hopping(0, 150, 40, 1);
    hopping(0, 50, 13, 1);
    hopping(0, 1000, 40, 2);

    lr_link_detect_t s;
    lr_link_init(&s, 7);
    assert(lr_link_result(&s).kind == LR_LINK_QUIET);
    for (unsigned i = 0; i < 80; i++) lr_link_hit(&s, 12, 1 + i * 10000);
    assert(lr_link_result(&s).kind == LR_LINK_FIXED && !lr_link_result(&s).rate_hz);
    lr_link_init(&s, 7);
    uint32_t seed = 588;
    int64_t us = 0;
    for (unsigned i = 0; i < 240; i++) {
        seed = 1664525u * seed + 1013904223u;
        us += 3000 + seed % 90000;
        lr_link_hit(&s, i % 13, us);
    }
    assert(lr_link_result(&s).kind == LR_LINK_ACTIVITY);
    lr_link_init(&s, 7);
    for (unsigned i = 0; i < 60; i++) lr_link_hit(&s, i % 2, 1 + i * 10000);
    assert(lr_link_result(&s).kind == LR_LINK_ACTIVITY);

    lr_link_init(&s, 7);
    for (unsigned i = 0; i < 40; i++) lr_link_hit(&s, i % 13, i * 1000000);
    assert(lr_link_result(&s).kind == LR_LINK_ACTIVITY);

    lr_burst_t burst = {0};
    int64_t edge;
    assert(!lr_link_burst(&burst, -55, 100, &edge));
    assert(!lr_link_burst(&burst, -105, 600, &edge));
    assert(!lr_link_burst(&burst, -60, 1000, &edge));
    assert(lr_link_burst(&burst, -102, 1500, &edge) && edge == 1000);
    assert(!lr_link_burst(&burst, -60, 2000, &edge));
    assert(!lr_link_burst(&burst, -102, 22000, &edge));
    puts("CAD and carrier bursts: sparse hopping, rates, duplicates, fixed and irregular signals passed");
}
