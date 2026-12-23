/* I2C GPIO expanders: PI4IOE5V6408, 8 bits (the M5Stack Tab5 has two), or
   with LS_BOARD_PIO_M5IOE1 one M5IOE1, 14 bits (ls_pio_m5ioe1.c, the CoreP4X;
   the vendor's IO1..IO14 are bits 0..13).

   A board declares them in its variant:
     LS_BOARD_PIO_ADDRS      { 0x43, 0x44 }   one entry per chip, chip 0 first
     LS_BOARD_PIO_INIT_SEQ   { { chip, reg, value }, ... }  written in order at init
   and names its lines with LS_PIO(chip, bit). Without LS_BOARD_PIO_ADDRS
   every call answers ESP_ERR_NOT_SUPPORTED and ls_pio_ready() is true. */
#ifndef LS_PIO_H
#define LS_PIO_H

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef uint8_t ls_pio_t;
#define LS_PIO(chip, bit)  ((ls_pio_t)(((chip) << 4) | ((bit) & 15)))
#define LS_PIO_CHIP(p)     ((int)((p) >> 4))
#define LS_PIO_BIT(p)      ((int)((p) & 15))

/* Registers, as the datasheet numbers them. Direction 1 is output; an
   output whose high-Z bit is set floats instead of driving. */
#define LS_PIO_REG_ID        0x01
#define LS_PIO_REG_DIR       0x03
#define LS_PIO_REG_OUT       0x05
#define LS_PIO_REG_OUT_HIZ   0x07
#define LS_PIO_REG_IN_DEF    0x09
#define LS_PIO_REG_PULL_EN   0x0B
#define LS_PIO_REG_PULL_UP   0x0D
#define LS_PIO_REG_IN        0x0F
#define LS_PIO_REG_INT_MASK  0x11
#define LS_PIO_REG_INT_STAT  0x13

typedef struct { uint8_t chip, reg, value; } ls_pio_init_t;
/* An init step with this register waits value milliseconds instead. */
#define LS_PIO_INIT_WAIT     0x00

/* Probe every chip and write the board's init sequence. Idempotent; a chip
   that did not answer is tried again on the next call. ESP_ERR_NOT_FOUND
   names the first that is missing. */
esp_err_t ls_pio_init(void);
bool ls_pio_ready(void);

/* Push-pull output at level (level first, so the pin leaves input at it). */
esp_err_t ls_pio_drive(ls_pio_t pin, bool level);
/* Input, with the chip's pull-up or with no pull. */
esp_err_t ls_pio_release(ls_pio_t pin, bool pull_up);
esp_err_t ls_pio_read(ls_pio_t pin, bool *level);
/* What the shadow says the line is set to: 1 driven high, 0 driven low,
   -1 input or unknown. */
int ls_pio_state(ls_pio_t pin);

/* M5IOE1 only. Open drain: low, or let go to the line's own pull-up. */
esp_err_t ls_pio_open_drain(ls_pio_t pin, bool level);
/* M5IOE1 only, bits 7..10. One frequency for the whole chip. */
esp_err_t ls_pio_pwm(ls_pio_t pin, unsigned hz, unsigned permille);

void ls_pio_diagnostics(void);
/* Console: 'pio' shows both chips; 'pio <chip> <bit> hi|lo|in|pu' changes one. */
int ls_pio_cmd(int argc, char **argv);

#ifdef __cplusplus
}
#endif

#endif
