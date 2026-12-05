/* Feed offset-binary USB reads through the real stream, trigger and LAP mailbox. */
#define main phase1_unused_main
#include "test_lap_phase1.c"
#undef main
#include "ls_lap_sdr.h"
#include "ls_lap_radio_io.h"
#include "freertos/task.h"
#include <math.h>

enum { RATE = 250000, HZ = 915000000, PAIRS_MS = RATE / 1000 };
static enum { IDLE, BURST, OOK, RECOVERY, WANDER, CLIP, WEAK_FLOOR, PERIODIC } scenario;
static int kind;
static unsigned at, rng, changes, last_change;
static int requested, setting;
/* 19.9 is exactly 3 dB below 22.9, while 21.9 is inside that margin. */
static const int rtl_gains[] = {157, 197, 199, 219, 229, 280, 297, 328, 364};
enum { PERIODIC_BURSTS = 110, FRESH_BURST_MS = 307800 };
extern uint32_t (*ls_lap_api_host_clock)(void);
static uint32_t sample_ms(void) { return at / PAIRS_MS; }
static int tuner_gains(void *ctx, int *dst, int cap)
{
    (void)ctx;
    const int count = sizeof(rtl_gains) / sizeof(rtl_gains[0]);
    assert(kind == LAP_RADIO_KIND_RTL && cap >= count);
    memcpy(dst, rtl_gains, sizeof(rtl_gains));
    return count;
}
static ls_lap_sdr_burst_t *stream;

/* The producer runs synchronously and the sample clock already measures elapsed time. */
void __wrap_vTaskDelay(TickType_t ticks) { (void)ticks; }
bool ls_shim_timer_notify_wait(void) { return false; }
bool __wrap_ls_lap_burst_range(int r, uint64_t hz) { return r == 0 && hz == HZ; }
int __wrap_ls_lap_burst_hw_start(ls_lap_burst_t *b, int r, const lap_burst_config_t *c, int step)
{
    assert(r == 0 && step == 1);
    return ls_lap_sdr_burst_start(&stream, b, c);
}
int __wrap_ls_lap_burst_hw_poll(int r, int *step) { (void)r; (void)step; return ls_lap_sdr_burst_poll(stream); }
void __wrap_ls_lap_burst_hw_stop(ls_lap_burst_t *b, int r) { (void)r; ls_lap_sdr_burst_stop(&stream, b); }

