#include "rtltcp_core.h"

#include <string.h>

#define GAIN_UP_US 200000

static void put_be32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

static uint32_t get_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

void rtltcp_header(uint8_t out[RTLTCP_HEADER_BYTES], uint32_t tuner, uint32_t gain_count)
{
    out[0] = 'R';
    out[1] = 'T';
    out[2] = 'L';
    out[3] = '0';
    put_be32(out + 4, tuner);
    put_be32(out + 8, gain_count);
}

void rtltcp_parser_reset(rtltcp_parser_t *parser)
{
    parser->fill = 0;
}

void rtltcp_parse(rtltcp_parser_t *parser, const uint8_t *data, size_t length,
                  rtltcp_command_fn fn, void *ctx)
{
    for (size_t i = 0; i < length; i++) {
        parser->bytes[parser->fill++] = data[i];
        if (parser->fill < RTLTCP_COMMAND_BYTES) continue;
        parser->fill = 0;
        const rtltcp_command_t command = { parser->bytes[0], get_be32(parser->bytes + 1) };
        fn(ctx, &command);
    }
}

void rtltcp_request_init(rtltcp_request_t *request, rtltcp_source_t source,
                         uint32_t hz, uint32_t rate_hz)
{
    memset(request, 0, sizeof(*request));
    request->source = source;
    request->hz = hz;
    request->rate_hz = rate_hz;
    request->gain_index = -1;
}

bool rtltcp_hz_valid(rtltcp_source_t source, uint32_t hz)
{
    if (source == RTLTCP_SOURCE_LR) return hz >= RTLTCP_LR_MIN_HZ && hz <= RTLTCP_LR_MAX_HZ;
    return hz >= RTLTCP_RTL_MIN_HZ && hz <= RTLTCP_RTL_MAX_HZ;
}

bool rtltcp_rate_valid(rtltcp_source_t source, uint32_t rate_hz)
{
    if (source == RTLTCP_SOURCE_LR)
        return rate_hz >= RTLTCP_RATE_MIN_HZ && rate_hz <= RTLTCP_RATE_MAX_HZ;
    return (rate_hz > 225000u && rate_hz <= 300000u) ||
           (rate_hz > 900000u && rate_hz <= RTLTCP_RATE_MAX_HZ);
}

static rtltcp_action_t note(rtltcp_request_t *request, rtltcp_action_t action)
{
    if (action == RTLTCP_ACT_IGNORED) request->ignored++;
    else if (action == RTLTCP_ACT_REFUSED) request->refused++;
    else request->applied++;
    return action;
}

rtltcp_action_t rtltcp_request_apply(rtltcp_request_t *request, const rtltcp_command_t *command)
{
    const bool rtl = request->source == RTLTCP_SOURCE_RTL;
    switch (command->id) {
    case RTLTCP_SET_FREQUENCY:
        if (!rtltcp_hz_valid(request->source, command->value)) return note(request, RTLTCP_ACT_REFUSED);
        request->hz = command->value;
        return note(request, RTLTCP_ACT_TUNE);
    case RTLTCP_SET_SAMPLE_RATE:
        if (!rtltcp_rate_valid(request->source, command->value)) return note(request, RTLTCP_ACT_REFUSED);
        request->rate_hz = command->value;
        return note(request, RTLTCP_ACT_RATE);
    case RTLTCP_SET_GAIN_MODE:
        if (!rtl) break;
        request->gain_manual = command->value == 1u;
        return note(request, RTLTCP_ACT_GAIN);
    case RTLTCP_SET_GAIN:
        if (!rtl) break;
        request->gain_manual = true;
        request->gain_tenths = (int32_t)command->value;
        request->gain_index = -1;
        return note(request, RTLTCP_ACT_GAIN);
    case RTLTCP_SET_GAIN_INDEX:
        if (!rtl) break;
        request->gain_manual = true;
        request->gain_index = (int32_t)command->value;
        return note(request, RTLTCP_ACT_GAIN);
    case RTLTCP_SET_PPM:
        if (!rtl) break;
        request->ppm = (int32_t)command->value;
        return note(request, RTLTCP_ACT_PPM);
    default:
        break;
    }
    return note(request, RTLTCP_ACT_IGNORED);
}

void rtltcp_level_reset(rtltcp_level_t *level)
{
    level->shift = 8;
    level->fit_since_us = -1;
}

