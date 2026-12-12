#ifndef VDL2_GEN_H
#define VDL2_GEN_H

#include <stddef.h>
#include <stdint.h>

typedef struct {
    float    rate;
    float    snr_db;
    float    cfo_hz;
    float    t0_sym;
    float    ppm;
    float    dc;
    float    gain;
    int      rrc_pulse;
    int      multipath;
    float    mp_delay_sym, mp_amp, mp_phase;
    int      lead_sym, tail_sym;
    uint32_t seed;
} vdl2_gen_cfg_t;

typedef struct {
    uint32_t s;
} vdl2_rng_t;

void     vdl2_rng_seed(vdl2_rng_t *r, uint32_t seed);
uint32_t vdl2_rng_u32(vdl2_rng_t *r);
float    vdl2_rng_gauss(vdl2_rng_t *r);

void     vdl2_gen_default(vdl2_gen_cfg_t *c);
int      vdl2_gen_addr(uint8_t *out, uint8_t type, uint8_t status, uint32_t addr, int last);
int      vdl2_gen_acars_frame(uint8_t *out, vdl2_rng_t *r, int uplink, uint32_t icao, int text_len);
int      vdl2_gen_xid_frame(uint8_t *out, uint32_t icao, float lat, float lon, int alt_k);
int      vdl2_gen_stream(const uint8_t *const *frames, const int *lens, int nframes, uint8_t *bits, int cap);
int      vdl2_gen_symbols(const uint8_t *const *frames, const int *lens, int nframes, uint8_t *syms, int cap);
size_t   vdl2_gen_burst(const uint8_t *const *frames, const int *lens, int nframes,
                        const vdl2_gen_cfg_t *c, float **iq);
void     vdl2_gen_noise(float *iq, size_t pairs, float rate, float snr_db, float gain, uint32_t seed);
void     vdl2_gen_quant_u8(const float *iq, size_t pairs, float full, uint8_t *out);
void     vdl2_gen_quant_s16(const float *iq, size_t pairs, float full, int16_t *out);
void     vdl2_gen_rs_encode(const uint8_t *msg249, uint8_t *parity6);
uint16_t vdl2_gen_fcs(const uint8_t *data, int len);
uint32_t vdl2_gen_header_word(int datalen);

#endif
