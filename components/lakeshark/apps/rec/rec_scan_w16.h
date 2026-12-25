/* SPDX-License-Identifier: GPL-3.0-or-later
   SUB-GHZ's band sweep on a board whose one radio is a Meshnology W16 on the
   USB port: its survey (radio/w16_spec.h) in ls_lora_scan_pass's shape. */
#ifndef REC_SCAN_W16_H
#define REC_SCAN_W16_H
#include <stdbool.h>
#include <stdint.h>
#include "esp_attr.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "ls_board.h"
#include "ls_lora.h"
#include "w16_spec.h"
#if LS_TV_RX_USB || !defined(ESP_PLATFORM)
#pragma weak ls_w16_present
#pragma weak ls_w16_spec_ask
#pragma weak ls_w16_spec_stop
#pragma weak ls_w16_spec_read
bool ls_w16_present(void);
static inline bool rec_scan_w16(void) { return ls_w16_spec_ask && ls_w16_present && ls_w16_present() && !ls_lora_present(); }
static inline void rec_scan_w16_end(void) { ls_w16_spec_stop(); }
/* Up to 20 ms, then back: 0 when it cannot go on, else the bins it fills,
   `done` once a whole pass is in row. Each bin is the loudest of its columns. */
static inline int rec_scan_w16_pass(uint32_t lo, uint32_t hi, uint32_t *serial, float *row, int bins, bool *done)
{
    static EXT_RAM_BSS_ATTR w16_spec_row_t pass;
    *done = false;
    switch (ls_w16_spec_ask(lo, hi)) {
    case W16_SPEC_STARTING: case W16_SPEC_RUNNING: break;
    default: return 0;
    }
    if (!ls_w16_spec_read(&pass, *serial)) { vTaskDelay(pdMS_TO_TICKS(20)); return bins; }
    *serial = pass.serial;
    for (int i = 0; i < bins; i++) {
        const int a = i * W16_SPEC_BINS / bins;
        int b = (i + 1) * W16_SPEC_BINS / bins;
        if (b <= a) b = a + 1;
        row[i] = pass.db[a];
        for (int k = a + 1; k < b; k++) if (pass.db[k] > row[i]) row[i] = pass.db[k];
    }
    *done = true;
    return bins;
}
#else
static inline bool rec_scan_w16(void) { return false; }
static inline void rec_scan_w16_end(void) { }
static inline int rec_scan_w16_pass(uint32_t lo, uint32_t hi, uint32_t *serial, float *row, int bins, bool *done)
{ (void)lo; (void)hi; (void)serial; (void)row; (void)bins; (void)done; return 0; }
#endif
#endif
