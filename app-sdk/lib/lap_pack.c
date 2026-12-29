#include "lap_pack.h"
#include <limits.h>
#include <math.h>
#include <string.h>
void lap_pack_read(lap_pack_t *p, const void *bytes, int n) {
    if (!bytes || n < 0 || n > INT_MAX / 8) { *p = (lap_pack_t){.bad = true}; return; }
    *p = (lap_pack_t){(uint8_t *)(uintptr_t)bytes, n * 8, 0, false};
}
void lap_pack_open(lap_pack_t *p, void *bytes, int n) {
    lap_pack_read(p, bytes, n);
    if (!p->bad) memset(bytes, 0, (size_t)n);
}
static bool room(lap_pack_t *p, int bits) {
    if (bits < 1 || bits > 32 || p->bad || bits > p->bits - p->at) p->bad = true;
    return !p->bad;
}
void lap_pack_put(lap_pack_t *p, uint32_t v, int bits) {
    if (!room(p, bits)) return;
    for (int i = 0; i < bits; i++, p->at++)
        if (v >> i & 1) p->b[p->at >> 3] |= (uint8_t)(1 << (p->at & 7));
}
uint32_t lap_pack_get(lap_pack_t *p, int bits) {
    uint32_t v = 0;
    if (!room(p, bits)) return 0;
    for (int i = 0; i < bits; i++, p->at++) v |= (uint32_t)(p->b[p->at >> 3] >> (p->at & 7) & 1) << i;
    return v;
}
void lap_pack_put_real(lap_pack_t *p, float v, float lo, float hi, int bits) {
    if (bits < 1 || bits > 24 || !(hi > lo)) { p->bad = true; return; }
    const float top = (float)((1u << bits) - 1), k = (v - lo) / (hi - lo);
    lap_pack_put(p, !(k > 0) ? 0 : k >= 1 ? (uint32_t)top : (uint32_t)(k * top + .5f), bits);     /* not a number: lo */
}
float lap_pack_get_real(lap_pack_t *p, float lo, float hi, int bits) {
    if (bits < 1 || bits > 24 || !(hi > lo)) { p->bad = true; return lo; }
    return lo + (hi - lo) * (float)lap_pack_get(p, bits) / (float)((1u << bits) - 1);
}
void lap_pack_put_angle(lap_pack_t *p, float deg, int bits) {
    if (!room(p, bits)) return;
    const float t = isfinite(deg) ? deg / 360 : 0;
    lap_pack_put(p, (uint32_t)(uint64_t)((t - floorf(t)) * (float)(1ULL << bits) + .5f), bits);
}
float lap_pack_get_angle(lap_pack_t *p, int bits) {
    if (!room(p, bits)) return 0;
    return (float)lap_pack_get(p, bits) * 360 / (float)(1ULL << bits);
}
/* The largest of the four is left out: the others say what it is. */
void lap_pack_put_turn(lap_pack_t *p, l3_quat q) {
    if (!room(p, 32)) return;
    float a[4] = {q.x, q.y, q.z, q.w};
    float n = sqrtf(a[0] * a[0] + a[1] * a[1] + a[2] * a[2] + a[3] * a[3]);
    if (!isfinite(n) || n < 1e-6f) { a[0] = a[1] = a[2] = 0; a[3] = n = 1; }
    int big = 0;
    for (int i = 1; i < 4; i++) if (fabsf(a[i]) > fabsf(a[big])) big = i;
    const float s = (a[big] < 0 ? -1 : 1) / n;
    lap_pack_put(p, (uint32_t)big, 2);
    for (int i = 0; i < 4; i++) if (i != big) lap_pack_put_real(p, a[i] * s, -.70711f, .70711f, 10);
}
l3_quat lap_pack_get_turn(lap_pack_t *p) {
    if (!room(p, 32)) return (l3_quat){0, 0, 0, 1};
    float a[4], left = 1;
    const int big = (int)lap_pack_get(p, 2);
    for (int i = 0; i < 4; i++) if (i != big) { a[i] = lap_pack_get_real(p, -.70711f, .70711f, 10); left -= a[i] * a[i]; }
    if (left < 0) { for (int i = 0; i < 4; i++) if (i != big) a[i] /= sqrtf(1 - left); left = 0; }   /* no such turn: the nearest */
    a[big] = sqrtf(left);
    return (l3_quat){a[0], a[1], a[2], a[3]};
}
void lap_pack_put_vec(lap_pack_t *p, l3_vec v) {
    if (!room(p, 31)) return;
    float m = fmaxf(fabsf(v.x), fmaxf(fabsf(v.y), fabsf(v.z)));
    if (!isfinite(v.x) || !isfinite(v.y) || !isfinite(v.z)) { v = l3v(0, 0, 0); m = 0; }
    int e = 0;
    while (e < 15 && m > .5f * (float)(1 << e)) e++;
    const float top = .5f * (float)(1 << e);
    lap_pack_put(p, (uint32_t)e, 4);
    lap_pack_put_real(p, v.x, -top, top, 9); lap_pack_put_real(p, v.y, -top, top, 9); lap_pack_put_real(p, v.z, -top, top, 9);
}
l3_vec lap_pack_get_vec(lap_pack_t *p) {
    if (!room(p, 31)) return l3v(0, 0, 0);
    const float top = .5f * (float)(1 << lap_pack_get(p, 4)), dead = top / 511 * 1.01f;
    float a[3];
    for (int i = 0; i < 3; i++) { a[i] = lap_pack_get_real(p, -top, top, 9); if (fabsf(a[i]) < dead) a[i] = 0; }
    return l3v(a[0], a[1], a[2]);
}
