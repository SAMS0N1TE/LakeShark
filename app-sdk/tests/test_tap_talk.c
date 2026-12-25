/* TAP's page of who talks to whom: the tree's order, who only calls out, and
   that every frame is counted once: in a pair, to everyone, or as neither. */
#include "../apps/tap/tap.h"

/* the parts of the screen lap_when draws with; nothing is drawn here */
void lap_put_cell(int x, int y, int16_t c, uint8_t a) { (void)x; (void)y; (void)c; (void)a; }
void lap_put_str(int x, int y, const char *s, uint8_t a) { (void)x; (void)y; (void)s; (void)a; }

static int bad;
#define OK(c) do { if (!(c)) { printf("FAIL %d: %s\n", __LINE__, #c); bad++; } } while (0)

static tap_stats_t s;
static tap_talk_t t[TAP_TALKS];
static uint32_t total;
/* n frames from a to b, one a second; "*" is everyone, "" names nobody. */
static void send(const char *a, const char *b, int n, unsigned bytes)
{
    for (int i = 0; i < n; i++) {
        tap_pkt_t p = {.radio = R_WIFI, .rssi = -50, .orig = (uint16_t)bytes, .ts_us = 1000000ull * ++total};
        tap_dis_t d = {0};
        snprintf(d.src, sizeof(d.src), "%s", a);
        snprintf(d.dst, sizeof(d.dst), "%s", *b == '*' ? "Broadcast" : b);
        tap_stats_add(&s, &p, &d);
    }
}
static const char *addr(int e) { return e == TAP_ALL ? "all" : s.ep[e].addr; }

int main(void)
{
    uint32_t paired;
    OK(tap_talk(&s, t, TAP_TALKS, &paired) == 0 && paired == 0);
    send("02:aa:00:00:00:01", "*", 5, 100);                     /* an access point: calls out, three stations */
    send("02:bb:00:00:00:01", "02:aa:00:00:00:01", 3, 50);
    send("02:aa:00:00:00:01", "02:bb:00:00:00:01", 4, 500);
    send("02:bb:00:00:00:02", "02:aa:00:00:00:01", 9, 900);
    send("02:bb:00:00:00:03", "02:aa:00:00:00:01", 1, 60);
    send("02:cc:00:00:00:01", "02:cc:00:00:00:02", 2, 30);      /* two that only know each other */
    send("02:dd:00:00:00:01", "*", 8, 40);                      /* and one that only calls out, oftener than the first */
    send("02:bb:00:00:00:01", "01:00:5e:00:00:fb", 6, 70);      /* a group is nobody's partner */
    send("", "", 7, 14);
    const int n = tap_talk(&s, t, TAP_TALKS, &paired);
    OK(n == 6);
    OK(!strcmp(addr(t[0].hub), "02:aa:00:00:00:01") && !strcmp(addr(t[0].peer), "02:bb:00:00:00:02"));      /* the most bytes first */
    OK(!strcmp(addr(t[1].hub), "02:aa:00:00:00:01") && !strcmp(addr(t[1].peer), "02:bb:00:00:00:01"));
    OK(t[1].to_hub == 3 && t[1].from_hub == 4 && t[1].bytes == 3 * 50 + 4 * 500);
    OK(!strcmp(addr(t[2].peer), "02:bb:00:00:00:03") && t[2].from_hub == 0);
    OK(!strncmp(addr(t[3].hub), "02:cc", 5));
    OK(t[4].hub == TAP_ALL && !strcmp(addr(t[4].peer), "02:dd:00:00:00:01") && t[4].to_hub == 8 && t[4].bytes == 320);
    OK(t[5].hub == TAP_ALL && !strcmp(addr(t[5].peer), "02:aa:00:00:00:01") && t[5].to_hub == 5 && t[5].bytes == 500);
    OK(paired == 3 + 4 + 9 + 1 + 2);
    OK(s.all == 13);                                            /* the group's six and the seven of nobody are neither */
    OK(s.total == total && total - paired - s.all == 13);
    /* when they spoke: the whole capture over any width, and it still adds up after folding */
    const int cv = t[1].cv;                                     /* seconds 5 to 11 of 45 */
    const uint32_t end = s.last_ms;
    int first = -1, last = -1;
    for (int c = 0; c < 44; c++) if (lap_when_at(&s.when, cv, c, 44, end)) { if (first < 0) first = c; last = c; }
    OK(first == 5 && last == 11);
    total += 1000;
    send("02:bb:00:00:00:01", "02:aa:00:00:00:01", 40, 50);
    int sum = 0;
    for (int k = 0; k < LAP_WHEN_N; k++) sum += s.when.v[cv][k];
    OK(s.when.slot_ms == 32000 && sum == 47);
    OK(lap_when_at(&s.when, cv, 0, 30, s.last_ms) == 7 && !lap_when_at(&s.when, cv, 15, 30, s.last_ms) && lap_when_at(&s.when, cv, 29, 30, s.last_ms));
    /* no more than was asked for */
    OK(tap_talk(&s, t, 2, &paired) == 2);
    printf(bad ? "%d failed\n" : "ok\n", bad);
    return bad != 0;
}
