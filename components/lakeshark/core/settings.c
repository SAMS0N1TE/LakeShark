#include "settings.h"
#include "settings_schema.h"
#include "home_widget_pref.h"
#include "location_pref.h"
#include "ls_map_view.h"
#include "radio_choice.h"
#include "esp_log.h"
#include "nvs_flash.h"
#include "nvs.h"
#include <stdio.h>
#include <ctype.h>
#include <string.h>

#include "p25_controls.h"
#include "p25_demod_pref_cache.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"

/* For the auto-dim default below, which is a board capability. */
#include "ls_board.h"
#include "ls_nvs_safe.h"
#include "ls_flash_task.h"
#include "ls_tx_unlock.h"
#include "esp_attr.h"
#include "lr_wf_session.h"

static const char  *TAG      = "settings";
static const char  *NS       = "sdr-tool";
static nvs_handle_t s_nvs    = 0;
static bool         s_nvs_ok = false;
static bool         s_home_write_ready = false;
/* Read every UI frame and by the console (whose stack may be in TCM).
 * Load on the cache-safe boot task; never issue flash reads in that path. */
static bool         s_auto_rotate = true;
/* Radios that come up at boot. BLE scans continuously once started and is
   the one that costs power with nothing attached, so it is separately
   switchable from the Wi-Fi that shares the same co-processor. */
static bool         s_ble_at_boot = true;
static bool         s_wifi_at_boot = true;
static bool         s_keyboard_light = true;
/* Settings > DEVICE > Check for updates: Daily (true) or Off. Read by the update
   scheduler's timer, so it is RAM only; loaded once in settings_init. */
static bool         s_update_check = true;
/* Settings > GPS and Settings > Auto data (ls_location, ls_packs): both on
   until switched off. RAM copies, loaded once in settings_init. */
static bool         s_gps_on = true, s_auto_data = true;
/* Settings > DEVICE > Language, loaded once in settings_init. */
static int          s_ui_lang;
/* Settings > SYSTEM > Time zone and Clock (ls_tz.h), loaded once. */
static int          s_tz_zone;
static bool         s_clock_24h;
/* Accepted choices must be visible before the delayed write reaches NVS. */
static int s_boot_sound = LS_BOARD_BOOT_SOUND_DEFAULT;
static int s_notification_sound = SETTINGS_NOTIFY_ALERT;
static int s_desk_theme = -1;
static uint32_t s_desk_wallpaper;
static uint32_t s_desk_words[SETTINGS_DESK_WORDS];
static uint32_t s_freqs_view;
static bool s_alert_ring = true, s_alert_vibe = true;
static bool s_audio_muted;
static uint32_t s_fm_step;
static uint32_t s_fm_mode = UINT32_MAX;
static uint32_t s_p25_step;
static uint32_t s_drone_watch = SETTINGS_DRONE_WATCH_DEFAULT;
static uint32_t s_wf_display = UINT32_MAX;
EXT_RAM_BSS_ATTR static uint64_t s_wf_view[SETTINGS_WF_VIEWS];
static uint32_t s_map_layers;
static uint64_t s_map_view;
static bool s_map_layers_valid;
static uint32_t s_fm_hf;
static bool s_fm_hf_valid;
static bool         s_lr_tcxo = true, s_lr_dcdc;
static unsigned     s_lr_iq;   /* "lr_iq" bits: 1 WIDE I/Q, 2 span view, 4 ON-CHIP off, 8 old 16 MHz bus */
/* "lr_spi_div": the I/Q bus clock as a divider of 80 MHz (3 = 26.67 MHz ..
   10 = 8 MHz); 0 = never saved, the driver's default. */
static uint8_t      s_lr_spi_div;
static int32_t      s_lr_fcorr_ppb;
static uint64_t     s_lr_port_a, s_lr_port_b;
static bool         s_lr_port_have;
static uint64_t s_location;
static uint64_t s_last_fix;   /* COMPASS declination without a live fix */
static portMUX_TYPE s_location_lock = portMUX_INITIALIZER_UNLOCKED;
/* The radio each job runs on, four bits a job, 0xF for none. Read by the
   receive tasks, some with PSRAM stacks, so it is loaded once at boot and
   every read after that is this word. */
static uint64_t s_radio_choice = LS_RSEL_PACKED_NONE;
/* radio_frontend.h's two words; 0 is every default. */
static uint32_t s_rffe;
static uint64_t s_rtl_ppm;
static portMUX_TYPE s_radio_choice_lock = portMUX_INITIALIZER_UNLOCKED;

/* One versioned u64 keeps the full start choice atomic in NVS. */
#define PAGERS_DEFAULT (929612500ULL | (6ULL << 34) | (1ULL << 48))
static uint64_t s_pagers = PAGERS_DEFAULT;
static portMUX_TYPE s_pagers_lock = portMUX_INITIALIZER_UNLOCKED;

#define SET_Q_DEPTH     16
#define SET_PENDING_MAX 16
#define SET_QUIET_MS    300
/* 4096 with 3172 unused - about 924 B in use. */
#define SET_STACK_WORDS (2560 / sizeof(StackType_t))

typedef enum { SV_U8, SV_I8, SV_U32, SV_I32, SV_U64 } sv_type_t;

typedef struct {
    char      key[NVS_KEY_NAME_MAX_SIZE];
    sv_type_t type;
    union { uint8_t u8; int8_t i8; uint32_t u32; int32_t i32; uint64_t u64; } v;
} set_write_t;

static QueueHandle_t   s_wq = NULL;
static StaticQueue_t   s_wq_ctrl;
static uint8_t         s_wq_store[SET_Q_DEPTH * sizeof(set_write_t)];
static StackType_t s_worker_stack[SET_STACK_WORDS] __attribute__((aligned(16)));
static StaticTask_t s_worker_tcb;
static uint32_t        s_writes_done = 0, s_writes_dropped = 0, s_commits = 0;

static esp_err_t nvs_apply(const set_write_t *w)
{
    switch (w->type) {
    case SV_U8:  return nvs_set_u8 (s_nvs, w->key, w->v.u8);
    case SV_I8:  return nvs_set_i8 (s_nvs, w->key, w->v.i8);
    case SV_U32: return nvs_set_u32(s_nvs, w->key, w->v.u32);
    case SV_I32: return nvs_set_i32(s_nvs, w->key, w->v.i32);
    case SV_U64: return nvs_set_u64(s_nvs, w->key, w->v.u64);
    }
    return ESP_ERR_INVALID_ARG;
}

static void set_worker(void *arg)
{
    (void)arg;
    set_write_t pending[SET_PENDING_MAX];
    int n_pending = 0;
    set_write_t w;

    for (;;) {

        if (xQueueReceive(s_wq, &w, portMAX_DELAY) != pdTRUE) continue;

        n_pending = 0;
        pending[n_pending++] = w;

        while (xQueueReceive(s_wq, &w, pdMS_TO_TICKS(SET_QUIET_MS)) == pdTRUE) {
            int found = -1;
            for (int i = 0; i < n_pending; i++) {
                if (!strcmp(pending[i].key, w.key)) { found = i; break; }
            }
            if (found >= 0) {
                pending[found] = w;
            } else if (n_pending < SET_PENDING_MAX) {
                pending[n_pending++] = w;
            } else {

                esp_err_t err = ESP_OK;
                for (int i = 0; i < n_pending; i++) {
                    esp_err_t one = nvs_apply(&pending[i]);
                    if (err == ESP_OK && one != ESP_OK) err = one;
                }
                if (err == ESP_OK) err = nvs_commit(s_nvs);
                if (err != ESP_OK) ESP_LOGW(TAG, "settings write failed: %d", err);
                s_writes_done += n_pending;
                s_commits++;
                n_pending = 0;
                pending[n_pending++] = w;
            }
        }

        esp_err_t err = ESP_OK;
        for (int i = 0; i < n_pending; i++) {
            esp_err_t one = nvs_apply(&pending[i]);
            if (err == ESP_OK && one != ESP_OK) err = one;
        }
        if (err == ESP_OK) err = nvs_commit(s_nvs);
        if (err != ESP_OK) ESP_LOGW(TAG, "settings write failed: %d", err);
        s_writes_done += n_pending;
        s_commits++;
    }
}

/* Every flash read, like every write, must run on a DRAM stack: callers
 * here include PSRAM-stack tasks (scan, REC, ADS-B, audio) and TCM-stack ones
 * (console). On a DRAM stack this is the plain call; elsewhere it is handed to
 * the ls_nvs worker, and a failed hand-off returns an error (getters then give
 * their default) instead of asserting with the cache off. */
typedef enum { SG_U8, SG_I8, SG_U32, SG_I32, SG_U64 } sg_type_t;
typedef struct { sg_type_t t; const char *key; void *out; } sget_job_t;

static esp_err_t sget_job(void *ctx)
{
    sget_job_t *j = (sget_job_t *)ctx;
    switch (j->t) {
    case SG_U8:  return nvs_get_u8 (s_nvs, j->key, (uint8_t  *)j->out);
    case SG_I8:  return nvs_get_i8 (s_nvs, j->key, (int8_t   *)j->out);
    case SG_U32: return nvs_get_u32(s_nvs, j->key, (uint32_t *)j->out);
    case SG_I32: return nvs_get_i32(s_nvs, j->key, (int32_t  *)j->out);
    case SG_U64: return nvs_get_u64(s_nvs, j->key, (uint64_t *)j->out);
    }
    return ESP_ERR_INVALID_ARG;
}

static esp_err_t sget(sg_type_t t, const char *key, void *out)
{
    sget_job_t j = { t, key, out };
    return ls_nvs_run(sget_job, &j, 0);
}

#define nvs_get_u8(h, k, p)  sget(SG_U8,  (k), (p))
#define nvs_get_i8(h, k, p)  sget(SG_I8,  (k), (p))
#define nvs_get_u32(h, k, p) sget(SG_U32, (k), (p))
#define nvs_get_i32(h, k, p) sget(SG_I32, (k), (p))
#define nvs_get_u64(h, k, p) sget(SG_U64, (k), (p))

static esp_err_t write_now_job(void *ctx)
{
    esp_err_t err = nvs_apply((const set_write_t *)ctx);
    return err == ESP_OK ? nvs_commit(s_nvs) : err;
}

static volatile bool s_hold;
static volatile uint32_t s_hold_dropped;
void settings_hold_set(bool on) { s_hold = on; }
bool settings_held(void) { return s_hold; }
uint32_t settings_hold_dropped(void) { return s_hold_dropped; }

static bool set_put(const char *key, sv_type_t type, uint64_t raw)
{
    if (!s_nvs_ok || !key || !*key) return false;
    if (s_hold) { s_hold_dropped++; return true; }

    set_write_t w;
    memset(&w, 0, sizeof(w));
    strlcpy(w.key, key, sizeof(w.key));
    w.type = type;
    switch (type) {
    case SV_U8:  w.v.u8  = (uint8_t)raw;  break;
    case SV_I8:  w.v.i8  = (int8_t)raw;   break;
    case SV_U32: w.v.u32 = raw;           break;
    case SV_I32: w.v.i32 = (int32_t)raw;  break;
    case SV_U64: w.v.u64 = raw;            break;
    }

    if (!s_wq) {
        esp_err_t err = ls_nvs_run(write_now_job, &w, 0);
        if (err != ESP_OK) ESP_LOGW(TAG, "settings write failed: %d", err);
        return err == ESP_OK;
    }

    if (xQueueSend(s_wq, &w, 0) != pdTRUE) {
        s_writes_dropped++;
        ESP_LOGW(TAG, "settings queue full; '%s' not saved", key);
        return false;
    }
    return true;
}

static inline bool sput_u8 (const char *k, uint8_t v)  { return set_put(k, SV_U8,  v); }
static inline bool sput_u32(const char *k, uint32_t v) { return set_put(k, SV_U32, v); }
static inline bool sput_i32(const char *k, int32_t v)  { return set_put(k, SV_I32, (uint32_t)v); }
static inline bool sput_u64(const char *k, uint64_t v) { return set_put(k, SV_U64, v); }

void settings_write_stats(uint32_t *done, uint32_t *dropped, uint32_t *commits)
{
    if (done)     *done     = s_writes_done;
    if (dropped)  *dropped  = s_writes_dropped;
    if (commits)  *commits  = s_commits;
}

/**/
/* Erase every key under NS.  Shares its shape with settings_reset_app() but
   applies to the whole namespace, and unlike an nvs_erase_all() the caller
   controls the commit so the version stamp goes down in the same commit as
   the wipe. */
static int erase_all_in_ns(void)
{
    char doomed[64][NVS_KEY_NAME_MAX_SIZE];
    int  n = 0;

    nvs_iterator_t it = NULL;
    esp_err_t err = nvs_entry_find("nvs", NS, NVS_TYPE_ANY, &it);
    while (err == ESP_OK && it && n < (int)(sizeof(doomed) / sizeof(doomed[0]))) {
        nvs_entry_info_t info;
        nvs_entry_info(it, &info);
        memcpy(doomed[n], info.key, sizeof(info.key));
        doomed[n][NVS_KEY_NAME_MAX_SIZE - 1] = 0;
        n++;
        err = nvs_entry_next(&it);
    }
    nvs_release_iterator(it);

    for (int i = 0; i < n; i++) nvs_erase_key(s_nvs, doomed[i]);
    return n;
}

/**/
/* Read the schema version key, classify what it says, ask the pure decider
   what to do, and act - either keep the keys, wipe them, or just stamp the
   current version onto a legacy/fresh flash.  The version stamp always goes
   down so the next boot takes the KEEP path.  Anything other than KEEP logs
   loudly: a silent reset is nearly as bad as silent corruption. */
