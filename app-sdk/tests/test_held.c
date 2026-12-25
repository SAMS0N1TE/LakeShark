/* lap_held: presses, their length, which lines are shown and where the marks stand. */
#include "../lib/lap_held.h"
#include <stdio.h>
#include <string.h>
static char S[8][41];
static uint8_t A[8][41];
void lap_put_cell(int x, int y, int16_t c, uint8_t a) { if (x >= 0 && x < 40 && y >= 0 && y < 8) { S[y][x] = (char)c; A[y][x] = a; } }
void lap_put_str(int x, int y, const char *s, uint8_t a) { for (; *s; s++) lap_put_cell(x++, y, *s, a); }
static int bad;
#define OK(c) do { if (!(c)) { printf("FAIL %d: %s\n", __LINE__, #c); bad++; } } while (0)
static lap_held_t H;
static int marks(int row) { int n = 0; for (int x = 0; x < 40; x++) n += S[row][x] == '='; return n; }
int main(void)
{
    static const lap_held_line_t L[] = {{"1", 1}, {"UP", 2}, {"DOWN", 3}, {"X", 4}};
    uint8_t p[32];
    bool on;
    lap_held_put(&H, 0, 1000);
    OK(lap_held_pick(&H, 4, 8, p) == 0);                            /* nothing used, no lines */
    lap_held_put(&H, 2, 1000);
    OK(lap_held_ms(&H, 1, 1250, &on) == 250 && on);
    lap_held_put(&H, 2 | 1, 1300);
    lap_held_put(&H, 1, 1500);
    OK(lap_held_ms(&H, 1, 9000, &on) == 500 && !on && H.count[1] == 1);
    OK(lap_held_at(&H, 1, 900, 1001) && !lap_held_at(&H, 1, 1501, 1600) && lap_held_at(&H, 0, 1501, 1600));
    lap_held_put(&H, 0, 2000);
    lap_held_put(&H, 8, 2100); lap_held_put(&H, 0, 2101);           /* one millisecond is still a mark */
    OK(lap_held_pick(&H, 4, 8, p) == 3 && p[0] == 0 && p[1] == 1 && p[2] == 3);
    OK(lap_held_pick(&H, 4, 2, p) == 2 && p[0] == 0 && p[1] == 3);  /* the one used longest ago makes room */
    memset(S, ' ', sizeof(S));
    OK(lap_held_draw(&H, 0, 0, 40, 8, L, 4, 2800, 2900) == 3);      /* 28 cells of 100 ms */
    OK(S[0][0] == '1' && !memcmp(S[1], "UP", 2) && S[2][0] == 'X');
    OK(marks(0) == 7 && marks(1) == 5 && marks(2) == 1);            /* 1300-2000, 1000-1500, 2100-2101 */
    OK(!memcmp(S[1] + 33, " 500 ms", 7) && !memcmp(S[2] + 33, "   1 ms", 7));
    memset(S, ' ', sizeof(S));
    lap_held_draw(&H, 0, 0, 40, 8, L, 4, 2800, 60000);
    OK(marks(0) + marks(1) + marks(2) == 0);                        /* long past */
    lap_held_clear(&H);
    lap_held_put(&H, 0, 0xffffff00u); lap_held_put(&H, 4, 0xffffff80u); lap_held_put(&H, 0, 0x80);   /* the clock turns over */
    OK(lap_held_ms(&H, 2, 0x100, NULL) == 256 && lap_held_at(&H, 2, 0xfffffff0u, 0x10) && !lap_held_at(&H, 2, 0x90, 0x100));
    for (int i = 0; i < 300; i++) { lap_held_put(&H, 1, 1000 + 20u * i); lap_held_put(&H, 0, 1010 + 20u * i); }
    OK(H.n == LAP_HELD_PRESSES && H.count[0] == 300);
    if (!bad) printf("OK\n");
    return bad != 0;
}
