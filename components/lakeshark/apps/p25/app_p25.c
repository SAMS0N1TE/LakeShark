#include "rx_gain.h"
#pragma weak rx_lr_bind
#include "ls_static_task.h"
#include "../../core/ls_mem_plain.h"
#include "call_archive.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <math.h>
#include <stdatomic.h>
#include "p25_tg_observed_frame.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "esp_memory_utils.h"
#include "esp_attr.h"
#include "esp_timer.h"
#include "esp_task_wdt.h"
#include "esp_attr.h"
#include "ls_cpu_busy.h"

#include "app_registry.h"
#include "event_bus.h"
#include "settings.h"
#include "audio_out.h"
#include "p25_net_voice.h"
#include "tone.h"
#include "iq_app_control.h"
#include "radio_endpoint.h"
#include "radio_choice.h"
#include "radio_decode_worker.h"

#include "p25_state.h"
#include "scanner.h"
#include "scan_engine.h"
#include "p25_iq_capture.h"
#include "scan_ctrl.h"
#include "diag.h"
#include "p25_qual.h"
#include "p25_demod_control.h"
#include "../dmr/dmr_app.h"
#include "../dmr/dmr_voice.h"
#include "../dmr/dmr_watch.h"
#include "../nxdn/nxdn_app.h"
#include "grant_follower.h"
#include "ls_det_signal.h"
#pragma weak ls_seen_signal
#include "p25_receive.h"
#include "p25_tsbk.h"
#include "p25_controls.h"
#include "p25_program.h"
#include "p25_spectrum.h"
#include "p25_health.h"
#include "p25_tune_policy.h"
#include "p25_entry_settings.h"
#include "p25_p2_runtime.h"
#include "p25_p2_runtime_status.h"
#include "p25_p2_follow.h"
#include "p25_voice_hold.h"
#include "p25_sync_confirm.h"
#include "p25_symbol_synth.h"
#include "p25_split.h"
#include "ls_lora.h"
#include "ls_lora_lr20xx.h"
#include "p25_lr_iq.h"
#include "rtl-sdr.h"
#include "ls_decoded.h"
void ls_chandb_board_p25(uint32_t hz, int nac, int wacn, int sysid, int rfss, int site) __attribute__((weak));
#include "ls_tmach_ring.h"
#include "ls_cold.h"
#include "ls_textpack.h"
#if CONFIG_LS_LRB
#include "lrb.h"
#endif

p25_state_t       P25 = {0};
EXT_RAM_BSS_ATTR scan_state_t SCAN;   /* 2.2 KB of channel lists: PSRAM, zeroed at boot */
uint32_t          s_tune_freq_hz = 155000000UL;
dsp_state_t       s_dsp;
dsd_opts          s_dsd_opts;
/**/
EXT_RAM_BSS_ATTR dsd_state s_dsd_state;
EXT_RAM_BSS_ATTR dsd_sample_ring_t s_ring;

int autoscan_bch_ok_flag = 0;
int dsd_bch_fail_counter = 0;
volatile float    p25_rx_power   = 0.0f;
volatile bool     p25_agc_on     = false;

#define P25_STRONG_SIGNAL_GAIN 280

static const char *TAG = "p25";

static volatile bool s_app_active  = false;
static volatile bool s_rx_running  = false;
static volatile bool s_dsd_running = false;
typedef enum {
    P25_DSD_START_IDLE = 0,
    P25_DSD_START_PENDING,
    P25_DSD_START_READY,
    P25_DSD_START_FAILED,
} p25_dsd_start_t;
static atomic_int s_dsd_start = ATOMIC_VAR_INIT(P25_DSD_START_IDLE);
static uint8_t      *s_iq_buf      = NULL;
static ls_radio_session_t *s_session;
static bool s_radio_is_rtl;
static ls_iq_control_t s_radio_control;
static p25_cqpsk_control_t s_cqpsk_control;
static uint32_t s_radio_freq_hz;
static uint32_t s_radio_sample_rate_hz;
static uint32_t s_radio_bandwidth_hz;
static p25_demod_control_t s_demod_control;
static p25_grant_follower_t s_grant_follower;
static EXT_RAM_BSS_ATTR p25_split_t s_split;
static atomic_bool s_split_active, s_split_available;
static atomic_bool s_split_voice_idle;
static bool s_split_iq_stopped;
static atomic_int s_split_override = ATOMIC_VAR_INIT(-1);
static int s_split_selection = -1;
static atomic_uint s_split_control_hz;
static EXT_RAM_BSS_ATTR uint8_t s_split_queue[8192];
static EXT_RAM_BSS_ATTR uint8_t s_split_stage[512];
static size_t s_split_head, s_split_n;
static unsigned s_split_drops;
static portMUX_TYPE s_split_lock = portMUX_INITIALIZER_UNLOCKED;
static void p25_split_owner_service(void);
static void p25_split_radio_service(void);
static void p25_split_radio_stop(void);

LS_COLD void p25_set_split(bool enabled)
{
    atomic_store(&s_split_override, enabled ? 1 : 0);
    p25_owner_wake();
}

static bool p25_split_wanted(void)
{
    int override = atomic_load(&s_split_override);
    return override < 0 ? ls_rsel_receiver_choice(LS_RSEL_P25) == LS_RSEL_P25_SPLIT
                        : override != 0;
}
/* Phase II following. Owned: the follower enabled Phase II and will disable
 * it; manual Phase II is left alone. Runs on the decode task. */
static p25_p2_follow_t s_p2_follow;
static bool s_p2_owned;
static uint32_t s_p2_follow_generation;
static uint32_t s_p2_follow_audio;
static atomic_uint s_decode_tune_generation;
static portMUX_TYPE s_acquisition_lock = portMUX_INITIALIZER_UNLOCKED;
static p25_acquisition_status_t s_acquisition_status;

static TaskHandle_t s_owner_task;
static TaskHandle_t s_setup_task;
static p25_owner_queue_t s_owner_queue;
static atomic_uint s_retuned_hz;
static atomic_bool s_owner_wake;
static bool s_owner_interrupted;
static void owner_retuned(uint32_t f);
static void p25_grant_publish_ui(void);
static portMUX_TYPE s_owner_lock = portMUX_INITIALIZER_UNLOCKED;

bool p25_owner_current(void)
{
    TaskHandle_t task = xTaskGetCurrentTaskHandle();
    return task == s_setup_task || task == s_owner_task;
}
bool p25_owner_active(void) { return s_app_active; }
void p25_owner_wake(void)
{
    atomic_store_explicit(&s_owner_wake, true, memory_order_release);
}
bool p25_owner_post(p25_owner_fn fn, uint32_t arg)
{
    portENTER_CRITICAL(&s_owner_lock);
    bool ok = p25_owner_queue_push(&s_owner_queue, fn, arg);
    if (ok) p25_owner_wake();
    portEXIT_CRITICAL(&s_owner_lock);
    return ok;
}
static void p25_owner_service(void)
{
    atomic_store_explicit(&s_owner_wake, false, memory_order_release);
    p25_owner_command_t cmd;
    for (;;) {
        portENTER_CRITICAL(&s_owner_lock);
        bool have = p25_owner_queue_pop(&s_owner_queue, &cmd);
        portEXIT_CRITICAL(&s_owner_lock);
        if (!have) break;
        cmd.fn(cmd.arg);
    }
    p25_program_service_now();
    uint32_t f = atomic_exchange_explicit(&s_retuned_hz, 0, memory_order_acq_rel);
    if (f) owner_retuned(f);
    p25_grant_publish_ui();
}

void p25_get_acquisition_status(p25_acquisition_status_t *out)
{
    if (!out) return;
    portENTER_CRITICAL(&s_acquisition_lock);
    *out = s_acquisition_status;
    portEXIT_CRITICAL(&s_acquisition_lock);
}

static void p25_publish_acquisition(const p25_acquisition_gate_t *gate,
                                    uint32_t tune_state)
{
    uint32_t now_ms = (uint32_t)(esp_timer_get_time() / 1000LL);
    portENTER_CRITICAL(&s_acquisition_lock);
    s_acquisition_status.gate = *gate;
    s_acquisition_status.hunt = s_dsd_state.acquisition_hunt;
    s_acquisition_status.tune_state = tune_state;
    s_acquisition_status.decoder_updated_ms = now_ms;
    portEXIT_CRITICAL(&s_acquisition_lock);
}
extern int dsp_has_signal_lock;

static volatile bool s_health_cpu_valid;
static volatile uint8_t s_health_cpu0;
static volatile uint8_t s_health_cpu1;
static volatile uint32_t s_health_internal_free;
static volatile uint32_t s_health_internal_largest;
static volatile uint32_t s_health_psram_free;
static EXT_RAM_BSS_ATTR p25_health_raw_t s_health_raw;
/* Voice decoded before the call proved clear, and what leaves it. PSRAM:
   only the decoder task touches either, and never with the cache off. */
static EXT_RAM_BSS_ATTR p25_voice_hold_t s_voice_hold;
static EXT_RAM_BSS_ATTR p25_sync_confirm_t s_sync_confirm;
static EXT_RAM_BSS_ATTR int16_t s_voice_out[P25_HOLD_MAX_SAMPLES + 2000];

static void p25_health_publish_ui(uint32_t now_ms)
{
    /* One decoder-task writer gathers the independently measured scalars and
     * decoder-owned identity into the seqlocked LCD snapshot. The raw staging
     * object is static PSRAM BSS, not a task-stack allocation. */
    p25_health_raw_t *raw = &s_health_raw;
    memset(raw, 0, sizeof(*raw));
    raw->net_generation = s_dsd_state.p25_net_generation;
    raw->rfss_generation = s_dsd_state.p25_rfss_generation;
    raw->sccb_generation = s_dsd_state.p25_sccb_generation;
    raw->neighbor_generation = s_dsd_state.p25_neighbor_generation;
    raw->net_valid = s_dsd_state.p25_net_valid != 0;
    raw->rfss_valid = s_dsd_state.p25_rfss_valid != 0;
    raw->sccb_valid = s_dsd_state.p25_sccb_valid != 0;
    raw->wacn = s_dsd_state.p25_tsbk_wacn;
    raw->sysid = s_dsd_state.p25_tsbk_sysid;
    raw->rfss_sysid = s_dsd_state.p25_rfss_sysid;
    raw->rfss = s_dsd_state.p25_rfss_id;
    raw->site = s_dsd_state.p25_rfss_site_id;
    raw->control_channel = s_dsd_state.p25_rfss_ch_t;
    raw->control_hz = P25.control_hz;
    raw->sccb_rfss = s_dsd_state.p25_sccb_rfss_id;
    raw->sccb_site = s_dsd_state.p25_sccb_site_id;
    raw->sccb_channel_1 = s_dsd_state.p25_sccb_ch1;
    raw->sccb_channel_2 = s_dsd_state.p25_sccb_ch2;
    raw->neighbor_count = s_dsd_state.p25_neighbor_count;
    size_t ni = 0;
    for (size_t i = 0; i < P25_NEIGHBOR_TABLE_SIZE &&
                       ni < P25_HEALTH_NEIGHBOR_MAX; ++i) {
        const p25_neighbor_entry_t *src = &s_dsd_state.p25_neighbors[i];
        if (!src->valid) continue;
        raw->neighbors[ni].rfss = src->rfss_id;
        raw->neighbors[ni].site = src->site_id;
        raw->neighbors[ni].sysid = src->sysid;
        raw->neighbors[ni].channel = src->channel;
        raw->neighbors[ni].frequency_hz = src->freq_hz;
        ni++;
    }

    raw->nid_valid = (uint32_t)P25.dsd_bch_ok_count;
    raw->nid_invalid = (uint32_t)P25.dsd_bch_fail_count;
    raw->tsbk_valid = s_dsd_state.p25_tsbk_valid_count;
    raw->tsbk_invalid = s_dsd_state.p25_tsbk_crc_errors +
                        s_dsd_state.p25_tsbk_trellis_errors;
    raw->tsbk_vendor = s_dsd_state.p25_tsbk_vendor_count;
    raw->msg_site = s_dsd_state.p25_net_generation + s_dsd_state.p25_rfss_generation +
                    s_dsd_state.p25_sccb_generation + s_dsd_state.p25_neighbor_generation;
    raw->msg_units = s_dsd_state.p25_reg_event_count;
    raw->msg_data = s_dsd_state.p25_uu_grant_count + s_dsd_state.p25_data_grant_count +
                    s_dsd_state.p25_interconnect_grant_count;
    memcpy(raw->unhandled, s_dsd_state.p25_tsbk_unhandled,
           sizeof(raw->unhandled));

    snprintf(raw->effective_demod, sizeof(raw->effective_demod), "%s",
             p25_demod_mode_name(s_demod_control.active));
    if (s_demod_control.preference != P25_DEMOD_AUTO)
        raw->acquisition = P25_HEALTH_ACQ_MANUAL;
    else if (s_demod_control.locked)
        raw->acquisition = P25_HEALTH_ACQ_LOCKED;
    else if (s_demod_control.phase == P25_DEMOD_NO_LOCK)
        raw->acquisition = P25_HEALTH_ACQ_NO_LOCK;
    else
        raw->acquisition = P25_HEALTH_ACQ_HUNT;
    raw->c4fm_nids = s_demod_control.c4fm_nids;
    raw->c4fm_tsbks = s_demod_control.c4fm_tsbks;
    raw->cqpsk_nids = s_demod_control.cqpsk_nids;
    raw->cqpsk_tsbks = s_demod_control.cqpsk_tsbks;
    raw->reacquires = s_demod_control.reacquire_count;
    raw->timing_error_valid = s_demod_control.active == DEMOD_CQPSK;
    raw->timing_error_samples = raw->timing_error_valid
                                   ? s_dsp.g_period - (float)DSP_SPS : 0.0f;
    raw->carrier_error_valid = s_demod_control.active == DEMOD_CQPSK ||
                              s_demod_control.active == DEMOD_FSK4_TRACKING;
    raw->carrier_error_hz = P25.demod_carrier_hz;

    float level = P25.iq_level;
    if (level < 0.0f) level = 0.0f;
    if (level > 1.0f) level = 1.0f;
    raw->rf_level_permille = (uint16_t)(level * 1000.0f + 0.5f);
    raw->usb_read_errors = P25.read_errors_total;
    raw->usb_dropped_bytes = rtlsdr_stream_dropped();
    raw->ring_fill = P25.ring_fill > 0 ? (uint16_t)P25.ring_fill : 0;
    raw->ring_size = P25.ring_size > 0 ? (uint16_t)P25.ring_size : 0;
    raw->audio_drops = audio_drops_get();
    raw->audio_underruns = audio_underruns_get();
    raw->buffers_ok = P25.dsd_buffers_ok;
    raw->cpu_valid = s_health_cpu_valid;
    raw->cpu_core0_pct = s_health_cpu0;
    raw->cpu_core1_pct = s_health_cpu1;
    raw->heap_internal_free = s_health_internal_free;
    raw->heap_internal_largest = s_health_internal_largest;
    raw->heap_psram_free = s_health_psram_free;

    raw->phase2_grants = s_dsd_state.p25_phase2_grant_count;
    raw->phase2_talkgroup = s_dsd_state.p25_phase2_last_talkgroup;
    raw->phase2_frequency_hz = s_dsd_state.p25_phase2_last_frequency_hz;
    raw->phase2_slot = s_dsd_state.p25_phase2_last_slot;
    raw->phase2_slots_per_carrier =
        s_dsd_state.p25_phase2_last_slots_per_carrier;
    p25_health_publish(raw, now_ms);
}

static void p25_publish_demod(void)
{
    p25_cqpsk_config_t loops;
    bool loops_pending = false;
    p25_cqpsk_control_status(&s_cqpsk_control, NULL, &loops,
                             &loops_pending);
    P25.cqpsk_timing_gain = loops.timing_gain;
    P25.cqpsk_carrier_gain = loops.carrier_gain;
    P25.cqpsk_config_pending = loops_pending;
    P25.demod_auto = s_demod_control.preference == P25_DEMOD_AUTO;
    P25.demod_locked = s_demod_control.locked;
    P25.demod_active = (int)s_demod_control.active;
    P25.demod_c4fm_nids = s_demod_control.c4fm_nids;
    P25.demod_c4fm_tsbks = s_demod_control.c4fm_tsbks;
    P25.demod_cqpsk_nids = s_demod_control.cqpsk_nids;
    P25.demod_cqpsk_tsbks = s_demod_control.cqpsk_tsbks;
    P25.demod_reacquires = s_demod_control.reacquire_count;
    P25.demod_timing = s_demod_control.active == DEMOD_CQPSK
                           ? s_dsp.g_period : (float)DSP_SPS;
    P25.demod_carrier_hz = s_demod_control.active == DEMOD_CQPSK
        ? s_dsp.cqpsk_afc_phase_err * (float)DSP_BAUD / (2.0f * (float)M_PI)
        : s_demod_control.active == DEMOD_FSK4_TRACKING
              ? (float)dsp_fsk4_get_fine_freq_hz(&s_dsp) : 0.0f;
}

