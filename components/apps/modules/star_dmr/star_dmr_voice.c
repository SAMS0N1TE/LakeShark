/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "star_dmr_voice.h"
#include <limits.h>
#include <math.h>
#include <string.h>

#define LOAD(x) __atomic_load_n(&(x), __ATOMIC_ACQUIRE)
#define PUBLISH(x,value) __atomic_store_n(&(x), (value), __ATOMIC_RELEASE)

enum { SAMPLES = 14, EXTRA = 2, BIT_START_US = 833 };
_Static_assert((STAR_DMR_BURST_DIBITS + 2 * EXTRA) * SAMPLES ==
               STAR_DMR_PACKET_BYTES * 8, "one finite burst");
_Static_assert(STAR_DMR_PDM_RATE == 4800 * SAMPLES, "DMR symbol clock");

static void make_filter(star_dmr_voice_t *v)
{
    /* ETSI TS 102 361-1 10.2.2.2. Polyphase root raised cosine with
     * alpha .2. Use the analytic limit at t = +/-1.25 symbols. */
    const float pi = 3.141592653589793f;
    for (int i = 0; i < SAMPLES; ++i) {
        float h[16], sum = 0;
        for (int j = 0; j < 16; ++j) {
            const float t = 7 - j + (i + .5f) / SAMPLES;
            const float a = .8f * t;
            h[j] = fabsf(t) == 1.25f ? -0.2f :
                   (sinf(pi * a) + a * cosf(1.2f * pi * t)) /
                   (pi * t * (1 - a * a));
            sum += h[j];
        }
        for (int j = 0; j < 16; ++j) {
            float x = h[j] * (16384.f / sum);
            v->taps[i][j] = (int16_t)(x + (x < 0 ? -.5f : .5f));
        }
    }
}

/* The two packet engines accept binary deviation. Integrate the error
 * in requested phase, correcting it on the next 14.88 us chip. No reset
 * at symbol boundaries. A finite packet never spans a second slot. */
static void modulate(star_dmr_voice_t *v, star_dmr_packet_t *p)
{
    static const int8_t level[] = {1, 3, -1, -3};
    int8_t symbols[STAR_DMR_BURST_DIBITS + 20] = {0};
    for (unsigned j = 0; j < STAR_DMR_BURST_DIBITS; ++j)
        symbols[10 + j] = level[(p->burst[j / 4] >> (6 - 2 * (j % 4))) & 3];
    int residual = 0;
    memset(p->packed, 0, sizeof p->packed);
    for (unsigned i = 0; i < STAR_DMR_PACKET_BYTES * 8; ++i) {
        unsigned k = i + SAMPLES / 2;
        const int16_t *h = v->taps[k % SAMPLES];
        const int8_t *s = symbols + k / SAMPLES;
        int y = 0;
        for (int j = 0; j < 16; ++j) y += h[j] * s[j];
        int hz = (648 * y) / 16384;
        if (hz > STAR_DMR_PDM_DEVIATION || hz < -STAR_DMR_PDM_DEVIATION) {
            hz = hz < 0 ? -STAR_DMR_PDM_DEVIATION : STAR_DMR_PDM_DEVIATION;
            v->clipped++;
        }
        residual += hz;
        if (residual >= 0) {
            p->packed[i / 8] |= (uint8_t)(0x80u >> (i % 8));
            residual -= STAR_DMR_PDM_DEVIATION;
        } else residual += STAR_DMR_PDM_DEVIATION;
    }
}

bool star_dmr_voice_init(star_dmr_voice_t *v, const star_dmr_voice_cfg_t *cfg)
{
    if (!v) return false;
    if (!cfg) {
        memset(v, 0, sizeof *v);
        return false;
    }
    star_dmr_voice_cfg_t c = *cfg;
    memset(v, 0, sizeof *v);
    if ((c.pcm_rate != 8000 && c.pcm_rate != 16000) || c.launch_delay_us > 800 ||
        c.frame_epoch_us < 0 || (!c.aligned && (c.channel.slot != 1 || c.frame_epoch_us)) ||
        (c.channel.mode != STAR_DMR_MOBILE && c.channel.mode != STAR_DMR_DIRECT) ||
        (c.channel.mode == STAR_DMR_DIRECT && (!c.aligned || !c.timing || c.channel.colour_code == 15)) ||
        !star_dmr_tx_begin(&v->framer, &c.channel, &c.call, v->header)) return false;
    v->cfg = c;
    make_filter(v);
    star_dmr_encoder_reset(&v->encoder);
    const int quiet[9] = {124};
    if (!star_dmr_ambe_pack(quiet, &v->silence)) return false;
    v->initialized = true;
    return true;
}

