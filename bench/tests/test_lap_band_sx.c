/* lap_band_start on an SX1262: the board side of ls_lap_lr210.inc over a radio
   that looks at one frequency at a time. */
#include "ls_test.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <stdatomic.h>
#include <string.h>
#include "ls_lora.h"
#include "ls_lora_priv.h"
#include "ls_lap_context.h"
#include "ls_lap_radio_io.h"
#include "ls_lap_api.h"
#include "ls_lap_sys.h"
#include "../../components/lakeshark/board/ls_lora_plan.inc"

/* What ls_lap_radio_io.c has around the file. */
static struct { int id, kind; } p4_rx_slots[LS_LAP_CONTEXTS];
static struct { struct { int state; } status; } p4_tx;
#define p4_rx (p4_rx_slots[0])
static atomic_int p4_physical_tx;
static int locked;
static void lk(void) { LS_EQ_INT(locked++, 0); }
static void ul(void) { LS_EQ_INT(--locked, 0); }
static bool ptr(const void *p, size_t n) { return p && n; }
static int next_id;
static int handle(void) { return ++next_id; }
static void (*worker)(void *);
static void *worker_arg;
#define xTaskCreateWithCaps(f, name, stack, arg, prio, out, caps) (worker = (f), worker_arg = (arg), pdPASS)
#define ESP_PLATFORM 1
#undef LS_LAP_HOST_TEST
static void between(void);
#define vTaskDelay(t) between()
#include "../../components/apps/tui/ls_lap_lr210.inc"
#undef vTaskDelay

/* The radio. A carrier, a wait of the filter's time for each look, 20 ms a pass. */
static uint32_t s_lo, s_hi, carrier;
static int begun, ended, at, look, fail;
static ls_lora_chip_t chip = LS_LORA_CHIP_SX126X;
ls_lora_chip_t ls_lora_fitted(void) { return chip; }
uint32_t ls_lora_fitted_caps(void) { return 0; }
esp_err_t ls_lora_scan_begin(uint32_t lo, uint32_t hi)
{
    LS_CHECK(lo >= 150000000u && hi <= 960000000u && hi > lo);
    s_lo = lo; s_hi = hi; at = look = 0; begun++;
    return ESP_OK;
}
int ls_lora_scan_pass(float *dbm, int n, bool *done)
{
    ls_lora_scan_plan_t p;
    *done = false;
    if (fail) { fail--; return 0; }
    ls_lora_scan_plan(s_lo, s_hi, n, &p);
    for (int64_t t0 = esp_timer_get_time(); at < n && esp_timer_get_time() - t0 < 20000; at++) {
        const uint32_t hz = ls_lora_scan_look_hz(s_lo, s_hi, n, at, p.looks, look);
        const uint32_t off = hz > carrier ? hz - carrier : carrier - hz;
        const float v = off <= p.bw_hz / 2 ? -80 : -120;
        if (!look || v > dbm[at]) dbm[at] = v;
        ls_shim_time_advance(p.settle_us * (p.bw_hz <= 125000 ? 2 : 1) + 1600);
    }
    if (at == n) { at = 0; if (++look == p.looks) { look = 0; *done = true; } }
    return n;
}
esp_err_t ls_lora_scan_end(void) { ended++; return ESP_OK; }

static ls_lora_cfg_t set;
const ls_lora_cfg_t *ls_lora_cfg(void) { return &set; }
bool ls_mesh_radio_hold(bool on) { return on; }
bool ls_lap_api_inside(void) { return true; }
uint32_t ls_lap_granted(void) { return LAP_CAP_RADIO_RX; }

static lap_band_row_t row;
static float dbm[LAP_BAND_COLUMNS];
static int h, got, rows, want_rows;
static uint32_t next_lo, next_hi;
/* The app's turn, wherever the worker rests. */
static void between(void)
{
    const int n = lap_band_row(h, dbm, LAP_BAND_COLUMNS, &row);
    LS_CHECK(n >= 0);
    if (n <= 0) return;
    got = n;
    if (++rows < want_rows) return;
    if (next_hi) {
        LS_EQ_INT(lap_band_tune(h, next_lo, next_hi), 0);
        next_hi = 0; rows = 0;
    } else LS_EQ_INT(lap_band_stop(h), 0);
}
static void watch(uint32_t lo, uint32_t hi, unsigned columns, int count)
{
    begun = ended = got = rows = 0;
    want_rows = count;
    h = lap_band_start(lo, hi, columns);
    LS_CHECK(h > 0);
    lk(); lr_service_locked(true); ul();
    worker(worker_arg);
    LS_EQ_INT(ended, 1);
    LS_EQ_INT(p4_rx.id, 0);
}
static int strongest(void)
{
    int best = 0;
    for (int i = 1; i < got; i++) if (dbm[i] > dbm[best]) best = i;
    return best;
}

