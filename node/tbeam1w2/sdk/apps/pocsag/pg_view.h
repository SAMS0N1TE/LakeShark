/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once
#include <stdbool.h>
#include <stdint.h>

enum { PG_RECENT = 24, PG_TOP = 16, PG_HISTORY = 64, PG_NO_RSSI = -32768 };
typedef enum { PG_IDLE, PG_LISTENING, PG_SYNCED } pg_state_t;
typedef struct {
    uint32_t napp_ms, capcode, len, fixes;
    int16_t rssi; /* tenths of a dBm */
    uint8_t func, h, m, s;
    bool utc;
    char kind, text[40];
} pg_page_t;
typedef struct { uint32_t capcode, count, last_ms; } pg_cap_t;
typedef struct {
    pg_state_t state;
    uint32_t hz;
    uint16_t baud;
    bool inv, text;
    int16_t rssi_now, floor; /* tenths of a dBm, PG_NO_RSSI before sampling */
    uint32_t syncs, batches, codewords, fixed, bad, pages, change;
    pg_page_t recent[PG_RECENT];
    uint8_t head, count; /* next write slot, number of valid entries */
    pg_cap_t top[PG_TOP]; /* descending lifetime count, newest first on ties */
    uint8_t top_count;
    uint16_t activity[PG_HISTORY]; /* codewords per second, including bad ones */
    uint8_t activity_head; /* current second, previous slots go backwards */
} pg_view_t;

extern pg_view_t PV;
void pg_lock(void);
void pg_unlock(void);
extern volatile bool pg_animating;   /* the UI: flaps are moving, the radio loop asks for frames more often */
void pgui_open(void);
void pgui_close(void);
void pgui_draw(uint32_t now);
bool pgui_key(int key, uint32_t now);