LS_COLD bool p25_set_cqpsk_config(const p25_cqpsk_config_t *config)
{
    if (!p25_cqpsk_config_valid(config)) return false;
    bool saved = settings_set_p25_cqpsk(config);
    bool queued = p25_cqpsk_control_request(&s_cqpsk_control, config);
    if (!saved) sys_log(4, "CQPSK loops changed but preference was not saved");
    return queued && saved;
}

void p25_get_cqpsk_config(p25_cqpsk_config_t *config, bool *pending)
{
    p25_cqpsk_control_status(&s_cqpsk_control, NULL, config, pending);
}

LS_COLD bool p25_reset_cqpsk_config(void)
{
    p25_cqpsk_config_t tested;
    p25_cqpsk_config_defaults(&tested);
    return p25_set_cqpsk_config(&tested);
}

static float step_loop_gain(float value, float minimum, float maximum,
                            int direction)
{
    float next = direction < 0 ? value * 0.5f : value * 2.0f;
    if (next < minimum) next = minimum;
    if (next > maximum) next = maximum;
    return next;
}

LS_COLD bool p25_step_cqpsk_timing(int direction)
{
    p25_cqpsk_config_t config;
    p25_cqpsk_control_status(&s_cqpsk_control, &config, NULL, NULL);
    config.timing_gain = step_loop_gain(config.timing_gain,
                                        P25_CQPSK_TIMING_GAIN_MIN,
                                        P25_CQPSK_TIMING_GAIN_MAX,
                                        direction);
    return p25_set_cqpsk_config(&config);
}

LS_COLD bool p25_step_cqpsk_carrier(int direction)
{
    p25_cqpsk_config_t config;
    p25_cqpsk_control_status(&s_cqpsk_control, &config, NULL, NULL);
    config.carrier_gain = step_loop_gain(config.carrier_gain,
                                         P25_CQPSK_CARRIER_GAIN_MIN,
                                         P25_CQPSK_CARRIER_GAIN_MAX,
                                         direction);
    return p25_set_cqpsk_config(&config);
}

static void p25_apply_cqpsk_request(void)
{
    p25_cqpsk_config_t config;
    uint32_t generation = 0;
    if (!p25_cqpsk_control_take(&s_cqpsk_control, &config, &generation))
        return;
    if (!dsp_set_cqpsk_loops(&s_dsp, &config)) return;
    p25_cqpsk_control_applied(&s_cqpsk_control, &config, generation);
    P25.cqpsk_timing_gain = config.timing_gain;
    P25.cqpsk_carrier_gain = config.carrier_gain;
    if (s_demod_control.active == DEMOD_CQPSK) {
        p25_iq_capture_interrupt(P25_IQ_CAPTURE_CONFIG_CHANGED);
        dsd_ring_flush(&s_ring);
        P25.channel_generation = atomic_fetch_add_explicit(&s_decode_tune_generation, 1,
                                  memory_order_release) + 1;
        P25.dsd_nac_valid = false;
        P25.dsd_has_sync = false;
        P25.sync_active_until_us = 0;
        dsp_has_signal_lock = 0;
    }
    sys_log(1, "CQPSK loops: timing %.8f carrier %.4f",
            (double)config.timing_gain, (double)config.carrier_gain);
}

static void p25_apply_demod_mode(demod_mode_t mode)
{
    /* Both onboard sources own their fixed C4FM DSP. */
    if (P25.lora_rx || P25.lr_iq_active) return;
    P25.demod_gain = p25_demod_output_gain(mode, P25.demod_invert);
    if (!dsp_select_mode(&s_dsp, mode, P25.demod_gain)) {
        p25_publish_demod();
        return;
    }
    p25_iq_capture_interrupt(P25_IQ_CAPTURE_CONFIG_CHANGED);
    dsd_ring_flush(&s_ring);
    /* A decoder already inside sync/NID must discard the crossed result and
     * reset itself before consuming a differently sliced sample stream. */
    P25.channel_generation = atomic_fetch_add_explicit(&s_decode_tune_generation, 1,
                              memory_order_release) + 1;
    P25.dsd_has_sync = false;
    P25.dsd_nac_valid = false;
    P25.sync_active_until_us = 0;
    dsp_has_signal_lock = 0;
    p25_publish_demod();
}

LS_COLD void p25_demod_set_preference(int preference)
{
    /* Preserve the SDR preference and its settings during onboard RX.
       Refuse before changing Phase II, acquisition, or the shared pipeline. */
    if (P25.lora_rx || P25.lr_iq_active) return;
    p25_p2_enable(false);
    int normalized = p25_demod_preference_normalize(preference);
    p25_demod_control_init(&s_demod_control, normalized,
                           (uint32_t)(esp_timer_get_time() / 1000LL),
                           (uint32_t)P25.dsd_bch_ok_count,
                           P25.p25_tsbk_ok_count);
    settings_set_p25_demod(normalized);
    p25_apply_demod_mode(s_demod_control.active);
    sys_log(1, "DSP mode: %s", p25_demod_control_name(&s_demod_control));
}

int p25_demod_get_preference(void) { return s_demod_control.preference; }
demod_mode_t p25_demod_get_active(void)
{
    return P25.lora_rx || P25.lr_iq_active ? DEMOD_C4FM : s_demod_control.active;
}
const char *p25_demod_get_name(void)
{
    /* The LR2021's stream is C4FM only, whatever the SDR's hunt last said. */
    if (P25.lora_rx) return "C4FM";
    return p25_demod_control_name(&s_demod_control);
}

/* grant follower. Retune requests go through the same iq_app_control
 * queue as a manual tune - the p25_rx_task drains it and calls
 * ls_radio_iq_retune. From the follower's side it is fire and forget. */
static void p25_grant_retune_cb(void *user, uint64_t center_hz, bool to_traffic)
{
    (void)user;
    if (center_hz == 0 || center_hz > UINT32_MAX) return;

    if (to_traffic)
        (void)p25_program_survey_cancel_now(
            P25_SURVEY_CANCEL_FOLLOWING_CALL);
    const p25_call_info_t *call = &s_grant_follower.active_call;
    if (to_traffic && call->support == P25_CALL_PHASE2) {
        if (p25_p2_config(call->wacn, call->sysid, call->nac, call->slot)) {
            s_p2_follow_generation = p25_p2_config_generation();
            s_p2_follow_audio = 0;
            s_p2_follow.cfg.leave_encrypted =
                s_grant_follower.leave_on_encrypted;
            p25_p2_follow_start(&s_p2_follow, call->talkgroup,
                                (uint32_t)(esp_timer_get_time() / 1000LL));
            s_p2_owned = true;
            p25_p2_enable(true);
        } else {
            sys_log(4, "P2 follow: bad system ids %05lX/%03X/%03X",
                    (unsigned long)call->wacn, (unsigned)call->sysid,
                    (unsigned)call->nac);
        }
    } else if (!to_traffic && s_p2_owned) {
        s_p2_owned = false;
        p25_p2_follow_stop(&s_p2_follow);
        p25_p2_enable(false);
    }
    if (!to_traffic && s_split.active) {
        atomic_store(&s_split_voice_idle, true);
        sys_log(1, "Split VOICE: RTL idle");
        return;
    }
    atomic_store(&s_split_voice_idle, false);
    p25_request_tune((uint32_t)center_hz, /* fast=*/to_traffic);
    sys_log(1, "Grant %s %.4f MHz tg=%u%s",
            to_traffic ? "->traffic" : "->control",
            (double)center_hz / 1e6,
            (unsigned)s_grant_follower.talkgroup,
            to_traffic && s_p2_owned ? " (phase II)" : "");
}

static void p25_grant_publish_ui(void)
{
    P25.control_hz = s_grant_follower.control_hz;
    P25.grant_observed = s_grant_follower.observed_grant;
    P25.grant_active = s_grant_follower.active_call;
    P25.hold_tg = g_p25_scan.hold_tg;
    P25.list_mode = g_p25_scan.list_mode;
    P25.lockout_count = g_p25_scan.lockout_count;
    P25.allow_count = g_p25_scan.allow_count;
    memcpy(P25.lockout, g_p25_scan.lockout, sizeof(P25.lockout));
    memcpy(P25.allow, g_p25_scan.allow, sizeof(P25.allow));
    P25.receive_state = s_grant_follower.receive_state;
    P25.phase2_follow = s_grant_follower.phase2_follow;
    P25.grant_unsupported_count = s_grant_follower.unsupported_grants;
    P25.grant_unresolved_count = s_grant_follower.unresolved_grants;
    P25.control_relock_count = s_grant_follower.control_relocks;
    P25.grant_on_traffic     = (s_grant_follower.state == P25_GRANT_ON_TRAFFIC);
    P25.grant_talkgroup      = s_grant_follower.talkgroup;
    P25.grant_source         = s_grant_follower.source;
    P25.grant_freq_hz        = P25.grant_on_traffic
                                   ? s_grant_follower.traffic_hz
                                   : s_grant_follower.control_hz;
    P25.grant_followed_count = s_grant_follower.followed_count;
    P25.grant_auto_follow    = p25_scan_get_auto_follow(&g_p25_scan);
    P25.grant_returned_count  = s_grant_follower.returned_count;
    P25.grant_foreign_count   = s_grant_follower.foreign_grants;
    P25.grant_duplicate_count = s_grant_follower.duplicate_grants;
    P25.grant_phase2_seen     = s_grant_follower.phase2_grants;
    P25.grant_lingers         = s_grant_follower.lingers;
    P25.grant_linger_catches  = s_grant_follower.linger_catches;
    for (int i = 0; i < P25_OVER_GAP_BUCKETS; i++) {
        P25.over_gap_caught[i]  = s_grant_follower.gap_caught[i];
        P25.over_gap_regrant[i] = s_grant_follower.gap_regrant[i];
    }
    P25.grant_system_valid    = s_grant_follower.system_valid;
    P25.follow_left_label = p25_follow_left_label(&g_p25_scan.follow_last_left);
    P25.follow_left_us    = g_p25_scan.follow_last_left.at_us;
    P25.roster_sys        = g_p25_scan.roster_sys;
    P25.here_sys          = g_p25_scan.current_sys;
    P25.roster_applies    = p25_scan_roster_applies(&g_p25_scan, esp_timer_get_time());
    P25.roster_follow_off = g_p25_scan.roster_follow_off;
    if (g_p25_scan.follow_trace_total) {
        const p25_follow_trace_t *t = &g_p25_scan.follow_trace[
            (g_p25_scan.follow_trace_total - 1) % P25_FOLLOW_TRACE_LEN];
        const char *why = t->outcome == P25_FOLLOW_FOLLOWED ? "followed"
                        : p25_follow_left_label(t);
        snprintf(P25.follow_last_text, sizeof(P25.follow_last_text), "TG %u %s",
                 (unsigned)t->talkgroup, why ? why : "left");
        P25.follow_last_us = t->at_us;
    }

    /* sample TSBK/IDEN telemetry off dsd_state. The IDEN table is
     * 16 slots so this loop is a handful of loads. */
    uint8_t iden = 0;
    for (int i = 0; i < P25_IDEN_TABLE_SIZE; i++)
        if (s_dsd_state.p25_iden_table[i].valid) iden++;
    P25.p25_iden_valid_count = iden;
    P25.p25_tsbk_ok_count    = s_dsd_state.p25_tsbk_valid_count;
    P25.p25_tsbk_err_count   = s_dsd_state.p25_tsbk_crc_errors +
                                s_dsd_state.p25_tsbk_trellis_errors;
    P25.p25_phase2_grant_count = s_dsd_state.p25_phase2_grant_count;
    P25.p25_phase2_last_talkgroup =
        s_dsd_state.p25_phase2_last_talkgroup;
    P25.p25_phase2_last_frequency_hz =
        s_dsd_state.p25_phase2_last_frequency_hz;
    P25.p25_phase2_last_slot = s_dsd_state.p25_phase2_last_slot;
    P25.p25_phase2_last_slots_per_carrier =
        s_dsd_state.p25_phase2_last_slots_per_carrier;

    /* mirror the ESS. p25_enc_muted uses the same predicate as
     * process_IMBE so the UI label matches what the audio path actually
     * does with the frame. */
    P25.p25_ess_valid = s_dsd_state.p25_ess_valid;
    P25.p25_algid    = s_dsd_state.p25_algid;
    P25.p25_kid      = s_dsd_state.p25_kid;
    P25.p25_enc_muted = p25_ldu_should_mute_encrypted(&s_dsd_state, &s_dsd_opts) != 0;

    /* publish encryption counters and the per-TG history. The
     * follower is authoritative for encrypted_returns / encrypted_skips and
     * the TG table; process_IMBE increments p25_enc_muted_frames on the
     * decoder state. */
    P25.p25_enc_muted_frames_total = s_dsd_state.p25_enc_muted_frames;
    P25.p25_enc_muted_unknown_total = s_dsd_state.p25_enc_muted_unknown;
    P25.p25_ess_rs_failed_total    = s_dsd_state.p25_ess_rs_failed;
    P25.p25_ess_rs_kept_total      = s_dsd_state.p25_ess_rs_kept;
    P25.p25_enc_returns            = s_grant_follower.encrypted_returns;
    P25.p25_enc_skips              = s_grant_follower.encrypted_skips;
    P25.p25_enc_tg_evictions       = s_grant_follower.tg_state_evictions;
    P25.p25_leave_on_encrypted     = s_grant_follower.leave_on_encrypted;
    P25.p25_encrypted_skip_ms      =
        (uint32_t)(s_grant_follower.encrypted_skip_us / 1000LL);

    int64_t now_pub = esp_timer_get_time();
    size_t src_n = p25_grant_tg_state_count(&s_grant_follower);
    size_t dst_n = src_n > P25_STATE_ENC_TG_MAX
                       ? P25_STATE_ENC_TG_MAX : src_n;
    P25.p25_enc_tg_count = (uint8_t)dst_n;
    for (size_t i = 0; i < dst_n; i++) {
        const p25_grant_tg_state_t *e =
            p25_grant_tg_state(&s_grant_follower, i);
        P25.p25_enc_tg[i].talkgroup = e ? e->talkgroup : 0;
        P25.p25_enc_tg[i].algid     = e ? e->algid     : 0;
        P25.p25_enc_tg[i].kid       = e ? e->kid       : 0;
        int32_t rem = 0;
        if (e && e->skip_expires_us > now_pub)
            rem = (int32_t)((e->skip_expires_us - now_pub) / 1000LL);
        P25.p25_enc_tg[i].skip_remaining_ms = rem;
    }

    /* mirror the LCW so the panel can label a late-entry call.
     * Emergency in particular has to be impossible to miss - the decode
     * tab flips the readout lamp on this. */
    P25.p25_lcw_valid           = s_dsd_state.p25_lcw_valid;
    P25.p25_lcw_emergency       = s_dsd_state.p25_lcw_emergency;
    P25.p25_lcw_encrypted       = s_dsd_state.p25_lcw_encrypted;
    P25.p25_lcw_priority        = s_dsd_state.p25_lcw_priority;
    P25.p25_lcw_is_unit_to_unit = s_dsd_state.p25_lcw_is_unit_to_unit;
    P25.p25_lcw_is_regroup      = s_dsd_state.p25_lcw_is_regroup;
    P25.p25_lcw_talkgroup       = s_dsd_state.p25_lcw_talkgroup;
    P25.p25_lcw_source          = s_dsd_state.p25_lcw_source;
    P25.p25_lcw_target          = s_dsd_state.p25_lcw_target;
    P25.p25_lcw_patch_sg        = s_dsd_state.p25_lcw_patch_sg;
    P25.p25_lcw_alias_ready     = s_dsd_state.p25_lcw_alias_ready;
    if (s_dsd_state.p25_lcw_alias_ready) {
        memcpy(P25.p25_lcw_alias, s_dsd_state.p25_lcw_alias,
               sizeof(P25.p25_lcw_alias));
        P25.p25_lcw_alias[sizeof(P25.p25_lcw_alias) - 1] = 0;
    } else {
        P25.p25_lcw_alias[0] = 0;
    }
    P25.p25_lcw_ok_count         = s_dsd_state.p25_lcw_ok_count;
    P25.p25_lcw_fec_reject_count = s_dsd_state.p25_lcw_fec_reject_count;

    /* A detector app: the talkgroup and unit on the air, and the emergency bit
     * (LCW service options, or bit 7 of the grant's, TIA-102.AABC), posted
     * once per change. */
    if (ls_seen_signal) {
        static uint32_t last_tg, last_unit;
        static uint8_t last_emg;
        const p25_call_info_t *g = &s_grant_follower.observed_grant;
        const bool lcw = s_dsd_state.p25_lcw_valid;
        uint32_t tg = lcw ? s_dsd_state.p25_lcw_talkgroup : g->talkgroup;
        uint32_t unit = lcw ? s_dsd_state.p25_lcw_source : g->source;
        uint8_t emg = (lcw && s_dsd_state.p25_lcw_emergency) || (g->service_options & 0x80) ? 1 : 0;
        if (tg && (tg != last_tg || unit != last_unit || emg != last_emg)) {
            ls_det_signal_t sig = { .source = DET_P25, .a = tg, .b = unit, .flag = emg };
            ls_seen_signal(&sig);
        }
        last_tg = tg; last_unit = unit; last_emg = emg;
    }
}

