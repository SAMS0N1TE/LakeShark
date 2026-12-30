/* RADIOS: what is transmitting, receiving, or drawing current, and a way to stop it. */

#include "../../ls_tui_screen.h"
#include "board/ls_board_hw.h"
#include "core/settings.h"
#include "../../ls_wireless.h"

#include <math.h>
#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_attr.h"
#include "esp_timer.h"

#include "../../ls_tui.h"
#include "../../ls_tui_ui.h"
#include "../../ls_key_face.h"
#include "../../ls_slide.h"
#include "../../ls_deskframe.h"
#include "../../ls_deskui.h"
#include "../../ls_box.h"
#include "../../ls_hills.h"
#include "../../ls_i18n.h"
#include "../../ls_quick.h"
#include "../../ls_options.h"
#include "../../ls_rffe_ui.h"
#include "../../ls_app.h"
#include "../../ls_wireless.h"
#include "../../ls_lap_service.h"
#include "../../ls_radios_stop.h"
#include "../../ls_radio_select.h"

/* ls_board.h and not ls_caps.h: the caps header has an #error in it saying
   exactly that, which is the right way for a header to be private. */
#include "ls_board.h"
#include "ls_gps.h"
#ifdef LS_BOARD_MIX_CC_CS
#include "ls_mixrf.h"
#include "ls_nfc_suite.h"
#endif

/* Presence and activity come from the endpoint that owns each USB radio. */
#include "radio_endpoint.h"
#include "ls_radios.h"
#include "ls_lora.h"
#if LS_W16_HOST
#include "w16_tv.h"
#include "tv_lab.h"
#include "../../ls_wf_source.h"
#endif

#if LS_HAS_LORA
#include "ls_mesh.h"
#endif

#define A(fg, bg) TUI_ATTR((fg), (bg))

#define DIM_FG LS_DIM_FG

typedef enum {
    RS_ABSENT = 0,   /* the part is not on this board, or not driven yet */
    RS_OFF,
    RS_ON,
    RS_BUSY,         /* on and actually moving data                     */
    RS_STARTING,
    RS_FAILED,
} radio_state_t;

typedef struct {
    const char *name;
    const char *what;                 /* one line: what it costs you     */
    radio_state_t (*read)(void);
    void (*set)(bool on);             /* NULL when it cannot be switched */

    const char *(*state_text)(void);  /* NULL: the on/off words          */
    const char *(*action_text)(void); /* NULL: TURN ON / TURN OFF        */
    bool        no_power;             /* selects a path, draws nothing   */
    bool        at_boot;              /* a preference for the next boot,
                                         not a load running now          */
} radio_row_t;

/* ------------------------------------------------------------------ rows -- */

static const char *s_error;
/* LORA on/off in progress on its worker: 1 turning on, 2 turning off. */
static volatile int s_mesh_busy;
static char s_error_text[80];
static tui_rect s_options_hit;

static int mmcx_use_get(const ls_opt_t *o)
{ (void)o; return ls_board_hw_antenna_mmcx_tx(); }
static void mmcx_use_set(const ls_opt_t *o, int v)
{ (void)o; ls_board_hw_antenna_set_mmcx_tx(v != 0); settings_set_antenna_mmcx_tx(v != 0); }
static const char *const MMCX_USE_NAMES[] = { "RX ONLY", "RX+TX" };
static void options_back(const ls_opt_t *o)
{ (void)o; ls_opt_close(); }
static const char *lr_only(const ls_opt_t *o)
{
    (void)o;
#if LS_HAS_LORA
    ls_rsel_hw_t hw; ls_rsel_hw(&hw); return hw.lora_lr20xx ? NULL : "LR2021 boards";
#else
    return "LR2021 boards";
#endif
}
#if LS_HAS_C6
static int ble_boot_get(const ls_opt_t *o) { (void)o; return settings_get_ble_at_boot(); }
/* The phone and Flipper link and Bluetooth keyboards. Off
   saves the C6's BLE receiver; BLE apps still scan on their own. Takes
   effect now and at every boot. */
static void ble_boot_set(const ls_opt_t *o, int v)
{
    (void)o;
    settings_set_ble_at_boot(v != 0);
    ls_wireless_request(v ? LS_WIRELESS_BT_START : LS_WIRELESS_BT_STOP, NULL, NULL);
}
static int wifi_boot_get(const ls_opt_t *o) { (void)o; return settings_get_wifi_at_boot(); }
static void wifi_boot_set(const ls_opt_t *o, int v) { (void)o; settings_set_wifi_at_boot(v != 0); }
#endif
#if LS_HAS_C6
static const char *const WARNING_NAMES[] = { "OFF", "ON" };
#endif
/* ANTENNAS: what is on each port, and AUTO, which points the switch at the
   one that suits the frequency the LoRa chip tunes to. */
static const char *const ANT_TYPE_NAMES[LS_ANT_TYPES] = {
    "NOT SET", "VHF 136-174", "315 MHz", "433 MHz", "868 MHz", "915 MHz", "WIDEBAND" };
static const char *const ANT_AUTO_NAMES[] = { "OFF", "ON" };
static void ant_types_apply(int ti, int te, int au)
{
    settings_set_rec("ant_ti", (uint32_t)ti);
    settings_set_rec("ant_te", (uint32_t)te);
    settings_set_rec("ant_au", (uint32_t)au);
    ls_board_hw_antenna_set_types(ti, te, au != 0);
    if (au) ls_board_hw_antenna_refollow();
    else if (ls_board_hw_antenna_is_external() != settings_get_antenna_external())
        (void)ls_board_hw_antenna_external(settings_get_antenna_external());
}
static int ant_ti_get(const ls_opt_t *o) { (void)o; return ls_board_hw_antenna_type(0); }
static int ant_te_get(const ls_opt_t *o) { (void)o; return ls_board_hw_antenna_type(1); }
static int ant_au_get(const ls_opt_t *o) { (void)o; return ls_board_hw_antenna_auto(); }
static void ant_ti_set(const ls_opt_t *o, int v)
{ (void)o; ant_types_apply(v, ls_board_hw_antenna_type(1), ls_board_hw_antenna_auto()); }
static void ant_te_set(const ls_opt_t *o, int v)
{ (void)o; ant_types_apply(ls_board_hw_antenna_type(0), v, ls_board_hw_antenna_auto()); }
static void ant_au_set(const ls_opt_t *o, int v)
{ (void)o; ant_types_apply(ls_board_hw_antenna_type(0), ls_board_hw_antenna_type(1), v != 0); }
static const char *ant_auto_why(const ls_opt_t *o)
{
    (void)o;
    return ls_board_hw_antenna_type(0) && ls_board_hw_antenna_type(1) ? NULL : "set both antennas first";
}
static const ls_opt_t ANT_OPTIONS[] = {
    { .label = "INTERNAL", .kind = LS_OPT_CYCLE, .names = ANT_TYPE_NAMES, .n = LS_ANT_TYPES,
      .get = ant_ti_get, .set = ant_ti_set },
    { .label = "MMCX1", .kind = LS_OPT_CYCLE, .names = ANT_TYPE_NAMES, .n = LS_ANT_TYPES,
      .get = ant_te_get, .set = ant_te_set },
    { .label = "AUTO SWITCH", .kind = LS_OPT_TOGGLE, .names = ANT_AUTO_NAMES,
      .get = ant_au_get, .set = ant_au_set, .why_not = ant_auto_why },
};
static const ls_opt_ctx_t ANT_CONTEXT = {
    .name = "ANTENNAS", .job = -1, .radio = LS_RSEL_NONE,
    LS_OPT_ROWS(ANT_OPTIONS),
};

static const ls_opt_t RADIO_OPTIONS[] = {
    { .label = "ANTENNAS", .kind = LS_OPT_MENU, .sub = &ANT_CONTEXT },
    { .label = "MMCX1 USE", .kind = LS_OPT_TOGGLE,
      .names = MMCX_USE_NAMES, .get = mmcx_use_get, .set = mmcx_use_set },
#if LS_HAS_C6
    { .label = "BLUETOOTH", .kind = LS_OPT_TOGGLE,
      .names = WARNING_NAMES, .get = ble_boot_get, .set = ble_boot_set },
    { .label = "WI-FI AT BOOT", .kind = LS_OPT_TOGGLE,
      .names = WARNING_NAMES, .get = wifi_boot_get, .set = wifi_boot_set },
#endif
    /* The SDRs' front ends, the same lists every app on them opens. */
    { .label = "RTL-SDR FRONT END", .kind = LS_OPT_MENU, .sub = &ls_rffe_ctx_rtl },
    { .label = "HACKRF FRONT END", .kind = LS_OPT_MENU, .sub = &ls_rffe_ctx_hackrf },
    { .label = "LR2021 FRONT END", .kind = LS_OPT_MENU, .sub = &ls_rffe_ctx_lr, .why_not = lr_only },
    { .label = "BACK", .kind = LS_OPT_ACTION, .act = options_back, .leaves = true },
};
static const ls_opt_ctx_t RADIO_CONTEXT = {
    .name = "RADIOS", .job = -1, .radio = LS_RSEL_NONE,
    LS_OPT_ROWS(RADIO_OPTIONS),
};

static void quiet_press(void);
static void air_step(void);
static bool any_running(void);
static uint16_t s_quiet;
static void options_open(void)
{
    ls_opt_open(&RADIO_CONTEXT);
}

