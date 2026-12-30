#include "ls_test.h"
#include <string.h>
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "ls_lora.h"

void ls_shim_time_set(int64_t us);
void ls_shim_time_advance(int64_t us);

static uintptr_t t_task = 1;
static TaskHandle_t t_current(void) { return (TaskHandle_t)t_task; }
#define xTaskGetCurrentTaskHandle t_current
#define pcTaskGetName t_name
static char *t_name(TaskHandle_t t)
{
    static char names[8][12];
    const unsigned i = (unsigned)(uintptr_t)t & 7u;
    snprintf(names[i], sizeof(names[i]), "task%u", i);
    return names[i];
}

static bool f_done = true, f_present = true, f_rx, f_fsk;
static ls_lora_cfg_t f_cfg;
esp_err_t ls_lora_configure(const ls_lora_cfg_t *c) { f_cfg = *c; return ESP_OK; }
const ls_lora_cfg_t *ls_lora_cfg(void) { return &f_cfg; }
esp_err_t ls_lora_receive(void) { f_rx = true; return ESP_OK; }
bool ls_lora_is_receiving(void) { return f_rx; }
bool ls_lora_is_transmitting(void) { return !f_done; }
esp_err_t ls_lora_send(const uint8_t *d, size_t n) { (void)d; (void)n; return ESP_OK; }
bool ls_lora_send_done(void) { return f_done; }
int ls_lora_poll(uint8_t *b, size_t m, float *r, float *s) { (void)b; (void)m; (void)r; (void)s; return 0; }
esp_err_t ls_lora_rssi_inst(float *d) { *d = -120; return ESP_OK; }
uint32_t ls_lora_airtime_ms(int n) { return (uint32_t)n; }
esp_err_t ls_lora_park(void) { f_rx = false; return ESP_OK; }
bool ls_lora_present(void) { return f_present; }
const char *ls_lora_chip_name(void) { return "SX126x"; }
bool ls_lora_fsk_active(void) { return f_fsk; }
bool ls_lora_modes_active(void) { return false; }
bool ls_lora_ook_active(void) { return false; }
bool ls_lora_scanning(void) { return false; }
int ls_lora_rx_peek(void) { return -1; }
bool ls_lora_rx_no_crc(void) { return false; }
esp_err_t ls_lora_rx_hop(const ls_lora_cfg_t *c) { (void)c; return ESP_ERR_NOT_SUPPORTED; }

#ifndef LS_RADIOS_LOCAL
#define LS_RADIOS_LOCAL 2
#endif
#include "../../components/lakeshark/radio/ls_radios.c"

static bool mc_running;
static unsigned mc_wakes;
static bool mc_run(void) { return mc_running; }
static void mc_wake(void) { mc_wakes++; }

extern bool t_node_up;
#define node_up t_node_up

static void fresh(void)
{
    ls_radios_reset();
    ls_radio_job_bind(LS_RADIO_JOB_MESHCORE, mc_run, mc_wake);
    mc_running = false; mc_wakes = 0; node_up = false;
    f_done = true; f_present = true; f_rx = false; f_fsk = false;
    t_task = 1;
    ls_shim_time_set(1000000);
}
static void as(uintptr_t task) { t_task = task; }

LS_CASE(registry_names_every_radio_and_its_via_code)
{
    fresh();
    LS_EQ_INT(ls_radio_count(), LS_RADIOS_LOCAL + 1);
    ls_radio_t *m = ls_radio_main();
    LS_CHECK(m != NULL);
    LS_EQ_INT(ls_radio_index(m), 0);
    LS_EQ_UINT(ls_radio_via(m), 0);
    LS_CHECK(ls_radio_lora(m) != NULL);
    LS_CHECK(ls_radio_lora(m)->send_done == ls_lora_send_done);
    LS_CHECK(!ls_radio_remote(m));
    ls_radio_t *node = ls_radio_at(LS_RADIOS_LOCAL);
    LS_CHECK(ls_radio_remote(node));
    LS_EQ_STR(ls_radio_name(node), "NODE");
    LS_EQ_UINT(ls_radio_via(node), LS_RADIO_VIA_REMOTE);
    LS_CHECK(ls_radio_lora(node) == NULL);
    LS_CHECK(ls_radio_at(LS_RADIOS_LOCAL + 1) == NULL);
    LS_CHECK(ls_radio_at(-1) == NULL);
#if LS_RADIOS_LOCAL == 1
    LS_EQ_STR(ls_radio_name(m), "LORA");
#else
    LS_EQ_STR(ls_radio_name(m), "LORA A");
    LS_EQ_STR(ls_radio_name(ls_radio_at(1)), "LORA B");
    LS_EQ_UINT(ls_radio_via(ls_radio_at(1)), 1);
    LS_CHECK(ls_radio_lora(ls_radio_at(1)) == NULL);
#endif
}

