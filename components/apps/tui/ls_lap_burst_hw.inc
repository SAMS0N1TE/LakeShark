/* Native IQ8 capture, with a separate owner for each LR2021. */
#include "../../lakeshark/core/ls_mem_plain.h"
#include "esp_task_wdt.h"
#include "freertos/idf_additions.h"
#include "ls_lap_burst_hw.h"
#include "ls_task_reap.h"
#include "rec_watch.h"
#include "ls_lap_sx_ook.h"
#include "ls_sx_slope.h"
#include <stdlib.h>

static burst_hw_t burst_hw[2];
#if !CONFIG_LS_LR2021_ONLY
static EXT_RAM_BSS_ATTR ls_lap_sdr_burst_t *sdr_bursts[LAP_RADIOS_MAX];
#endif

#if CONFIG_LS_LRB
typedef struct {
    burst_hw_t *w;
    lr2021_iq_session session;
} burst_b_run_t;

static bool burst_b_cancel(void *arg)
{
    return atomic_load(&((burst_hw_t *)arg)->stop);
}

static bool burst_b_sink(void *arg, const uint8_t *data, size_t bytes, uint64_t first)
{
    burst_b_run_t *r = arg;
    burst_hw_t *w = r->w;
    if (++w->blocks % 64 == 0) {
        vTaskDelay(1);
#if CONFIG_ESP_TASK_WDT_EN
        if (w->wdt_watched) esp_task_wdt_reset();
#endif
    }
    if (atomic_load(&w->stop))
        return false;
    if (!w->gain)
        return true;
    bool more = ls_lap_burst_push(w->burst, (const int8_t *)data, bytes / 2,
                                  r->session.start_us + first * 4);
    atomic_store(&w->state, LAP_BURST_LISTENING);
    return more;
}

static void burst_b_gain(void *arg, const lr2021_iq_gain_state *gain, uint64_t us)
{
    burst_b_run_t *r = arg;
    if (r->session.start_us && us >= r->session.start_us + 20000)
        atomic_store(&r->w->settled, gain->step);
}

static int burst_b_run(burst_hw_t *w)
{
    if (!lrb_try_lock())
        return LAP_RX_EBUSY;
    lr2021_iq_dev *dev = lrb_dev();
    lr2021_iq_rx saved = dev->rx;
    int32_t ppb = dev->board.freq_ppb;
    dev->board.freq_ppb = settings_get_lr_fcorr_ppb();
    lr2021_iq_rx rx = saved;
    rx.frequency_hz = w->hz;
    rx.route = LR2021_IQ_ROUTE_SOURCE0;
    rx.input_code = 26;
    rx.rate_hz = 250000;
    rx.gain_step = (uint8_t)w->gain;
    rx.path = LR2021_IQ_PATH_AUTO;
    int e = lrb_configure(&rx);
    uint8_t stage[3072];
    burst_b_run_t r = { .w = w, .session = {
        .fifo_capacity = 1024, .max_read = 1020, .check_bytes = 2040,
        .buffer = stage, .buffer_size = sizeof(stage),
        .gain_read_every = w->gain ? 0 : 128, .chip_gain = burst_b_gain, .gain_context = &r,
        .cancel = burst_b_cancel, .cancel_context = w,
    }};
    while (!e && !atomic_load(&w->stop)) {
        lr2021_iq_result result;
        e = lr2021_iq_stream_session(lrb_hal(), &r.session, burst_b_sink, &r, &result);
        if (result.recovery_error || e != LR2021_IQ_DATA || atomic_load(&w->stop))
            break;
        ls_lap_burst_gap(w->burst);
#if CONFIG_ESP_TASK_WDT_EN
        if (w->wdt_watched) esp_task_wdt_reset();
#endif
        vTaskDelay(1);
        e = 0;
    }
    dev->board.freq_ppb = ppb;
    int restored = lrb_configure(&saved);
    lrb_unlock();
    return (e || restored) && !atomic_load(&w->stop) ? LAP_RX_EIO : 0;
}
#endif