void rtltcp_iq16_to_u8(rtltcp_level_t *level, int64_t now_us, const int16_t *iq, size_t count,
                       uint8_t *out)
{
    int peak = 0;
    for (size_t k = 0; k < count; k++) {
        const int v = iq[k] < 0 ? -(int)iq[k] : (int)iq[k];
        if (v > peak) peak = v;
    }
    int shift = level->shift;
    while (shift < 8 && (peak >> shift) > 127) shift++;
    if (shift > 0 && (peak >> (shift - 1)) <= 100) {
        if (level->fit_since_us < 0) level->fit_since_us = now_us;
        else if (now_us - level->fit_since_us >= GAIN_UP_US) {
            shift--;
            level->fit_since_us = -1;
        }
    } else {
        level->fit_since_us = -1;
    }
    level->shift = shift;
    for (size_t k = 0; k < count; k++) {
        int v = iq[k] >> shift;
        if (v > 127) v = 127;
        if (v < -128) v = -128;
        out[k] = (uint8_t)(v + 128);
    }
}

void rtltcp_resampler_init(rtltcp_resampler_t *resampler, uint32_t in_hz, uint32_t out_hz)
{
    memset(resampler, 0, sizeof(*resampler));
    resampler->in_hz = in_hz;
    resampler->out_hz = out_hz;
    resampler->step_q32 = out_hz ? ((uint64_t)in_hz << 32) / out_hz : 0;
}

size_t rtltcp_resample_capacity(size_t in_bytes, uint32_t in_hz, uint32_t out_hz)
{
    const uint64_t pairs = in_bytes / 2u;
    return (size_t)(((pairs * out_hz + in_hz - 1u) / in_hz + 2u) * 2u);
}

size_t rtltcp_resample(rtltcp_resampler_t *resampler, const uint8_t *in, size_t in_bytes,
                       uint8_t *out)
{
    const uint64_t one = (uint64_t)1 << 32;
    size_t produced = 0;
    if (resampler->in_hz == resampler->out_hz) {
        const size_t whole = in_bytes & ~(size_t)1;
        memcpy(out, in, whole);
        return whole;
    }
    for (size_t k = 0; k + 1 < in_bytes; k += 2) {
        const int xi = (int)in[k] - 128;
        const int xq = (int)in[k + 1] - 128;
        while (resampler->frac_q32 < one) {
            const int w = (int)(resampler->frac_q32 >> 16);
            out[produced++] = (uint8_t)(resampler->prev_i + (((xi - resampler->prev_i) * w) >> 16) + 128);
            out[produced++] = (uint8_t)(resampler->prev_q + (((xq - resampler->prev_q) * w) >> 16) + 128);
            resampler->frac_q32 += resampler->step_q32;
        }
        resampler->frac_q32 -= one;
        resampler->prev_i = xi;
        resampler->prev_q = xq;
    }
    return produced;
}

void rtltcp_ring_init(rtltcp_ring_t *ring, uint8_t *buf, uint32_t size)
{
    ring->buf = buf;
    ring->mask = size - 1u;
    atomic_store_explicit(&ring->head, 0, memory_order_relaxed);
    atomic_store_explicit(&ring->tail, 0, memory_order_relaxed);
}

uint32_t rtltcp_ring_used(const rtltcp_ring_t *ring)
{
    return atomic_load_explicit(&ring->head, memory_order_acquire) -
           atomic_load_explicit(&ring->tail, memory_order_acquire);
}

uint32_t rtltcp_ring_space(const rtltcp_ring_t *ring)
{
    return ring->mask + 1u - rtltcp_ring_used(ring);
}

bool rtltcp_ring_write(rtltcp_ring_t *ring, const uint8_t *data, uint32_t count)
{
    if (count > rtltcp_ring_space(ring)) return false;
    const uint32_t head = atomic_load_explicit(&ring->head, memory_order_relaxed);
    const uint32_t at = head & ring->mask;
    const uint32_t first = count < ring->mask + 1u - at ? count : ring->mask + 1u - at;
    memcpy(ring->buf + at, data, first);
    memcpy(ring->buf, data + first, count - first);
    atomic_store_explicit(&ring->head, head + count, memory_order_release);
    return true;
}

uint32_t rtltcp_ring_read(rtltcp_ring_t *ring, uint8_t *out, uint32_t count)
{
    const uint32_t used = rtltcp_ring_used(ring);
    if (count > used) count = used;
    const uint32_t tail = atomic_load_explicit(&ring->tail, memory_order_relaxed);
    const uint32_t at = tail & ring->mask;
    const uint32_t first = count < ring->mask + 1u - at ? count : ring->mask + 1u - at;
    memcpy(out, ring->buf + at, first);
    memcpy(out + first, ring->buf, count - first);
    atomic_store_explicit(&ring->tail, tail + count, memory_order_release);
    return count;
}

void rtltcp_ring_clear(rtltcp_ring_t *ring)
{
    atomic_store_explicit(&ring->tail, atomic_load_explicit(&ring->head, memory_order_acquire),
                          memory_order_release);
}