static int radios(lap_radio_info_t *info, int cap)
{
    assert(cap > 0);
    *info = (lap_radio_info_t){ .kind = kind, .present = true, .features = LAP_RXF_BURST | LAP_RXF_IQ,
        .gain_max = 496, .min_hz = HZ, .max_hz = HZ, .min_rate = RATE, .max_rate = RATE };
    return 1;
}
static ls_radio_err_t configure(void *ctx, const ls_radio_iq_config_t *want, ls_radio_iq_config_t *got)
{
    (void)ctx;
    assert(want->gain_mode == LS_RADIO_GAIN_MANUAL);
    setting = want->gain_tenths_db;
    assert(setting == (requested == LAP_GAIN_AUTO ?
           (kind == LAP_RADIO_KIND_RTL ? 297 : 240) : requested));
    *got = *want;
    return LS_RADIO_OK;
}
static ls_radio_err_t ok(void *ctx) { (void)ctx; return LS_RADIO_OK; }
static void cancel(void *ctx) { (void)ctx; }
static ls_radio_err_t gain(void *ctx, ls_radio_gain_mode_t mode, int g, int *actual)
{
    (void)ctx;
    assert(requested == LAP_GAIN_AUTO && mode == LS_RADIO_GAIN_MANUAL);
    assert(at - last_change >= 400 * PAIRS_MS);
    if (scenario == CLIP) {
        /* The near-rail burst must finish, including the 12 ms hang. */
        assert(at >= 812 * PAIRS_MS && at < 820 * PAIRS_MS && !changes);
        assert(g == (kind == LAP_RADIO_KIND_RTL ? 229 : 180));
    } else if (scenario == PERIODIC) {
        static const int expected[] = {
            229, 157,                /* Clips at 29.7 and 22.9 dB. */
            197, 199,                /* After the hold, stop at 19.9 dB. */
            219, 229, 280, 297, 328, 364, /* Weak floor after expiry. */
            297, 328                 /* Fresh clip at 36.4 dB. */
        };
        assert(changes < sizeof(expected) / sizeof(expected[0]) && g == expected[changes]);
        unsigned ms = sample_ms();
        if (g < setting) {
            unsigned end_ms = (changes < 2 ? 300 + 2500 * changes : FRESH_BURST_MS) + 212;
            assert(ms >= end_ms && ms < end_ms + 8); /* includes the 12 ms hang */
        } else if (changes == 2 || changes == 11) {
            unsigned elapsed_ms = (at - last_change) / PAIRS_MS;
            /* A burst at the first hold boundary restarts the weak-floor dwell. */
            assert(elapsed_ms >= 30000 && elapsed_ms < (changes == 2 ? 30500 : 30008));
        } else {
            assert(at - last_change >= 520 * PAIRS_MS);
            if (g == 219) {
                /* The last clipped read overlaps the end of burst two at 3000 ms. */
                assert(ms >= 303000 && ms < 303012);
            }
        }
    } else {
        assert(scenario == WEAK_FLOOR && g > setting);
        assert(at - last_change >= 520 * PAIRS_MS);
    }
    setting = *actual = g;
    last_change = at;
    ++changes;
    return LS_RADIO_OK;
}
static ls_radio_err_t tune(void *ctx, uint64_t hz, bool fast, uint64_t *actual)
{
    (void)ctx; (void)fast; *actual = hz; return LS_RADIO_OK;
}
static int noise(int scale)
{
    rng = rng * 1664525u + 1013904223u;
    return ((int)(rng >> 28) - 8) * scale;
}
static ls_radio_err_t samples(void *ctx, void *dst, size_t cap, uint32_t timeout, size_t *bytes)
{
    (void)ctx; (void)timeout;
    unsigned duration_ms = scenario == PERIODIC ? FRESH_BURST_MS + 33000 : 3000;
    if (at >= duration_ms * PAIRS_MS) return LS_RADIO_ERR_DISCONNECTED;
    size_t pairs = cap / 2 < 1333 ? cap / 2 : 1333;
    uint8_t *out = dst;
    static double envelope;
    for (size_t n = 0; n < pairs; ++n, ++at) {
        unsigned ms = at / PAIRS_MS;
        /* A quiet first transfer, then a stationary -6 dBFS complex offset.
           One low 1 ms block per 650 ms releases a stale trigger's suppression. */
        int scale = ms < 30 || ms % 650 == 649 ? 0 : 1;
        if (scenario == RECOVERY && ms >= 400) scale = 2;
        int i = (ms < 30 ? 0 : 50) + noise(scale);
        int q = (ms < 30 ? 0 : -40) + noise(scale);
        if (scenario == WANDER) {
            /* +/-3 dB ripple with a slower +/-4 dB gain drift. */
            if (at % PAIRS_MS == 0) {
                double db = 3 * sin(2 * M_PI * ms / 120) + 4 * sin(2 * M_PI * ms / 1100);
                envelope = 4 * pow(10, db / 20);
            }
            i = (int)lround(noise(1) * envelope);
            q = (int)lround(noise(1) * envelope);
        } else if (scenario == CLIP) {
            if (ms >= 600 && ms < 800)
                i = (at & 1) ? 125 : -125;
            else if (changes) {
                /* A gain-write transient followed by a new stationary floor. */
                i = noise(3);
                q = at - last_change < 100 * PAIRS_MS ? ((at & 1) ? 127 : -128) : noise(3);
            }
        } else if (scenario == PERIODIC &&
                   ((ms >= 300 && ms < 300 + 2500 * PERIODIC_BURSTS && (ms - 300) % 2500 < 200) ||
                    (ms >= FRESH_BURST_MS && ms < FRESH_BURST_MS + 200))) {
            int clip_setting = ms < FRESH_BURST_MS ? 229 : 364;
            int amplitude = setting >= clip_setting ? 127 : 60;
            i = at & 1 ? amplitude : -amplitude;
            q = 0;
        } else if (scenario == WEAK_FLOOR || scenario == PERIODIC) {
            i = noise(1) / 6;
            q = noise(1) / 6;
        } else if (scenario == OOK && ms >= 2400 && ms < 2600) {
            /* Key a carrier at zero IF, with two half-symbols per power block. */
            if ((at / 125) % 2) i += 52;
        } else if (scenario != IDLE && ms >= 2400 && ms < 2600) {
            /* Continuous phase, alternating positive and negative FSK deviations. */
            unsigned phase = (ms / 2) % 2 ? (4u - at % 4) % 4 : at % 4;
            int amplitude = scenario == BURST ? 9 : 52;
            i += phase == 0 ? amplitude : phase == 2 ? -amplitude : 0;
            q += phase == 1 ? amplitude : phase == 3 ? -amplitude : 0;
        }
        out[2*n] = (uint8_t)(128 + i);
        out[2*n+1] = (uint8_t)(128 + q);
    }
    *bytes = 2 * pairs;
    return LS_RADIO_OK;
}

