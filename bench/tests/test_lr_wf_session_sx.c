/* The shared I/Q session on the T-Display's SX1262. */
#define LS_SX_IQ_HOST 1
#include "ls_test.h"
#include <string.h>
#include "../../components/lakeshark/radio/lr_wf_session.c"

static void (*owner_task)(void *);
static void *owner_arg;
static unsigned opens, closes, reads, delays, blocks, resets, stop_after, gap_at, hop_at, other_tasks;
static uint32_t opened_hz, hop_hz, seen_hz;
static bool active, fail_open, silent, dies, taken;
static void *rows_arg;                  /* the core 0 half, while it is there */
static unsigned rows_made, rows_gone;
static bool no_rows;
static unsigned batch, busy;            /* full reads before a short one; blocks told the task is behind */

const ls_lora_cfg_t *ls_lora_cfg(void) { return NULL; }
void ls_lora_cfg_default(ls_lora_cfg_t *out) { memset(out, 0, sizeof(*out)); }
uint32_t ls_lora_caps(void) { return 0; }
ls_lora_chip_t ls_lora_chip(void) { return LS_LORA_CHIP_SX126X; }
ls_lora_chip_t ls_lora_fitted(void) { return LS_LORA_CHIP_SX126X; }
bool ls_lora_fsk_active(void) { return false; }
bool ls_lora_scanning(void) { return false; }
bool lr20xx_stream_source2_active(void) { return false; }
esp_err_t ls_lora_configure(const ls_lora_cfg_t *c) { (void)c; LS_CHECK(false); return ESP_FAIL; }
esp_err_t lr20xx_set_agc_gain(uint8_t gain) { (void)gain; LS_CHECK(false); return ESP_FAIL; }
esp_err_t ls_lora_receive(void) { LS_CHECK(false); return ESP_FAIL; }
esp_err_t lr20xx_stream_source2_live(lr20xx_iq_sink_t sink, void *arg, lr20xx_stream_result_t *out)
{ (void)sink; (void)arg; (void)out; LS_CHECK(false); return ESP_FAIL; }

esp_err_t ls_sx_voice_open(uint32_t hz) { (void)hz; LS_CHECK(false); return ESP_FAIL; }
bool ls_sx_voice_active(void) { return active || taken; }
esp_err_t ls_sx_wide_open(uint32_t hz)
{
    LS_CHECK(!active); ++opens; opened_hz = hz;
    if (fail_open) return ESP_ERR_INVALID_STATE;
    active = true; reads = 0; return ESP_OK;
}
void ls_sx_voice_close(void) { if (active) ++closes; active = false; }
int ls_sx_voice_read(int16_t *pairs, int cap, bool *gap)
{
    *gap = false;
    if (!active || dies) return -1;
    if (silent) return 0;
    LS_EQ_INT(256, cap);
    ++reads;
    *gap = reads == 1 || reads == gap_at;
    const int n = batch && reads % (batch + 1) ? 256 : 128;
    memset(pairs, 0x11, (size_t)n * 4);
    return n;
}
BaseType_t xTaskCreatePinnedToCore(TaskFunction_t task, const char *name, uint32_t stack, void *arg,
                                   UBaseType_t priority, TaskHandle_t *handle, BaseType_t core)
{
    (void)name; (void)stack; (void)priority; (void)handle; (void)core;
    if (task != owner_sx) { ++other_tasks; return pdFAIL; }
    owner_task = task; owner_arg = arg; return pdPASS;
}
BaseType_t xTaskCreatePinnedToCoreWithCaps(TaskFunction_t task, const char *name, uint32_t stack, void *arg,
                                           UBaseType_t priority, TaskHandle_t *handle, BaseType_t core, UBaseType_t caps)
{
    (void)name; (void)stack; (void)caps;
    LS_CHECK(task == rows_task && !rows_arg); LS_EQ_INT(0, core); LS_EQ_UINT(2, priority);
    if (no_rows) return pdFAIL;
    rows_arg = arg; ++rows_made; *handle = (TaskHandle_t)&rows_arg; return pdPASS;
}
void vTaskDeleteWithCaps(TaskHandle_t task)
{
    LS_CHECK(task == (TaskHandle_t)&rows_arg && atomic_load(&((rows_t *)rows_arg)->parked));
    rows_arg = NULL; ++rows_gone;
}
void vTaskSuspend(TaskHandle_t task) { (void)task; }
eTaskState eTaskGetState(TaskHandle_t task) { (void)task; return eSuspended; }
void vTaskDelete(TaskHandle_t task) { (void)task; }
void vTaskDelay(TickType_t ticks)
{
    (void)ticks;
    if (rows_arg && atomic_load(&((rows_t *)rows_arg)->stop)) rows_task(rows_arg);
    if (owner_task) { TaskFunction_t task = owner_task; owner_task = NULL; task(owner_arg); return; }
    LS_CHECK(++delays < 5000); ls_shim_time_advance(3000);
}
static void consume(void *ctx, const uint8_t *data, size_t bytes, bool spare)
{
    LS_CHECK(ctx == &blocks);
    if (rows_arg) (void)lr_spec_help();
    if (!data) { ++resets; return; }
    LS_EQ_UINT(0x11, data[bytes - 1]); busy += !spare;
    if (!batch) { LS_EQ_UINT(512, bytes); LS_CHECK(spare); }
    ls_shim_time_advance((int64_t)bytes * 2);
    ++blocks; seen_hz = lr_spec_center();
    if (hop_at && blocks == hop_at) LS_EQ_INT(ESP_OK, lr_wf_retune(hop_hz));
    if (blocks >= stop_after) atomic_store(&session->stop, true);
}
static unsigned heap;
static void fresh(void)
{
    lr_wf_stop(); lr_spec_enable(true); lr_spec_end(); ls_shim_time_set(1000000);
    opens = closes = reads = delays = blocks = resets = gap_at = hop_at = other_tasks = 0;
    stop_after = 10; opened_hz = seen_hz = 0; active = fail_open = silent = dies = taken = false;
    batch = busy = 0; no_rows = false; rows_made = rows_gone = 0;
    owner_task = NULL; heap = ls_shim_heap_outstanding();
}
static esp_err_t start(uint32_t hz) { return lr_wf_start_consumer(hz, consume, &blocks); }
static void run(void) { TaskFunction_t t = owner_task; owner_task = NULL; t(owner_arg); }

