/* lap_letters on the board's own cells: no two figures are the same or nearly so. */
#include "../lib/lap_letters.h"
#include "lakeshark_app.h"
#include <stdio.h>
#include <string.h>

static int16_t cell[LAP_LETTER_H][LAP_LETTER_W];
static int outside;
void lap_put_cell(int x, int y, int16_t ch, uint8_t attr)
{
    (void)attr;
    if (x < 0 || y < 0 || x >= LAP_LETTER_W || y >= LAP_LETTER_H) outside++;
    else cell[y][x] = ch;
}
static const char ALL[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.,?/=+-@:()'\"!";

int main(void)
{
    enum { N = sizeof(ALL) - 1 };
    static int16_t drawn[N][LAP_LETTER_H][LAP_LETTER_W];
    static uint8_t dots[N][15];
    int bad = 0, cells = 99, points = 999;
    for (int i = 0; i < N; i++) {
        if (!lap_letter(0, 0, ALL[i], 7) || !lap_letter_dots(ALL[i], dots[i])) { printf("FAIL no figure for %c\n", ALL[i]); bad++; }
        memcpy(drawn[i], cell, sizeof(cell));
        for (int y = 0; y < 15; y++) if (dots[i][y] & 0x80) { printf("FAIL %c is wider than 7 dots\n", ALL[i]); bad++; }
    }
    for (int a = 0; a < N; a++) for (int b = 0; b < a; b++) {
        int c = 0, p = 0;
        for (int y = 0; y < LAP_LETTER_H; y++) for (int x = 0; x < LAP_LETTER_W; x++) c += drawn[a][y][x] != drawn[b][y][x];
        for (int y = 0; y < 15; y++) p += __builtin_popcount((unsigned)(dots[a][y] ^ dots[b][y]));
        if (c < cells) cells = c;
        if (p < points) points = p;
        if (c < 2 || p < 6) { printf("FAIL %c and %c: %d cells, %d dots apart\n", ALL[a], ALL[b], c, p); bad++; }
    }
    uint8_t row[15];
    if (lap_letter_dots('~', row) || lap_letter(0, 0, ' ', 7) || !lap_letter_dots('q', row) || memcmp(row, dots[16], 15)) { puts("FAIL what has no figure, or a small letter"); bad++; }
    if (outside || lap_letters(0, 0, "Q", 7) != LAP_LETTER_W) { puts("FAIL outside its cells"); bad++; }
    printf("%d figures, the nearest two are %d cells and %d dots apart\n", N, cells, points);
    return bad != 0;
}