/* The SX1262 packet modem supplies FSK bits and instantaneous RSSI.
   Only the latter preserves the envelope of an unframed OOK signal. */
/* Each slice is one instantaneous RSSI read in a 467 kHz filter, which
   wanders a few dB on its own; the +3 dB a burst trigger uses on averaged
   I/Q blocks let that noise start bursts at 915 and stretch real ones with
   chatter (LR OOK replays read OOK 10.8k instead of 2857 Bd). */
#define BURST_SX_OOK_MIN_TENTHS_DB 80

static int burst_sx_ook(burst_hw_t *w, int32_t *runs)
{
    int tenths = w->trigger_tenths_db > BURST_SX_OOK_MIN_TENTHS_DB ? w->trigger_tenths_db
                                                                   : BURST_SX_OOK_MIN_TENTHS_DB;
    ls_sx_ook_t slicer = {
        .runs = runs, .capacity = REC_WATCH_EDGES, .gap_us = w->hang_us,
        .max_us = w->max_us, .threshold_db = tenths * 0.1f,
    };
    /* Let the TCXO and the RF filter settle before measuring the floor. */
    vTaskDelay(pdMS_TO_TICKS(8));
    int64_t yield_at = esp_timer_get_time(), last_read = yield_at;
    int64_t warm_until = yield_at + 4000;
    while (!atomic_load(&w->stop)) {
        float dbm;
        esp_err_t e = ls_lora_rssi_inst(&dbm);
        int64_t now = esp_timer_get_time();
        if (e == ESP_OK && dbm > -127.5f) {
            last_read = now;
            if (now < warm_until) {
                ls_sx_ook_track_idle(&slicer, dbm, 0.5f);
            } else if (ls_sx_ook_sample(&slicer, now, dbm) && slicer.count >= 2) {
                if (!ls_lap_burst_edges(w->burst, runs, slicer.count, 0,
                                        slicer.first_us, slicer.clipped))
                    break;
            }
        } else if (now - last_read > 100000) {
            return LAP_RX_EIO;
        }
        if (now - yield_at >= (slicer.active ? 100000 : 10000)) {
            vTaskDelay(1);
            yield_at = esp_timer_get_time();
        }
    }
    return 0;
}

/* The OOK route only reads RssiInst, but the chip still runs its FSK receiver
   at the configured bit rate, and RssiInst follows that rate. At 4800 bps a
   close LR OOK sender (350 us chips, spaces 37 dB deep on a HackRF) read as
   one solid envelope; at 100..250 kbps its messages separate and the chips
   show (16..20 of ~25 segments a message; 12-05 one of 18 read 2817 Bd for
   2857). Idle at 433.92 stays at 0 triggers in 30 s. Poll timing is the
   limit now. */
#define BURST_SX_OOK_BITRATE 250000u

