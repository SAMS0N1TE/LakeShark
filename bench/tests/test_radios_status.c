#include "ls_test.h"
#include "../../components/apps/tui/screens/ext/scr_radios.c"
bool ls_tui_cutout(tui_rect *cells) { (void)cells; return false; }   /* no TFT camera hole on the host */

/* The desk's window look (ls_tui_ui.c, ls_tui_screen.c): RADIOS draws its
   desk layout only when the desk ink is on, which it never is here. */
uint8_t ls_ink_tab[LS_INK_COUNT];
bool ls_ink_on;
void ls_ink_mark(tui_rect r, int kind) { (void)r; (void)kind; }
void ls_dui_edge(tui_surface *sf, tui_rect r, bool sunken) { (void)sf; (void)r; (void)sunken; }
tui_rect ls_dui_group(tui_surface *sf, tui_rect r, const char *caption) { (void)sf; (void)caption; return r; }
void ls_tui_status_set(const char *left, const char *right) { (void)left; (void)right; }

static ls_radio_endpoint_info_t rtl, hackrf;
static ls_mixrf_status_t mix;
static bool external, acknowledged, running;
static esp_err_t switch_error, stop_error, gps_error;
static ls_mesh_socket_t socket_state;
static ls_wireless_snapshot_t wireless;
static bool wide;
static int grid_cols, grid_rows;
static unsigned pauses;
static unsigned switches, saved;
static bool remembered;
static tui_rect rendered_button;

ls_radio_err_t ls_radio_endpoint_get(const char *id, ls_radio_endpoint_info_t *out)
{ *out = !strcmp(id, LS_RADIO_ENDPOINT_RTL_USB) ? rtl : hackrf; return LS_RADIO_OK; }
static int parks;
void ls_tui_radio_want(const char *mode) { if (!mode) ++parks; }
bool ls_gps_running(void) { return false; }
bool ls_rsel_heard(ls_rsel_radio_t r) { (void)r; return false; }
void ls_gps_get(ls_gps_state_t *out) { memset(out, 0, sizeof(*out)); }
esp_err_t ls_gps_start(void) { return gps_error; }
void ls_gps_stop(void) { }
bool ls_mesh_running(void) { return running; }
void ls_mesh_socket_get(ls_mesh_socket_t *out) { *out = socket_state; out->present |= running; }
void ls_mesh_radio_block(bool on) { socket_state.blocked = on; }
void ls_wireless_observe(bool active) { (void)active; }
bool ls_wireless_request(ls_wireless_op_t op, const char *ssid, const char *pass) { (void)op; (void)ssid; (void)pass; return true; }
void ls_wireless_get(ls_wireless_snapshot_t *out) { *out = wireless; }
ls_radio_err_t ls_radio_endpoint_pause(const char *id, const char *owner, bool pause)
{ ls_radio_endpoint_info_t *p = !strcmp(id, LS_RADIO_ENDPOINT_RTL_USB) ? &rtl : &hackrf;
  ++pauses; p->paused = pause; if (pause) p->streaming = false; return LS_RADIO_OK; }