static uint32_t lines(void)
{
    bool on; uint32_t hz, n, gaps, skipped;
    lr_spec_stats(&on, &hz, &n, &gaps, &skipped);
    return n;
}

LS_CASE(the_sx1262_feeds_the_session_and_is_given_back)
{
    fresh(); LS_CHECK(lr_wf_available());
    LS_EQ_INT(ESP_OK, start(433920000)); run();
    LS_EQ_UINT(433920000, opened_hz); LS_EQ_UINT(433920000, seen_hz);
    LS_EQ_UINT(10, blocks); LS_EQ_UINT(1, resets);
    LS_EQ_UINT(1, opens); LS_EQ_UINT(1, closes); LS_EQ_UINT(0, other_tasks);
    LS_EQ_UINT(1, rows_made); LS_EQ_UINT(1, rows_gone);
    lr_wf_stats st; lr_wf_stop_stats(&st);
    LS_CHECK(st.done); LS_EQ_INT(ESP_OK, st.error); LS_EQ_UINT(0, st.gaps);
    LS_EQ_UINT(0, lr_spec_center()); LS_EQ_UINT(heap, ls_shim_heap_outstanding());
}
LS_CASE(batches_of_samples_still_make_a_spectrum_and_a_backlog_does_not)
{
    /* 1250 pairs a 10 ms tick: four full blocks, then the rest. */
    fresh(); batch = 4; stop_after = 1000;
    const uint32_t before = lines();
    LS_EQ_INT(ESP_OK, start(433920000)); run();
    LS_EQ_UINT(0, busy); LS_CHECK(lines() - before >= 15);
    fresh(); batch = 100000; stop_after = 100;
    LS_EQ_INT(ESP_OK, start(433920000)); run();
    LS_CHECK(busy > 50 && busy < 100);
}
LS_CASE(the_waterfall_is_transformed_on_core_0_or_here_without_the_memory)
{
    for (int without = 0; without < 2; ++without) {
        fresh(); no_rows = without; stop_after = 1000; batch = 4;
        const uint32_t before = lines();
        LS_EQ_INT(ESP_OK, start(433920000)); run();
        LS_CHECK(lines() - before >= 15);
        LS_EQ_UINT(!without, rows_made); LS_EQ_UINT(rows_made, rows_gone);
        lr_wf_stop(); LS_EQ_UINT(heap, ls_shim_heap_outstanding());
    }
    /* A radio that did not open needs none. */
    fresh(); fail_open = true;
    (void)start(433920000); if (owner_task) run();
    LS_EQ_UINT(0, rows_made); lr_wf_stop();
}
LS_CASE(a_break_in_the_stream_resets_the_consumer_and_is_counted)
{
    fresh(); gap_at = 4;
    LS_EQ_INT(ESP_OK, start(433920000)); run();
    LS_EQ_UINT(2, resets);
    lr_wf_stats st; lr_wf_stop_stats(&st); LS_EQ_UINT(1, st.gaps); LS_EQ_INT(ESP_OK, st.error);
}
LS_CASE(a_retune_closes_and_opens_on_the_new_channel)
{
    fresh(); hop_at = 3; hop_hz = 868300000;
    LS_EQ_INT(ESP_OK, start(433920000)); run();
    LS_EQ_UINT(2, opens); LS_EQ_UINT(2, closes);
    LS_EQ_UINT(868300000, opened_hz); LS_EQ_UINT(868300000, seen_hz); LS_EQ_UINT(2, resets);
    lr_wf_stats st; lr_wf_stop_stats(&st); LS_EQ_UINT(0, st.gaps);
}
LS_CASE(refusals_silence_and_a_lost_radio_end_the_session)
{
    fresh();
    LS_EQ_INT(ESP_ERR_INVALID_ARG, start(149999999)); LS_EQ_INT(ESP_ERR_INVALID_ARG, start(960000001));
    /* The FM band is below the chip's range; either way there is no broadcast. */
    LS_CHECK(lr_wf_start_broadcast(98100000, consume) != ESP_OK); LS_CHECK(session == NULL);
    taken = true; LS_EQ_INT(ESP_ERR_INVALID_STATE, start(433920000));
    static const esp_err_t WANT[] = { ESP_ERR_INVALID_STATE, ESP_ERR_TIMEOUT, ESP_ERR_INVALID_STATE };
    for (int k = 0; k < 3; k++) {
        fresh(); fail_open = k == 0; silent = k == 1; dies = k == 2;
        LS_EQ_INT(ESP_OK, start(433920000)); run();
        lr_wf_stats st; lr_wf_stop_stats(&st);
        LS_CHECK(st.done); LS_EQ_INT(WANT[k], st.error); LS_EQ_UINT(1, st.gaps); LS_CHECK(!active);
        LS_EQ_UINT(heap, ls_shim_heap_outstanding());
    }
}
/* RECEIVER's 31250 pairs a second reach TIME MACHINE as 125k, on the line
   between them, whatever the block sizes, and a gap starts afresh. */