#define P25_READ_TIMEOUT_MS 20

void p25_request_tune(uint32_t center_hz, bool fast)
{
    ls_iq_control_request_tune(&s_radio_control, center_hz, fast);
    P25.channel_generation = atomic_fetch_add_explicit(&s_decode_tune_generation, 1,
                              memory_order_release) + 1;
    P25.dsd_nac_valid = false;
}

LS_COLD void p25_request_gain(int gain_tenths_db)
{
    /* The setting moves when it is asked to, not when the receiver gets round to applying it. */

    if (gain_tenths_db < 0)   gain_tenths_db = 0;
    const int most = ls_rsel_gain_max(LS_RSEL_P25);
    if (gain_tenths_db > most) gain_tenths_db = most;
    P25.rtl_gain_tenths = gain_tenths_db;
    /* Same rule the receiver applies, set here too so a button lights the
       moment it is pressed rather than whenever the RX task next runs - and
       so it is still right when no receiver is running to consume this. */
    p25_agc_on = (gain_tenths_db == 0);
    ls_iq_control_request_gain(&s_radio_control, gain_tenths_db);
}

void p25_get_receiver_status(ls_iq_control_status_t *out)
{
    ls_iq_control_status(&s_radio_control, out);
}

/* Transmission-trunked systems end the call at every PTT release and grant
 * the next over on the same channel. Measured on one busy system: one TG
 * granted the same channel seven times in seven seconds, ~120 ms lost to
 * each return and retune. Saved; FOLLOW LINGER in OPTIONS or 'p25 follow linger <ms>'. */
static unsigned int s_follow_linger_ms = P25_FOLLOW_LINGER_DEFAULT_MS;

LS_COLD static void owner_follow_linger(uint32_t arg) { (void)p25_set_follow_linger_ms(arg); }

LS_COLD bool p25_set_follow_linger_ms(unsigned int ms)
{
    if (ms > P25_FOLLOW_LINGER_MAX_MS) return false;
    if (!p25_owner_current()) return p25_owner_post(owner_follow_linger, ms);
    s_follow_linger_ms = ms;
    p25_grant_set_linger_ms(&s_grant_follower, ms);
    return settings_set_p25_linger_ms(ms);
}

unsigned int p25_get_follow_linger_ms(void) { return s_follow_linger_ms; }

/* Follow on this system only: a profile's auto_follow=false, or the same
 * set by hand from Talkgroup policy. Kept with this system's roster. */
LS_COLD static void owner_follow_here(uint32_t arg) { (void)p25_set_follow_here(arg != 0); }

LS_COLD bool p25_set_follow_here(bool on)
{
    if (!p25_owner_current()) return p25_owner_post(owner_follow_here, on);
    (void)p25_scan_roster_for_edit(&g_p25_scan);
    if (g_p25_scan.roster_follow_off == !on) return true;
    g_p25_scan.roster_follow_off = !on;
    if (!on) (void)p25_grant_force_return_to_control(&s_grant_follower);
    p25_scan_persist_save_now();
    return true;
}

/* Forget this system's roster: lockouts, allow list and mode, hold,
 * priorities and follow-off. Other systems' rosters are untouched. */
LS_COLD static void owner_forget_roster(uint32_t arg) { (void)arg; (void)p25_forget_system_roster(); }

LS_COLD bool p25_forget_system_roster(void)
{
    if (!p25_owner_current()) return p25_owner_post(owner_forget_roster, 0);
    (void)p25_scan_roster_for_edit(&g_p25_scan);
    p25_scan_roster_clear(&g_p25_scan);
    g_p25_scan.roster_pending_bind = false;
    p25_scan_persist_save_now();
    sys_log(1, "Talkgroup list for this system cleared");
    return true;
}

LS_COLD static void owner_auto_follow(uint32_t arg) { (void)p25_set_auto_follow(arg != 0); }

LS_COLD bool p25_set_auto_follow(bool enabled)
{
    if (!p25_owner_current()) return p25_owner_post(owner_auto_follow, enabled);
    bool returned = p25_scan_set_auto_follow(&g_p25_scan, &s_grant_follower,
                                             enabled);
    /* Turning it on here means here too: drop this system's profile off. */
    if (enabled) {
        (void)p25_scan_roster_for_edit(&g_p25_scan);
        if (g_p25_scan.roster_follow_off) {
            g_p25_scan.roster_follow_off = false;
            p25_scan_persist_save_now();
        }
    }
    bool saved = settings_set_p25_auto_follow(enabled);
    if (returned) sys_log(1, "Auto follow off: returning to control");
    if (!saved) sys_log(4, "Auto follow changed but preference was not saved");
    return saved;
}

bool p25_get_auto_follow(void)
{
    return P25.grant_auto_follow;
}

static void owner_encrypted(uint32_t arg) { (void)p25_set_leave_on_encrypted(arg != 0); }

LS_COLD bool p25_set_leave_on_encrypted(bool enabled)
{
    if (!p25_owner_current()) return p25_owner_post(owner_encrypted, enabled);
    p25_grant_set_leave_on_encrypted(&s_grant_follower, enabled);
    bool saved = settings_set_p25_skip_encrypted(enabled);
    if (!saved) sys_log(4, "Encrypted-skip changed but preference was not saved");
    return saved;
}

static void owner_skip(uint32_t arg) { (void)p25_set_encrypted_skip_ms(arg); }

LS_COLD bool p25_set_encrypted_skip_ms(unsigned int ms)
{
    if (!p25_owner_current()) return p25_owner_post(owner_skip, ms);
    uint32_t bounded = p25_controls_clamp_encrypted_skip_ms(ms);
    p25_grant_set_encrypted_skip_ms(&s_grant_follower, bounded);
    bool saved = settings_set_p25_encrypted_skip_ms(bounded);
    if (!saved) sys_log(4, "Encrypted-skip duration changed but preference was not saved");
    return saved;
}

bool p25_get_leave_on_encrypted(void)
{
    return P25.p25_leave_on_encrypted;
}

/* Saved: a board that follows Phase II keeps following after a restart.
   Both receivers decode it (the LR2021 through p25_p2_rx_float). */
static void owner_phase2(uint32_t arg) { p25_set_phase2_follow(arg != 0); }

LS_COLD void p25_set_phase2_follow(bool enabled)
{
    if (!p25_owner_current()) { (void)p25_owner_post(owner_phase2, enabled); return; }
    p25_grant_set_phase2_follow(&s_grant_follower, enabled);
    if (!enabled && s_p2_owned)
        (void)p25_grant_force_return_to_control(&s_grant_follower);
    if (!settings_set_p25_phase2_follow(enabled))
        sys_log(4, "Phase II follow changed but preference was not saved");
}

bool p25_get_phase2_follow(void)
{
    return P25.phase2_follow;
}

LS_COLD void p25_p2_follow_describe(char *text, unsigned capacity)
{
    const p25_p2_follow_t *f = &s_p2_follow;
    LS_SNPRINTF(t_app_p25_follow_s_s_tg, text, capacity,
             "follow %s %s tg=%u calls=%lu grants=%u last=%s "
             "(ended %lu idle %lu hang %lu no-sync %lu lost %lu quiet %lu "
             "enc %lu other-tg %lu)",
             s_grant_follower.phase2_follow ? "ON" : "OFF",
             p25_p2_follow_phase_name(f->phase), (unsigned)f->talkgroup,
             (unsigned long)f->calls, s_grant_follower.phase2_grants,
             p25_p2_follow_verdict_name(f->last_verdict),
             (unsigned long)f->leaves[P25_P2F_LEAVE_ENDED],
             (unsigned long)f->leaves[P25_P2F_LEAVE_IDLE],
             (unsigned long)f->leaves[P25_P2F_LEAVE_HANG],
             (unsigned long)f->leaves[P25_P2F_LEAVE_NO_SYNC],
             (unsigned long)f->leaves[P25_P2F_LEAVE_LOST],
             (unsigned long)f->leaves[P25_P2F_LEAVE_QUIET],
             (unsigned long)f->leaves[P25_P2F_LEAVE_ENCRYPTED],
             (unsigned long)f->leaves[P25_P2F_LEAVE_OTHER_TG]);
}

/* Ends a followed Phase II call; the Phase I hang timer does not run here. */
static void p25_p2_follow_service(void)
{
    int64_t now = esp_timer_get_time();
    uint32_t started = s_p2_follow.start_ms;
    const char *why;
    bool tune_failed = false, returned = false;
    if (!p25_p2_enabled()) {
        why = "phase II switched off";
    } else {
        ls_iq_control_status_t tune;
        ls_iq_control_status(&s_radio_control, &tune);
        p25p2_status_t st;
        bool have = p25_p2_status_for(s_p2_follow_generation, &st);
        p25_p2f_verdict_t v = p25_p2_follow_tick(&s_p2_follow,
            have ? &st : NULL, (uint32_t)(now / 1000LL));
        if (have) {
            if (st.audio_frames != s_p2_follow_audio) {
                s_p2_follow_audio = st.audio_frames;
                p25_grant_on_voice(&s_grant_follower, now);
                s_grant_follower.receive_state = P25_RX_AUDIO;
                P25.voice_active_until_us = now + 500000LL;
            } else if (st.synchronized &&
                       s_grant_follower.receive_state == P25_RX_TRAFFIC_WAIT) {
                s_grant_follower.receive_state = P25_RX_TRAFFIC_SYNC;
            }
        }
        if (tune.tune_state == LS_IQ_RESULT_FAILED) {
            tune_failed = true;
            why = "tune failed";
        } else if (v == P25_P2F_STAY) {
            return;
        } else {
            why = p25_p2_follow_verdict_name(v);
            if (v == P25_P2F_LEAVE_ENCRYPTED)
                returned = p25_grant_on_ess(&s_grant_follower,
                                            s_grant_follower.talkgroup,
                                            st.algorithm, 0, now);
        }
    }
    sys_log(1, "P2 follow tg=%u: %s after %lu ms",
            (unsigned)s_grant_follower.talkgroup, why,
            (unsigned long)((uint32_t)(now / 1000LL) - started));
    if (!returned)
        returned = p25_grant_force_return_to_control(&s_grant_follower);
    if (returned) p25_receive_call_reset(&s_dsd_state);
    if (tune_failed) s_grant_follower.receive_state = P25_RX_TUNE_FAILED;
    if (s_p2_owned) {
        s_p2_owned = false;
        p25_p2_follow_stop(&s_p2_follow);
        p25_p2_enable(false);
    }
}

unsigned int p25_get_encrypted_skip_ms(void)
{
    return P25.p25_encrypted_skip_ms;
}

/* the two operations a PROGRAM profile apply needs from the decoder
 * owner. Both go through the follower and the same tune latch every other
 * retune uses, so the profile does not become a second thing that tunes. */
LS_COLD static void owner_release(uint32_t arg) { (void)arg; p25_return_to_control(); }

LS_COLD void p25_return_to_control(void)
{
    if (!p25_owner_current()) { (void)p25_owner_post(owner_release, 0); return; }
    (void)p25_grant_force_return_to_control(&s_grant_follower);
}

static void owner_control(uint32_t arg) { p25_set_control_channel(arg); }

LS_COLD void p25_set_control_channel(uint64_t control_hz)
{
    if (!p25_owner_current()) { if (control_hz <= UINT32_MAX) (void)p25_owner_post(owner_control, (uint32_t)control_hz); return; }
    if (control_hz == 0 || control_hz > UINT32_MAX) return;
    /* selecting/applying a profile control is distinct from carrier
     * scan and takes the tuner from it explicitly. This also covers PROGRAM
     * next/previous and reload, not only the SURVEY button. */
    scan_engine_stop();
    /* Adopt first: if a grant lands between these two lines the follower has
     * to already know which frequency it is expected to come back to. */
    p25_grant_set_control(&s_grant_follower, control_hz);
    p25_request_tune((uint32_t)control_hz, /* fast=*/false);
    /* The latch holds one request, so this supersedes anything the outgoing
     * profile's follower had queued. */
    sys_log(1, "Control channel: %.4f MHz", (double)control_hz / 1e6);
}

/* one-press UI actions. Each names its target explicitly - the
 * currently-followed grant TG, else the last-seen TG on decode. Both
 * fall back to zero (nothing to act on) so a stray button press with no
 * signal does not corrupt state. */
static uint16_t p25_ui_current_tg(void)
{
    if (P25.grant_on_traffic && P25.grant_talkgroup) {
        return P25.grant_talkgroup;
    }
    return (uint16_t)P25.dsd_tg;
}

LS_COLD static void owner_policy(uint32_t arg)
{
    (void)p25_ui_policy((p25_ui_policy_t)(arg >> 16), (uint16_t)arg);
}
LS_COLD bool p25_ui_policy(p25_ui_policy_t kind, uint16_t value)
{
    if (!p25_owner_current())
        return p25_owner_post(owner_policy, ((uint32_t)kind << 16) | value);
    (void)p25_scan_roster_for_edit(&g_p25_scan);
    bool ok = true;
    switch (kind) {
    case P25_UI_ALLOW_ADD: ok = value && p25_scan_allow_add(&g_p25_scan, value); break;
    case P25_UI_ALLOW_REMOVE: ok = p25_scan_allow_remove(&g_p25_scan, value); break;
    case P25_UI_LIST_MODE:
        if (value > P25_SCAN_LIST_NONE) return false;
        p25_scan_list_set_mode(&g_p25_scan, (p25_scan_list_mode_t)value); break;
    case P25_UI_HOLD_SET: p25_scan_hold_set(&g_p25_scan, value); break;
    case P25_UI_LOCKOUT_ADD:
        ok = value && p25_scan_lockout_add(&g_p25_scan, value);
        if (ok && s_grant_follower.talkgroup == value)
            (void)p25_grant_force_return_to_control(&s_grant_follower);
        break;
    default: return false;
    }
    if (ok) {
        if (s_grant_follower.state == P25_GRANT_ON_TRAFFIC &&
            !p25_scan_is_allowed(&g_p25_scan, s_grant_follower.talkgroup))
            (void)p25_grant_force_return_to_control(&s_grant_follower);
        p25_scan_persist_save_now();
    }
    return ok;
}

LS_COLD static void owner_hold(uint32_t arg)
{
    (void)p25_scan_roster_for_edit(&g_p25_scan);
    p25_scan_hold_set(&g_p25_scan, p25_scan_hold_active(&g_p25_scan) ? 0 : (uint16_t)arg);
    p25_scan_persist_save_now();
}
LS_COLD bool p25_ui_hold_toggle(void)
{
    uint16_t tg = p25_ui_current_tg();
    if (!tg && !P25.hold_tg) return false;
    if (!p25_owner_current()) return p25_owner_post(owner_hold, tg);
    owner_hold(tg);
    return true;
}

LS_COLD static void owner_lockout(uint32_t arg)
{
    uint16_t tg = (uint16_t)arg;
    (void)p25_scan_roster_for_edit(&g_p25_scan);
    if (!tg || !p25_scan_lockout_add(&g_p25_scan, tg)) return;
    if (s_grant_follower.talkgroup == tg)
        (void)p25_grant_force_return_to_control(&s_grant_follower);
    p25_scan_persist_save_now();
}
LS_COLD bool p25_ui_lockout_current(void)
{
    uint16_t tg = p25_ui_current_tg();
    if (!tg) return false;
    if (!p25_owner_current()) return p25_owner_post(owner_lockout, tg);
    owner_lockout(tg);
    return true;
}

LS_COLD static void owner_unlock(uint32_t arg) { (void)p25_ui_lockout_remove((uint16_t)arg); }

LS_COLD bool p25_ui_lockout_remove(uint16_t tg)
{
    if (!p25_owner_current()) return p25_owner_post(owner_unlock, tg);
    (void)p25_scan_roster_for_edit(&g_p25_scan);
    bool ok = p25_scan_lockout_remove(&g_p25_scan, tg);
    if (ok) p25_scan_persist_save_now();
    return ok;
}

void sys_log(uint8_t color, const char *fmt, ...)
{
    event_t e = { .kind = EVT_LOG, .ts_us = esp_timer_get_time() };
    strncpy(e.app, "P25", EVT_APP_NAME_MAX);

    int level;
    switch (color) {
        case 4:  level = 1; break;
        case 3:  level = 2; break;
        default: level = 3; break;
    }
    e.u.log.level = level;
    strncpy(e.u.log.tag, "p25", sizeof(e.u.log.tag) - 1);
    va_list ap; va_start(ap, fmt);
    vsnprintf(e.u.log.text, sizeof(e.u.log.text), fmt, ap);
    va_end(ap);
    event_bus_publish(&e);
}

