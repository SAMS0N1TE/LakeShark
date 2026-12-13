/* Native SD apps (sdk/include/napp.h, SDK.md): an app is an ELF shared object
 * in /apps on the card, built by sdk/napp.py against the node SDK. Espressif's
 * ELF loader (components/elf_loader) relocates it into PSRAM and resolves its
 * calls against node_napp_syms.c's table, then its napp_main registers a
 * napp_t.
 *
 * Since fw 0.10.0 the node keeps every app on the card in PSRAM:
 *   - the file bytes are read when the app list is read (boot, RELOAD APPS,
 *     `app putb`), always with no radio job running, as every card access;
 *   - an app is relocated and its napp_main run the first time it is opened,
 *     and it stays loaded: opening another app only changes the screen, and
 *     the first one keeps its state, its tick and its radio job.
 * So opening an app reads nothing from the card, and works while a radio job
 * runs (the card shares the radio's SPI bus). `app close [NAME]` unloads one.
 *
 * One radio job at a time still: an app's radio() runs as JOB_APP, and
 * napp_radio_start from another app (or any other job) stops it. */
#include "node.h"
#include "node_apps.h"
#include "node_napp.h"
#include "node_lrrssi.h"
#include "node_sd.h"
#include "node_ui_int.h"
#include "radio.h"
#include "esp_elf.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "esp_rom_sys.h"
#include "nvs.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#define APP_DIR "/sd/apps"
#define ELF_MAX (512 * 1024)
#define SLOTS 16

typedef struct {
    char file[APP_NAME_MAX];   /* /apps/FILE.elf, upper case; "" = free */
    uint8_t *img;              /* the file's bytes, PSRAM */
    size_t len;
    esp_elf_t elf;
    bool loaded;               /* relocated and napp_main run */
    const napp_t *app;         /* its record, once registered */
    napp_advert_fn advert;
    napp_nmea_fn nmea;
    napp_line_fn line;
    uint32_t open_us;          /* the last load, relocate + napp_main */
} slot_t;

static slot_t *S;                 /* PSRAM, SLOTS of them */
static int cur = -1;              /* the app on the screen */
static int ctx = -1;              /* the app being called (under mx) */
static int radio_slot = -1;       /* the app whose radio() is the job */
static TaskHandle_t radio_th;
static SemaphoreHandle_t mx;      /* held around every call into an app (but radio) and around load and unload */
static volatile bool radio_on;
static volatile int advert_in, nmea_in, line_in;
static unsigned next_frame;       /* the app on screen asked for its next frame in this many ms */

/* the app a napp_* call comes from: radio() on the radio task, else the one called */
static int me(void) { return radio_th && xTaskGetCurrentTaskHandle() == radio_th ? radio_slot : ctx; }

int napp_slot(void) { return me(); }
const char *napp_slot_name(int slot) { return S && slot >= 0 && slot < SLOTS ? S[slot].file : "?"; }

/* ------------------------------------------------------------ SDK calls */
uint32_t napp_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000); }
void napp_sleep_ms(uint32_t ms) { vTaskDelay(pdMS_TO_TICKS(ms ? ms : 1)); }
void *napp_alloc(size_t n) { return heap_caps_calloc(1, n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT); }
void *napp_mutex_new(void) { return xSemaphoreCreateMutex(); }
void napp_mutex_take(void *m) { if(m) xSemaphoreTake((SemaphoreHandle_t)m, portMAX_DELAY); }
void napp_mutex_give(void *m) { if(m) xSemaphoreGive((SemaphoreHandle_t)m); }
void napp_mutex_free(void *m) { if(m) vSemaphoreDelete((SemaphoreHandle_t)m); }
bool napp_mutex_take_ms(void *m, unsigned ms) { return m && xSemaphoreTake((SemaphoreHandle_t)m, pdMS_TO_TICKS(ms)) == pdTRUE; }
void napp_delay_us(unsigned us) { esp_rom_delay_us(us); }
uint32_t napp_sub_hz(void) { return CFG.sub_hz; }
void napp_next_frame(unsigned ms) { if(me() == cur && (!next_frame || ms < next_frame)) next_frame = ms ? ms : 1; }
uint8_t *napp_fb(void) { return fb; }
int napp_radio_reset(void)
{
    const lr2021_iq_hal *h = radio_hal_n(0);
    h->lock(h->context);
    const int e = h->reset(h->context);
    h->unlock(h->context);
    lrr_path = -1;
    return e;
}

