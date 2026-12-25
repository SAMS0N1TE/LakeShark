/* See lap_bits.h. */
#include "lap_bits.h"

static int equal(const uint8_t *a, int na, const uint8_t *b, int nb, int at, int *over)
{
    int same = 0, n = 0;
    for (int i = at < 0 ? -at : 0; i < nb && at + i < na; i++, n++) same += a[at + i] == b[i];
    *over = n;
    return same;
}

int lap_bits_lay(const uint8_t *a, int na, const uint8_t *b, int nb, int most, int *alike, int *over)
{
    int best = 0, n;
    int same = equal(a, na, b, nb, 0, &n), score = 2 * same - n;
    const int least = (na < nb ? na : nb) * 3 / 4;              /* a short overlap agrees by chance */
    if (na == nb) score += 12;
    *alike = same;
    *over = n;
    for (int at = -most; at <= most; at++) {
        same = equal(a, na, b, nb, at, &n);
        if (!at || n < least || 2 * same - n <= score) continue;
        score = 2 * same - n;
        best = at;
        *alike = same;
        *over = n;
    }
    return best;
}

void lap_bits_add(uint8_t *tally, int cols, const uint8_t *bit, int n, int at)
{
    for (int i = 0; i < n; i++)
        if (at + i >= 0 && at + i < cols) tally[at + i] |= bit[i] ? LAP_BITS_ONE : LAP_BITS_ZERO;
}
