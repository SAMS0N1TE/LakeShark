/* lap_alive: who is on the air, a list that changes, days that pass. */
#include "../lib/lap_alive.h"
#include <stdio.h>
#include <string.h>
static int bad;
#define OK(c) do { if (!(c)) { printf("FAIL %d: %s\n", __LINE__, #c); bad++; } } while (0)
static lap_alive_t K; static lap_alive_now_t N;
static uint32_t ms = 1000;
static void go(int busy, int level, uint32_t day, int hour) {
    for (int i = 0; i < (int)K.n; i++) lap_alive_level(&N, i, i == busy ? level : -1100 + i % 4 * 10);
    ms += 1000; N.round_ms = 1000;
    lap_alive_round(&K, &N, 0, (int)K.n, ms, day, hour, 30);
}
int main(void)
{
    uint32_t hz[LAP_ALIVE_MAX];
    for (int i = 0; i < 20; i++) hz[i] = 462000000u + (uint32_t)i * 12500u;
    OK(lap_alive_list(&K, &N, hz, 20) == 20 && K.n == 20 && lap_alive_over(&N, 0) == -1);
    go(-1, 0, 100, 9);
    OK(!lap_alive_is(&K, &N, 3) && lap_alive_over(&N, 3) <= 3 && lap_alive_hour(&K, 3, 0, 9) == 0 && lap_alive_hour(&K, 3, 0, 8) == -1);
    go(3, -800, 100, 9);
    OK(!N.c[3].open);                                   /* one look alone is not believed */
    go(3, -800, 100, 9); go(3, -1040, 100, 9);          /* fades, but stays open above 5 dB */
    OK(N.c[3].open && K.c[3].times == 1 && K.c[3].air_s == 1 && K.c[3].day == 100 && K.c[3].min == 9 * 60 + 30);
    go(3, -1100, 100, 9);
    OK(!N.c[3].open && lap_alive_is(&K, &N, 3) && !lap_alive_is(&K, &N, 4) && lap_alive_hour(&K, 3, 0, 9) == 1);
    /* one that never stops, among quiet ones */
    for (int i = 0; i < 6; i++) go(7, -700, 101, 10);
    OK(N.c[7].open && lap_alive_over(&N, 7) > 30 && lap_alive_looked(&K) == 2 && lap_alive_days(&K, 3) == 1 && lap_alive_hour(&K, 3, 1, 9) == 1);
    /* a shorter list with a new one in front: what is known of the rest stays */
    uint32_t two[4] = {155000000u, hz[3], hz[7], hz[9]};
    lap_alive_list(&K, &N, two, 4);
    OK(K.n == 4 && K.c[0].hz == two[0] && !K.c[0].times && K.c[1].hz == hz[3] && K.c[1].times == 1 && K.c[2].hz == hz[7] && K.c[2].air_s >= 4);
    OK(lap_alive_is(&K, &N, 1) && !N.c[1].heard_ms);
    /* a full list turned over with another full one */
    for (int i = 0; i < LAP_ALIVE_MAX; i++) hz[i] = 400000000u + (uint32_t)i * 25000u;
    lap_alive_list(&K, &N, hz, LAP_ALIVE_MAX);
    for (int i = 0; i < LAP_ALIVE_MAX; i++) K.c[i].times = (uint16_t)(i + 1);
    for (int i = 0; i < LAP_ALIVE_MAX; i++) hz[i] = 399000000u + (uint32_t)i * 25000u;     /* 40 new ones in front */
    lap_alive_list(&K, &N, hz, LAP_ALIVE_MAX);
    for (int i = 0; i < LAP_ALIVE_MAX; i++) if (K.c[i].hz != hz[i] || K.c[i].times != (i < 40 ? 0 : i - 39)) { OK(!"moved wrong"); break; }
    /* the line: stretches nobody looked at stay empty, a long gap does not hang */
    ms += 3000000000u; go(1, -700, 130, 3);
    OK(N.c[1].line[0] > 20 && N.c[1].line[1] == 255);
    if (!bad) puts("alive ok");
    return bad;
}