static void settings_apply_schema(void)
{
    static const char *VER_KEY = "schema_ver";
    uint32_t stored = 0;
    esp_err_t err = nvs_get_u32(s_nvs, VER_KEY, &stored);

    settings_schema_read_status_t status;
    if (err == ESP_OK)                            status = SETTINGS_SCHEMA_READ_OK;
    else if (err == ESP_ERR_NVS_NOT_FOUND)        status = SETTINGS_SCHEMA_READ_MISSING;
    else                                          status = SETTINGS_SCHEMA_READ_UNREADABLE;

    settings_schema_action_t act = settings_schema_decide(
        status, stored, SETTINGS_SCHEMA_VERSION, SETTINGS_SCHEMA_MIN_ADDITIVE);

    switch (act) {
    case SETTINGS_SCHEMA_ACTION_KEEP:
        break;
    case SETTINGS_SCHEMA_ACTION_ADOPT:
        ESP_LOGW(TAG, "no schema version on flash; adopting v%u for existing settings",
                 (unsigned)SETTINGS_SCHEMA_VERSION);
        break;
    case SETTINGS_SCHEMA_ACTION_MIGRATE:
        ESP_LOGW(TAG, "settings schema v%u -> v%u (additive; keys kept)",
                 (unsigned)stored, (unsigned)SETTINGS_SCHEMA_VERSION);
        break;
    case SETTINGS_SCHEMA_ACTION_RESET: {
        int n = erase_all_in_ns();
        ESP_LOGW(TAG, "settings schema v%u %s at v%u; reset '%s' (%d keys erased)",
                 (unsigned)stored,
                 status == SETTINGS_SCHEMA_READ_UNREADABLE ? "unreadable" : "unsupported",
                 (unsigned)SETTINGS_SCHEMA_VERSION, NS, n);
        break;
    }
    }

    if (act != SETTINGS_SCHEMA_ACTION_KEEP) {
        nvs_set_u32(s_nvs, VER_KEY, SETTINGS_SCHEMA_VERSION);
        nvs_commit(s_nvs);
    }
}

static void settings_drop_sam_voice_keys(void);

uint32_t settings_get_drone_watch(void) {return __atomic_load_n(&s_drone_watch,__ATOMIC_ACQUIRE);}
bool settings_set_drone_watch(uint32_t value)
{
    if(!s_wq || !settings_drone_watch_valid(value) || !sput_u32("drone_watch_v1",value))return false;
    __atomic_store_n(&s_drone_watch,value,__ATOMIC_RELEASE);
    return true;
}

uint32_t settings_get_fm_step(void) { return __atomic_load_n(&s_fm_step, __ATOMIC_ACQUIRE); }
void settings_set_fm_step(uint32_t hz)
{
    if (!settings_fm_step_valid(hz)) return;
    __atomic_store_n(&s_fm_step, hz, __ATOMIC_RELEASE);
    (void)sput_u32("fm_step_v1", hz);
}

/* FM sub-mode (LISTEN, POCSAG, ...) across reboots; UINT32_MAX = never saved. */
uint32_t settings_get_fm_mode(void) { return __atomic_load_n(&s_fm_mode, __ATOMIC_ACQUIRE); }
void settings_set_fm_mode(uint32_t mode)
{
    if (__atomic_load_n(&s_fm_mode, __ATOMIC_ACQUIRE) == mode) return;
    __atomic_store_n(&s_fm_mode, mode, __ATOMIC_RELEASE);
    (void)sput_u32("fm_mode_v1", mode);
}

uint32_t settings_get_p25_step(void) { return __atomic_load_n(&s_p25_step, __ATOMIC_ACQUIRE); }
void settings_set_p25_step(uint32_t hz)
{
    if (!settings_p25_step_valid(hz)) return;
    __atomic_store_n(&s_p25_step, hz, __ATOMIC_RELEASE);
    (void)sput_u32("p25_step_v1", hz);
}

#include "rx_gain_settings.inc"

bool settings_init(void)
{
    __atomic_store_n(&s_boot_sound,LS_BOARD_BOOT_SOUND_DEFAULT,__ATOMIC_RELEASE);
    __atomic_store_n(&s_notification_sound,SETTINGS_NOTIFY_ALERT,__ATOMIC_RELEASE);
    __atomic_store_n(&s_alert_ring,true,__ATOMIC_RELEASE);
    __atomic_store_n(&s_alert_vibe,true,__ATOMIC_RELEASE);
    s_audio_muted=false;
    s_map_layers_valid=false;
    s_fm_hf_valid=false;
    s_wf_display=UINT32_MAX;
    s_fm_step=0;
    s_fm_mode=UINT32_MAX;
    s_p25_step=0;
    s_drone_watch=SETTINGS_DRONE_WATCH_DEFAULT;
    s_pagers = PAGERS_DEFAULT;
    s_location = 0;
    s_last_fix = 0;
    __atomic_store_n(&s_auto_rotate,true,__ATOMIC_RELEASE);
    __atomic_store_n(&s_ble_at_boot,true,__ATOMIC_RELEASE);
    __atomic_store_n(&s_wifi_at_boot,true,__ATOMIC_RELEASE);
    __atomic_store_n(&s_update_check,true,__ATOMIC_RELEASE);
    s_gps_on = s_auto_data = true;
    __atomic_store_n(&s_ui_lang,0,__ATOMIC_RELEASE);
    __atomic_store_n(&s_tz_zone,0,__ATOMIC_RELEASE);
    __atomic_store_n(&s_clock_24h,false,__ATOMIC_RELEASE);
    home_widget_pref_init(false, 0);
    s_home_write_ready = false;
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase();
        err = nvs_flash_init();
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "nvs_flash_init failed: %d", err);
        return false;
    }
    if (nvs_open(NS, NVS_READWRITE, &s_nvs) != ESP_OK) {
        ESP_LOGW(TAG, "nvs_open failed");
        return false;
    }
    s_nvs_ok = true;
    load_iq_steps();
#ifdef ESP_PLATFORM
    ls_tx_unlock_runtime = settings_get_tx_unlocked();   /* the host bench keeps the build constant */
#endif
    uint8_t key_light=1;
    nvs_get_u8(s_nvs,"key_light",&key_light);
    s_keyboard_light=key_light!=0;

    /**/  settings_apply_schema();
    settings_drop_sam_voice_keys();
    nvs_get_u32(s_nvs, "wf_display", &s_wf_display);
    for (int i = 0; i < SETTINGS_WF_VIEWS; i++) {
        const char k[] = { 'w', 'f', '_', 'v', (char)('0' + i), 0 };
        s_wf_view[i] = 0;
        nvs_get_u64(s_nvs, k, &s_wf_view[i]);
    }
    nvs_get_u32(s_nvs,"drone_watch_v1",&s_drone_watch);
    if(!settings_drone_watch_valid(s_drone_watch))s_drone_watch=SETTINGS_DRONE_WATCH_DEFAULT;
    nvs_get_u32(s_nvs, "fm_step_v1", &s_fm_step);
    if (!settings_fm_step_valid(s_fm_step)) s_fm_step=0;
    nvs_get_u32(s_nvs, "fm_mode_v1", &s_fm_mode);
    nvs_get_u32(s_nvs, "p25_step_v1", &s_p25_step);
    if (!settings_p25_step_valid(s_p25_step)) s_p25_step=0;
    s_map_layers_valid=nvs_get_u32(s_nvs,"map_layers",&s_map_layers)==ESP_OK;
    if(nvs_get_u64(s_nvs,"map_view_v1",&s_map_view)!=ESP_OK) s_map_view=0;
    s_fm_hf_valid=nvs_get_u32(s_nvs,"fm_hf_v1",&s_fm_hf)==ESP_OK;
    uint8_t lr_tcxo = 1, lr_dcdc = 0;
    if (nvs_get_u8(s_nvs, "lr_tcxo", &lr_tcxo) != ESP_OK || lr_tcxo > 1) lr_tcxo = 1;
    if (nvs_get_u8(s_nvs, "lr_dcdc", &lr_dcdc) != ESP_OK || lr_dcdc > 1) lr_dcdc = 0;
    __atomic_store_n(&s_lr_tcxo, lr_tcxo != 0, __ATOMIC_RELEASE);
    __atomic_store_n(&s_lr_dcdc, lr_dcdc != 0, __ATOMIC_RELEASE);
    uint8_t lr_iq = 0;
    if (nvs_get_u8(s_nvs, "lr_iq", &lr_iq) != ESP_OK) lr_iq = 0;
    __atomic_store_n(&s_lr_iq, lr_iq & 15u, __ATOMIC_RELEASE);
    uint8_t spi_div = 0;
    if (nvs_get_u8(s_nvs, "lr_spi_div", &spi_div) != ESP_OK || spi_div < 3 || spi_div > 10)
        spi_div = (lr_iq & 8u) ? 5 : 0;      /* 3.4.0-rc3 saved 16 MHz as a bit */
    __atomic_store_n(&s_lr_spi_div, spi_div, __ATOMIC_RELEASE);
    if (lr_iq & 1u) lr_wf_set_wide(true, LR_WF_WIDE_DEFAULT_HZ);
    lr_wf_set_wide_chip(!(lr_iq & 4u));
    int32_t lr_fcorr = 0;
    if (nvs_get_i32(s_nvs, "lr_fcorr", &lr_fcorr) != ESP_OK ||
        lr_fcorr > LS_LR_FCORR_MAX_PPB || lr_fcorr < -LS_LR_FCORR_MAX_PPB) lr_fcorr = 0;
    __atomic_store_n(&s_lr_fcorr_ppb, lr_fcorr, __ATOMIC_RELEASE);
    s_lr_port_have = nvs_get_u64(s_nvs, "lr_port", &s_lr_port_a) == ESP_OK &&
                     nvs_get_u64(s_nvs, "lr_rfsw", &s_lr_port_b) == ESP_OK;

    uint8_t auto_rotate = 1;
    if(nvs_get_u8(s_nvs,"autorot",&auto_rotate)==ESP_OK)
        __atomic_store_n(&s_auto_rotate,auto_rotate!=0,__ATOMIC_RELEASE);

    uint8_t ble_boot = 1, wifi_boot = 1;
    if(nvs_get_u8(s_nvs,"bleboot",&ble_boot)==ESP_OK)
        __atomic_store_n(&s_ble_at_boot,ble_boot!=0,__ATOMIC_RELEASE);
    if(nvs_get_u8(s_nvs,"wifiboot",&wifi_boot)==ESP_OK)
        __atomic_store_n(&s_wifi_at_boot,wifi_boot!=0,__ATOMIC_RELEASE);
    uint8_t upd_check = 1;
    if(nvs_get_u8(s_nvs,"upd_check",&upd_check)==ESP_OK)
        __atomic_store_n(&s_update_check,upd_check!=0,__ATOMIC_RELEASE);
    uint8_t svc_flag = 1;
    if(nvs_get_u8(s_nvs,"gps_on",&svc_flag)==ESP_OK) s_gps_on = svc_flag!=0;
    svc_flag = 1;
    if(nvs_get_u8(s_nvs,"auto_data",&svc_flag)==ESP_OK) s_auto_data = svc_flag!=0;
    uint8_t ui_lang = 0;
    if(nvs_get_u8(s_nvs,"ui_lang",&ui_lang)==ESP_OK && settings_ui_lang_valid(ui_lang))
        __atomic_store_n(&s_ui_lang,(int)ui_lang,__ATOMIC_RELEASE);
    uint8_t tz_zone = 0, clock24 = 0;
    if(nvs_get_u8(s_nvs,"tz_zone",&tz_zone)==ESP_OK)
        __atomic_store_n(&s_tz_zone,(int)tz_zone,__ATOMIC_RELEASE);
    if(nvs_get_u8(s_nvs,"clock24",&clock24)==ESP_OK)
        __atomic_store_n(&s_clock_24h,clock24!=0,__ATOMIC_RELEASE);

    uint8_t desk_theme = 0;
    uint32_t desk_wp = 0;
    if (nvs_get_u8(s_nvs, "desk_theme", &desk_theme) == ESP_OK)
        __atomic_store_n(&s_desk_theme, (int)desk_theme, __ATOMIC_RELEASE);
    if (nvs_get_u32(s_nvs, "desk_wp", &desk_wp) == ESP_OK)
        __atomic_store_n(&s_desk_wallpaper, desk_wp, __ATOMIC_RELEASE);
    for (int i = 0; i < SETTINGS_DESK_WORDS; i++) {
        char k[12];
        snprintf(k, sizeof(k), "desk_w%d", i);
        uint32_t v = 0;
        if (nvs_get_u32(s_nvs, k, &v) == ESP_OK) __atomic_store_n(&s_desk_words[i], v, __ATOMIC_RELEASE);
    }
    uint32_t freqs_view = 0;
    if (nvs_get_u32(s_nvs, "freqs_view", &freqs_view) == ESP_OK)
        __atomic_store_n(&s_freqs_view, freqs_view, __ATOMIC_RELEASE);
    uint8_t notification_sound = SETTINGS_NOTIFY_ALERT;
    if (nvs_get_u8(s_nvs, "notify_snd", &notification_sound) == ESP_OK &&
        notification_sound < SETTINGS_NOTIFY_COUNT)
        __atomic_store_n(&s_notification_sound,notification_sound,__ATOMIC_RELEASE);
    uint8_t boot_sound = LS_BOARD_BOOT_SOUND_DEFAULT, alert_ring = 1, alert_vibe = 1;
    if (nvs_get_u8(s_nvs, "boot_snd", &boot_sound) == ESP_OK && boot_sound <= 2)
        __atomic_store_n(&s_boot_sound,boot_sound,__ATOMIC_RELEASE);
    if (nvs_get_u8(s_nvs, "alert_ring", &alert_ring) == ESP_OK)
        __atomic_store_n(&s_alert_ring,alert_ring != 0,__ATOMIC_RELEASE);
    if (nvs_get_u8(s_nvs, "alert_vibe", &alert_vibe) == ESP_OK)
        __atomic_store_n(&s_alert_vibe,alert_vibe != 0,__ATOMIC_RELEASE);

    uint8_t audio_muted=0;
    if(nvs_get_u8(s_nvs,"audio_mute",&audio_muted)==ESP_OK) s_audio_muted=audio_muted==1;

    /* settings_init runs on the cache-safe boot task in both LCD and
     * headless builds.  Load this one byte here, before p25_rx_task starts on
     * its explicit PSRAM stack; all later demod preference reads are RAM-only.
     * Schema handling stays first so a reset cannot seed the cache from a key
     * that settings_apply_schema() just invalidated. */
    uint8_t p25_demod = 0;
    esp_err_t p25_demod_err = nvs_get_u8(s_nvs, "p25_demod", &p25_demod);
    p25_demod_pref_cache_init(p25_demod_err == ESP_OK, p25_demod);

    /* HOME runs on LVGL's potentially external stack. Load its one
     * byte on the cache-safe boot task; subsequent UI reads stay in RAM. */
    uint8_t home_widget = 0;
    esp_err_t home_widget_err = nvs_get_u8(s_nvs, "home_widget", &home_widget);
    home_widget_pref_init(home_widget_err == ESP_OK, home_widget);
    uint64_t location = 0;
    esp_err_t location_err = nvs_get_u64(s_nvs, "location_v1", &location);
    int32_t lat = 0, lon = 0;
    bool legacy = nvs_get_i32(s_nvs, "home_lat", &lat) == ESP_OK &&
                  nvs_get_i32(s_nvs, "home_lon", &lon) == ESP_OK;
    s_location = location_load(location_err != ESP_ERR_NVS_NOT_FOUND,
                               location, legacy, lat, lon);
    uint64_t last_fix = 0;
    esp_err_t last_fix_err = nvs_get_u64(s_nvs, "lastfix_v1", &last_fix);
    s_last_fix = location_load(last_fix_err == ESP_OK, last_fix, false, 0, 0);
    uint64_t pagers = PAGERS_DEFAULT;
    if (nvs_get_u64(s_nvs, "pagers_v1", &pagers) == ESP_OK) {
        settings_pagers_t cfg = { .hz = (uint32_t)pagers,
            .plan = (pagers >> 32) & 3, .dwell = (pagers >> 34) & 63,
            .probe = (int)((pagers >> 40) & 15) - 1, .method = (pagers >> 44) & 3 };
        if ((pagers >> 48) == 1 && cfg.hz >= 150000000 && cfg.hz <= 1100000000 &&
            cfg.plan <= 2 && cfg.dwell >= 2 && cfg.dwell <= 60 &&
            cfg.probe >= -1 && cfg.probe < 8 && cfg.method <= 3)
            s_pagers = pagers;
    }
    uint64_t radio_choice = LS_RSEL_PACKED_NONE;
    if (nvs_get_u64(s_nvs, "rsel_v1", &radio_choice) == ESP_OK) {
        portENTER_CRITICAL(&s_radio_choice_lock);
        s_radio_choice = radio_choice;
        portEXIT_CRITICAL(&s_radio_choice_lock);
    }
    uint32_t rffe = 0;
    if (nvs_get_u32(s_nvs, "rffe_v1", &rffe) == ESP_OK)
        __atomic_store_n(&s_rffe, rffe, __ATOMIC_RELEASE);
    uint64_t rtl_ppm = 0;
    if (nvs_get_u64(s_nvs, "rtlppm_v1", &rtl_ppm) == ESP_OK) {
        portENTER_CRITICAL(&s_radio_choice_lock);
        s_rtl_ppm = rtl_ppm;
        portEXIT_CRITICAL(&s_radio_choice_lock);
    }

    s_wq = xQueueCreateStatic(SET_Q_DEPTH, sizeof(set_write_t),
                              s_wq_store, &s_wq_ctrl);
    if (s_wq) {
        s_home_write_ready = ls_flash_task_create_static(set_worker, "settings_wr",
            sizeof(s_worker_stack), NULL, 2, s_worker_stack, &s_worker_tcb, tskNO_AFFINITY) != NULL;
        if(!s_home_write_ready) {
            s_wq=NULL;
            ESP_LOGW(TAG,"cache-safe settings worker unavailable");
        }
    } else {
        ESP_LOGW(TAG, "write queue alloc failed - writes stay synchronous");
    }
    return true;
}