/* ------------------------------------------------------------ the LR2021's own modems, raw */
/* A clean chip set up for receive at hz on the right input (switch, front
 * end), left in standby: the app then sets its packet type and modem with
 * napp_lr_cmd, as node_mesh.c does for LoRa, BLE, Zigbee and Z-Wave. */
int napp_lr_open(uint32_t hz)
{
    const lr2021_iq_hal *h = radio_hal_n(0);
    h->lock(h->context);
    int e = h->reset(h->context);
    h->unlock(h->context);
    lrr_path = -1;
    if(e) return e;
    lr2021_iq_rx rx = radio_dev_n(0)->rx;
    rx.frequency_hz = hz; rx.route = 0; rx.bandwidth_hz = 125000; rx.gain_step = 0; rx.boost = 4;
    rx.path = LR2021_IQ_PATH_AUTO;
    uint16_t errs = 0;
    e = radio_apply_n(0, &rx, &errs);
    if(e) return e;
    h->lock(h->context);
    e = h->standby(h->context);
    h->unlock(h->context);
    return e;
}
int napp_lr_cmd(uint16_t op, const uint8_t *a, unsigned n)
{
    const lr2021_iq_hal *h = radio_hal_n(0);
    h->lock(h->context);
    const int e = h->write(h->context, op, a, n);
    h->unlock(h->context);
    return e;
}
int napp_lr_get(uint16_t op, uint8_t *out, unsigned n)
{
    const lr2021_iq_hal *h = radio_hal_n(0);
    h->lock(h->context);
    const int e = h->read(h->context, op, out, n);
    h->unlock(h->context);
    return e;
}
int napp_lr_reg(uint32_t addr, uint32_t *v, bool write)
{
    const lr2021_iq_hal *h = radio_hal_n(0);
    h->lock(h->context);
    const int e = write ? h->write32(h->context, addr, *v) : h->read32(h->context, addr, v);
    h->unlock(h->context);
    return e;
}
int napp_lr_fifo(uint8_t *buf, unsigned n)
{
    const lr2021_iq_hal *h = radio_hal_n(0);
    h->lock(h->context);
    const int e = n ? h->read_fifo(h->context, buf, n) : h->clear_fifo(h->context);
    h->unlock(h->context);
    return e;
}
/* the 0x0200 SetRfFrequency word for hz, with the board's crystal correction */
uint32_t napp_lr_hz(uint32_t hz) { return (uint32_t)llround(hz / (1.0 + radio_dev_n(0)->board.freq_ppb * 1e-9)); }
void napp_lr_rxpath(uint8_t out[2]) { const lr2021_iq_dev *d = radio_dev_n(0); out[0] = d->profile.rx_path; out[1] = d->profile.rx_boost; }

/* BLE adverts: the BLE host task calls napp_ble_in for every one, and it goes
 * to every loaded app that asked. unload clears the hook and waits until no
 * call is inside the app. */
void napp_ble_adverts(napp_advert_fn fn) { const int i = me(); if(i >= 0) S[i].advert = fn; }
void napp_ble_in(const uint8_t a[6], uint8_t type, uint8_t pdu, int8_t rssi, const uint8_t *ad, unsigned len)
{
    if(!S) return;
    advert_in++;
    for(int i = 0; i < SLOTS; i++) {
        const napp_advert_fn fn = S[i].advert;
        if(fn) fn(a, type, pdu, rssi, ad, len);
    }
    advert_in--;
}

/* GPS lines: the GPS task calls napp_nmea_line for every checked-out line
 * ("$GPGSV,...*hh"), before the node parses it, and it goes to every loaded
 * app that asked. Same rules as the adverts. */
void napp_nmea(napp_nmea_fn fn) { const int i = me(); if(i >= 0) S[i].nmea = fn; }
void napp_nmea_line(const char *line)
{
    if(!S) return;
    nmea_in++;
    for(int i = 0; i < SLOTS; i++) {
        const napp_nmea_fn fn = S[i].nmea;
        if(fn) fn(line);
    }
    nmea_in--;
}

/* The node's own lines (node_emit), on whatever task emits them, to every
 * loaded app that asked: the same lines the P4 and the console get. An app
 * that starts a node job with napp_node_cmd reads its results here. */