static void listen_case(int radio_kind, int gain_request)
{
    kind = radio_kind;
    requested = gain_request;
    at = last_change = changes = 0;
    rng = 1;
    static const ls_radio_driver_ops_t ops = { .iq_configure = configure, .iq_start = ok, .iq_stop = ok,
        .fe_gains = tuner_gains, .iq_set_gain = gain, .iq_retune = tune, .iq_read = samples, .cancel_read = cancel };
    const ls_radio_range_t freq = {HZ, HZ}, rate = {RATE, RATE};
    const char *id = kind == LAP_RADIO_KIND_RTL ? LS_RADIO_ENDPOINT_RTL_USB : LS_RADIO_ENDPOINT_HACKRF_USB;
    ls_radio_endpoint_t ep = { .endpoint_id = id, .name = id, .capabilities = LS_RADIO_RX_IQ_U8,
        .iq_formats = LS_RADIO_IQ_FORMAT_U8_INTERLEAVED, .frequency_ranges = &freq, .frequency_range_count = 1,
        .sample_rate_ranges = &rate, .sample_rate_range_count = 1, .ops = &ops };
    assert(ls_radio_endpoint_register(&ep) == LS_RADIO_OK);
    static const ls_lap_rx_backend_t backend = {.list = radios};
    ls_lap_radio_set_backend(&backend);
    begin("listen", 1);
    lap_app_t app = {.id = "listen", .flags = LAP_CAP_RADIO_RX};
    ls_lap_radio_begin(&app);
    ls_lap_api_callback(false);
    ls_lap_radio_service();
    ls_lap_api_callback(true);
    lap_burst_config_t cfg = {.size = sizeof(cfg), .version = 1, .center_hz = HZ,
        .gain_tenths_db = requested, .trigger_tenths_db = 30, .max_ms = 600,
        .pre_ms = 2, .hang_ms = 12};
    int h = lap_burst_start(0, &cfg);
    assert(h > 0);
    ls_lap_api_callback(false);
    ls_lap_radio_service();
    ls_lap_api_callback(true);
    lap_burst_status_t st;
    assert(!lap_burst_status(h, &st) && st.state == LAP_RX_ENODEV);
    assert(st.gain_tenths_db == requested);
    bool quiet = scenario == IDLE || scenario == WANDER || scenario == WEAK_FLOOR;
    unsigned expected = quiet ? 0 : scenario == RECOVERY ? 2 : 1;
    if (scenario == WEAK_FLOOR) assert(changes >= 2);
    else if (scenario == PERIODIC) {
        /* The synchronous producer fills the mailbox before the reader runs. */
        assert(st.bursts >= 4 && st.dropped <= PERIODIC_BURSTS + 1);
        expected = PERIODIC_BURSTS + 1 - st.dropped;
        assert(changes == 12 && setting == 328);
        assert(st.floor_tenths_dbfs < -360);
    } else assert(changes == (unsigned)(scenario == CLIP && requested == LAP_GAIN_AUTO));
    fprintf(stderr, "%s captures %u, expected %u, floor %d/10 dBFS\n", id, (unsigned)st.bursts, expected, st.floor_tenths_dbfs);
    assert(st.bursts == expected);
    lap_burst_meta_t m;
    if (scenario == RECOVERY) {
        assert(lap_burst_next(h, &m) == 1 && (m.flags & LAP_BURST_TRUNCATED));
        assert(m.pairs == 600 * PAIRS_MS);
        assert(st.floor_tenths_dbfs > -230 && st.floor_tenths_dbfs < -180);
    }
    if (scenario == PERIODIC) {
        for (unsigned n = 0; n < expected; ++n) {
            assert(lap_burst_next(h, &m) == 1 && !(m.flags & LAP_BURST_TRUNCATED));
            assert(!!(m.flags & LAP_BURST_CLIPPED) == (n < 2 || n == PERIODIC_BURSTS));
        }
    } else if (!quiet) {
        assert(lap_burst_next(h, &m) == 1 && !(m.flags & LAP_BURST_TRUNCATED));
        assert(m.trigger_pair == 2 * PAIRS_MS);
        assert(m.pairs >= 213 * PAIRS_MS && m.pairs <= 215 * PAIRS_MS);
        int8_t iq[1000];
        assert(lap_burst_read(h, 0, iq, 500) == 500);
        int si = 0, sq = 0;
        for (int n = 0; n < 500; ++n) { si += iq[2*n]; sq += iq[2*n+1]; }
        assert(abs(si) < 2 * 500 && abs(sq) < 2 * 500);
    }
    assert(lap_burst_next(h, &m) == 0);
    lap_burst_stop(h);
    ls_lap_api_callback(false);
    ls_lap_radio_service();
    end();
    assert(ls_radio_endpoint_unregister(id) == LS_RADIO_OK);
}

