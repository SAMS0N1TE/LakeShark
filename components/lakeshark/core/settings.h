#ifndef SETTINGS_H
#define SETTINGS_H

#include <stdint.h>
#include <stdbool.h>
#include "app_registry.h"
#include "p25_cqpsk_controls.h"

#ifdef __cplusplus
extern "C" {
#endif

#define MAX_FAVOURITES 8

bool     settings_init(void);
/* RAM-only watch preferences, versioned/validated, deferred NVS writes. */
uint32_t settings_get_drone_watch(void);
bool settings_set_drone_watch(uint32_t value);
/* FM VFO step in Hz; zero follows the current mode. RAM read, deferred write. */
/* Version 1 P25 raster; zero selects the 12.5 kHz default. */
uint32_t settings_get_p25_step(void);
void settings_set_p25_step(uint32_t hz);
uint32_t settings_get_fm_step(void);
void settings_set_fm_step(uint32_t hz);
uint32_t settings_get_fm_mode(void);   /* UINT32_MAX until a mode is saved */
void settings_set_fm_mode(uint32_t mode);

uint32_t settings_get_freq(const app_t *a);
void     settings_set_freq(const app_t *a, uint32_t hz);

uint32_t settings_get_freq_mode(const app_t *a, int mode, uint32_t deflt);
void     settings_set_freq_mode(const app_t *a, int mode, uint32_t hz);
int      settings_get_gain(const app_t *a);
void     settings_set_gain(const app_t *a, int tenths);

int      settings_fav_count(const app_t *a);
uint32_t settings_fav_get(const app_t *a, int slot);
void     settings_fav_set(const app_t *a, int slot, uint32_t hz);
void     settings_fav_clear(const app_t *a, int slot);

bool settings_get_home(float *lat, float *lon);
/* RAM-only read; setters report acceptance by the deferred write queue. */
bool settings_set_home(float lat, float lon);
bool settings_clear_home(void);
/* Where the GPS last had a fix, packed like HOME. COMPASS takes declination
   from it indoors; same RAM read and deferred write as HOME. */
bool settings_get_last_fix(float *lat, float *lon);
/* COMPASS FIND's correction for one radio and method (0 peak, 1 null),
   degrees taken off each estimate, from a beacon calibration. False when
   there is none. NAN clears it. */
bool settings_get_df_offset(int source, int method, float *degrees);
void settings_set_df_offset(int source, int method, float degrees);
/* FIND's learnt pattern for a radio (ls_df_fit.h): 36 half-dB steps and how
   many circles made it. circles 0 forgets it. */
bool settings_get_df_pattern(int source, int8_t pattern[36], uint16_t *circles);
void settings_set_df_pattern(int source, const int8_t pattern[36], uint16_t circles);
/* COMPASS FIND's settings, each a small number (an index into the screen's
   own table of values); `fallback` when none is stored. */
int  settings_get_df_option(int id, int fallback);
void settings_set_df_option(int id, int value);
/* The channels a FIND slot scans, in Hz; returns how many are stored. */
int  settings_get_df_channels(int slot, uint32_t *hz, int max);
void settings_set_df_channels(int slot, const uint32_t *hz, int n);
bool settings_set_last_fix(float lat, float lon);
/* The radio each job runs on (radio_choice.h): -1 when none is saved. All
   sixteen jobs share one key; the getter reads RAM, the setter queues the
   write only when the value changed. */
int  settings_get_radio_choice(int job);
bool settings_set_radio_choice(int job, int radio);
/* The SDR front ends (radio_frontend.h owns both layouts): one word of
   settings, and the RTL-SDR reference corrections by dongle. Read from RAM
   loaded at boot, so safe from any task; a write is queued only on change. */
uint32_t settings_get_rffe(void);
bool     settings_set_rffe(uint32_t packed);
uint64_t settings_get_rtl_ppm_table(void);
bool     settings_set_rtl_ppm_table(uint64_t packed);

int  settings_get_brightness(void);
void settings_set_brightness(int pct);

bool settings_get_autodim(void);
void settings_set_autodim(bool en);
int  settings_get_autodim_timeout(void);
void settings_set_autodim_timeout(int seconds);
int  settings_get_screen_off(void);
void settings_set_screen_off(int seconds);
/* The screensaver (ls_saver.c): the chosen app as a hash of its id, 0 for
   none, and the idle seconds on HOME before it opens. */
uint32_t settings_get_saver(void);
void     settings_set_saver(uint32_t id_hash);
int      settings_get_saver_after(void);
void     settings_set_saver_after(int seconds);
/* SETTINGS > SCROLL (ls_slide_ui.c packs it); 0 is as shipped. */
uint32_t settings_get_swipe(void);
void     settings_set_swipe(uint32_t v);
/* The screen lock's record (ls_lock.c): one blob, so the length, salt and
   hash can never be half written. set writes it through to flash before it
   returns and says whether it stuck. */
bool settings_get_lock(uint32_t *cfg, uint32_t *salt, uint64_t *hash);
bool settings_set_lock(uint32_t cfg, uint32_t salt, uint64_t hash);
/* Wrong PINs since the last right one, kept over a reboot. Written through. */
uint32_t settings_get_lock_fails(void);
bool settings_set_lock_fails(uint32_t n);

/* LAKE TV (LS_HAS_LAKE_TV builds): packed options and a manual frequency
   (0 = band centre). */
bool settings_get_tv(uint32_t *a, uint32_t *b, uint32_t *freq_hz);
void settings_set_tv(uint32_t a, uint32_t b, uint32_t freq_hz);

/* SETTINGS > POWER: the mode and what WATCH keeps running (ls_power.h). */
int  settings_get_power_mode(void);
void settings_set_power_mode(int mode);
int  settings_get_power_keep(void);
void settings_set_power_keep(int keep);

/* The desktop shell: its theme (-1 none saved) and wallpaper id, through
   the write queue so the UI task never writes flash itself. */
int  settings_get_desk_theme(void);
void settings_set_desk_theme(int theme);
uint32_t settings_get_desk_wallpaper(void);
void settings_set_desk_wallpaper(uint32_t id);
/* The desktop's other choices as numbered words (effects, colours, icon
   places); 0 until set. The desk owns what each slot means. */
#define SETTINGS_DESK_WORDS 24
uint32_t settings_get_desk_word(int slot);
void settings_set_desk_word(int slot, uint32_t v);
/* FREQS: band, sort, NEAR and the bank in view, packed by the screen
   (scr_freqs.c owns the layout); 0 until set. */
uint32_t settings_get_freqs_view(void);
void settings_set_freqs_view(uint32_t v);

bool settings_get_audio_mute(void);
void settings_set_audio_mute(bool muted);
int  settings_get_volume(void);
void settings_set_volume(int pct);

/* Notification sound indices are stable in schema 8; cached reads, queued writes. */
typedef enum {
    SETTINGS_NOTIFY_ALERT, SETTINGS_NOTIFY_RADIOKEY, SETTINGS_NOTIFY_ROGER,
    SETTINGS_NOTIFY_CHIRP, SETTINGS_NOTIFY_OFF, SETTINGS_NOTIFY_COUNT
} settings_notification_sound_t;
int settings_get_notification_sound(void);
bool settings_set_notification_sound(int index);
/* Static display names, count and current index for a future Settings row. */
const char *const *settings_notification_sound_names(int *count, int *current);
bool settings_cycle_notification_sound(void);
int settings_notification_sound_from_name(const char *name);

int  settings_get_boot_sound(void);
void settings_set_boot_sound(int mode);

/**/
bool settings_get_usb_autoreboot(void);
void settings_set_usb_autoreboot(bool en);

/* Which antenna the SKY13453 is pointing at, across reboots. */

bool settings_get_antenna_external(void);
/* Explicitly remembered attachment confirmation; warning enabled when unset. */
bool settings_get_antenna_remember(void);
void settings_set_antenna_remember(bool remember);
void settings_set_antenna_external(bool external);
/* Whether MMCX1 also transmits. True (the default): a transmit goes out the
   antenna selected. False is RX ONLY: MMCX1 receives and a transmit goes out
   the internal antenna. */
bool settings_get_antenna_mmcx_tx(void);
void settings_set_antenna_mmcx_tx(bool tx);
/* Same value, readable before settings_init(). */
bool settings_peek_antenna_external(void);
/* P25 on the LR2021: its receive gain, 0 the chip's AGC, 1..13 a fixed step. */
int  settings_get_p25_lr_gain(void);
/* Retired mode preference: reads always return IQ, false writes are rejected.
 * Compatibility calls never access NVS. */
bool settings_get_p25_lr_iq(void);
bool settings_set_p25_lr_iq(bool enabled);
bool settings_get_lr_tcxo(void);
bool settings_set_lr_tcxo(bool tcxo);
bool settings_get_lr_dcdc(void);
bool settings_set_lr_dcdc(bool dcdc);
/* LR FRONT END > WIDE I/Q: the LR2021's 576k route, LO 144 kHz below the
   channel, for every app on the shared LR session (FM family, REC, the
   waterfall, the pager lab, P25 when it follows). Default off. Applied to
   the session at settings_init and by the setter. */
bool settings_get_lr_wide(void);
bool settings_set_lr_wide(bool on);
/* The waterfall's LR view with WIDE I/Q on: the whole 576k span instead of
   the 125k channel. Default off. */
bool settings_get_lr_span(void);
bool settings_set_lr_span(bool on);
/* LR FRONT END > ON-CHIP: the LR2021 takes 1 MHz and picks the channel out
   itself (lr_wf_set_wide_chip) for every app on the shared LR session, P25
   included when it follows. Default on; saved. */
bool settings_get_lr_chip(void);
bool settings_set_lr_chip(bool on);
/* LR2021 I/Q sessions on the 16 MHz bus clock instead of 26.67 MHz. The
   driver sets it by itself when fast sessions keep being refused (a keyboard
   on the T-Display's 2x8 header lengthens the radio's bus); saved. */
/* The LR2021 I/Q bus clock saved by the driver's fallback or 'lora lrspi';
   0 when never saved. */
uint32_t settings_get_lr_spi_hz(void);
bool settings_set_lr_spi_hz(uint32_t hz);
/* LR20xx reference frequency correction in parts per billion: the measured
   error of the module's 32 MHz reference, positive when it runs fast. Every
   frequency the driver programs is scaled by 1 / (1 + ppb * 1e-9), so receive
   and transmit both land on the nominal frequency. 0 (no correction) until
   one is saved; LS_LR_FCORR_MAX_PPB either way. Matters for modules with a
   bare crystal (Waveshare Core2021) on narrow LoRa (62.5 kHz MeshCore EU). */
#define LS_LR_FCORR_MAX_PPB 100000
int32_t settings_get_lr_fcorr_ppb(void);
bool settings_set_lr_fcorr_ppb(int32_t ppb);
/* Where the LoRa radio is wired (ls_lora_port.c packs it): false when
   nothing was ever saved. */
bool settings_get_lora_port(uint64_t *a, uint64_t *b);
bool settings_set_lora_port(uint64_t a, uint64_t b);
void settings_set_p25_lr_gain(int step);

bool settings_get_alert_ring(void);
void settings_set_alert_ring(bool en);
bool settings_get_alert_vibe(void);
/* The board's master vibration switch (ls_haptic_set_enabled): on unless
   turned off, and kept across a restart. */
bool settings_get_haptics(void);
void settings_set_haptics(bool on);

/* Sub-GHz scan preferences. Every one of these is something an operator
   changes while using the thing, so every one of them survives a reboot -
   a setting that resets is a setting you have to find and fix again each
   time, which is worse than not offering it. */
int  settings_get_subghz_gate_db(void);      /* detection threshold, dB    */
void settings_set_subghz_gate_db(int db);
int  settings_get_subghz_on_hit(void);       /* rec_scan_on_hit_t          */
void settings_set_subghz_on_hit(int mode);
int  settings_get_compass_options(void);     /* COMPASS: 1 simple, 2 magnetic */
void settings_set_compass_options(int options);
/* Waterfall preferences packed by the widget; missing uses fallback. */
uint32_t settings_get_waterfall(uint32_t fallback);
void settings_set_waterfall(uint32_t value);
/* What each radio's waterfall was last pointed at, packed by ls_wf_source.c;
   0 when never set. Read from flash once at start, written by the queue. */
#define SETTINGS_WF_VIEWS 10
uint64_t settings_get_wf_view(int slot);
void settings_set_wf_view(int slot, uint64_t value);
/* FM's HF settings as fm_hf_pack() words them (fm_hf.h, versioned and
   checked by fm_hf_unpack); `fallback` when none was saved. */
uint32_t settings_get_fm_hf(uint32_t fallback);
void settings_set_fm_hf(uint32_t packed);
/* The receiver's per-mode filter widths and tuning steps as fm_hf_pack_rx()
   words them (checked by fm_hf_unpack_rx); `fallback` when none was saved. */
uint64_t settings_get_fm_rx(uint64_t fallback);
void settings_set_fm_rx(uint64_t packed);
/* A receiver memory's two words (fm_memory.c packs them); 0 when empty. */
uint64_t settings_get_fm_memory(int slot, int word);
void settings_set_fm_memory(int slot, int word, uint64_t packed);
/* FM broadcast/listening options as fm_bcast.c packs them; `fallback`
   when none was saved. */
uint32_t settings_get_fm_bcast(uint32_t fallback);
void settings_set_fm_bcast(uint32_t value);
uint32_t settings_get_map_layers(uint32_t fallback);  /* MAP overlay layer bits */
/* The view MAP was left at; none once a new home is saved, so that MAP then
   opens at the home. */
bool settings_get_map_view(double *lat, double *lon, int *zoom);
void settings_set_map_view(double lat, double lon, int zoom);
void settings_set_map_layers(uint32_t layers);
/* The ADS-B mini map's FOLLOW mode, 0 to 15 as the screen numbers it, or -1
   when none has been chosen. Read once, at ADS-B's registration. */
int  settings_get_adsb_follow(void);
void settings_set_adsb_follow(int mode);
int  settings_get_subghz_style(void);        /* spectrum grain             */
void settings_set_subghz_style(int style);
bool settings_get_subghz_lr_fsk(void);       /* LR2021 WATCH: FSK, not OOK */
void settings_set_subghz_lr_fsk(bool fsk);
bool settings_get_subghz_lr_raw(void);       /* LR2021 FSK: raw, not packet */
void settings_set_subghz_lr_raw(bool raw);
int  settings_get_subghz_expert(void);       /* SUB-GHZ SETTINGS, packed   */
void settings_set_subghz_expert(int packed);
/* SUB-GHZ SETTINGS > TX limits: true lifts the software transmit limits at
   run time (ls_tx_unlock.h). Loaded into ls_tx_unlock_runtime at init. */
bool settings_get_tx_unlocked(void);
void settings_set_tx_unlocked(bool on);
int  settings_get_subghz_colour(void);       /* spectrum palette           */
void settings_set_subghz_colour(int colour);
/* The FSK receive parameters, which are the ones that take real effort to
   work out and so are the ones it would be most annoying to lose. */
void settings_get_subghz_fsk(uint32_t *bitrate, uint32_t *deviation_hz,
                             uint32_t *sync_word, int *preamble_bits,
                             int *bandwidth_khz);
void settings_set_subghz_fsk(uint32_t bitrate, uint32_t deviation_hz,
                             uint32_t sync_word, int preamble_bits,
                             int bandwidth_khz);
void settings_set_alert_vibe(bool en);

/* REC's own configuration, kept across a reboot (LS-1243). Stored as
   rec_<name>; a missing key reads as the caller's default. */
uint32_t settings_get_rec(const char *name, uint32_t deflt);
/* The same read before settings_init, for boot code that runs ahead of it. */
uint32_t settings_peek_rec(const char *name, uint32_t deflt);
void     settings_set_rec(const char *name, uint32_t value);
/* WARDRIVE's UNITS ("wd_units"), cached: 0 metric, 1 miles/mph, 2 not chosen.
   ls_units_imperial() (ls_tz.h) adds the guess from where the board is. */
uint32_t settings_units_rec(void);

/* Turn the screen to match the way the board is being held.

   Defaults ON, because a handheld that has to be told which way up it is
   through a key on a DETACHABLE keyboard is the thing this replaces. Off is
   one tap for anybody reading in bed. */
bool settings_get_auto_rotate(void);
void settings_set_auto_rotate(bool enabled);

/* Which radios start at boot. BLE scans continuously once it is up, so a
   board with no control head attached pays for it all day. Both default on,
   which is what every existing unit already does. */
bool settings_get_ble_at_boot(void);
/* Same value, readable before settings_init(). */
bool settings_peek_ble_at_boot(void);
void settings_set_ble_at_boot(bool enabled);
bool settings_get_wifi_at_boot(void);
/* Same value, readable before settings_init(). */
bool settings_peek_wifi_at_boot(void);
void settings_set_wifi_at_boot(bool enabled);

/* Settings > DEVICE > Check for updates: true is Daily (the default), false is
   Off, which means no background network traffic for updates at all. */
bool settings_get_update_check(void);
void settings_set_update_check(bool daily);

/* Settings > GPS: the receiver runs from boot (the default) or only when an
   app asks. Settings > Auto data: packs for where the board is are fetched by
   themselves on Wi-Fi (the default) or only from GET DATA FOR HERE. */
bool settings_get_gps_on(void);
/* Same value, readable before settings_init(): the expander sets the GPS
   wake pin long before that. */
bool settings_peek_gps_on(void);
void settings_set_gps_on(bool on);
bool settings_get_auto_data(void);
void settings_set_auto_data(bool on);

/* MUSIC EQ and pre-amp (one packed word; see ls_music_backend.c). */
bool settings_get_music_eq(uint64_t *packed);
bool settings_set_music_eq(uint64_t packed);

/* Settings > DEVICE > Language: 0 English (the default), 1 Ukrainian; see
   ls_i18n.h. RAM after settings_init, so the UI may read it any time. */
int settings_get_ui_lang(void);
void settings_set_ui_lang(int lang);

/* Settings > SYSTEM > Time zone (an index into ls_tz's list, 0 AUTO, the
   default) and Clock (12 h, the default, or 24 h). RAM after settings_init. */
int  settings_get_tz_zone(void);
void settings_set_tz_zone(int zone);
bool settings_get_clock_24h(void);
void settings_set_clock_24h(bool on);

/**/
bool settings_get_nav_autohide(void);
void settings_set_nav_autohide(bool enabled);
int settings_get_theme(void);
void settings_set_theme(int theme);

bool settings_get_daylight(void);
/* Whether the keyboard backlight dims along with the screen. */
bool settings_get_keyboard_dim(void);
void settings_set_keyboard_dim(bool on);
bool settings_get_keyboard_light(void);
void settings_set_keyboard_light(bool on);
void settings_set_daylight(bool on);

/* HOME widget IDs are defined in home_widget_pref.h. Getter is RAM-only;
 * false means selection was not accepted by the deferred persistence path. */
int  settings_get_home_widget(void);
bool settings_set_home_widget(int widget);

/**/
int  settings_get_scan_zone(void);
uint8_t settings_get_scan_options(void);
bool settings_set_scan_options(uint8_t options);
void settings_set_scan_zone(int zone);
/* The scan's Hang time, Open at and Priority look, which reset at every boot
   while Zone and the list switches beside them were kept. False when never
   saved; values are as scan_engine_set_* take them. */
bool settings_get_scan_tuning(int *hang_ms, int *thresh_pct, int *pri_ms);
void settings_set_scan_tuning(int hang_ms, int thresh_pct, int pri_ms);

int  settings_get_p25_demod(void);
void settings_set_p25_demod(int mode_idx);

/* P25 traffic/encryption controls. Setters report whether the value
 * reached the safe settings path, allowing CONFIG to make a full/absent write
 * queue visible instead of silently claiming persistence. */
bool     settings_get_p25_auto_follow(void);
bool     settings_set_p25_auto_follow(bool enabled);
bool     settings_get_p25_skip_encrypted(void);
bool     settings_set_p25_skip_encrypted(bool enabled);

/* DMR Basic Privacy key, 0..255; 0 is off. */
uint8_t  settings_get_dmr_bp_key(void);
bool     settings_set_dmr_bp_key(uint8_t key);
/* The DMR page's VOICE switch and its "play encrypted" option. Both off until
   switched on, then kept across restarts. */
bool     settings_get_dmr_voice(void);
bool     settings_set_dmr_voice(bool on);
bool     settings_get_dmr_hear_encrypted(void);
bool     settings_set_dmr_hear_encrypted(bool on);
/* Phase II grant following: off until switched on, then kept across restarts. */
bool     settings_get_p25_phase2_follow(void);
bool     settings_set_p25_phase2_follow(bool enabled);
uint32_t settings_get_p25_encrypted_skip_ms(void);
bool     settings_set_p25_encrypted_skip_ms(uint32_t ms);
/* Measured on one busy system: the next over comes at 250-500 ms (re-key)
 * or 1-1.5 s (reply); 1.5 s catches both. */
#define P25_FOLLOW_LINGER_DEFAULT_MS 1500u
#define P25_FOLLOW_LINGER_MAX_MS     5000u
uint32_t settings_get_p25_linger_ms(void);
bool     settings_set_p25_linger_ms(uint32_t ms);
void     settings_get_p25_cqpsk(p25_cqpsk_config_t *config);
bool     settings_set_p25_cqpsk(const p25_cqpsk_config_t *config);

/**/
void settings_reset_app(const app_t *a);

int  settings_speech_voice_get(void);
void settings_speech_voice_set(int voice);
/* The chosen voice pack's id, at most 16 characters; empty: a built-in voice. */
void settings_speech_pack_get(char *id, size_t n);
void settings_speech_pack_set(const char *id);
bool settings_speech_clear_get(void);
uint32_t settings_speech_alerts_get(void);
void settings_speech_alerts_set(uint32_t bits);
void settings_speech_clear_set(bool on);
bool settings_get_callouts(uint32_t *packed);
void settings_set_callouts(uint32_t packed);
/* The HackRF's reference error in ppm: positive when its clock runs fast
   and it hears everything that much low. Read it from a task whose stack
   is in internal RAM. */
int settings_hackrf_tx_vga_get(void);
bool settings_hackrf_tx_amp_get(void);
void settings_hackrf_tx_limits_set(unsigned vga, bool amp);
int  settings_hackrf_ppm_get(void);
void settings_hackrf_ppm_set(int ppm);
int  settings_speech_volume_get(void);
void settings_speech_volume_set(int pct);

int  settings_eq_preset_get(void);
void settings_eq_preset_set(int v);
int  settings_eq_hp_get(void);
void settings_eq_hp_set(int v);
int  settings_eq_bass_get(void);
void settings_eq_bass_set(int v);
int  settings_eq_treb_get(void);
void settings_eq_treb_set(int v);
int  settings_eq_punch_get(void);
void settings_eq_punch_set(int v);
int  settings_eq_loud_get(void);
void settings_eq_loud_set(int v);

/* PAGER RECON start preferences. Reads are RAM-only; writes use the safe
   deferred NVS path. Method: 0 native stream, 1 packet, 2 sign stream, 3 raw IQ. */
typedef struct {
    uint32_t hz;
    uint8_t plan, dwell, method;
    int8_t probe;
} settings_pagers_t;
void settings_get_pagers(settings_pagers_t *out);
bool settings_set_pagers(const settings_pagers_t *cfg);

void settings_write_stats(uint32_t *done, uint32_t *dropped, uint32_t *commits);

/* Settings hold (console `nvhold on|off`): while on, nothing is saved - every
   settings write is dropped as if it had been made, and the mode and volume
   the board boots with stay what they were. RAM only; a reset ends it. For a
   remote controller that switches modes and frequencies all day. */
void settings_hold_set(bool on);
bool settings_held(void);
uint32_t settings_hold_dropped(void);

#ifdef __cplusplus
}
#endif

#endif
