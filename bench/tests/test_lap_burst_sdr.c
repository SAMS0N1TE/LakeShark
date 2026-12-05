/* Real LAP worker, endpoint registry and SDR task with deterministic USB reads. */
#define main phase1_unused_main
#include "test_lap_phase1.c"
#undef main
#include "ls_lap_sdr.h"
#include "ls_lap_radio_io.h"
#include "freertos/task.h"
#include <pthread.h>
#include <stdatomic.h>

typedef struct {
    const char *id;
    uint64_t hz;
    int kind;
    ls_radio_iq_config_t want;
    unsigned reads;
    bool bad_rate;
} dongle_t;

static dongle_t dev[] = {
    { .id = LS_RADIO_ENDPOINT_RTL_USB, .hz = 915000000, .kind = LAP_RADIO_KIND_RTL },
    { .id = LS_RADIO_ENDPOINT_HACKRF_USB, .hz = UINT64_C(5700000000), .kind = LAP_RADIO_KIND_HACKRF },
};
static ls_lap_sdr_burst_t *streams[2];

/* The stop test leaves the production task in a USB read while LAP closes. */
static bool concurrent;
static atomic_bool reading;
static pthread_t thread;
static void (*task_entry)(void *);
static void *thread_main(void *arg) { task_entry(arg); return NULL; }

BaseType_t __real_xTaskCreatePinnedToCore(TaskFunction_t, const char *, uint32_t, void *,
                                         UBaseType_t, TaskHandle_t *, BaseType_t);
BaseType_t __wrap_xTaskCreatePinnedToCore(TaskFunction_t fn, const char *name, uint32_t stack,
        void *arg, UBaseType_t priority, TaskHandle_t *handle, BaseType_t core_id)
{
    if (!concurrent)
        return __real_xTaskCreatePinnedToCore(fn, name, stack, arg, priority, handle, core_id);
    task_entry = fn;
    return pthread_create(&thread, NULL, thread_main, arg) ? pdFAIL : pdPASS;
}

/* The LAP fixture supplies its own clock and has no scheduled timer notifications. */
bool ls_shim_timer_notify_wait(void) { return false; }

static ls_radio_err_t configure(void *ctx, const ls_radio_iq_config_t *want, ls_radio_iq_config_t *got)
{
    dongle_t *d = ctx;
    d->want = *want;
    *got = *want;
    got->bandwidth_hz = 1750000;
    got->gain_tenths_db = 230;
    if (d->bad_rate) ++got->sample_rate_hz;
    return LS_RADIO_OK;
}
static ls_radio_err_t start_rx(void *ctx)
{
    ((dongle_t *)ctx)->reads = 0;
    return LS_RADIO_OK;
}
static ls_radio_err_t stop_rx(void *ctx) { (void)ctx; return LS_RADIO_OK; }
static ls_radio_err_t read_rx(void *ctx, void *out, size_t cap, uint32_t timeout, size_t *bytes)
{
    if (concurrent) {
        atomic_store(&reading, true);
        vTaskDelay(2);
        *bytes = 0;
        return LS_RADIO_ERR_TIMEOUT;
    }
    unsigned n = ((dongle_t *)ctx)->reads++;
    assert(cap >= 500 && timeout);
    if (!n) { *bytes = 0; return LS_RADIO_ERR_TIMEOUT; }
    if (n == 9 && ((dongle_t *)ctx)->kind == LAP_RADIO_KIND_HACKRF) return LS_RADIO_ERR_IO;
    if (n > 20) return LS_RADIO_ERR_IO;
    bool loud = n >= 7 && n < 12;
    for (unsigned i = 0; i < 250; ++i) {
        uint8_t *p = (uint8_t *)out + 2 * i;
        p[0] = loud ? ((i / 8) % 2 ? 255 : 0) : 128 + (i & 1);
        p[1] = loud ? 127 : 128;
    }
    *bytes = 500;
    return LS_RADIO_OK;
}
static bool transport(void *ctx, ls_radio_iq_transport_t *out)
{
    dongle_t *d = ctx;
    if (d->kind != LAP_RADIO_KIND_RTL) return false;
    *out = (ls_radio_iq_transport_t){ .known = true, .epoch = 1,
        .ring_rejected_bytes = d->reads >= 10 ? 500 : 0 };
    return true;
}
static void cancel_rx(void *ctx) { (void)ctx; }
static ls_radio_err_t gain_rx(void *ctx, ls_radio_gain_mode_t mode, int gain, int *out)
{
    (void)ctx; (void)mode; *out = gain; return LS_RADIO_OK;
}
static ls_radio_err_t tune_rx(void *ctx, uint64_t hz, bool fast, uint64_t *out)
{
    (void)ctx; (void)fast; *out = hz; return LS_RADIO_OK;
}
static void register_rx(dongle_t *d)
{
    static const ls_radio_driver_ops_t ops = {
        .iq_transport_status = transport, .iq_configure = configure, .iq_start = start_rx, .iq_stop = stop_rx,
        .iq_set_gain = gain_rx, .iq_retune = tune_rx, .iq_read = read_rx, .cancel_read = cancel_rx,
    };
    const ls_radio_range_t freq = { d->hz - 1000000, d->hz + 1000000 }, rate = {250000, 250000};
    ls_radio_endpoint_t endpoint = {
        .endpoint_id = d->id, .name = d->id, .capabilities = LS_RADIO_RX_IQ_U8,
        .iq_formats = LS_RADIO_IQ_FORMAT_U8_INTERLEAVED, .frequency_ranges = &freq,
        .frequency_range_count = 1, .sample_rate_ranges = &rate, .sample_rate_range_count = 1,
        .ops = &ops, .driver_ctx = d,
    };
    assert(ls_radio_endpoint_register(&endpoint) == LS_RADIO_OK);
}
static int list_rx(lap_radio_info_t *info, int max)
{
    int n = max < 2 ? max : 2;
    for (int i = 0; i < n; ++i)
        info[i] = (lap_radio_info_t){ .present = true, .kind = dev[i].kind,
            .features = LAP_RXF_BURST | LAP_RXF_IQ, .min_hz = dev[i].hz - 1000000,
            .max_hz = dev[i].hz + 1000000, .min_rate = 225001, .max_rate = 2000000, .gain_max = 496 };
    return n;
}

