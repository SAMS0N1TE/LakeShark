#include "ls_sigid_live.h"
#include "ls_sigid_lr.h"
#include "sigid_channel.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <stdatomic.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

#define PS (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
#define FRESH_US 1500000

struct ls_sigid_job {
    ls_tm_src_t src;
    uint64_t hz;
    unsigned ms, generation;
    bool direct, copying, gap, console;
    size_t goal, used;
    uint8_t *raw;
    atomic_bool cancel, done;
    atomic_uint refs;
    esp_err_t err;
    sigid_result_t result;
};

static struct stream {
    ls_tm_src_t src;
    int64_t seen;
    unsigned generation, partial;
} streams[LS_TM_RADIO_LR2021+1];
static portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
static ls_sigid_job_t *owner, *listening;

void ls_sigid_tap(const ls_tm_src_t *src, const void *iq, size_t bytes, int64_t now)
{
    if (!src->radio || src->radio >= sizeof(streams)/sizeof(*streams)) return;
    struct stream *s = &streams[src->radio];
    portENTER_CRITICAL(&mux);
    if (!iq || !s->seen || now-s->seen >= FRESH_US || !ls_tm_src_same(&s->src, src)) {
        s->generation++;
        s->partial = 0;
    }
    s->src = *src;
    s->seen = iq ? now : 0;
    unsigned stride = ls_tm_pair_bytes(src->fmt);
    unsigned skip = s->partial ? stride - s->partial : 0;
    if (stride) s->partial = (s->partial + bytes) % stride;
    ls_sigid_job_t *j = listening;
    size_t n = 0, at = 0;
    if (j && src->radio == j->src.radio && j->used < j->goal) {
        if (s->generation != j->generation || j->copying) j->gap = true;
        if (!j->gap) {
            at = j->used;
            if (at) skip = 0;
            if (bytes > skip) n = bytes - skip;
            if (n > j->goal-at) n = j->goal-at;
            j->copying = n != 0;
        }
    }
    portEXIT_CRITICAL(&mux);
    /* The worker detaches first, then waits for this copy to finish. */
    if (n) {
        memcpy(j->raw+at, (const uint8_t *)iq+skip, n);
        portENTER_CRITICAL(&mux);
        j->used += n;
        j->copying = false;
        portEXIT_CRITICAL(&mux);
    }
}

static void release(ls_sigid_job_t *j)
{
    if (atomic_fetch_sub(&j->refs, 1) == 1) free(j);
}

static esp_err_t collect(ls_sigid_job_t *j)
{
    j->raw = heap_caps_malloc(j->goal, PS);
    if (!j->raw) return ESP_ERR_NO_MEM;
    const int64_t end = esp_timer_get_time() + (j->ms+1500)*1000;
    portENTER_CRITICAL(&mux);
    j->gap = streams[j->src.radio].generation != j->generation;
    listening = j;
    portEXIT_CRITICAL(&mux);
    esp_err_t err = ESP_OK;
    for (;;) {
        bool stop = atomic_load(&j->cancel) || esp_timer_get_time() >= end;
        portENTER_CRITICAL(&mux);
        if (stop || j->gap || j->used == j->goal) {
            listening = NULL;
            if (j->gap) err = ESP_ERR_INVALID_RESPONSE;
            else if (j->used != j->goal) err = ESP_ERR_TIMEOUT;
            stop = !j->copying;
        }
        portEXIT_CRITICAL(&mux);
        if (stop) break;
        vTaskDelay(1);
    }
    if (!err && !atomic_load(&j->cancel))
        err = sigid_channel(&j->src, j->raw, j->goal/ls_tm_pair_bytes(j->src.fmt), j->hz, &j->cancel, &j->result);
    free(j->raw);
    return err;
}

static void worker(void *arg)
{
    ls_sigid_job_t *j = arg;
    if (!atomic_load(&j->cancel))
        j->err = j->direct ? ls_sigid_capture_cancelable(j->hz, j->ms, &j->result, &j->cancel)
                           : collect(j);
    portENTER_CRITICAL(&mux);
    owner = NULL;
    portEXIT_CRITICAL(&mux);
    if (j->console) {
        if (j->err) printf("sigid: %s\n", ls_sigid_reason(j->err));
        else ls_sigid_print(&j->result, j->ms);
    }
    atomic_store(&j->done, true);
    release(j);
    vTaskDeleteWithCaps(NULL);
}

static bool in_span(const ls_tm_src_t *s, uint64_t hz)
{
    uint64_t delta = hz > s->center_hz ? hz - s->center_hz : s->center_hz - hz;
    return !hz || delta <= s->rate_hz/2;
}

