/* LSSIM_LR2021=1: DECT phones for the simulator, as the bits a receiver on one
   carrier slices: bursts made to the standard in noise. A home base with a call
   on, two idle neighbours, an office system with several radios, and an access
   point's skirt that is only energy. LSSIM_DECT=none leaves the air empty. */
#include "labs_sim_radio.h"
#include "dect_make.h"
#include <stdlib.h>

typedef struct { uint64_t rfpi; int8_t us, eu; uint8_t slot; bool call; int8_t dbm, hs; uint16_t at, hlc; } sim_t;
static const sim_t B[] = {
    { 0x00A1C35E41ull, 2, 6, 4, true, -58, -71, 11300, 0xCC00 },
    { 0x011B70993Aull, 0, 9, 9, false, -83, 0, 2150, 0xC000 },
    { 0x011B70993Aull, -1, -1, 0, false, 0, 0, 0, 0 },
    { 0x00C80F1207ull, 4, 1, 1, false, -90, 0, 7430, 0xCC08 },
    { 0x123F05A101ull, 3, 3, 2, false, -76, 0, 5205, 0xCE00 },
    { 0x123F05A102ull, 1, 4, 7, true, -69, -80, 5205, 0xCE00 },
    { 0x123F05A103ull, 3, 8, 10, false, -87, 0, 5205, 0xCE00 },
};
#define NB ((int)(sizeof(B) / sizeof(B[0])))
static int car(const sim_t *b, uint32_t hz)
{
    const int c = hz < 1900000000u ? b->eu : b->us;
    return c >= 0 && ls_dect_hz(hz < 1900000000u, c) == hz ? c : -1;
}
static bool none(void) { const char *e = getenv("LSSIM_DECT"); return e && !strcmp(e, "none"); }

static uint64_t tail(const sim_t *b, uint32_t f, bool pp, int c, uint64_t *t)
{
    if (pp) { *t = b->rfpi; return f % 4 ? LS_DECT_MT : LS_DECT_NT; }
    if (f % 16 == 8) { *t = f / 16 % 2 ? dm_caps(b->hlc) : dm_static(b->slot, 0x3FF, c); return LS_DECT_QT; }
    *t = b->rfpi;
    if (f % 16 == 14 || f % 5 == 1) return LS_DECT_NT;
    *t = f * 77u;
    return b->call && f % 2 ? LS_DECT_CT0 + (f / 2 & 1) : LS_DECT_PT;
}

void labs_sim_dect_bits(uint32_t hz, int64_t from, uint8_t *d, size_t n)
{
    const int64_t end = from + (int64_t)n * 8;
    for (size_t i = 0; i < n; i++) d[i] = (uint8_t)dm_rnd();
    for (int i = 0; i < NB && !none(); i++) {
        const int c = car(&B[i], hz);
        if (c < 0) continue;
        for (int pp = 0; pp <= B[i].call; pp++) {
            const int64_t at = B[i].at + (B[i].slot + 12 * pp) * (int)LS_DECT_SLOT;
            for (int64_t f = (from - at) / (int)LS_DECT_FRAME - 1; at + f * (int)LS_DECT_FRAME < end; f++) {
                const int64_t s = at + f * (int)LS_DECT_FRAME;
                if (f < 0 || s + DM_BURST <= from || (f * 7 + i) % 41 == 0) continue;
                uint8_t b[DM_BURST];
                uint64_t t;
                const unsigned ta = (unsigned)tail(&B[i], (uint32_t)f, pp, c, &t);
                dm_burst(b, pp, dm_afield(ta, t));
                if (B[i].dbm < -85 && f % 6 == 0) b[50] ^= 1;                 /* the far one arrives damaged at times */
                const int a = s < from ? (int)(from - s) : 0, e = s + DM_BURST > end ? (int)(end - s) : DM_BURST;
                if (e > a) dm_place(d, (size_t)(s + a - from), b + a, e - a);
            }
        }
    }
}

float labs_sim_dect_level(uint32_t hz, int64_t us)
{
    const int64_t p = us * 1152 / 1000;
    float v = -103 + (float)(dm_rnd() % 40) / 10;
    for (int i = 0; i < NB && !none(); i++) {
        if (car(&B[i], hz) < 0) continue;
        for (int pp = 0; pp <= B[i].call; pp++) {
            const int64_t at = B[i].at + (B[i].slot + 12 * pp) * (int)LS_DECT_SLOT;
            const int64_t in = ((p - at) % (int)LS_DECT_FRAME + (int)LS_DECT_FRAME) % (int)LS_DECT_FRAME;
            const float l = (float)(pp ? B[i].hs : B[i].dbm) - (float)(dm_rnd() % 30) / 10;
            if (in < DM_BURST && l > v) v = l;
        }
    }
    return v;
}
