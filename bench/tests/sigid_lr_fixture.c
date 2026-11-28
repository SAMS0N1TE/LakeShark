#include "ls_sigid_lr.h"
#include "ls_sigid_live.h"
#include "ls_lora_lr20xx.h"
#include "lr_wf_session.h"
#include "ls_mesh.h"
#include "esp_heap_caps.h"
#include "freertos/task.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { GOOD, BUSY, START_FAIL, GAP, STOP_FAIL, ALLOC_FAIL, MISS, BAD_FCS };
static int fault, errors, releases, starts, stops, channel, reads;
static bool lr, held;
static unsigned requested_ms;
static int64_t now;
static void *owner;
static lr_wf_consumer_t consumer;
#define EXPECT(x) do { if (!(x)) { fprintf(stderr,"radio line %d: %s\n",__LINE__,#x); errors++; } } while (0)

ls_lora_chip_t ls_lora_chip(void) { return lr ? LS_LORA_CHIP_LR20XX : LS_LORA_CHIP_SX126X; }
uint32_t ls_lora_caps(void) { return LS_LORA_CAP_RX_EXT | LS_LORA_CAP_RX_WIDE | LS_LORA_CAP_BAND_1G5_2G5; }
int64_t esp_timer_get_time(void) { return now; }
static TaskFunction_t pending;
static void *pending_arg;
static ls_tm_src_t stream;
static int live_mode;

BaseType_t xTaskCreatePinnedToCoreWithCaps(TaskFunction_t fn, const char *name, uint32_t stack,
                                         void *arg, UBaseType_t priority, TaskHandle_t *task,
                                         BaseType_t core, UBaseType_t caps)
{
    EXPECT(!pending && core == 0 && priority == 1 && (caps & MALLOC_CAP_SPIRAM));
    pending = fn;
    pending_arg = arg;
    return pdPASS;
}
void vTaskDeleteWithCaps(TaskHandle_t task) { (void)task; }

void vTaskDelay(TickType_t ticks)
{
    now += ticks*1000;
    if (live_mode) {
        static uint8_t block[501];
        ls_sigid_tap(&stream, live_mode == 2 ? NULL : block, live_mode == 2 ? 0 : sizeof(block), now);
    }
}

static void run_worker(void)
{
    EXPECT(pending != NULL);
    if (pending) pending(pending_arg);
    pending = NULL;
}

void *heap_caps_malloc(size_t n, unsigned caps)
{
    EXPECT(caps & MALLOC_CAP_SPIRAM);
    return fault == ALLOC_FAIL ? NULL : malloc(n);
}
bool ls_mesh_radio_hold(bool on)
{
    if (on) return held = fault != BUSY;
    held = false;
    releases++;
    return false;
}
esp_err_t lr_wf_start_consumer(uint32_t hz, lr_wf_consumer_t fn, void *ctx)
{
    EXPECT(held && hz == 915000000 && !owner);
    starts++;
    if (fault == START_FAIL) return ESP_ERR_INVALID_STATE;
    consumer = fn;
    owner = ctx;
    return ESP_OK;
}
void lr_wf_get_stats(lr_wf_stats *s)
{
    static const int16_t zeros[1024];
    *s = (lr_wf_stats){0};
    consumer(owner,(const uint8_t *)zeros,sizeof zeros,false);
    if (fault == GAP) consumer(owner,NULL,0,false);
}
bool lr_wf_stop_if_stats(lr_wf_consumer_t fn, void *ctx, lr_wf_stats *s)
{
    EXPECT(owner && owner == ctx && consumer == fn && held);
    stops++;
    consumer(owner,NULL,0,false);
    owner = NULL;
    s->error = fault == STOP_FAIL ? ESP_FAIL : ESP_OK;
    return true;
}
esp_err_t lr20xx_chip_cad_scan(const lr20xx_chip_scan_cfg_t *cfg, lr20xx_cad_sink_t fn,
                               void *ctx, lr20xx_chip_result_t *r)
{
    (void)r;
    EXPECT(held && cfg->n == 1 && cfg->chans[0].hz == 915000000 && cfg->chans[0].sf == 9);
    EXPECT(cfg->chans[0].bw_hz == 62500 && cfg->cad_deadline_us == now+requested_ms*1000);
    bool again = fn(ctx,1,fault == MISS ? -1 : 0,now);
    EXPECT(again == (fault == MISS));
    return ESP_OK;
}
esp_err_t lr20xx_zb_listen(unsigned ch)
{
    EXPECT(held && ch == 26);
    channel = ch;
    return ESP_OK;
}
bool lr20xx_zb_read(lr20xx_zb_frame_t *f)
{
    reads++;
    now += 1000;
    f->channel = channel;
    f->fcs_ok = fault != BAD_FCS && reads > 2;
    return true;
}
esp_err_t lr20xx_zb_stop(void) { EXPECT(channel && held); channel = 0; return ESP_OK; }