LS_CASE(a_band_comes_in_as_many_columns_as_half_a_second_buys)
{
    carrier = 915062500;
    watch(902000000, 928000000, 640, 3);
    printf("26 MHz: %d columns, %u points, %u ms\n", got, (unsigned)row.points, (unsigned)row.period_ms);
    LS_CHECK(got >= 128 && got < 640);
    LS_EQ_INT(row.lo_hz, 902000000); LS_EQ_INT(row.hi_hz, 928000000);
    LS_EQ_INT(row.serial, 3);
    LS_CHECK(row.points >= (uint32_t)got && row.period_ms > 300 && row.period_ms <= 520);
    LS_EQ_INT(row.missed_ms, row.period_ms);
    LS_CHECK(strongest() - (int)(13062500ull * (unsigned)got / 26000000) <= 1 &&
             (int)(13062500ull * (unsigned)got / 26000000) - strongest() <= 1);
    /* As many as asked where the time is there. */
    watch(902000000, 928000000, 64, 1);
    LS_EQ_INT(got, 64);
}

LS_CASE(a_narrow_band_and_the_whole_radio_have_no_holes)
{
    carrier = 433920000;
    watch(433857500, 433982500, 640, 2);
    printf("125 kHz: %d columns, %u ms\n", got, (unsigned)row.period_ms);
    LS_CHECK(got >= 8 && got < 64 && row.period_ms <= 520);
    LS_CHECK(strongest() >= got / 2 - 1 && strongest() <= got / 2);
    watch(150000000, 960000000, 640, 1);
    printf("810 MHz: %d columns, %u points, %u ms\n", got, (unsigned)row.points, (unsigned)row.period_ms);
    LS_CHECK(got >= 64 && row.points * 500000ull >= 810000000ull);
    LS_CHECK(row.period_ms > 2500 && row.period_ms < 5000);
    LS_CHECK(dbm[strongest()] == -80);
    /* Whatever the span, every hertz is under some look. */
    for (uint32_t span = 62500; span < 810000000u; span += span / 7) {
        unsigned looks = 0;
        const unsigned n = sx_band_columns(span, 640, &looks);
        ls_lora_scan_plan_t p;
        ls_lora_scan_plan(0, span / n * (n - 1), (int)n, &p);
        LS_CHECK(n >= 8 && n <= 640 && (int)looks == p.looks);
        LS_CHECK((uint64_t)p.bw_hz * looks * n + n >= span);
    }
}

LS_CASE(a_band_moves_without_stopping_and_gives_the_radio_back)
{
    carrier = 868300000;
    next_lo = 868000000; next_hi = 869000000;
    watch(902000000, 928000000, 64, 1);
    LS_EQ_INT(begun, 2);
    LS_EQ_INT(row.lo_hz, 868000000);
    LS_EQ_INT(row.serial, 2);
    LS_CHECK(dbm[(size_t)got * 3 / 10] == -80 || dbm[(size_t)got * 3 / 10 - 1] == -80);
    /* A pass that fails now and then is tried again, a radio gone is an error. */
    fail = 7;
    watch(902000000, 928000000, 64, 1);
    LS_EQ_INT(rows, 1);
    fail = 8;
    h = lap_band_start(902000000, 928000000, 64);
    begun = ended = rows = 0; want_rows = 9;
    lk(); lr_service_locked(true); ul();
    LS_EQ_INT(lr_run(&(lr_run_t){.job = worker_arg}), LAP_IO_EIO);
    LS_EQ_INT(ended, 1);
    lk(); lr_finished_locked(worker_arg, LAP_IO_EIO); ul();
    LS_EQ_INT(lap_band_row(h, dbm, 640, &row), LAP_IO_EIO);
    LS_EQ_INT(lap_band_stop(h), 0);
}

LS_CASE(a_band_the_sx1262_cannot_hear_is_refused_at_once)
{
    LS_EQ_INT(lap_band_start(149000000, 151000000, 64), LAP_IO_EINVAL);
    LS_EQ_INT(lap_band_start(959000000, 961000000, 64), LAP_IO_EINVAL);
    LS_EQ_INT(lap_band_start(2400000000u, 2483500000u, 64), LAP_IO_EINVAL);
}
