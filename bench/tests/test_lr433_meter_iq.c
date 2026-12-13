/* SPDX-License-Identifier: GPL-3.0-only */
#include "lr433_dec.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "exp_lr433_vectors.h"

enum { CHIP_HZ = 32768, PAIRS = 35000 };
static uint8_t iq[PAIRS * 4];

static void put_sample(uint8_t *dst, int16_t value)
{
    const uint16_t word = (uint16_t)value;
    dst[0] = (uint8_t)word;
    dst[1] = (uint8_t)(word >> 8);
}

static void modulate(const lr433_vec_t *v, bool scm, int offset, unsigned rate, unsigned lead)
{
    /* Put back the chips consumed by the recorder's native preamble match. */
    uint8_t chips[2048] = {0};
    const unsigned prefix_bits = scm ? 7 : 6;
    const unsigned prefix = scm ? 0x7c : 0x05;
    assert(2 * prefix_bits + v->lead_bits + (unsigned)v->len * 8 <= sizeof(chips));
    for(unsigned i = 0; i < prefix_bits; i++) {
        chips[2*i] = (prefix >> (prefix_bits - 1 - i)) & 1;
        chips[2*i+1] = !chips[2*i];
    }
    unsigned used = 2 * prefix_bits;
    for(int i = v->lead_bits - 1; i >= 0; i--) chips[used++] = (v->lead >> i) & 1;
    for(int i = 0; i < v->len * 8; i++) chips[used++] = (v->data[i / 8] >> (7 - i % 8)) & 1;

    uint32_t noise = 13;
    for(unsigned k = 0; k < PAIRS; k++) {
        const unsigned chip = k >= lead ? (k - lead) * (uint64_t)CHIP_HZ / rate : used;
        const double phase = k * 6.283185307179586 * offset / rate;
        const int mag = chip < used && chips[chip] ? 3900 : 0;
        noise = noise * 1664525u + 1013904223u;
        put_sample(iq + 4*k, (int16_t)(900 + mag * cos(phase) + (int)(noise >> 25) - 64));
        put_sample(iq + 4*k + 2, (int16_t)(-400 + mag * sin(phase) + (int)(noise >> 18 & 127) - 64));
    }
}

static void check_hit(void *arg, const lr433_msg_t *msg)
{
    const lr433_vec_t *v = arg;
    assert(!strcmp(msg->id, v->id));
    assert(!strcmp(msg->model, v->model));
    assert(msg->consumption == v->consumption);
}

int main(void)
{
    for(unsigned i = 0; i < sizeof(VECS) / sizeof(VECS[0]); i++) {
        const lr433_vec_t *v = &VECS[i];
        if(v->kind != LR433_IN_ERT) continue;
        for(unsigned rate = 125000; rate <= 500000; rate *= 4) {
            for(int offset = -40000; offset <= 40000; offset += 40000) {
                for(unsigned lead = 583; lead < 613; ++lead) {
                    modulate(v, !strcmp(v->model, "ERT-SCM"), offset, rate, lead);
                    assert(meter_iq_decode(iq, rate * 70 / 1000, rate, check_hit, (void *)v) == 1);
                    assert(meter_iq_decode(iq, lead + 45, rate, check_hit, (void *)v) == 0);
                }
            }
        }
    }
    puts("PASS Node SCM, SCM+ and IDM IQ16 vectors at 125/500 kS/s, center and +/-40 kHz");
    return 0;
}