void dsd_yield(void)
{
    if (xTaskGetCurrentTaskHandle() == s_owner_task && !s_owner_interrupted &&
        atomic_load_explicit(&s_owner_wake, memory_order_acquire)) {
        /* Interrupt a silent hunt or partial frame, then drain between frames. */
        s_owner_interrupted = true;
        dsd_abort = exitflag = 1;
        P25.channel_generation = atomic_fetch_add_explicit(&s_decode_tune_generation,
                                  1, memory_order_release) + 1;
        P25.dsd_nac_valid = false;
    }
    vTaskDelay(1);
}

void audio_beep_request(int kind)
{
    if (!P25.sync_beep_enabled) return;
    if (kind != 1) return;

    static int64_t last_sync_us = 0;
    int64_t now = esp_timer_get_time();
    bool new_keyup = (now - last_sync_us) > 1500000LL;
    last_sync_us = now;
    if (new_keyup) snd_p25_chirp();
}

extern void audio_write_p25_voice(const int16_t *src8k, int n);

#define P25RX_STACK_WORDS (16384u / sizeof(StackType_t))
static EXT_RAM_BSS_ATTR StackType_t s_p25rx_stack[P25RX_STACK_WORDS];
static StaticTask_t s_p25rx_tcb;
static TaskHandle_t s_p25rx_handle;   /* the last p25_rx, parked when it ended: reaped before the next */

static void dsd_decoder_task(void *arg)
{
    esp_task_wdt_add(NULL);
    initOpts(&s_dsd_opts);
    s_dsd_opts.ring = &s_ring;
    s_dsd_opts.verbose = 0;
    s_dsd_opts.errorbars = 1;
    s_dsd_opts.frame_p25p1 = 1;

    p25_demod_dsd_flags(s_demod_control.active,
                        &s_dsd_opts.mod_c4fm,
                        &s_dsd_opts.mod_qpsk,
                        &s_dsd_opts.mod_gfsk);
    s_dsd_opts.mod_threshold = 26;
    s_dsd_opts.ssize = 36;

    s_dsd_opts.msize = 256;
    s_dsd_opts.use_cosine_filter = 1;
    /* do not force this - it kept the encryption gate wide open, so
     * ALGID from LDU2 could never mute a call. process_IMBE now consults
     * state->p25_algid; opts->unmute_encrypted_p25 remains as an escape
     * hatch, defaulted OFF in initOpts(). */
    s_dsd_opts.unmute_encrypted_p25 = 0;

    initState(&s_dsd_state);
    s_dsd_state.p25kid = 0;

    sys_log(0, "DSD alloc: dibit=%p audio=%p audio_f=%p cur_mp=%p prev_mp=%p enh=%p",
            (void*)s_dsd_state.dibit_buf,
            (void*)s_dsd_state.audio_out_buf,
            (void*)s_dsd_state.audio_out_float_buf,
            (void*)s_dsd_state.cur_mp,
            (void*)s_dsd_state.prev_mp,
            (void*)s_dsd_state.prev_mp_enhanced);
    if (!s_dsd_state.dibit_buf || !s_dsd_state.audio_out_buf || !s_dsd_state.audio_out_float_buf ||
        !s_dsd_state.cur_mp || !s_dsd_state.prev_mp || !s_dsd_state.prev_mp_enhanced) {
        sys_log(4, "DSD alloc FAILED - one or more pointers NULL above");
        P25.dsd_buffers_ok = false;
        atomic_store_explicit(&s_dsd_start, P25_DSD_START_FAILED,
                              memory_order_release);
        esp_task_wdt_delete(NULL);
        return;
    }
    P25.dsd_buffers_ok = true;
    sys_log(0, "DSD buffers_ok=true heap=%lu",
            (unsigned long)esp_get_free_heap_size());

    ESP_LOGW("P25DBG", "buffers_ok=1 cur_mp=%c prev_mp=%c enh=%c audio=%c free_int=%u",
             esp_ptr_internal(s_dsd_state.cur_mp) ? 'I' : 'P',
             esp_ptr_internal(s_dsd_state.prev_mp) ? 'I' : 'P',
             esp_ptr_internal(s_dsd_state.prev_mp_enhanced) ? 'I' : 'P',
             esp_ptr_internal(s_dsd_state.audio_out_float_buf) ? 'I' : 'P',
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));

    /**/
    static EXT_RAM_BSS_ATTR int16_t pcm_buf[2000];
    s_dsd_state.pcm_out_buf = pcm_buf;
    s_dsd_state.pcm_out_size = 2000;
    s_dsd_state.pcm_out_write = 0;
    p25_voice_hold_reset(&s_voice_hold);
    sys_log(1, "DSD decoder running heap=%lu", (unsigned long)esp_get_free_heap_size());

    s_dsd_running = true;
    atomic_store_explicit(&s_dsd_start, P25_DSD_START_READY,
                          memory_order_release);
    int64_t s_tel_us = 0;

    /* Per-call decode quality, ported from headless-p25-wifi6. A call
      opens on first sync and closes 1.5 s after the last one; the deltas over
      that window are what p25_qual stores. Locals, not statics: one decoder
      task, and they must reset when it restarts.*/
    bool     q_active = false;
    int64_t  q_t0 = 0, q_last_sync_us = 0;
    int      q_bch_ok0 = 0, q_bch_fail0 = 0, q_voice0 = 0;
    uint32_t q_under0 = 0, q_drop0 = 0;
    uint32_t q_rel0 = 0, q_disc0 = 0, q_muted0 = 0;
    /* and the IMBE frames' error counts, for how clean the voice was */
    uint32_t q_imbe0 = 0, q_clean0 = 0, q_rough0 = 0, q_rep0 = 0, q_emute0 = 0, q_nidfix0 = 0, q_erase0 = 0,
             q_essdoubt0 = 0, q_gate0 = 0;
    int      q_nac = 0;
    p25_acquisition_gate_t acquisition = {0};
    acquisition.generation = atomic_load_explicit(
        &s_decode_tune_generation, memory_order_acquire);
    uint64_t decode_control_hz = s_grant_follower.control_hz;
    p25_sync_confirm_reset(&s_sync_confirm);
    int64_t geo_next_us = 0;
    s_owner_task = xTaskGetCurrentTaskHandle();
    while (s_app_active) {
        if (s_owner_interrupted) {
            dsd_abort = exitflag = 0;
            s_owner_interrupted = false;
        }
        p25_owner_service();
        p25_split_owner_service();
        esp_task_wdt_reset();
        if (s_p2_owned) p25_p2_follow_service();
        if (p25_p2_enabled()) {
            call_archive_end(CALL_P25, false);
            p25_grant_publish_ui();
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }
        if (atomic_load(&s_split_active) &&
            s_grant_follower.state == P25_GRANT_ON_CONTROL) {
            s_ring.read_idx = s_ring.write_idx;
            s_grant_follower.receive_state = P25_RX_CONTROL_LOCKED;
            P25.dsd_has_sync = false;
            P25.voice_active_until_us = 0;
            p25_grant_publish_ui();
            vTaskDelay(pdMS_TO_TICKS(5));
            continue;
        }
        diag_emit_periodic();

        P25.dsd_bch_ok_count   = autoscan_bch_ok_flag;
        P25.dsd_bch_fail_count = dsd_bch_fail_counter;

        int64_t tel_now = esp_timer_get_time();
        if (tel_now - s_tel_us > 1000000LL) {
            s_tel_us = tel_now;
            ESP_LOGW("P25TEL",
                "iq=%.3f gain=%d ring=%d/%d sync=%d nac=%03X mod=%s min=%d max=%d ctr=%d "
                "lmid=%d umid=%d bchOK=%d bchFAIL=%d dec=%.0fms vox=%d drops=%u under=%u ringB=%u",
                (double)P25.iq_level, P25.rtl_gain_tenths, P25.ring_fill, P25.ring_size,
                P25.dsd_sync_count, P25.dsd_nac,
                P25.dsd_modulation[0] ? P25.dsd_modulation : "----",
                s_dsd_state.min, s_dsd_state.max, s_dsd_state.center,
                s_dsd_state.lmid, s_dsd_state.umid,
                P25.dsd_bch_ok_count, P25.dsd_bch_fail_count,
                (double)P25.dsd_decode_ms, P25.dsd_voice_count,
                (unsigned)P25.audio_drops, (unsigned)audio_underruns_get(),
                (unsigned)audio_out_ring_avail());
        }

        /* a retune can interrupt a frame on the other core. Only
         * this task resets decoder state; generation checks discard crossed
         * frames before grants/ESS/PCM can affect the new call. */
        unsigned int tune_generation = atomic_load_explicit(
            &s_decode_tune_generation, memory_order_acquire);
        if (tune_generation != acquisition.generation) {
            call_archive_end(CALL_P25, false);
            p25_voice_hold_end_call(&s_voice_hold);
            P25.voice_active_until_us = 0;
            P25.dsd_tg = P25.dsd_src = 0;
            P25.dsd_nac_valid = false;
            P25.dsd_nac = P25.dsd_last_ok_nac = 0;
        }
        if (decode_control_hz != s_grant_follower.control_hz) {
            p25_tsbk_reset_system(&s_dsd_state);
            decode_control_hz = s_grant_follower.control_hz;
        }
        ls_iq_control_status_t tune_status;
        ls_iq_control_status(&s_radio_control, &tune_status);
        bool acquisition_ready = p25_acquisition_prepare(&acquisition,
            &s_dsd_opts, &s_dsd_state, tune_generation,
            tune_status.tune_state == LS_IQ_RESULT_PENDING,
            tune_status.tune_state == LS_IQ_RESULT_FAILED);
        p25_publish_acquisition(&acquisition, tune_status.tune_state);
        if (!acquisition_ready) {
            if (tune_status.tune_state == LS_IQ_RESULT_FAILED) {
                bool returned = p25_grant_force_return_to_control(&s_grant_follower);
                if (returned) p25_receive_call_reset(&s_dsd_state);
                s_grant_follower.receive_state = P25_RX_TUNE_FAILED;
            }
            p25_grant_publish_ui();
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }
        int sync = getFrameSync(&s_dsd_opts, &s_dsd_state);
        bool same_tune = p25_acquisition_accept_sync(&acquisition,
            atomic_load_explicit(&s_decode_tune_generation, memory_order_acquire), sync);
        p25_publish_acquisition(&acquisition, tune_status.tune_state);
        if (!same_tune) continue;
        if (sync >= 0) {
            esp_task_wdt_reset();
            s_dsd_state.pcm_out_write = 0;
            s_dsd_state.pcm_out_unproven = 0;

            int64_t pf_t0 = esp_timer_get_time();
            /* sample the validated-LCW counter before decoding so the
               observer can tell a talkgroup this frame validated from one left
               over in state by an earlier frame. */
            uint32_t observed_lcw_before = s_dsd_state.p25_lcw_ok_count;
            uint32_t net_before = s_dsd_state.p25_net_generation;
            uint32_t rfss_before = s_dsd_state.p25_rfss_generation;
            processFrame(&s_dsd_opts, &s_dsd_state);
            same_tune = p25_acquisition_accept_frame(&acquisition,
                atomic_load_explicit(&s_decode_tune_generation, memory_order_acquire));
            p25_publish_acquisition(&acquisition, tune_status.tune_state);
            if (!same_tune) continue;
            /* only after the acquisition epoch accepts the frame, and
               with tune_status captured BEFORE decoding - a retune that landed
               mid-frame must not relabel the previous channel's observations. */
            if (ls_chandb_board_p25 && s_dsd_state.p25_frame_valid && s_dsd_state.p25_frame_tsbks &&
                tune_status.effective_center_known) {
                uint32_t hz = (uint32_t)tune_status.effective_center_hz;
                int nac = s_dsd_state.nac;
                if (s_dsd_state.p25_net_valid && s_dsd_state.p25_net_generation != net_before)
                    ls_chandb_board_p25(hz, nac, s_dsd_state.p25_tsbk_wacn,
                                        s_dsd_state.p25_tsbk_sysid, -1, -1);
                if (s_dsd_state.p25_rfss_valid && s_dsd_state.p25_rfss_generation != rfss_before)
                    ls_chandb_board_p25(hz, nac, -1, s_dsd_state.p25_rfss_sysid,
                                        s_dsd_state.p25_rfss_id, s_dsd_state.p25_rfss_site_id);
            }
            p25_tg_observed_frame(&s_dsd_state, observed_lcw_before,
                tune_status.effective_center_known ? tune_status.effective_center_hz : 0,
                (uint32_t)(esp_timer_get_time() / 1000LL));
            float pf_ms = (float)(esp_timer_get_time() - pf_t0) / 1000.0f;
            P25.dsd_decode_ms = P25.dsd_decode_ms * 0.9f + pf_ms * 0.1f;

            esp_task_wdt_reset();

            /* A sync is signal only once its NID has passed BCH. The hunt
               accepts a few symbol errors (dsd_frame_sync.c), so in noise it
               passes about one false sync a second, which processFrame then
               rejects. Counted as signal, those lit the SYNC lamp, flickered
               a random NAC onto the screen, slowed the demodulator's DC
               tracking, opened P25QUAL "calls", and - through dsd_has_sync -
               stopped the scanner on empty channels (seen on the air,
               2026-09-23: 97 "calls" in ten minutes, 59 of them noise).
               BCH alone still passes noise every 20-25 minutes, so a valid
               frame also has to be corroborated (p25_sync_confirm.h). */
            extern int dsp_has_signal_lock;
            const bool frame_ok = s_dsd_state.p25_frame_valid != 0 &&
                p25_sync_confirm_frame(&s_sync_confirm,
                    (uint16_t)s_dsd_state.nac,
                    (uint32_t)(esp_timer_get_time() / 1000LL),
                    atomic_load_explicit(&s_decode_tune_generation,
                                         memory_order_acquire));
            P25.sync_unconfirmed_total = s_sync_confirm.unconfirmed;
            P25.sync_unconfirmed_nac = s_sync_confirm.unconfirmed_nac;
            if (frame_ok) {
                P25.dsd_sync_count++;
                P25.dsd_has_sync = true;
                P25.sync_active_until_us = esp_timer_get_time() + 500000LL;
                dsp_has_signal_lock = 1;
                p25_nac_publish(&P25, (uint16_t)s_dsd_state.nac,
                                acquisition.generation, esp_timer_get_time());
                snprintf(P25.dsd_ftype, sizeof(P25.dsd_ftype), "%s", s_dsd_state.ftype);
                if (s_dsd_state.rf_mod == 0) strcpy(P25.dsd_modulation, "C4FM");
                else if (s_dsd_state.rf_mod == 1) strcpy(P25.dsd_modulation, "QPSK");
                else strcpy(P25.dsd_modulation, "GFSK");
            } else {
                dsp_has_signal_lock = 0;
                if (esp_timer_get_time() >= P25.sync_active_until_us)
                    P25.dsd_has_sync = false;
            }

            if (s_dsd_state.lasttg != 0) {
                P25.dsd_tg = s_dsd_state.lasttg;
                P25.tg_seen_us = esp_timer_get_time();
            }
            if (s_dsd_state.lastsrc != 0) {
                P25.dsd_src = s_dsd_state.lastsrc;
                P25.src_seen_us = esp_timer_get_time();
            }
            snprintf(P25.dsd_fsubtype, sizeof(P25.dsd_fsubtype), "%s", s_dsd_state.fsubtype);
            snprintf(P25.dsd_err_str, sizeof(P25.dsd_err_str), "%s", s_dsd_state.err_str);


            if (frame_ok) {
                int64_t q_now = esp_timer_get_time();
                if (!q_active) {
                    q_active    = true;
                    q_t0        = q_now;
                    q_bch_ok0   = P25.dsd_bch_ok_count;
                    q_bch_fail0 = P25.dsd_bch_fail_count;
                    q_voice0    = P25.dsd_voice_count;
                    q_under0    = audio_underruns_get();
                    q_drop0     = audio_drops_get();
                    q_rel0      = s_voice_hold.released_frames;
                    q_disc0     = s_voice_hold.discarded_frames;
                    q_muted0    = s_dsd_state.p25_enc_muted_frames;
                    q_imbe0     = s_dsd_state.imbe_frames;
                    q_clean0    = s_dsd_state.imbe_clean;
                    q_rough0    = s_dsd_state.imbe_rough;
                    q_rep0      = s_dsd_state.imbe_repeated;
                    q_emute0    = s_dsd_state.imbe_muted;
                    q_nidfix0   = s_dsd_state.p25_nid_repaired;
                    q_erase0    = s_dsd_state.imbe_erased;
                    q_essdoubt0 = s_dsd_state.p25_ess_doubted;
                    q_gate0     = s_dsd_state.imbe_gated;
                }
                q_last_sync_us = q_now;
                q_nac = P25.dsd_nac;
            }

            int64_t now_grant = esp_timer_get_time();
            /* Capture boundaries and encryption before following a grant or
               returning to control clears the decoder's call state. */
            if (s_dsd_state.p25_frame_valid &&
                (s_dsd_state.p25_frame_duid == 0 || s_dsd_state.p25_frame_duid == 3 ||
                 s_dsd_state.p25_frame_duid == 15)) {
                p25_voice_hold_end_call(&s_voice_hold);
                call_archive_end(CALL_P25, false);
            }
            if (s_dsd_state.p25_frame_valid && s_dsd_state.p25_ess_valid &&
                s_dsd_state.p25_algid != 0x80)
                call_archive_audio(CALL_P25, 0, 0, 0, false, NULL, 0);
            /* A saved SDR preference must not take the SX to a TDMA call. */
            s_grant_follower.phase1_only = P25.lora_rx && !P25.lr_iq_active;
            if (p25_receive_frame(&g_p25_scan, &s_grant_follower,
                &s_dsd_state, now_grant, p25_tune_policy_allows_grant(
                    scan_engine_active(), p25_program_survey_active_now()) &&
                    !atomic_load(&s_split_active)))
                call_archive_end(CALL_P25, false);

            int decoded = s_dsd_state.pcm_out_write;
            if (decoded > s_dsd_state.pcm_out_size) decoded = s_dsd_state.pcm_out_size;
            int n = p25_voice_hold_frame(&s_voice_hold, pcm_buf, decoded,
                s_dsd_state.pcm_out_unproven, s_dsd_state.p25_ess_valid,
                s_dsd_state.p25_algid, (uint32_t)s_dsd_state.lasttg,
                (uint32_t)(esp_timer_get_time() / 1000LL),
                s_voice_out, (int)(sizeof(s_voice_out) / sizeof(s_voice_out[0])));
            P25.p25_voice_held_total      = s_voice_hold.held_frames;
            P25.p25_voice_released_total  = s_voice_hold.released_frames;
            P25.p25_voice_discarded_total = s_voice_hold.discarded_frames;
            if (n > 0 && frame_ok && !p25_p2_enabled() &&
                s_dsd_state.p25_ess_valid && s_dsd_state.p25_algid == 0x80) {
                call_archive_audio(CALL_P25,
                    tune_status.effective_center_known ? (uint32_t)tune_status.effective_center_hz : 0,
                    s_dsd_state.lasttg ? (uint32_t)s_dsd_state.lasttg : s_grant_follower.talkgroup,
                    (uint32_t)s_dsd_state.lastsrc, true, s_voice_out, (unsigned)n);
            }
            /* Voice only from a frame that counts as signal (frame_ok): a
               noise frame BCH let through decodes to 180 ms of loud garbage,
               which on the LR2021 (voice played before its ESS) reached the
               speaker as a snap and the timeline as a call. A call on a
               channel already heard is confirmed from its first frame. */
            if (n > 0 && frame_ok) {
                p25_grant_on_voice(&s_grant_follower, now_grant);
                P25.dsd_voice_count++;
                {
                    /* A call starting: onto the decoded timeline once, not
                       once a frame. */
                    static uint32_t call_tg;
                    static int64_t call_last_us;
                    const uint32_t tg = s_dsd_state.lasttg ? (uint32_t)s_dsd_state.lasttg
                                                           : s_grant_follower.talkgroup;
                    if (tg != call_tg || now_grant - call_last_us > 2000000) {
                        ls_decoded_t ev = { .kind = LS_DECODED_P25, .address = tg, .at_us = now_grant,
                            .freq_hz = tune_status.effective_center_known ? (uint32_t)tune_status.effective_center_hz : 0,
                            .radio = P25.lora_rx ? LS_TM_RADIO_LR2021 : LS_TM_RADIO_NONE };
                        snprintf(ev.from, sizeof(ev.from), "TG %lu", (unsigned long)tg);
                        if (s_dsd_state.lastsrc) snprintf(ev.text, sizeof(ev.text), "unit %lu", (unsigned long)s_dsd_state.lastsrc);
                        ls_decoded_publish(&ev);
                    }
                    call_tg = tg;
                    call_last_us = now_grant;
                }
                P25.voice_active_until_us = esp_timer_get_time() + 500000LL;
                p25_voice_peak_note(&P25, s_voice_out, n);
                p25_net_voice(s_voice_out, n);
                if (!audio_is_muted()) {
                    if (!p25_p2_enabled()) audio_write_p25_voice(s_voice_out, n);
                    P25.audio_drops = audio_drops_get();

                    esp_task_wdt_reset();

                    static unsigned vox_count = 0;
                    if ((++vox_count % 50) == 0) {
                        sys_log(0, "VOX active +50 frames errs=%u",
                                s_dsd_state.debug_audio_errors);
                    }
                }
            }

            {
                static int prev_nac = -1, prev_tg = -1;
                static char prev_subtype[16] = {0};
                if (P25.dsd_nac != prev_nac ||
                    P25.dsd_tg  != prev_tg  ||
                    strncmp(prev_subtype, P25.dsd_fsubtype, sizeof(prev_subtype)) != 0) {
                    sys_log(0, "SYNC %s nac=%04X tg=%d %s",
                            P25.dsd_modulation, P25.dsd_nac,
                            P25.dsd_tg, P25.dsd_fsubtype);
                    /* The console too: BENCH RX shows radio A's P25 beside the waterfall. */
                    printf("P25SYNC %.4f %s nac=%04X tg=%d %s\n", s_tune_freq_hz / 1e6,
                           P25.dsd_modulation, P25.dsd_nac, P25.dsd_tg, P25.dsd_fsubtype);
                    prev_nac = P25.dsd_nac;
                    prev_tg  = P25.dsd_tg;
                    strncpy(prev_subtype, P25.dsd_fsubtype, sizeof(prev_subtype) - 1);
                    prev_subtype[sizeof(prev_subtype) - 1] = 0;
                }
            }
        } else {
            s_dsd_state.p25_frame_valid = 0;
            p25_voice_hold_tick(&s_voice_hold,
                                (uint32_t)(esp_timer_get_time() / 1000LL));
            p25_grant_on_frame(&s_grant_follower, &s_dsd_state,
                               esp_timer_get_time());
            if (esp_timer_get_time() >= P25.sync_active_until_us) {
                P25.dsd_has_sync = false;
            }
            extern int dsp_has_signal_lock;
            dsp_has_signal_lock = 0;
        }

        if (q_active) {
            int64_t q_now = esp_timer_get_time();
            if (q_now - q_last_sync_us > 1500000LL) {
                int dok   = P25.dsd_bch_ok_count   - q_bch_ok0;   if (dok   < 0) dok   = 0;
                int dfail = P25.dsd_bch_fail_count - q_bch_fail0; if (dfail < 0) dfail = 0;
                int dvox  = P25.dsd_voice_count    - q_voice0;    if (dvox  < 0) dvox  = 0;
                uint32_t dund = audio_underruns_get() - q_under0;
                uint32_t ddrp = audio_drops_get()     - q_drop0;
                int tot   = dok + dfail;
                int okpct = tot > 0 ? (dok * 100) / tot : 0;
                double dur = (double)(q_now - q_t0) / 1e6 - 1.5;
                if (dur < 0) dur = 0;
                p25_qual_rec_t qr = {
                    .nac = (uint32_t)q_nac, .dur_s = (float)dur,
                    .bch_ok = dok, .bch_fail = dfail, .ok_pct = okpct,
                    .vox = dvox, .under = dund, .drop = ddrp,
                    .dec_ms = (int)(P25.dsd_decode_ms + 0.5f),
                };
                p25_qual_push(&qr);
                /* ESP_LOGW, not sys_log: sys_log publishes EVT_LOG to
                   the event bus and NOTHING in the headless build prints that
                   to the console, so the line would be invisible on UART.
                   ESP_LOGW is what headless-p25-wifi6 used, and "P25QUAL" is
                   not in LOG_QUIET_TAGS, so it shows without a `log` command. */
                /* rel/disc/muted are IMBE frames: voice held for proof and
                   then played, held and dropped, and muted as encrypted. */
                /* imbe/clean/rough: IMBE frames decoded and how many had 0-2
                   or 6+ bits corrected; rpt/emute what the repeat rule did;
                   nidfix the NIDs taken from the call's NAC; erase the frames
                   that held symbols never received; essdoubt the ESS that said
                   encrypted and were not confirmed; gate the frames the rule
                   took out for too many fixes in c1..c6. */
                ESP_LOGW("P25QUAL",
                    "nac=%03X dur=%.1fs bchOK=%d bchFAIL=%d ok%%=%d vox=%d under=%u drop=%u dec=%dms "
                    "rel=%u disc=%u muted=%u imbe=%u clean=%u rough=%u rpt=%u emute=%u nidfix=%u erase=%u "
                    "essdoubt=%u gate=%u",
                    q_nac, dur, dok, dfail, okpct, dvox,
                    (unsigned)dund, (unsigned)ddrp, qr.dec_ms,
                    (unsigned)(s_voice_hold.released_frames - q_rel0),
                    (unsigned)(s_voice_hold.discarded_frames - q_disc0),
                    (unsigned)(s_dsd_state.p25_enc_muted_frames - q_muted0),
                    (unsigned)(s_dsd_state.imbe_frames - q_imbe0),
                    (unsigned)(s_dsd_state.imbe_clean - q_clean0),
                    (unsigned)(s_dsd_state.imbe_rough - q_rough0),
                    (unsigned)(s_dsd_state.imbe_repeated - q_rep0),
                    (unsigned)(s_dsd_state.imbe_muted - q_emute0),
                    (unsigned)(s_dsd_state.p25_nid_repaired - q_nidfix0),
                    (unsigned)(s_dsd_state.imbe_erased - q_erase0),
                    (unsigned)(s_dsd_state.p25_ess_doubted - q_essdoubt0),
                    (unsigned)(s_dsd_state.imbe_gated - q_gate0));
                q_active = false;
            }
        }

        call_archive_gate(CALL_P25,
            (uint32_t)s_radio_control.effective_center_hz, false);
        /* silence timeout runs even when sync is lost - the call
         * ended by squelch or fade, not by a decoded TDU. */
        if (p25_grant_tick(&s_grant_follower, esp_timer_get_time()))
            p25_receive_call_reset(&s_dsd_state);
        p25_grant_publish_ui();
        p25_health_publish_ui((uint32_t)(esp_timer_get_time() / 1000LL));
        (void)p25_program_survey_poll_now(
            (uint32_t)(esp_timer_get_time() / 1000LL),
            (uint32_t)P25.dsd_bch_ok_count, P25.p25_tsbk_ok_count);
        if (esp_timer_get_time() >= geo_next_us) {
            geo_next_us = esp_timer_get_time() + 1000000LL;
            (void)p25_program_geo_poll_now(
                s_grant_follower.state != P25_GRANT_ON_TRAFFIC &&
                !s_p2_owned && !scan_engine_active());
        }
    }
    esp_task_wdt_delete(NULL);
    call_archive_end(CALL_P25, false);
    s_dsd_running = false;
    atomic_store_explicit(&s_dsd_start, P25_DSD_START_IDLE,
                          memory_order_release);
}