const char *ls_radio_err_name(ls_radio_err_t err) { return "error"; }
bool ls_mesh_tx_enabled(void) { return false; }
esp_err_t ls_mesh_start(void) { running = true; return ESP_OK; }
esp_err_t ls_mesh_stop(void) { if (!stop_error) running = false; return stop_error; }
void ls_mixrf_snapshot(ls_mixrf_status_t *out) { *out = mix; }
bool ls_nfc_suite_busy(void) { return false; }
bool ls_tui_is_square(void) { return false; }
bool ls_lora_present(void) { return true; }
ls_lora_chip_t ls_lora_fitted(void) { return LS_LORA_CHIP_SX126X; }
const char *ls_lora_fitted_name(void) { return "SX126x"; }
int ls_app_count(void) { return 0; }
const ls_app_t *ls_app_at(int i) { return NULL; }
void ls_app_open(int i) { }
bool ls_board_hw_antenna_is_external(void) { return external; }
void ls_board_hw_antenna_set_types(int i, int e, bool a) { (void)i; (void)e; (void)a; }
int  ls_board_hw_antenna_type(int port) { (void)port; return 0; }
bool ls_board_hw_antenna_auto(void) { return false; }
void ls_board_hw_antenna_refollow(void) { }
uint32_t ls_board_hw_antenna_hz(void) { return 910525000u; }
uint32_t ls_lora_caps(void) { return 0; }
bool ls_board_hw_antenna_tx_allowed(void) { return true; }
esp_err_t ls_board_hw_antenna_tx_begin(void) { return ESP_OK; }
void ls_board_hw_antenna_tx_end(void) { }
static bool s_stub_mmcx_tx;
void ls_board_hw_antenna_set_mmcx_tx(bool tx) { s_stub_mmcx_tx = tx; }
bool ls_board_hw_antenna_mmcx_tx(void) { return s_stub_mmcx_tx; }
esp_err_t ls_board_hw_antenna_external(bool ext)
{ if (switch_error) return switch_error; ++switches; external = ext; acknowledged = false; return ESP_OK; }
esp_err_t ls_board_hw_antenna_confirm_external(void)
{ if (switch_error) return switch_error; ++switches; external = acknowledged = true; return ESP_OK; }
void settings_set_antenna_external(bool ext) { ++saved; }
void settings_set_antenna_mmcx_tx(bool tx) { (void)tx; }
bool settings_get_antenna_mmcx_tx(void) { return false; }
bool settings_get_antenna_remember(void) { return remembered; }
void settings_set_antenna_remember(bool v) { remembered = v; }
int ls_motion_phase(int steps, int ms) { return 0; }
ls_btn_t ls_opt_button(const ls_opt_ctx_t *ctx) { return (ls_btn_t){ .label = "OPTIONS" }; }
void ls_opt_open(const ls_opt_ctx_t *ctx) { }
void ls_opt_close(void) { }
void ls_btn_bar_raised(tui_surface *sf, tui_rect bar, const ls_btn_t *btn, int n, int focus)
{ rendered_button = bar; }
void ls_btn_bar_transport(tui_surface *sf, tui_rect bar, const ls_btn_t *btn, int n, int focus)
{ rendered_button = bar; }
void ls_btn_bar_grid_slot(tui_surface *sf, tui_rect bar, const ls_btn_t *btn, int n, int focus, int slot, int rows, const uint8_t *hues)
{ (void)sf; (void)btn; (void)n; (void)focus; (void)slot; (void)rows; (void)hues; rendered_button = bar; }
/* The paged bar's keys (large font); these panes fit on one page. */
int ls_btn_hit_slot(int col, int row, int slot) { (void)col; (void)row; (void)slot; return -1; }
bool ls_btn_rect_slot(int slot, int i, int *x, int *y, int *w, int *h)
{ *x = rendered_button.x; *y = rendered_button.y; *w = rendered_button.w; *h = rendered_button.h; return true; }
static bool ble_boot;
bool settings_get_ble_at_boot(void) { return ble_boot; }
bool settings_get_wifi_at_boot(void) { return false; }
void settings_set_ble_at_boot(bool on) { ble_boot = on; }
void settings_set_wifi_at_boot(bool on) { }
bool ls_tui_is_wide(void) { return wide; }
void ls_tui_geometry(int *cols, int *rows, int *cw, int *ch)
{
    if (cols) *cols = grid_cols;
    if (rows) *rows = grid_rows;
    if (cw) *cw = 10;
    if (ch) *ch = 17;
}
static void setup_surface(tui_surface *sf, tui_cell *back, tui_cell *front, int cols, int rows)
{
    grid_cols = cols;
    grid_rows = rows;
    tui_surface_setup(sf, back, front, cols, rows);
}
char ls_motion_pip(bool on) { return '*'; }
void ls_panel_box(tui_surface *sf, tui_rect r, const char *title, uint8_t hue) { }
void ls_safe_line(tui_surface *sf, tui_rect area, int row, const char *s, uint8_t attr) { (void)sf; (void)area; (void)row; (void)s; (void)attr; }
static int monitor_stops, iq_stops;
void cell_monitor_stop(void) { ++monitor_stops; }
void cell_iq_stop(void) { ++iq_stops; }

