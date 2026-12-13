/* SPDX-License-Identifier: GPL-3.0-only */
#include "meter_iq.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

enum { CHIP_HZ = 32768, PAIRS = METER_IQ_RATE * 70 / 1000, LEAD_PAIRS = 613 };
static uint8_t iq[PAIRS * 4];

static void put_sample(uint8_t *dst, int16_t value)
{
    const uint16_t word = (uint16_t)value;
    dst[0] = (uint8_t)word;
    dst[1] = (uint8_t)(word >> 8);
}

static void modulate(const uint8_t *frame, unsigned bytes, int offset)
{
    uint8_t chips[90 * 16];
    for(unsigned i = 0; i < bytes * 8; i++) {
        chips[i * 2] = (frame[i / 8] >> (7 - i % 8)) & 1;
        chips[i * 2 + 1] = !chips[i * 2];
    }
    const unsigned used = bytes * 16;

    uint32_t noise = 13;
    for(unsigned k = 0; k < PAIRS; k++) {
        const unsigned chip = k >= LEAD_PAIRS ? (k - LEAD_PAIRS) * (uint64_t)CHIP_HZ / METER_IQ_RATE : used;
        const double phase = k * 6.283185307179586 * offset / METER_IQ_RATE;
        const int mag = chip < used && chips[chip] ? 3900 : 0;
        noise = noise * 1664525u + 1013904223u;
        put_sample(iq + 4*k, (int16_t)(900 + mag * cos(phase) + (int)(noise >> 25) - 64));
        put_sample(iq + 4*k + 2, (int16_t)(-400 + mag * sin(phase) + (int)(noise >> 18 & 127) - 64));
    }
}

static void crc(uint8_t *frame, unsigned bytes, uint16_t poly, uint16_t init)
{
    uint16_t sum = lr433_crc16(frame + 2, bytes - 4, poly, init);
    frame[bytes - 2] = (uint8_t)(sum >> 8);
    frame[bytes - 1] = (uint8_t)sum;
}

static void put_intervals(uint8_t *frame, unsigned bit, unsigned count, unsigned width)
{
    for(unsigned i = 0; i < count; i++) {
        const unsigned v = 257 + i;
        for(unsigned j = width; j > 0; j--, bit++) {
            if(v & (1u << (j - 1))) frame[bit / 8] |= (uint8_t)(0x80 >> (bit % 8));
        }
    }
}

static void check_hit(void *arg, const lr433_msg_t *msg)
{
    const lr433_ert_t *ert = &msg->ert;
    const unsigned type = *(const uint8_t *)arg;
    assert(ert->valid && ert->type == type && msg->consumption == 123456);
    assert(!strcmp(msg->id, "74565"));
    switch(type) {
    case 4:
        assert(msg->proto == LR433_P_ERT_SCM && ert->physical == 2 && ert->encoder == 1);
        break;
    case 0xfb:
        assert(msg->proto == LR433_P_ERT_SCMPLUS && ert->tamper == 0x0801);
        break;
    default:
        assert(msg->proto == LR433_P_ERT_IDM && ert->version == 1 && ert->program == 3);
        assert(ert->interval_count == 82 && ert->tx_offset == 24);
        if(type == 23) {
            assert(ert->num_intervals == 47 && ert->tamper_counts[2] == 5);
            assert(ert->async_count == 0x0203 && ert->outages[0] == 0x40);
        } else {
            assert(ert->num_intervals == 27 && ert->delivered == 0x123456 && ert->generated == 0x070809);
        }
        for(unsigned i = 0; i < ert->num_intervals; i++) assert(ert->intervals[i] == 257 + i);
        break;
    }
}

static void test_frame(uint8_t *frame, unsigned bytes, uint8_t type)
{
    for(int offset = -40000; offset <= 40000; offset += 40000) {
        modulate(frame, bytes, offset);
        assert(meter_iq_decode(iq, PAIRS, check_hit, &type) == 1);
        assert(meter_iq_decode(iq, LEAD_PAIRS + 450, check_hit, &type) == 0);
    }
}

int main(void)
{
    uint8_t scm[] = {0xf9, 0x53, 0x00, 0x91, 0x01, 0xe2, 0x40, 0x01, 0x23, 0x45, 0, 0};
    crc(scm, sizeof(scm), 0x6f63, 0);
    test_frame(scm, sizeof(scm), 4);

    uint8_t plus[] = {0x16, 0xa3, 0x1e, 0xfb, 0, 0x01, 0x23, 0x45, 0, 0x01, 0xe2, 0x40, 8, 1, 0, 0};
    crc(plus, sizeof(plus), 0x1021, 0x0971);
    test_frame(plus, sizeof(plus), 0xfb);

    uint8_t idm[90] = {0x16, 0xa3, 0x1c, 0x5c, 0xc6, 1, 23, 0, 0x01, 0x23, 0x45,
                       82, 3, [15] = 5, [19] = 2, 3, 0x40, [28] = 0x01, 0xe2, 0x40, [85] = 24};
    put_intervals(idm, 31 * 8, 47, 9);
    crc(idm, sizeof(idm), 0x1021, 0xd895);
    test_frame(idm, sizeof(idm), 23);

    uint8_t net[90] = {0x16, 0xa3, 0x1c, 0x5c, 0xc6, 1, 24, 0, 0x01, 0x23, 0x45,
                       82, 3, [23] = 0x12, 0x34, 0x56, 7, 8, 9,
                       [33] = 1, 0xe2, 0x40, [85] = 24};
    put_intervals(net, 36 * 8, 27, 14);
    crc(net, sizeof(net), 0x1021, 0xd895);
    test_frame(net, sizeof(net), 24);
    puts("PASS synthetic SCM, SCM+, IDM and net IDM at center and +/-40 kHz");
    return 0;
}
