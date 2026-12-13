/* PAD over the air (node_padrf.c): 2-FSK frames from the LR2021. */
#pragma once
#include <stdbool.h>
#include <stdint.h>

#define PADRF_FRAME 16

typedef struct {
    uint32_t hz;          /* 915 MHz by default */
    int power;            /* SetTxParams half dB; -18 = -9 dBm, the tested setting */
    bool invert;          /* send the other frequency sense */
    uint16_t gap_ms;      /* rest between frames */
    uint32_t frames, busy, errors, retries;
    int last_error;
    uint8_t last_flags;   /* FIFO flags of the last failed send: 0x10 overflow, 0x20 underflow */
    uint32_t last_gap_us; /* the longest wait between FIFO top-ups in that send */
    uint32_t last_us, air_us;
    float rate_hz;
} padrf_t;
extern padrf_t RF;

void padrf_init(void);
void padrf_cmd(int argc, char **argv);
void padrf_status(char *out, unsigned cap);
void padrf_mouse(int dx, int dy, unsigned buttons, int wheel);
void padrf_key(const char *name);
void padrf_dial(int idx, double value, int place);
void padrf_pn9(uint8_t *p, unsigned n);
uint64_t padrf_siphash(const uint8_t k[16], const uint8_t *m, unsigned n);
/* The 16-byte frame before PN9 (the Wi-Fi route sends it as it is). */
void padrf_frame(uint8_t f[PADRF_FRAME], uint8_t kind, uint8_t a4, const uint8_t body[5], uint8_t mode, uint32_t ctr);
void padrf_pair(int argc, char **argv);   /* pad pair [new|off] */
bool padrf_paired(void);
uint8_t padrf_id(void);
/* node_padwifi.c */
void padwifi_send(const uint8_t f[PADRF_FRAME]);
void padwifi_init(void);
void padwifi_cmd(int argc, char **argv);
bool padwifi_ready(void);    /* joined, with an address */
bool padwifi_active(void);   /* joining or joined: the S3's Wi-Fi is the pad's */