LS_CASE(sdr_missing_failed_and_parked_do_not_count_as_powered)
{
    memset(&rtl, 0, sizeof(rtl)); memset(&hackrf, 0, sizeof(hackrf));
    int base = count_live();
    LS_EQ_INT(rtl_read(), RS_ABSENT);
    rtl_set(true);
    LS_EQ_INT(rtl_read(), RS_ABSENT);
    rtl.present = true;
    LS_CHECK(!strcmp(rtl_state(), "parked"));
    LS_EQ_INT(count_live(), base);
    rtl.leased = true;
    LS_EQ_INT(rtl_read(), RS_STARTING);
    rtl.last_error = LS_RADIO_ERR_IO;
    rtl.streaming = true;
    LS_CHECK(!strcmp(rtl_state(), "failed"));
    LS_EQ_INT(count_live(), base);
    /* A stale stop, timeout or busy is an event, not a failed receiver:
       streaming shows busy and a turned-off one shows parked. */
    rtl.last_error = LS_RADIO_ERR_STOPPED;
    LS_EQ_INT(rtl_read(), RS_BUSY);
    rtl.last_error = LS_RADIO_ERR_TIMEOUT;
    LS_EQ_INT(rtl_read(), RS_BUSY);
    rtl.streaming = false; rtl.leased = false;
    rtl.last_error = LS_RADIO_ERR_STOPPED;
    LS_EQ_INT(rtl_read(), RS_OFF);
    LS_CHECK(!strcmp(rtl_state(), "parked"));
    rtl.leased = true; rtl.streaming = true;
    rtl.last_error = LS_RADIO_OK;
    LS_EQ_INT(rtl_read(), RS_BUSY);
    LS_EQ_INT(count_live(), base + 1);
    LS_EQ_INT(hackrf_read(), RS_ABSENT);
}

LS_CASE(cc1101_replay_is_visible_without_receive)
{
    memset(&mix, 0, sizeof(mix)); mix.cc = true;
    LS_EQ_INT(cc_read(), RS_ON);
    mix.transmitting = true;
    LS_EQ_INT(cc_read(), RS_BUSY);
    LS_CHECK(!strcmp(cc_state(), "TX replay"));
    mix.transmitting = false;
    LS_EQ_INT(cc_read(), RS_ON);
}

LS_CASE(antenna_switches_in_one_tap_and_reports_refusal)
{
    external = acknowledged = false; switches = saved = 0; switch_error = ESP_OK;
    int ant = 0;
    while (ROWS[ant].set != ant_set) ++ant;
    toggle(ant);
    LS_CHECK(external && !s_error);
    LS_EQ_INT(switches, 1); LS_EQ_INT(saved, 1);
    LS_CHECK(!strcmp(ant_action(), "USE INTERNAL"));
    toggle(ant);
    LS_CHECK(!external); LS_EQ_INT(saved, 2);
    switch_error = ESP_ERR_INVALID_STATE;
    toggle(ant);
    LS_CHECK(!external && s_error && strstr(s_error, "transmit"));
    LS_EQ_INT(saved, 2);
    switch_error = ESP_OK;
}

void ls_shim_task_execute_on_create(BaseType_t enabled);

/* "TURN OFF was laggy": MeshCore winding down took 1.5 s on the UI task.
   The tap now hands it to a worker and returns at once, the button saying
   what is happening; a second tap meanwhile does nothing. */
