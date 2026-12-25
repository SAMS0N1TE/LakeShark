/* LAKE TV, the firmware half: the FLRC session, its receive task on core 0
   and the packet ring that task fills (board/lr2021_tv.inc). Everything after
   the ring (repair, decode, pacing, sound, services, record, the screen and
   the `lora tv` verbs) is the "tv" firmware module (board/tv_decode.c and
   scr_tv.c, components/apps/modules/modules.json), loaded into PSRAM when
   LAKE TV is first opened.

   Only what has to stay in the image is here: the receive path and its
   counters, and the shims that set up the JPEG and PPA engines (DMA and
   interrupts belong to the firmware). */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#include "tv_lab.h"
#ifdef __cplusplus
extern "C" {
#endif

#define TV_WIRE 192           /* bytes per packet on the air */
#define TVQ     256           /* packets in the ring */

/* One producer (the receive task), one consumer (tv_service on the UI task). */
struct tv_pkt { uint8_t b[256]; int db; int64_t received; };
extern struct tv_pkt *tvq;
extern unsigned tv_head, tv_tail, tv_drop;
extern volatile bool tv_screen;    /* the ring is fed only while set */
extern volatile bool tv_running;   /* the receive task is up */
/* The receiver's knobs (OPTIONS). The receive task reads search_on_loss and
   lock_timeout_ms; the module owns the rest. */
extern tv_lab_config_t tv_knobs;

/* Tune `hz` (`high`: the 2.4 GHz band) and start the receive task; allocates
   the ring. ESP_ERR_INVALID_STATE while it runs. */
esp_err_t tv_rx_begin(uint32_t hz, bool high);
/* Ask the receive task to end the session and wait for it (2 s at most). */
esp_err_t tv_rx_end(void);

/* What the receive side counts, for the stats and the bench verbs. */
typedef struct {
    uint32_t freq_hz, rate_bps, retunes;
    uint32_t epoch, band_packets, band_start, band_last;
    unsigned count, first, last, bad, fault;
    int peak;
    long long sum, span_us;
    unsigned sync_short, sync_long, sync_spi, sync_idle, sync_gap, sync_outages;
    tv_lab_air_t air;
} tv_rx_counts_t;
void tv_rx_counts(tv_rx_counts_t *out);
/* `TVLAB fifo big backlog_max multi overflows resyncs big_fail service_max_us`:
   whether the 1000-byte RX FIFO is in place, the most whole packets found
   waiting at once, reads that found more than one, FIFO overflows, FIFO
   resets, failed set-ups and the longest packet read. */
void tv_rx_wake_report(void);

/* Engines made once and kept: the JPEG decoder (jpeg_decoder_handle_t) and
   a PPA scale/rotate client (ppa_client_handle_t). NULL if it failed. */
void *tv_hw_jpeg(void);
void *tv_hw_ppa(void);
/* SNAP: one RGB565 picture to a JPEG (a jpeg_encode_cfg_t), engine made and freed. */
esp_err_t tv_hw_jpeg_encode(const void *cfg, const uint8_t *in, uint32_t in_size,
                            uint8_t *out, uint32_t out_cap, uint32_t *out_size);

/* `lora tv ...`: in the module; the firmware's stub loads it. */
int tv_console(int argc, char **argv);

/* Called by the firmware every UI frame or present: the module's, through
   the stubs in tui/ls_mod_stubs.c (nothing until LAKE TV has been opened). */
bool tv_service(void);
unsigned tv_menu_ms(void);
bool tv_refresh_video(uint32_t poll_us);
void tv_panel_presented(uint32_t serial, uint32_t service, uint32_t input, uint32_t draw, uint32_t blit);
int tv_wait_ms(int delay);
const uint16_t *tv_turned_picture(const uint16_t *src, int turn);
void tv_bulk_hit(int w, int h);

#ifdef __cplusplus
}
#endif