/* A parked endpoint does not establish that its hardware is drawing power. */
static radio_state_t sdr_endpoint_read(const char *id)
{
    ls_radio_endpoint_info_t info;
    if (ls_radio_endpoint_get(id, &info) != LS_RADIO_OK || !info.present)
        return RS_ABSENT;
    if (info.paused) return RS_OFF;
    /* Success clears current faults; ordinary stream events are not faults. */
    if (info.last_error != LS_RADIO_OK && info.last_error != LS_RADIO_ERR_STOPPED &&
        info.last_error != LS_RADIO_ERR_TIMEOUT && info.last_error != LS_RADIO_ERR_BUSY)
        return RS_FAILED;
    if (info.streaming) return RS_BUSY;
    return info.leased && !info.configured ? RS_STARTING : RS_OFF;
}

static radio_state_t rtl_read(void) { return sdr_endpoint_read(LS_RADIO_ENDPOINT_RTL_USB); }
static radio_state_t hackrf_read(void) { return sdr_endpoint_read(LS_RADIO_ENDPOINT_HACKRF_USB); }
static const char *sdr_word(radio_state_t st);
/* An idle SDR the watchdog has powered down reads "standby", not "parked":
   the USB-A port's 5 V cannot be switched, so this is the dongle's off. */
static const char *sdr_state(const char *id, radio_state_t st)
{
    ls_radio_endpoint_info_t info;
    if (st == RS_OFF && ls_radio_endpoint_get(id, &info) == LS_RADIO_OK &&
        info.present && info.standby)
        return "standby";
    return sdr_word(st);
}
static const char *rtl_state(void) { return sdr_state(LS_RADIO_ENDPOINT_RTL_USB, rtl_read()); }
static const char *hackrf_state(void) { return sdr_state(LS_RADIO_ENDPOINT_HACKRF_USB, hackrf_read()); }

static const char *stop_label(const char *owner)
{
    static char t[24];
    const char *app = NULL;
    if (!ls_radios_who(owner, &app)) return NULL;
    snprintf(t, sizeof(t), "STOP %.18s", app);
    return t;
}

static void sdr_set_endpoint(const char *id)
{
    ls_radio_endpoint_info_t info;
    if (ls_radio_endpoint_get(id, &info) != LS_RADIO_OK || !info.present) return;
    const char *app = NULL;
    if (!info.paused && info.leased && ls_radios_stop(info.owner, &app)) {
        snprintf(s_error_text, sizeof(s_error_text), "%s off: %s is free", app, info.name);
        s_error = s_error_text;
        return;
    }
    const ls_radio_err_t err = ls_radio_endpoint_pause(id, info.owner, !info.paused);
    if (err != LS_RADIO_OK) {
        snprintf(s_error_text, sizeof(s_error_text), "%s: %s (%s)",
                 info.name, ls_radio_err_name(err), info.owner);
        s_error = s_error_text;
    }
}
static void rtl_set(bool on) { (void)on; sdr_set_endpoint(LS_RADIO_ENDPOINT_RTL_USB); }
static void hackrf_set(bool on) { (void)on; sdr_set_endpoint(LS_RADIO_ENDPOINT_HACKRF_USB); }
static const char *sdr_action(const char *id)
{
    ls_radio_endpoint_info_t info;
    if (ls_radio_endpoint_get(id, &info) != LS_RADIO_OK || !info.present) return "NOT PLUGGED IN";
    const char *stop = !info.paused && info.leased ? stop_label(info.owner) : NULL;
    return stop ? stop : info.paused ? "ALLOW RX" : "STOP / BLOCK RX";
}
static const char *rtl_action(void) { return sdr_action(LS_RADIO_ENDPOINT_RTL_USB); }
static const char *hackrf_action(void) { return sdr_action(LS_RADIO_ENDPOINT_HACKRF_USB); }

static radio_state_t gps_read(void)
{

    if (!ls_gps_running()) return RS_OFF;
    ls_gps_state_t g;
    ls_gps_get(&g);
    return g.fix ? RS_BUSY : RS_ON;
}

static const char *gps_state(void)
{
    if (!ls_gps_running()) return "off";
    ls_gps_state_t g;
    ls_gps_get(&g);
    return g.fix ? "fix" : ls_rsel_heard(LS_RSEL_GPS) ? "searching" : "nothing heard";
}

static void gps_set(bool on)
{
    if (on) {
        const esp_err_t err = ls_gps_start();
        s_error = err == ESP_OK ? NULL : "GPS start failed (memory / UART)";
    }
    else    ls_gps_stop();
}

#if LS_HAS_LORA
static radio_state_t mesh_read(void)
{
    ls_mesh_socket_t s;
    ls_mesh_socket_get(&s);
    if (!s.present && !ls_mesh_running()) return RS_OFF;
    return s.receiving || s.transmitting ? RS_BUSY : s.present ? RS_ON : RS_OFF;
}

/* The task holding the chip, as the app it belongs to. */
static const char *holder_name(const char *task)
{
    static const struct { const char *prefix, *name; } NAMES[] = {
        { "adsb", "ADSB" }, { "fm", "FM/P25" }, { "p25", "P25" }, { "catch", "CATCH" },
        { "drone", "DRONES" }, { "subghz", "SUB-GHZ" }, { "exp", "EXPERIMENTS" },
    };
    for (size_t i = 0; i < sizeof(NAMES) / sizeof(NAMES[0]); i++)
        if (!strncmp(task, NAMES[i].prefix, strlen(NAMES[i].prefix))) return NAMES[i].name;
    return task;
}

static const char *mesh_state(void)
{
    static char text[64];
    ls_mesh_socket_t s;
    ls_mesh_socket_get(&s);
    if (!s.present && !s.held && !s.blocked && !ls_mesh_running()) {
        if (ls_lora_fitted() == LS_LORA_CHIP_NONE) return "No chip detected";
        snprintf(text, sizeof(text), "%s %s", ls_lora_fitted_name(), ls_tr("parked"));
    } else if (s.blocked)
        snprintf(text, sizeof(text), "%s %s", ls_tr(s.chip), ls_tr("blocked"));
    else if (s.held && strcmp(s.owner, "MeshCore") && strcmp(s.owner, "none"))
        snprintf(text, sizeof(text), "%s %s %s", ls_tr(s.chip), ls_tr("held by"), holder_name(s.owner));
    else
        snprintf(text, sizeof(text), "%s %s", ls_tr(s.chip),
                 ls_tr(s.transmitting ? "TX" : s.receiving ? "RX" : s.held ? "held" :
                       s.armed ? "armed" : "parked"));
    return text;
}

static const char *mesh_action(void)
{
    ls_mesh_socket_t s;
    ls_mesh_socket_get(&s);
    if (s_mesh_busy) return s_mesh_busy == 1 ? "TURNING ON..." : "TURNING OFF...";
    if (s.blocked) return "ALLOW LORA";
    const char *stop = s.held ? stop_label(s.owner) : NULL;
    if (stop) return stop;
    if (s.held) return "STOP / BLOCK LORA";
    return ls_mesh_running() ? "TURN OFF" : "TURN ON";
}

static void mesh_worker(void *arg)
{
    const bool on = (intptr_t)arg != 0;
    const esp_err_t err = on ? ls_mesh_start() : ls_mesh_stop();
    s_error = err == ESP_OK ? NULL : on ? "LORA start failed" : "LORA stop failed";
    s_mesh_busy = 0;
    /* This used to run on the UI task's stack. A stop with messages not yet
       on the card writes them from here, so say if it ever ran close. */
    const UBaseType_t left = uxTaskGetStackHighWaterMark(NULL);
    if (left < 1024) ESP_LOGW("radios", "LORA switch left %u bytes of its stack", (unsigned)left);
    vTaskDelete(NULL);
}

/* Held by an app (ADSB or P25 on the LoRa chip, a sweep, CATCH...), the tap
   takes the chip back and keeps it free until ALLOW: the holder sees it
   wanted and lets go, as it does for any other foreground use. */
static void mesh_set(bool on)
{
    ls_mesh_socket_t s;
    ls_mesh_socket_get(&s);
    if (s.blocked) {
        ls_mesh_radio_block(false);
        s_error = "LORA allowed: apps can take it again";
        return;
    }
    const char *app = NULL;
    if (s.held && ls_radios_stop(s.owner, &app)) {
        snprintf(s_error_text, sizeof(s_error_text), "%s off: LORA %s", app,
                 ls_mesh_running() ? "back to MeshCore" : "free");
        s_error = s_error_text;
        return;
    }
    if (s.held) {
        ls_mesh_radio_block(true);
        snprintf(s_error_text, sizeof(s_error_text), ls_tr("LORA taken back from %s; ALLOW gives it back"),
                 holder_name(s.owner));
        s_error = s_error_text;
        return;
    }
    if (s_mesh_busy) return;
    on = !ls_mesh_running();
    /* Off waits for MeshCore to wind down, park the chip and write its logs
       to the card: 1.5 s on the bench, all of it a frozen screen when it ran
       here. The worker does it; the button says so meanwhile. */
    s_mesh_busy = on ? 1 : 2;
    s_error = on ? "LORA turning on..." : "LORA turning off...";
    if (xTaskCreatePinnedToCore(mesh_worker, "radios_mesh", 6144, (void *)(intptr_t)on, 3,
                                NULL, tskNO_AFFINITY) != pdPASS) {
        s_mesh_busy = 0;
        s_error = "No memory to switch LORA";
    }
}
#endif

#ifdef LS_BOARD_MIX_CC_CS
static radio_state_t cc_read(void){ls_mixrf_status_t s;ls_mixrf_snapshot(&s);return !s.cc?RS_ABSENT:(s.receiving||s.transmitting)?RS_BUSY:RS_ON;}
static const char *cc_state(void){ls_mixrf_status_t s;ls_mixrf_snapshot(&s);return !s.cc?"absent":s.transmitting?"TX replay":s.receiving?"receiving":"on";}
static radio_state_t nrf_read(void){ls_mixrf_status_t s;ls_mixrf_snapshot(&s);return !s.nrf?RS_ABSENT:s.scanning?RS_BUSY:RS_ON;}
static radio_state_t nfc_read(void){ls_mixrf_status_t s;ls_mixrf_snapshot(&s);return !s.nfc?RS_ABSENT:(s.card_scanning||s.nfc_watching||ls_nfc_suite_busy())?RS_BUSY:RS_ON;}
static void open_mix(bool on){(void)on;for(int i=0;i<ls_app_count();i++){const ls_app_t *a=ls_app_at(i);if(a && !strcmp(a->id,"mixrf")){ls_app_open(i);return;}}}
static const char *mix_action(void){return "OPEN MIX-RF";}
#else
static radio_state_t absent_read(void) { return RS_ABSENT; }
#endif