LS_CASE(lora_turn_off_does_not_block_the_screen)
{
    running = true; stop_error = ESP_OK;
    memset(&socket_state, 0, sizeof(socket_state));
    ls_shim_task_execute_on_create(pdFALSE);   /* the worker has not run yet */
    mesh_set(false);
    LS_CHECK(running);                         /* not stopped on the UI task */
    LS_CHECK(!strcmp(mesh_action(), "TURNING OFF..."));
    LS_CHECK(s_error && strstr(s_error, "turning off"));
    mesh_set(false);                           /* impatient second tap */
    LS_CHECK(running && !strcmp(mesh_action(), "TURNING OFF..."));
    mesh_worker((void *)(intptr_t)0);          /* the worker runs */
    LS_CHECK(!running && !s_error);
    LS_CHECK(!strcmp(mesh_action(), "TURN ON"));
}

LS_CASE(lora_stop_failure_keeps_the_radio_on_and_reports_error)
{
    ls_shim_task_execute_on_create(pdTRUE);
    running = true; stop_error = ESP_FAIL;
    mesh_set(false);
    LS_CHECK(mesh_read() != RS_OFF && s_error);
    stop_error = ESP_OK; mesh_set(false);
    LS_EQ_INT(mesh_read(), RS_OFF);
    LS_CHECK(!s_error);
    ls_shim_task_execute_on_create(pdFALSE);
}

LS_CASE(socket_owner_activity_and_named_refusal)
{
    memset(&socket_state, 0, sizeof(socket_state));
    socket_state.present = true; socket_state.armed = true;
    strcpy(socket_state.chip, "LR2021"); strcpy(socket_state.owner, "MeshCore");
    strcpy(socket_state.mode, "LoRa");
    LS_EQ_INT(mesh_read(), RS_ON);
    LS_CHECK(strstr(mesh_state(), "armed") && !strstr(mesh_state(), "TX"));
    socket_state.transmitting = true;
    LS_EQ_INT(mesh_read(), RS_BUSY); LS_CHECK(strstr(mesh_state(), "TX"));
    socket_state.transmitting = false;
    socket_state.held = true; socket_state.receiving = true;
    strcpy(socket_state.owner, "adsb_rx"); strcpy(socket_state.mode, "Mode S");
    running = false;
    LS_EQ_INT(mesh_read(), RS_BUSY);
    LS_CHECK(strstr(mesh_state(), "held by ADSB"));
    /* STOP turns the app off: its receiver parks, nothing is blocked, so
       there is no ALLOW that would hand the chip straight back to it. */
    LS_CHECK(!strcmp(mesh_action(), "STOP ADS-B"));
    parks = 0;
    mesh_set(false);
    LS_EQ_INT(parks, 1);
    LS_CHECK(!socket_state.blocked);
    LS_CHECK(s_error && strstr(s_error, "ADS-B off"));
    LS_CHECK(!running);
    /* An owner STOP does not know is still blocked, and ALLOW undoes it. */
    strcpy(socket_state.owner, "exp");
    LS_CHECK(!strcmp(mesh_action(), "STOP / BLOCK LORA"));
    mesh_set(false);
    LS_CHECK(socket_state.blocked);
    LS_CHECK(s_error && strstr(s_error, "EXPERIMENTS"));
    LS_CHECK(!running);
    socket_state.held = true; socket_state.receiving = false;   /* the block is a hold */
    strcpy(socket_state.owner, "none");
    LS_CHECK(strstr(mesh_state(), "blocked"));
    LS_CHECK(!strcmp(mesh_action(), "ALLOW LORA"));
    mesh_set(false);
    LS_CHECK(!socket_state.blocked && !running);
    memset(&socket_state, 0, sizeof(socket_state));
}

