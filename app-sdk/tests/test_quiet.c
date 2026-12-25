/* lap_quiet: what stands over a learned room, and lap_when: when it happened. */
#include "../lib/lap_quiet.h"
#include "../lib/lap_when.h"
#include <stdio.h>
#include <string.h>

static char line[80];
void lap_put_cell(int x, int y, int16_t c, uint8_t a) { (void)y; (void)a; if (x >= 0 && x < 79) line[x] = (char)c; }
void lap_put_str(int x, int y, const char *s, uint8_t a) { (void)y; (void)a; while (*s && x < 79) line[x++] = *s++; }

static int bad;
#define OK(c) do { if (!(c)) { printf("FAIL %d: %s\n", __LINE__, #c); bad++; } } while (0)

int main(void)
{
    static lap_quiet_t q;
    int16_t v[32];
    int a = -1, b = -1;
    lap_quiet_clear(&q, 32);
    for (int k = 0; k < 6; k++) {
        for (int i = 0; i < 32; i++) v[i] = (int16_t)(-1000 + (i * 7 + k * 5) % 40);
        v[20] = -600;                                   /* always here */
        lap_quiet_learn(&q, v);
    }
    OK(q.looks == 6 && lap_quiet_top(&q, 20) == -600);
    OK(lap_quiet_over(&q, v, 100, &a, &b) == 0);
    v[5] = -700; v[6] = -500; v[7] = -720;              /* new, three steps wide */
    int over = lap_quiet_over(&q, v, 100, &a, &b);
    OK(over > 440 && over < 500 && a == 5 && b == 7);
    v[5] = v[6] = v[7] = -980;
    v[21] = -610;                                       /* the known carrier has drifted one step */
    OK(lap_quiet_over(&q, v, 100, &a, &b) == 0);
    v[20] = -480;                                       /* and it may still get much louder */
    OK(lap_quiet_over(&q, v, 100, &a, &b) == 120 && a == 20);
    v[20] = -600; v[31] = -300;                         /* the last step */
    OK(lap_quiet_over(&q, v, 100, &a, &b) > 600 && a == 31 && b == 31);

    static uint8_t cell[2][LAP_WHEN_N];
    lap_when_t w = { .lanes = 2, .v = cell };
    lap_when_clear(&w);
    lap_when_hit(&w, 0, 100);
    lap_when_hit(&w, 1, 30000);
    memset(line, ' ', sizeof(line) - 1);
    lap_when_draw(&w, 0, 0, 0, 40, 60000, 7);
    OK(line[0] != '.' && line[20] == '.' && line[39] == '.');
    lap_when_draw(&w, 1, 0, 0, 40, 60000, 7);
    OK(line[0] == '.' && line[20] != '.' && line[39] == '.');
    lap_when_hit(&w, 1, 3600000);                       /* an hour: the first ones are still there, at the left */
    OK(lap_when_at(&w, 0, 0, 40, 3600000) > 0 && lap_when_at(&w, 0, 39, 40, 3600000) == 0);
    OK(lap_when_at(&w, 1, 39, 40, 3600000) > 0 && lap_when_at(&w, 1, 20, 40, 3600000) == 0);
    lap_when_lane(&w, 0);
    OK(lap_when_at(&w, 0, 0, 40, 3600000) == 0 && lap_when_at(&w, 1, 39, 40, 3600000) > 0);
    printf(bad ? "%d failed\n" : "ok\n", bad);
    return bad != 0;
}