static radio_state_t ant_read(void)
{
    return ls_board_hw_antenna_is_external() ? RS_ON : RS_OFF;
}
/* One tap, no dialog. MMCX1 receives; whether it transmits too is the
   MMCX1 USE option, and the box's second line says which. */
static void ant_set(bool external)
{
    const esp_err_t err = ls_board_hw_antenna_external(external);
    s_error = err == ESP_OK ? NULL : err == ESP_ERR_TIMEOUT ? "Antenna: radio busy, try again" :
              "Antenna: transmit in progress, try again";
    if (err == ESP_OK) settings_set_antenna_external(external);
}
static const char *ant_state(void)
{
    if (ls_board_hw_antenna_auto() && ls_board_hw_antenna_type(0) && ls_board_hw_antenna_type(1))
        return ls_board_hw_antenna_is_external() ? "AUTO: MMCX1" : "AUTO: internal";
    if (!ls_board_hw_antenna_is_external()) return "internal";
    return ls_board_hw_antenna_mmcx_tx() ? "MMCX1 rx+tx" : "MMCX1 rx";
}
static const char *ant_action(void)
{
    return ls_board_hw_antenna_is_external() ? "USE INTERNAL" : "USE MMCX1";
}

/* A native app's background service (SDK 2.1): it may hold a radio and
   keeps running after its screen closed, so it is listed with the radios,
   with the one thing the owner may want to do to it. */
static ls_lap_service_info_t s_svc;
static bool svc_get(void) { return ls_lap_services(&s_svc, 1) > 0; }

#if LS_HAS_LORA && LS_LORA_RADIOS > 1
static radio_state_t lorab_read(void)
{
    ls_radio_info_t ri;
    ls_radio_info(ls_radio_at(1), &ri);
    return !ri.present ? RS_ABSENT : ri.receiving || ri.transmitting ? RS_BUSY : RS_ON;
}
static const char *lorab_state(void)
{
    static char t[32];
    ls_radio_info_t ri;
    ls_radio_info(ls_radio_at(1), &ri);
    snprintf(t, sizeof(t), "%s %s", ri.chip, ri.mode);
    return t;
}
static const char *lorab_action(void) { return "USED BY AIR"; }
#define LORA_ROW_NAME "LORA A"
#else
#define LORA_ROW_NAME "LORA"
#endif
static radio_state_t svc_read(void) { return svc_get() ? RS_BUSY : RS_ABSENT; }
static void svc_set(bool on) { (void)on; if(svc_get()) ls_lap_service_request_stop(s_svc.id); }
static const char *svc_state(void)
{
    static char t[24];
    if (!svc_get()) return "none running";
    snprintf(t, sizeof(t), "%.15s %s", s_svc.name, s_svc.shown ? "open" : "behind");
    return t;
}
static const char *svc_action(void)
{
    static char t[24];
    if (!svc_get()) return "NOTHING TO STOP";
    snprintf(t, sizeof(t), "STOP %.15s", s_svc.name);
    return t;
}

#if LS_HAS_C6
/* The worker owns the C6; keep its snapshot off the TUI stack. */
static EXT_RAM_BSS_ATTR ls_wireless_snapshot_t s_wireless;
static radio_state_t ble_read(void)
{ ls_wireless_get(&s_wireless); return !s_wireless.bt_available ? RS_ABSENT : s_wireless.bt_failed ? RS_FAILED : !s_wireless.bt_running ? RS_OFF : s_wireless.bt_ready ? RS_BUSY : RS_ON; }
static radio_state_t wifi_read(void)
{ ls_wireless_get(&s_wireless); return !s_wireless.wifi_available ? RS_ABSENT : !s_wireless.wifi_running ? RS_OFF : s_wireless.wifi_connected ? RS_BUSY : RS_ON; }
static const char *ble_state(void)
{ ls_wireless_get(&s_wireless); return !s_wireless.bt_available ? s_wireless.no_module ? "add-on not fitted" : "unavailable" : s_wireless.bt_failed ? "failed" : !s_wireless.bt_running ? "off" : s_wireless.bt_status[0] ? s_wireless.bt_status : "starting"; }
static const char *wifi_state(void)
{ ls_wireless_get(&s_wireless); return !s_wireless.wifi_available ? s_wireless.no_module ? "add-on not fitted" : "unavailable" : !s_wireless.wifi_running ? "off" : s_wireless.wifi_connected ? "connected" : s_wireless.busy ? "busy" : "disconnected"; }
#endif
static void open_link(bool on)
{ (void)on; for (int i = 0; i < ls_app_count(); i++) { const ls_app_t *a = ls_app_at(i); if (a && !strcmp(a->id, "link")) { ls_app_open(i); return; } } }
static const char *link_action(void) { return "OPEN LINK"; }
#if LS_HAS_C6
static const char *ble_action(void) { return ble_read() == RS_OFF ? "TURN ON" : link_action(); }
#endif

#if LS_TV_RX_USB
static radio_state_t w16_read(void) { return !ls_w16_present() ? RS_ABSENT : ls_tv_running() ? RS_BUSY : RS_ON; }
static const char *w16_state(void) { return !ls_w16_present() ? "not plugged in" : ls_tv_running() ? "LAKE TV" : "ready"; }
static const char *w16_action(void) { return "OPEN LAKE TV"; }
static void open_tv(bool on)
{ (void)on; for (int i = 0; i < ls_app_count(); i++) { const ls_app_t *a = ls_app_at(i); if (a && !strcmp(a->id, "tv")) { ls_app_open(i); return; } } }
#endif

#if LS_W16_HOST && !LS_TV_RX_USB
static radio_state_t w16_read(void)
{
    const ls_w16_job_t j = ls_w16_job();
    return j >= W16_JOB_MESH ? RS_BUSY : j == W16_JOB_READY ? RS_ON : ls_w16_plugged() ? RS_STARTING : RS_ABSENT;
}
static void w16_set(bool on) { (void)on; if (ls_w16_present()) ls_wf_source_w16_use(!ls_wf_source_w16()); }
static const char *w16_state(void)
{
    switch (ls_w16_job()) {
    case W16_JOB_SWEEP: return "sweeping";
    case W16_JOB_MESH:  return "listening for the mesh";
    case W16_JOB_READY: return ls_wf_source_w16() ? "sweeps for WATERFALL" : "steps in for the mesh";
    default:            return ls_w16_plugged() ? "asking who it is" : "not plugged in";
    }
}
static const char *w16_action(void) { return !ls_w16_present() ? "NOT PLUGGED IN" : ls_wf_source_w16() ? "BOARD SWEEPS" : "W16 SWEEPS"; }
#endif

static const radio_row_t ROWS[] = {
#if LS_W16_HOST && !LS_TV_RX_USB
    { "W16", "second sub-GHz receiver on USB", w16_read, w16_set, w16_state, w16_action },
#endif
#if LS_TV_RX_USB
    { "W16", "sub-GHz receiver on USB", w16_read, open_tv, w16_state, w16_action },
#endif
    { "RTL-SDR", "ready for the next app", rtl_read, rtl_set, rtl_state, rtl_action },
    { "HackRF", "ready for the next app", hackrf_read, hackrf_set, hackrf_state, hackrf_action },
#if LS_HAS_LORA
    { LORA_ROW_NAME, "mesh, pagers, planes, LAKE TV",
      mesh_read, mesh_set, mesh_state, mesh_action },
#if LS_LORA_RADIOS > 1
    { "LORA B", "second LR2021: UAT for AIR, no mesh yet",
      lorab_read, NULL, lorab_state, lorab_action },
#endif
#endif
    { "GPS",  "place, time and speed",
      gps_read, gps_set, gps_state },
    { "ANTENNA", "internal or MMCX1",
      ant_read, ant_set, ant_state, ant_action, true },
    { "APP SERVICE", "an app working in the background",
      svc_read, svc_set, svc_state, svc_action, true },
#if LS_HAS_C6
    { "BLE",  "phones, trackers, keyboards",
      ble_read, open_link, ble_state, ble_action },
    { "WI-FI", "updates, maps, weather, sharing",
      wifi_read, open_link, wifi_state, link_action },
#endif
#ifdef LS_BOARD_MIX_CC_CS
    { "CC1101", "remotes and sensors, 300 to 928 MHz",cc_read,open_mix,cc_state,mix_action },
    { "NRF24", "who is busy on 2.4 GHz",nrf_read,open_mix,NULL,mix_action },
    { "NFC", "cards and tags, 13.56 MHz",nfc_read,open_mix,NULL,mix_action },
#else
    { "CC1101", "sub-GHz front end, no driver yet",
      absent_read, NULL },
    { "NFC",  "reader front end, no driver yet",
      absent_read, NULL },
#endif
};
#define N_ROWS ((int)(sizeof(ROWS) / sizeof(ROWS[0])))

static int s_sel;

/* ------------------------------------------------------------------ draw -- */

static const char *state_word(radio_state_t s)
{
    switch (s) {
    case RS_BUSY:   return "ACTIVE";
    case RS_ON:     return "on";
    case RS_OFF:    return "off";
    case RS_STARTING: return "starting";
    case RS_FAILED: return "failed";
    default:        return "absent";
    }
}