#define P25_RADIO_OPEN_NO_MEMORY_ATTEMPTS 3

LS_COLD static ls_radio_err_t p25_radio_open(void)
{
    const ls_radio_requirements_t requirements = {
        .required_caps = LS_RADIO_RX_IQ_U8,
        .min_hz = P25_CONTROL_TUNER_MIN_HZ,
        .max_hz = P25_CONTROL_TUNER_MAX_HZ,
        .sample_rate_hz = RTL_SAMPLE_RATE,
        .iq_format = LS_RADIO_IQ_FORMAT_U8_INTERLEAVED,
        .preferred_endpoint_id = p25_split_wanted() ? LS_RADIO_ENDPOINT_RTL_USB
                                                    : ls_rsel_sdr_endpoint(LS_RSEL_P25),
    };
    ls_radio_err_t error = ls_radio_acquire("p25", &requirements, &s_session);
    if (error != LS_RADIO_OK) {
        ls_iq_control_receiver_lost(&s_radio_control, error);
        return error;
    }
    s_radio_is_rtl = requirements.preferred_endpoint_id &&
        !strcmp(requirements.preferred_endpoint_id, LS_RADIO_ENDPOINT_RTL_USB);

    const ls_radio_iq_config_t requested = {
        .center_hz = s_tune_freq_hz,
        .sample_rate_hz = RTL_SAMPLE_RATE,
        .bandwidth_hz = 0,
        .gain_mode = P25.rtl_gain_tenths == 0 ? LS_RADIO_GAIN_AUTO
                                              : LS_RADIO_GAIN_MANUAL,
        .gain_tenths_db = P25.rtl_gain_tenths,
    };
    ls_radio_iq_config_t actual;
    error = ls_iq_control_configure(&s_radio_control, s_session, &requested,
                                    &actual);
    if (error == LS_RADIO_OK) error = ls_radio_iq_start(s_session);
    if (error != LS_RADIO_OK) {
        sys_log(4, "radio open failed: %s", ls_radio_err_name(error));
        ls_radio_release(s_session);
        s_session = NULL;
        ls_iq_control_receiver_lost(&s_radio_control, error);
        return error;
    }
    ls_iq_control_set_streaming(&s_radio_control, true, LS_RADIO_OK);
    s_radio_freq_hz = actual.center_hz;
    s_radio_sample_rate_hz = actual.sample_rate_hz;
    s_radio_bandwidth_hz = actual.bandwidth_hz;
    sys_log(1, "Radio: %.4f MHz %lukSPS", actual.center_hz / 1e6,
            (unsigned long)(actual.sample_rate_hz / 1000));
    return LS_RADIO_OK;
}

/* The mesh owns the LoRa socket between sessions, so P25 asks for it, as a
   background holder that gives it to anything else that asks. Declared
   rather than included, as in app_adsb.c: weak, so a build without a mesh
   links and reports the radio as free. */
__attribute__((weak)) bool ls_mesh_radio_hold_bg(bool hold) { (void)hold; return true; }
__attribute__((weak)) bool ls_mesh_radio_wanted(void) { return false; }

static bool p25_iq_present(void)
{
    const ls_radio_requirements_t requirements = {
        .required_caps = LS_RADIO_RX_IQ_U8,
        .min_hz = P25_CONTROL_TUNER_MIN_HZ,
        .max_hz = P25_CONTROL_TUNER_MAX_HZ,
        .sample_rate_hz = RTL_SAMPLE_RATE,
        .iq_format = LS_RADIO_IQ_FORMAT_U8_INTERLEAVED,
    };
    return ls_radio_endpoint_available(&requirements);
}

/* Whether P25 should listen on the LoRa socket's chip: when it is chosen,
   or when nothing else is, as the RADIO button falls back. RAM reads only. */
static bool p25_lora_wanted(void)
{
    if (p25_split_wanted()) return false;
    /* Fitted, not bound: the mesh parks the chip when it stops, and the run
       starts it again. */
    if (strcmp(ls_lora_fitted_name(), "LR2021")
#if CONFIG_LS_TDP4_UNIVERSAL
        && ls_lora_fitted()!=LS_LORA_CHIP_SX126X
#endif
    ) return false;
    if (ls_rsel_receiver_choice(LS_RSEL_P25) == LS_RSEL_LORA) return true;
    return !p25_iq_present();
}

/* What a retune does to the decoder, whichever radio made it: the ring is
   emptied and the decoder starts its search again. */
static void owner_retuned(uint32_t f)
{
    ls_iq_control_status_t tune;
    ls_iq_control_status(&s_radio_control, &tune);
    if (s_grant_follower.state == P25_GRANT_ON_CONTROL &&
        tune.requested_center_hz == f && tune.tune_state == LS_IQ_RESULT_EFFECTIVE)
        p25_grant_set_control(&s_grant_follower, f);
}
static void p25_decoder_retuned(uint32_t f)
{
    s_tune_freq_hz = f;
    p25_spectrum_invalidate();
    dsd_ring_flush(&s_ring);
    P25.channel_generation = atomic_fetch_add_explicit(&s_decode_tune_generation, 1,
                              memory_order_release) + 1;
    P25.dsd_has_sync = false;
    P25.dsd_nac_valid = false;
    P25.sync_active_until_us = 0;
    atomic_store_explicit(&s_retuned_hz, f, memory_order_release);
    p25_owner_wake();
}

/* The former LR FSK control-channel helper is disabled. Keep the existing
 * single-SDR fallback until a separate IQ control-channel owner exists. */
static void p25_split_radio_stop(void)
{
    atomic_store(&s_split_available, false);
}
static void p25_split_radio_service(void)
{
    p25_split_radio_stop();
}

