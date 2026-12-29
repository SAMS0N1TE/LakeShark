/* lap_rate: every rate asked for is one the radio takes. */
#include "../lib/lap_rate.h"
#include "../apps/burst/trial_page.h"
#include <stdio.h>
#include <string.h>

static const lap_radio_range_t RTL[] = { { 225001, 300000 }, { 900001, 3200000 } }, HACKRF[] = { { 100000, 20000000 } }, LR[] = { { 125000, 125000 } };
static const lap_radio_range_t *now;
static int count;
static bool plain;              /* a board that knows no ranges, only the list */
int lap_radio_info2(int i, lap_radio_info2_t *o, size_t n)
{
    if (i || n < sizeof(*o) || plain) return LAP_RX_ENODEV;
    o->rate_count = (uint8_t)count;
    for (int k = 0; k < count; k++) o->rates[k] = now[k];
    return 0;
}
int lap_radio_list(lap_radio_info_t *o, int max)
{
    (void)max;
    memset(o, 0, sizeof(*o));
    o->min_rate = (uint32_t)now[0].min_hz; o->max_rate = (uint32_t)now[count - 1].max_hz;
    return 1;
}
static int bad;
#define IS(what, want) do { const unsigned long g = (what); if (g != (want)) { printf("FAIL %d: %s is %lu, not %lu\n", __LINE__, #what, g, (unsigned long)(want)); bad++; } } while (0)
static bool takes(uint32_t rate) { for (int k = 0; k < count; k++) if (rate >= now[k].min_hz && rate <= now[k].max_hz) return true; return false; }

int main(void)
{
    now = RTL; count = 2;
    IS(lap_rate(0, 250000, 0), 250000);
    IS(lap_rate(0, 312500, 0), 900001);
    IS(lap_rate(0, 312500, 250000), 1000000);
    IS(lap_rate(0, 300000, 100000), 300000);
    IS(lap_rate(0, 301000, 100000), 1000000);
    IS(lap_rate(0, 8000, 0), 225001);
    IS(lap_rate(0, 9000000, 0), 3200000);           /* too slow for that: its fastest */
    IS(lap_rate(0, 3100000, 3077000), 3100000);     /* no whole number of it: from there on */
    IS(lap_rate(1, 250000, 0), 0);                  /* no such radio */
    now = LR; count = 1;
    IS(lap_rate(0, 250000, 0), 125000);
    IS(lap_rate(0, 312500, 250000), 125000);
    now = HACKRF;
    IS(lap_rate(0, 312500, 250000), 500000);
    IS(lap_rate(0, 9000000, 0), 9000000);
    plain = true;
    IS(lap_rate(0, 50000, 0), 100000);
    plain = false;
    /* whatever is asked, the radio takes it */
    static const struct { const lap_radio_range_t *r; int n; } ALL[] = { { RTL, 2 }, { HACKRF, 1 }, { LR, 1 } };
    for (int a = 0; a < 3; a++) {
        now = ALL[a].r; count = ALL[a].n;
        for (uint32_t least = 3500; least < 4000000; least += 3511)
            for (uint32_t step = 0; step <= 500000; step += 125000)
                if (!takes(lap_rate(0, least, step))) { printf("FAIL radio %d refuses %lu for %lu\n", a, (unsigned long)lap_rate(0, least, step), (unsigned long)least); return 1; }
    }
    /* BURST: every filter it offers, 3.5 kHz to 3.077 MHz, and it is as wide as asked wherever the radio can */
    for (int a = 0; a < 3; a++)
        for (uint32_t filter = 3500; filter <= 3077000; filter += 500) {
            const uint32_t want = filter * 5 / 4 > 250000u ? filter * 5 / 4 : 250000u;
            now = ALL[a].r; count = ALL[a].n;
            const uint32_t got = trial_rate_of(now, count, want), most = (uint32_t)now[count - 1].max_hz;
            if (!takes(got)) { printf("FAIL radio %d refuses %lu for the filter %lu\n", a, (unsigned long)got, (unsigned long)filter); return 1; }
            if (got < filter && got < most) { printf("FAIL radio %d: %lu is narrower than the filter %lu\n", a, (unsigned long)got, (unsigned long)filter); return 1; }
        }
    return bad;
}