static const char *sdr_word(radio_state_t st)
{ return st == RS_OFF ? "parked" : st == RS_ABSENT ? "unavailable" : state_word(st); }

/* What pressing it would do, which is not the same as what it is.

   A switch labelled with its own state makes the reader do the inversion,
   and half of them get it wrong - the classic "does ON mean it is on, or
   that pressing it turns it on". The border says the state and the key says
   the action, so neither has to be guessed from the other. */
static const char *row_what(int i)
{
#if LS_HAS_C6
    if (ROWS[i].read == ble_read && ble_read() == RS_OFF) return "off: no keyboard connects";
#endif
    return ROWS[i].what;
}

static const char *action_word(radio_state_t s, bool can)
{
    if (!can) return "no driver";
    return (s == RS_OFF) ? "TURN ON" : "TURN OFF";
}

static int count_live(void)
{
    int n = 0;
    for (int i = 0; i < N_ROWS; i++) {
        if (ROWS[i].no_power) continue;   /* a path, not a load */
        if (ROWS[i].at_boot) continue;    /* next boot, not now */
        const radio_state_t s = ROWS[i].read();
        if (s == RS_ON || s == RS_BUSY) n++;
    }
    return n;
}

/* A radio that is fitted is a card: where it is tuned, on a ruler every card
   shares, what it is doing, and the one key that acts on it. One that is not
   there is a line under them. */
static tui_rect s_hit[12], s_row_hit[12];
static int s_hit_row[12];
static int s_page_first, s_page_size;
static tui_rect s_page_prev, s_page_next;
static int      s_hit_n;

/* What a row is doing right now, beyond its state word, when there is
   something to say: who holds the receiver, the mesh socket, the service's
   timing, the antenna path. */
static bool row_detail(int i, char *what, size_t n)
{
#if LS_HAS_LORA
    if (ROWS[i].set == mesh_set) {
        ls_mesh_socket_t socket;
        ls_mesh_socket_get(&socket);
        if (!socket.present && !socket.held && !socket.blocked && !ls_mesh_running())
            snprintf(what, n, "%s", ls_lora_fitted() == LS_LORA_CHIP_NONE ?
                     "Check the LoRa module" : "Mesh off");
        else snprintf(what, n, "%s / %s", socket.owner, socket.mode);
        return true;
    }
#if LS_LORA_RADIOS > 1
    if (ROWS[i].read == lorab_read) {
        ls_radio_info_t ri;
        ls_radio_info(ls_radio_at(1), &ri);
        snprintf(what, n, "%s / %s", ri.owner, ri.mode);
        return true;
    }
#endif
#endif
    if (ROWS[i].set == svc_set && svc_get() && !strcmp(s_svc.id, LS_RADIO_REMOTE_NODE_ID)) {
        snprintf(what, n, ls_tr("LoRa radio over BLE, via 0x%02X"), (unsigned)LS_RADIO_VIA_REMOTE);
        return true;
    }
    if (ROWS[i].set == svc_set && svc_get()) {
        snprintf(what, n, ls_tr("%lu ms a tick, worst %lu us"),
                 (unsigned long)s_svc.period_ms, (unsigned long)s_svc.stats.worst_us);
        return true;
    }
    if (ROWS[i].set == ant_set && ls_board_hw_antenna_is_external()) {
        snprintf(what, n, "%s", ls_tr(ls_board_hw_antenna_mmcx_tx() ?
                 "TX on MMCX1: band antenna on it" : "TX uses the internal antenna"));
        return true;
    }
    if (ROWS[i].set == rtl_set || ROWS[i].set == hackrf_set) {
        ls_radio_endpoint_info_t info;
        if (ls_radio_endpoint_get(ROWS[i].set == rtl_set ? LS_RADIO_ENDPOINT_RTL_USB :
                                  LS_RADIO_ENDPOINT_HACKRF_USB, &info) == LS_RADIO_OK) {
            if (info.leased && !info.standby) {
                snprintf(what, n, ls_tr("Owner: %s"), info.owner);
                return true;
            }
            if (info.present && info.standby) {
                snprintf(what, n, "%s", ls_tr("Tuner off, any app wakes it"));
                return true;
            }
            if (info.present && !info.streaming && info.standby_in_ms) {
                snprintf(what, n, ls_tr("Idle, powered: standby in %lu s"),
                         (unsigned long)((info.standby_in_ms + 999) / 1000));
                return true;
            }
        }
    }
    return false;
}

/* The order they are drawn in: what is fitted, then what is not. */
static uint8_t s_order[N_ROWS];
static int s_fitted;
static void sort_rows(void)
{
    s_fitted = 0;
    for (int i = 0; i < N_ROWS; i++) if (ROWS[i].read() != RS_ABSENT) s_order[s_fitted++] = (uint8_t)i;
    for (int i = 0, n = s_fitted; i < N_ROWS; i++) if (ROWS[i].read() == RS_ABSENT) s_order[n++] = (uint8_t)i;
}
static int place_of(int row)
{
    for (int k = 0; k < N_ROWS; k++) if (s_order[k] == row) return k;
    return N_ROWS;
}

#define GRAPH_MAX 84              /* the 2.4 GHz radio's channels, the longest of them */
/* What a card shows beside its key. */
typedef struct {
    double at, lo, hi;              /* MHz; at 0 when it is not tuned */
    char head[24], side[32];
    float graph[GRAPH_MAX]; /* its own instrument, 0..1 */
    int n;
} live_t;

static uint8_t hue(int c) { return A(c, TUI_BLACK); }
static uint8_t lit(int c) { return A(c | TUI_BRIGHT, TUI_BLACK); }

/* Bytes a second out of an SDR, over the last second or so. */
static float sdr_rate(int which, uint64_t bytes)
{
    static uint64_t was[2];
    static int64_t at[2];
    static float rate[2];
    const int64_t now = esp_timer_get_time();
    if (bytes < was[which] || now - at[which] > 5000000) { was[which] = bytes; at[which] = now; rate[which] = 0; }
    else if (now - at[which] > 900000) {
        rate[which] = (float)(bytes - was[which]) * 1e6f / (float)(now - at[which]);
        was[which] = bytes;
        at[which] = now;
    }
    return rate[which];
}

static void live_read(int i, live_t *v)
{
    memset(v, 0, sizeof(*v));
    const radio_state_t st = ROWS[i].read();
    if (ROWS[i].set == rtl_set || ROWS[i].set == hackrf_set) {
        static EXT_RAM_BSS_ATTR ls_radio_endpoint_info_t e;
        const int which = ROWS[i].set == hackrf_set;
        v->lo = which ? 1 : 24; v->hi = which ? 6000 : 1766;
        if (ls_radio_endpoint_get(which ? LS_RADIO_ENDPOINT_HACKRF_USB : LS_RADIO_ENDPOINT_RTL_USB, &e) != LS_RADIO_OK) return;
        const float rate = sdr_rate(which, e.bytes_read);
        if (!e.streaming) return;
        v->at = (double)e.actual_iq.center_hz / 1e6;
        snprintf(v->side, sizeof(v->side), "%.2f MHz wide %.1f MB/s", e.actual_iq.sample_rate_hz / 1e6, (double)rate / 1e6);
    }
#if LS_HAS_LORA
    else if (ROWS[i].set == mesh_set) {
        const uint32_t caps = ls_lora_caps();
        v->lo = ls_lora_rx_min_hz(caps) / 1e6;
        v->hi = (caps & LS_LORA_CAP_BAND_1G5_2G5 ? ls_lora_rx_hf_max_hz(caps) : ls_lora_rx_lf_max_hz(caps)) / 1e6;
        if (st == RS_BUSY) v->at = ls_board_hw_antenna_hz() / 1e6;
    }
#endif
    else if (ROWS[i].set == gps_set) {
        static EXT_RAM_BSS_ATTR ls_gps_state_t g;
        v->lo = v->hi = 1575.42;
        if (st == RS_OFF || !ls_rsel_heard(LS_RSEL_GPS)) return;
        ls_gps_get(&g);
        v->at = 1575.42;
        snprintf(v->side, sizeof(v->side), "%u of %u satellites", g.sats_used, g.sats_visible);
        for (int k = 0; k < g.sat_count && k < LS_GPS_MAX_SATS && v->n < 40; k++)
            { const float up = g.sats[k].snr / 50.0f; v->graph[v->n++] = up; v->graph[v->n++] = 0; }
    }
#if LS_HAS_C6
    else if (ROWS[i].read == ble_read || ROWS[i].read == wifi_read) {
        const bool wifi = ROWS[i].read == wifi_read;
        v->lo = 2400; v->hi = 2484;
        if (st == RS_OFF || st == RS_ABSENT) return;
        if (wifi && s_wireless.wifi_connected && s_wireless.channel > 0) {
            v->at = s_wireless.channel <= 13 ? 2407 + 5 * s_wireless.channel : s_wireless.channel == 14 ? 2484 : 5000 + 5 * s_wireless.channel;
            snprintf(v->side, sizeof(v->side), "ch %d  %d dBm", s_wireless.channel, s_wireless.wifi_rssi);
        } else if (!wifi && s_wireless.bt_signal) snprintf(v->side, sizeof(v->side), "%d dBm", s_wireless.bt_rssi);
        const ls_wireless_history_t *h = &s_wireless.history;
        const int n = h->count < LS_WIRELESS_SAMPLES ? (int)h->count : LS_WIRELESS_SAMPLES;
        for (int k = 0; k < n; k++) {
            const ls_wireless_sample_t *q = &h->samples[(h->next + LS_WIRELESS_SAMPLES - n + k) % LS_WIRELESS_SAMPLES];
            const bool good = (q->valid & (wifi ? LS_WIRELESS_WIFI_VALID : LS_WIRELESS_BT_VALID)) != 0;
            const float up = ((wifi ? q->wifi : q->bt) + 100) / 70.0f;
            v->graph[v->n++] = good && up > 0 ? up : 0;
        }
    }
#endif
#ifdef LS_BOARD_MIX_CC_CS
    else if (ROWS[i].set == open_mix) {
        static EXT_RAM_BSS_ATTR ls_mixrf_status_t m;
        ls_mixrf_snapshot(&m);
        if (ROWS[i].read == cc_read) {
            v->lo = 300; v->hi = 928;
            if (st != RS_BUSY) return;
            v->at = m.frequency / 1e6;
            snprintf(v->side, sizeof(v->side), "%.0f dBm", (double)m.rssi);
        } else if (ROWS[i].read == nrf_read) {
            v->lo = 2400; v->hi = 2483;
            if (st != RS_BUSY) return;
            v->at = 2400 + m.channel;
            for (int k = 0; k < LS_MIXRF_CHANNELS; k++) v->graph[v->n++] = m.occupancy[k] / 100.0f;
        } else { v->lo = v->hi = 13.56; if (st == RS_BUSY) v->at = 13.56; }
    }
#endif
    if (v->at > 0) snprintf(v->head, sizeof(v->head), v->at < 1000 ? "%.4f MHz" : "%.2f MHz", v->at);
}