int sigid_radio_tests(void)
{
    sigid_result_t r;
    EXPECT(ls_sigid_capture(915000000,300,&r) == ESP_ERR_NOT_SUPPORTED && !releases);
    lr = true;
    EXPECT(ls_sigid_capture(915000000,4,&r) == ESP_ERR_INVALID_ARG);
    for (int i = GOOD; i <= ALLOC_FAIL; i++) {
        fault = i;
        int gave = releases, start = starts, stop = stops;
        esp_err_t err = ls_sigid_capture(915000000,300,&r);
        EXPECT((err == ESP_OK) == (fault == GOOD));
        EXPECT(releases == gave + (fault != ALLOC_FAIL) && !held && !owner);
        EXPECT(starts == start + (fault != BUSY && fault != ALLOC_FAIL));
        EXPECT(stops == stop + (fault == GOOD || fault == GAP || fault == STOP_FAIL));
    }
    r = (sigid_result_t){.modulation=SIGID_LORA,.context.frequency_hz=915000000,
                         .features={.sf=9,.lora_bw_hz=62500}};
    sigid_result_t before = r;
    requested_ms = 500;
    fault = MISS;
    EXPECT(ls_sigid_confirm(&r,requested_ms) == ESP_ERR_NOT_FOUND && !memcmp(&before,&r,sizeof r));
    fault = GOOD;
    EXPECT(ls_sigid_confirm(&r,requested_ms) == ESP_OK && r.top[0].modulation == SIGID_LORA && !held);
    r = (sigid_result_t){.modulation=SIGID_WIDE,.context.frequency_hz=2480000000u};
    fault = BAD_FCS;
    EXPECT(ls_sigid_confirm(&r,100) == ESP_ERR_NOT_FOUND && r.count == 0 && !channel && !held);
    reads = 0;
    fault = GOOD;
    EXPECT(ls_sigid_confirm(&r,100) == ESP_OK && r.top[0].modulation == SIGID_154 && reads == 3);
    EXPECT(!channel && !held && (r.top[0].evidence & SIGID_NATIVE));
    r.context.frequency_hz = 2478000000u;
    EXPECT(ls_sigid_confirm(&r,100) == ESP_ERR_NOT_SUPPORTED);
    ls_sigid_job_t *job, *other;
    esp_err_t err = ESP_OK;
    stream = (ls_tm_src_t){.radio = LS_TM_RADIO_HACKRF, .center_hz = 5800000000ull,
                           .fmt = LS_TM_FMT_CU8, .rate_hz = 256000};
    EXPECT(ls_sigid_start(0, 0, 100, false, &job) == ESP_ERR_NOT_FOUND);
    uint8_t iq[2] = {128,128};
    ls_sigid_tap(&stream, iq, 2, now);
    EXPECT(ls_sigid_start(0, stream.center_hz+128001, 100, false, &job) == ESP_ERR_INVALID_ARG);
    stream.fmt = 9;
    ls_sigid_tap(&stream, iq, 2, now);
    EXPECT(ls_sigid_start(0, 0, 100, false, &job) == ESP_ERR_NOT_SUPPORTED);
    stream.fmt = LS_TM_FMT_CU8;
    ls_sigid_tap(&stream, iq, 1, now);
    EXPECT(!ls_sigid_start(0, stream.center_hz, 50, false, &job));
    EXPECT(ls_sigid_start(0, 0, 10, false, &other) == ESP_ERR_INVALID_STATE);
    EXPECT(!ls_sigid_poll(&job, &r, &err));
    live_mode = 1;
    run_worker();
    EXPECT(ls_sigid_poll(&job, &r, &err) && !err && !job);
    EXPECT(r.center_hz == stream.center_hz && r.sample_hz == 125000);
    EXPECT(!ls_sigid_start(stream.radio, 0, 10, false, &job));
    live_mode = 2;
    run_worker();
    EXPECT(ls_sigid_poll(&job, &r, &err) && err == ESP_ERR_INVALID_RESPONSE);
    ls_sigid_tap(&stream, iq, 2, now);
    EXPECT(!ls_sigid_start(0, 0, 50, false, &job));
    ls_sigid_cancel(&job);
    EXPECT(!job);
    run_worker();

    /* A live LR waterfall keeps its session even with direct fallback enabled. */
    ls_tm_src_t dongle = stream;
    stream = (ls_tm_src_t){.radio = LS_TM_RADIO_LR2021, .center_hz = 915000000,
                           .fmt = LS_TM_FMT_CS16, .rate_hz = 125000};
    uint8_t pair[4] = {0};
    ls_sigid_tap(&stream, pair, sizeof(pair), ++now);
    int direct_starts = starts;
    live_mode = 1;
    EXPECT(!ls_sigid_start(stream.radio, stream.center_hz, 10, true, &job));
    run_worker();
    EXPECT(ls_sigid_poll(&job, &r, &err) && !err && r.center_hz == stream.center_hz);
    EXPECT(starts == direct_starts);
    ls_sigid_tap(&stream, NULL, 0, now);
    ls_sigid_tap(&dongle, NULL, 0, now);
    live_mode = 0;
    EXPECT(!ls_sigid_start(stream.radio, stream.center_hz, 10, true, &job));
    run_worker();
    EXPECT(ls_sigid_poll(&job, &r, &err) && !err && starts == direct_starts+1);
    EXPECT(!held && !owner);
    return errors;
}