static esp_err_t start(unsigned radio, uint64_t hz, unsigned ms, bool direct_lr,
                       ls_sigid_job_t **out)
{
    if (out) *out = NULL;
    if (radio > LS_TM_RADIO_LR2021) return ESP_ERR_NOT_SUPPORTED;
    if (ms < 5 || ms > 2000) return ESP_ERR_INVALID_SIZE;
    ls_sigid_job_t *j = heap_caps_malloc(sizeof(*j), PS);
    if (!j) return ESP_ERR_NO_MEM;
    memset(j, 0, sizeof(*j));
    j->console = !out;
    /* The console reports on the worker. A polling caller owns a second reference. */
    atomic_init(&j->refs, out ? 2 : 1);
    j->hz = hz;
    j->ms = ms;
    esp_err_t err = ESP_OK;
    const int64_t now = esp_timer_get_time();
    int64_t newest = 0;
    bool active = false, matched = false;
    portENTER_CRITICAL(&mux);
    for (unsigned r = 1; r <= LS_TM_RADIO_LR2021; r++) {
        const struct stream *s = &streams[r];
        if (!s->seen || now-s->seen >= FRESH_US) continue;
        active = true;
        if (radio && radio != r) continue;
        bool covers = in_span(&s->src, hz);
        if ((covers && !matched) || (covers == matched && s->seen >= newest)) {
            matched = covers;
            newest = s->seen;
            j->src = s->src;
            j->generation = s->generation;
        }
    }
    j->direct = direct_lr && !active && radio == LS_TM_RADIO_LR2021 && hz && hz <= UINT32_MAX;
    if (owner) err = ESP_ERR_INVALID_STATE;
    else if (!newest && !j->direct) err = ESP_ERR_NOT_FOUND;
    else owner = j;
    portEXIT_CRITICAL(&mux);
    if (err) { free(j); return err; }
    if (!j->direct) {
        const ls_tm_src_t *s = &j->src;
        if (s->fmt < LS_TM_FMT_CU8 || s->fmt > LS_TM_FMT_CS16 ||
            s->rate_hz < 8000 || s->rate_hz > 20000000) err = ESP_ERR_NOT_SUPPORTED;
        else if (!matched) err = ESP_ERR_INVALID_ARG;
        else {
            size_t pairs = (uint64_t)s->rate_hz*ms/1000;
            if (pairs < 512) err = ESP_ERR_INVALID_SIZE;
            j->goal = pairs * ls_tm_pair_bytes(s->fmt);
        }
    }
    if (!err && xTaskCreatePinnedToCoreWithCaps(worker, "sigid", 8192, j, 1, NULL, 0, PS) != pdPASS)
        err = ESP_ERR_NO_MEM;
    if (err) {
        portENTER_CRITICAL(&mux);
        owner = NULL;
        portEXIT_CRITICAL(&mux);
        free(j);
    } else if (out) *out = j;
    return err;
}

esp_err_t ls_sigid_start(unsigned radio, uint64_t hz, unsigned ms, bool direct_lr, ls_sigid_job_t **out)
{
    return out ? start(radio, hz, ms, direct_lr, out) : ESP_ERR_INVALID_ARG;
}

esp_err_t ls_sigid_console_start(uint64_t hz, unsigned ms)
{
    return start(LS_TM_RADIO_NONE, hz, ms, false, NULL);
}

bool ls_sigid_poll(ls_sigid_job_t **job, sigid_result_t *out, esp_err_t *err)
{
    ls_sigid_job_t *j = *job;
    if (!j || !atomic_load(&j->done)) return false;
    *err = j->err;
    if (!*err) *out = j->result;
    *job = NULL;
    release(j);
    return true;
}

void ls_sigid_cancel(ls_sigid_job_t **job)
{
    ls_sigid_job_t *j = *job;
    if (!j) return;
    atomic_store(&j->cancel, true);
    *job = NULL;
    release(j);
}

const char *ls_sigid_reason(esp_err_t err)
{
    switch (err) {
    case ESP_ERR_NOT_FOUND: return "no receiver streaming";
    case ESP_ERR_INVALID_ARG: return "frequency outside receiver span";
    case ESP_ERR_NOT_SUPPORTED: return "unsupported I/Q format or rate";
    case ESP_ERR_INVALID_RESPONSE: return "stream changed or capture interrupted";
    case ESP_ERR_TIMEOUT: return "receiver stopped delivering I/Q";
    case ESP_ERR_INVALID_STATE: return "receiver or Signal ID busy";
    case ESP_ERR_INVALID_SIZE: return "use 5..2000 ms with at least 512 pairs";
    case ESP_ERR_NO_MEM: return "insufficient memory for capture";
    default: return esp_err_to_name(err);
    }
}