static int row_hue(int i)
{
    static const uint8_t HUES[] = { TUI_YELLOW, TUI_MAGENTA, TUI_CYAN, TUI_GREEN, TUI_BLUE };
    return HUES[i % 5];
}

/* 10 MHz to 6 GHz, each doubling the same width, so the cards of a column
   line up against each other. */
static int ruler_x(tui_rect r, double mhz)
{
    const double f = log2(mhz / 10.0) / log2(600.0);
    return r.x + (int)((f < 0 ? 0 : f > 1 ? 1 : f) * (r.w - 1) + 0.5);
}
static void draw_ruler(tui_surface *sf, tui_rect r)
{
    static const struct { const char *t; int mhz; } MARK[] = { {"30", 30}, {"100", 100}, {"300", 300}, {"1G", 1000}, {"2.4G", 2400}, {"6G", 6000} };
    for (int i = 0; i < 6; i++) {
        if (r.w < 40 && (i == 0 || i == 2 || i == 4)) continue;
        int x = ruler_x(r, MARK[i].mhz);
        const int n = (int)strlen(MARK[i].t);
        if (x + n > r.x + r.w) x = r.x + r.w - n;
        tui_put_str(sf, r, x, r.y, MARK[i].t, LS_ATTR_DIM);
    }
}
static void draw_reach(tui_surface *sf, tui_rect r, const live_t *v, int c)
{
    static const int MARK[] = {30, 100, 300, 1000, 2400, 6000};
    tui_hline(sf, r, r.x, r.y, r.w, '.', LS_ATTR_FAINT);
    for (int i = 0; i < 6; i++) tui_put_char(sf, r, ruler_x(r, MARK[i]), r.y, ':', LS_ATTR_FAINT);
    const int a = ruler_x(r, v->lo), b = ruler_x(r, v->hi);
    for (int x = a; x <= b; x++) tui_put_char(sf, r, x, r.y, x == a && b > a ? '[' : x == b && b > a ? ']' : '=', hue(c));
    if (v->at > 0) tui_put_char(sf, r, ruler_x(r, v->at), r.y, 'V', A(TUI_BLACK, c | TUI_BRIGHT));
}

/* Everything the box can hear on one ruler: a bar for each radio, bright when
   it is fitted, a V where it is tuned, and what lives where underneath. */
static void draw_map(tui_surface *sf, tui_rect r)
{
    static const struct { const char *t; int mhz; uint8_t c; } BAND[] = {
        {"FM", 98, TUI_YELLOW}, {"AIR", 127, TUI_CYAN}, {"SEA", 157, TUI_BLUE}, {"433", 433, TUI_YELLOW}, {"P25", 800, TUI_RED},
        {"GPS", 1575, TUI_GREEN}, {"WI-FI", 2440, TUI_CYAN}, {"5.8G", 5800, TUI_MAGENTA}, {"CB", 27, TUI_WHITE}, {"2M", 146, TUI_GREEN},
        {"70CM", 440, TUI_GREEN}, {"915", 915, TUI_YELLOW}, {"WX", 162, TUI_WHITE}, {"SAT", 137, TUI_MAGENTA}, {"PLANES", 1090, TUI_CYAN},
        {"SONDES", 403, TUI_MAGENTA}, {"6M", 50, TUI_GREEN},
    };
    ls_panel_box(sf, r, "10 MHz TO 6 GHz", TUI_CYAN);
    const tui_rect in = tui_rect_make(r.x + 2, r.y + 1, r.w - 4, r.h - 2), bar = tui_rect_make(in.x + 9, in.y, in.w - 9, in.h);
    int y = in.y;
    static live_t v;
    for (int k = 0; k < N_ROWS && y < in.y + in.h - 1; k++) {
        const int i = s_order[k];
        live_read(i, &v);
        if (v.hi <= 0) continue;
        const bool here = k < s_fitted;
        const int a = ruler_x(bar, v.lo), b = ruler_x(bar, v.hi);
        tui_put_str(sf, in, in.x, y, ROWS[i].name, here ? lit(row_hue(i)) : LS_ATTR_FAINT);
        for (int x = a; x <= b; x++) tui_put_char(sf, bar, x, y, here ? '=' : '-', here ? hue(row_hue(i)) : LS_ATTR_FAINT);
        if (v.at > 0) tui_put_char(sf, bar, ruler_x(bar, v.at), y, 'V', A(TUI_BLACK, row_hue(i) | TUI_BRIGHT));
        y++;
    }
    draw_ruler(sf, tui_rect_make(bar.x, y, bar.w, 1));
    const int rows = in.y + in.h - ++y < 4 ? in.y + in.h - y : 4;
    uint8_t used[4][16] = {{0}};    /* each name on the first row it has room on */
    for (int q = 0; q < (int)(sizeof(BAND) / sizeof(BAND[0])); q++) {
        const int n = (int)strlen(BAND[q].t);
        int x = ruler_x(bar, BAND[q].mhz) - n / 2 - bar.x;
        if (x < 0) x = 0;
        if (x + n > bar.w) x = bar.w - n;
        for (int row = 0; row < rows; row++) {
            bool clear = true;
            for (int c = x > 0 ? x - 1 : 0; c <= x + n && c < 128; c++) clear = clear && !(used[row][c / 8] >> (c % 8) & 1);
            if (!clear) continue;
            for (int c = x; c < x + n && c < 128; c++) used[row][c / 8] |= (uint8_t)(1u << (c % 8));
            tui_put_str(sf, bar, bar.x + x, y + row, BAND[q].t, hue(BAND[q].c));
            break;
        }
    }
}

/* The switch between the two antennas, thrown the way it is. */
static void draw_switch(tui_surface *sf, tui_rect r)
{
    const bool ext = ls_board_hw_antenna_is_external();
    const int x = r.x + (r.w > 34 ? 24 : 10);
    for (int i = 0; i < 2; i++) {
        const bool on = ext == (i == 1);
        const uint8_t at = on ? lit(TUI_GREEN) : LS_ATTR_DIM;
        tui_put_str(sf, r, r.x, r.y + i * 2, i ? "MMCX1" : "INTERNAL", on ? lit(TUI_WHITE) : LS_ATTR_DIM);
        if (r.w > 34) tui_put_str(sf, r, r.x + 10, r.y + i * 2, ANT_TYPE_NAMES[ls_board_hw_antenna_type(i)], on ? lit(TUI_YELLOW) : LS_ATTR_DIM);
        tui_put_str(sf, r, x, r.y + i * 2, on ? "O===" : "o- -", at);
        if (on) tui_put_char(sf, r, x + 4, r.y + i * 2, i ? '/' : '\\', at);
    }
    tui_put_str(sf, r, x + 5, r.y + 1, x + 14 <= r.x + r.w ? "O==> LORA" : "O==>", lit(TUI_GREEN));
}

/* The key: a filled face with what pressing it does, over two lines when it
   is long. */
static void draw_key(tui_surface *sf, tui_rect r, const char *act, int c, bool sel)
{
    char a[24], b[24] = "";
    snprintf(a, sizeof(a), "%s", act);
    if ((int)strlen(a) > r.w - 2) {
        char *cut = NULL;
        for (char *q = a; *q; q++) if (*q == ' ' && q - a <= r.w - 2) cut = q;
        if (cut) { snprintf(b, sizeof(b), "%.*s", r.w - 2, cut + 1); *cut = 0; }
        a[r.w - 2] = 0;
    }
    ls_key_paint(sf, r, a, b, c, sel, "widget", 0);
}

static void hit_add(int i, tui_rect key, tui_rect card)
{
    if (s_hit_n >= (int)(sizeof(s_hit) / sizeof(s_hit[0]))) return;
    s_hit_row[s_hit_n] = i;
    s_row_hit[s_hit_n] = card;
    s_hit[s_hit_n++] = key;
}

