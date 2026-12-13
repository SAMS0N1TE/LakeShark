/* The node's pin map on the board (node_pins.c); the rules and the file
 * format are in pins_core.h. */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "pins_core.h"

void pins_init(void);                 /* early in app_main, after NVS: the NVS copy, else the defaults */
void pins_sd_sync(void);              /* the card is mounted and no job runs: read /node/pins.txt, or write it */
int pins_get(int role);               /* the GPIO, -1: off */
const int8_t *pins_map(void);         /* PR_N pins, live */
uint32_t pins_gen(void);              /* bumps on every change: drivers that hold a pin set it up again */
bool pins_i2c_changed(void);          /* an I2C role differs from boot: applies after a reboot */
/* A whole new map: checked, used at once (I2C at the next boot), saved to
 * NVS and the card once the radio is idle. 0: done; else why in why. */
int pins_set_map(const int8_t map[PR_N], char *why, unsigned n);
void pins_tick(uint32_t now_ms, bool radio_idle);
void pins_cmd(int argc, char **argv); /* console: pins [set ROLE PIN | default | load | check] */

#ifdef ESP_PLATFORM
#include "driver/i2c_master.h"
bool pins_boot_bus_uses(int pin);
/* The bus a role pair (PB_STICK, PB_USER) is on, as the pins were at boot:
 * the OLED's own on IO8 / IO9, else one more on I2C port 1. NULL: off. */
i2c_master_bus_handle_t pins_i2c_bus(int bus);
void pins_oled_bus(i2c_master_bus_handle_t bus);   /* node_oled.c */
#endif