static void mk_key(char *out, size_t sz, const char *app, const char *field)
{
    char clean[9];
    int ci = 0;
    for (int i = 0; app[i] && ci < 8; i++) {
        char c = (char)tolower((unsigned char)app[i]);
        if (c != '-' && c != ' ' && c != '_') clean[ci++] = c;
    }
    clean[ci] = 0;
    snprintf(out, sz, "%s_%s", clean, field);
}

uint32_t settings_get_freq(const app_t *a)
{
    if (!s_nvs_ok || !a) return a ? a->default_freq : 0;
    char k[16]; mk_key(k, sizeof(k), a->name, "freq");
    uint32_t v = 0;
    if (nvs_get_u32(s_nvs, k, &v) == ESP_OK && v >= 1000000 && v <= 2000000000) return v;
    return a->default_freq;
}
void settings_set_freq(const app_t *a, uint32_t hz)
{
    if (!s_nvs_ok || !a) return;
    char k[16]; mk_key(k, sizeof(k), a->name, "freq");
    sput_u32(k, hz);
}

uint32_t settings_get_freq_mode(const app_t *a, int mode, uint32_t deflt)
{
    if (!s_nvs_ok || !a) return deflt;
    char field[8]; snprintf(field, sizeof(field), "freq%d", mode & 0xF);
    char k[16];     mk_key(k, sizeof(k), a->name, field);
    uint32_t v = 0;
    if (nvs_get_u32(s_nvs, k, &v) == ESP_OK && v >= 1000000 && v <= 2000000000) return v;
    return deflt;
}
void settings_set_freq_mode(const app_t *a, int mode, uint32_t hz)
{
    if (!s_nvs_ok || !a) return;
    char field[8]; snprintf(field, sizeof(field), "freq%d", mode & 0xF);
    char k[16];     mk_key(k, sizeof(k), a->name, field);
    sput_u32(k, hz);
}

int settings_get_p25_demod(void)
{
    return p25_demod_pref_cache_get();
}
void settings_set_p25_demod(int mode_idx)
{
    if (!s_nvs_ok) return;
    uint8_t stored = 0;
    if (!p25_demod_pref_cache_update(mode_idx, &stored)) return;
    sput_u8("p25_demod", stored);
}

bool settings_get_p25_auto_follow(void)
{
    if (!s_nvs_ok) return true;
    uint8_t v = 1;
    if (nvs_get_u8(s_nvs, "p25_follow", &v) != ESP_OK || v > 1) return true;
    return v != 0;
}

bool settings_set_p25_auto_follow(bool enabled)
{
    return sput_u8("p25_follow", enabled ? 1u : 0u);
}

bool settings_get_p25_skip_encrypted(void)
{
    if (!s_nvs_ok) return true;
    uint8_t v = 1;
    if (nvs_get_u8(s_nvs, "p25_skipenc", &v) != ESP_OK || v > 1) return true;
    return v != 0;
}

bool settings_set_p25_skip_encrypted(bool enabled)
{
    return sput_u8("p25_skipenc", enabled ? 1u : 0u);
}

uint8_t settings_get_dmr_bp_key(void)
{
    if (!s_nvs_ok) return 0;
    uint8_t v = 0;
    if (nvs_get_u8(s_nvs, "dmr_bpkey", &v) != ESP_OK) return 0;
    return v;
}

bool settings_set_dmr_bp_key(uint8_t key)
{
    return sput_u8("dmr_bpkey", key);
}

bool settings_get_dmr_voice(void)
{
    uint8_t v = 0;
    return s_nvs_ok && nvs_get_u8(s_nvs, "dmr_voice", &v) == ESP_OK && v == 1;
}

bool settings_set_dmr_voice(bool on)
{
    return sput_u8("dmr_voice", on ? 1u : 0u);
}

bool settings_get_dmr_hear_encrypted(void)
{
    uint8_t v = 0;
    return s_nvs_ok && nvs_get_u8(s_nvs, "dmr_hearenc", &v) == ESP_OK && v == 1;
}

bool settings_set_dmr_hear_encrypted(bool on)
{
    return sput_u8("dmr_hearenc", on ? 1u : 0u);
}

bool settings_get_p25_phase2_follow(void)
{
    if (!s_nvs_ok) return false;
    uint8_t v = 0;
    if (nvs_get_u8(s_nvs, "p25_p2follow", &v) != ESP_OK || v > 1) return false;
    return v != 0;
}

bool settings_set_p25_phase2_follow(bool enabled)
{
    return sput_u8("p25_p2follow", enabled ? 1u : 0u);
}

uint32_t settings_get_p25_encrypted_skip_ms(void)
{
    if (!s_nvs_ok) return P25_CONTROL_ENCRYPTED_SKIP_DEFAULT_MS;
    uint32_t v = P25_CONTROL_ENCRYPTED_SKIP_DEFAULT_MS;
    if (nvs_get_u32(s_nvs, "p25_skipms", &v) != ESP_OK)
        return P25_CONTROL_ENCRYPTED_SKIP_DEFAULT_MS;
    return p25_controls_clamp_encrypted_skip_ms(v);
}

bool settings_set_p25_encrypted_skip_ms(uint32_t ms)
{
    return sput_u32("p25_skipms", p25_controls_clamp_encrypted_skip_ms(ms));
}

/* Time on the voice channel after an over, waiting for the next one. */
uint32_t settings_get_p25_linger_ms(void)
{
    if (!s_nvs_ok) return P25_FOLLOW_LINGER_DEFAULT_MS;
    uint32_t v = P25_FOLLOW_LINGER_DEFAULT_MS;
    if (nvs_get_u32(s_nvs, "p25_linger", &v) != ESP_OK || v > P25_FOLLOW_LINGER_MAX_MS)
        return P25_FOLLOW_LINGER_DEFAULT_MS;
    return v;
}

bool settings_set_p25_linger_ms(uint32_t ms)
{
    return ms <= P25_FOLLOW_LINGER_MAX_MS && sput_u32("p25_linger", ms);
}

void settings_get_p25_cqpsk(p25_cqpsk_config_t *config)
{
    if (!config) return;
    p25_cqpsk_config_defaults(config);
    if (!s_nvs_ok) return;

    uint64_t packed = 0;
    if (nvs_get_u64(s_nvs, "p25_cqloop", &packed) != ESP_OK) return;
    p25_cqpsk_config_t candidate;
    if (!p25_cqpsk_config_unpack(packed, &candidate)) return;
    *config = candidate;
}

bool settings_set_p25_cqpsk(const p25_cqpsk_config_t *config)
{
    uint64_t packed = 0;
    return p25_cqpsk_config_pack(config, &packed) &&
           sput_u64("p25_cqloop", packed);
}

/* Per radio (radio_choice.h): the RTL's key is the one every app always
   had; the HackRF's starts empty, so the app's default applies there. */
int settings_get_gain(const app_t *a)
{
    if (!s_nvs_ok || !a) return a ? a->default_gain : 0;
    char k[16]; mk_key(k, sizeof(k), a->name, ls_rsel_gain_field(a->name));
    int32_t v = 0;
    if (nvs_get_i32(s_nvs, k, &v) == ESP_OK &&
        (settings_gain_valid(a->name, v) ||
         (v >= 0 && v <= 1130 && !strcmp(ls_rsel_gain_field(a->name), "gainh")))) return (int)v;
    return a->default_gain;
}

void settings_set_gain(const app_t *a, int tenths)
{
    if (!s_nvs_ok || !a) return;
    char k[16]; mk_key(k, sizeof(k), a->name, ls_rsel_gain_field(a->name));
    sput_i32(k, (int32_t)tenths);
}

int settings_fav_count(const app_t *a)
{
    int n = 0;
    for (int i = 0; i < MAX_FAVOURITES; i++)
        if (settings_fav_get(a, i) != 0) n++;
    return n;
}
uint32_t settings_fav_get(const app_t *a, int slot)
{
    if (!s_nvs_ok || !a || slot < 0 || slot >= MAX_FAVOURITES) return 0;
    char field[8]; snprintf(field, sizeof(field), "fav%d", slot);
    char k[16]; mk_key(k, sizeof(k), a->name, field);
    uint32_t v = 0;
    nvs_get_u32(s_nvs, k, &v);
    return v;
}
void settings_fav_set(const app_t *a, int slot, uint32_t hz)
{
    if (!s_nvs_ok || !a || slot < 0 || slot >= MAX_FAVOURITES) return;
    char field[8]; snprintf(field, sizeof(field), "fav%d", slot);
    char k[16]; mk_key(k, sizeof(k), a->name, field);
    sput_u32(k, hz);
}
void settings_fav_clear(const app_t *a, int slot) { settings_fav_set(a, slot, 0); }

bool settings_get_home(float *lat, float *lon)
{
    portENTER_CRITICAL(&s_location_lock);
    uint64_t location = s_location;
    portEXIT_CRITICAL(&s_location_lock);
    return location_unpack(location, lat, lon);
}
static bool settings_put_location(uint64_t location)
{
    if (!s_home_write_ready || !sput_u64("location_v1", location)) return false;
    portENTER_CRITICAL(&s_location_lock);
    /* A new home is where MAP opens next: the view it was left at goes. */
    const bool forget = s_location != location && location && s_map_view;
    s_location = location;
    if (forget) s_map_view = 0;
    portEXIT_CRITICAL(&s_location_lock);
    if (forget) (void)sput_u64("map_view_v1", 0);
    return true;
}
bool settings_set_home(float lat, float lon)
{
    uint64_t location;
    return location_pack(lat, lon, &location) && settings_put_location(location);
}
bool settings_clear_home(void) { return settings_put_location(0); }

