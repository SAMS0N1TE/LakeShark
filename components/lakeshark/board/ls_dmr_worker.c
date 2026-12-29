/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "ls_dmr_worker.h"

#if LS_BOARD_DEVIATION || defined(LS_DMR_RADIO_HOST_TEST)
#ifndef LS_DMR_RADIO_HOST_TEST
#include "ls_lora_priv.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#endif

_Static_assert(STAR_DMR_PDM_RATE == LS_DMR_RADIO_BIT_RATE &&
               STAR_DMR_PDM_DEVIATION == LS_DMR_RADIO_DEVIATION_HZ &&
               STAR_DMR_PACKET_BYTES == LS_DMR_RADIO_PACKET_BYTES,
               "radio and shaper disagree");

typedef struct {
    star_dmr_voice_t *voice;
    uint32_t hz;
    ls_dmr_permit_fn permit;
    void *context;
} dmr_guard_t;

static bool revoked(void *arg)
{
    const dmr_guard_t *g = arg;
    if (star_dmr_voice_fault(g->voice)) return true;
    if (g->permit(g->context, g->hz)) return false;
    star_dmr_voice_abort(g->voice, STAR_DMR_CANCELLED);
    return true;
}

esp_err_t ls_dmr_voice_run_power(star_dmr_voice_t *v, uint32_t hz, int dbm,
                                 ls_dmr_permit_fn permit, void *context)
{
    if (!v || !v->initialized || v->armed || v->complete || !permit || !hz ||
        dbm < LS_DMR_RADIO_MIN_POWER_DBM || dbm > LS_DMR_RADIO_MAX_POWER_DBM)
        return ESP_ERR_INVALID_ARG;
    dmr_guard_t guard = {v, hz, permit, context};
    if (revoked(&guard)) return ESP_ERR_INVALID_STATE;
    /* The socket mutex is recursive. Never nest inside an existing session. */
    if (ls_lora_hw_locked_by_me() || !ls_lora_hw_try_lock()) {
        star_dmr_voice_abort(v, STAR_DMR_RADIO);
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t rc = ls_dmr_radio_begin_power(hz, dbm);
    if (rc == ESP_OK) {
        const int64_t started = esp_timer_get_time();
        star_dmr_packet_t p;
        for (;;) {
            int64_t now = esp_timer_get_time();
            if (revoked(&guard)) {
                rc = ESP_ERR_INVALID_STATE;
                break;
            }
            if (now - started >= STAR_DMR_TX_LIMIT_US || (!v->armed && now - started >= 500000)) {
                star_dmr_voice_abort(v, STAR_DMR_TIMEOUT);
                rc = ESP_ERR_TIMEOUT;
                break;
            }
            star_dmr_result_t next = star_dmr_voice_next(v, now, &p);
            if (next == STAR_DMR_COMPLETE) break;
            if (next == STAR_DMR_FAULT) {
                rc = star_dmr_voice_fault(v) == STAR_DMR_LATE ? ESP_ERR_TIMEOUT : ESP_ERR_INVALID_STATE;
                break;
            }
            if (next == STAR_DMR_WAIT) {
                vTaskDelay(1);
                continue;
            }
            if (p.deadline_us - started > STAR_DMR_TX_LIMIT_US) {
                star_dmr_voice_abort(v, STAR_DMR_TIMEOUT);
                rc = ESP_ERR_TIMEOUT;
                break;
            }
            rc = ls_dmr_radio_prepare(p.packed, sizeof p.packed);
            if (rc != ESP_OK) break;
            rc = ls_dmr_radio_send_at(p.launch_us, p.deadline_us, revoked, &guard);
            if (rc != ESP_OK) {
#ifndef LS_DMR_RADIO_HOST_TEST
                ESP_LOGW("dmr", "burst %u failed %d, %lld us after scheduled launch",
                         (unsigned)v->bursts, (int)rc, (long long)(esp_timer_get_time()-p.launch_us));
#endif
                break;
            }
            if (v->complete) break;
        }
        esp_err_t closed = ls_dmr_radio_end();
        if (rc == ESP_OK) rc = closed;
    }
    ls_lora_hw_unlock();
    if (rc != ESP_OK) star_dmr_voice_abort(v, STAR_DMR_RADIO);
    return rc;
}
#else
esp_err_t ls_dmr_voice_run_power(star_dmr_voice_t *v, uint32_t hz, int dbm,
                                 ls_dmr_permit_fn permit, void *context)
{
    (void)v; (void)hz; (void)dbm; (void)permit; (void)context;
    return ESP_ERR_NOT_SUPPORTED;
}
#endif

esp_err_t ls_dmr_voice_run(star_dmr_voice_t *v, uint32_t hz,
                           ls_dmr_permit_fn permit, void *context)
{
    return ls_dmr_voice_run_power(v, hz, LS_DMR_RADIO_POWER_DBM, permit, context);
}