void star_dmr_voice_abort(star_dmr_voice_t *v, star_dmr_fault_t why)
{
    unsigned expected = STAR_DMR_OK;
    if (v && why != STAR_DMR_OK)
        __atomic_compare_exchange_n(&v->fault, &expected, (unsigned)why, false,
                                    __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
}

star_dmr_fault_t star_dmr_voice_fault(const star_dmr_voice_t *v)
{
    return v ? (star_dmr_fault_t)LOAD(v->fault) : STAR_DMR_BAD_TIMING;
}

static bool enqueue(star_dmr_voice_t *v)
{
    unsigned head = LOAD(v->head);
    if (head - LOAD(v->tail) >= STAR_DMR_QUEUE) return false;
    if (!star_dmr_encode(&v->encoder, v->input, &v->frames[head % STAR_DMR_QUEUE])) {
        star_dmr_voice_abort(v, STAR_DMR_CODEC);
        return false;
    }
    v->fill = 0;
    ++v->encoded;
    PUBLISH(v->head, head + 1);
    return true;
}

static int16_t filtered(const star_dmr_voice_t *v)
{
    /* Q15 Hamming-windowed sinc, 3.6 kHz cutoff at 16 kHz. */
    static const int16_t fir[] = {
        39,54,-44,-138,34,323,72,-609,-397,957,1133,-1296,-2819,1544,10175,14712,
        10175,1544,-2819,-1296,1133,957,-397,-609,72,323,34,-138,-44,54,39
    };
    int32_t acc = 0;
    unsigned at = v->pos;
    for (int i = 0; i < 31; ++i) {
        acc += fir[i] * v->fir[at];
        if (++at == 31) at = 0;
    }
    acc /= 32768;
    return (int16_t)(acc > 32767 ? 32767 : acc < -32768 ? -32768 : acc);
}

int star_dmr_voice_write(star_dmr_voice_t *v, const int16_t *pcm, int n)
{
    if (!v || !v->initialized || n < 0 || (!pcm && n) || LOAD(v->released) || LOAD(v->fault))
        return -1;
    int i = 0;
    while (i < n) {
        if (LOAD(v->head) - LOAD(v->tail) >= STAR_DMR_QUEUE) break;
        int16_t sample = pcm[i++];
        if (v->cfg.pcm_rate == 16000) {
            v->fir[v->pos] = sample;
            if (++v->pos == 31) v->pos = 0;
            v->parity ^= 1;
            if (v->parity) continue;
            sample = filtered(v);
        }
        v->input[v->fill++] = sample;
        if (v->fill == 160 && (!enqueue(v) || LOAD(v->fault))) return -1;
    }
    return i;
}

bool star_dmr_voice_gap(star_dmr_voice_t *v, unsigned samples)
{
    static const int16_t quiet[160];
    if (!v) return false;
    if (samples > v->cfg.pcm_rate / 2) samples = v->cfg.pcm_rate / 2;
    while (samples) {
        const int n = samples > 160 ? 160 : (int)samples;
        const int k = star_dmr_voice_write(v, quiet, n);
        if (k < 0) return false;
        if (k < n) break;                /* a full queue needs no filling */
        samples -= (unsigned)n;
    }
    return true;
}

bool star_dmr_voice_finish(star_dmr_voice_t *v)
{
    if (!v || !v->initialized || LOAD(v->fault)) return false;
    if (LOAD(v->released)) return true;
    if (v->parity) {
        const int16_t zero = 0;
        if (star_dmr_voice_write(v, &zero, 1) != 1) return false;
    }
    if (v->fill) {
        memset(v->input + v->fill, 0, (160 - v->fill) * sizeof *v->input);
        if (!enqueue(v)) return false;
    }
    PUBLISH(v->released, 1);
    return true;
}

static bool timing_burst(star_dmr_voice_t *v, uint8_t *burst)
{
    /* TS 102 361-2 7.1.2.6. The two opcode bits straddle the source ID. */
    star_dmr_timing_t t = {0};
    if (!v->cfg.timing(v->cfg.context, &t) || t.age > 2047 || t.generation > 31 ||
        t.source > 0xfffff || t.leader > 0xfffff || t.source_di > 3 ||
        t.leader_di > 3 || t.opcode > 3) return false;
    uint32_t leader = (t.leader << 4) | (t.new_leader << 3) | (t.leader_di << 1) | (t.opcode >> 1);
    uint32_t source = (t.source << 4) | (t.source_di << 1) | (t.opcode & 1);
    uint8_t info[8] = {t.age >> 3, (t.age << 5) | t.generation,
                       leader >> 16, leader >> 8, leader, source >> 16, source >> 8, source};
    return star_dmr_tx_timing(&v->cfg.channel, info, burst);
}

static star_dmr_result_t fail(star_dmr_voice_t *v, star_dmr_fault_t why)
{
    star_dmr_voice_abort(v, why);
    return STAR_DMR_FAULT;
}

star_dmr_result_t star_dmr_voice_next(star_dmr_voice_t *v, int64_t now, star_dmr_packet_t *p)
{
    if (!v || !p || !v->initialized || LOAD(v->fault)) return STAR_DMR_FAULT;
    if (v->complete) return STAR_DMR_COMPLETE;
    if (now < v->last_poll_us || now > INT64_MAX - 3 * STAR_DMR_PERIOD_US)
        return fail(v, STAR_DMR_BAD_TIMING);
    v->last_poll_us = now;
    const bool done = LOAD(v->released) != 0;
    const unsigned tail = LOAD(v->tail), available = LOAD(v->head) - tail;
    if (!v->armed) {
        if (!available && done) {
            v->complete = true;
            return STAR_DMR_COMPLETE;
        }
        if (available < 3 && !done) return STAR_DMR_WAIT;
        int64_t slot = now + STAR_DMR_ARM_US;
        if (v->cfg.aligned) {
            if (v->cfg.frame_epoch_us > now) return fail(v, STAR_DMR_BAD_TIMING);
            int64_t phase = (slot - v->cfg.frame_epoch_us) % STAR_DMR_PERIOD_US;
            int target = v->cfg.channel.slot == 1 ? 0 : STAR_DMR_SLOT_US;
            slot += (target + STAR_DMR_PERIOD_US - phase) % STAR_DMR_PERIOD_US;
        }
        v->start_us = v->slot_us = slot;
        v->armed = true;
    }
    /* Never re-anchor a late call to the next free slot. */
    if (v->slot_us - v->start_us + STAR_DMR_SLOT_US > STAR_DMR_TX_LIMIT_US)
        return fail(v, STAR_DMR_TIMEOUT);
    if (now >= v->slot_us) return fail(v, STAR_DMR_LATE);
    if (v->slot_us - now > STAR_DMR_ARM_US) return STAR_DMR_WAIT;
    if (v->bursts && !done && available < 3) {
        /* A live call waits until 2 ms before the latest start of a burst,
         * then sends what there is and fills the rest with silence. */
        const int64_t left = v->slot_us - now;
        if (left > STAR_DMR_SETUP_US + (v->cfg.live ? 2000 : 0)) return STAR_DMR_WAIT;
        if (!v->cfg.live) return fail(v, STAR_DMR_UNDERRUN);
    }
    if (v->slot_us - now < STAR_DMR_SETUP_US) return fail(v, STAR_DMR_LATE);
    p->slot_us = v->slot_us;
    p->launch_us = v->slot_us + BIT_START_US - v->cfg.launch_delay_us;
    p->deadline_us = v->slot_us + STAR_DMR_SLOT_US;
    p->phase = 0;
    if (!v->bursts) {
        p->kind = STAR_DMR_HEADER;
        memcpy(p->burst, v->header, sizeof p->burst);
    } else if (v->terminated) {
        p->kind = STAR_DMR_TIMING;
        if (!timing_burst(v, p->burst)) return fail(v, STAR_DMR_BAD_TIMING);
        v->complete = true;
    } else if (done && !available && !v->framer.phase) {
        p->kind = STAR_DMR_TERMINATOR;
        if (!star_dmr_tx_end(&v->framer, p->burst)) return fail(v, STAR_DMR_CODEC);
        v->terminated = true;
        v->complete = v->cfg.channel.mode != STAR_DMR_DIRECT;
    } else {
        p->kind = STAR_DMR_SPEECH;
        p->phase = v->framer.phase;
        star_dmr_codeword_t frames[3];
        unsigned count = available > 3 ? 3 : available;
        for (unsigned j = 0; j < 3; ++j)
            frames[j] = j < count ? v->frames[(tail + j) % STAR_DMR_QUEUE] : v->silence;
        PUBLISH(v->tail, tail + count);
        v->padded += 3 - count;
        if (!star_dmr_tx_voice(&v->framer, frames, p->burst)) return fail(v, STAR_DMR_CODEC);
    }
    modulate(v, p);
    v->bursts++;
    v->slot_us += STAR_DMR_PERIOD_US;
    return LOAD(v->fault) ? STAR_DMR_FAULT : STAR_DMR_READY;
}