void napp_lines(napp_line_fn fn) { const int i = me(); if(i >= 0) S[i].line = fn; }
void napp_line_out(const char *line)
{
    if(!S) return;
    __atomic_fetch_add(&line_in, 1, __ATOMIC_ACQ_REL);
    for(int i = 0; i < SLOTS; i++) {
        const napp_line_fn fn = S[i].line;
        if(fn) fn(line);
    }
    __atomic_fetch_sub(&line_in, 1, __ATOMIC_ACQ_REL);
}
/* A node command from an app, as if typed (queued; its OK/ER line comes
 * back through napp_lines). Host-only commands (mesh arm, mtx) refuse it. */
int napp_node_cmd(const char *line)
{
    if(!line || !line[0]) return -1;
    node_submit_app(line);
    return 0;
}
int napp_job(void)
{
    int j = (int)job_current();
    if(j == JOB_MESH) j |= V.mesh_preset << 16;
    if(wd_on()) j |= NAPP_JOB_WARDRIVE;
    return j;
}

/* settings: NVS namespace "napp", key the app's file name. NVS writes stall
 * the flash cache: save between radio jobs. */
bool napp_prefs_load(void *p, unsigned n)
{
    nvs_handle_t h;
    size_t got = n;
    const int i = me();
    if(i < 0 || n > 256 || nvs_open("napp", NVS_READONLY, &h) != ESP_OK) return false;
    const bool ok = nvs_get_blob(h, S[i].file, p, &got) == ESP_OK && got == n;
    nvs_close(h);
    return ok;
}
void napp_prefs_save(const void *p, unsigned n)
{
    nvs_handle_t h;
    const int i = me();
    if(i < 0 || n > 256 || nvs_open("napp", NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_blob(h, S[i].file, p, n);
    nvs_commit(h);
    nvs_close(h);
}
bool napp_alert_on(void) { return CFG.dr_alert; }
int napp_rssi_open(uint32_t hz) { return lrr_open(hz); }
int napp_rssi_look(uint32_t hz, int *tenths) { return lrr_look(hz, tenths); }
int napp_rssi_tune(uint32_t hz) { return lrr_tune(hz); }
int napp_rssi_now(int *tenths) { return lrr_now(radio_hal_n(0), tenths); }
/* the command whose status failed since the last open (op << 16 | status),
 * or else GetErrors after that open */
unsigned napp_radio_errors(void) { return lr2021_iq_bad_status ? lr2021_iq_bad_status : lrr_errors; }
void napp_ble_listen(bool on) { link_scan_for(SCAN_APP, on); }
bool napp_gps(double *lat, double *lon)
{
    if(!V.gps_fix) return false;
    if(lat) *lat = V.lat;
    if(lon) *lon = V.lon;
    return true;
}
void napp_gps_info(napp_gps_t *g)
{
    memset(g, 0, sizeof(*g));
    g->fix = V.gps_fix; g->sats = V.gps_sats; g->view = V.gps_view;
    g->hdop = V.gps_hdop; g->lat = V.lat; g->lon = V.lon; g->alt = V.alt; g->kmh = V.gps_kmh; g->course = V.gps_course;
    g->pps = hw_pps_locked(); g->pps_n = hw_pps_count();
    g->metric = !CFG.gps_units;
}

/* days from 1970-01-01 for a civil date (Howard Hinnant's) */
static int32_t days_from_civil(int y, int m, int d)
{
    y -= m <= 2;
    const int era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = (unsigned)(y - era * 400);
    const unsigned doy = (153u * (unsigned)(m + (m > 2 ? -3 : 9)) + 2) / 5 + (unsigned)d - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + (int32_t)doe - 719468;
}
static void civil_from_days(int32_t z, int *y, int *m, int *d)
{
    z += 719468;
    const int era = (z >= 0 ? z : z - 146096) / 146097;
    const unsigned doe = (unsigned)(z - era * 146097);
    const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const unsigned mp = (5 * doy + 2) / 153;
    *d = (int)(doy - (153 * mp + 2) / 5 + 1);
    *m = (int)(mp < 10 ? mp + 3 : mp - 9);
    *y = (int)yoe + era * 400 + (*m <= 2);
}
/* UTC now, to the millisecond: the GPS's last RMC second, counted from the
 * PPS edge that started it when PPS runs (else from when the line came),
 * plus the time since. False: the GPS has given no time yet. */
bool napp_utc(napp_time_t *t)
{
    memset(t, 0, sizeof(*t));
    int y, mo, d, h, mi, se;
    char u[9], dt[11];
    uint64_t at;
    do { at = gps_utc_at_us(); memcpy(u, V.utc, sizeof(u)); memcpy(dt, V.date, sizeof(dt)); } while(at != gps_utc_at_us());
    if(!u[0] || !dt[0] || !at) return false;
    if(sscanf(dt, "%d-%d-%d", &y, &mo, &d) != 3 || sscanf(u, "%d:%d:%d", &h, &mi, &se) != 3 || y < 2020) return false;
    const uint64_t now = (uint64_t)esp_timer_get_time();
    uint64_t base = at;
    const uint64_t pps = hw_pps_us();
    if(hw_pps_locked() && pps <= at && at - pps < 1000000) { base = pps; t->pps = true; }
    const int64_t ms = (int64_t)(now - base) / 1000;
    int64_t sec = (int64_t)days_from_civil(y, mo, d) * 86400 + h * 3600 + mi * 60 + se + ms / 1000;
    t->ms = (uint16_t)(ms % 1000);
    t->age_ms = (uint32_t)((now - at) / 1000);
    t->unix = (uint32_t)sec;
    const int32_t days = (int32_t)(sec / 86400);
    const int32_t sod = (int32_t)(sec % 86400);
    int yy, mm, dd;
    civil_from_days(days, &yy, &mm, &dd);
    t->year = (uint16_t)yy; t->mon = (uint8_t)mm; t->day = (uint8_t)dd;
    t->hour = (uint8_t)(sod / 3600); t->min = (uint8_t)(sod / 60 % 60); t->sec = (uint8_t)(sod % 60);
    t->wday = (uint8_t)((days + 4) % 7);   /* 1970-01-01 was a Thursday */
    return true;
}

void napp_register(const napp_t *a)
{
    if(!a || a->api != NAPP_API) { node_emit("ER app: built for SDK API %u, the node has %u", a ? a->api : 0, NAPP_API); return; }
    if(ctx >= 0) S[ctx].app = a;
}

int napp_radio_start(void)
{
    const int i = me();
    if(i < 0 || !S[i].app || !S[i].app->radio) return -22;
    if(job_current() == JOB_APP && radio_slot != i) {   /* another app's job: it ends first */
        job_stop();
        for(int k = 0; k < 300 && (job_current() != JOB_IDLE || radio_on); k++) vTaskDelay(pdMS_TO_TICKS(10));
    }
    radio_slot = i;
    return job_app();
}
void napp_radio_stop(void) { if(job_current() == JOB_APP && radio_slot == me()) job_stop(); }
bool napp_radio_running(void) { return job_current() == JOB_APP && radio_slot == me(); }

/* the radio task, as JOB_APP */
void napp_run(volatile bool *stop)
{
    radio_th = xTaskGetCurrentTaskHandle();
    xSemaphoreTake(mx, portMAX_DELAY);
    const int i = radio_slot;
    const napp_t *a = i >= 0 && S[i].loaded ? S[i].app : NULL;
    radio_on = a && a->radio;
    xSemaphoreGive(mx);
    /* the app stays loaded while its job runs: unload stops the job first */
    if(radio_on) a->radio(stop);
    lrr_path = -1;
    job_band(false);
    radio_on = false;
}

/* ------------------------------------------------------------ the OLED */
const char *napp_name(void) { return cur >= 0 && S[cur].app ? S[cur].app->name : NULL; }
const char *napp_file(void) { return cur >= 0 ? S[cur].file : ""; }
bool napp_is_open(const char *file)
{
    for(int i = 0; S && i < SLOTS; i++) if(S[i].loaded && !strcasecmp(S[i].file, file)) return true;
    return false;
}
bool napp_radio_of(const char *file) { return job_current() == JOB_APP && radio_slot >= 0 && !strcasecmp(S[radio_slot].file, file); }
const char *napp_radio_name(void) { return job_current() == JOB_APP && radio_slot >= 0 && S[radio_slot].app ? S[radio_slot].app->name : NULL; }
/* the next frame the app on screen asked for, 0: none (once a frame) */
unsigned napp_frame_ms(void) { const unsigned n = next_frame; next_frame = 0; return n; }
void napp_draw(uint32_t now)
{
    if(!xSemaphoreTake(mx, pdMS_TO_TICKS(50))) return;
    if(cur >= 0 && S[cur].app && S[cur].app->draw) { ctx = cur; S[cur].app->draw(now); ctx = -1; }
    else { clear(); header("SD APP", NULL); empty_note("no app open", "APPS: PICK A .ELF APP"); }
    xSemaphoreGive(mx);
}
bool napp_key(int key, uint32_t now)
{
    bool used = false;
    if(!xSemaphoreTake(mx, pdMS_TO_TICKS(50))) return false;
    if(cur >= 0 && S[cur].app && S[cur].app->key) { ctx = cur; used = S[cur].app->key(key, now); ctx = -1; }
    xSemaphoreGive(mx);
    return used;
}
/* every loaded app's tick, whatever is on the screen */
void napp_tick(uint32_t now)
{
    if(!S || !xSemaphoreTake(mx, 0)) return;
    for(int i = 0; i < SLOTS; i++)
        if(S[i].loaded && S[i].app && S[i].app->tick) { ctx = i; S[i].app->tick(now); }
    ctx = -1;
    xSemaphoreGive(mx);
}

/* ------------------------------------------------------------ load */
static int slot_of(const char *file)
{
    for(int i = 0; S && i < SLOTS; i++) if(S[i].file[0] && !strcasecmp(S[i].file, file)) return i;
    return -1;
}

static void unload(int i)
{
    if(i < 0 || !S[i].loaded) return;
    if(job_current() == JOB_APP && radio_slot == i) {
        job_stop();
        for(int k = 0; k < 300 && (job_current() == JOB_APP || radio_on); k++) vTaskDelay(pdMS_TO_TICKS(10));
    }
    xSemaphoreTake(mx, portMAX_DELAY);
    if(S[i].app && S[i].app->close) { ctx = i; S[i].app->close(); ctx = -1; }
    S[i].app = NULL;
    S[i].advert = NULL;
    S[i].nmea = NULL;
    S[i].line = NULL;
    for(int k = 0; k < 100 && (advert_in || nmea_in || line_in); k++) vTaskDelay(1);
    napp_hw_release(i);
    esp_elf_deinit(&S[i].elf);
    S[i].loaded = false;
    if(radio_slot == i) radio_slot = -1;
    if(cur == i) cur = -1;
    bool any = false;
    for(int k = 0; k < SLOTS; k++) any |= S[k].advert != NULL;
    if(!any) link_scan_for(SCAN_APP, false);
    xSemaphoreGive(mx);
}

/* read /apps/FILE.elf into slot i's cache; the card: only with no radio job */
static int cache(int i, const char *file)
{
    char p[64];
    snprintf(p, sizeof(p), APP_DIR "/%.15s.elf", file);
    if(!sd_mounted() || job_current() != JOB_IDLE) return -16;
    FILE *f = fopen(p, "rb");
    if(!f) return -2;
    fseek(f, 0, SEEK_END);
    const long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *buf = n > 64 && n <= ELF_MAX ? heap_caps_malloc((size_t)n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) : NULL;
    const bool ok = buf && fread(buf, 1, (size_t)n, f) == (size_t)n;
    fclose(f);
    if(!ok) { free(buf); return -5; }
    free(S[i].img);
    S[i].img = buf;
    S[i].len = (size_t)n;
    strlcpy(S[i].file, file, sizeof(S[i].file));
    return 0;
}

/* After the app list is read (node_apps.c): every .elf on the card into
 * PSRAM. A loaded app keeps running from what it was loaded from; a changed
 * file takes effect when it is next loaded. */
void napp_cache_all(void)
{
    if(!S || job_current() != JOB_IDLE) return;
    uint32_t t0 = napp_ms();
    unsigned n = 0, bytes = 0;
    for(int a = 0; a < apps_count(); a++) {
        if(!apps_native(a)) continue;
        char file[APP_NAME_MAX];
        strlcpy(file, apps_name(a), sizeof(file));
        int i = slot_of(file);
        if(i < 0) for(int k = 0; k < SLOTS && i < 0; k++) if(!S[k].file[0]) i = k;
        if(i < 0) break;
        if(!cache(i, file)) { n++; bytes += (unsigned)S[i].len; }
    }
    if(n) node_emit("AN apps cached %u (%u bytes) in %lu ms", n, bytes, (unsigned long)(napp_ms() - t0));
}

static int open_app(const char *name)
{
    int i = slot_of(name);
    if(i < 0 || !S[i].img) {   /* not cached yet (a card put in later): read it now */
        if(i < 0) for(int k = 0; k < SLOTS && i < 0; k++) if(!S[k].file[0]) i = k;
        if(i < 0) { node_emit("ER app open %s: %d apps open already", name, SLOTS); return -12; }
        const int e = cache(i, name);
        if(e == -16) { node_emit("ER app open %s: not read yet, and a radio job has the card's bus", name); return e; }
        if(e) { node_emit("ER app open %s: no %s.elf on the card", name, name); S[i].file[0] = 0; return e; }
    }
    if(S[i].loaded) {   /* already running: just its screen */
        cur = i;
        node_emit("OK app open %s (running)", S[i].app ? S[i].app->name : name);
        oled_screen("napp");
        return 0;
    }
    napp_hw_manifest(i, S[i].img, S[i].len);   /* its napp.json "pins" the map leaves off */
    const int64_t t0 = esp_timer_get_time();
    xSemaphoreTake(mx, portMAX_DELAY);
    esp_elf_init(&S[i].elf);
    int e = esp_elf_relocate(&S[i].elf, S[i].img);
    if(!e) {
        S[i].loaded = true;
        char *argv[1] = {S[i].file};
        ctx = i;
        e = esp_elf_request(&S[i].elf, 0, 1, argv);
        ctx = -1;
    }
    const bool ok = !e && S[i].app;
    xSemaphoreGive(mx);
    if(!ok) {
        node_emit("ER app open %s: %s %d", name, e ? "load" : "no napp_register", e);
        if(S[i].loaded) unload(i);
        return e ? e : -22;
    }
    S[i].open_us = (uint32_t)(esp_timer_get_time() - t0);
    cur = i;
    node_emit("OK app open %s %u bytes %lu us", S[i].app->name, (unsigned)S[i].len, (unsigned long)S[i].open_us);
    oled_screen("napp");
    return 0;
}

/* ------------------------------------------------------------ the symbol table */
extern const struct esp_elfsym napp_syms[];
extern const unsigned napp_nsyms;
static uintptr_t resolve(const char *s)
{
    for(unsigned i = 0; i < napp_nsyms; i++)   /* a load looks up each name once */
        if(!strcmp(s, napp_syms[i].name)) return (uintptr_t)napp_syms[i].sym;
    const uintptr_t a = elf_find_sym_default(s);
    if(!a) node_emit("ER app: %s is not in the node SDK", s);
    return a;
}

/* ------------------------------------------------------------ commands */
static uint8_t *put_buf;
static size_t put_len;
static char put_name[APP_NAME_MAX];
static uint32_t put_t;

static int hexv(int c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; }

/* `app putb NAME`: lines of hex, each answered `AK <bytes so far>`, then a
 * single "." (napp.py put sends them) */
bool napp_capture(const char *line)
{
    if(!put_buf) return false;
    if(napp_ms() - put_t > 15000) {
        free(put_buf); put_buf = NULL;
        node_emit("ER app putb %s timed out", put_name);
        return false;
    }
    put_t = napp_ms();
    if(strcmp(line, ".")) {
        for(const char *s = line; s[0] && s[1]; s += 2) {
            const int a = hexv(s[0]), b = hexv(s[1]);
            if(a < 0 || b < 0 || put_len >= ELF_MAX) { free(put_buf); put_buf = NULL; node_emit("ER app putb %s: bad hex or too big", put_name); return true; }
            put_buf[put_len++] = (uint8_t)(a << 4 | b);
        }
        /* the USB driver drops what overflows its 512 bytes: the sender waits
         * for this before its next line */
        char ack[24];
        snprintf(ack, sizeof(ack), "AK %u", (unsigned)put_len);
        node_emit_raw(ack, false);
        return true;
    }
    char p[64];
    snprintf(p, sizeof(p), APP_DIR "/%s.elf", put_name);
    FILE *f = NULL;
    if(sd_mounted() && job_current() == JOB_IDLE) { mkdir(APP_DIR, 0755); f = fopen(p, "wb"); }
    if(f) {
        const bool ok = fwrite(put_buf, 1, put_len, f) == put_len;
        fclose(f);
        /* a new build of a loaded app: unload it, so the next open runs the new one */
        const int i = slot_of(put_name);
        if(i >= 0 && S[i].loaded) unload(i);
        apps_load();
        if(ok) node_emit("OK app putb %s %u bytes", put_name, (unsigned)put_len);
        else node_emit("ER app putb %s: write", put_name);
    } else node_emit("ER app putb %s: no card, or a radio job is running", put_name);
    free(put_buf);
    put_buf = NULL;
    return true;
}

static void upname(char *n, size_t sz, const char *s)
{
    snprintf(n, sz, "%.15s", s);
    for(char *c = n; *c; c++) *c = (char)toupper((unsigned char)*c);
}

bool napp_cmd(int argc, char **argv)
{
    const char *a = argv[1];
    if(!strcmp(a, "open") && argc > 2) {
        char n[APP_NAME_MAX];
        upname(n, sizeof(n), argv[2]);
        open_app(n);
        return true;
    }
    if(!strcmp(a, "close")) {
        int i = cur;
        if(argc > 2) { char n[APP_NAME_MAX]; upname(n, sizeof(n), argv[2]); i = slot_of(n); }
        const bool was = i >= 0 && S[i].loaded;
        if(was) unload(i);
        node_emit("OK app close%s", was ? "" : " (none open)");
        return true;
    }
    if(!strcmp(a, "do")) {
        int r = -1;
        xSemaphoreTake(mx, portMAX_DELAY);
        if(cur >= 0 && S[cur].app && S[cur].app->cmd) { ctx = cur; r = S[cur].app->cmd(argc - 2, argv + 2); ctx = -1; }
        xSemaphoreGive(mx);
        if(r < 0) node_emit("ER app do: %s", cur >= 0 ? "the app takes no commands" : "no app open");
        return true;
    }
    if(!strcmp(a, "putb") && argc > 2) {
        upname(put_name, sizeof(put_name), argv[2]);
        free(put_buf);
        put_buf = heap_caps_malloc(ELF_MAX, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        put_len = 0;
        put_t = napp_ms();
        if(!put_buf) { node_emit("ER app putb: no memory"); return true; }
        node_emit("OK app putb %s: send hex lines, then a single .", put_name);
        return true;
    }
    if(!strcmp(a, "info")) {
        char list[96] = "";
        for(int i = 0; S && i < SLOTS; i++)
            if(S[i].loaded) {
                char b[24];
                snprintf(b, sizeof(b), " %s%s", S[i].file, i == radio_slot && job_current() == JOB_APP ? "*" : "");
                strlcat(list, b, sizeof(list));
            }
        node_emit("AN %s api=%u radio=%s setups_retried=%u loaded:%s", napp_name() ? napp_name() : "-", NAPP_API,
                  job_current() == JOB_APP ? "on" : "off", lrr_retries, list[0] ? list : " -");
        return true;
    }
    return false;
}

/* `NAME ARGS...` for an SD app NAME on the card (`bughunt room 2`, `bh` too):
 * opens it when it is not open (not loaded, or not on the screen), then runs
 * its cmd with ARGS. False: no such app. */
bool napp_alias(int argc, char **argv)
{
    char n[APP_NAME_MAX];
    upname(n, sizeof(n), !strcmp(argv[0], "bh") ? "bughunt" : argv[0]);
    if(apps_find_native(n) < 0) return false;
    const int i0 = slot_of(n);
    if(i0 < 0 || !S[i0].loaded || cur != i0) { if(open_app(n)) return true; }
    const int i = slot_of(n);
    int r = -1;
    xSemaphoreTake(mx, portMAX_DELAY);
    if(i >= 0 && S[i].app && S[i].app->cmd) { ctx = i; r = S[i].app->cmd(argc - 1, argv + 1); ctx = -1; }
    xSemaphoreGive(mx);
    if(r < 0) node_emit("ER %s: the app takes no commands", argv[0]);
    return true;
}

void napp_init(void)
{
    mx = xSemaphoreCreateMutex();
    S = heap_caps_calloc(SLOTS, sizeof(slot_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    elf_set_symbol_resolver(resolve);
}