/* Substitute just the board dispatch in this target. */
bool __wrap_ls_lap_burst_range(int radio, uint64_t hz)
{
    return radio >= 0 && radio < 2 && hz == dev[radio].hz;
}
int __wrap_ls_lap_burst_hw_start(ls_lap_burst_t *b, int r, const lap_burst_config_t *c, int step)
{
    assert(ls_lap_burst_kind(b) == dev[r].kind && step != 0);
    return ls_lap_sdr_burst_start(&streams[r], b, c);
}
int __wrap_ls_lap_burst_hw_poll(int r, int *step)
{
    (void)step;
    return ls_lap_sdr_burst_poll(streams[r]);
}
void __wrap_ls_lap_burst_hw_stop(ls_lap_burst_t *b, int r)
{
    ls_lap_sdr_burst_stop(&streams[r], b);
}
static void pump(void)
{
    ls_lap_api_callback(false);
    ls_lap_radio_service();
    ls_lap_api_callback(true);
}
static lap_burst_config_t config(int r)
{
    return (lap_burst_config_t){.size = sizeof(lap_burst_config_t), .version = 1, .count = 1,
        .center_hz = dev[r].hz, .gain_tenths_db = r ? LAP_GAIN_AUTO : 235, .hang_ms = 2};
}
static void capture_case(int r)
{
    dongle_t *d = &dev[r];
    lap_burst_config_t c = config(r);
    c.rate_hz = 300000;
    assert(lap_burst_start(r, &c) == LAP_RX_ERANGE);
    c.rate_hz = 0;
    c.bandwidth_hz = 250001;
    assert(lap_burst_start(r, &c) == LAP_RX_ERANGE);
    c.bandwidth_hz = r ? 25000 : 0;
    c.flags = LAP_BURST_ONLY_TX;
    ls_lap_tx_air_start(1 - r, 17, 995000);
    int h = lap_burst_start(r, &c);
    assert(h > 0 && lap_burst_start(r, &c) == LAP_RX_EBUSY);
    lap_rx_config_t rx = {.center_hz = d->hz, .rate_hz = 250000};
    assert(lap_rx_open(r, &rx) == LAP_RX_EBUSY);
    pump();
    pump();
    lap_burst_status_t st;
    assert(lap_burst_status(h, &st) == 0 && st.state == LAP_BURST_DONE && st.bursts == 1);
    assert(st.overflows == 1);
    assert(st.center_hz == d->hz && st.rate_hz == 250000 && st.bandwidth_hz == (r ? 25000 : 250000));
    assert(st.gain_tenths_db == (r ? LAP_GAIN_AUTO : 230));
    assert(d->want.center_hz == d->hz && d->want.sample_rate_hz == st.rate_hz);
    assert(d->want.bandwidth_hz == st.bandwidth_hz);
    assert(d->want.gain_mode == LS_RADIO_GAIN_MANUAL);
    assert(d->want.gain_tenths_db == (r ? 240 : 235));
    assert(ls_shim_task_last_priority() == 4 && ls_shim_task_last_core_id() == 0);
    assert(ls_shim_task_last_stack_depth() == 4096);
    lap_burst_meta_t m;
    assert(lap_burst_next(h, &m) == 1 && m.center_hz == st.center_hz && m.rate_hz == st.rate_hz);
    assert(!(m.flags & LAP_BURST_SYNTHETIC) && m.gain_tenths_db == st.gain_tenths_db);
    assert(m.tx == 17 && (m.flags & LAP_BURST_DURING_TX) && (m.flags & LAP_BURST_GAP));
    assert(m.start_us >= 995000 && m.start_us <= 1010000);
    ls_lap_tx_air_end(17, 1010000);
    int8_t iq[128];
    assert(lap_burst_read(h, m.trigger_pair, iq, 64) == 64);
    int low = 127, high = -128;
    for (int n = 0; n < 64; ++n) {
        if (iq[2*n] < low) low = iq[2*n];
        if (iq[2*n] > high) high = iq[2*n];
        assert(r ? abs(iq[2*n+1]) <= 1 : iq[2*n+1] == -1);
    }
    assert(r ? (low > -128 && low < -40 && high < 127 && high > 40) : (low == -128 && high == 127));
    lap_burst_stop(h);
    pump();
    assert(!streams[r]);
    ls_radio_endpoint_info_t info;
    assert(ls_radio_endpoint_get(d->id, &info) == LS_RADIO_OK && !info.leased && !info.streaming);
}
static void stop_while_reading(void)
{
    lap_burst_config_t c = config(0);
    concurrent = true;
    int h = lap_burst_start(0, &c);
    assert(h > 0);
    pump();
    for (unsigned i = 0; !atomic_load(&reading) && i < 1000; ++i) vTaskDelay(1);
    assert(atomic_load(&reading));
    pump();
    lap_burst_status_t st;
    /* The read is blocked before any sample arrives: the route reports
       LISTENING only once samples flow, so it is still opening here. */
    assert(!lap_burst_status(h, &st) && st.state == LAP_BURST_OPENING);
    ls_radio_session_t *session;
    assert(ls_lap_sdr_acquire(dev[0].id, c.center_hz, 250000, &session) == LS_RADIO_ERR_BUSY);
    lap_burst_stop(h);
    pump();
    assert(pthread_join(thread, NULL) == 0 && !streams[0]);
    concurrent = false;
    assert(ls_lap_sdr_acquire(dev[0].id, c.center_hz, 250000, &session) == LS_RADIO_OK);
    ls_radio_release(session);
    lap_rx_config_t rx = {.center_hz = c.center_hz, .rate_hz = 250000};
    int iq = lap_rx_open(0, &rx);
    assert(iq > 0 && lap_burst_start(0, &c) == LAP_RX_EBUSY);
    lap_rx_close(iq);
    pump();
}