/* Stored in tenths of a degree; this value means none (NVS keys cannot be
   removed through the deferred write queue). */
#define DF_OFFSET_NONE 0x7FFFFFFFu

bool settings_get_df_offset(int source, int method, float *degrees)
{
    if (!s_nvs_ok || source < 0 || source > 15 || method < 0 || method > 1) return false;
    char k[12]; snprintf(k, sizeof(k), "dfo%d_%d", source, method);
    uint32_t v = DF_OFFSET_NONE;
    if (nvs_get_u32(s_nvs, k, &v) != ESP_OK || v == DF_OFFSET_NONE) return false;
    const float d = (int32_t)v / 10.0f;
    if (!isfinite(d) || d < -180 || d > 180) return false;
    if (degrees) *degrees = d;
    return true;
}

void settings_set_df_offset(int source, int method, float degrees)
{
    if (!s_nvs_ok || source < 0 || source > 15 || method < 0 || method > 1) return;
    char k[12]; snprintf(k, sizeof(k), "dfo%d_%d", source, method);
    const uint32_t v = isfinite(degrees) && degrees >= -180 && degrees <= 180
        ? (uint32_t)(int32_t)lroundf(degrees * 10.0f) : DF_OFFSET_NONE;
    sput_u32(k, v);
}

/* Five u64 keys: bytes 0-35 the pattern, 36 the circles (capped at 255),
   37-39 a tag so a stray key never reads as a pattern. */
bool settings_get_df_pattern(int source, int8_t pattern[36], uint16_t *circles)
{
    if (!s_nvs_ok || !pattern || source < 0 || source > 15) return false;
    uint8_t b[40];
    for (int i = 0; i < 5; i++) {
        char k[12]; snprintf(k, sizeof(k), "dfp%d_%d", source, i);
        uint64_t v;
        if (nvs_get_u64(s_nvs, k, &v) != ESP_OK) return false;
        for (int j = 0; j < 8; j++) b[i * 8 + j] = (uint8_t)(v >> (8 * j));
    }
    if (b[37] != 'P' || b[38] != 'T' || b[39] != 1 || !b[36]) return false;
    memcpy(pattern, b, 36);
    if (circles) *circles = b[36];
    return true;
}

void settings_set_df_pattern(int source, const int8_t pattern[36], uint16_t circles)
{
    if (!s_nvs_ok || source < 0 || source > 15) return;
    uint8_t b[40] = { 0 };
    if (pattern && circles) memcpy(b, pattern, 36);
    b[36] = (uint8_t)(circles > 255 ? 255 : circles);
    b[37] = 'P'; b[38] = 'T'; b[39] = 1;
    for (int i = 0; i < 5; i++) {
        char k[12]; snprintf(k, sizeof(k), "dfp%d_%d", source, i);
        uint64_t v = 0;
        for (int j = 0; j < 8; j++) v |= (uint64_t)b[i * 8 + j] << (8 * j);
        sput_u64(k, v);
    }
}

int settings_get_df_option(int id, int fallback)
{
    if (!s_nvs_ok || id < 0 || id > 31) return fallback;
    char k[8]; snprintf(k, sizeof(k), "dfx%d", id);
    uint8_t v;
    return nvs_get_u8(s_nvs, k, &v) == ESP_OK ? v : fallback;
}

void settings_set_df_option(int id, int value)
{
    if (!s_nvs_ok || id < 0 || id > 31 || value < 0 || value > 255) return;
    char k[8]; snprintf(k, sizeof(k), "dfx%d", id);
    sput_u8(k, (uint8_t)value);
}

#define DF_CHANNELS_MAX 8
int settings_get_df_channels(int slot, uint32_t *hz, int max)
{
    if (!s_nvs_ok || !hz || slot < 0 || slot > 1) return 0;
    char k[8]; snprintf(k, sizeof(k), "dfn%d", slot);
    uint8_t n = 0;
    if (nvs_get_u8(s_nvs, k, &n) != ESP_OK) return 0;
    if (n > DF_CHANNELS_MAX) n = DF_CHANNELS_MAX;
    int got = 0;
    for (int i = 0; i < n && got < max; i++) {
        snprintf(k, sizeof(k), "dfc%d_%d", slot, i);
        uint32_t v;
        if (nvs_get_u32(s_nvs, k, &v) == ESP_OK && v) hz[got++] = v;
    }
    return got;
}

void settings_set_df_channels(int slot, const uint32_t *hz, int n)
{
    if (!s_nvs_ok || !hz || slot < 0 || slot > 1 || n < 0) return;
    if (n > DF_CHANNELS_MAX) n = DF_CHANNELS_MAX;
    char k[8];
    /* Only what changed goes on the write queue, which is short. */
    uint32_t old[DF_CHANNELS_MAX];
    const int had = settings_get_df_channels(slot, old, DF_CHANNELS_MAX);
    for (int i = 0; i < n; i++)
        if (i >= had || old[i] != hz[i]) { snprintf(k, sizeof(k), "dfc%d_%d", slot, i); sput_u32(k, hz[i]); }
    if (had != n) { snprintf(k, sizeof(k), "dfn%d", slot); sput_u8(k, (uint8_t)n); }
}

bool settings_get_last_fix(float *lat, float *lon)
{
    portENTER_CRITICAL(&s_location_lock);
    uint64_t location = s_last_fix;
    portEXIT_CRITICAL(&s_location_lock);
    return location_unpack(location, lat, lon);
}
bool settings_set_last_fix(float lat, float lon)
{
    uint64_t location;
    if (!location_pack(lat, lon, &location) || !s_home_write_ready ||
        !sput_u64("lastfix_v1", location)) return false;
    portENTER_CRITICAL(&s_location_lock);
    s_last_fix = location;
    portEXIT_CRITICAL(&s_location_lock);
    return true;
}

int settings_get_radio_choice(int job)
{
    portENTER_CRITICAL(&s_radio_choice_lock);
    const uint64_t packed = s_radio_choice;
    portEXIT_CRITICAL(&s_radio_choice_lock);
    return ls_rsel_unpack(packed, job);
}

bool settings_set_radio_choice(int job, int radio)
{
    if (job < 0 || job > 15 || radio < -1 || radio > 14) return false;
    portENTER_CRITICAL(&s_radio_choice_lock);
    const uint64_t was = s_radio_choice;
    const uint64_t now = ls_rsel_pack(was, job, radio);
    s_radio_choice = now;
    portEXIT_CRITICAL(&s_radio_choice_lock);
    /* The same choice again is not a write. */
    return now == was || sput_u64("rsel_v1", now);
}

uint32_t settings_get_rffe(void) { return __atomic_load_n(&s_rffe, __ATOMIC_ACQUIRE); }
bool settings_set_rffe(uint32_t packed)
{
    if (__atomic_exchange_n(&s_rffe, packed, __ATOMIC_ACQ_REL) == packed) return true;
    return sput_u32("rffe_v1", packed);
}
uint64_t settings_get_rtl_ppm_table(void)
{
    portENTER_CRITICAL(&s_radio_choice_lock);
    const uint64_t v = s_rtl_ppm;
    portEXIT_CRITICAL(&s_radio_choice_lock);
    return v;
}
bool settings_set_rtl_ppm_table(uint64_t packed)
{
    portENTER_CRITICAL(&s_radio_choice_lock);
    const uint64_t was = s_rtl_ppm;
    s_rtl_ppm = packed;
    portEXIT_CRITICAL(&s_radio_choice_lock);
    return was == packed || sput_u64("rtlppm_v1", packed);
}

int settings_get_brightness(void)
{
    if (!s_nvs_ok) return LS_BOARD_BRIGHTNESS_DEFAULT;
    uint8_t v = 0;
    if (nvs_get_u8(s_nvs, "brightness", &v) != ESP_OK || v < 5 || v > 100) return LS_BOARD_BRIGHTNESS_DEFAULT;
    return (int)v;
}
void settings_set_brightness(int pct)
{
    if (!s_nvs_ok) return;
    if (pct < 5)   pct = 5;
    if (pct > 100) pct = 100;
    sput_u8("brightness", (uint8_t)pct);
}

/* The T-Display dims after 30 s and goes dark a minute later out of the box;
   the other compact boards (the Nano's desk) leave it to the user. */
#if LS_HAS_AUTODIM_DEFAULT
#define AUTODIM_DEFAULT    true
#define AUTODIM_TO_DEFAULT 30
#define SCREEN_OFF_DEFAULT 60
#elif LS_HAS_COMPACT_UI
#define AUTODIM_DEFAULT    false
#define AUTODIM_TO_DEFAULT 120
#define SCREEN_OFF_DEFAULT 0
#else
#define AUTODIM_DEFAULT    true
#define AUTODIM_TO_DEFAULT 120
#define SCREEN_OFF_DEFAULT 0
#endif

bool settings_get_autodim(void)
{
    if (!s_nvs_ok) return AUTODIM_DEFAULT;
    uint8_t v = AUTODIM_DEFAULT ? 1 : 0;
    if (nvs_get_u8(s_nvs, "autodim", &v) != ESP_OK) return AUTODIM_DEFAULT;
    return v != 0;
}
void settings_set_autodim(bool en)
{
    if (!s_nvs_ok) return;
    sput_u8("autodim", en ? 1 : 0);
}
int settings_get_autodim_timeout(void)
{
    if (!s_nvs_ok) return AUTODIM_TO_DEFAULT;
    uint8_t v = 0;
    if (nvs_get_u8(s_nvs, "autodim_to", &v) != ESP_OK || v < 5) return AUTODIM_TO_DEFAULT;
    return (int)v;
}
void settings_set_autodim_timeout(int seconds)
{
    if (!s_nvs_ok) return;
    if (seconds < 5)   seconds = 5;
    if (seconds > 240) seconds = 240;
    sput_u8("autodim_to", (uint8_t)seconds);
}
/* Seconds from dim to dark, 0 never. */
int settings_get_screen_off(void)
{
    if (!s_nvs_ok) return SCREEN_OFF_DEFAULT;
    uint32_t v = 0;
    if (nvs_get_u32(s_nvs, "scr_off", &v) != ESP_OK || v > 600) return SCREEN_OFF_DEFAULT;
    return (int)v;
}
void settings_set_screen_off(int seconds)
{
    if (!s_nvs_ok) return;
    sput_u32("scr_off", (uint32_t)(seconds < 0 ? 0 : seconds > 600 ? 600 : seconds));
}
uint32_t settings_get_saver(void)
{
    uint32_t v = 0;
    if (!s_nvs_ok || nvs_get_u32(s_nvs, "saver", &v) != ESP_OK) return 0;
    return v;
}
void settings_set_saver(uint32_t id_hash)
{
    if (!s_nvs_ok) return;
    sput_u32("saver", id_hash);
}
#define SAVER_AFTER_DEFAULT 300
int settings_get_saver_after(void)
{
    uint32_t v = 0;
    if (!s_nvs_ok || nvs_get_u32(s_nvs, "saver_s", &v) != ESP_OK || v < 15 || v > 3600)
        return SAVER_AFTER_DEFAULT;
    return (int)v;
}
void settings_set_saver_after(int seconds)
{
    if (!s_nvs_ok) return;
    sput_u32("saver_s", (uint32_t)(seconds < 15 ? 15 : seconds > 3600 ? 3600 : seconds));
}
uint32_t settings_get_swipe(void)
{
    uint32_t v = 0;
    if (!s_nvs_ok || nvs_get_u32(s_nvs, "swipe", &v) != ESP_OK) return 0;
    return v;
}
void settings_set_swipe(uint32_t v)
{
    if (!s_nvs_ok) return;
    sput_u32("swipe", v);
}
/* The screen lock: its options, and a salted hash of the PIN - never the
   PIN itself (ls_lock.c). hash 0 is no PIN. */
/* "lk_rec" is the whole record in one NVS entry, which NVS replaces in one
   step: a reset mid-write leaves the old record or the new, never the new
   salt beside the old hash. The three keys 2.23 wrote (lk_cfg, lk_salt,
   lk_hash) are read only while no lk_rec exists, and go once one is written. */
typedef struct { uint32_t ver, cfg, salt, spare; uint64_t hash; } lock_rec_t;
#define LOCK_REC_VER 1

static esp_err_t lock_get_job(void *ctx)
{
    size_t n = sizeof(lock_rec_t);
    const esp_err_t err = nvs_get_blob(s_nvs, "lk_rec", ctx, &n);
    if (err != ESP_OK) return err;
    return n == sizeof(lock_rec_t) && ((const lock_rec_t *)ctx)->ver == LOCK_REC_VER ? ESP_OK
                                                                                     : ESP_ERR_NVS_INVALID_LENGTH;
}
static esp_err_t lock_set_job(void *ctx)
{
    esp_err_t err = nvs_set_blob(s_nvs, "lk_rec", ctx, sizeof(lock_rec_t));
    if (err == ESP_OK) err = nvs_commit(s_nvs);
    if (err != ESP_OK) return err;
    /* Only now are the old keys spare; a failed erase leaves them unread. */
    nvs_erase_key(s_nvs, "lk_cfg");
    nvs_erase_key(s_nvs, "lk_salt");
    nvs_erase_key(s_nvs, "lk_hash");
    (void)nvs_commit(s_nvs);
    return ESP_OK;
}

