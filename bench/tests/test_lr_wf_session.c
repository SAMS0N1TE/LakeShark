#include "ls_test.h"
#include <string.h>
#include "../../components/lakeshark/radio/lr_wf_session.c"
static ls_lora_cfg_t cfg = {.freq_hz = 915000000, .sf = 9, .bw_hz = 125000};
static ls_lora_cfg_t original;
static unsigned configured, starts, delays, frees_seen;
static bool fail_config, fail_receive, fail_task, fail_capture, no_samples, bad_pair, stop_requested;
static void (*owner_task)(void *);
static void *owner_arg;
static uint64_t first;
static uint32_t confirmed_hz;
static unsigned capture_stuck;
static bool done_while_stuck;
const ls_lora_cfg_t *ls_lora_cfg(void) { return &cfg; }
void ls_lora_cfg_default(ls_lora_cfg_t *out) { *out = cfg; }
static uint32_t test_caps;
uint32_t ls_lora_caps(void) { return test_caps; }
ls_lora_chip_t ls_lora_chip(void) { return LS_LORA_CHIP_LR20XX; }
bool ls_lora_fsk_active(void) { return false; }
static unsigned held_up;   /* blocks that arrive at once */
bool ls_lora_scanning(void) { return false; }
bool lr20xx_stream_source2_active(void) { return false; }
esp_err_t ls_lora_configure(const ls_lora_cfg_t *c)
{
    ++configured;
    if (configured == 1) {
        LS_EQ_UINT(31250, c->bw_hz); LS_EQ_INT(7, c->sf); LS_CHECK(!c->invert_iq);
        if (fail_config) return ESP_FAIL;
    }
    cfg = *c; return ESP_OK;
}
esp_err_t lr20xx_set_agc_gain(uint8_t gain) { LS_EQ_INT(gain,0); return ESP_OK; }
esp_err_t ls_lora_receive(void) { return fail_receive ? ESP_FAIL : ESP_OK; }
esp_err_t lr20xx_stream_source2_live(lr20xx_iq_sink_t sink, void *arg, lr20xx_stream_result_t *out)
{
    (void)sink; (void)arg; memset(out, 0, sizeof(*out)); return ESP_OK;
}
BaseType_t xTaskCreatePinnedToCore(TaskFunction_t task, const char *name,
    uint32_t stack, void *arg, UBaseType_t priority, TaskHandle_t *handle, BaseType_t core)
{
    (void)name; (void)stack; (void)priority; (void)handle; (void)core;
    if (fail_task || (fail_capture && task == capture)) return pdFAIL;
    ++starts;
    if (task == owner) { owner_task = task; owner_arg = arg; }
    return pdPASS;
}
void vTaskDelete(TaskHandle_t task) { (void)task; }
static bool real_time;   /* blocks arrive by the clock, not one a sleep */
static void air(uint32_t us);
static uint32_t rests;
static int64_t rested_at, longest_us;
void vTaskDelay(TickType_t ticks)
{
    (void)ticks;
    if (real_time && !owner_task && !atomic_load(&session->capture_stop)) {
        const int64_t now = esp_timer_get_time();
        if (now - rested_at > longest_us) longest_us = now - rested_at;
        ++rests; air(1000); rested_at = esp_timer_get_time();
        return;
    }
    if (owner_task) {
        TaskFunction_t task = owner_task; owner_task = NULL; task(owner_arg); return;
    }
    ++delays; ls_shim_time_advance(3000);
    if (atomic_load(&session->capture_stop) && capture_stuck) {
        /* A capture stuck in the driver: it returns only after this many ticks. */
        --capture_stuck;
        if (atomic_load(&session->done)) done_while_stuck = true;
        return;
    }
    if (atomic_load(&session->capture_stop)) { capture(session); return; }
    if (no_samples) return;
    if (delays > 70 || stop_requested) { atomic_store(&session->stop, true); return; }
    uint8_t data[1280] = {0};
    LS_CHECK(collect(session, data, sizeof(data), first + (bad_pair ? 1 : 0)));
    first += sizeof(data)/4;
    for (; held_up; --held_up, first += sizeof(data)/4)
        LS_CHECK(collect(session, data, sizeof(data), first));
    if (lr_spec_center()) confirmed_hz = lr_spec_center();
}
static void fresh(void)
{
    lr_wf_stop(); lr_spec_enable(true); lr_spec_end();
    cfg = (ls_lora_cfg_t){.freq_hz=915000000, .sf=9, .bw_hz=125000}; original = cfg;
    configured = starts = delays = confirmed_hz = 0;
    fail_config = fail_receive = fail_task = fail_capture = no_samples = bad_pair = stop_requested = false;
    first = 0; owner_task = NULL; ls_shim_time_set(1000000);
    capture_stuck = 0; done_while_stuck = false;
    frees_seen = ls_shim_heap_outstanding();
}
static void run_owner(void)
{
    TaskFunction_t task = owner_task; owner_task = NULL; task(owner_arg);
    LS_CHECK(atomic_load(&session->done));
    LS_EQ_UINT(original.freq_hz, cfg.freq_hz); LS_EQ_INT(original.sf, cfg.sf);
    LS_EQ_UINT(original.bw_hz, cfg.bw_hz); LS_EQ_UINT(0, lr_spec_center());
}
LS_CASE(session_confirms_every_tune_and_restores_after_stop)
{
    fresh();
    for (int k=0;k<2;++k) {
        configured = delays = 0; first = 0;
        LS_EQ_INT(ESP_OK, lr_wf_start(433920000));
        LS_EQ_UINT(0, lr_spec_center());
        run_owner(); LS_EQ_UINT(433920000, confirmed_hz); LS_EQ_UINT(2, configured);
        lr_wf_stop(); LS_EQ_UINT(frees_seen, ls_shim_heap_outstanding());
    }
}
LS_CASE(configuration_receive_and_task_failures_clean_up)
{
    fresh(); fail_config = true;
    LS_EQ_INT(ESP_OK, lr_wf_start(433920000)); run_owner();
    LS_EQ_INT(ESP_FAIL, lr_wf_start(433920000)); lr_wf_stop();
    fresh(); fail_receive = true;
    LS_EQ_INT(ESP_OK, lr_wf_start(433920000)); run_owner(); lr_wf_stop();
    fresh(); fail_task = true;
    LS_EQ_INT(ESP_ERR_NO_MEM, lr_wf_start(433920000));
    LS_EQ_UINT(frees_seen, ls_shim_heap_outstanding());
}
LS_CASE(discontinuous_blocks_are_never_published_and_release_waits_for_owner)
{
    fresh(); bad_pair = true;
    LS_EQ_INT(ESP_OK, lr_wf_start(433920000)); run_owner();
    LS_EQ_INT(ESP_ERR_INVALID_RESPONSE, session->error); LS_EQ_UINT(0, confirmed_hz);
    lr_wf_stop();
    fresh(); LS_EQ_INT(ESP_OK, lr_wf_start(433920000));
    lr_wf_stop(); LS_EQ_UINT(frees_seen, ls_shim_heap_outstanding());
    LS_EQ_UINT(original.freq_hz, cfg.freq_hz);
    LS_EQ_INT(ESP_ERR_INVALID_ARG, lr_wf_start(149999999));
    LS_EQ_INT(ESP_ERR_INVALID_ARG, lr_wf_start(960000001));
}

