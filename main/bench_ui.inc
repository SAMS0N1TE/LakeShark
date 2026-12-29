/* Included by compact_ui.cpp. The console requests one action. Only the
 * UI task changes the view or reads its counters, at frame boundaries. */
#include "tui/ls_anim.h"
#include "lr_chip_wf.h"
#include "ls_version.h"

namespace {
enum BenchState { IDLE_BENCH, QUEUED_BENCH, RUNNING_BENCH, DONE_BENCH };
static unsigned bench_state;
static bool bench_console;
static struct {
    char op[12], app[20];
    bool ok;
    int64_t start, end;
    int zoom;
    uint32_t rows, last_ms, frames, chip_rows, visits, visit_ms;
    bool chip, lora;
} measurement;

static bool bench_on(const char *id)
{
    const ls_app_t *app = ls_app_current();
    return app && app->id && !strcmp(app->id, id);
}

static bool bench_action(const char *op)
{
    if (!strcmp(op, "sample")) return true;
    if (!strcmp(op, "home") || !strcmp(op, "map") || !strcmp(op, "diag") || !strcmp(op, "falls"))
        return ls_app_open_id(op);
    if (bench_on("map")) {
        if (!strcmp(op, "east") || !strcmp(op, "west")) {
            ls_map_pan(*op == 'e' ? 32 : -32, 0);
            return true;
        }
        if (!strcmp(op, "in") || !strcmp(op, "out")) {
            const int before = ls_map_zoom();
            ls_map_zoom_by(*op == 'i' ? 1 : -1);
            return ls_map_zoom() != before;
        }
    }
    if (bench_on("falls") && (!strcmp(op, "narrow") ||
        (strlen(op) == 5 && !strncmp(op, "band", 4) && op[4] >= '0' && op[4] <= '5'))) {
        if (ls_lora_fitted() == LS_LORA_CHIP_NONE || !ls_wf_source_start(LS_WF_SRC_LORA)) return false;
        if (*op == 'b') return ls_wf_preset_apply(LS_WF_SRC_LORA, op[4] - '0');
        if (ls_lora_fitted() != LS_LORA_CHIP_LR20XX || !ls_wf_source_lr_chip_get()) return false;
        ls_wf_source_view(433920000u);
        return true;
    }
    return false;
}

static void bench_begin()
{
    unsigned expected = QUEUED_BENCH;
    if (!__atomic_compare_exchange_n(&bench_state, &expected, RUNNING_BENCH, false,
                                     __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) return;
    display_ctl_activity();
    measurement.start = esp_timer_get_time();
    measurement.ok = bench_action(measurement.op);
}

static void bench_presented(int64_t end)
{
    auto &m = measurement;
    const ls_app_t *app = ls_app_current();
    snprintf(m.app, sizeof m.app, "%s", app && app->id ? app->id : "-");
    m.end = end;
    m.zoom = bench_on("map") ? ls_map_zoom() : -1;
    if (bench_on("falls") && ls_wf_owner() == LS_WF_OWNER_LORA && ls_wf_source_get() == LS_WF_SRC_LORA) {
        ls_wf_stats_t w;
        ls_wf_stats(&w);
        m.lora = true;
        m.rows = w.pushes;
        m.visits = ls_wf_source_visits(&m.visit_ms);
        m.last_ms = w.last_push_ms;
        lr_chip_wf_status_t c;
        lr_chip_wf_status(&c);
        m.chip = c.active && c.hz == 433920000u;
        m.frames = c.frames;
        m.chip_rows = c.rows;
    }
    __atomic_store_n(&bench_state, DONE_BENCH, __ATOMIC_RELEASE);
}
}

int compact_ui_bench(const char *op)
{
    if (__atomic_test_and_set(&bench_console, __ATOMIC_ACQUIRE)) {
        puts("BENCH error=busy");
        return 1;
    }
    struct Release {
        ~Release() { __atomic_clear(&bench_console, __ATOMIC_RELEASE); }
    } release;
    if (!s_tui_task || s_term_only || ls_power_dark() || display_ctl_off() || ls_tui_locked() || tui_desk_on() || strlen(op) >= sizeof measurement.op ||
        __atomic_load_n(&bench_state, __ATOMIC_ACQUIRE) == RUNNING_BENCH) {
        puts("BENCH error=busy");
        return 1;
    }
    auto &m = measurement;
    m = {};
    strcpy(m.op, op);
    __atomic_store_n(&bench_state, QUEUED_BENCH, __ATOMIC_RELEASE);
    const int64_t deadline = esp_timer_get_time() + 5000000;
    while (__atomic_load_n(&bench_state, __ATOMIC_ACQUIRE) != DONE_BENCH) {
        if (esp_timer_get_time() >= deadline) {
            unsigned queued = QUEUED_BENCH;
            __atomic_compare_exchange_n(&bench_state, &queued, IDLE_BENCH, false,
                                        __ATOMIC_ACQ_REL, __ATOMIC_RELAXED);
            puts("BENCH error=timeout");
            return 1;
        }
        vTaskDelay(1);
    }
    if (!m.ok) { puts("BENCH error=unavailable"); return 1; }
    ls_version_info_t v;
    ls_version_get(&v);
    ls_gauge_t g;
    int16_t ma;
    int64_t age;
    const bool discharge = ls_gauge_get(&g) && g.present && !g.volts_only && !g.plugged &&
        !g.charging && ls_gauge_peek(&ma, &age) && age < 6000000 && ma < 0;
    printf("BENCH op=%s app=%s us=%lld at=%lld z=%d ram=%u psram=%u drain=%d "
           "lora=%d rows=%u last=%u visits=%u visit_ms=%u chip=%d frames=%u pictures=%u radio=%s version=%s board=%s\n",
           m.op, m.app, (long long)(m.end - m.start), (long long)m.end, m.zoom,
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT),
           discharge ? -ma : -1, m.lora, (unsigned)m.rows, (unsigned)m.last_ms,
           (unsigned)m.visits, (unsigned)m.visit_ms, m.chip,
           (unsigned)m.frames, (unsigned)m.chip_rows, ls_lora_fitted_name(), v.version, v.board);
    return 0;
}