bool settings_get_lock(uint32_t *cfg, uint32_t *salt, uint64_t *hash)
{
    *cfg = 0; *salt = 0; *hash = 0;
    if (!s_nvs_ok) return false;
    lock_rec_t r;
    memset(&r, 0, sizeof(r));
    const esp_err_t err = ls_nvs_run(lock_get_job, &r, 0);
    if (err == ESP_OK) {
        *cfg = r.cfg; *salt = r.salt; *hash = r.hash;
        return *hash != 0;
    }
    if (err != ESP_ERR_NVS_NOT_FOUND) return false;   /* there is a record and it is not readable: no PIN */
    if (nvs_get_u64(s_nvs, "lk_hash", hash) != ESP_OK) { *hash = 0; return false; }
    if (nvs_get_u32(s_nvs, "lk_salt", salt) != ESP_OK) *salt = 0;
    if (nvs_get_u32(s_nvs, "lk_cfg", cfg) != ESP_OK) *cfg = 0;
    return *hash != 0;
}
bool settings_set_lock(uint32_t cfg, uint32_t salt, uint64_t hash)
{
    if (!s_nvs_ok) return false;
    lock_rec_t r = { LOCK_REC_VER, cfg, salt, 0, hash };
    const esp_err_t err = ls_nvs_run(lock_set_job, &r, 0);
    if (err != ESP_OK) ESP_LOGE(TAG, "lock record not saved: %s", esp_err_to_name(err));
    return err == ESP_OK;
}
uint32_t settings_get_lock_fails(void)
{
    uint32_t n = 0;
    if (!s_nvs_ok || nvs_get_u32(s_nvs, "lk_fail", &n) != ESP_OK) return 0;
    return n > 255 ? 255 : n;
}
bool settings_set_lock_fails(uint32_t n)
{
    if (!s_nvs_ok) return false;
    set_write_t w;
    memset(&w, 0, sizeof(w));
    strlcpy(w.key, "lk_fail", sizeof(w.key));
    w.type = SV_U32;
    w.v.u32 = n;
    return ls_nvs_run(write_now_job, &w, 0) == ESP_OK;
}

/* The power mode and what its WATCH keeps (ls_power.h), as small numbers. */
int settings_get_power_mode(void)
{
    uint8_t v = 0;
    if (!s_nvs_ok || nvs_get_u8(s_nvs, "pwr_mode", &v) != ESP_OK || v > 7) return 0;
    return (int)v;
}
void settings_set_power_mode(int mode) { if (s_nvs_ok && mode >= 0 && mode <= 7) sput_u8("pwr_mode", (uint8_t)mode); }
int settings_get_power_keep(void)
{
    uint8_t v = 0;
    if (!s_nvs_ok || nvs_get_u8(s_nvs, "pwr_keep", &v) != ESP_OK || v > 7) return 0;
    return (int)v;
}
void settings_set_power_keep(int keep) { if (s_nvs_ok && keep >= 0 && keep <= 7) sput_u8("pwr_keep", (uint8_t)keep); }

bool settings_get_audio_mute(void) {return s_audio_muted;}
void settings_set_audio_mute(bool muted) {
    s_audio_muted=muted;
    sput_u8("audio_mute",muted?1:0);
}

int settings_get_volume(void)
{
    if (!s_nvs_ok) return 35;
    uint8_t v = 0;
    if (nvs_get_u8(s_nvs, "volume", &v) != ESP_OK || v > 100) return 35;
    return (int)v;
}
void settings_set_volume(int pct)
{
    if (!s_nvs_ok) return;
    if (pct < 0)   pct = 0;
    if (pct > 100) pct = 100;
    sput_u8("volume", (uint8_t)pct);
}

int settings_get_boot_sound(void)
{
    return __atomic_load_n(&s_boot_sound,__ATOMIC_ACQUIRE);
}
void settings_set_boot_sound(int mode)
{
    if (mode < 0) mode = 0;
    if (mode > 2) mode = 2;
    if (sput_u8("boot_snd", (uint8_t)mode))
        __atomic_store_n(&s_boot_sound,mode,__ATOMIC_RELEASE);
}

/**/
bool settings_get_usb_autoreboot(void)
{
    if (!s_nvs_ok) return false;
    uint8_t v = 0;
    if (nvs_get_u8(s_nvs, "usb_autoreb", &v) != ESP_OK) return false;
    return v != 0;
}
void settings_set_usb_autoreboot(bool en)
{
    if (!s_nvs_ok) return;
    sput_u8("usb_autoreb", en ? 1 : 0);
}

/* Internal until told otherwise. See the header for why that is the
   default and not merely the first option. */
bool settings_get_antenna_external(void)
{
    if (!s_nvs_ok) return false;
    uint8_t v = 0;
    if (nvs_get_u8(s_nvs, "ant_ext", &v) != ESP_OK) return false;
    return v != 0;
}
void settings_set_antenna_external(bool external)
{
    if (!s_nvs_ok) return;
    sput_u8("ant_ext", external ? 1 : 0);
}

bool settings_get_antenna_mmcx_tx(void)
{
    /* Unset is RX+TX: transmit is not moved off the antenna chosen unless
       somebody asked for RX ONLY. A stored 0 from before this default was
       the old default written back, not a choice, so it is read under a new
       key: only RX ONLY picked from now on keeps transmits internal. */
    if (!s_nvs_ok) return true;
    uint8_t v = 1;
    return nvs_get_u8(s_nvs, "ant_tx_use", &v) != ESP_OK || v != 0;
}
void settings_set_antenna_mmcx_tx(bool tx)
{
    if (s_nvs_ok) sput_u8("ant_tx_use", tx ? 1 : 0);
}

bool settings_get_antenna_remember(void)
{
    if (!s_nvs_ok) return false;
    uint8_t v = 0;
    return nvs_get_u8(s_nvs, "ant_remember", &v) == ESP_OK && v != 0;
}
void settings_set_antenna_remember(bool remember)
{
    if (s_nvs_ok) sput_u8("ant_remember", remember ? 1 : 0);
}

/* The same byte before settings_init(), so the route is set before the
   radio or the mesh can transmit. Read-only, internal when unset. */
bool settings_peek_antenna_external(void)
{
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READONLY, &h) != ESP_OK) return false;
    uint8_t v = 0;
    const esp_err_t err = (nvs_get_u8)(h, "ant_ext", &v);
    nvs_close(h);
    return err == ESP_OK && v != 0;
}

int settings_get_p25_lr_gain(void)
{
    if (!s_nvs_ok) return 0;
    uint8_t v = 0;
    if (nvs_get_u8(s_nvs, "p25_lrgain", &v) != ESP_OK || v > 13) return 0;
    return (int)v;
}
bool settings_get_p25_lr_iq(void)
{
    /* Legacy saved FSK selections migrate in memory. IQ is now mandatory. */
    return true;
}

bool settings_set_p25_lr_iq(bool enabled)
{
    /* Compatibility API: reject the retired path without touching flash. */
    return enabled;
}

void settings_set_p25_lr_gain(int step)
{
    if (!s_nvs_ok) return;
    if (step < 0)  step = 0;
    if (step > 13) step = 13;
    sput_u8("p25_lrgain", (uint8_t)step);
}

/* The LR20xx is brought up before settings_init() runs (its DMA buffers are
   reserved ahead of USB), so the getters below would answer from their
   defaults at that boot: a saved xtal clock was ignored, the part tried its
   TCXO, failed and fell back, and the saved frequency correction was not on
   the first frame. Before settings_init() the three values come straight
   from NVS once, on a DRAM stack, the way the port words do. */
typedef struct { uint8_t tcxo, dcdc; int32_t fcorr; } lr_peek_t;
static esp_err_t lr_peek_job(void *ctx)
{
    lr_peek_t *p = (lr_peek_t *)ctx;
    nvs_handle_t h;
    const esp_err_t err = nvs_open(NS, NVS_READONLY, &h);
    if (err != ESP_OK) return err;
    if ((nvs_get_u8)(h, "lr_tcxo", &p->tcxo) != ESP_OK || p->tcxo > 1) p->tcxo = 1;
    if ((nvs_get_u8)(h, "lr_dcdc", &p->dcdc) != ESP_OK || p->dcdc > 1) p->dcdc = 0;
    if ((nvs_get_i32)(h, "lr_fcorr", &p->fcorr) != ESP_OK ||
        p->fcorr > LS_LR_FCORR_MAX_PPB || p->fcorr < -LS_LR_FCORR_MAX_PPB) p->fcorr = 0;
    nvs_close(h);
    return ESP_OK;
}
static void lr_peek_before_init(void)
{
    static bool peeked;
    if (s_nvs_ok || peeked) return;
    peeked = true;
    lr_peek_t p = { 1, 0, 0 };
    if (ls_nvs_run(lr_peek_job, &p, 0) != ESP_OK) return;
    __atomic_store_n(&s_lr_tcxo, p.tcxo != 0, __ATOMIC_RELEASE);
    __atomic_store_n(&s_lr_dcdc, p.dcdc != 0, __ATOMIC_RELEASE);
    __atomic_store_n(&s_lr_fcorr_ppb, p.fcorr, __ATOMIC_RELEASE);
}

bool settings_get_lr_tcxo(void)
{
    lr_peek_before_init();
    return __atomic_load_n(&s_lr_tcxo, __ATOMIC_ACQUIRE);
}
bool settings_set_lr_tcxo(bool tcxo)
{
    if (!sput_u8("lr_tcxo", tcxo ? 1u : 0u)) return false;
    __atomic_store_n(&s_lr_tcxo, tcxo, __ATOMIC_RELEASE);
    return true;
}
bool settings_get_lr_dcdc(void)
{
    lr_peek_before_init();
    return __atomic_load_n(&s_lr_dcdc, __ATOMIC_ACQUIRE);
}
bool settings_set_lr_dcdc(bool dcdc)
{
    if (!sput_u8("lr_dcdc", dcdc ? 1u : 0u)) return false;
    __atomic_store_n(&s_lr_dcdc, dcdc, __ATOMIC_RELEASE);
    return true;
}
/* "lr_iq": bit 0 WIDE I/Q, bit 1 the waterfall's span view, bit 2 ON-CHIP off. */
static bool lr_iq_put(unsigned bit, bool on)
{
    unsigned v = __atomic_load_n(&s_lr_iq, __ATOMIC_ACQUIRE);
    v = on ? v | bit : v & ~bit;
    if (!s_nvs_ok || !sput_u8("lr_iq", (uint8_t)v)) return false;
    __atomic_store_n(&s_lr_iq, v, __ATOMIC_RELEASE);
    return true;
}
bool settings_get_lr_wide(void) { return __atomic_load_n(&s_lr_iq, __ATOMIC_ACQUIRE) & 1u; }
bool settings_set_lr_wide(bool on)
{
    if (!lr_iq_put(1u, on)) return false;
    /* The offset stays where the console left it (lora lrwide <kHz>). */
    lr_wf_wide_status w; lr_wf_wide_get(&w);
    return lr_wf_set_wide(on, w.offset_hz) == ESP_OK;
}
bool settings_get_lr_span(void) { return __atomic_load_n(&s_lr_iq, __ATOMIC_ACQUIRE) & 2u; }
bool settings_set_lr_span(bool on) { return lr_iq_put(2u, on); }
/* Bit 2 set is ON-CHIP off, so a board that never saved it gets the default. */
bool settings_get_lr_chip(void) { return !(__atomic_load_n(&s_lr_iq, __ATOMIC_ACQUIRE) & 4u); }
bool settings_set_lr_chip(bool on)
{
    if (!lr_iq_put(4u, !on)) return false;
    lr_wf_set_wide_chip(on);
    return true;
}
uint32_t settings_get_lr_spi_hz(void)
{
    const uint8_t d = __atomic_load_n(&s_lr_spi_div, __ATOMIC_ACQUIRE);
    return d ? (d == 3 ? 26666666u : d == 6 ? 13333333u : 80000000u / d) : 0;
}
bool settings_set_lr_spi_hz(uint32_t hz)
{
    const uint8_t d = hz ? (uint8_t)((80000000u + hz / 2) / hz) : 0;
    if (hz && (d < 3 || d > 10)) return false;
    if (!s_nvs_ok || !sput_u8("lr_spi_div", d)) return false;
    __atomic_store_n(&s_lr_spi_div, d, __ATOMIC_RELEASE);
    if (__atomic_load_n(&s_lr_iq, __ATOMIC_ACQUIRE) & 8u) (void)lr_iq_put(8u, false);
    return true;
}
int32_t settings_get_lr_fcorr_ppb(void)
{
    lr_peek_before_init();
    return __atomic_load_n(&s_lr_fcorr_ppb, __ATOMIC_ACQUIRE);
}
bool settings_set_lr_fcorr_ppb(int32_t ppb)
{
    if (ppb > LS_LR_FCORR_MAX_PPB || ppb < -LS_LR_FCORR_MAX_PPB) return false;
    if (!sput_i32("lr_fcorr", ppb)) return false;
    __atomic_store_n(&s_lr_fcorr_ppb, ppb, __ATOMIC_RELEASE);
    return true;
}
/* Before settings_init() - the keypad's bring-up asks whether the header
   is the radio's - the two words come straight from NVS, on a DRAM stack. */
typedef struct { uint64_t a, b; } port_peek_t;
static esp_err_t port_peek_job(void *ctx)
{
    port_peek_t *p = (port_peek_t *)ctx;
    nvs_handle_t h;
    esp_err_t err = nvs_open(NS, NVS_READONLY, &h);
    if (err != ESP_OK) return err;
    err = (nvs_get_u64)(h, "lr_port", &p->a);
    if (err == ESP_OK) err = (nvs_get_u64)(h, "lr_rfsw", &p->b);
    nvs_close(h);
    return err;
}

bool settings_get_lora_port(uint64_t *a, uint64_t *b)
{
    if (!s_nvs_ok) {
        port_peek_t p = { 0, 0 };
        if (ls_nvs_run(port_peek_job, &p, 0) != ESP_OK) return false;
        *a = p.a;
        *b = p.b;
        return true;
    }
    if (!s_lr_port_have) return false;
    *a = s_lr_port_a;
    *b = s_lr_port_b;
    return true;
}
/* Written through and committed before this returns, so the console can say
   so when NVS refuses it. The queued path reports success the
   moment the write is queued and only logs a failure afterwards, which left
   a header module's switch table silently unsaved (issue 11). */
