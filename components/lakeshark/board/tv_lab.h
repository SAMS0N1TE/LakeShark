#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "esp_err.h"
#ifdef __cplusplus
extern "C" {
#endif

typedef enum { TV_LAB_915 = 915, TV_LAB_2445 = 2445 } tv_lab_band_t;
typedef struct {
    bool running, locked, muted, sound, clock_valid;
    uint8_t hour, minute, second; /* station UTC */
    uint32_t freq_hz, rate_bps, last_packet_ms, packets, missed, fec_fixes;
    uint32_t full_frames, half_frames, lost_frames, lost_parts, jpeg_errors, queue_drops;
    uint32_t audio_blocks, audio_rms, audio_crc, audio_samples, retunes;
    float packets_per_s, loss_pct, fps, rssi_dbm;
    uint32_t programme_id; /* zero and empty when not signalled */
    char title[64];
} tv_lab_stats_t;
typedef struct {
    const uint16_t *pixels; /* Native-endian RGB565. Stride is width. */
    uint16_t width, height;
    uint32_t serial;
} tv_lab_frame_t;

/* Control from one task. Zero frequency selects the nominal band centre. */
esp_err_t tv_lab_start(tv_lab_band_t band, uint32_t freq_hz);
esp_err_t tv_lab_stop(void);
/* After tv_lab_stop: give the picture buffers back (false: still in use, kept). */
bool tv_lab_release(void);
esp_err_t tv_lab_retune(tv_lab_band_t band, uint32_t freq_hz);
void tv_lab_stats(tv_lab_stats_t *out);
/* The receive task is up (the firmware's; answers before the app loads). */
bool ls_tv_running(void);
/* Release each successful acquisition once, preferably within a frame. */
bool tv_lab_frame_acquire(tv_lab_frame_t *out);
void tv_lab_frame_release(tv_lab_frame_t *frame);

/* Screen extras (asked for by the LAKE TV screen). TV_LAB_UI_EXTRAS says
   they are here; the screen still builds without them. */
#define TV_LAB_UI_EXTRAS 1
#define TV_LAB_TAPE_ROWS 16
#define TV_LAB_TAPE_FRAGS 48
enum { TV_FRAG_NONE = 0, TV_FRAG_GOT = 1, TV_FRAG_FIXED = 2, TV_FRAG_LOST = 3 };
typedef struct {
    uint8_t rows;                                       /* rows filled, 0..16 */
    uint8_t frags[TV_LAB_TAPE_ROWS];                    /* fragments in each row */
    uint8_t mark[TV_LAB_TAPE_ROWS][TV_LAB_TAPE_FRAGS];  /* [0] is the newest picture */
    uint32_t serial;                                    /* changes with each new row */
} tv_lab_tape_t;
/* The newest pictures as they arrived: one row per picture (both halves),
   one mark per data fragment, binned to 48 if there are more. */
void tv_lab_tape(tv_lab_tape_t *out);
uint32_t tv_lab_fixed_frames(void);  /* complete pictures that needed parity, part of full_frames */
uint32_t tv_lab_tune_ms(void);       /* start or retune to first full picture, 0 until then */
/* The channel with no station heard on it: its level over the last short
   look, and the packets that came in broken before it. False where the
   receiver cannot say. */
#define TV_LAB_HAS_AIR 1
typedef struct {
    int16_t lo_dbm, hi_dbm, mean_dbm;
    uint32_t broken;
    uint32_t serial;          /* a new one a look; 0 none yet */
} tv_lab_air_t;
bool tv_lab_air(tv_lab_air_t *out);
/* Every packet since the receiver started, by what it carried. */
#define TV_LAB_HAS_SORTS 1
enum { TV_SORT_PICTURE, TV_SORT_SOUND, TV_SORT_OTHER, TV_SORT_GUIDE, TV_SORT_REPAIR, TV_SORTS };
void tv_lab_sorts(uint32_t out[TV_SORTS]);
void tv_lab_mute(bool on);           /* TV sound only */

/* Channels: one station, several channels on one carrier. */
#define TV_LAB_MAX_CHANNELS 16
typedef enum { TV_KIND_VIDEO = 0, TV_KIND_RADIO = 1, TV_KIND_TEXT = 2 } tv_lab_kind_t;
typedef struct { uint8_t number; tv_lab_kind_t kind; char name[16]; char now[48]; char next[48];
                 uint32_t now_elapsed_s, now_length_s, next_in_s; uint8_t share_pct; } tv_lab_channel_t;
int tv_lab_lineup(tv_lab_channel_t *out, int max);      /* from the service table, 0 before heard */
esp_err_t tv_lab_channel(uint8_t number);                /* choose; 0 = first in the lineup */
uint8_t tv_lab_channel_now(void);
typedef struct { uint32_t freq_hz; float rssi_dbm; char station[16]; uint8_t channels; } tv_lab_found_t;
esp_err_t tv_lab_scan_start(void);
bool tv_lab_scan_busy(uint32_t *freq_hz, int *done, int *total);
int tv_lab_scan_found(tv_lab_found_t *out, int max);
void tv_lab_levels(uint8_t *out, int n);                 /* newest last, 0..255, one per 50 ms */

/* LAKETEXT pages. */
#define TV_LAB_TEXT_COLS 48
#define TV_LAB_TEXT_ROWS 22
typedef struct { uint16_t page; uint32_t serial; char ch[TV_LAB_TEXT_ROWS][TV_LAB_TEXT_COLS];
                 uint8_t hue[TV_LAB_TEXT_ROWS][TV_LAB_TEXT_COLS]; } tv_lab_text_t;
bool tv_lab_text(uint16_t page, tv_lab_text_t *out);    /* false until heard */
int tv_lab_text_index(uint16_t *pages, int max);         /* pages heard, ascending */

/* Receiver knobs; the screen saves them. */
#define TV_LAB_HAS_CONFIG 1
typedef struct {
    bool search_on_loss;        /* look on the other band after lock is lost */
    uint16_t lock_timeout_ms;   /* no packets this long = lost (default 1600) */
    bool use_parity;            /* XOR rebuild on/off, for comparison */
    uint8_t conceal;            /* 0 hold last whole picture, 1 hold last good tiles, 2 show damage */
    uint16_t jitter_ms;         /* pacing buffer, 0 = show on arrival */
    bool mute_on_loss;          /* silence instead of the last block repeating */
    uint8_t volume;             /* 0..100, TV sound only */
    bool half_res;              /* decode 288x160 to save power */
} tv_lab_config_t;
void tv_lab_config_get(tv_lab_config_t *out);
esp_err_t tv_lab_config_set(const tv_lab_config_t *in);

/* Save what is on screen; record and play back the chosen channel. */
#define TV_LAB_HAS_SNAP 1
esp_err_t tv_lab_snap(char *path, size_t n);
#define TV_LAB_HAS_RECORD 1
esp_err_t tv_lab_record(bool on);
bool tv_lab_recording(void);
esp_err_t tv_lab_play(const char *path);
bool tv_lab_playing(void);
#ifdef __cplusplus
}
#endif
