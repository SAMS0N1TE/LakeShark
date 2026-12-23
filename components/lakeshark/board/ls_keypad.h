/* TCA8418 keypad on the T-Display-P4 keyboard expansion. */

#ifndef LS_KEYPAD_H
#define LS_KEYPAD_H

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint8_t row;      /* 0 .. LS_BOARD_KEYPAD_ROWS-1 */
    uint8_t col;      /* 0 .. LS_BOARD_KEYPAD_COLS-1 */
    bool    pressed;  /* false is the release of the same key */
} ls_keypad_event_t;

esp_err_t ls_keypad_start(void);

/* True once start() has found the part. */
bool ls_keypad_present(void);

/* Ask the bus again whether the keyboard is there. */

void ls_keypad_tick(void);

/* Next queued event, or false when the FIFO is empty.  Non-blocking. */
bool ls_keypad_read(ls_keypad_event_t *out);
/* True when a key is waiting or held; takes nothing (see ls_keypad.c). */
bool ls_keypad_pending(void);

/* Keyboard backlight, 0 disables.  Board declares the pin; boards without one
   return ESP_ERR_NOT_SUPPORTED. */
esp_err_t ls_keypad_backlight(bool on);
/* Low while true, normal while false; follows the screen's auto-dim. */
esp_err_t ls_keypad_backlight_dim(bool dim);
/* Dark while true, whatever the setting says; false puts back what was set.
   The light's converter is loud on 315 and 433 MHz, right beside the
   keyboard's CC1101, so that radio holds it off while it listens. */
esp_err_t ls_keypad_backlight_quiet(bool quiet);

/* The backlight's switching rate and depth, changeable while it runs. */

esp_err_t ls_keypad_backlight_tune(uint32_t freq_hz, int duty_1024);
uint32_t  ls_keypad_backlight_freq(void);   /* 0 when it has never been on */
int       ls_keypad_backlight_duty(void);

/* Console helper: probe the bus and describe what answered. */
void ls_keypad_diagnostics(void);
/* Shared keyboard bus; masked writes preserve LEDs and keypad reset. */
bool ls_keypad_expander_read(uint8_t reg, uint8_t *value);
bool ls_keypad_expander_update(uint8_t reg, uint8_t mask, uint8_t value);

#ifdef __cplusplus
}
#endif

#endif /* LS_KEYPAD_H */