static int16_t kept[4096]; static unsigned kept_n, kept_ends;
static void keep(uint32_t hz, const uint8_t *iq, size_t bytes)
{
    LS_EQ_UINT(155000000, hz);
    if (!iq) { ++kept_ends; return; }
    LS_CHECK(kept_n + bytes / 2 <= 4096);
    memcpy(kept + kept_n, iq, bytes); kept_n += bytes / 2;
}
LS_CASE(receivers_samples_go_out_four_times_as_fast)
{
    static int16_t in[2 * 200];
    for (int i = 0; i < 200; i++) { in[2 * i] = (int16_t)(100 * i - 9000); in[2 * i + 1] = i & 1 ? 32767 : -32768; }
    lr_wf_capture_narrow(155000000, in, 200); LS_EQ_UINT(0, kept_n);     /* nobody keeps it */
    lr_wf_set_capture_tap(keep);
    lr_wf_capture_narrow(155000000, NULL, 0); LS_EQ_UINT(0, kept_ends);  /* nothing to end */
    lr_wf_capture_narrow(155000000, in, 150);
    lr_wf_capture_narrow(155000000, in + 300, 50);
    LS_EQ_UINT(200 * 4 * 2, kept_n);
    bool line = true;
    for (int i = 4; i < 800; i++) line = line && kept[2 * i] - kept[2 * i - 2] == 25;
    LS_CHECK(line); LS_EQ_INT(-32768, kept[8 * 198 + 7]); LS_EQ_INT(32767, kept[8 * 199 + 7]);
    lr_wf_capture_narrow(155000000, NULL, 0); LS_EQ_UINT(1, kept_ends);
    kept_n = 0; lr_wf_capture_narrow(155000000, in, 1);
    LS_EQ_INT(-9000, kept[0]); LS_EQ_INT(-9000, kept[6]);
    lr_wf_set_capture_tap(NULL);
}