static void p25_split_owner_service(void)
{
    int64_t now = esp_timer_get_time();
    uint64_t hz = s_grant_follower.control_hz;
    if (hz != s_split.control_hz) {
        p25_split_init(&s_split, hz, now);
        atomic_store(&s_split_active, false);
        s_grant_follower.consumed_grant_valid = false;
        portENTER_CRITICAL(&s_split_lock);
        s_split_n = 0;
        portEXIT_CRITICAL(&s_split_lock);
    }
    atomic_store(&s_split_control_hz, (uint32_t)hz);
    int selection = ls_rsel_receiver_choice(LS_RSEL_P25);
    if (selection != s_split_selection) {
        if (s_split_selection >= 0) atomic_store(&s_split_override, -1);
        s_split_selection = selection;
    }
    bool was_active = s_split.active;
    bool available = atomic_load(&s_split_available);
    bool enabled = p25_split_wanted();
    bool changed = p25_split_service(&s_split, &s_grant_follower,
                                      enabled, available, now);
    atomic_store(&s_split_active, s_split.active);
    atomic_store(&s_split_voice_idle, s_split.active &&
        s_grant_follower.state == P25_GRANT_ON_CONTROL);
    if (changed) {
        s_grant_follower.consumed_grant_valid = false;
        sys_log(1, s_split.active ? "Split CC: LR2021 solid; VOICE: RTL"
                                 : "Split CC lost/unavailable; fallback to single RTL");
        if (was_active) {
            p25_receive_call_reset(&s_dsd_state);
            p25_tsbk_reset_system(&s_dsd_state);
            memcpy(s_dsd_state.p25_iden_table, s_split.cc.p25_iden_table,
                   sizeof(s_dsd_state.p25_iden_table));
            s_dsd_state.p25_net_valid = s_split.cc.p25_net_valid;
            s_dsd_state.p25_tsbk_wacn = s_split.cc.p25_tsbk_wacn;
            s_dsd_state.p25_tsbk_sysid = s_split.cc.p25_tsbk_sysid;
            s_dsd_state.p25_control_nac_valid = s_split.cc.p25_control_nac_valid;
            s_dsd_state.p25_control_nac = s_split.cc.p25_control_nac;
        }
    }
    unsigned transitions = s_grant_follower.followed_count + s_grant_follower.returned_count;
    for (;;) {
        size_t n;
        portENTER_CRITICAL(&s_split_lock);
        n = s_split_n < sizeof(s_split_stage) ? s_split_n : sizeof(s_split_stage);
        for (size_t i = 0; i < n; ++i) {
            s_split_stage[i] = s_split_queue[s_split_head];
            s_split_head = (s_split_head + 1) % sizeof(s_split_queue);
        }
        s_split_n -= n;
        if (P25.split_drops != s_split_drops) {
            s_split.collecting = false;
            s_split.sync = 0;
        }
        P25.split_drops = s_split_drops;
        portEXIT_CRITICAL(&s_split_lock);
        for (size_t i = 0; i < n; ++i)
            (void)p25_split_feed(&s_split, &g_p25_scan, &s_grant_follower,
                                  s_split_stage[i], now);
        if (!n) break;
    }
    if (transitions != s_grant_follower.followed_count + s_grant_follower.returned_count) {
        p25_receive_call_reset(&s_dsd_state);
        p25_voice_hold_end_call(&s_voice_hold);
        call_archive_end(CALL_P25, false);
    }
    P25.split_enabled = enabled;
    P25.split_available = available;
    P25.split_active = s_split.active;
    P25.split_crc_percent = s_split.crc_percent;
    P25.split_fallbacks = s_split.fallbacks;
    P25.split_recoveries = s_split.recoveries;
    P25.split_skipped = s_split.skipped;
    P25.split_site = s_split.cc.p25_rfss_site_id;
    P25.split_rfss = s_split.cc.p25_rfss_id;
    snprintf(P25.split_reason, sizeof(P25.split_reason), "%s",
        !available ? "LR unavailable/busy/out of range" :
        !s_split.active ? "LR2021 CC weak/acquiring" : p25_split_reason(s_split.reason));
}

/* The symbol capture: four dibits to a byte, a ring counted in symbols. */
#define P25_SYM_CAP_BYTES (1024u * 1024u)
#define P25_SYM_CAP_SAFE  ((P25_SYM_CAP_BYTES - 256u * 1024u) * 4u)
static uint8_t *s_sym_cap;      /* a bench verb: 1 MB from the first capture on */
static volatile uint32_t s_sym_cap_n;
static volatile bool s_sym_cap_on;

static void p25_sym_hook(int symbol, const dsd_state *st)
{
    if (!s_sym_cap_on) return;
    const unsigned d = symbol > st->center ? (symbol > st->umid ? 1u : 0u)
                                           : (symbol < st->lmid ? 3u : 2u);
    const uint32_t n = s_sym_cap_n;
    const uint32_t at = (n / 4u) % P25_SYM_CAP_BYTES;
    const unsigned sh = 6u - 2u * (n % 4u);
    s_sym_cap[at] = (uint8_t)((s_sym_cap[at] & ~(3u << sh)) | (d << sh));
    s_sym_cap_n = n + 1;
}

LS_COLD void p25_sym_capture_start(void)
{
    s_sym_cap_on = false;
    s_sym_cap_n = 0;
    if (!s_sym_cap) s_sym_cap = ls_mem_plain(heap_caps_malloc(P25_SYM_CAP_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!s_sym_cap) return;
    dsd_symbol_hook = p25_sym_hook;
    s_sym_cap_on = true;
}

void p25_sym_capture_stop(void) { s_sym_cap_on = false; }

#define P25_IMBE_CAP_RECS 16384u                        /* five minutes of voice */
#define P25_IMBE_CAP_SAFE (P25_IMBE_CAP_RECS - 2048u)
static uint8_t *s_imbe_cap;
static volatile uint32_t s_imbe_cap_n;
static volatile bool s_imbe_cap_on;
static int64_t s_imbe_cap_t0;

static void p25_imbe_hook(const uint8_t imbe88[11], int how, const dsd_state *st)
{
    if (!s_imbe_cap_on) return;
    uint8_t *r = &s_imbe_cap[(s_imbe_cap_n % P25_IMBE_CAP_RECS) * P25_IMBE_REC];
    memcpy(r, imbe88, 11);
    r[11] = (uint8_t)(how | (st->imbe_frame_erased ? 4 : 0));
    r[12] = (uint8_t)st->errs;
    r[13] = (uint8_t)st->errs2;
    const uint32_t t = (uint32_t)((esp_timer_get_time() - s_imbe_cap_t0) / 10000);
    r[14] = (uint8_t)(t >> 8);
    r[15] = (uint8_t)t;
    s_imbe_cap_n++;
}

LS_COLD void p25_imbe_capture_start(void)
{
    s_imbe_cap_on = false;
    s_imbe_cap_n = 0;
    if (!s_imbe_cap) s_imbe_cap = ls_mem_plain(heap_caps_malloc(P25_IMBE_CAP_RECS * P25_IMBE_REC, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!s_imbe_cap) return;
    s_imbe_cap_t0 = esp_timer_get_time();
    dsd_imbe_hook = p25_imbe_hook;
    s_imbe_cap_on = true;
}

void p25_imbe_capture_stop(void) { s_imbe_cap_on = false; }

LS_COLD void p25_imbe_capture_info(p25_imbe_capture_info_t *out)
{
    out->on = s_imbe_cap_on;
    out->frames = s_imbe_cap_n;
    out->oldest = out->frames > P25_IMBE_CAP_SAFE ? out->frames - P25_IMBE_CAP_SAFE : 0;
}

bool p25_imbe_capture_read(uint32_t at, uint8_t *out, uint32_t n)
{
    const uint32_t end = s_imbe_cap_n;
    if (at > end || n > end - at || end - at > P25_IMBE_CAP_SAFE) return false;
    for (uint32_t i = 0; i < n; i++)
        memcpy(out + i * P25_IMBE_REC, &s_imbe_cap[((at + i) % P25_IMBE_CAP_RECS) * P25_IMBE_REC], P25_IMBE_REC);
    return true;
}

LS_COLD void p25_sym_capture_info(p25_sym_capture_info_t *out)
{
    out->on = s_sym_cap_on;
    out->symbols = s_sym_cap_n;
    out->oldest = out->symbols > P25_SYM_CAP_SAFE ? (out->symbols - P25_SYM_CAP_SAFE + 3u) & ~3u : 0;
}

bool p25_sym_capture_read(uint32_t at, uint8_t *out, uint32_t n)
{
    const uint32_t end = s_sym_cap_n;
    if (at % 4u || at > end || n > end - at || end - at > P25_SYM_CAP_SAFE) return false;
    for (uint32_t i = 0; i < (n + 3u) / 4u; i++)
        out[i] = s_sym_cap[(at / 4u + i) % P25_SYM_CAP_BYTES];
    return true;
}

/* LR2021 P25 has one receive path: sustained raw IQ. Legacy false requests
 * are rejected; saved FSK preferences are ignored at registration. */
static atomic_bool s_lr_iq_requested = true;
/* Pager's legacy sign-stream probe shared these cached gain settings. Preserve
 * that probe without retaining any P25 FSK receiver or classifier. */
static p25_lr_cfg_t s_pager_legacy_gain;
void p25_lr_get_cfg(p25_lr_cfg_t *out) { *out = s_pager_legacy_gain; }
LS_COLD bool p25_lr_iq_select(bool enabled)
{
    if (!enabled || strcmp(ls_lora_fitted_name(), "LR2021")) return false;
    P25.lr_iq_requested = true;
    return true;
}

#include "p25_lr_iq_run.inc"

static void p25_rx_task(void *arg)
{
    (void)arg;
    bool p2_was_enabled=false;

    dsp_init(&s_dsp);
    {
        p25_cqpsk_config_t config;
        p25_cqpsk_control_status(&s_cqpsk_control, &config, NULL, NULL);
        (void)dsp_set_cqpsk_loops(&s_dsp, &config);
        p25_cqpsk_control_applied(&s_cqpsk_control, &config, 0);
        P25.cqpsk_timing_gain = config.timing_gain;
        P25.cqpsk_carrier_gain = config.carrier_gain;
    }

    int stored = settings_get_p25_demod();
    p25_demod_control_init(&s_demod_control, stored,
                           (uint32_t)(esp_timer_get_time() / 1000LL),
                           (uint32_t)P25.dsd_bch_ok_count,
                           P25.p25_tsbk_ok_count);
    demod_mode_t start_mode = s_demod_control.active;
    dsp_set_mode(&s_dsp, start_mode);
    P25.demod_gain = p25_demod_output_gain(start_mode, P25.demod_invert);
    dsp_set_gain(&s_dsp, P25.demod_gain);
    sys_log(1, "DSP mode: %s", p25_demod_control_name(&s_demod_control));
    memset(&s_ring, 0, sizeof(s_ring));
    P25.ring_size = DSD_SAMPLE_RING_SIZE;

    s_iq_buf = ls_mem_plain(heap_caps_malloc(P25_IQ_BLOCK_BYTES, MALLOC_CAP_SPIRAM));
    if (!s_iq_buf) s_iq_buf = malloc(P25_IQ_BLOCK_BYTES);
    if (!s_iq_buf) {
        sys_log(4, "OOM rx buffer");
        s_rx_running = false;
        p25_health_set_running(false);

        s_app_active = false;
        ls_static_task_park();   /* never vTaskDelete(NULL): ls_static_task.h */
        return;
    }
    sys_log(1, "RX buf OK %d bytes heap=%lu",
            P25_IQ_BLOCK_BYTES, (unsigned long)esp_get_free_heap_size());

    /**/
    static EXT_RAM_BSS_ATTR int16_t audio_buf[8192];

    ESP_LOGW("P25DBG", "pre-decode-task: free_int=%u largest_int=%u "
                        "free_dma=%u largest_dma=%u free_psram=%u",
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_DMA),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_DMA),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));

    for (int i = 0; i < 200 && s_dsd_running; i++) vTaskDelay(pdMS_TO_TICKS(10));
    if (s_dsd_running) { ESP_LOGE("P25DBG", "prev dsd_decode still alive; skipping"); }
    dsd_abort = 0;
    P25.dsd_buffers_ok = false;
    atomic_store_explicit(&s_dsd_start, P25_DSD_START_PENDING,
                          memory_order_release);
    /* LR2021 raw IQ keeps its capture on core 0 at the top priority, waking every
       400 us; there the decoder fell behind and its ring overflowed every ~2 s.
       A second LR2021 (radio B) changes that: its I/Q capture takes 46% of core 1
       at priority 21, and with P25's demod there the decoder got 20% and dropped
       a sixth of every call, while core 0 sat 44% idle. */
    /* 2026-12-07, one LR2021 (rc9): with both P25 tasks on core 1 the core
       had no idle left (p25_rx 45-55%, dsd 12-17%, map worker 10-30%, screen
       10-30%) and P25's I/Q queue overflowed 2-6 times a second, each one a
       decoder reset, while core 0 sat 35-40% idle. The decoder goes to core 0
       on every board now; the front end stays on core 1. */
    bool lr_single = !strcmp(ls_lora_fitted_name(), "LR2021");
#if CONFIG_LS_LRB
    if (lrb_ready()) lr_single = false;
