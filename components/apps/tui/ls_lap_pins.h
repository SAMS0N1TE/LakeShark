/* The user pin map's hardware side (ls_upin.h is the map, its file and its
   checks): the lap_pin_* calls apps use, and the PINS screen's live test. */
#ifndef LS_LAP_PINS_H
#define LS_LAP_PINS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "ls_upin.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Boot, once the card is up: the board's run-time reasons hooked in, then
   the map read (ls_upin_load). */
void ls_lap_pins_boot(void);

/* The PINS live test on one checked GPIO. level: 0/1 drives it (output)
   and answers the pad read back; -1 reads it with `pull`
   (LAP_PIN_INPUT/PULLUP/PULLDOWN). Answers the level or a LAP_PIN_E* code. */
int  ls_upin_test_level(int gpio, int level, int pull);
int  ls_upin_test_adc(int gpio);                  /* millivolts */
/* Addresses that ACK on sda/scl, up to max; the count or LAP_PIN_E*. */
int  ls_upin_test_i2c_scan(int sda, int scl, uint8_t *found, int max);
void ls_upin_test_end(void);                      /* every test pin put back */

/* An app's context is closing: its pins, ports and PWM are put back. */
void ls_lap_pins_end(void);
/* `roles` (a LAP_PINS list): "" when all are mapped, else a notice line
   naming those that are not. */
void ls_lap_pins_note(const char *roles, char *out, size_t n);

#ifdef __cplusplus
}
#endif
#endif
