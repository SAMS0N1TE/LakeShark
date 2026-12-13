#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define ML_FRAME_MAX 255
#define ML_PART 96
#define ML_LINE 224

uint16_t ml_crc16(const uint8_t *b, size_t n);
size_t ml_hex(char *out, size_t on, const uint8_t *b, size_t n);
int ml_unhex(uint8_t *out, size_t on, const char *s);
unsigned ml_parts(unsigned len);

int ml_rx_head(char *out, size_t on, unsigned seq, const char *tag, uint32_t hz, float rssi, float snr,
               const uint8_t *b, unsigned len, uint32_t ms);
int ml_rx_part(char *out, size_t on, unsigned seq, unsigned k, const uint8_t *b, unsigned len);

typedef struct {
    bool active;
    uint16_t seq, len;
    uint8_t next, parts;
    uint8_t buf[ML_FRAME_MAX];
} ml_asm;

typedef enum { ML_MORE, ML_DONE, ML_E_ARGS, ML_E_HEX, ML_E_ORDER, ML_E_LEN } ml_res;
const char *ml_res_name(ml_res r);
ml_res ml_tx_part(ml_asm *a, int argc, char **argv);

typedef struct {
    int sf, bw_hz, cr, sync, pre;
} ml_lora;
int ml_lora_opts(ml_lora *o, int argc, char **argv);
uint32_t ml_airtime_ms(const ml_lora *o, unsigned len);
