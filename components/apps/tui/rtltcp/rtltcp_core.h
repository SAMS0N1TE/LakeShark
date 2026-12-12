#ifndef RTLTCP_CORE_H
#define RTLTCP_CORE_H

#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define RTLTCP_HEADER_BYTES   12u
#define RTLTCP_COMMAND_BYTES  5u
#define RTLTCP_LR_RATE_HZ     125000u
#define RTLTCP_LR_MIN_HZ      104000000u
#define RTLTCP_LR_MAX_HZ      2740000000u
#define RTLTCP_RTL_MIN_HZ     24000000u
#define RTLTCP_RTL_MAX_HZ     1766000000u
#define RTLTCP_RATE_MIN_HZ    8000u
#define RTLTCP_RATE_MAX_HZ    3200000u
#define RTLTCP_TUNER_UNKNOWN  0u
#define RTLTCP_TUNER_R820T    5u

typedef enum {
    RTLTCP_SET_FREQUENCY       = 0x01,
    RTLTCP_SET_SAMPLE_RATE     = 0x02,
    RTLTCP_SET_GAIN_MODE       = 0x03,
    RTLTCP_SET_GAIN            = 0x04,
    RTLTCP_SET_PPM             = 0x05,
    RTLTCP_SET_IF_GAIN         = 0x06,
    RTLTCP_SET_TEST_MODE       = 0x07,
    RTLTCP_SET_AGC_MODE        = 0x08,
    RTLTCP_SET_DIRECT_SAMPLING = 0x09,
    RTLTCP_SET_OFFSET_TUNING   = 0x0a,
    RTLTCP_SET_RTL_XTAL        = 0x0b,
    RTLTCP_SET_TUNER_XTAL      = 0x0c,
    RTLTCP_SET_GAIN_INDEX      = 0x0d,
    RTLTCP_SET_BIAS_TEE        = 0x0e
} rtltcp_command_id_t;

typedef struct {
    uint8_t id;
    uint32_t value;
} rtltcp_command_t;

typedef struct {
    uint8_t bytes[RTLTCP_COMMAND_BYTES];
    uint8_t fill;
} rtltcp_parser_t;

typedef void (*rtltcp_command_fn)(void *ctx, const rtltcp_command_t *command);

void rtltcp_header(uint8_t out[RTLTCP_HEADER_BYTES], uint32_t tuner, uint32_t gain_count);
void rtltcp_parser_reset(rtltcp_parser_t *parser);
void rtltcp_parse(rtltcp_parser_t *parser, const uint8_t *data, size_t length,
                  rtltcp_command_fn fn, void *ctx);

typedef enum {
    RTLTCP_SOURCE_LR = 0,
    RTLTCP_SOURCE_RTL = 1
} rtltcp_source_t;

typedef enum {
    RTLTCP_ACT_NONE = 0,
    RTLTCP_ACT_TUNE,
    RTLTCP_ACT_RATE,
    RTLTCP_ACT_GAIN,
    RTLTCP_ACT_PPM,
    RTLTCP_ACT_IGNORED,
    RTLTCP_ACT_REFUSED
} rtltcp_action_t;

typedef struct {
    rtltcp_source_t source;
    uint32_t hz;
    uint32_t rate_hz;
    bool gain_manual;
    int32_t gain_tenths;
    int32_t gain_index;
    int32_t ppm;
    uint32_t applied;
    uint32_t ignored;
    uint32_t refused;
} rtltcp_request_t;

void rtltcp_request_init(rtltcp_request_t *request, rtltcp_source_t source,
                         uint32_t hz, uint32_t rate_hz);
bool rtltcp_hz_valid(rtltcp_source_t source, uint32_t hz);
bool rtltcp_rate_valid(rtltcp_source_t source, uint32_t rate_hz);
rtltcp_action_t rtltcp_request_apply(rtltcp_request_t *request, const rtltcp_command_t *command);

typedef struct {
    int shift;
    int64_t fit_since_us;
} rtltcp_level_t;

void rtltcp_level_reset(rtltcp_level_t *level);
void rtltcp_iq16_to_u8(rtltcp_level_t *level, int64_t now_us, const int16_t *iq, size_t count,
                       uint8_t *out);

typedef struct {
    uint64_t step_q32;
    uint64_t frac_q32;
    int prev_i;
    int prev_q;
    uint32_t in_hz;
    uint32_t out_hz;
} rtltcp_resampler_t;

void rtltcp_resampler_init(rtltcp_resampler_t *resampler, uint32_t in_hz, uint32_t out_hz);
size_t rtltcp_resample_capacity(size_t in_bytes, uint32_t in_hz, uint32_t out_hz);
size_t rtltcp_resample(rtltcp_resampler_t *resampler, const uint8_t *in, size_t in_bytes,
                       uint8_t *out);

typedef struct {
    uint8_t *buf;
    uint32_t mask;
    atomic_uint head;
    atomic_uint tail;
} rtltcp_ring_t;

void rtltcp_ring_init(rtltcp_ring_t *ring, uint8_t *buf, uint32_t size);
uint32_t rtltcp_ring_space(const rtltcp_ring_t *ring);
uint32_t rtltcp_ring_used(const rtltcp_ring_t *ring);
bool rtltcp_ring_write(rtltcp_ring_t *ring, const uint8_t *data, uint32_t count);
uint32_t rtltcp_ring_read(rtltcp_ring_t *ring, uint8_t *out, uint32_t count);
void rtltcp_ring_clear(rtltcp_ring_t *ring);

#ifdef __cplusplus
}
#endif

#endif
