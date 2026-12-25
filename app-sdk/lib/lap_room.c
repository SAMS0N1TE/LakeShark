/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "lap_room.h"
#include <math.h>
#include <string.h>

void lap_room_put(lap_room_t *d, int side, int dbm)
{
    d->dbm[side][d->at[side]] = (int8_t)(dbm < -120 ? -120 : dbm > 20 ? 20 : dbm);
    d->at[side] = (uint8_t)((d->at[side] + 1) % LAP_ROOM_KEEP);
    if (d->n[side] < LAP_ROOM_KEEP) d->n[side]++;
}

static float middle(float *v, int n)
{
    for (int i = 1; i < n; i++) { const float x = v[i]; int j = i; for (; j > 0 && v[j - 1] > x; j--) v[j] = v[j - 1]; v[j] = x; }
    return n & 1 ? v[n / 2] : (v[n / 2 - 1] + v[n / 2]) / 2;
}
/* The middle reading of a side, and how far a usual one lies from it (1 sigma, by the middle distance). A side with
   fewer than LAP_ROOM_MIN is filled up with the floor: the packets that did not come were too faint to come. */
static float side(const lap_room_t *d, int s, float *off)
{
    float v[LAP_ROOM_KEEP], a[LAP_ROOM_KEEP];
    int n = d->n[s];
    for (int i = 0; i < n; i++) v[i] = d->dbm[s][i];
    while (n < LAP_ROOM_MIN) v[n++] = LAP_ROOM_FLOOR;
    const float m = middle(v, n);
    for (int i = 0; i < n; i++) a[i] = fabsf(v[i] - m);
    *off = 1.4826f * middle(a, n);
    return m;
}

int lap_room_judge(const lap_room_t *d, float out_s, float in_s, lap_room_say_t *say)
{
    const float listened[2] = { out_s, in_s };
    float m[2], off[2];
    int heard = 0;
    memset(say, 0, sizeof(*say));
    say->out = say->in = say->by = say->spread = NAN;
    for (int s = 0; s < 2; s++) {
        if (d->n[s] >= LAP_ROOM_MIN) heard++;
        /* a few only: an answer where the other side heard it often, else it just sends seldom */
        else if (listened[s] < LAP_ROOM_QUIET || (d->n[s] && d->n[!s] < 3 * LAP_ROOM_MIN)) return LAP_ROOM_WAIT;
        m[s] = side(d, s, &off[s]);
    }
    if (!heard) return LAP_ROOM_WAIT;
    say->out = m[LAP_ROOM_OUT]; say->in = m[LAP_ROOM_IN];
    say->by = say->in - say->out;
    say->spread = fmaxf(LAP_ROOM_LEAST, sqrtf(off[0] * off[0] + off[1] * off[1]));
    if (say->by > say->spread) return LAP_ROOM_HERE;
    if (say->by < -say->spread) return LAP_ROOM_ELSEWHERE;
    return heard == 2 && fminf(say->in, say->out) > -62 ? LAP_ROOM_WITH_YOU : LAP_ROOM_UNSURE;
}