LS_CASE(capture_task_failure_and_missing_samples_restore_configuration)
{
    fresh(); fail_capture = true;
    LS_EQ_INT(ESP_OK, lr_wf_start(433920000)); run_owner();
    LS_EQ_INT(ESP_ERR_NO_MEM, session->error); lr_wf_stop();
    fresh(); no_samples = true;
    LS_EQ_INT(ESP_OK, lr_wf_start(433920000)); run_owner();
    LS_EQ_INT(ESP_ERR_TIMEOUT, session->error); LS_EQ_UINT(0, confirmed_hz);
    lr_wf_stop(); LS_EQ_UINT(frees_seen, ls_shim_heap_outstanding());
}

static unsigned consumed, reset_seen;
static void consume_checked(void *ctx, const uint8_t *data, size_t bytes, bool spare)
{
    LS_CHECK(ctx == &consumed);
    if (!data) { ++reset_seen; return; }
    const lr2021_iq_block *b = lr2021_iq_queue_peek(&session->queue);
    LS_CHECK(b && data == b->data); LS_EQ_UINT(bytes, b->bytes);
    LS_CHECK(lr_spec_center() == session->hz);
    (void)spare; ++consumed;
}
LS_CASE(lr_fm_consumer_sees_owner_held_blocks_and_resets_before_release)
{
    fresh(); consumed = reset_seen = 0;
    LS_EQ_INT(ESP_OK, lr_wf_start_consumer(162550000, consume_checked, &consumed));
    /* A waterfall client cannot replace a listening owner. */
    LS_EQ_INT(ESP_ERR_INVALID_STATE, lr_wf_start(162550000));
    run_owner(); LS_CHECK(consumed > 20); LS_EQ_UINT(1, reset_seen);
    lr_wf_stats st; lr_wf_stop_stats(&st);
    LS_EQ_UINT(0, st.lost_pairs); LS_EQ_UINT(0, st.gaps);
    LS_EQ_UINT(frees_seen, ls_shim_heap_outstanding());
}
static unsigned waited_ok, waited_late;
static void consume_late(void *ctx, const uint8_t *data, size_t bytes, bool spare)
{
    (void)ctx; (void)bytes;
    if (!data) return;
    const unsigned waiting = atomic_load(&session->queue.write_index) - atomic_load(&session->queue.read_index);
    LS_CHECK(spare == (waiting <= NARROW_SPARE_SLOTS));
    if (spare && waiting > 1) ++waited_ok;
    if (!spare) ++waited_late;
}
/* Late means dropped in FM, and a drop shuts the squelch. */
LS_CASE(a_few_blocks_waiting_are_not_late)
{
    fresh(); waited_ok = waited_late = 0; held_up = NARROW_SPARE_SLOTS + 7;
    LS_EQ_INT(ESP_OK, lr_wf_start_consumer(162550000, consume_late, NULL));
    run_owner();
    LS_EQ_UINT(NARROW_SPARE_SLOTS - 1, waited_ok); LS_EQ_UINT(8, waited_late);
    lr_wf_stop();
}
/* The owner works on the capture's core. A receiver that needs all the time
   there is left (its late blocks dropped, as FM drops them) keeps the queue
   from ever running dry, and the idle task of that core still has to run
   within the task watchdog's 5 s: its register dump stalls the panel. */
