/* TK21 keys on the node (node_keys.c). Wiring, on header P5:
 *   BTNS -> P5-15 (IO2, ADC1_CH1)   six buttons on one resistor ladder
 *   KEY  -> P5-6  (IO47)            the stick press, active high
 *   3V3  -> P5-11, GND -> P5-12     never VBUS or VBAT (P5-1, P5-2)
 * The stick goes through an ADS1115 (0x48, or 0x49 with its ADDR pad
 * shorted) on the OLED bus:
 *   soldered to P5: SCL P5-4 (IO9), SDA P5-5 (IO8), VCC P5-11, GND P5-3
 *   (the Qwiic port CN2 is the same bus, for tests)
 *   TK21 X -> ADS A0, Y -> ADS A1 */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "driver/i2c_master.h"

/* ladder bits, highest voltage first (tk21.c order) */
enum { K_MENU = 1u << 0, K_ALT = 1u << 1, K_A = 1u << 2, K_X = 1u << 3, K_Y = 1u << 4, K_B = 1u << 5, K_PRESS = 1u << 6 };

/* One event per poll. The case puts a d-pad cross over A/B/X/Y, so they
 * are named by where they sit (portrait, screen up): X up, B down, A left,
 * Y right. MENU, ALT and the stick press give a tap on release and a long
 * press at 600 ms (the press: KE_OK, KE_OK_LONG). */
enum { KE_NONE, KE_UP, KE_DOWN, KE_LEFT, KE_RIGHT, KE_OK, KE_MENU, KE_MENU_LONG, KE_ALT, KE_ALT_LONG,
       KE_STICK_L, KE_STICK_R, KE_STICK_U, KE_STICK_D, KE_OK_LONG };

/* The OLED's I2C bus, for the ADS1115. */
void keys_bus(i2c_master_bus_handle_t bus);
/* Call every 20..30 ms from the OLED task. The buttons need a TK21 seen on
 * IO2 (looked for every 2 s). bus_free: the I2C bus may talk (not in RF
 * HOLD); the stick is only read then. */
int keys_poll(uint32_t now_ms, bool bus_free);
void keys_consume_press(int event);
bool keys_present(void);
/* The stick as the OLED task last read it, -1..1 of its throw, x right, y
 * down (the case turns it a quarter); false until an ADS1115 and a rest are known. */
bool keys_stick(float *x, float *y);
/* The ladder keys and the press held now (K_* bits). */
uint8_t keys_held(void);
const char *keys_event_name(int ev);
/* stick sensitivity: 0 LOW, 1 MID, 2 HIGH (how far it leans to step); kept in NVS */
int keys_sens(void);
void keys_set_sens(int s);
const char *keys_sens_name(int s);