#endif
    /* 2026-12-09, one LR2021 on the wide route: the 576k capture (wf_iq_rx,
       core 0, priority 24) left the decoder on core 0 a third of what it
       needed; 28k of 48k samples a second dropped, IDLE0 tripped the task
       watchdog, while core 1 sat 53% idle (the direct front end since 12-08).
       On one LR2021 the decoder goes back to core 1, under the wide route's
       owner task (wf_iq, priority 10) and over the screen and the front end. */
    const BaseType_t decoder_core = lr_single ? 1 : 0;
    const UBaseType_t decoder_prio = lr_single ? 9 : 10;
    /* p25_rx shares core 1 with the screen (ls_tui, priority 4). At 10 it took
       all of it on an LR2021 and keys waited for its gaps. At the screen's
       priority (rc7) they time-sliced and keys still lagged. One below the
       screen, the screen runs the moment it wants to and the front end takes
       everything it leaves (it sleeps between frames). */
    if (lr_single) vTaskPrioritySet(NULL, 3);
    bool decoder_created = !s_dsd_running && ls_radio_decode_worker_start(
        dsd_decoder_task, "dsd_decode", decoder_prio, decoder_core);
    if (!decoder_created) {
        atomic_store_explicit(&s_dsd_start, P25_DSD_START_FAILED,
                              memory_order_release);
    }
    ESP_LOGW("P25DBG", "dsd_decode create=%s stack=%u shared; "
                        "free_int=%u largest_int=%u free_dma=%u largest_dma=%u",
             decoder_created ? "OK" : "FAILED",
             (unsigned)LS_RADIO_DECODE_STACK_BYTES,
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_DMA),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_DMA));

    for (int i = 0;
         i < 200 && atomic_load_explicit(&s_dsd_start,
                                         memory_order_acquire) ==
                        P25_DSD_START_PENDING;
         ++i)
        vTaskDelay(pdMS_TO_TICKS(10));
    if (atomic_load_explicit(&s_dsd_start, memory_order_acquire) !=
        P25_DSD_START_READY) {
        /* the old path logged a NULL decoder handle and then marked
         * RX running anyway.  Make task/decoder allocation failure visible
         * through receiver status and leave no IQ-only zombie behind. */
        s_app_active = false;
        dsd_abort = 1;
        ls_iq_control_receiver_lost(&s_radio_control,
                                    LS_RADIO_ERR_NO_MEMORY);
        sys_log(4, "P25 decoder task unavailable - not receiving");
        (void)ls_radio_decode_worker_release(200, 10);
        heap_caps_free(s_iq_buf);
        s_iq_buf = NULL;
        s_rx_running = false;
        p25_health_set_running(false);
        ls_static_task_park();   /* never vTaskDelete(NULL): ls_static_task.h */
        return;
    }
    sys_log(1, "IQ read loop starting");

    int read_errors = 0;
    unsigned no_memory_open_attempts = 0;
    ls_radio_err_t terminal_radio_error = LS_RADIO_OK;
    uint32_t iq_bucket = 0, audio_bucket = 0;
    int64_t stats_ts = esp_timer_get_time();
    int64_t last_yield = stats_ts;
    int64_t last_choice_us = stats_ts;

    while (s_app_active) {
        /* UI and profile workers only publish commands.  The RX owner drains
         * this latch here, between complete input blocks. */
        p25_apply_cqpsk_request();
        if (s_session && p25_split_wanted() && !s_radio_is_rtl) {
            (void)ls_radio_iq_stop(s_session);
            ls_radio_release(s_session);
            s_session = NULL;
            s_radio_freq_hz = 0;
            ls_iq_control_receiver_lost(&s_radio_control, LS_RADIO_ERR_STOPPED);
        }
        p25_split_radio_service();
        if (!s_session && p25_lora_wanted()) {
            p25_lr_iq_run();
            continue;
        }
        /* On to the SDR: a LoRa-chip request still queued from the last
           pass would keep MeshCore paused for the whole session. */
        if (P25.lora_wait) ls_mesh_radio_hold_bg(false);
        P25.lora_wait = false;
        if (!s_session) {
            ls_radio_err_t open_error = p25_radio_open();
            if (open_error != LS_RADIO_OK) {
                if (open_error == LS_RADIO_ERR_NO_MEMORY &&
                    ++no_memory_open_attempts >=
                        P25_RADIO_OPEN_NO_MEMORY_ATTEMPTS) {
                    /* a permanent cold-entry allocation failure used
                     * to retune/reconfigure/log every ~405 ms forever.  Bound
                     * this app entry; leaving and reentering creates a fresh
                     * attempt after other modes have released their owners. */
                    terminal_radio_error = open_error;
                    sys_log(4, "radio start stopped after %u no-memory attempts; reenter P25 to retry",
                            no_memory_open_attempts);
                    s_app_active = false;
                    break;
                }
                if (open_error != LS_RADIO_ERR_NO_MEMORY)
                    no_memory_open_attempts = 0;
                vTaskDelay(pdMS_TO_TICKS(100));
                continue;
            }
            no_memory_open_attempts = 0;
            p25_iq_capture_receiver(true);
        }
        if (SCAN.request_scan) {
            p25_iq_capture_interrupt(P25_IQ_CAPTURE_TUNE_CHANGED);
            SCAN.request_scan = false;
            uint32_t restored_hz = scanner_run_sweep(s_session,
                                                       &s_app_active);
            if (restored_hz) {
                s_radio_freq_hz = restored_hz;
                p25_spectrum_invalidate();
            }
        }
        if (SCAN.request_tune && SCAN.peak_freq > 0) {
            p25_iq_capture_interrupt(P25_IQ_CAPTURE_TUNE_CHANGED);
            SCAN.request_tune = false;
            s_tune_freq_hz = SCAN.peak_freq;
            uint64_t actual_hz = 0;
            ls_radio_err_t error = ls_radio_iq_retune(
                s_session, s_tune_freq_hz, false, &actual_hz);
            if (error != LS_RADIO_OK)
                sys_log(4, "Tune failed: %s", ls_radio_err_name(error));
            else
                s_radio_freq_hz = (uint32_t)actual_hz;
            p25_spectrum_invalidate();
            vTaskDelay(pdMS_TO_TICKS(10));
            sys_log(1, "Tuned: %.4f MHz", s_tune_freq_hz / 1e6);
        }

        ls_iq_control_request_t radio_request = {0};
        if (ls_iq_control_take(&s_radio_control, &radio_request) &&
            (radio_request.flags & LS_IQ_CONTROL_TUNE)) {
            uint32_t f = radio_request.center_hz;
            /**/
            if (f != s_radio_freq_hz) {
                p25_iq_capture_interrupt(P25_IQ_CAPTURE_TUNE_CHANGED);
                s_tune_freq_hz = f;
                ls_radio_err_t error = ls_iq_control_apply_tune(
                    &s_radio_control, s_session, &radio_request);
                ls_iq_control_status_t radio_status;
                ls_iq_control_status(&s_radio_control, &radio_status);
                if (error != LS_RADIO_OK)
                    sys_log(4, "Tune failed: %s", ls_radio_err_name(error));
                else if (radio_status.effective_center_known)
                    s_radio_freq_hz =
                        (uint32_t)radio_status.effective_center_hz;
                /* if the follower is on control, a retune request
                 * either came from the user (adopt as new control) or came
                 * from the follower's own return-to-control (target is
                 * already control_hz, so this is a no-op). If the follower
                 * is on traffic, this retune is the follower moving to a
                 * grant, so we must not touch control_hz. */
                p25_decoder_retuned(f);
                sys_log(1, "Tuned: %.4f MHz", f / 1e6);
            } else {
                /* suppressing a redundant hardware retune must still
                 * complete the request. Leaving it PENDING made the carrier
                 * scanner remain in STARTING even though the endpoint was
                 * already at the requested frequency. */
                ls_iq_control_note_tune_result(
                    &s_radio_control, f, LS_RADIO_OK, s_radio_freq_hz);
            }
        }

        if ((radio_request.flags & LS_IQ_CONTROL_GAIN) != 0) {
            p25_iq_capture_interrupt(P25_IQ_CAPTURE_CONFIG_CHANGED);
            int gain = radio_request.gain_tenths_db;
            /* Zero IS auto - the config above turns it into
               LS_RADIO_GAIN_AUTO and the log line below already says "(AGC)".
               This was an unconditional false, so the flag reported AGC off
               even while the tuner was running it, and nothing could ever
               turn the lamp on. */
            p25_agc_on = (gain == 0);
            P25.rtl_gain_tenths = gain;
            ls_radio_err_t error = ls_iq_control_apply_gain(
                &s_radio_control, s_session, &radio_request);
            if (error != LS_RADIO_OK)
                sys_log(4, "Gain failed: %s", ls_radio_err_name(error));
            sys_log(1, "RTL gain: %.1f dB%s", gain / 10.0f, gain == 0 ? " (AGC)" : "");
        }

        if (s_dsp.mode == DEMOD_FSK4_TRACKING) {
            static int64_t last_sync_us = 0;
            static int reset_check_count = 0;
            if (P25.dsd_has_sync) last_sync_us = esp_timer_get_time();
            if (++reset_check_count >= 100) {
                reset_check_count = 0;
                int64_t now_us = esp_timer_get_time();
                if ((now_us - last_sync_us) >= 3000000LL)
                    dsp_fsk4_reset_tracker(&s_dsp);
            }
        }

        if (!s_app_active) break;

        /* Keep the endpoint leased for the next grant, but stop USB IQ and
         * DSP work between calls. The LR control stream keeps running above. */
        if (atomic_load(&s_split_voice_idle)) {
            if (!s_split_iq_stopped) {
                ls_radio_err_t e = ls_radio_iq_stop(s_session);
                if (e == LS_RADIO_OK) {
                    s_split_iq_stopped = true;
                    ls_iq_control_set_streaming(&s_radio_control, false, e);
                    P25.iq_bytes_sec = P25.audio_samples_sec = 0;
                    P25.iq_level = 0;
                    iq_bucket = audio_bucket = 0;
                }
            }
            vTaskDelay(pdMS_TO_TICKS(5));
            continue;
        }
        if (s_split_iq_stopped) {
            ls_radio_err_t e = ls_radio_iq_start(s_session);
            ls_iq_control_set_streaming(&s_radio_control, e == LS_RADIO_OK, e);
            if (e != LS_RADIO_OK) {
                ls_radio_release(s_session);
                s_session = NULL;
                s_radio_freq_hz = 0;
                atomic_store(&s_split_available, false);
            }
            s_split_iq_stopped = false;
            if (e != LS_RADIO_OK) continue;
        }

        bool full = true;
        int got = 0;
        while (full && got < P25_IQ_BLOCK_BYTES) {
            if (!s_app_active || !s_session) { full = false; break; }
            size_t part = 0;
            ls_radio_err_t error = ls_radio_iq_read(
                s_session, &s_iq_buf[got], P25_IQ_BLOCK_BYTES - got,
                P25_READ_TIMEOUT_MS, &part);
            if (error == LS_RADIO_OK) { got += (int)part; continue; }
            if (error == LS_RADIO_ERR_TIMEOUT) {
                if (p25_p2_enabled()) p25_p2_stop();
                continue;
            }
            if (p25_p2_enabled()) p25_p2_stop();
            p25_iq_capture_interrupt(P25_IQ_CAPTURE_GAP);
            P25.read_errors_total++;
            if (++read_errors > 50 || error == LS_RADIO_ERR_DISCONNECTED) {
                full = false;
                read_errors = 0;
                if (error == LS_RADIO_ERR_DISCONNECTED) {
                    p25_iq_capture_receiver(false);
                    ls_iq_control_receiver_lost(&s_radio_control, error);
                    ls_radio_release(s_session);
                    s_session = NULL;
                    s_radio_freq_hz = 0;
                }
            }
        }

        if (full && got >= P25_IQ_BLOCK_BYTES) {
            read_errors = 0;
            iq_bucket += P25_IQ_BLOCK_BYTES;

            if (p25_iq_capture_collecting()) {
                ls_iq_control_status_t actual;
                ls_iq_control_status(&s_radio_control, &actual);
                p25_iq_capture_meta_t meta = {
                    .frequency_hz = s_radio_freq_hz,
                    .sample_rate_hz = s_radio_sample_rate_hz,
                    .bandwidth_hz = s_radio_bandwidth_hz,
                    .tune_generation = atomic_load_explicit(
                        &s_decode_tune_generation, memory_order_acquire),
                    .gain_tenths = actual.effective_gain_known ?
                        actual.effective_gain_tenths_db : INT32_MIN,
                    .demod_mode = s_dsp.mode,
                    .demod_gain = s_dsp.demod_gain,
                    .now_ms = (uint32_t)(esp_timer_get_time() / 1000LL),
                };
                p25_iq_capture_feed(s_iq_buf, P25_IQ_BLOCK_BYTES, &meta);
            }

            /**/
            if (scan_engine_active()) {
                uint32_t sum = 0;
                uint32_t cnt = 0;
                for (int i = 0; i + 1 < P25_IQ_BLOCK_BYTES; i += 8) {
                    int di = (int)s_iq_buf[i]     - 128;
                    int dq = (int)s_iq_buf[i + 1] - 128;
                    int a = di < 0 ? -di : di;
                    int b = dq < 0 ? -dq : dq;
                    sum += (uint32_t)(a + b);
                    cnt++;
                }
                p25_rx_power = cnt ? ((float)sum / (float)cnt) / 254.0f : 0.0f;
            }

            {
                int peak_fast = 0;
                for (int i = 0; i + 1 < P25_IQ_BLOCK_BYTES; i += 8) {
                    int di = (int)s_iq_buf[i]     - 128;
                    int dq = (int)s_iq_buf[i + 1] - 128;
                    int a = di < 0 ? -di : di;
                    int b = dq < 0 ? -dq : dq;
                    if (a > peak_fast) peak_fast = a;
                    if (b > peak_fast) peak_fast = b;
                }
                float lvl = (float)peak_fast / 127.5f;

                P25.iq_level = P25.iq_level * 0.6f + lvl * 0.4f;
            }

            {
                static int64_t last_iqr_us = 0;
                int64_t tnow_iqr = esp_timer_get_time();
                if (tnow_iqr - last_iqr_us > 1000000LL) {
                    last_iqr_us = tnow_iqr;
                    p25_iq_probe_t probe;
                    p25_acquisition_probe_iq(&probe, s_iq_buf, P25_IQ_BLOCK_BYTES);
                    portENTER_CRITICAL(&s_acquisition_lock);
                    s_acquisition_status.iq = probe;
                    s_acquisition_status.iq_updated_ms = (uint32_t)(tnow_iqr / 1000LL);
                    portEXIT_CRITICAL(&s_acquisition_lock);
#if DIAG_UART_ENABLE
                    uint32_t sum_i = 0, sum_q = 0;
                    uint64_t sumsq = 0;
                    uint8_t  umin = 255, umax = 0;
                    int      peak_dev = 0;
                    const int half_n = P25_IQ_BLOCK_BYTES / 2;
                    for (int i = 0; i < P25_IQ_BLOCK_BYTES; i += 2) {
                        uint8_t ui = s_iq_buf[i];
                        uint8_t uq = s_iq_buf[i + 1];
                        if (ui < umin) umin = ui;
                        if (ui > umax) umax = ui;
                        if (uq < umin) umin = uq;
                        if (uq > umax) umax = uq;
                        sum_i += ui;
                        sum_q += uq;
                        int di = (int)ui - 128;
                        int dq = (int)uq - 128;
                        int adi = di < 0 ? -di : di;
                        int adq = dq < 0 ? -dq : dq;
                        if (adi > peak_dev) peak_dev = adi;
                        if (adq > peak_dev) peak_dev = adq;
                        sumsq += (uint64_t)(di * di) + (uint64_t)(dq * dq);
                    }
                    float mean_i = (float)sum_i / (float)half_n - 128.0f;
                    float mean_q = (float)sum_q / (float)half_n - 128.0f;
                    float ms = (float)sumsq / (float)(2 * half_n);
                    float rms_norm = sqrtf(ms) / 127.5f;
                    float peak_norm = (float)peak_dev / 127.5f;

                    int rms_mmm  = (int)(rms_norm  * 1000.0f + 0.5f);
                    int peak_mmm = (int)(peak_norm * 1000.0f + 0.5f);
                    diag_line("IQR",
                        "umin=%u umax=%u peak=%d.%03d rms=%d.%03d "
                        "mean_i=%+.2f mean_q=%+.2f n=%d",
                        (unsigned)umin, (unsigned)umax,
                        peak_mmm / 1000, peak_mmm % 1000,
                        rms_mmm  / 1000, rms_mmm  % 1000,
                        (double)mean_i, (double)mean_q, half_n);
#endif
                }
            }

            /* fold a bounded snapshot from this already-owned IQ
             * block.  The producer performs one FFT per eight blocks only
             * while SIGNAL is visible; it accepts traffic-channel samples
             * without starting the tuner sweep that would steal a call. */
            (void)p25_spectrum_feed_iq(
                P25_SPECTRUM_OWNER_RX, s_iq_buf, P25_IQ_BLOCK_BYTES,
                s_radio_freq_hz,
                s_radio_sample_rate_hz ? s_radio_sample_rate_hz
                                       : RTL_SAMPLE_RATE,
                s_radio_bandwidth_hz,
                P25.grant_on_traffic,
                (uint32_t)(esp_timer_get_time() / 1000LL));

            bool p2_now=p25_p2_enabled();
            if(p2_now!=p2_was_enabled) {
                dsd_ring_flush(&s_ring);
                P25.channel_generation = atomic_fetch_add_explicit(&s_decode_tune_generation, 1,
                                          memory_order_release) + 1;
                P25.dsd_nac_valid = false;
                p2_was_enabled=p2_now;
            }
            if (!p2_now && s_dsp.phase2) {
                s_dsp.phase2=false;
                dsp_set_mode(&s_dsp,s_demod_control.active);
                p25_apply_demod_mode(s_demod_control.active);
                P25.channel_generation = atomic_fetch_add_explicit(&s_decode_tune_generation, 1,
                                          memory_order_release) + 1;
                P25.dsd_nac_valid = false;
                p25_p2_stop();
            }
            int na = 0;
            if (!p25_p2_rx(&s_dsp,s_iq_buf,P25_IQ_BLOCK_BYTES,s_radio_freq_hz,
                           s_dsd_state.p25_tsbk_wacn,s_dsd_state.p25_tsbk_sysid,
                           (uint16_t)s_dsd_state.nac))
                na = dsp_process_iq(&s_dsp, s_iq_buf, P25_IQ_BLOCK_BYTES, audio_buf, 8192);
            audio_bucket += na;
            /* DMR is 4FSK at this rate too; it times its own symbols off the
               same discriminator output. Passive: it steers nothing. */
            if (na > 0 && s_dsp.mode == DEMOD_C4FM && !s_dsp.phase2) {
                dmr_watch_samples(audio_buf, na);
                nxdn_samples(audio_buf, na);
            }
            /* Every pass, fed or not: a pass with no DMR samples is what
               ages a call out and closes its recording. */
            dmr_app_tick();

            uint32_t ring_drops = 0;
            for (int i = 0; i < na; i++)
                if (!dsd_ring_push(&s_ring, audio_buf[i])) ring_drops++;
            if (ring_drops) {
                portENTER_CRITICAL(&s_acquisition_lock);
                s_acquisition_status.ring_drops += ring_drops;
                portEXIT_CRITICAL(&s_acquisition_lock);
            }
        }

        P25.read_errors = read_errors;
        P25.ring_fill = dsd_ring_available(&s_ring);

        int64_t now = esp_timer_get_time();

        bool in_call = p25_demod_call_active(
                           s_dsd_state.lastp25type,
                           now < P25.voice_active_until_us);
        if (!p25_p2_enabled() && p25_demod_control_feed(&s_demod_control,
                                   full && got >= P25_IQ_BLOCK_BYTES
                                       ? P25_IQ_BLOCK_BYTES / 2 : 0,
                                   s_radio_sample_rate_hz,
                                   (uint32_t)P25.dsd_bch_ok_count,
                                   P25.p25_tsbk_ok_count,
                                   in_call)) {

            p25_apply_demod_mode(s_demod_control.active);
            sys_log(1,
                    "AUTO %s C4FM NID=%lu TSBK=%lu score=%d; "
                    "CQPSK NID=%lu TSBK=%lu score=%d",
                    p25_demod_control_name(&s_demod_control),
                    (unsigned long)s_demod_control.c4fm_nids,
                    (unsigned long)s_demod_control.c4fm_tsbks,
                    s_demod_control.c4fm_score,
                    (unsigned long)s_demod_control.cqpsk_nids,
                    (unsigned long)s_demod_control.cqpsk_tsbks,
                    s_demod_control.cqpsk_score);
        }
        p25_publish_demod();
        if (now - stats_ts > 1000000LL) {
            P25.iq_bytes_sec = iq_bucket;
            P25.audio_samples_sec = audio_bucket;
            P25.iq_bytes_total += iq_bucket;
            iq_bucket = 0; audio_bucket = 0; stats_ts = now;
            int cpu0 = 0, cpu1 = 0;
            if (ls_cpu_busy(&cpu0, &cpu1)) {
                s_health_cpu_valid = true;
                s_health_cpu0 = (uint8_t)cpu0;
                s_health_cpu1 = (uint8_t)cpu1;
            }
            s_health_internal_free =
                (uint32_t)heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
            s_health_internal_largest =
                (uint32_t)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL);
            s_health_psram_free =
                (uint32_t)heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
        }

        {
            static int64_t last_hb_us = 0;
            if (!P25.dsd_has_sync && (now - last_hb_us) > 10000000LL) {
                last_hb_us = now;
                sys_log(0, "alive: iq=%d%% ring=%d/%d gain=%d.%d sweeps=%d",
                        (int)(P25.iq_level * 100.0f + 0.5f),
                        P25.ring_fill, P25.ring_size,
                        P25.rtl_gain_tenths / 10, P25.rtl_gain_tenths % 10,
                        SCAN.sweep_count);
            }
        }

        if (read_errors > 20) {
            if (s_app_active) sys_log(4, "Read errors, pause 2s");
            vTaskDelay(pdMS_TO_TICKS(2000));
            read_errors = 0;
        }

        /* The LoRa chip chosen while the SDR runs: give the dongle back and
           let the top of the loop start the chip. */
        if (s_session && now - last_choice_us > 500000) {
            last_choice_us = now;
            if (ls_rsel_receiver_choice(LS_RSEL_P25) == LS_RSEL_LORA && p25_lora_wanted()) {
                sys_log(1, "%s chosen, leaving the SDR", ls_lora_chip_name());
                p25_iq_capture_receiver(false);
                (void)ls_radio_iq_stop(s_session);
                ls_radio_release(s_session);
                s_session = NULL;
                s_radio_freq_hz = 0;
                ls_iq_control_receiver_lost(&s_radio_control, LS_RADIO_ERR_STOPPED);
                continue;
            }
        }

        if (now - last_yield > 25000) { last_yield = now; vTaskDelay(1); }
    }

    p25_split_radio_stop();
    p25_iq_capture_receiver(false);
    /* A request still queued for the LoRa chip goes with the task. */
    ls_mesh_radio_hold_bg(false);
    P25.lora_wait = false;
    if (s_session) {
        (void)ls_radio_iq_stop(s_session);
    }
    ls_iq_control_receiver_lost(
        &s_radio_control, terminal_radio_error == LS_RADIO_OK
                              ? LS_RADIO_ERR_STOPPED
                              : terminal_radio_error);

    for (int i = 0; i < 300 && s_dsd_running; i++) vTaskDelay(pdMS_TO_TICKS(10));
    /* This task is the DMR archive input's only writer: close it here. */
    dmr_app_stop();
    heap_caps_free(s_iq_buf);
    s_iq_buf = NULL;
    p25_p2_stop();
    p25_p2_enable(false);
    s_rx_running = false;
    p25_health_set_running(false);
    ls_static_task_park();   /* never vTaskDelete(NULL): ls_static_task.h */
}