static uint32_t block_cost_us, air_us;
static void air(uint32_t us)
{
    ls_shim_time_advance(us);
    for (air_us += us; air_us >= 2560; air_us -= 2560) {
        static const uint8_t data[1280];
        LS_CHECK(collect(session, data, sizeof(data), first));
        first += sizeof(data)/4;
    }
    if (esp_timer_get_time() > 13000000) atomic_store(&session->stop, true);
}
static void consume_slowly(void *ctx, const uint8_t *data, size_t bytes, bool spare)
{
    (void)ctx; (void)bytes;
    if (data) air(spare ? block_cost_us : 60);
}
static void run_slowly(uint32_t cost_us)
{
    fresh(); real_time = true; block_cost_us = cost_us; rests = air_us = 0; longest_us = 0;
    LS_EQ_INT(ESP_OK, lr_wf_start_consumer(463000000, consume_slowly, NULL));
    rested_at = esp_timer_get_time();
    run_owner();
    if (esp_timer_get_time() - rested_at > longest_us) longest_us = esp_timer_get_time() - rested_at;
    real_time = false;
    lr_wf_stats st; lr_wf_stop_stats(&st);
    LS_EQ_UINT(0, st.gaps);
    printf("cost %u us of 2560: %u rests, longest without one %lld ms\n", (unsigned)cost_us, (unsigned)rests, (long long)(longest_us / 1000));
}
LS_CASE(a_receiver_that_cannot_keep_up_leaves_the_idle_task_its_turn)
{
    run_slowly(1500);
    LS_CHECK(longest_us < 1000000);
    run_slowly(2700);
    LS_CHECK(longest_us < 1000000);
}
LS_CASE(lr_fm_queue_full_stops_without_blocking_and_accounts_samples)
{
    fresh(); consumed = reset_seen = 0;
    LS_EQ_INT(ESP_OK, lr_wf_start_consumer(162550000, consume_checked, &consumed));
    uint8_t data[1280] = {0};
    for (unsigned i=0; i<LR2021_IQ_QUEUE_SLOTS; ++i)
        LS_CHECK(collect(session, data, sizeof(data), i*320));
    LS_CHECK(!collect(session, data, sizeof(data), LR2021_IQ_QUEUE_SLOTS*320));
    lr_wf_stats st; lr_wf_get_stats(&st);
    LS_EQ_UINT(320, st.lost_pairs); LS_EQ_UINT(1, st.gaps);
    /* Terminating capture abandons every queued block, counted after join. */
    stop_requested = true;
    lr_wf_stop_stats(&st);
    LS_EQ_UINT((LR2021_IQ_QUEUE_SLOTS+1)*320, st.lost_pairs);
    LS_EQ_UINT(1, reset_seen);
}
LS_CASE(lr_fm_gap_never_bridges_discriminator_history)
{
    fresh(); bad_pair = true; consumed = reset_seen = 0;
    LS_EQ_INT(ESP_OK, lr_wf_start_consumer(162550000, consume_checked, &consumed));
    run_owner();
    lr_wf_stats st; lr_wf_stop_stats(&st);
    LS_EQ_UINT(0, consumed); LS_EQ_UINT(1, reset_seen);
    LS_EQ_UINT(321, st.lost_pairs); LS_EQ_UINT(1, st.gaps);
}

