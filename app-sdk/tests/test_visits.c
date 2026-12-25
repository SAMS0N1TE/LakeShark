/* lap_visits on made-up walks: what is new, what is gone, what may not be said. */
#include "lap_visits.h"
#include <stdio.h>
#include <string.h>
static int bad;
#define OK(c) do { if (!(c)) { printf("%d: %s\n", __LINE__, #c); bad++; } } while (0)
static lap_visit_t room[LAP_VISITS], room2[LAP_VISITS];
static lap_visits_t v, w;
static uint32_t up;
static lap_visit_here_t at(double lat, double lon) { return (lap_visit_here_t){ up, up ? 1800000000u + up : 0, 1, (int32_t)(lat * 1e6), (int32_t)(lon * 1e6) }; }
static int looked(uint32_t key, void *ctx) { return key != *(uint32_t *)ctx; }
static void stay(double lat, double lon, const int *lv, int n, int kind)
{
    for (int k = 0; k < 4; k++, up += 40) for (int i = 0; i < n; i++) if (lv[i]) { const lap_visit_here_t h = at(lat, lon); lap_visits_put(&v, &h, 100u + (uint32_t)i, lv[i] - k, kind); }
}
int main(void)
{
    int db; uint32_t none = 0;
    lap_visits_init(&v, room, LAP_VISITS);
    up = 10;
    stay(45, -100, (int[]){ -900, -800, -700, -1000 }, 4, 1);
    OK(v.now.n == 4 && !lap_visits_before(&v));                         /* the first time there is nothing to compare with */
    OK(lap_visits_change(&v.now, NULL, 0, &db) == 0);
    OK(v.now.thing[2].level == -700 && v.now.thing[2].looks == 4);
    /* 3 km on: another visit; back again after it: the first one is the one before */
    stay(45.03, -100, (int[]){ -500 }, 1, 1);
    OK(v.n == 1 && !lap_visits_before(&v) && v.now.n == 1);
    stay(45.001, -100, (int[]){ -896, -720, -700, 0, -600 }, 5, 1);
    const lap_visit_t *b = lap_visits_before(&v);
    OK(b && v.n == 2 && b->n == 4 && b->at == 1800000010u && b->stay == 120);
    OK(lap_visits_change(&v.now, b, 0, &db) == LAP_VISIT_SAME && db == 4);
    OK(lap_visits_change(&v.now, b, 1, &db) == LAP_VISIT_UP && db == 80);
    OK(lap_visits_change(&v.now, b, 3, &db) == LAP_VISIT_NEW);
    OK(lap_visits_gone(&v.now, b, 3, looked, &none) && !lap_visits_gone(&v.now, b, 0, looked, &none));
    none = 103;
    OK(!lap_visits_gone(&v.now, b, 3, looked, &none));                      /* nobody listened there: not called gone */
    OK(!lap_visits_gone(&v.now, b, 3, NULL, NULL));
    /* half an hour of nothing ends it; another receiver's levels are not compared */
    up += LAP_VISIT_GAP_S + 1;
    stay(45, -100, (int[]){ -400 }, 1, 2);
    OK(v.n == 3 && lap_visits_here(&v, 1) == b && lap_visits_before(&v) == &v.room[2] && !lap_visits_here(&v, 2));
    OK(lap_visits_change(&v.now, lap_visits_before(&v), 0, &db) == LAP_VISIT_THERE && db == 0);
    /* a line there and back; a torn one is refused whole */
    char line[LAP_VISIT_LINE];
    lap_visits_init(&w, room2, LAP_VISITS);
    for (int i = 0; i < v.n; i++) { OK(lap_visits_line(&v.room[i], line, sizeof(line)) > 20); OK(lap_visits_parse(&w, line)); OK(!memcmp(&w.room[i], &v.room[i], sizeof(room[0]))); }
    const int had = w.n;
    for (size_t cut = strlen(line) - 1; cut > 0; cut--) { line[cut] = 0; OK(!lap_visits_parse(&w, line)); }
    OK(w.n == had);
    OK(!lap_visits_parse(&w, "visit1 1 2 3 4 0 65 1:1:1:1") && !lap_visits_parse(&w, "visit1 1 2 99000000 4 0 1 1:1:1:1") && !lap_visits_parse(&w, ""));
    OK(lap_visits_line(&v.room[0], line, 20) == 0 && !line[0]);
    /* a restart five minutes on: the same visit goes on, with what it had */
    lap_visits_init(&w, room2, LAP_VISITS);
    lap_visits_line(&v.room[0], line, sizeof(line)); lap_visits_parse(&w, line);
    { lap_visit_here_t h = { 7, v.room[0].at + v.room[0].stay + 300, 1, v.room[0].lat6, v.room[0].lon6 }; lap_visits_put(&w, &h, 777, -650, 1); }
    OK(w.n == 0 && w.now.n == 5 && w.now.at == v.room[0].at && w.now.stay == 420 && lap_visit_find(&w.now, 777));
    /* a drive: a kilometre every 40 s keeps nothing */
    const int before = v.n; up += 5;
    lap_visits_end(&v);
    const int now = v.n;
    for (int i = 0; i < 100; i++, up += 40) { const lap_visit_here_t h = at(46 + i * .01, -100); lap_visits_put(&v, &h, 1, -500, 1); }
    lap_visits_end(&v);
    OK(now == before + 1 && v.n == now);
    /* without a position nothing is compared and nothing kept */
    for (int i = 0; i < 9; i++, up += 40) { const lap_visit_here_t h = { up, 0, 0, 0, 0 }; lap_visits_put(&v, &h, 1, -500, 1); }
    OK(!lap_visits_before(&v) && !lap_visits_end(&v) && v.n == now);
    /* full: a place visited daily does not push out the one seen once */
    for (int i = 0; i < 60; i++) { stay(45, -100, (int[]){ -900 + i }, 1, 1); up += LAP_VISIT_GAP_S + 1; }
    lap_visits_end(&v);
    int far = 0;
    for (int i = 0; i < v.n; i++) far += v.room[i].lat6 > 45020000;
    OK(v.n == LAP_VISITS && far == 1 && v.room[v.n - 1].thing[0].level == -841);
    /* more than it holds: said so, and then nothing is called new or gone */
    lap_visits_init(&v, room, LAP_VISITS);
    for (int k = 0; k < 4; k++, up += 40) for (uint32_t i = 0; i < 70; i++) { const lap_visit_here_t h = at(45, -100); lap_visits_put(&v, &h, 1000 + i, -32768, 255); }
    OK(v.now.n == LAP_VISIT_THINGS && v.now.more == 24);
    lap_visits_end(&v);
    OK(lap_visits_line(&v.room[0], line, sizeof(line)) > 0);
    lap_visit_t wide = v.room[0];
    for (int i = 0; i < wide.n; i++) wide.thing[i] = (lap_visit_thing_t){ 0xFFFFFFFF, -32768, 255, 255 };
    wide.lat6 = -89999999; wide.lon6 = -179999999; wide.at = wide.stay = 0xFFFFFFFF; wide.more = 65535;
    OK(lap_visits_line(&wide, line, sizeof(line)) > 0);
    printf("longest line %u, %u bytes a visit, %d wrong\n", (unsigned)strlen(line), (unsigned)sizeof(lap_visit_t), bad);
    { const lap_visit_here_t h = at(45, -100); up += 40; lap_visits_put(&v, &h, 5, -500, 1); }
    OK(lap_visits_change(&v.now, lap_visits_before(&v), 0, &db) == 0);
    OK(lap_visits_metres(0, 179999999, 0, -179999999) < 1);
    return bad != 0;
}