static bool sput_u64_now(const char *key, uint64_t v)
{
    if (!s_nvs_ok) return false;
    set_write_t w;
    memset(&w, 0, sizeof(w));
    strlcpy(w.key, key, sizeof(w.key));
    w.type = SV_U64;
    w.v.u64 = v;
    const esp_err_t err = ls_nvs_run(write_now_job, &w, 0);
    if (err != ESP_OK) ESP_LOGE(TAG, "'%s' not saved: %s", key, esp_err_to_name(err));
    return err == ESP_OK;
}

bool settings_set_lora_port(uint64_t a, uint64_t b)
{
    /* the table first: a port word never points at a table not yet written */
    if (!sput_u64_now("lr_rfsw", b) || !sput_u64_now("lr_port", a)) return false;
    /* read both back from flash: a value NVS took but did not keep is
       reported here, not found missing at the next boot */
    port_peek_t back = { 0, 0 };
    if (ls_nvs_run(port_peek_job, &back, 0) != ESP_OK || back.a != a || back.b != b) {
        ESP_LOGE(TAG, "LoRa port written but not read back from NVS");
        return false;
    }
    s_lr_port_a = a;
    s_lr_port_b = b;
    s_lr_port_have = true;
    return true;
}

/* The threshold default. Twelve dB was too close to the noise: thermal
   spread across a sweep is several dB, so nearly every bin eventually
   crossed it, the detection list filled with grass, and it buzzed once per
   bin on the way. Twenty-five leaves the noise well clear and is still far
   below anything worth catching - the reference signal this was built
   against sits about sixty dB over the floor. */
#define SUBGHZ_GATE_DEFAULT 25

int settings_get_subghz_gate_db(void)
{
    if (!s_nvs_ok) return SUBGHZ_GATE_DEFAULT;
    uint8_t v = 0;
    if (nvs_get_u8(s_nvs, "sg_gate", &v) != ESP_OK || !v)
        return SUBGHZ_GATE_DEFAULT;
    return v;
}
void settings_set_subghz_gate_db(int db)
{
    if (!s_nvs_ok || db < 1 || db > 90) return;
    sput_u8("sg_gate", (uint8_t)db);
}
int settings_get_subghz_on_hit(void)
{
    if (!s_nvs_ok) return 1;                       /* buzz */
    uint8_t v = 1;
    if (nvs_get_u8(s_nvs, "sg_onhit", &v) != ESP_OK) return 1;
    return v > 2 ? 1 : v;
}
void settings_set_subghz_on_hit(int mode)
{
    if (!s_nvs_ok || mode < 0 || mode > 2) return;
    sput_u8("sg_onhit", (uint8_t)mode);
}
/* COMPASS: bit 0 simple style, bit 1 magnetic rather than true. */
int settings_get_compass_options(void)
{
    if (!s_nvs_ok) return 0;
    uint8_t v = 0;
    if (nvs_get_u8(s_nvs, "compass_opt", &v) != ESP_OK) return 0;
    return v & 3;
}
void settings_set_compass_options(int options)
{
    if (!s_nvs_ok || options < 0 || options > 3) return;
    sput_u8("compass_opt", (uint8_t)options);
}
#if LS_HAS_LAKE_TV
/* LAKE TV: two words of packed options (scr_tv.c owns the layout) and a
   manual frequency, 0 for the band centre. False when never saved. */
bool settings_get_tv(uint32_t *a, uint32_t *b, uint32_t *freq_hz)
{
    *a = *b = *freq_hz = 0;
    if (!s_nvs_ok) return false;
    const bool ok = nvs_get_u32(s_nvs, "tv_opt_a", a) == ESP_OK && nvs_get_u32(s_nvs, "tv_opt_b", b) == ESP_OK;
    if (nvs_get_u32(s_nvs, "tv_freq", freq_hz) != ESP_OK) *freq_hz = 0;
    return ok;
}
void settings_set_tv(uint32_t a, uint32_t b, uint32_t freq_hz)
{
    if (!s_nvs_ok) return;
    sput_u32("tv_opt_a", a);
    sput_u32("tv_opt_b", b);
    sput_u32("tv_freq", freq_hz);
}
#endif
/* MAP: which overlay layers are shown, as bits; `fallback` when unset. */
uint32_t settings_get_waterfall(uint32_t fallback)
{
    const uint32_t v = __atomic_load_n(&s_wf_display, __ATOMIC_ACQUIRE);
    return v == UINT32_MAX ? fallback : v;
}
void settings_set_waterfall(uint32_t value)
{
    __atomic_store_n(&s_wf_display, value, __ATOMIC_RELEASE);
    (void)sput_u32("wf_display", value);
}
uint64_t settings_get_wf_view(int slot)
{
    return slot >= 0 && slot < SETTINGS_WF_VIEWS ? s_wf_view[slot] : 0;
}
void settings_set_wf_view(int slot, uint64_t value)
{
    if (slot < 0 || slot >= SETTINGS_WF_VIEWS || s_wf_view[slot] == value) return;
    s_wf_view[slot] = value;
    const char k[] = { 'w', 'f', '_', 'v', (char)('0' + slot), 0 };
    (void)sput_u64(k, value);
}
uint32_t settings_get_fm_hf(uint32_t fallback)
{
    return __atomic_load_n(&s_fm_hf_valid,__ATOMIC_ACQUIRE) ?
        __atomic_load_n(&s_fm_hf,__ATOMIC_RELAXED) : fallback;
}
void settings_set_fm_hf(uint32_t packed)
{
    if (__atomic_load_n(&s_fm_hf_valid,__ATOMIC_ACQUIRE) &&
        __atomic_load_n(&s_fm_hf,__ATOMIC_RELAXED) == packed) return;
    __atomic_store_n(&s_fm_hf,packed,__ATOMIC_RELAXED);
    __atomic_store_n(&s_fm_hf_valid,true,__ATOMIC_RELEASE);
    if(s_nvs_ok && s_wq) sput_u32("fm_hf_v1",packed);
}

/* The receiver's per-mode filters and steps, packed by fm_hf_pack_rx(). Read
   on first use; written only when the word changes, through the same quiet
   queue as every other key, so stepping a filter is one write, not one a tap. */
static uint64_t s_fm_rx;
static bool s_fm_rx_loaded, s_fm_rx_valid;
uint64_t settings_get_fm_rx(uint64_t fallback)
{
    if (!__atomic_load_n(&s_fm_rx_loaded, __ATOMIC_ACQUIRE) && s_nvs) {
        uint64_t v = 0;
        if (nvs_get_u64(s_nvs, "fm_rx_v1", &v) == ESP_OK) {
            __atomic_store_n(&s_fm_rx, v, __ATOMIC_RELEASE);
            __atomic_store_n(&s_fm_rx_valid, true, __ATOMIC_RELEASE);
        }
        __atomic_store_n(&s_fm_rx_loaded, true, __ATOMIC_RELEASE);
    }
    return __atomic_load_n(&s_fm_rx_valid, __ATOMIC_ACQUIRE)
        ? __atomic_load_n(&s_fm_rx, __ATOMIC_ACQUIRE) : fallback;
}
void settings_set_fm_rx(uint64_t packed)
{
    (void)settings_get_fm_rx(0);
    if (__atomic_load_n(&s_fm_rx_valid, __ATOMIC_ACQUIRE) &&
        __atomic_load_n(&s_fm_rx, __ATOMIC_ACQUIRE) == packed) return;
    __atomic_store_n(&s_fm_rx, packed, __ATOMIC_RELEASE);
    __atomic_store_n(&s_fm_rx_valid, true, __ATOMIC_RELEASE);
    __atomic_store_n(&s_fm_rx_loaded, true, __ATOMIC_RELEASE);
    if (s_nvs_ok && s_wq) (void)sput_u64("fm_rx_v1", packed);
}

uint64_t settings_get_fm_memory(int slot, int word)
{
    char k[16];
    uint64_t v = 0;
    snprintf(k, sizeof(k), "fm_mem%d_%d", slot, word);
    return s_nvs && nvs_get_u64(s_nvs, k, &v) == ESP_OK ? v : 0;
}
void settings_set_fm_memory(int slot, int word, uint64_t packed)
{
    char k[16];
    snprintf(k, sizeof(k), "fm_mem%d_%d", slot, word);
    (void)sput_u64(k, packed);
}

/* FM broadcast and listening options, packed by fm_bcast.c. */
static uint32_t s_fm_bcast = UINT32_MAX;
static bool s_fm_bcast_loaded;
uint32_t settings_get_fm_bcast(uint32_t fallback)
{
    if (!__atomic_load_n(&s_fm_bcast_loaded, __ATOMIC_ACQUIRE) && s_nvs) {
        uint32_t v = UINT32_MAX;
        if (nvs_get_u32(s_nvs, "fm_bcast_v1", &v) == ESP_OK)
            __atomic_store_n(&s_fm_bcast, v, __ATOMIC_RELEASE);
        __atomic_store_n(&s_fm_bcast_loaded, true, __ATOMIC_RELEASE);
    }
    const uint32_t v = __atomic_load_n(&s_fm_bcast, __ATOMIC_ACQUIRE);
    return v == UINT32_MAX ? fallback : v;
}
void settings_set_fm_bcast(uint32_t value)
{
    if (__atomic_load_n(&s_fm_bcast, __ATOMIC_ACQUIRE) == value) return;
    __atomic_store_n(&s_fm_bcast, value, __ATOMIC_RELEASE);
    __atomic_store_n(&s_fm_bcast_loaded, true, __ATOMIC_RELEASE);
    (void)sput_u32("fm_bcast_v1", value);
}
uint32_t settings_get_map_layers(uint32_t fallback)
{
    return __atomic_load_n(&s_map_layers_valid,__ATOMIC_ACQUIRE) ?
        __atomic_load_n(&s_map_layers,__ATOMIC_RELAXED) : fallback;
}
void settings_set_map_layers(uint32_t layers)
{
    __atomic_store_n(&s_map_layers,layers,__ATOMIC_RELAXED);
    __atomic_store_n(&s_map_layers_valid,true,__ATOMIC_RELEASE);
    if(s_nvs_ok && s_wq) sput_u32("map_layers",layers);
    else if(s_nvs_ok) ESP_LOGW(TAG,"map style persistence queue unavailable");
}
bool settings_get_map_view(double *lat, double *lon, int *zoom)
{
    portENTER_CRITICAL(&s_location_lock);
    const uint64_t v = s_map_view;
    portEXIT_CRITICAL(&s_location_lock);
    return ls_map_view_unpack(v, lat, lon, zoom);
}
void settings_set_map_view(double lat, double lon, int zoom)
{
    const uint64_t v = ls_map_view_pack(lat, lon, zoom);
    if (!v) return;
    portENTER_CRITICAL(&s_location_lock);
    const bool same = s_map_view == v;
    s_map_view = v;
    portEXIT_CRITICAL(&s_location_lock);
    if (!same && s_nvs_ok && s_wq) (void)sput_u64("map_view_v1", v);
}
/* ADS-B: the mini map's FOLLOW mode; -1 when unset. */
int settings_get_adsb_follow(void)
{
    if (!s_nvs_ok) return -1;
    uint8_t v = 0;
    if (nvs_get_u8(s_nvs, "adsb_follow", &v) != ESP_OK || v > 15) return -1;
    return (int)v;
}
void settings_set_adsb_follow(int mode)
{
    if (!s_nvs_ok || mode < 0 || mode > 15) return;
    sput_u8("adsb_follow", (uint8_t)mode);
}
int settings_get_subghz_style(void)
{
    if (!s_nvs_ok) return 2;                       /* bars */
    uint8_t v = 2;
    if (nvs_get_u8(s_nvs, "sg_style", &v) != ESP_OK) return 2;
    return v;
}
void settings_set_subghz_style(int style)
{
    if (!s_nvs_ok || style < 0 || style > 8) return;
    sput_u8("sg_style", (uint8_t)style);
}
bool settings_get_subghz_lr_fsk(void)
{
    uint8_t v = 0;
    if (!s_nvs_ok || nvs_get_u8(s_nvs, "sg_lrfsk", &v) != ESP_OK) return false;
    return v != 0;
}
void settings_set_subghz_lr_fsk(bool fsk)
{
    if (!s_nvs_ok) return;
    sput_u8("sg_lrfsk", fsk ? 1 : 0);
}
bool settings_get_subghz_lr_raw(void)
{
    uint8_t v = 0;
    if (!s_nvs_ok || nvs_get_u8(s_nvs, "sg_lrraw", &v) != ESP_OK) return false;
    return v != 0;
}
void settings_set_subghz_lr_raw(bool raw)
{
    if (!s_nvs_ok) return;
    sput_u8("sg_lrraw", raw ? 1 : 0);
}
/* SUB-GHZ's own expert settings in one word - TX power step, pulse
   inspector, after-a-send, LEARN window, analyzer band - laid out by
   scr_subghz.c. Zero is every default. */
int settings_get_subghz_expert(void)
{
    uint32_t v = 0;
    if (!s_nvs_ok || nvs_get_u32(s_nvs, "sg_expert", &v) != ESP_OK || v > 0xffffu) return 0;
    return (int)v;
}
void settings_set_subghz_expert(int packed)
{
    if (!s_nvs_ok || packed < 0 || packed > 0xffff) return;
    sput_u32("sg_expert", (uint32_t)packed);
}
/* TX limits: off by default, on only when the operator says so. */
bool settings_get_tx_unlocked(void)
{
    uint8_t v = 0;
    if (!s_nvs_ok || nvs_get_u8(s_nvs, "tx_unlock", &v) != ESP_OK) return false;
    return v != 0;
}
void settings_set_tx_unlocked(bool on)
{
#ifdef ESP_PLATFORM
    ls_tx_unlock_runtime = on;
#endif
    if (!s_nvs_ok) return;
    sput_u8("tx_unlock", on ? 1 : 0);
}
int settings_get_subghz_colour(void)
{
    if (!s_nvs_ok) return 0;
    uint8_t v = 0;
    if (nvs_get_u8(s_nvs, "sg_col", &v) != ESP_OK) return 0;
    return v;
}
void settings_set_subghz_colour(int colour)
{
    if (!s_nvs_ok || colour < 0 || colour > 8) return;
    sput_u8("sg_col", (uint8_t)colour);
}
uint32_t settings_get_rec(const char *name, uint32_t deflt)
{
    char key[16];
    if (!s_nvs_ok || !name || snprintf(key, sizeof(key), "rec_%s", name) >= (int)sizeof(key))
        return deflt;
    uint32_t v = deflt;
    return nvs_get_u32(s_nvs, key, &v) == ESP_OK ? v : deflt;
}