LS_CASE(lriq_subghz_lf_receive_above_tx_band)
{
    fresh();test_caps=LS_LORA_CAP_BAND_1G5_2G5;
    LS_EQ_INT(ESP_OK,lr_wf_start(990000000));run_owner();
    LS_EQ_UINT(990000000,confirmed_hz);lr_wf_stop();
    LS_EQ_INT(ESP_ERR_INVALID_ARG,lr_wf_start(1000000000));
    test_caps=0;
}

/* No samples and a capture that does not return (the 11-25 FM freeze): the
   owner stops waiting after CAPTURE_WAIT_US and reports the session done
   with a timeout while the capture is still out, so a stop does not wait on
   it; it frees nothing until the capture returns, then restores the setup. */
LS_CASE(stuck_capture_is_reported_done_with_timeout_and_freed_after_it_returns)
{
    fresh(); no_samples = true; consumed = reset_seen = 0;
    capture_stuck = (CAPTURE_WAIT_US + 1500000) / 3000;
    LS_EQ_INT(ESP_OK, lr_wf_start_consumer(162550000, consume_checked, &consumed));
    run_owner();
    LS_CHECK(done_while_stuck);
    LS_EQ_UINT(0, capture_stuck);
    LS_EQ_INT(ESP_ERR_TIMEOUT, session->error);
    LS_EQ_UINT(1, reset_seen);
    LS_EQ_UINT(0, consumed);
    lr_wf_stats st; lr_wf_stop_stats(&st);
    LS_CHECK(st.done); LS_EQ_INT(ESP_ERR_TIMEOUT, st.error);
    LS_CHECK(session == NULL);
    LS_EQ_UINT(frees_seen, ls_shim_heap_outstanding());
    LS_EQ_UINT(0, atomic_load(&s_orphans));
    /* Nothing is left holding the radio: the next session starts. */
    no_samples = false;
    LS_EQ_INT(ESP_OK, lr_wf_start(433920000)); run_owner(); lr_wf_stop();
    LS_EQ_UINT(frees_seen, ls_shim_heap_outstanding());
}

static void other_consumer(void *ctx, const uint8_t *data, size_t bytes, bool spare)
{
    (void)ctx; (void)data; (void)bytes; (void)spare; LS_CHECK(false);
}
LS_CASE(owner_checked_stop_leaves_another_owners_session_alone)
{
    static const char wf_tag = 0;
    fresh(); consumed = reset_seen = 0;
    LS_EQ_INT(ESP_OK, lr_wf_start_consumer(162550000, consume_checked, &consumed));
    session_t *s = session;
    LS_CHECK(!lr_wf_stop_if(other_consumer, &consumed));
    LS_CHECK(!lr_wf_stop_if(consume_checked, NULL));
    LS_CHECK(!lr_wf_stop_if(NULL, NULL));
    LS_CHECK(!lr_wf_stop_if(NULL, (void *)&wf_tag));
    LS_CHECK(session == s && !atomic_load(&s->stop));
    LS_CHECK(lr_wf_stop_if(consume_checked, &consumed));
    LS_CHECK(session == NULL);
    LS_EQ_UINT(frees_seen, ls_shim_heap_outstanding());
    /* Consumer-less owners are told apart by their tag. */
    LS_EQ_INT(ESP_OK, lr_wf_start_consumer(433920000, NULL, (void *)&wf_tag));
    LS_CHECK(!lr_wf_stop_if(NULL, NULL));
    LS_EQ_INT(ESP_ERR_INVALID_STATE, lr_wf_start(433920000));
    LS_CHECK(session != NULL);
    LS_CHECK(lr_wf_stop_if(NULL, (void *)&wf_tag));
    LS_CHECK(session == NULL);
    LS_CHECK(!lr_wf_stop_if(NULL, (void *)&wf_tag));
    LS_EQ_UINT(frees_seen, ls_shim_heap_outstanding());
}