static void failure_cases(void)
{
    ls_radio_session_t *other;
    assert(ls_lap_sdr_acquire(dev[0].id, dev[0].hz, 250000, &other) == LS_RADIO_OK);
    lap_burst_config_t c = config(0);
    int h = lap_burst_start(0, &c);
    assert(h > 0);
    pump();
    lap_burst_status_t st;
    assert(!lap_burst_status(h, &st) && st.state == LAP_RX_EBUSY);
    lap_burst_stop(h);
    pump();
    ls_radio_endpoint_info_t info;
    assert(ls_radio_endpoint_get(dev[0].id, &info) == LS_RADIO_OK && info.leased);
    ls_radio_release(other);
    dev[0].bad_rate = true;
    h = lap_burst_start(0, &c);
    assert(h > 0);
    pump();
    assert(!lap_burst_status(h, &st) && st.state == LAP_RX_ERANGE);
    assert(ls_radio_endpoint_get(dev[0].id, &info) == LS_RADIO_OK && !info.leased);
    lap_burst_stop(h);
    pump();
    dev[0].bad_rate = false;
}

extern uint32_t (*ls_lap_api_host_clock)(void);
static uint32_t clock_ms(void) { return 1000; }

int main(void)
{
    ls_lap_api_host_clock = clock_ms;
    register_rx(&dev[0]);
    register_rx(&dev[1]);
    ls_shim_task_execute_on_create(pdTRUE);
    static const ls_lap_rx_backend_t backend = {.list = list_rx};
    ls_lap_radio_set_backend(&backend);
    begin("burst-sdr", 1);
    lap_app_t app = {.id = "burst-sdr", .flags = LAP_CAP_RADIO_RX};
    ls_lap_radio_begin(&app);
    pump();
    stop_while_reading();
    failure_cases();
    capture_case(0);
    capture_case(1);
    end();
    pump();
    assert(ls_radio_endpoint_unregister(dev[0].id) == LS_RADIO_OK);
    assert(ls_radio_endpoint_unregister(dev[1].id) == LS_RADIO_OK);
    puts("SDR lease contention, release, rate, filtered and full-band burst reads passed");
    return 0;
}