uint32_t settings_peek_rec(const char *name, uint32_t deflt)
{
    char key[16];
    nvs_handle_t h;
    if (!name || snprintf(key, sizeof(key), "rec_%s", name) >= (int)sizeof(key)) return deflt;
    if (nvs_open(NS, NVS_READONLY, &h) != ESP_OK) return deflt;
    uint32_t v = deflt;
    if (nvs_get_u32(h, key, &v) != ESP_OK) v = deflt;
    nvs_close(h);
    return v;
}

/* Distance and speed units: WARDRIVE's UNITS choice, the only one the board
   has, kept in RAM so a screen can ask every frame. 0 metric, 1 miles/mph,
   2 not chosen. */
static uint8_t s_units_rec = 0xFF;
uint32_t settings_units_rec(void)
{
    if (s_units_rec == 0xFF) s_units_rec = (uint8_t)settings_get_rec("wd_units", 2);
    return s_units_rec;
}

void settings_set_rec(const char *name, uint32_t value)
{
    char key[16];
    if (!name || snprintf(key, sizeof(key), "rec_%s", name) >= (int)sizeof(key)) return;
    (void)sput_u32(key, value);
    if (!strcmp(name, "wd_units")) s_units_rec = (uint8_t)(value > 2 ? 2 : value);
}

void settings_get_subghz_fsk(uint32_t *bitrate, uint32_t *deviation_hz,
                             uint32_t *sync_word, int *preamble_bits,
                             int *bandwidth_khz)
{
    uint32_t br = 4800, dev = 25000, sync = 0x2DD42DD4u;
    uint32_t pre32 = 32, bw = 59;
    if (s_nvs_ok) {
        (void)nvs_get_u32(s_nvs, "sg_br",   &br);
        (void)nvs_get_u32(s_nvs, "sg_dev",  &dev);
        (void)nvs_get_u32(s_nvs, "sg_sync", &sync);
        /* sg_pre held a uint8_t and the screen offers up to 1024, so
           anything past 255 could never be written back. sg_pre32 is
           the real range; the old key is still read so a preamble set
           before this survives the upgrade. */
        if (nvs_get_u32(s_nvs, "sg_pre32", &pre32) != ESP_OK) {
            uint8_t legacy = 0;
            if (nvs_get_u8(s_nvs, "sg_pre", &legacy) == ESP_OK && legacy)
                pre32 = legacy;
        }
        (void)nvs_get_u32(s_nvs, "sg_bw",   &bw);
    }
    if (bitrate)       *bitrate = br;
    if (deviation_hz)  *deviation_hz = dev;
    if (sync_word)     *sync_word = sync;
    if (preamble_bits) *preamble_bits = pre32 ? (int)pre32 : 32;
    if (bandwidth_khz) *bandwidth_khz = bw ? (int)bw : 59;
}
void settings_set_subghz_fsk(uint32_t bitrate, uint32_t deviation_hz,
                             uint32_t sync_word, int preamble_bits,
                             int bandwidth_khz)
{
    if (!s_nvs_ok) return;
    sput_u32("sg_br", bitrate);
    sput_u32("sg_dev", deviation_hz);
    sput_u32("sg_sync", sync_word);
    /* 1024 is what the screen offers and what rec_watch_fsk_set
       accepts, so that is what has to fit here. */
    if (preamble_bits > 0 && preamble_bits <= 1024)
        sput_u32("sg_pre32", (uint32_t)preamble_bits);
    if (bandwidth_khz > 0 && bandwidth_khz <= 1000)
        sput_u32("sg_bw", (uint32_t)bandwidth_khz);
}

bool settings_get_alert_ring(void)
{
    return __atomic_load_n(&s_alert_ring,__ATOMIC_ACQUIRE);
}
void settings_set_alert_ring(bool en)
{
    if (sput_u8("alert_ring", en ? 1 : 0))
        __atomic_store_n(&s_alert_ring,en,__ATOMIC_RELEASE);
}
bool settings_get_haptics(void)
{
    uint8_t v = 1;
    if (!s_nvs_ok || nvs_get_u8(s_nvs, "haptics", &v) != ESP_OK) return true;
    return v != 0;
}
void settings_set_haptics(bool on)
{
    if (s_nvs_ok) sput_u8("haptics", on ? 1 : 0);
}
bool settings_get_alert_vibe(void)
{
    return __atomic_load_n(&s_alert_vibe,__ATOMIC_ACQUIRE);
}
void settings_set_alert_vibe(bool en)
{
    if (sput_u8("alert_vibe", en ? 1 : 0))
        __atomic_store_n(&s_alert_vibe,en,__ATOMIC_RELEASE);
}

/**/
typedef struct { const char *pfx; size_t plen; int n; } reset_job_t;

static esp_err_t reset_app_job(void *ctx)
{
    reset_job_t *r = (reset_job_t *)ctx;
    char doomed[24][NVS_KEY_NAME_MAX_SIZE];
    int  n = 0;

    nvs_iterator_t it = NULL;
    esp_err_t err = nvs_entry_find("nvs", NS, NVS_TYPE_ANY, &it);
    while (err == ESP_OK && it && n < (int)(sizeof(doomed) / sizeof(doomed[0]))) {
        nvs_entry_info_t info;
        nvs_entry_info(it, &info);
        if (strncmp(info.key, r->pfx, r->plen) == 0) {
            memcpy(doomed[n], info.key, sizeof(info.key));
            doomed[n][NVS_KEY_NAME_MAX_SIZE - 1] = 0;
            n++;
        }
        err = nvs_entry_next(&it);
    }
    nvs_release_iterator(it);

    for (int i = 0; i < n; i++) nvs_erase_key(s_nvs, doomed[i]);
    if (n) nvs_commit(s_nvs);
    r->n = n;
    return ESP_OK;
}

void settings_reset_app(const app_t *a)
{
    if (!s_nvs_ok || !a || !a->name) return;

    char pfx[16];
    mk_key(pfx, sizeof(pfx), a->name, "");
    const size_t plen = strlen(pfx);
    if (plen < 2) return;

    /* Callable from a PSRAM- or TCM-stack UI/console task. */
    reset_job_t job = { pfx, plen, 0 };
    if (ls_nvs_run(reset_app_job, &job, 0) != ESP_OK) {
        ESP_LOGW(TAG, "reset '%s' not done - no cache-safe stack", a->name);
        return;
    }
    const int n = job.n;

    ESP_LOGW(TAG, "reset '%s' to defaults (%d keys erased)", a->name, n);
}

/**/
/* The C6 and its BLE stack come up before settings_init() runs, so the
   ordinary getter would still be reading its default when the decision is
   made. This opens the namespace read-only for the one byte. Defaults to on,
   which is what every unit did before the preference existed. */
static bool peek_on_by_default(const char *key)
{
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READONLY, &h) != ESP_OK) return true;
    uint8_t v = 1;
    const esp_err_t err = (nvs_get_u8)(h, key, &v);
    nvs_close(h);
    return err == ESP_OK ? v != 0 : true;
}

bool settings_peek_ble_at_boot(void)
{
    return peek_on_by_default("bleboot");
}

/* Wi-Fi's autojoin is decided at the same point as BLE, and it was read
   through the ordinary getter: 'radios wifi off' stored the byte, 'radios'
   read it back as off, and every boot still rejoined, because the getter
   was answering from its default half a second before settings_init(). */
bool settings_peek_wifi_at_boot(void)
{
    return peek_on_by_default("wifiboot");
}

/* Settings > GPS Off was stored and shown, but the expander bring-up woke
   the module before settings_init(), so it tracked from every boot. */
bool settings_peek_gps_on(void)
{
    return peek_on_by_default("gps_on");
}

bool settings_get_ble_at_boot(void)
{
    return __atomic_load_n(&s_ble_at_boot,__ATOMIC_ACQUIRE);
}
void settings_set_ble_at_boot(bool enabled)
{
    if (s_nvs_ok && sput_u8("bleboot", enabled ? 1 : 0))
        __atomic_store_n(&s_ble_at_boot,enabled,__ATOMIC_RELEASE);
}
bool settings_get_wifi_at_boot(void)
{
    return __atomic_load_n(&s_wifi_at_boot,__ATOMIC_ACQUIRE);
}
void settings_set_wifi_at_boot(bool enabled)
{
    if (s_nvs_ok && sput_u8("wifiboot", enabled ? 1 : 0))
        __atomic_store_n(&s_wifi_at_boot,enabled,__ATOMIC_RELEASE);
}

bool settings_get_update_check(void)
{
    return __atomic_load_n(&s_update_check,__ATOMIC_ACQUIRE);
}
void settings_set_update_check(bool daily)
{
    if (s_nvs_ok && sput_u8("upd_check", daily ? 1 : 0))
        __atomic_store_n(&s_update_check,daily,__ATOMIC_RELEASE);
}

bool settings_get_gps_on(void) { return s_gps_on; }
void settings_set_gps_on(bool on) { if (s_nvs_ok && sput_u8("gps_on", on)) s_gps_on = on; }
bool settings_get_auto_data(void) { return s_auto_data; }
void settings_set_auto_data(bool on) { if (s_nvs_ok && sput_u8("auto_data", on)) s_auto_data = on; }

/* MUSIC EQ and pre-amp, packed by the player into one word. */
bool settings_get_music_eq(uint64_t *packed)
{
    uint64_t v = 0;
    if (!packed || !s_nvs_ok || nvs_get_u64(s_nvs, "music_eq", &v) != ESP_OK) return false;
    *packed = v;
    return true;
}
bool settings_set_music_eq(uint64_t packed) { return sput_u64("music_eq", packed); }

int settings_get_ui_lang(void)
{
    return __atomic_load_n(&s_ui_lang,__ATOMIC_ACQUIRE);
}
void settings_set_ui_lang(int lang)
{
    if (!settings_ui_lang_valid(lang)) lang = 0;
    if (s_nvs_ok && sput_u8("ui_lang", (uint8_t)lang))
        __atomic_store_n(&s_ui_lang,lang,__ATOMIC_RELEASE);
}

int settings_get_tz_zone(void) { return __atomic_load_n(&s_tz_zone, __ATOMIC_ACQUIRE); }
void settings_set_tz_zone(int zone)
{
    if (zone < 0 || zone > 255) zone = 0;
    if (s_nvs_ok && sput_u8("tz_zone", (uint8_t)zone))
        __atomic_store_n(&s_tz_zone, zone, __ATOMIC_RELEASE);
}
bool settings_get_clock_24h(void) { return __atomic_load_n(&s_clock_24h, __ATOMIC_ACQUIRE); }
void settings_set_clock_24h(bool on)
{
    if (s_nvs_ok && sput_u8("clock24", on ? 1 : 0))
        __atomic_store_n(&s_clock_24h, on, __ATOMIC_RELEASE);
}

bool settings_get_auto_rotate(void)
{
    return __atomic_load_n(&s_auto_rotate,__ATOMIC_ACQUIRE);
}
void settings_set_auto_rotate(bool enabled)
{
    if (s_nvs_ok && sput_u8("autorot", enabled ? 1 : 0))
        __atomic_store_n(&s_auto_rotate,enabled,__ATOMIC_RELEASE);
}

/**/
bool settings_get_nav_autohide(void)
{
    uint8_t value=1;
    if(s_nvs_ok)nvs_get_u8(s_nvs,"nav_auto",&value);
    return value!=0;
}
void settings_set_nav_autohide(bool enabled)
{
    if(s_nvs_ok)sput_u8("nav_auto",enabled?1:0);
}
int settings_get_theme(void)
{
    if (!s_nvs_ok) return 0;
    uint8_t v = 0;
    if (nvs_get_u8(s_nvs, "ui_theme", &v) != ESP_OK) return 0;
    return (int)v;
}

int settings_get_home_widget(void) { return home_widget_pref_get(); }

static bool save_home_widget(int widget)
{
    /* Never fall back to synchronous flash access on the UI stack. */
    return s_home_write_ready && s_wq && sput_u8("home_widget", (uint8_t)widget);
}

bool settings_set_home_widget(int widget)
{
    return home_widget_pref_set(widget, save_home_widget);
}

/**/
void settings_set_theme(int theme)
{
    if (!s_nvs_ok) return;
    if (theme < 0) theme = 0;
    sput_u8("ui_theme", (uint8_t)theme);
}

/* See the header. An absent key reads as off, so a board that has
   never been told comes up on the black it always has. */
bool settings_get_daylight(void)
{
    if (!s_nvs_ok) return false;
    uint8_t v = 0;
    if (nvs_get_u8(s_nvs, "ui_daylight", &v) != ESP_OK) return false;
    return v != 0;
}
bool settings_get_keyboard_dim(void)
{
    if (!s_nvs_ok) return true;
    uint8_t v = 1;
    if (nvs_get_u8(s_nvs, "key_dim", &v) != ESP_OK) return true;
    return v != 0;
}
void settings_set_keyboard_dim(bool on)
{
    if (s_nvs_ok) sput_u8("key_dim", on ? 1 : 0);
}
bool settings_get_keyboard_light(void) { return s_keyboard_light; }
void settings_set_keyboard_light(bool on)
{
    s_keyboard_light=on;
    if(s_nvs_ok) sput_u8("key_light",on?1:0);
}
void settings_set_daylight(bool on)
{
    if (!s_nvs_ok) return;
    sput_u8("ui_daylight", on ? 1 : 0);
}