static int burst_sx_run(burst_hw_t *w)
{
    bool fsk = w->bandwidth_hz != 0;
    rec_fsk_mod_t mod = { .bitrate = fsk ? 4800 : BURST_SX_OOK_BITRATE, .deviation_hz = 25000, .preamble_bits = 32 };
    if (fsk) {
        rec_watch_fsk_get(&mod);
        if (!mod.deviation_hz) mod.deviation_hz = 25000;
        if (mod.deviation_hz >= LS_BURST_SYNTH_RATE_HZ / 2) return LAP_RX_ERANGE;
    }
    ls_fsk_cfg_t cfg = rec_watch_fsk_config(&mod, w->hz, fsk ? w->bandwidth_hz : 467000u);
    int32_t *runs = NULL;
    if (!fsk) {
        runs = ls_mem_plain(heap_caps_malloc(REC_WATCH_EDGES * sizeof(*runs), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        if (!runs) return LAP_RX_ENOMEM;
    }
    esp_err_t e = ls_lora_fsk_begin(&cfg);
    int result = 0;
    if (e == ESP_OK) {
        ls_lap_burst_sx_ready(w->burst, cfg.bandwidth_hz);
        atomic_store(&w->state, LAP_BURST_LISTENING);
        if (fsk) {
            int errors = 0;
            while (!atomic_load(&w->stop)) {
                const int32_t *edges;
                float rssi;
                int n = rec_watch_fsk_edges(&mod, &edges, &rssi);
                errors = n < 0 ? errors + 1 : 0;
                if (errors >= 20) {
                    result = LAP_RX_EIO;
                    break;
                }
                if (n >= 2) {
                    uint64_t end = esp_timer_get_time(), span = 0;
                    for (int i = 0; i < n; ++i)
                        span += edges[i] < 0 ? -(int64_t)edges[i] : edges[i];
                    if (!ls_lap_burst_edges(w->burst, edges, n, mod.deviation_hz,
                                            end > span ? end - span : 0, false))
                        break;
                }
                vTaskDelay(pdMS_TO_TICKS(n > 0 ? 1 : 5));
            }
        } else {
            result = burst_sx_ook(w, runs);
        }
        if (ls_lora_fsk_end() != ESP_OK) result = LAP_RX_EIO;
    } else {
        result = e == ESP_ERR_INVALID_STATE ? LAP_RX_EBUSY :
                 e == ESP_ERR_INVALID_ARG ? LAP_RX_ERANGE : LAP_RX_EIO;
    }
    free(runs);
    return result;
}

/* The T-Display's SX1262 as I/Q: OOK and FSK alike, at any bit rate the
   125 kHz hold. Its level is relative to the noise (sx_sign_wide.h). */
static int burst_sx_iq(burst_hw_t *w)
{
    esp_err_t e = ls_sx_wide_open(w->hz);
    if (e != ESP_OK)
        return e == ESP_ERR_NO_MEM ? LAP_RX_ENOMEM : e == ESP_ERR_INVALID_ARG ? LAP_RX_ERANGE : LAP_RX_EBUSY;
    int16_t pairs[2 * 256];
    int8_t iq[2 * 256];
    uint64_t epoch = 0, count = 0;
    int64_t heard = esp_timer_get_time();
    int result = 0;
    while (!atomic_load(&w->stop)) {
        bool gap;
        const int n = ls_sx_voice_read(pairs, 256, &gap);
        const int64_t now = esp_timer_get_time();
        if (n < 0 || (!n && now - heard > 1000000)) {
            result = LAP_RX_EIO;
            break;
        }
        if (!n) {
            vTaskDelay(1);
            continue;
        }
        heard = now;
        if (gap) {
            if (epoch) ls_lap_burst_gap(w->burst);
            epoch = now - (uint64_t)n * 1000000u / LS_SX_WIDE_RATE;
            count = 0;
        }
        /* Noise near 3, the strongest signal near 100. */
        for (int i = 0; i < 2 * n; i++) {
            const int v = pairs[i] * 3 / 512;
            iq[i] = (int8_t)(v > 127 ? 127 : v < -127 ? -127 : v);
        }
        const bool more = ls_lap_burst_push(w->burst, iq, n, epoch + count * 1000000u / LS_SX_WIDE_RATE);
        count += n;
        atomic_store(&w->state, LAP_BURST_LISTENING);
        if (!more) break;
    }
    ls_sx_voice_close();
    return result;
}

static void burst_task_exit(burst_hw_t *w, int error)
{
    bool psram_stack = !w->secondary && (!w->sx || w->sx_iq);
    if (error < 0)
        atomic_store(&w->state, error);
    atomic_store(&w->running, false);
    if (psram_stack) ls_task_retire_self();
    vTaskDelete(NULL);
}

static void burst_sx_task(void *arg)
{
    burst_hw_t *w = arg;
    burst_task_exit(w, burst_sx_run(w));
}

static void burst_capture_task(void *arg)
{
    burst_hw_t *w = arg;
    int error;
#if CONFIG_LS_LRB
    if (w->secondary) {
#if CONFIG_ESP_TASK_WDT_EN
        esp_task_wdt_config_t wc = {
            .timeout_ms = CONFIG_ESP_TASK_WDT_TIMEOUT_S * 1000,
            .idle_core_mask = BIT(0), .trigger_panic = false,
        };
        bool swapped = esp_task_wdt_reconfigure(&wc) == ESP_OK;
        w->wdt_watched = swapped && esp_task_wdt_add(NULL) == ESP_OK;
#endif
        error = burst_b_run(w);
#if CONFIG_ESP_TASK_WDT_EN
        if (w->wdt_watched) {
            esp_task_wdt_delete(NULL);
            w->wdt_watched = false;
        }
        if (swapped) {
            wc.idle_core_mask = 0;
#if CONFIG_ESP_TASK_WDT_CHECK_IDLE_TASK_CPU0
            wc.idle_core_mask |= BIT(0);
#endif
#if CONFIG_ESP_TASK_WDT_CHECK_IDLE_TASK_CPU1
            wc.idle_core_mask |= BIT(1);
#endif
#if CONFIG_ESP_TASK_WDT_PANIC
            wc.trigger_panic = true;
#endif
            esp_task_wdt_reconfigure(&wc);
        }
#endif
    } else
#endif
        error = w->sx_iq ? burst_sx_iq(w) : ls_lap_burst_a_run(w);
    burst_task_exit(w, error);
}

static burst_hw_t *burst_hardware(int radio)
{
    if (radio < 0 || radio >= LAP_RADIOS_MAX)
        return NULL;
    return kinds[radio] == K_LRB ? &burst_hw[1] : kinds[radio] == K_LORA ? &burst_hw[0] : NULL;
}

bool ls_lap_burst_range(int radio, uint64_t hz)
{
    lap_radio_info_t info;
    if (ls_lap_radio_snapshot(radio, &info) < 0 || hz < info.min_hz || hz > info.max_hz)
        return false;
    if (ls_lap_usb_sdr(info.kind)) return true;
    return ls_lap_radio_b(&info) || ls_lora_packet_rx_hz_ok(ls_lora_fitted_caps(), (uint32_t)hz);
}

int ls_lap_burst_hw_start(ls_lap_burst_t *b, int radio, const lap_burst_config_t *cfg, int step)
{
#if !CONFIG_LS_LR2021_ONLY
    if (ls_lap_usb_sdr(ls_lap_burst_kind(b)))
        return ls_lap_sdr_burst_start(&sdr_bursts[radio], b, cfg);
#endif
    uint64_t hz = cfg->center_hz;
    burst_hw_t *w = burst_hardware(radio);
    if (!w)
        return LAP_RX_EUNSUPPORTED;
    if (w->burst && w->burst != b)
        return LAP_RX_EBUSY;
    w->burst = b;
    bool secondary = w == &burst_hw[1];
    w->sx = !secondary && ls_lora_fitted() == LS_LORA_CHIP_SX126X;
    w->sx_iq = w->sx && lr_wf_sx() && cfg->rate_hz == LS_SX_WIDE_RATE;
    if (!secondary) {
        if (!ls_lora_packet_rx_hz_ok(ls_lora_caps(), (uint32_t)hz))
            return LAP_RX_ERANGE;
        /* The app on screen holds the chip the way its I/Q receiver does
           (lr_open): a foreground lease MeshCore gives up within a pass or
           two. A background lease is granted only while a built-in radio
           screen is up, so from the APP screen it was refused every time and
           the capture ended "busy" on any board whose mesh listens. */
        if (ls_lap_service_on() && !ls_lap_service_shown())
            return LAP_RX_EBUSY;
        if (w->sx && !w->hold && ls_mesh_radio_blocked())
            return LAP_RX_EBUSY;
        if (!w->hold && (ls_field_owned() || ls_lora_scanning() || lr_spec_center() ||
                         lr20xx_stream_source2_active()))
            return LAP_RX_EBUSY;
        if (!w->hold) {
            ls_mesh_radio_hold(true);
            w->hold = true;
        }
        if (!ls_mesh_radio_held())
            return LAP_RX_EAGAIN;
    }
    w->radio = radio;
    w->hz = hz;
    w->rate = ls_lap_burst_a_rate;
    w->bandwidth_hz = cfg->bandwidth_hz;
    w->hang_us = cfg->hang_ms * 1000u;
    w->max_us = cfg->max_ms * 1000u;
    w->trigger_tenths_db = cfg->trigger_tenths_db;
    w->gain = step;
    w->secondary = secondary;
    w->blocks = 0;
    atomic_store(&w->stop, false);
    atomic_store(&w->settled, 0);
    atomic_store(&w->agc, -1);
    atomic_store(&w->state, LAP_BURST_OPENING);
    atomic_store(&w->running, true);
    BaseType_t created;
    if ((w->sx && !w->sx_iq) || secondary) {
        created = xTaskCreatePinnedToCore(w->sx ? burst_sx_task : burst_capture_task,
            w->sx ? "lap_burst_sx" : "lap_burst_b", w->sx ? 4096 : 12288, w,
            w->sx ? 4 : configMAX_PRIORITIES - 4, NULL, secondary ? 1 : 0);
    } else {
        created = xTaskCreatePinnedToCoreWithCaps(burst_capture_task, "lap_burst_a", 12288,
            w, 10, NULL, 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
    if (created != pdPASS) {
        atomic_store(&w->running, false);
        ls_lap_burst_hw_stop(b, radio);
        return LAP_RX_ENOMEM;
    }
    return 0;
}

void ls_lap_burst_hw_gates(char *out, size_t cap)
{
    const burst_hw_t *w = &burst_hw[0];
    if (ls_lora_fitted() == LS_LORA_CHIP_SX126X) {
        lap_burst_status_t status;
        ls_lap_burst_sx_status(&status);
        snprintf(out, cap, "APP OK burst route=sx1262 mode=%s hz=%lu hold=%d running=%d"
                 " state=%d bursts=%lu dropped=%lu overflows=%lu",
                 w->sx_iq ? "iq" : atomic_load(&w->bandwidth_hz) ? "fsk" : "ook", (unsigned long)status.center_hz,
                 (int)atomic_load(&w->hold), (int)atomic_load(&w->running), (int)status.state,
                 (unsigned long)status.bursts, (unsigned long)status.dropped, (unsigned long)status.overflows);
        return;
    }
    snprintf(out, cap, "APP OK burst field=%d scan=%d spec=%lu live=%d hold=%d running=%d state=%d"
             " step=%d agc=%d",
             (int)ls_field_owned(), (int)ls_lora_scanning(), (unsigned long)lr_spec_center(),
             (int)lr20xx_stream_source2_active(), (int)w->hold, (int)atomic_load(&w->running),
             atomic_load(&w->state), w->gain, atomic_load(&w->agc));
}

int ls_lap_burst_hw_poll(int radio, int *step)
{
    burst_hw_t *w = burst_hardware(radio);
#if !CONFIG_LS_LR2021_ONLY
    if (radio >= 0 && radio < LAP_RADIOS_MAX && sdr_bursts[radio])
        return ls_lap_sdr_burst_poll(sdr_bursts[radio]);
#endif
    if (!w) return LAP_RX_ENODEV;
    if (w->sx && lr_hidden()) return LAP_RX_EBUSY;
    int state = atomic_load(&w->state);
    if (state < 0)
        return state;
    if (!w->gain) {
        *step = atomic_load(&w->settled);
        return *step ? 0 : LAP_RX_EAGAIN;
    }
    return state == LAP_BURST_LISTENING ? 0 : LAP_RX_EAGAIN;
}

void ls_lap_burst_hw_stop(ls_lap_burst_t *b, int radio)
{
    burst_hw_t *w = burst_hardware(radio);
#if !CONFIG_LS_LR2021_ONLY
    if (ls_lap_usb_sdr(ls_lap_burst_kind(b))) {
        ls_lap_sdr_burst_stop(&sdr_bursts[radio], b);
        return;
    }
#endif
    if (!w || w->burst != b)
        return;
    atomic_store(&w->stop, true);
    while (atomic_load(&w->running)) {
        if (!w->secondary && !w->sx)
            lr20xx_stream_live_cancel();
        vTaskDelay(1);
    }
    if (w->hold) {
        ls_mesh_radio_hold(false);
        w->hold = false;
    }
    w->burst = NULL;
}
