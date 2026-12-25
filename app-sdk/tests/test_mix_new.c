/* MIX SCOPE's engine: the room, what is new in it, and what the presses say. */
#include "../apps/mix_scope/mix_new.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* the parts of the screen lap_when draws with; nothing is drawn here */
void lap_put_cell(int x, int y, int16_t c, uint8_t a) { (void)x; (void)y; (void)c; (void)a; }
void lap_put_str(int x, int y, const char *s, uint8_t a) { (void)x; (void)y; (void)s; (void)a; }

static int bad;
#define OK(c) do { if (!(c)) { printf("FAIL %d: %s\n", __LINE__, #c); bad++; } } while (0)

static mix_t m;
static uint32_t now, seed = 3;
static int rnd(int n) { seed = seed * 1103515245u + 12345u; return (int)(seed >> 16) % n; }
/* one round over all bands: noise at `base`, a carrier when mhz10 is in the band */
static int round_of(int base, int mhz10, int level)
{
    int got = -1;
    for (int b = 0; b < MIX_BANDS; b++) {
        int16_t db[64];
        const mix_band_t *k = &mix_band[b];
        for (int i = 0; i < k->bins; i++) {
            const int64_t d = llabs((int64_t)k->first + (int64_t)i * k->step - (int64_t)mhz10 * 100000);
            db[i] = (int16_t)(base + rnd(40));
            if (d <= (int64_t)k->khz * 500 && level > db[i]) db[i] = (int16_t)(level - rnd(15));
            if (b == 3 && i == 14) db[i] = -700;        /* a weather sensor that is always there */
        }
        now += 230;
        const int r = mix_sweep(&m, b, db, now);
        if (r != -1) got = r;
    }
    mix_look(&m, now);
    return got;
}
static int rows(int from, int to, int share)            /* 2.4 GHz: Wi-Fi 6 always, plus a run of channels */
{
    int got = -1;
    for (int r = 0; r < 12; r++) {
        uint8_t hit[84];
        for (int c = 0; c < 84; c++) hit[c] = rnd(100) < (abs(c - 37) < 9 ? 70 : 2) || (c >= from && c <= to && rnd(100) < share);
        now += 180;
        const int k = mix_row(&m, hit, now);
        if (k >= 0) got = k;
    }
    return got;
}
static void quiet_room(void)
{
    mix_learn(&m, now);
    for (int i = 0; i < 12; i++) { OK(round_of(-1000, 0, 0) == -1); rows(1, 0, 0); }
    OK(mix_learned(&m, now) == 100);
}
int main(void)
{
    char w[64];
    now = 5000;
    mix_open(&m, now);
    OK(mix_learned(&m, now) == 0);
    quiet_room();
    /* an ordinary room stays without finds, five minutes long */
    for (int i = 0; i < 200; i++) { OK(round_of(-1000, 0, 0) == -1); if (i % 8 == 0) OK(rows(1, 0, 0) == -1); }
    OK(m.n == 0);
    /* each remote is found on its band, the step nearest to it */
    static const int HZ[6] = { 3150, 3450, 3900, 4339, 8683, 9150 };
    for (int i = 0; i < 6; i++) {
        const int t = round_of(-1000, HZ[i], -500);
        OK(t == i && m.n == i + 1);
        OK(llabs((int64_t)m.t[t].f.hz - (int64_t)HZ[i] * 100000) <= 500000);
        OK(m.t[t].f.over > 300 && m.t[t].f.over < 560 && m.t[t].here && m.t[t].f.times == 1);
    }
    OK(!strcmp(mix_place(&m.t[0].f), "car keys, garages"));
    /* it goes and comes back: the same thing, the second time */
    for (int i = 0; i < 6; i++) round_of(-1000, 0, 0);
    OK(!m.t[0].here && round_of(-1000, 3150, -480) == 0 && m.n == 6 && m.t[0].f.times == 2);
    /* 2.4 GHz: Bluetooth's calling channel, and a wide one */
    int t = rows(79, 80, 95);
    OK(t == 6 && m.t[6].f.kind == MIX_24 && !strcmp(mix_place(&m.t[6].f), "Bluetooth calling"));
    rows(1, 0, 0);
    t = rows(56, 72, 95);
    OK(t >= 0 && !strcmp(mix_place(&m.t[t].f), "as wide as Wi-Fi"));
    /* the loop */
    OK(mix_loop(&m, false, false, 0, now) == -1);
    t = mix_loop(&m, false, true, 0x44, now);
    OK(t >= 0 && m.t[t].f.kind == MIX_CARD && m.t[t].f.atqa == 0x44);
    /* the light of the keyboard: the whole band 15 dB up, that is no find but another room */
    const int had = m.n;
    OK(round_of(-850, 0, 0) == -1);
    OK(round_of(-850, 0, 0) == -2 && m.shift > 120 && m.shift < 180 && m.n == had);
    quiet_room();
    /* and off again */
    round_of(-1000, 0, 0);
    /* presses: what is said about them */
    lap_press_t p = { .print = 1, .short_us = 350, .n = 49, .bits = 25, .times = 4 };
    OK(mix_burst(&m, 0, &p, now)); mix_words(&m.t[0].f, w, sizeof(w)); OK(!strcmp(w, "1 press read"));
    OK(!mix_burst(&m, 0, &p, now + 400));                               /* the button is still down */
    OK(mix_burst(&m, 0, &p, now + 3000)); mix_words(&m.t[0].f, w, sizeof(w)); OK(!strcmp(w, "the same code twice"));
    lap_press_t cut = p; cut.print = 9; cut.times = 1;
    OK(!mix_burst(&m, 0, &cut, now + 6000) && m.t[0].f.presses == 2);   /* a faulty catch is not another code */
    p.print = 2; mix_burst(&m, 0, &p, now + 9000); mix_words(&m.t[0].f, w, sizeof(w)); OK(!strcmp(w, "2 codes in 3 presses"));
    for (int i = 0; i < 9; i++) {
        p.print = 100u + (unsigned)i;
        OK(mix_burst(&m, 1, &p, now + 3000u * (unsigned)i));
        mix_words(&m.t[1].f, w, sizeof(w));
        if (i == 1) OK(!strcmp(w, "another code each time, 2 presses"));
        if (i == 2) OK(!strcmp(w, "3 presses, 3 codes: rolling, or 3 buttons"));
    }
    OK(!strcmp(w, "9 presses, 9 codes: rolling, or 9 buttons"));
    /* more things than there is room for: a named one stays */
    strcpy(m.t[0].f.name, "GATE");
    for (int i = 0; i < 30; i++) { round_of(-1000, 9020 + i * 8, -500); now += 10000; }
    OK(m.n == MIX_THINGS && !strcmp(m.t[0].f.name, "GATE"));
    mix_forget(&m, 0);
    OK(m.n == MIX_THINGS - 1 && !m.t[0].f.name[0]);
    printf(bad ? "%d failed\n" : "ok\n", bad);
    return bad != 0;
}
