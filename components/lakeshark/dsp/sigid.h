#ifndef LS_SIGID_H
#define LS_SIGID_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    SIGID_UNKNOWN, SIGID_NOISE, SIGID_CW, SIGID_OOK, SIGID_FSK2, SIGID_FSK4,
    SIGID_LORA, SIGID_FM, SIGID_AFSK, SIGID_DBPSK, SIGID_WIDE, SIGID_154, SIGID_ASK
} sigid_class_t;

enum {
    SIGID_ENVELOPE = 1, SIGID_TONES = 2, SIGID_SWEEP = 4, SIGID_AUDIO = 8,
    SIGID_PHASE = 16, SIGID_BAND = 32, SIGID_WIDTH = 64, SIGID_CLOCK = 128,
    SIGID_PATTERN = 256, SIGID_ENERGY = 512, SIGID_NATIVE = 1024,
    SIGID_TIMING = 2048, SIGID_REGION = 4096, SIGID_LICENSED = 8192, SIGID_LEARNED = 16384,
    SIGID_SHIFT = 32768
};

typedef struct {
    uint64_t hz;
    float km;
    char mode[8];
    char name[32];
    char note[24];
    uint8_t learned;
} sigid_site_t;

#define SIGID_CONTEXT_CC 1
typedef struct {
    uint64_t frequency_hz; /* Optional known channel, zero uses capture centre. */
    int64_t unix_time;     /* Capture timestamp, zero if unknown. */
    char cc[3];
    const sigid_site_t *sites;
    unsigned nsites;
} sigid_context_t;

typedef struct {
    /* Widths are relative to peak PSD. Times are the longest on run and
       longest interior gap. Duty and audio-band energy are fractions. */
    float bw10_hz, bw20_hz, resolution_hz, am_depth, duty, burst_ms, gap_ms;
    float tone_hz[4], spacing_hz, deviation_hz, symbol_hz;
    float sweep_hz_s, audio_fraction, bell_fraction, tone_share;
    /* Mean power of the on blocks over the off blocks, in dB: keying, not the
       receiver's own noise crossing the gate (that reads below 6 dB). */
    float contrast_db;
    uint32_t bursts, lora_bw_hz, phase_flips;
    uint8_t tones, sf;
    bool continuous, band_limited;
} sigid_features_t;

typedef struct {
    char id[32], label[64];
    sigid_class_t modulation;
    unsigned confidence, evidence; /* Heuristic 0..100 and SIGID_* flags. */
    char why[96];
    char who[48];
} sigid_candidate_t;

typedef struct {
    sigid_context_t context;
    uint64_t center_hz;
    uint32_t sample_hz;
    sigid_features_t features;
    sigid_class_t modulation; /* I/Q decision. Native evidence updates top[]. */
    sigid_candidate_t top[3];
    unsigned count, pack_rows, pack_skipped;
    bool custom_pack;
} sigid_result_t;

#define SIGID_PACK_MAX 262144
unsigned sigid_itu_region(const char *cc);
/* Supply malloc-aligned scratch of this size. Each concurrent caller owns its own. */
size_t sigid_workspace_bytes(void);
const char *sigid_class_name(sigid_class_t modulation);
/* One contiguous capture, 512..1048576 complex pairs, 8 kHz..4 MHz.
 * pack is optional bounded text, never modified. Invalid packs use the built-in rows.
 * All result strings are owned by out. */
bool sigid_classify(const int16_t *iq, size_t pairs, uint32_t sample_hz, uint64_t center_hz,
                    const sigid_context_t *context, const char *pack, size_t pack_bytes,
                    void *scratch, sigid_result_t *out);

/* A positive observation on a subsequent listen confirms only the PHY. */
bool sigid_confirm_phy(sigid_result_t *out, sigid_class_t phy);
#ifdef __cplusplus
}
#endif
#endif