static void draw_one(tui_surface *sf, tui_rect a, int i)
{
    const radio_state_t st = ROWS[i].read();
    const bool sel = i == s_sel;
    const int c = row_hue(i);
    static live_t v;
    live_read(i, &v);
    const int kw = a.w >= 52 ? 16 : 13;
    const bool side = ROWS[i].set && a.h < 6;
    tui_rect panel = a;
    if (side) panel.w -= kw + 1;
    ls_panel_box(sf, panel, ls_tr(ROWS[i].name), (uint8_t)c);
    const char *w = ls_tr(ROWS[i].state_text ? ROWS[i].state_text() : state_word(st));
    const int room = panel.w - (int)strlen(ls_tr(ROWS[i].name)) - 8;
    char t[72];
    snprintf(t, sizeof(t), " %.*s ", room < 0 ? 0 : room > 60 ? 60 : room, w);
    tui_put_str(sf, panel, panel.x + panel.w - 2 - (int)strlen(t), panel.y, t,
                st == RS_BUSY ? lit(TUI_GREEN) : st == RS_FAILED ? lit(TUI_RED) : st == RS_OFF ? LS_ATTR_DIM : lit(TUI_YELLOW));

    const tui_rect key = side ? tui_rect_make(a.x + a.w - kw, a.y, kw, a.h)
                              : tui_rect_make(a.x + a.w - kw - 1, a.y + 1, kw, a.h - 2);
    const tui_rect in = tui_rect_make(a.x + 2, a.y + 1, a.w - kw - 5, a.h - 2);
    if (ROWS[i].set) draw_key(sf, key, ls_tr(ROWS[i].action_text ? ROWS[i].action_text() : action_word(st, true)),
                              st == RS_BUSY && ROWS[i].set != open_link ? TUI_RED : c, sel);
    else tui_put_str(sf, key, key.x + 1, key.y + key.h / 2, ls_tr(ROWS[i].action_text ? ROWS[i].action_text() : "no driver"), LS_ATTR_DIM);
    hit_add(i, key, a);

    if (ROWS[i].set == ant_set && in.h >= 3) { draw_switch(sf, in); return; }
    char what[72];
    if (!row_detail(i, what, sizeof(what))) snprintf(what, sizeof(what), "%s", ls_tr(row_what(i)));
    if (in.w < (int)strlen(what)) {
        what[in.w > 0 ? in.w : 0] = 0;
        char *last = ls_tui_is_square() ? strrchr(what, ',') : NULL;      /* end on a whole word */
        if (last) *last = 0;
    }
    int y = in.y;
    const int hn = (int)strlen(v.head);
    if (hn) {
        tui_put_str(sf, in, in.x, y, v.head, lit(TUI_WHITE));
        const int sn = (int)strlen(v.side);
        if (hn + 2 + sn <= in.w) tui_put_str(sf, in, in.x + in.w - sn, y, v.side, hue(TUI_CYAN));
    } else tui_put_str(sf, in, in.x, y, what, hue(TUI_WHITE));
    if (in.h >= 2 && v.hi > 0) draw_reach(sf, tui_rect_make(in.x, y + 1, in.w, 1), &v, c);
    if (in.h < 3) return;
    const tui_rect low = tui_rect_make(in.x, y + 2, in.w, in.h - 2);
    if (v.n >= 2) ls_hills(sf, low, v.graph, NULL, v.n, 0, 1, 0);
    else if (hn) tui_put_str(sf, low, low.x, low.y, what, LS_ATTR_DIM);
}

/* A radio that is not here, on one line. */
static void draw_absent(tui_surface *sf, tui_rect a, int i)
{
    const uint8_t at = i == s_sel ? lit(TUI_CYAN) : LS_ATTR_DIM;
    char t[80];
    const bool usb = ROWS[i].set == rtl_set || ROWS[i].set == hackrf_set
#if LS_W16_HOST && !LS_TV_RX_USB
        || ROWS[i].set == w16_set
#endif
        ;
    const char *act = usb || ROWS[i].set == open_link || ROWS[i].set == svc_set ? ROWS[i].action_text() : "NOT FITTED";
    snprintf(t, sizeof(t), "%-12.12s %s", ls_tr(ROWS[i].name), ls_tr(act));
    tui_put_str(sf, a, a.x + 1, a.y, t, at);
    hit_add(i, a, a);
}

/* THE DESK FORM: a list view. One row a radio - a lamp, its name, what it
   is doing, what it is for - and the action as a key at the right end. A
   click on the key does it; a click on the row selects it. */

static tui_rect s_tool_act;      /* the toolbar's key for the selected row (desk) */

/* A desk window: one toolbar (the selected radio's action, OPTIONS, the
   pages), the radios as a list view in a white well with a header row and a
   selection bar (the action column is words: click it, or the toolbar key,
   to act), the selected radio in a group box under it. */
static void draw_compact(tui_surface *sf, tui_rect area)
{
    const uint8_t text = ls_ink(LS_INK_TEXT, A(TUI_WHITE, TUI_BLACK));
    const uint8_t dim = ls_ink(LS_INK_DIM, A(DIM_FG, TUI_BLACK));
    tui_fill(sf, area, ' ', A(TUI_WHITE, TUI_BLACK));
    /* The toolbar. */
    int tx = area.x;
    s_tool_act = tui_rect_make(0, 0, 0, 0);
    if (s_sel < N_ROWS) {
        const radio_state_t st = ROWS[s_sel].read();
        const bool can = ROWS[s_sel].set && (st != RS_ABSENT || ROWS[s_sel].set == open_link);
        /* The key names the radio it acts on, then what it does. */
        const ls_btn_t key = { .label = ROWS[s_sel].name,
                               .value = ROWS[s_sel].action_text ? ROWS[s_sel].action_text() : action_word(st, can),
                               .dim = !can };
        const int kw = ls_key1_draw(sf, area, tx, area.y, &key, false);
        s_tool_act = tui_rect_make(tx, area.y, kw, 1);
        tx += kw + 1;
    }
    const ls_btn_t opt = ls_opt_button(&RADIO_CONTEXT);
    const int ow = ls_key1_draw(sf, area, tx, area.y, &opt, s_sel == N_ROWS);
    s_options_hit = tui_rect_make(tx, area.y, ow, 1);
    tx += ow + 2;

    /* The list view: a sunken frame, a header of buttons, rows on the well. */
    const int x0 = area.x, right = area.x + area.w;
    const int avail = area.h - 1 - 3 - 7;              /* toolbar, frame + header, the group under it */
    s_page_size = avail >= N_ROWS ? N_ROWS : avail >= 4 ? avail : area.h - 4 < N_ROWS ? (area.h - 4 > 0 ? area.h - 4 : 1) : N_ROWS;
    if (s_sel < N_ROWS) s_page_first = (s_sel / s_page_size) * s_page_size;
    const int shown = N_ROWS - s_page_first < s_page_size ? N_ROWS - s_page_first : s_page_size;
    const int fh = area.h - 1 - 7 > s_page_size + 3 ? area.h - 1 - 7 : s_page_size + 3;   /* the list fills down to the group */
    const tui_rect frame = tui_rect_make(x0, area.y + 1, area.w, fh);
    ls_dui_edge(sf, frame, true);
    const tui_rect head = tui_rect_make(frame.x + 1, frame.y + 1, frame.w - 2, 1);
    const tui_rect body = tui_rect_make(frame.x + 1, frame.y + 2, frame.w - 2, frame.h - 3);
    const uint8_t cap = ls_ink(LS_INK_KEY, A(TUI_CYAN, TUI_BLACK));
    tui_fill(sf, head, ' ', cap);
    tui_fill(sf, body, ' ', A(TUI_WHITE, TUI_BLACK));
    ls_ink_well(body);
    const int x = body.x + 1, act_x = right - 18;
    tui_put_str(sf, head, x + 2, head.y, ls_tr("Radio"), cap);
    tui_put_str(sf, head, x + 16, head.y, ls_tr("State"), cap);
    tui_put_str(sf, head, x + 32, head.y, ls_tr("For"), cap);
    tui_put_str(sf, head, act_x, head.y, ls_tr("Action"), cap);
    for (int slot = 0; slot < shown; slot++) {
        const int i = s_page_first + slot, y = body.y + slot;
        const radio_state_t st = ROWS[i].read();
        const bool can = ROWS[i].set && (st != RS_ABSENT || ROWS[i].set == open_link);
        const bool sel = i == s_sel;
        const tui_rect row = tui_rect_make(body.x, y, body.w, 1);
        const uint8_t band = ls_ink(LS_INK_SELECT, A(TUI_WHITE | TUI_BRIGHT, TUI_BLUE));
        if (sel) tui_fill(sf, row, ' ', band);
        const uint8_t bg = sel ? TUI_ATTR_BG(band) : TUI_BLACK;
        const uint8_t lamp = !can ? LS_FAINT_FG : st == RS_BUSY ? (TUI_GREEN | TUI_BRIGHT)
                           : st == RS_ON ? (TUI_YELLOW | TUI_BRIGHT)
                           : st == RS_FAILED ? (TUI_RED | TUI_BRIGHT) : LS_DIM_FG;
        ls_box_put(sf, row, x, y, LS_SHAPE_DOT, sel ? band : A(lamp, TUI_BLACK));
        tui_put_str(sf, row, x + 2, y, ls_tr(ROWS[i].name), sel ? band : can ? text : dim);
        char w[24];
        snprintf(w, sizeof(w), "%.15s", ls_tr(ROWS[i].state_text ? ROWS[i].state_text() : state_word(st)));
        tui_put_str(sf, row, x + 16, y, w, sel ? band : lamp == LS_FAINT_FG || lamp == LS_DIM_FG ? dim : ls_ink_hue(A(lamp, bg)));
        char what[72];
        const int room = act_x - 2 - (x + 32);
        snprintf(what, sizeof(what), "%.*s", room < 0 ? 0 : room > 70 ? 70 : room, ls_tr(row_what(i)));
        tui_put_str(sf, row, x + 32, y, what, sel ? band : dim);
        const char *act = ROWS[i].action_text ? ROWS[i].action_text() : action_word(st, can);
        tui_put_str(sf, row, act_x, y, ls_tr(act), sel ? band : can ? ls_ink(LS_INK_ACCENT, A(TUI_CYAN, TUI_BLACK)) : dim);
        if (s_hit_n < (int)(sizeof(s_hit) / sizeof(s_hit[0]))) {
            s_hit_row[s_hit_n] = i;
            s_row_hit[s_hit_n] = tui_rect_make(body.x, y, act_x - 1 - body.x, 1);
            s_hit[s_hit_n++] = tui_rect_make(act_x, y, right - 1 - act_x, 1);
        }
    }
    /* More radios than rows: the pages on the toolbar's right. */
    char buf[24];
    if (s_page_size < N_ROWS) {
        const ls_btn_t prev = { .label = "< PREV" }, next = { .label = "NEXT >" };
        const int pw = ls_key1_draw(sf, area, tx, area.y, &prev, false);
        s_page_prev = tui_rect_make(tx, area.y, pw, 1);
        snprintf(buf, sizeof(buf), "%d/%d", s_page_first / s_page_size + 1,
                 (N_ROWS + s_page_size - 1) / s_page_size);
        tui_put_str(sf, area, tx + pw + 1, area.y, buf, text);
        const int nx = tx + pw + 2 + (int)strlen(buf);
        s_page_next = tui_rect_make(nx, area.y, ls_key1_draw(sf, area, nx, area.y, &next, false), 1);
    }
    /* The selected radio in full, in a group box under the list. */
    const int dy = frame.y + frame.h;
    const int bh = area.y + area.h - dy;
    if (s_sel < N_ROWS && bh >= 5) {
        const int i = s_sel;
        const radio_state_t st = ROWS[i].read();
        const tui_rect b = tui_rect_make(area.x, dy, area.w, bh > 7 ? 7 : bh);
        const tui_rect in = ls_dui_group(sf, b, ls_tr(ROWS[i].name));
        tui_put_str(sf, in, in.x + 1, in.y, ls_tr(ROWS[i].state_text ? ROWS[i].state_text() : state_word(st)),
                    ls_ink_hue(A(st == RS_BUSY ? TUI_GREEN | TUI_BRIGHT : st == RS_ON ? TUI_YELLOW | TUI_BRIGHT
                      : st == RS_FAILED ? TUI_RED | TUI_BRIGHT : DIM_FG, TUI_BLACK)));
        char line[96];
        snprintf(line, sizeof(line), "%.*s", in.w - 2 < 95 ? in.w - 2 : 95, ls_tr(row_what(i)));
        tui_put_str(sf, in, in.x + 1, in.y + 1, line, text);
        char what[72];
        if (row_detail(i, what, sizeof(what)) && in.h >= 3)
            tui_put_str(sf, in, in.x + 1, in.y + 2, what, ls_ink(LS_INK_ACCENT, A(TUI_CYAN | TUI_BRIGHT, TUI_BLACK)));
    }
}