LS_CASE(sdr_controls_are_scoped_and_absent_controls_do_nothing)
{
    memset(&rtl, 0, sizeof(rtl)); memset(&hackrf, 0, sizeof(hackrf)); pauses = 0;
    toggle(0); LS_EQ_INT(pauses, 0);
    rtl.present = hackrf.present = true;
    rtl.streaming = hackrf.streaming = true;
    toggle(0);
    LS_CHECK(rtl.paused && !rtl.streaming && hackrf.streaming && !hackrf.paused);
    LS_CHECK(!strcmp(rtl_action(), "ALLOW RX"));
    toggle(0); LS_CHECK(!rtl.paused && hackrf.streaming);
    /* Held by FM: STOP parks FM instead of pausing the receiver under it. */
    rtl.leased = true; strcpy(rtl.owner, "fm"); parks = 0; pauses = 0;
    LS_CHECK(!strcmp(rtl_action(), "STOP FM"));
    toggle(0);
    LS_EQ_INT(parks, 1); LS_EQ_INT(pauses, 0); LS_CHECK(!rtl.paused);
    LS_CHECK(s_error && strstr(s_error, "FM off"));
}

LS_CASE(large_font_pages_follow_keys_and_touch_maps_real_rows)
{
    static tui_cell back[79 * 46], front[79 * 46];
    tui_surface sf;
    /* Everything fitted, so there is more than one screen of cards. */
    memset(&rtl, 0, sizeof(rtl)); memset(&hackrf, 0, sizeof(hackrf));
    rtl.present = hackrf.present = running = true;
    mix.cc = mix.nrf = mix.nfc = true;
    wireless.wifi_available = wireless.bt_available = true;
    for (int view = 0; view < 2; view++) {
        wide = view != 0;
        setup_surface(&sf, back, front, wide ? 79 : 34, wide ? 20 : 34);
        for (int i = 0; i < N_ROWS; i++) {
            s_sel = i; draw(&sf, tui_surface_rect(&sf));
            bool seen = false;
            for (int h = 0; h < s_hit_n; h++) {
                LS_CHECK(s_hit[h].y + s_hit[h].h <= s_options_hit.y);
                if (s_hit_row[h] == i) seen = true;
            }
            LS_CHECK(seen);
        }
        s_sel = 0; draw(&sf, tui_surface_rect(&sf));
        LS_CHECK(s_page_size < N_ROWS);
        touch(tui_surface_rect(&sf).x + tui_surface_rect(&sf).w - 7, s_page_next.y);
        draw(&sf, tui_surface_rect(&sf));
        LS_EQ_INT(s_hit_row[0], s_order[s_page_first]);
        touch(s_hit[0].x, s_hit[0].y);
        LS_EQ_INT(s_sel, s_hit_row[0]);
        }
    wide = running = false;
    memset(&mix, 0, sizeof(mix)); memset(&wireless, 0, sizeof(wireless));
}

/* What is fitted comes first, and keys walk the list as it is shown. */
LS_CASE(fitted_radios_lead_and_only_the_key_acts)
{
    static tui_cell back[56 * 58], front[56 * 58];
    tui_surface sf;
    memset(&rtl, 0, sizeof(rtl)); memset(&hackrf, 0, sizeof(hackrf));
    hackrf.present = true;
    wide = false; s_error = NULL; s_sel = 1;
    setup_surface(&sf, back, front, 56, 58);
    draw(&sf, tui_surface_rect(&sf));
    LS_EQ_INT(s_order[0], 1);                    /* HackRF; no RTL-SDR here */
    LS_CHECK(place_of(0) >= s_fitted);
    LS_EQ_INT(s_page_size, N_ROWS);
    key(LS_TK_DOWN, 0); LS_EQ_INT(s_sel, s_order[1]);
    key(LS_TK_UP, 0); LS_EQ_INT(s_sel, 1);
    /* On the card it picks; on the key it acts. */
    hackrf.streaming = true; pauses = 0; s_sel = 2;
    draw(&sf, tui_surface_rect(&sf));
    touch(s_row_hit[0].x + 2, s_row_hit[0].y + 1);
    LS_EQ_INT(s_sel, 1); LS_EQ_INT(pauses, 0);
    touch(s_hit[0].x + 1, s_hit[0].y);
    LS_EQ_INT(pauses, 1); LS_CHECK(hackrf.paused);
}