LS_COLD static void p25_on_enter(void)
{
    call_archive_init();
    dmr_voice_set_bp_key(settings_get_dmr_bp_key());
    dmr_app_set_voice(settings_get_dmr_voice());
    portENTER_CRITICAL(&s_acquisition_lock);
    memset(&s_acquisition_status, 0, sizeof(s_acquisition_status));
    portEXIT_CRITICAL(&s_acquisition_lock);
    if (s_app_active) return;

    if (s_rx_running || s_dsd_running) {
        for (int i = 0; i < 200 && (s_rx_running || s_dsd_running); i++)
            vTaskDelay(pdMS_TO_TICKS(10));
        if (s_rx_running || s_dsd_running) {
            sys_log(4, "P25 enter refused: previous tasks still running "
                       "(rx=%d dsd=%d)", s_rx_running, s_dsd_running);
            return;
        }
    }
    if (s_session) {
        ls_radio_release(s_session);
        s_session = NULL;
        s_radio_freq_hz = 0;
    }

    s_setup_task = xTaskGetCurrentTaskHandle();
    s_owner_task = NULL;
    atomic_store_explicit(&s_retuned_hz, 0, memory_order_release);
    atomic_store_explicit(&s_owner_wake, false, memory_order_release);
    s_owner_interrupted = false;
    const app_t *cur = app_current();
    p25_entry_settings_t entry_settings;
    esp_err_t entry_settings_err = p25_entry_settings_load(
        cur, s_tune_freq_hz, &entry_settings);
    if (entry_settings_err != ESP_OK) {
        sys_log(4, "P25 settings unavailable (%d); using defaults",
                (int)entry_settings_err);
    }

    diag_init();
    p25_health_init();
    s_health_cpu_valid = false;
    s_health_cpu0 = 0;
    s_health_cpu1 = 0;
    s_health_internal_free =
        (uint32_t)heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    s_health_internal_largest =
        (uint32_t)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL);
    s_health_psram_free =
        (uint32_t)heap_caps_get_free_size(MALLOC_CAP_SPIRAM);

    P25.dsd_has_sync       = false;
    P25.dsd_nac            = 0;
    P25.dsd_nac_valid      = false;
    P25.dsd_tg             = 0;
    P25.dsd_src            = 0;
    P25.nac_seen_us        = 0;
    P25.tg_seen_us         = 0;
    P25.src_seen_us        = 0;
    P25.dsd_ftype[0]       = 0;
    P25.dsd_fsubtype[0]    = 0;
    P25.dsd_err_str[0]     = 0;
    P25.dsd_modulation[0]  = 0;
    P25.iq_level           = 0;
    P25.read_errors        = 0;
    P25.read_errors_total  = 0;
    P25.ring_fill          = 0;
    P25.iq_bytes_sec       = 0;
    P25.audio_samples_sec  = 0;
    P25.voice_active_until_us = 0;
    P25.demod_auto         = true;
    P25.demod_locked       = false;
    P25.demod_active       = DEMOD_C4FM;
    P25.demod_c4fm_nids    = 0;
    P25.demod_c4fm_tsbks   = 0;
    P25.demod_cqpsk_nids   = 0;
    P25.demod_cqpsk_tsbks  = 0;
    P25.demod_reacquires   = 0;
    P25.demod_timing       = 0.0f;
    P25.demod_carrier_hz   = 0.0f;
    {
        p25_cqpsk_config_t config = entry_settings.cqpsk;
        p25_cqpsk_control_init(&s_cqpsk_control, &config);
        P25.cqpsk_timing_gain = config.timing_gain;
        P25.cqpsk_carrier_gain = config.carrier_gain;
        P25.cqpsk_config_pending = false;
    }

    P25.demod_gain = p25_demod_output_gain(DEMOD_C4FM, P25.demod_invert);

    {
        int saved = entry_settings.gain_tenths;

        P25.rtl_gain_tenths = (saved >= 0) ? saved : P25_STRONG_SIGNAL_GAIN;
    }
    P25.sync_beep_enabled  = false;

    scanner_init();
    p25_spectrum_init();
    ls_iq_control_reset(&s_radio_control);
    if (scan_engine_decoder_handoff()) audio_out_reprime();
    else audio_out_reset();

    uint32_t freq = entry_settings.freq_hz;
    if (freq) s_tune_freq_hz = freq;

    {
        const p25_program_t *program = p25_program_session();
        uint64_t control = p25_program_selected_control_hz(program);
        if (control > 0 && control <= UINT32_MAX)
            s_tune_freq_hz = (uint32_t)control;
    }
    ls_iq_control_set_initial(&s_radio_control, s_tune_freq_hz,
                              P25.rtl_gain_tenths, 0);
    ls_iq_control_receiver_lost(&s_radio_control,
                                LS_RADIO_ERR_UNAVAILABLE);

    /* init the grant follower against whatever the current tune is
     * treated as the control channel. If the user retunes, the follower's
     * control_hz is refreshed in p25_rx_task when it processes the request. */
    /* The saved switch; if the settings could not be read, what this boot
       last had. */
    bool phase2_follow = entry_settings_err == ESP_OK ? entry_settings.phase2_follow
                                                      : s_grant_follower.phase2_follow;
    p25_grant_init(&s_grant_follower, (uint64_t)s_tune_freq_hz,
                   p25_grant_retune_cb, NULL);
    p25_grant_set_linger_ms(&s_grant_follower, s_follow_linger_ms);
    p25_split_init(&s_split, s_tune_freq_hz, esp_timer_get_time());
    atomic_store(&s_split_active, false);
    atomic_store(&s_split_available, false);
    atomic_store(&s_split_voice_idle, false);
    s_split_iq_stopped = false;
    atomic_store(&s_split_control_hz, s_tune_freq_hz);
    s_split_head = s_split_n = s_split_drops = 0;
    int split_selection = ls_rsel_receiver_choice(LS_RSEL_P25);
    if (s_split_selection >= 0 && s_split_selection != split_selection)
        atomic_store(&s_split_override, -1);
    s_split_selection = split_selection;
    p25_grant_set_phase2_follow(&s_grant_follower, phase2_follow);
    p25_p2_follow_init(&s_p2_follow);
    s_p2_owned = false;
    /* scan controller singleton is init once on app enter. The
     * persisted lockouts/allow list/hold are then reloaded on top of the
     * empty state by p25_scan_persist_reload(); a failing load leaves the
     * defaults in place. */
    p25_scan_init(&g_p25_scan);
    p25_scan_persist_reload();
    /* restore receiver controls after the scan blob, because loading
     * that blob reinitialises the controller. This only mutates policy; an OFF
     * auto-follow preference cannot tune from app entry, and a later grant is
     * still routed through scan_ctrl's normal precedence. */
    p25_scan_restore_controls(&g_p25_scan, &s_grant_follower,
                              entry_settings.auto_follow,
                              entry_settings.skip_encrypted,
                              entry_settings.encrypted_skip_ms);
    s_follow_linger_ms = entry_settings.linger_ms;
    p25_grant_set_linger_ms(&s_grant_follower, s_follow_linger_ms);
    /* and the profile outranks those persisted preferences in turn,
     * for the same reason. Reapply reads nothing from SD - what is on the card
     * may have changed, and re-entering an app is not a reload. */
    if (!scan_engine_decoder_handoff()) (void)p25_program_reapply_now();
    memset(&P25.grant_observed, 0, sizeof(P25.grant_observed));
    memset(&P25.grant_active, 0, sizeof(P25.grant_active));
    P25.receive_state = P25_RX_CONTROL_SEARCH;
    P25.grant_unsupported_count = P25.grant_unresolved_count = 0;
    P25.control_relock_count = 0;
    P25.grant_on_traffic     = false;
    P25.grant_talkgroup      = 0;
    P25.grant_source         = 0;
    P25.grant_freq_hz        = s_tune_freq_hz;
    P25.grant_followed_count = 0;
    P25.grant_auto_follow    = p25_scan_get_auto_follow(&g_p25_scan);
    P25.p25_iden_valid_count = 0;
    P25.p25_tsbk_ok_count    = 0;
    P25.p25_tsbk_err_count   = 0;
    /* */
    P25.p25_ess_valid = 0;
    P25.p25_algid    = 0;
    P25.p25_kid      = 0;
    P25.p25_enc_muted = false;
    /* */
    P25.p25_enc_muted_frames_total = 0;
    P25.p25_enc_returns            = 0;
    P25.p25_enc_skips              = 0;
    P25.p25_enc_tg_evictions       = 0;
    P25.p25_leave_on_encrypted     = s_grant_follower.leave_on_encrypted;
    P25.p25_encrypted_skip_ms      =
        (uint32_t)(s_grant_follower.encrypted_skip_us / 1000LL);
    P25.p25_enc_tg_count           = 0;
    memset(P25.p25_enc_tg, 0, sizeof(P25.p25_enc_tg));
    /* */
    P25.p25_lcw_valid           = 0;
    P25.p25_lcw_emergency       = 0;
    P25.p25_lcw_encrypted       = 0;
    P25.p25_lcw_priority        = 0;
    P25.p25_lcw_is_unit_to_unit = 0;
    P25.p25_lcw_is_regroup      = 0;
    P25.p25_lcw_talkgroup       = 0;
    P25.p25_lcw_source          = 0;
    P25.p25_lcw_target          = 0;
    P25.p25_lcw_patch_sg        = 0;
    P25.p25_lcw_alias_ready     = 0;
    P25.p25_lcw_alias[0]        = 0;
    P25.p25_lcw_ok_count        = 0;
    P25.p25_lcw_fec_reject_count = 0;

    p25_grant_publish_ui();
    portENTER_CRITICAL(&s_owner_lock);
    p25_owner_queue_start(&s_owner_queue);
    portEXIT_CRITICAL(&s_owner_lock);
    s_setup_task = NULL;
    s_app_active = true;
    /* Reserve the PSRAM RX owner before creation, closing the same
     * create-to-task-entry window that FM's checked lifecycle closes. */
    s_rx_running = true;
    p25_health_set_running(true);
    /* The last p25_rx parked itself (s_rx_running went false just before);
       delete it now, so its TCB is unlinked before the same storage is reused. */
    TaskHandle_t rx_task = ls_static_task_reap(&s_p25rx_handle, 500)
        ? xTaskCreateStaticPinnedToCore(p25_rx_task, "p25_rx", P25RX_STACK_WORDS, NULL, 10,
                                        s_p25rx_stack, &s_p25rx_tcb, 1)
        : NULL;
    if (rx_task) s_p25rx_handle = rx_task;   /* a failed reap keeps the old handle for the next try */
    if (!rx_task) {

        s_app_active = false;
        s_rx_running = false;
        p25_health_set_running(false);
        ls_iq_control_receiver_lost(&s_radio_control,
                                    LS_RADIO_ERR_NO_MEMORY);
        sys_log(4, "P25 RX task could not be created");
    }
    /* Issue 36: after a reset, come back on the profile that last loaded.
       The request is queued for the owner task, so it runs once p25_rx is up. */
    if (rx_task && !scan_engine_decoder_handoff()) (void)p25_program_load_last_on_entry();
}

LS_COLD static bool p25_on_stop(void)
{
    s_app_active = false;
    portENTER_CRITICAL(&s_owner_lock);
    p25_owner_queue_stop(&s_owner_queue);
    portEXIT_CRITICAL(&s_owner_lock);
    p25_iq_capture_receiver(false);

    dsd_abort = 1;

    for (int i = 0; i < 300 && (s_rx_running || s_dsd_running); i++)
        vTaskDelay(pdMS_TO_TICKS(10));

    if (s_rx_running || s_dsd_running) {
        ESP_LOGW(TAG, "drain timeout: rx=%d dsd=%d",
                 s_rx_running, s_dsd_running);
        return false;
    }
    p25_program_exit_now();
    s_owner_task = NULL;
    if (!ls_radio_decode_worker_release(300, 10)) {
        ESP_LOGW(TAG, "decoder worker quiesce timeout - retaining P25 ownership");
        return false;
    }
    if (s_session) {
        ls_radio_release(s_session);
        s_session = NULL;
        s_radio_freq_hz = 0;
    }
    return true;
}

static void p25_on_sample(uint8_t *iq, int len)
{

    (void)iq; (void)len;
}

extern void p25_draw_main(int top, int rows, int cols);
extern void p25_draw_signal(int top, int rows, int cols);
extern void p25_on_key(tui_key_t k);

static const app_t P25_APP = {
    .name         = "P25",
    .default_freq = 155000000UL,
    .default_rate = RTL_SAMPLE_RATE,
    .default_gain = RTL_DEFAULT_GAIN,
    .banner       = "CONV VOICE",
    .signal_label = "DEMOD",
    .on_enter     = p25_on_enter,
    .on_stop      = p25_on_stop,
    .on_sample    = p25_on_sample,
#ifdef CONFIG_ENABLE_TUI
    .draw_main    = p25_draw_main,
    .draw_signal  = p25_draw_signal,
    .on_key       = p25_on_key,
#else
    .draw_main    = NULL,
    .draw_signal  = NULL,
    .on_key       = NULL,
#endif
};

LS_COLD int p25_app_register(void)
{
    /* Here, on the boot task: the P25 tasks' stacks are in PSRAM, where a
       flash read asserts. */
    /* Registration runs on the internal-stack boot task. Ignore the retired
       saved FSK preference without flash writes from a receive owner. */
    s_pager_legacy_gain.rx_gain_step = (uint8_t)settings_get_p25_lr_gain();
    s_pager_legacy_gain.rx_boost_step = s_pager_legacy_gain.rx_gain_step ? 8 : 0;
    atomic_store(&s_lr_iq_requested, true);
    P25.lr_iq_requested = true;
    return app_register(&P25_APP);
}

__attribute__((weak)) void ls_chandb_board_nxdn(unsigned ran, uint32_t tg)
{
    (void)ran;
    (void)tg;
}