int main(int argc, char **argv)
{
    assert(argc == 2);
    if (!strcmp(argv[1], "idle")) scenario = IDLE;
    else if (!strcmp(argv[1], "burst")) scenario = BURST;
    else if (!strcmp(argv[1], "ook")) scenario = OOK;
    else { assert(!strcmp(argv[1], "recovery")); scenario = RECOVERY; }
    ls_shim_task_execute_on_create(pdTRUE);
    ls_lap_api_host_clock = sample_ms;
    int selected = scenario;
    const int kinds[] = {LAP_RADIO_KIND_RTL, LAP_RADIO_KIND_HACKRF};
    for (unsigned n = 0; n < 2; ++n) {
        scenario = selected;
        listen_case(kinds[n], LAP_GAIN_AUTO);
        if (selected == IDLE) {
            scenario = WANDER;
            listen_case(kinds[n], LAP_GAIN_AUTO);
            scenario = WEAK_FLOOR;
            listen_case(kinds[n], LAP_GAIN_AUTO);
        } else if (selected == BURST) {
            scenario = CLIP;
            listen_case(kinds[n], LAP_GAIN_AUTO);
            listen_case(kinds[n], 0);
            listen_case(kinds[n], 152);
            if (kinds[n] == LAP_RADIO_KIND_RTL) {
                scenario = PERIODIC;
                listen_case(kinds[n], LAP_GAIN_AUTO);
            }
        }
    }
    return 0;
}