static bool key(ls_tk_t k, char ch);
static void toggle(int i);
#if LS_TUI_HAS_COMPACT
static const char *const DESK_MENUS[] = { "Radio", "View" };
static void desk_cmd(int n) { if (n >= 0 && n < N_ROWS) { s_sel = n; toggle(n); } }
static void desk_fill(int which, ls_dui_menu_t *m)
{
    if (which == 0) {
        for (int i = 0; i < N_ROWS; i++) {
            const radio_state_t st = ROWS[i].read();
            const bool can = ROWS[i].set && (st != RS_ABSENT || ROWS[i].set == open_link);
            char label[44];
            snprintf(label, sizeof(label), "%s: %s", ls_tr(ROWS[i].name),
                     ls_tr(ROWS[i].action_text ? ROWS[i].action_text() : action_word(st, can)));
            ls_dui_menu_item(m, label, i == s_sel ? "Enter" : NULL, LS_DF_CMD + i, can ? 0 : LS_DUI_OFF);
        }
        ls_dui_menu_rule(m);
        ls_dui_menu_item(m, "Options...", "O", 'o', 0);
    } else {
        ls_dui_menu_item(m, "Previous radio", "Up", LS_DF_KEY(LS_TK_UP), 0);
        ls_dui_menu_item(m, "Next radio", "Down", LS_DF_KEY(LS_TK_DOWN), 0);
    }
}
static const ls_df_app_t DESK = { DESK_MENUS, 2, desk_fill, key, desk_cmd, TUI_RED };
#endif
static void draw_square(tui_surface *sf, tui_rect a);
static void draw(tui_surface *sf, tui_rect area)
{
    const uint8_t dim = A(DIM_FG, TUI_BLACK);
    char buf[64];

    air_step();
    s_hit_n = 0;
    s_options_hit = s_page_prev = s_page_next = tui_rect_make(0, 0, 0, 0);
#if LS_TUI_HAS_COMPACT
    if (ls_tui_compact() && area.w >= 72 && area.h >= 12) {
        /* A desk window: the count and any refusal go to the status bar. */
        const int live = count_live();
        int loads = 0;
        for (int i = 0; i < N_ROWS; i++)
            if (!ROWS[i].no_power && !ROWS[i].at_boot) loads++;
        char st[160];
        snprintf(buf, sizeof(buf), ls_tr("%d of %d powered"), live, loads);
        snprintf(st, sizeof(st), "%s%s%s", buf, s_error ? ".  " : "", s_error ? ls_tr(s_error) : "");
        ls_tui_status_set(st, NULL);
        /* A menu bar over it, and a cell clear of the frame each side. */
        area = ls_df_begin(sf, area, &DESK, false);
        draw_compact(sf, tui_rect_make(area.x + 1, area.y, area.w - 2, area.h));
        ls_df_end(sf);
        return;
    }
#endif
    if (ls_tui_is_square()) { draw_square(sf, area); return; }
    if (area.h < 8 || area.w < 20) return;
    sort_rows();

    const int live = count_live();
    int loads = 0;
    for (int i = 0; i < N_ROWS; i++)
        if (!ROWS[i].no_power && !ROWS[i].at_boot && ROWS[i].read() != RS_ABSENT) loads++;
    const tui_rect body = tui_rect_make(area.x, area.y + 1, area.w, area.h - 5);
    if (body.h < 4) return;
    /* As few columns as hold them all, and as tall as they fit, 8 rows down
       to 4; then pages. */
    const int most = ls_tui_is_wide() && body.w >= 60 ? (body.w >= 100 ? 3 : 2) : 1;
    int ncols = most > 1 ? 2 : 1, lines = 0, down = 0, bh = 0;
    for (;; ncols++) {
        lines = (N_ROWS - s_fitted + ncols - 1) / ncols;
        down = (s_fitted + ncols - 1) / ncols;
        bh = down ? (body.h - lines) / down : 5;
        if (bh >= 5 || ncols >= most) break;
    }
    const int cw = body.w / ncols;
    if (bh > 8) bh = 8;
    if (bh < 5) bh = down * 4 + lines <= body.h ? 4 : 5;
    const bool fits = down * bh + lines <= body.h;
    const int per = fits ? down : body.h / bh > 0 ? body.h / bh : 1;
    s_page_size = fits ? N_ROWS : per * ncols;
    if (s_sel < N_ROWS) s_page_first = place_of(s_sel) / s_page_size * s_page_size;

    snprintf(buf, sizeof(buf), ls_tr("%d of %d powered"), live, loads);
    ls_safe_line(sf, area, area.y, s_error ? ls_tr(s_error) : buf, s_error || live ? A(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK) : dim);
    const int kw = cw >= 52 ? 16 : 13;
    if (!s_error)
        for (int k = 0; k < ncols; k++) {
            const tui_rect r = tui_rect_make(body.x + k * cw + 2, area.y, cw - kw - 5, 1);
            if (k || r.w >= 60) draw_ruler(sf, r);
        }
    for (int slot = 0; slot < s_page_size && s_page_first + slot < N_ROWS; slot++) {
        const int k = s_page_first + slot, i = s_order[k];
        if (fits && k >= s_fitted) {
            const int q = k - s_fitted;
            draw_absent(sf, tui_rect_make(body.x + q / lines * cw, body.y + down * bh + q % lines, cw - (ncols > 1), 1), i);
        } else
            draw_one(sf, tui_rect_make(body.x + slot / per * cw, body.y + slot % per * bh, cw - (ncols > 1), bh), i);
    }
    const int spare = fits ? body.h - down * bh - lines : 0;
    if (spare >= 14 && body.w >= 44) draw_map(sf, tui_rect_make(body.x, body.y + body.h - spare + 1, body.w, spare - 1 < 17 ? spare - 1 : 17));
    s_page_prev = s_page_next = tui_rect_make(0, 0, 0, 0);
    s_options_hit = tui_rect_make(area.x, area.y + area.h - 4, area.w, 4);
    /* More radios than fit (a large font): the pages are keys beside
       OPTIONS. The bar is the hit; touch() asks it which key. */
    const bool running = any_running();
    const ls_btn_t keys[4] = {
        { "< PREV" }, { running || !s_quiet ? "ALL OFF" : "BACK ON", NULL, 'a', running, !running && !s_quiet, false },
        { "OPTIONS", NULL, 'o', false, false, false }, { "NEXT >" } };
    static const uint8_t KEY_HUES[4] = { TUI_CYAN, TUI_RED, TUI_YELLOW, TUI_CYAN };
    const bool paged = s_page_size < N_ROWS;
    if (paged) s_page_prev = s_page_next = s_options_hit;
    ls_btn_bar_grid_slot(sf, s_options_hit, paged ? keys : &keys[1], paged ? 4 : 2,
                         s_sel == N_ROWS ? paged ? 2 : 1 : -1, LS_BTN_SLOT_SCREEN, 1, paged ? KEY_HUES : &KEY_HUES[1]);
}

/* THE SQUARE FORM: what the board has, a thumb each, and under them a line
   for each radio it could have. */
