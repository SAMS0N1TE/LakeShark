/* SPDX-License-Identifier: GPL-3.0-or-later */
/* A made-up 2.4 GHz band for the search of ls_drone_video.c: senders at their own places, looked at through whatever plan
 * the search asks for. Levels are over the noise of a 16 MS/s look; a faster look has more noise in it. */
#ifndef OFDM_SCENE_H
#define OFDM_SCENE_H
#include "ofdm_air.h"
typedef enum { AIR_LINK10, AIR_LINK20, AIR_BURSTS, AIR_WIFI, AIR_WIFI40, AIR_AX, AIR_BARKER, AIR_CCK, AIR_BT, AIR_BLE, AIR_ZIGBEE,
               AIR_OVEN, AIR_TONE } air_kind_t;
typedef struct { air_kind_t kind; double mhz, db, duty; } air_sender_t;
/* folded: senders up to one look away come in from the other side, as with a weak filter. True: it clipped. */
static bool air_scene(const air_sender_t *s, int n, double centre_mhz, double rate, bool folded, int pairs, int16_t *iq)
{
    static air_t A;
    double sum = 1;
    air_begin(&A, pairs, rate);
    for (int i = 0; i < n; i++) {
        double off = (s[i].mhz - centre_mhz) * 1e6;
        const double half = s[i].kind == AIR_LINK20 || s[i].kind == AIR_WIFI40 || s[i].kind == AIR_AX ? 20e6 : 11e6;
        if (folded && off > rate / 2) off -= rate;
        if (fabs(off) > rate / 2 + half) continue;
        const bool hops = s[i].kind == AIR_BT || s[i].kind == AIR_BLE;
        const bool wifi = s[i].kind >= AIR_WIFI && s[i].kind <= AIR_AX;
        if (!wifi && !hops && air_rand() > s[i].duty) continue;
        const double p = pow(10, s[i].db / 10) * 16e6 / rate, turn = 71.35e-6 * air_rand();
        sum += p;
        switch (s[i].kind) {
        case AIR_LINK10: air_link(&A, -turn, 18, 601, off, p, false); break;
        case AIR_LINK20: air_link(&A, -turn, 18, 1201, off, p, false); break;
        case AIR_BURSTS: air_link(&A, air_rand() * (pairs / rate - 640e-6), 9, 601, off, p, true); break;
        case AIR_WIFI:   air_wifi(&A, off, p, false, 20, s[i].duty); break;
        case AIR_WIFI40: air_wifi(&A, off, p, false, 40, s[i].duty); break;
        case AIR_AX:     air_wifi(&A, off, p, true, 20, s[i].duty); break;
        case AIR_BARKER: air_dsss(&A, off, p, false); break;
        case AIR_CCK:    air_dsss(&A, off, p, true); break;
        case AIR_BT:     air_gfsk(&A, (2402 - centre_mhz) * 1e6, (2480 - centre_mhz) * 1e6, 1e6, 1.6e5, 625e-6, s[i].duty, p); break;
        case AIR_BLE:    air_gfsk(&A, (2402 - centre_mhz) * 1e6, (2480 - centre_mhz) * 1e6, 2e6, 5e5, 300e-6, s[i].duty, p); break;
        case AIR_ZIGBEE: air_gfsk(&A, off, off, 2e6, 5e5, 4e-3, 1, p); break;
        case AIR_OVEN:   air_oven(&A, off, p); break;
        case AIR_TONE:   air_symbol(&A, 0, 0, rate / pairs, 3, off, p, 0); break;
        }
    }
    const double counts = 150 / sqrt(sum);
    return air_end(&A, iq, counts > 40 ? 40 : counts);
}
#endif