LS_CASE(boot_puts_meshcore_on_the_socket_radio_only)
{
    fresh();
    LS_EQ_INT(ls_radio_job(ls_radio_main()), LS_RADIO_JOB_MESHCORE);
    for (int i = 1; i < ls_radio_count(); i++) LS_EQ_INT(ls_radio_job(ls_radio_at(i)), LS_RADIO_JOB_NONE);
    LS_CHECK(ls_radio_for_job(LS_RADIO_JOB_MESHCORE) == ls_radio_main());
    LS_CHECK(ls_radio_for_job(LS_RADIO_JOB_MESHTASTIC) == NULL);
    LS_CHECK(ls_radio_for_job(LS_RADIO_JOB_NONE) == NULL);
}

LS_CASE(assignment_keeps_one_mesh_per_radio_and_one_radio_per_mesh)
{
    fresh();
    ls_radio_t *m = ls_radio_main(), *node = ls_radio_at(LS_RADIOS_LOCAL);
    LS_EQ_INT(ls_radio_assign(node, LS_RADIO_JOB_MESHCORE), ESP_ERR_NOT_SUPPORTED);
    LS_EQ_INT(ls_radio_assign(node, LS_RADIO_JOB_MESHTASTIC), ESP_ERR_NOT_SUPPORTED);
    LS_EQ_INT(ls_radio_job(m), LS_RADIO_JOB_MESHCORE);
#if LS_RADIOS_LOCAL > 1
    LS_EQ_INT(ls_radio_assign(ls_radio_at(1), LS_RADIO_JOB_MESHCORE), ESP_ERR_NOT_SUPPORTED);
    LS_CHECK(ls_radio_for_job(LS_RADIO_JOB_MESHCORE) == m);
#endif
    LS_EQ_INT(ls_radio_assign(m, LS_RADIO_JOB_MESHTASTIC), ESP_OK);
    LS_CHECK(ls_radio_for_job(LS_RADIO_JOB_MESHCORE) == NULL);
    LS_CHECK(ls_radio_for_job(LS_RADIO_JOB_MESHTASTIC) == m);
    LS_EQ_INT(ls_radio_assign(m, LS_RADIO_JOB_MESHCORE), ESP_OK);
    LS_CHECK(ls_radio_for_job(LS_RADIO_JOB_MESHTASTIC) == NULL);
    LS_EQ_INT(ls_radio_assign(m, LS_RADIO_JOBS), ESP_ERR_INVALID_ARG);
    LS_EQ_INT(ls_radio_assign(NULL, LS_RADIO_JOB_MESHCORE), ESP_ERR_INVALID_ARG);
    LS_EQ_INT(ls_radio_assign(m, LS_RADIO_JOB_NONE), ESP_OK);
    LS_CHECK(ls_radio_for_job(LS_RADIO_JOB_MESHCORE) == NULL);
    ls_radios_reset();
    LS_EQ_INT(ls_radio_job(m), LS_RADIO_JOB_MESHCORE);
    LS_EQ_STR(ls_radio_job_name(LS_RADIO_JOB_MESHTASTIC), "MESHTASTIC");
}

LS_CASE(foreground_hold_waits_for_the_mesh_on_its_radio)
{
    fresh();
    ls_radio_t *m = ls_radio_main();
    mc_running = true;
    as(5);
    LS_CHECK(!ls_radio_hold(m, true));
    LS_CHECK(mc_wakes >= 1);
    LS_CHECK(ls_radio_claimed(m));
    ls_radio_paused(m, true);
    f_done = false;
    LS_CHECK(!ls_radio_held(m));
    f_done = true;
    LS_CHECK(ls_radio_held(m));
    as(6);
    LS_CHECK(!ls_radio_held(m));
    as(5);
    LS_CHECK(ls_radio_hold(m, false));
    LS_CHECK(!ls_radio_claimed(m));
    LS_CHECK(!ls_radio_occupant_paused(m));
    mc_running = false;
    LS_CHECK(ls_radio_hold(m, true));
    LS_CHECK(ls_radio_hold(m, false));
}

