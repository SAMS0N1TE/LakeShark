/* SPDX-License-Identifier: GPL-3.0-only */
#include "meter_iq.h"
#include <stdbool.h>
#include <string.h>

enum { CHIP_HZ = 32768, PHASES = 8, HALF = PHASES / 2, LONGEST = 720 };

typedef struct {
    uint32_t shift;
    uint16_t length, target;
    uint8_t protocol, data[LONGEST / 8];
} lane_t;

unsigned meter_iq_decode(const uint8_t *iq, size_t pairs, meter_iq_hit_fn hit, void *arg)
{
    lane_t lanes[PHASES] = {0};
    unsigned phase = 0, lane = 0, quarters = 0, count = 0, decoded = 0;
    uint32_t power = 0, levels[PHASES] = {0}, early = 0, late = 0;
    int32_t dc_i = 0, dc_q = 0;
    size_t last_at = 0;
    lr433_msg_t last = {0};

    /* Estimate receiver DC once after settling. Tracking it through a packet
     * can move the mean halfway between mark and space when the carrier is
     * at the tuning center, making their magnitudes nearly equal. */
    enum { DC_PAIRS = 64 };
    if(pairs < DC_PAIRS) return 0;
    for(unsigned k = 0; k < DC_PAIRS; k++, iq += 4) {
        dc_i += (int16_t)(iq[0] | iq[1] << 8);
        dc_q += (int16_t)(iq[2] | iq[3] << 8);
    }
    dc_i /= DC_PAIRS;
    dc_q /= DC_PAIRS;
    pairs -= DC_PAIRS;
    for(size_t k = 0; k < pairs; k++, iq += 4) {
        const int32_t i = ((int16_t)(iq[0] | iq[1] << 8) - dc_i) >> 3;
        const int32_t q = ((int16_t)(iq[2] | iq[3] << 8) - dc_q) >> 3;
        power += (uint32_t)(i * i + q * q);
        count++;
        phase += CHIP_HZ * HALF;
        if(phase < METER_IQ_RATE) continue;
        phase -= METER_IQ_RATE;

        /* At each quarter chip, compare the last two chip energies. The
         * eight lanes are the possible phases and the two chip alignments. */
        const uint32_t middle = levels[(lane + HALF) % PHASES];
        const uint32_t next = count == 4 ? power / 4 : power / 3;
        early = early - levels[lane] + middle;
        late = late - middle + next;
        levels[lane] = next;
        power = count = 0;
        lane_t *s = &lanes[lane];
        lane = (lane + 1) % PHASES;
        if(quarters < 32) { quarters++; continue; }

        const bool bit = early > late;
        s->shift = (s->shift << 1) | bit;
        if(s->target) {
            if(s->length % 8 == 7) s->data[s->length / 8] = (uint8_t)s->shift;
            if(++s->length < s->target) continue;
            lr433_msg_t msg;
            s->target = 0;
            if(!lr433_decode_ert_frame(s->protocol, s->data, s->length, &msg)) continue;
            /* Different phases can yield the same physical packet a few
             * samples apart. Count later retransmissions independently. */
            if(decoded && k - last_at < METER_IQ_RATE / 1000 && msg.proto == last.proto &&
               msg.consumption == last.consumption && !strcmp(msg.id, last.id)) continue;
            last_at = k;
            last = msg;
            decoded++;
            hit(arg, &msg);
            continue;
        }

        if((s->shift & 0x1fffffu) == 0x1f2a60u) {
            s->protocol = LR433_P_ERT_SCM;
            s->target = 96;
            s->data[0] = (uint8_t)(s->shift >> 13);
            s->data[1] = (uint8_t)(s->shift >> 5);
            s->length = 21;
            continue;
        } else if((s->shift & 0xffffffu) == 0x16a31eu) {
            s->protocol = LR433_P_ERT_SCMPLUS;
            s->target = 128;
        } else if((s->shift & 0xffffffu) == 0x16a31cu) {
            s->protocol = LR433_P_ERT_IDM;
            s->target = LONGEST;
        } else continue;
        s->data[0] = 0x16;
        s->data[1] = (uint8_t)(s->shift >> 8);
        s->data[2] = (uint8_t)s->shift;
        s->length = 24;
    }
    return decoded;
}