LS_CASE(the_ruler_puts_each_band_in_order)
{
    const tui_rect r = tui_rect_make(3, 0, 40, 1);
    LS_EQ_INT(ruler_x(r, 1), 3);                 /* off the left end stays on it */
    LS_EQ_INT(ruler_x(r, 6000), 42);
    LS_CHECK(ruler_x(r, 100) < ruler_x(r, 433) && ruler_x(r, 433) < ruler_x(r, 915) && ruler_x(r, 915) < ruler_x(r, 2450));
}

LS_CASE(gps_start_error_is_visible)
{
    gps_error = ESP_FAIL; gps_set(true); LS_CHECK(s_error && strstr(s_error, "GPS"));
    gps_error = ESP_OK; gps_set(true); LS_CHECK(!s_error);
}

LS_CASE(c6_live_state_is_separate_from_boot_preference)
{
    memset(&wireless, 0, sizeof(wireless));
    LS_EQ_INT(ble_read(), RS_ABSENT); LS_EQ_INT(wifi_read(), RS_ABSENT);
    wireless.bt_available = wireless.wifi_available = true;
    wireless.bt_ready = wireless.wifi_connected = true;
    wireless.bt_running = wireless.wifi_running = true;
    LS_EQ_INT(ble_read(), RS_BUSY); LS_EQ_INT(wifi_read(), RS_BUSY);
    LS_CHECK(!strcmp(link_action(), "OPEN LINK"));
    wireless.bt_running = wireless.bt_ready = wireless.wifi_running = wireless.wifi_connected = false;
    LS_EQ_INT(ble_read(), RS_OFF); LS_EQ_INT(wifi_read(), RS_OFF);
    /* Off says what it costs, and the row's own key switches it on. */
    int ble = 0;
    while (ble < N_ROWS && ROWS[ble].read != ble_read) ble++;
    LS_CHECK(ble < N_ROWS);
    LS_CHECK(strstr(row_what(ble), "no keyboard connects") != NULL);
    LS_CHECK(!strcmp(ROWS[ble].action_text(), "TURN ON"));
    ble_boot = false; toggle(ble); LS_CHECK(ble_boot);
    ble_boot = false;
    wireless.bt_failed = true; LS_EQ_INT(ble_read(), RS_FAILED);
    LS_CHECK(!strcmp(ble_state(), "failed"));
    memset(&wireless, 0, sizeof(wireless));
}

LS_CASE(stop_cell_ends_the_iq_capture_not_just_the_monitor)
{
    memset(&rtl, 0, sizeof(rtl)); memset(&hackrf, 0, sizeof(hackrf));
    hackrf.present = hackrf.leased = hackrf.streaming = true;
    strcpy(hackrf.name, "HackRF");
    int row = 0;
    while (ROWS[row].set != hackrf_set) ++row;
    /* CELL WATCH's capture loop holds it as "cell-iq": the monitor's stop
       would leave the loop retaking the radio under "HackRF is free". */
    strcpy(hackrf.owner, "cell-iq"); monitor_stops = iq_stops = 0; pauses = 0;
    LS_CHECK(!strcmp(hackrf_action(), "STOP CELL"));
    toggle(row);
    LS_EQ_INT(iq_stops, 1); LS_EQ_INT(monitor_stops, 0); LS_EQ_INT(pauses, 0);
    LS_CHECK(s_error && strstr(s_error, "CELL off"));
    /* The monitor itself still stops the monitor. */
    strcpy(hackrf.owner, "cell"); monitor_stops = iq_stops = 0;
    toggle(row);
    LS_EQ_INT(monitor_stops, 1); LS_EQ_INT(iq_stops, 0);
    memset(&hackrf, 0, sizeof(hackrf));
}