/**/
int settings_get_scan_zone(void)
{
    if (!s_nvs_ok) return 0;
    int8_t v = 0;
    if (nvs_get_i8(s_nvs, "scan_zone", &v) != ESP_OK) return 0;
    return (int)v;
}

uint8_t settings_get_scan_options(void)
{
    uint8_t value = 0;
    if (!s_nvs_ok || nvs_get_u8(s_nvs, "scan_options", &value) != ESP_OK) return 0;
    return value & 3;
}
bool settings_set_scan_options(uint8_t options) { return sput_u8("scan_options", options & 3); }

/**/
void settings_set_scan_zone(int zone)
{
    if (!s_nvs_ok) return;
    if (zone < -1) zone = -1;
    (void)set_put("scan_zone", SV_I8, (uint64_t)(int64_t)zone);
}

/* One word: hang and priority look in tenths of a second, the open level in
   percent, and a top bit saying it was ever written. */
bool settings_get_scan_tuning(int *hang_ms, int *thresh_pct, int *pri_ms)
{
    uint32_t v = 0;
    if (!s_nvs_ok || nvs_get_u32(s_nvs, "scan_tune", &v) != ESP_OK || !(v >> 31)) return false;
    *hang_ms = (int)(v & 0x1FFu) * 100;
    *thresh_pct = (int)((v >> 9) & 0x7Fu);
    *pri_ms = (int)((v >> 16) & 0x3FFu) * 100;
    return true;
}
void settings_set_scan_tuning(int hang_ms, int thresh_pct, int pri_ms)
{
    if (!s_nvs_ok) return;
    (void)sput_u32("scan_tune", 1u << 31 | ((uint32_t)(hang_ms / 100) & 0x1FFu) |
                   ((uint32_t)thresh_pct & 0x7Fu) << 9 | ((uint32_t)(pri_ms / 100) & 0x3FFu) << 16);
}

/* Speech voice by stable id (speech_voice_t); out-of-range reads as 0. */
int settings_speech_voice_get(void)
{
    if (!s_nvs_ok) return 0;
    uint8_t v = 0;
    if (nvs_get_u8(s_nvs, "speech_voice", &v) != ESP_OK) return 0;
    return (int)v;
}
void settings_speech_voice_set(int v)
{
    if (!s_nvs_ok || v < 0 || v > 255) return;
    sput_u8("speech_voice", (uint8_t)v);
}

/* The id lies in two numbers: settings are written later, by a task of their
   own, and that takes numbers. */
void settings_speech_pack_get(char *id, size_t n)
{
    uint64_t v[2] = { 0, 0 };
    char s[17] = "cockpit";  /* An explicitly saved empty ID still selects a built-in. */
    if (s_nvs_ok && nvs_get_u64(s_nvs, "speech_pk0", &v[0]) == ESP_OK && nvs_get_u64(s_nvs, "speech_pk1", &v[1]) == ESP_OK)
        memcpy(s, v, 16);
    snprintf(id, n, "%s", s);
}
void settings_speech_pack_set(const char *id)
{
    uint64_t v[2] = { 0, 0 };
    if (!s_nvs_ok || strlen(id) > 16) return;
    memcpy(v, id, strlen(id));
    sput_u64("speech_pk0", v[0]);
    sput_u64("speech_pk1", v[1]);
}

/* How speech reads text (speech_clear_set). Never saved reads as the old way. */
uint32_t settings_speech_alerts_get(void)
{
    uint32_t bits = 0;
    return s_nvs_ok && nvs_get_u32(s_nvs, "speech_alerts", &bits) == ESP_OK ? bits : 0;
}
void settings_speech_alerts_set(uint32_t bits)
{
    if (s_nvs_ok) sput_u32("speech_alerts", bits);
}

bool settings_speech_clear_get(void)
{
    uint8_t v = 0;
    return s_nvs_ok && nvs_get_u8(s_nvs, "speech_clear", &v) == ESP_OK && v;
}
void settings_speech_clear_set(bool on)
{
    if (s_nvs_ok) sput_u8("speech_clear", on);
}

/* Callout modes, packed by audio_events.c. False when never saved. */
bool settings_get_callouts(uint32_t *out)
{
    if (!s_nvs_ok || !out) return false;
    return nvs_get_u32(s_nvs, "callouts", out) == ESP_OK;
}
void settings_set_callouts(uint32_t packed)
{
    if (s_nvs_ok) sput_u32("callouts", packed);
}

int settings_hackrf_tx_vga_get(void) {
    int32_t v=47;
    if(s_nvs_ok) nvs_get_i32(s_nvs,"hr_tx_vga",&v);
    return v>=0&&v<=47?v:47;
}
bool settings_hackrf_tx_amp_get(void) {
    int32_t v=1;
    if(s_nvs_ok) nvs_get_i32(s_nvs,"hr_tx_amp",&v);
    return v==1;
}
void settings_hackrf_tx_limits_set(unsigned vga, bool amp) {
    if(s_nvs_ok&&vga<=47) { sput_i32("hr_tx_vga",vga); sput_i32("hr_tx_amp",amp); }
}
int settings_hackrf_ppm_get(void)
{
    if (!s_nvs_ok) return 0;
    int32_t v = 0;
    if (nvs_get_i32(s_nvs, "hackrf_ppm", &v) != ESP_OK || v < -200 || v > 200) return 0;
    return (int)v;
}
void settings_hackrf_ppm_set(int ppm)
{
    if (s_nvs_ok && ppm >= -200 && ppm <= 200) sput_i32("hackrf_ppm", ppm);
}

int settings_speech_volume_get(void)
{
    if (!s_nvs_ok) return 100;
    uint8_t v = 100;
    if (nvs_get_u8(s_nvs, "speech_vol", &v) != ESP_OK || v > 100) return 100;
    return (int)v;
}
void settings_speech_volume_set(int pct)
{
    if (!s_nvs_ok || pct < 0 || pct > 100) return;
    sput_u8("speech_vol", (uint8_t)pct);
}

/* voice_preset, voice_lp and voice_shelf configured the SAM engine. Their
   numbers mean nothing to the formant voice, so they are erased rather than
   read as something else. */
static void settings_drop_sam_voice_keys(void)
{
    static const char *const keys[] = { "voice_preset", "voice_lp", "voice_shelf" };
    bool erased = false;
    for (size_t i = 0; i < sizeof(keys) / sizeof(keys[0]); i++)
        if (nvs_erase_key(s_nvs, keys[i]) == ESP_OK) erased = true;
    if (erased) {
        nvs_commit(s_nvs);
        ESP_LOGI(TAG, "SAM voice settings removed");
    }
}

static int eq_get_i(const char *key, int deflt, int lo, int hi)
{
    if (!s_nvs_ok) return deflt;
    int8_t v = 0;
    if (nvs_get_i8(s_nvs, key, &v) != ESP_OK) return deflt;
    if (v < lo || v > hi) return deflt;
    return (int)v;
}

static void eq_set_i(const char *key, int v, int lo, int hi)
{
    if (!s_nvs_ok) return;
    if (v < lo) v = lo;
    if (v > hi) v = hi;
    set_put(key, SV_I8, (uint32_t)(int32_t)v);
}

int  settings_eq_preset_get(void)      { return eq_get_i("eq_preset", 1,   0,  4);   }
void settings_eq_preset_set(int v)     { eq_set_i("eq_preset", v,   0,  4);          }
int  settings_eq_hp_get(void)          { return eq_get_i("eq_hp",    18,  0,  40);   }
void settings_eq_hp_set(int v)         { eq_set_i("eq_hp",    v,   0,  40);          }
int  settings_eq_bass_get(void)        { return eq_get_i("eq_bass",  6,  -6,  12);   }
void settings_eq_bass_set(int v)       { eq_set_i("eq_bass",  v,  -6,  12);          }
int  settings_eq_treb_get(void)        { return eq_get_i("eq_treb", -2,  -8,   8);   }
void settings_eq_treb_set(int v)       { eq_set_i("eq_treb",  v,  -8,   8);          }
int  settings_eq_punch_get(void)       { return eq_get_i("eq_punch", 30,  0, 100);   }
void settings_eq_punch_set(int v)      { eq_set_i("eq_punch", v,   0, 100);          }
int  settings_eq_loud_get(void)        { return eq_get_i("eq_loud",  1,   0,   3);   }
void settings_eq_loud_set(int v)       { eq_set_i("eq_loud",  v,   0,   3);          }

void settings_get_pagers(settings_pagers_t *out)
{
    if (!out) return;
    portENTER_CRITICAL(&s_pagers_lock);
    const uint64_t v = s_pagers;
    portEXIT_CRITICAL(&s_pagers_lock);
    *out = (settings_pagers_t){ .hz = (uint32_t)v, .plan = (v >> 32) & 3,
        .dwell = (v >> 34) & 63, .probe = (int)((v >> 40) & 15) - 1,
        .method = (v >> 44) & 3 };
}

bool settings_set_pagers(const settings_pagers_t *cfg)
{
    if (!cfg || cfg->hz < 150000000 || cfg->hz > 1100000000 || cfg->plan > 2 ||
        cfg->dwell < 2 || cfg->dwell > 60 || cfg->probe < -1 || cfg->probe >= 8 || cfg->method > 3)
        return false;
    const uint64_t v = cfg->hz | ((uint64_t)cfg->plan << 32) | ((uint64_t)cfg->dwell << 34) |
        ((uint64_t)(cfg->probe + 1) << 40) | ((uint64_t)cfg->method << 44) | (1ULL << 48);
    portENTER_CRITICAL(&s_pagers_lock);
    const bool same = v == s_pagers;
    portEXIT_CRITICAL(&s_pagers_lock);
    if (same) return true;
    if (!sput_u64("pagers_v1", v)) return false;
    portENTER_CRITICAL(&s_pagers_lock);
    s_pagers = v;
    portEXIT_CRITICAL(&s_pagers_lock);
    return true;
}

/* Notification sound names and indices are shared by console and future UI. */
static const char *const notification_names[SETTINGS_NOTIFY_COUNT] = {
    "ALERT", "RADIO KEY", "ROGER", "CHIRP", "OFF"
};
int settings_get_desk_theme(void) { return __atomic_load_n(&s_desk_theme, __ATOMIC_ACQUIRE); }
void settings_set_desk_theme(int theme)
{
    if (theme < 0 || theme > 255 || theme == settings_get_desk_theme()) return;
    __atomic_store_n(&s_desk_theme, theme, __ATOMIC_RELEASE);
    if (s_wq) sput_u8("desk_theme", (uint8_t)theme);
}
uint32_t settings_get_desk_word(int slot)
{
    return slot >= 0 && slot < SETTINGS_DESK_WORDS ? __atomic_load_n(&s_desk_words[slot], __ATOMIC_ACQUIRE) : 0;
}
void settings_set_desk_word(int slot, uint32_t v)
{
    if (slot < 0 || slot >= SETTINGS_DESK_WORDS || settings_get_desk_word(slot) == v) return;
    __atomic_store_n(&s_desk_words[slot], v, __ATOMIC_RELEASE);
    char k[12];
    snprintf(k, sizeof(k), "desk_w%d", slot);
    if (s_wq) sput_u32(k, v);
}
uint32_t settings_get_freqs_view(void) { return __atomic_load_n(&s_freqs_view, __ATOMIC_ACQUIRE); }
void settings_set_freqs_view(uint32_t v)
{
    if (v == settings_get_freqs_view()) return;
    __atomic_store_n(&s_freqs_view, v, __ATOMIC_RELEASE);
    if (s_wq) sput_u32("freqs_view", v);
}
uint32_t settings_get_desk_wallpaper(void) { return __atomic_load_n(&s_desk_wallpaper, __ATOMIC_ACQUIRE); }
void settings_set_desk_wallpaper(uint32_t id)
{
    if (id == settings_get_desk_wallpaper()) return;
    __atomic_store_n(&s_desk_wallpaper, id, __ATOMIC_RELEASE);
    if (s_wq) sput_u32("desk_wp", id);
}

int settings_get_notification_sound(void)
{
    return __atomic_load_n(&s_notification_sound,__ATOMIC_ACQUIRE);
}
bool settings_set_notification_sound(int index)
{
    if (index < 0 || index >= SETTINGS_NOTIFY_COUNT) return false;
    if (index == settings_get_notification_sound()) return true;
    /* Future UI callbacks must never take set_put's synchronous fallback. */
    if (!s_wq) return false;
    if (!sput_u8("notify_snd", (uint8_t)index)) return false;
    __atomic_store_n(&s_notification_sound,index,__ATOMIC_RELEASE);
    return true;
}
const char *const *settings_notification_sound_names(int *count, int *current)
{
    if (count) *count = SETTINGS_NOTIFY_COUNT;
    if (current) *current = settings_get_notification_sound();
    return notification_names;
}
bool settings_cycle_notification_sound(void)
{
    return settings_set_notification_sound((settings_get_notification_sound()+1) % SETTINGS_NOTIFY_COUNT);
}
int settings_notification_sound_from_name(const char *name)
{
    if (!name) return -1;
    for (int i=0; i<SETTINGS_NOTIFY_COUNT; ++i) {
        const char *a=name, *b=notification_names[i];
        while (*a && *b) {
            /* Console token radiokey and display label RADIO KEY share an index. */
            if (*b==' ' && *a!=' ') { ++b; continue; }
            if (toupper((unsigned char)*a)!=*b) break;
            ++a; ++b;
        }
        if (!*a && !*b) return i;
    }
    return -1;
}