/* The waterfall's close runs on a worker (ls_wf_source_finish_close). */
LS_CASE(a_worker_ends_the_hold_of_the_screen_it_closes_for)
{
    fresh();
    ls_radio_t *m = ls_radio_main();
    as(7);
    (void)ls_radio_hold(m, true);
    LS_CHECK(ls_radio_claimed(m));
    as(8);
    (void)ls_radio_hold(m, false);
    LS_CHECK(ls_radio_claimed(m));          /* the worker's own, which it never had */
    ls_radio_hold_end(m, (void *)(uintptr_t)7);
    LS_CHECK(!ls_radio_claimed(m));
}

#if LS_RADIOS_LOCAL > 1
LS_CASE(leases_on_two_radios_never_touch_each_other)
{
    fresh();
    ls_radio_t *a = ls_radio_at(0), *b = ls_radio_at(1);
    mc_running = true;
    as(5);
    LS_CHECK(!ls_radio_hold(a, true));
    LS_CHECK(ls_radio_claimed(a));
    LS_CHECK(!ls_radio_claimed(b));
    as(7);
    LS_CHECK(ls_radio_hold_bg(b, true));
    LS_CHECK(!ls_radio_wanted(b));
    LS_CHECK(ls_radio_bg(b));
    LS_CHECK(!ls_radio_bg(a));
    ls_radio_front(a, true);
    LS_CHECK(!ls_radio_wanted(b));
    ls_radio_front(a, false);
    ls_radio_block(a, true);
    LS_CHECK(ls_radio_blocked(a));
    LS_CHECK(!ls_radio_blocked(b));
    LS_CHECK(!ls_radio_wanted(b));
    LS_CHECK(ls_radio_hold_bg(b, true));
    as(8);
    LS_CHECK(!ls_radio_hold_bg(a, true));
    ls_radio_block(a, false);
    as(5);
    LS_CHECK(ls_radio_hold(a, false));
    as(9);
    LS_CHECK(!ls_radio_hold(b, true));
    LS_CHECK(!ls_radio_claimed(a) || ls_radio_bg(a));
    as(7);
    LS_CHECK(ls_radio_wanted(b));
    LS_CHECK(ls_radio_hold_bg(b, false));
    as(9);
    LS_CHECK(ls_radio_held(b));
    LS_CHECK(ls_radio_hold(b, false));
    as(8);
    LS_CHECK(ls_radio_hold_bg(a, false));
    LS_CHECK(!ls_radio_claimed(a));
    LS_CHECK(!ls_radio_claimed(b));
}

LS_CASE(service_yields_only_to_holders_of_its_own_radio)
{
    fresh();
    ls_radio_t *a = ls_radio_at(0), *b = ls_radio_at(1);
    as(3);
    LS_CHECK(ls_radio_hold_svc(a, true));
    LS_CHECK(ls_radio_held_svc(a));
    as(4);
    LS_CHECK(ls_radio_hold(b, true));
    LS_CHECK(!ls_radio_svc_yield(a));
    as(3);
    LS_CHECK(ls_radio_held_svc(a));
    as(5);
    LS_CHECK(!ls_radio_hold(a, true));
    LS_CHECK(ls_radio_svc_yield(a));
    as(3);
    LS_CHECK(!ls_radio_held_svc(a));
    LS_CHECK(ls_radio_hold_svc(a, false));
    as(5);
    LS_CHECK(ls_radio_held(a));
    LS_CHECK(ls_radio_hold(a, false));
    as(4);
    LS_CHECK(ls_radio_hold(b, false));
}

