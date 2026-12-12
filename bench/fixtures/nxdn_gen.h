#ifndef LS_NXDN_GEN_H
#define LS_NXDN_GEN_H

#include <stdint.h>

#include "ls_test.h"

#ifdef __cplusplus
extern "C" {
#endif

void nxdn_gen_lich(int lich7, uint8_t out[8]);
void nxdn_gen_sacch(const uint8_t bits18[18], int sr, int ran, uint8_t out[30]);
void nxdn_gen_facch1(const uint8_t bits80[80], uint8_t out[72]);
void nxdn_gen_cac(const uint8_t bits152[152], uint8_t out[150]);
void nxdn_gen_udch(const uint8_t bits184[184], uint8_t out[174]);
void nxdn_gen_scramble(uint8_t *dibits, int n);
int nxdn_gen_scramble_index(int i);
void nxdn_gen_bits(const uint8_t *bytes, int n_bits, uint8_t *bits);

void nxdn_gen_vcall(uint8_t m[10], int msg, int call_type, int src, int dst, int cipher, int key);
void nxdn_gen_site(uint8_t m[18], int cat, uint32_t sys, int site);

typedef struct {
    int lich7;
    const uint8_t *sacch;
    const uint8_t *body;
} nxdn_gen_frame_t;

void nxdn_gen_frame(uint8_t out[192], int lich7, const uint8_t sacch[30], const uint8_t body[144]);
void nxdn_gen_frame_full(uint8_t out[192], int lich7, const uint8_t body[174]);

typedef struct {
    int ran, src, dst, call_type, cipher, voice_frames;
    int outbound, preamble;
    void (*vcw_fill)(uint8_t out[36], ls_rng_t *rng);
} nxdn_gen_call_t;

int nxdn_gen_preamble(uint8_t *dibits, int at, int max, int dotting);

int nxdn_gen_call(uint8_t *dibits, int at, int max, const nxdn_gen_call_t *c, ls_rng_t *rng,
                  uint8_t (*vcw)[36], int *n_vcw, int vcw_max);
int nxdn_gen_idle(uint8_t *dibits, int at, int max, int frames, int ran, ls_rng_t *rng);
int nxdn_gen_control(uint8_t *dibits, int at, int max, int frames, int ran, int cat, uint32_t sys, int site);

typedef struct {
    int baud;
    float cn_db;
    float freq_off_hz;
    float clock_ppm;
    float start_sym;
    int invert;
} nxdn_iq_channel_t;

int nxdn_iq_dev(const uint8_t *dibits, int n, int baud, float *dev);
int nxdn_iq_render(const float *dev, int n_sym, const nxdn_iq_channel_t *ch, ls_rng_t *rng,
                   float *iq, int max_pairs);

#ifdef __cplusplus
}
#endif

#endif