static bool row_missing(int i)
{
#if LS_HAS_LORA
    if (ROWS[i].read == mesh_read)
        return !ls_lora_present() && ls_lora_fitted() == LS_LORA_CHIP_NONE && !ls_mesh_running();
#endif
    return ROWS[i].read() == RS_ABSENT;
}

static void draw_square(tui_surface *sf, tui_rect a)
{
    char buf[64];
    int here[N_ROWS], nh = 0, gone[N_ROWS], ng = 0;
    for (int i = 0; i < N_ROWS; i++) {
#if !defined(LS_BOARD_XL_RF_SW_VCTL) && defined(ESP_PLATFORM)
        if (ROWS[i].set == ant_set) continue;      /* no switch to throw */
#endif
        if (!row_missing(i)) here[nh++] = i;
        else if (ROWS[i].set && ROWS[i].set != svc_set) gone[ng++] = i;
    }
    snprintf(buf, sizeof(buf), "%d on, %d on the board", count_live(), nh);
    tui_put_str(sf, a, a.x + 1, a.y, s_error ? ls_tr(s_error) : buf, A(TUI_YELLOW | TUI_BRIGHT, TUI_BLACK));
    int y = a.y + 1;
    const int room = a.h - 1 - (ng ? ng + 2 : 0);
    int bh = nh ? room / nh : 0;
    if (bh > 5) bh = 5;
    if (bh < 4) bh = 4;
    s_page_size = N_ROWS; s_page_first = 0;
    for (int k = 0; k < nh && y + bh <= a.y + a.h; k++, y += bh) draw_one(sf, tui_rect_make(a.x, y, a.w, bh), here[k]);
    if (ng && y + 1 < a.y + a.h) y++;
    for (int k = 0; k < ng && y < a.y + a.h; k++, y++) {
        const char *why = ROWS[gone[k]].read == rtl_read || ROWS[gone[k]].read == hackrf_read ? "not plugged in"
#if LS_TV_RX_USB
                        : ROWS[gone[k]].read == w16_read ? "not plugged in"
#endif
                        : "not fitted";
        const char *name = ls_tr(ROWS[gone[k]].name);
        tui_put_str(sf, a, a.x + 2, y, name, LS_ATTR_DIM);
        for (int c = a.x + 3 + (int)strlen(name); c < a.x + a.w - 3 - (int)strlen(why); c++) tui_put_char(sf, a, c, y, '.', A(LS_FAINT_FG, TUI_BLACK));
        tui_put_str(sf, a, a.x + a.w - 2 - (int)strlen(why), y, why, LS_ATTR_DIM);
    }
    const ls_btn_t opt = ls_opt_button(&RADIO_CONTEXT);
    ls_btn_bar_raised(sf, tui_rect_make(a.x, a.y, a.w, 0), &opt, 1, -1);
}

/* ----------------------------------------------------------------- input -- */

static void toggle(int i)
{
    if (i < 0 || i >= N_ROWS) return;
    if (!ROWS[i].set) return;
    if (ROWS[i].read() == RS_ABSENT && ROWS[i].set != open_link) return;
    s_error = NULL;
#if LS_HAS_C6
    if (ROWS[i].read == ble_read && ble_read() == RS_OFF) { ble_boot_set(NULL, 1); return; }
#endif
    ROWS[i].set(ROWS[i].read() == RS_OFF);
}

/* Everything that is running, off in one press; the same key brings back what
   it turned off. */
static uint16_t s_quiet;
static bool can_quiet(int i)
{
    if (ROWS[i].no_power || !ROWS[i].set) return false;
#ifdef LS_BOARD_MIX_CC_CS
    if (ROWS[i].set == open_mix) return false;
#endif
    const radio_state_t st = ROWS[i].read();
    return st == RS_ON || st == RS_BUSY || st == RS_STARTING;
}
static bool any_running(void)
{
    for (int i = 0; i < N_ROWS; i++) if (can_quiet(i)) return true;
    return false;
}
#if LS_HAS_C6
/* The C6 takes one request at a time; these wait their turn. */
static ls_wireless_op_t s_air[2];
static void air_step(void)
{
    for (int i = 0; i < 2; i++)
        if (s_air[i] != LS_WIRELESS_NONE && ls_wireless_request(s_air[i], NULL, NULL)) s_air[i] = LS_WIRELESS_NONE;
}
#else
static void air_step(void) { }
#endif
static void row_power(int i, bool on)
{
#if LS_HAS_C6
    if (ROWS[i].read == ble_read) { s_air[0] = on ? LS_WIRELESS_BT_START : LS_WIRELESS_BT_STOP; return; }
    if (ROWS[i].read == wifi_read) { s_air[1] = on ? LS_WIRELESS_SAVED : LS_WIRELESS_LEAVE; return; }
#endif
    if ((ROWS[i].read() == RS_OFF) == on) ROWS[i].set(on);
}
static void quiet_press(void)
{
    s_error = NULL;
    if (any_running()) {
        uint16_t was = 0;
        for (int i = 0; i < N_ROWS; i++) if (can_quiet(i)) { was |= (uint16_t)(1u << i); row_power(i, false); }
        s_quiet = was;
    } else if (s_quiet) {
        for (int i = 0; i < N_ROWS; i++) if (s_quiet >> i & 1) row_power(i, true);
        s_quiet = 0;
    }
}

static void enter(void)
{
    s_error = NULL; s_page_first = 0; s_sel = 0;
#if LS_HAS_C6
    ls_wireless_observe(true);
#endif
}
static void leave(void)
{
#if LS_HAS_C6
    ls_wireless_observe(false);
#endif
}

static bool key(ls_tk_t k, char ch)
{
    (void)ch;
#if LS_TUI_HAS_COMPACT
    if (ls_df_on(&DESK) && ls_df_key(k, ch)) return true;
#endif
    if (k == LS_TK_CHAR && (ch == LS_OPT_KEY || ch == 'O')) {
        options_open(); return true;
    }
    if (k == LS_TK_CHAR && (ch == 'a' || ch == 'A')) { quiet_press(); return true; }
    switch (k) {
    case LS_TK_UP: case LS_TK_DOWN: case LS_TK_TAB: {
        if (ls_tui_compact()) for (int i = 0; i < N_ROWS; i++) s_order[i] = (uint8_t)i;
        else sort_rows();
        int at = s_sel < N_ROWS ? place_of(s_sel) : N_ROWS;
        if (k == LS_TK_TAB) at = (at + 1) % (N_ROWS + 1);
        else if (k == LS_TK_UP) at -= at > 0;
        else at += at < N_ROWS;
        s_sel = at < N_ROWS ? s_order[at] : N_ROWS;
        return true;
    }
    case LS_TK_ENTER:
        if (s_sel == N_ROWS) options_open();
        else toggle(s_sel);
        return true;
    default: return false;
    }
}

static bool touch(int col, int row)
{
#if LS_TUI_HAS_COMPACT
    if (ls_df_on(&DESK) && ls_df_touch(col, row)) return true;
#endif
    if (col >= s_options_hit.x && col < s_options_hit.x + s_options_hit.w &&
        row >= s_options_hit.y && row < s_options_hit.y + s_options_hit.h) {
        /* < PREV and NEXT > join the bar when there are pages (draw). */
        const bool paged = s_page_prev.w > 0;
        const int b = ls_tui_compact() ? 2 : ls_btn_hit_slot(col, row, LS_BTN_SLOT_SCREEN) + !paged;
        if (b == 0) s_sel = s_order[s_page_first >= s_page_size ? s_page_first - s_page_size : 0];
        else if (b == 3) { if (s_page_first + s_page_size < N_ROWS) s_sel = s_order[s_page_first + s_page_size]; }
        else if (b == 1 && (paged || !ls_tui_compact())) quiet_press();
        else if (b == 2) options_open();
        return true;
    }
    if (ls_tui_compact()) {
        /* The desk list: the toolbar key or the action column acts, the row selects. */
        if (tui_rect_contains(s_tool_act, col, row) && s_tool_act.w > 0 && s_sel < N_ROWS) {
            toggle(s_sel);
            return true;
        }
        if (tui_rect_contains(s_page_prev, col, row) && s_page_prev.w > 0) {
            s_sel = s_page_first >= s_page_size ? s_page_first - s_page_size : 0;
            return true;
        }
        if (tui_rect_contains(s_page_next, col, row) && s_page_next.w > 0) {
            if (s_page_first + s_page_size < N_ROWS) s_sel = s_page_first + s_page_size;
            return true;
        }
        for (int i = 0; i < s_hit_n && i < N_ROWS; i++) {
            if (tui_rect_contains(s_hit[i], col, row)) { s_sel = s_hit_row[i]; toggle(s_sel); return true; }
            if (tui_rect_contains(s_row_hit[i], col, row)) { s_sel = s_hit_row[i]; return true; }
        }
        return true;
    }
    for (int i = 0; i < s_hit_n; i++) {
        if (!tui_rect_contains(s_row_hit[i], col, row)) continue;
        s_sel = s_hit_row[i];
        if (tui_rect_contains(s_hit[i], col, row)) toggle(s_sel);
        return true;
    }
    /* A miss is a miss. */

    return true;
}

/* Sideways is the next page of radios. */
static bool swipe(int dx, int dy, int col, int row)
{
    (void)dy; (void)col; (void)row;
    if (!dx || s_page_size >= N_ROWS) return false;
    const int to = s_page_first + (dx < 0 ? s_page_size : -s_page_size);
    if (to < N_ROWS) s_sel = to < 0 ? 0 : to;
    return true;
}

const ls_tui_screen_t ls_scr_radios = {
    .swipe = swipe,
    .name = "RADIOS",
    .hint = "TAP or ENTER acts  UP/DOWN pick  O options",
    .enter = enter,
    .leave = leave,
    .draw = draw,
    .key = key,
    .touch = touch,
};