LS_CASE(silent_background_holder_is_dropped_per_radio)
{
    fresh();
    ls_radio_t *a = ls_radio_at(0), *b = ls_radio_at(1);
    as(11);
    LS_CHECK(ls_radio_hold_bg(a, true));
    as(12);
    LS_CHECK(ls_radio_hold_bg(b, true));
    ls_shim_time_advance(LS_RADIO_BG_QUIET_US + 1);
    as(13);
    LS_CHECK(ls_radio_hold(a, true));
    LS_CHECK(ls_radio_held(a));
    as(11);
    LS_CHECK(ls_radio_wanted(a));
    LS_CHECK(!ls_radio_hold_bg(a, true));
    as(12);
    LS_CHECK(!ls_radio_wanted(b));
    LS_CHECK(ls_radio_hold_bg(b, true));
    as(13);
    LS_CHECK(ls_radio_hold(a, false));
    as(11);
    LS_CHECK(ls_radio_hold_bg(a, false));
    as(12);
    LS_CHECK(ls_radio_hold_bg(b, false));
}
#endif

LS_CASE(newest_background_claimant_wins_and_a_send_window_expires)
{
    fresh();
    ls_radio_t *m = ls_radio_main();
    as(21);
    LS_CHECK(ls_radio_hold_bg(m, true));
    ls_shim_time_advance(1000);
    as(22);
    LS_CHECK(!ls_radio_hold_bg(m, true));
    as(21);
    LS_CHECK(ls_radio_wanted(m));
    LS_CHECK(ls_radio_hold_bg(m, false));
    as(22);
    LS_CHECK(ls_radio_hold_bg(m, true));
    mc_running = true;
    ls_radio_want_for(m, 8000000);
    LS_CHECK(ls_radio_wanted(m));
    ls_shim_time_advance(8000001);
    LS_CHECK(!ls_radio_wanted(m));
    ls_radio_want_for(m, 8000000);
    ls_radio_bg_allow(m, true);
    LS_EQ_INT((int)ls_radio_want_until(m), 0);
    ls_radio_bg_allow(m, false);
    LS_CHECK(ls_radio_wanted(m));
    ls_radio_bg_allow(m, true);
    LS_CHECK(ls_radio_hold_bg(m, false));
}

LS_CASE(info_names_the_owner_the_job_and_the_remote_node)
{
    fresh();
    ls_radio_t *m = ls_radio_main();
    ls_radio_info_t i;
    ls_radio_info(m, &i);
    LS_EQ_STR(i.owner, "none");
    LS_EQ_STR(i.chip, "SX126x");
    LS_EQ_STR(i.mode, "LoRa");
    LS_CHECK(i.present && !i.held && !i.remote);
    LS_EQ_INT(i.job, LS_RADIO_JOB_MESHCORE);
    mc_running = true;
    ls_radio_info(m, &i);
    LS_EQ_STR(i.owner, "MeshCore");
    LS_CHECK(i.occupied);
    as(3);
    (void)ls_radio_hold_bg(m, true);
    ls_radio_info(m, &i);
    LS_EQ_STR(i.owner, "task3");
    LS_CHECK(i.held);
    LS_CHECK(ls_radio_hold_bg(m, false));
    ls_radio_t *node = ls_radio_at(LS_RADIOS_LOCAL);
    ls_radio_info(node, &i);
    LS_CHECK(!i.present && i.remote);
    LS_EQ_STR(i.chip, "none");
    node_up = true;
    ls_radio_info(node, &i);
    LS_CHECK(i.present);
    LS_EQ_STR(i.chip, "LS-NODE-7");
    LS_EQ_STR(i.bus, "BLE");
    LS_EQ_UINT(i.via, LS_RADIO_VIA_REMOTE);
    ls_radio_info(NULL, &i);
    LS_EQ_STR(i.name, "");
}

LS_CASE(null_handles_are_refused_without_a_fault)
{
    fresh();
    LS_CHECK(!ls_radio_hold(NULL, true));
    LS_CHECK(!ls_radio_held(NULL));
    LS_CHECK(!ls_radio_hold_bg(NULL, true));
    LS_CHECK(!ls_radio_wanted(NULL));
    LS_CHECK(!ls_radio_hold_svc(NULL, true));
    LS_CHECK(!ls_radio_svc_yield(NULL));
    ls_radio_block(NULL, true);
    ls_radio_front(NULL, true);
    ls_radio_bg_allow(NULL, false);
    ls_radio_reap(NULL);
    LS_CHECK(!ls_radio_blocked(NULL));
    LS_EQ_INT(ls_radio_index(NULL), -1);
    LS_EQ_INT(ls_radio_job(NULL), LS_RADIO_JOB_NONE);
}
