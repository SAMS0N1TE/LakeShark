/* SPDX-License-Identifier: GPL-3.0-or-later
 * ESP32-P4-WIFI6-Touch-LCD-7B panel init data (EK79007, 1024x600), from
 * Espressif's esp_lcd_ek79007 (Apache-2.0): its 2-lane select, its default
 * table, then display on. Format: cmd, n, delay_ms, params. */
#ifndef LS_PANEL_WS7B_TABLES_H
#define LS_PANEL_WS7B_TABLES_H
#include <stdint.h>

static const uint8_t WS7B_EK79007[] = {
    0xB2, 1, 0, 0x10,        /* 2 data lanes */
    0x80, 1, 0, 0x8B,
    0x81, 1, 0, 0x78,
    0x82, 1, 0, 0x84,
    0x83, 1, 0, 0x88,
    0x84, 1, 0, 0xA8,
    0x85, 1, 0, 0xE3,
    0x86, 1, 0, 0x88,
    0x11, 0, 120,            /* sleep out */
    0x29, 0, 20,             /* display on */
};

#endif
