/* SD -> ESP-Hosted OTA. No UART, host reset or bootloader writes. */
#include "sdkconfig.h"
#include "ls_c6_update.h"
#include "ls_c6_core.h"
#if CONFIG_LS_C6_SDR
#include "c6_sdr.h"
#endif
#include "ls_ota.h"
#include "ls_board.h"
#include "ls_board_hw.h"
#include "ls_caps.h"
#include "ls_gauge.h"
#include "ls_wifi.h"
#include "ls_fetch.h"
#include "ls_sdcard.h"
#include "esp_app_desc.h"
#include <sys/stat.h>
#include "ble_link.h"
#include "ls_flash_task.h"
#include "ls_task_reap.h"
#include "tui/ls_action.h"
#include "tui/ls_value.h"
#include "tui/ls_tui.h"
#include "tui/ls_app.h"
#include "tui/ls_notify.h"
#include "tui/ls_tui_screen.h"
#include "ls_nvs_safe.h"
#include "nvs.h"
#include "esp_log.h"
#include "esp_console.h"
#include "esp_heap_caps.h"
#include "esp_hosted.h"
#include "esp_hosted_ota.h"
#include "esp_hosted_event.h"
#include "esp_timer.h"
#include "esp_system.h"
#include "esp_attr.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/idf_additions.h"
#include "mbedtls/sha256.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "ls_textpack.h"

/* The image the firmware carries in its own storage partition
   (CONFIG_LS_C6_IMAGE_IN_STORAGE), used when the card holds none. */
#define C6_STORAGE_PATH "/spiffs/c6/ls_c6_net.bin"
/* SPIFFS turns the flash cache off for reads and writes. Use cache-safe DRAM
   on boards whose file workers can read or remove the storage copy. */
static BaseType_t create_file_worker(TaskFunction_t fn, const char *name, uint32_t stack_bytes,
                                     UBaseType_t priority)
{
#if CONFIG_LS_C6_IMAGE_IN_STORAGE
    return ls_flash_task_create(fn, name, stack_bytes, NULL, priority, NULL, tskNO_AFFINITY);
#else
    return xTaskCreateWithCaps(fn, name, stack_bytes, NULL, priority, NULL,
                              MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#endif
}

static bool s_busy, s_latched, s_auto, s_restart_after;
#if LS_HAS_C6_HOST_REJOIN
static bool s_trial;
#endif
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
EXT_RAM_BSS_ATTR static ls_c6_result_t s_result;
static bool s_probe;
EXT_RAM_BSS_ATTR static char s_image[32];
EXT_RAM_BSS_ATTR static char s_path[192];
static bool s_force;
static unsigned s_boots, s_before_activate;
static esp_event_handler_instance_t s_event;
static bool s_reconnected;
/* An image already downloaded and checked, in PSRAM: the worker reads it
   instead of a file and frees it. Boards without a card update this way. */
static uint8_t *s_mem;
static size_t s_mem_len;
static int s_reconnect_error;

static void report(void *ctx, const ls_c6_result_t *r)
{
    (void)ctx;
    static unsigned last_percent;
    unsigned percent = r->size ? (unsigned)(r->sent * 100 / r->size) : 0;
    portENTER_CRITICAL(&s_mux);
    s_result = *r;
    portEXIT_CRITICAL(&s_mux);
    if (r->stage <= LS_C6_WRITE && r->sent && percent == last_percent) return;
    last_percent = percent;
    printf("c6: %u/%u bytes (%u%%): %s\n", (unsigned)r->sent, (unsigned)r->size,
           percent, r->message);
}

static void preflight_failure(const char *message)
{
    ls_c6_result_t r = {.stage = LS_C6_FAILED};
    portENTER_CRITICAL(&s_mux);
    memcpy(r.old_version, s_result.old_version, sizeof(r.old_version));
    portEXIT_CRITICAL(&s_mux);
    snprintf(r.message, sizeof(r.message), "%s; old image still active", message);
    report(NULL, &r);
}

static int hash(const uint8_t *data, size_t size, uint8_t digest[32])
{
    return mbedtls_sha256(data, size, digest, 0);
}

static int power(void *ctx)
{
    (void)ctx;
#if LS_HAS_GAUGE
    ls_gauge_t gauge;
    int e = ls_gauge_read(&gauge); /* fresh read on worker, not cached UI data */
    if (e) return e;
    if (!gauge.present || gauge.percent < 20) return ESP_ERR_INVALID_STATE;
#endif
    return ESP_OK;
}

/* Major version of the image the C6 last reported, 0 unknown. ESP-Hosted
   1.x has no activate request: its OTA end selects the new slot and restarts
   the C6 itself 5 s later (its request 266 is another call). */
static uint32_t s_cp_major;

static int version(void *ctx, char out[32])
{
    (void)ctx;
    esp_hosted_coprocessor_fwver_t v = {0};
    int e = esp_hosted_get_coprocessor_fwversion(&v);
    if (!e) {
        s_cp_major = v.major1;
        snprintf(out, 32, "%lu.%lu.%lu", (unsigned long)v.major1,
                 (unsigned long)v.minor1, (unsigned long)v.patch1);
    }
    return e;
}

static int stop(void *ctx)
{
    (void)ctx;
    __atomic_store_n(&s_latched, true, __ATOMIC_RELEASE);
    /* Both gates must latch even if one shutdown fails. Wi-Fi's AP teardown
     * must never bring the BLE head back while OTA owns the coprocessor. */
    int b = ble_link_c6_quiesce();
    int w = ls_wifi_c6_quiesce();
    return b ? b : w;
}

static int begin(void *ctx) { (void)ctx; return esp_hosted_slave_ota_begin(); }
static int write_chunk(void *ctx, const uint8_t *data, size_t size)
{
    (void)ctx;
    return esp_hosted_slave_ota_write((uint8_t *)data, (uint32_t)size);
}
static bool legacy_cp(void) { return s_cp_major >= 1 && s_cp_major < 2; }
static int end(void *ctx)
{
    (void)ctx;
    if (legacy_cp()) s_before_activate = __atomic_load_n(&s_boots, __ATOMIC_ACQUIRE);
    return esp_hosted_slave_ota_end();
}
static int activate(void *ctx)
{
    (void)ctx;
    if (legacy_cp()) {
        /* Already selected by its OTA end; let its own restart happen
           before the link is rebuilt. */
        vTaskDelay(pdMS_TO_TICKS(6000));
        return ESP_OK;
    }
    s_before_activate = __atomic_load_n(&s_boots, __ATOMIC_ACQUIRE);
    return esp_hosted_slave_ota_activate();
}
static uint64_t millis(void *ctx) { (void)ctx; return (uint64_t)esp_timer_get_time() / 1000; }

static void boot_event(void *ctx, esp_event_base_t base, int32_t id, void *data)
{
    (void)ctx; (void)base; (void)id; (void)data;
    __atomic_add_fetch(&s_boots, 1u, __ATOMIC_RELEASE);
}

static void reconnect_worker(void *arg)
{
    (void)arg;
    /* Hosted's SDIO counters must be reset after slave reboot. All radio
     * clients are latched off and the NimBLE host has acknowledged stop.
     * This helper owns no caller-stack pointers: SDK cleanup/connect may
     * outlive the UI's deadline. Never kill it while it holds SDK locks. */
    int e = esp_hosted_deinit();
    if (!e) e = esp_hosted_init();
    if (!e) e = esp_hosted_connect_to_slave();
    s_reconnect_error = e;
    __atomic_store_n(&s_reconnected, true, __ATOMIC_RELEASE);
    ls_task_retire_self();
}

static int wait_boot(void *ctx, unsigned timeout_ms, char out[32])
{
#if LS_HAS_C6_HOST_REJOIN
    if (s_trial) {
        /* OTA end validated the inactive slot and activate acknowledged
           the switch. Let the new P4 session consume the first SDIO init
           event. The version alone cannot verify a same-version trial. */
        puts("c6: activation accepted, restarting P4 only. Verify the trial with c6 ver and c6 sdr");
        fflush(stdout);
        vTaskDelay(pdMS_TO_TICKS(3000));
        ls_board_hw_c6_restart_host();
    }
#endif
    uint64_t until = millis(ctx) + timeout_ms;
    /* Let the slave's two-second activation timer expire before rebuilding
     * the link. This does not reset/restart P4 or resume any radio users. */
    vTaskDelay(pdMS_TO_TICKS(3000));
    if (xTaskCreateWithCaps(reconnect_worker, "c6_reconnect", 6144, NULL, 3, NULL,
                            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS)
        return ESP_ERR_NO_MEM;
    /* get_fwversion has a one-second RPC timeout. Reserve it in the budget.
     * An old live image answering before its 2-second restart is not success. */
    while (millis(ctx) + 1200 < until) {
        if (__atomic_load_n(&s_reconnected, __ATOMIC_ACQUIRE)) {
            if (s_reconnect_error) return s_reconnect_error;
            if (__atomic_load_n(&s_boots, __ATOMIC_ACQUIRE) != s_before_activate &&
                version(ctx, out) == ESP_OK) return ESP_OK;
        }
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    return ESP_ERR_TIMEOUT;
}

static void worker(void *arg)
{
    (void)arg;
    uint8_t *data = NULL;
    if (s_probe) {
        ls_c6_result_t r = {.stage = LS_C6_VALIDATE};
        int e = version(NULL, r.old_version);
        snprintf(r.message, sizeof(r.message), e ? "C6 version unavailable; inspecting SD" : "C6 version read; inspecting SD");
        report(NULL, &r);
    }
    FILE *file = NULL;
    long length = 0;
    if (s_mem) {
        data = s_mem; length = (long)s_mem_len;
        s_mem = NULL; s_mem_len = 0;
        goto have_image;
    }
    file = fopen(s_path, "rb");
    if (!file) { preflight_failure("Cannot open SD image"); goto done; }
    setvbuf(file, NULL, _IONBF, 0);
    if (fseek(file, 0, SEEK_END)) { preflight_failure("Cannot seek SD image"); goto done; }
    length = ftell(file);
    if (length < 24 || length > LS_C6_SLOT_SIZE) {
        preflight_failure("Invalid size or image exceeds 0x1e0000 slot"); goto done;
    }
    if (fseek(file, 0, SEEK_SET)) { preflight_failure("Cannot rewind SD image"); goto done; }
    data = heap_caps_malloc((size_t)length, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!data) { preflight_failure("Not enough PSRAM for immutable image"); goto done; }
    for (size_t pos = 0; pos < (size_t)length;) {
        size_t n = (size_t)length - pos;
        if (n > LS_C6_CHUNK) n = LS_C6_CHUNK;
        if (fread(data + pos, 1, n, file) != n) { preflight_failure("SD read failed"); goto done; }
        pos += n;
        vTaskDelay(1);
    }
    if (fgetc(file) != EOF || ferror(file)) { preflight_failure("SD image changed/read failed"); goto done; }
    fclose(file); file = NULL;
have_image:
    if (s_probe) {
        /* Read-only preflight shares the immutable SD snapshot and validator.
         * No stop/begin/write/end/activate callback is reachable here. */
        ls_c6_result_t r = {.stage = LS_C6_IDLE, .size = (size_t)length};
        ls_c6_image_t image;
        const char *why = ls_c6_validate(data, (size_t)length, LS_C6_SLOT_SIZE, hash, &image);
        int e = version(NULL, r.old_version);
        if (why) { preflight_failure(why); goto done; }
        portENTER_CRITICAL(&s_mux);
        snprintf(s_image, sizeof(s_image), "%s", image.version);
        portEXIT_CRITICAL(&s_mux);
        if (e) { preflight_failure("Cannot read running C6 version"); goto done; }
        if (power(NULL)) { preflight_failure("Battery below 20% or gauge unavailable"); goto done; }
        snprintf(r.message, sizeof(r.message), "SD / C6 target / SHA-256 / power checked. Install rechecks all inputs.");
        report(NULL, &r);
        goto done;
    }
    int e = esp_event_handler_instance_register(ESP_HOSTED_EVENT, ESP_HOSTED_EVENT_CP_INIT,
                                                boot_event, NULL, &s_event);
    if (e) { preflight_failure("Cannot monitor C6 reboot"); goto done; }
    const ls_c6_transport_t io = {
        .power = power, .version = version, .stop = stop, .begin = begin,
        .write = write_chunk, .end = end, .activate = activate, .wait = wait_boot,
        .millis = millis, .report = report
    };
    ls_c6_result_t result;
    ls_c6_run(data, (size_t)length, s_force, hash, &io, &result);
    esp_event_handler_instance_unregister(ESP_HOSTED_EVENT, ESP_HOSTED_EVENT_CP_INIT, s_event);
    if (s_restart_after && result.stage == LS_C6_DONE) {
        /* Radios stay latched off until a P4 reboot; restart so Wi-Fi and BLE return. */
        puts("c6: new radio firmware verified; restarting the board in 4 s");
        vTaskDelay(pdMS_TO_TICKS(4000));
        esp_restart();
    }
done:
    if (file) fclose(file);
    free(data);
    /* Keep the shared P4 updater lease after shutdown, including a late SDK
     * reconnect after timeout. Neither updater may run again before reboot. */
    if (!__atomic_load_n(&s_latched, __ATOMIC_ACQUIRE)) ls_ota_c6_release();
    __atomic_store_n(&s_busy, false, __ATOMIC_RELEASE);
    ls_task_retire_self();
}

/* `restart`: reboot the board after a good write, so Wi-Fi and BLE return.
   `mem`: an image already checked against its manifest, in PSRAM; on
   LS_ACT_OK the worker owns it, otherwise the caller still does. */
static ls_act_status_t start_image(const char *path, uint8_t *mem, size_t mem_len,
                                   bool force, bool probe, bool restart, bool trial)
{
    (void)trial;
#if !LS_HAS_C6_OTA
    (void)path; (void)mem; (void)mem_len; (void)force; (void)probe; (void)restart;
    preflight_failure("C6 OTA requires provisioned T-Display-P4");
    return LS_ACT_UNAVAILABLE;
#else
    if (__atomic_exchange_n(&s_busy, true, __ATOMIC_ACQ_REL)) return LS_ACT_BUSY;
    if (__atomic_load_n(&s_latched, __ATOMIC_ACQUIRE)) {
        LS_PUTS(msg_ls_c6_update_c6_radios_inhibited_reboot, "c6: radios inhibited; reboot P4 before another update. See c6 status for boot state.");
        __atomic_store_n(&s_busy, false, __ATOMIC_RELEASE);
        return LS_ACT_BUSY;
    }
    if (probe) { portENTER_CRITICAL(&s_mux); s_image[0] = 0; portEXIT_CRITICAL(&s_mux); }
    if (mem) {
        s_path[0] = 0;
    } else {
        if (!path || !*path) path = LS_C6_DEFAULT_PATH;
        if (strlen(path) >= sizeof(s_path) || strstr(path, "/../") ||
            (strncmp(path, "/sdcard/", 8)
#if CONFIG_LS_C6_IMAGE_IN_STORAGE
             && strcmp(path, C6_STORAGE_PATH)
#endif
            )) {
            preflight_failure("Use a /sdcard/ path under 192 bytes, without ..");
            __atomic_store_n(&s_busy, false, __ATOMIC_RELEASE);
            return LS_ACT_BADARG;
        }
        snprintf(s_path, sizeof(s_path), "%s", path);
    }
    if (!ls_ota_c6_acquire()) {
        preflight_failure("P4 updater busy or P4 image still on trial");
        __atomic_store_n(&s_busy, false, __ATOMIC_RELEASE);
        return LS_ACT_BUSY;
    }
#if CONFIG_LS_C6_SDR
    /* The shared updater gate now prevents another receiver start. */
    if (ls_c6_sdr_pausing()) {
        ls_ota_c6_release();
        __atomic_store_n(&s_busy, false, __ATOMIC_RELEASE);
        return LS_ACT_BUSY;
    }
#endif
    s_force = force;
    s_probe = probe;
    s_restart_after = restart;
#if LS_HAS_C6_HOST_REJOIN
    s_trial = trial;
#endif
    ls_c6_result_t r = {.stage = LS_C6_VALIDATE};
    snprintf(r.message, sizeof(r.message), "%s", mem ? "Validating the downloaded image before C6 writes"
                                                     : "Reading SD image; validating before C6 writes");
    report(NULL, &r);
    s_mem = mem; s_mem_len = mem_len;
    if (create_file_worker(worker, "c6_update", 6144, 3) != pdPASS) {
        s_mem = NULL; s_mem_len = 0;
        preflight_failure("Cannot allocate the C6 update worker");
        ls_ota_c6_release();
        __atomic_store_n(&s_busy, false, __ATOMIC_RELEASE);
        return LS_ACT_FAILED;
    }
    return LS_ACT_OK;
#endif
}
static ls_act_status_t start(const char *path, bool force, bool probe, bool restart)
{
    return start_image(path, NULL, 0, force, probe, restart, false);
}

/* ---- Automatic update: no cable, no manual SD copy ------------------------
   Image from the card if one is there, else downloaded (Wi-Fi) from the
   signed manifest at data.terminalbay.com/c6/: to the card when there is
   one, to PSRAM when there is not (a board without a card could never
   update: the download had nowhere to go). Either way the whole image is
   sha256-checked against the signed manifest before the first byte goes to
   the C6; the install itself is start_image() above.
   The image is ESP-Hosted 2.12.9 with LakeShark's Wi-Fi monitor forwarder
   (c6_firmware/net), so a C6 already on the stock 2.12.9 still counts as
   out of date: it answers no forwarder ping, and WATCH and TAP need one. */
#define C6_MANIFEST "https://data.terminalbay.com/c6/net.txt"
#define C6_BIN_URL  "https://data.terminalbay.com/c6/ls_c6_net.bin"
extern bool ls_hosted_promisc_present(void);

static void auto_say(ls_c6_stage_t st, size_t sent, size_t size, const char *msg)
{
    ls_c6_result_t r = {.stage = st, .sent = sent, .size = size};
    portENTER_CRITICAL(&s_mux);
    memcpy(r.old_version, s_result.old_version, sizeof(r.old_version));
    portEXIT_CRITICAL(&s_mux);
    snprintf(r.message, sizeof(r.message), "%s", msg);
    report(NULL, &r);
}
static void dl_progress(uint32_t got, uint32_t total, void *ctx)
{
    (void)ctx;
    auto_say(LS_C6_VALIDATE, got, total, "Downloading C6 firmware. Keep power on.");
}
static bool plain_version(const char *v)
{
    unsigned a, b, c; char t;
    return sscanf(v, "%u.%u.%u%c", &a, &b, &c, &t) == 3;
}
static bool hex32(const char *h, uint8_t out[32])
{
    for (int i = 0; i < 32; ++i) {
        unsigned v;
        char two[3] = {h[2 * i], h[2 * i + 1], 0};
        if (!two[0] || !two[1] || sscanf(two, "%2x", &v) != 1) return false;
        out[i] = (uint8_t)v;
    }
    return true;
}
/* Version of the validated image at path, "" when none or not valid. */
static void image_version_at(const char *path, char out[32])
{
    out[0] = 0;
    struct stat st;
    if (stat(path, &st) || st.st_size < 24 || st.st_size > (long)LS_C6_SLOT_SIZE) return;
    uint8_t *d = heap_caps_malloc((size_t)st.st_size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    FILE *f = d ? fopen(path, "rb") : NULL;
    if (f && fread(d, 1, (size_t)st.st_size, f) == (size_t)st.st_size) {
        ls_c6_image_t img;
        if (!ls_c6_validate(d, (size_t)st.st_size, LS_C6_SLOT_SIZE, hash, &img)) snprintf(out, 32, "%s", img.version);
    }
    if (f) fclose(f);
    free(d);
}
/* The card's image, else the one in storage: its path, "" target when none. */
static const char *local_image(char out[32])
{
    image_version_at(LS_C6_DEFAULT_PATH, out);
    if (out[0]) return LS_C6_DEFAULT_PATH;
#if CONFIG_LS_C6_IMAGE_IN_STORAGE
    image_version_at(C6_STORAGE_PATH, out);
    if (out[0]) return C6_STORAGE_PATH;
#endif
    return LS_C6_DEFAULT_PATH;
}
static void sd_image_version(char out[32]) { (void)local_image(out); }
static const char *manifest_field(const char *m, const char *key, char *out, size_t cap)
{
    size_t k = strlen(key);
    while (m && *m) {
        if (!strncmp(m, key, k) && m[k] == '=') {
            size_t n = strcspn(m + k + 1, "\r\n");
            if (n >= cap) return NULL;
            memcpy(out, m + k + 1, n); out[n] = 0;
            return out;
        }
        m = strchr(m, '\n');
        if (m) ++m;
    }
    return NULL;
}

#if LS_HAS_C6_OTA
static bool s_from_boot;            /* this automatic run was the boot check's */
static void count_boot_try(void);
#endif
static void auto_worker(void *arg)
{
    (void)arg;
    char run[32] = "", target[32] = "", num[16], sha[80];
    char *man = NULL;
    uint8_t *img = NULL;    /* no card: the downloaded image, in PSRAM */
    uint32_t size = 0;
    uint8_t digest[32];
    bool force = false;
    int e = version(NULL, run);
    if (e) { auto_say(LS_C6_FAILED, 0, 0, "Cannot read the C6 version; is the C6 up? Nothing changed."); goto out; }
    portENTER_CRITICAL(&s_mux);
    memcpy(s_result.old_version, run, sizeof(run));
    portEXIT_CRITICAL(&s_mux);
    auto_say(LS_C6_VALIDATE, 0, 0, "Checking the C6 radio firmware");
    const char *img_path = local_image(target);
    bool have_sd = target[0] != 0;
    if (!have_sd) {
        if (!ls_fetch_online()) {
            auto_say(LS_C6_FAILED, 0, 0, "No Wi-Fi and no image on the SD card. Join Wi-Fi in SETTINGS, or copy ls_c6_net.bin to /sdcard/lakeshark/c6/. Nothing changed.");
            goto out;
        }
        man = heap_caps_calloc(1, 1024, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        ls_fetch_req_t q = {.url = C6_MANIFEST, .buf = man, .cap = 1024, .timeout_s = 30, .flags = LS_FETCH_SIGNED};
        ls_fetch_result_t fr = man ? ls_fetch_run(&q, NULL, NULL) : LS_FETCH_SD;
        if (fr != LS_FETCH_OK || !manifest_field(man, "version", target, sizeof(target)) ||
            !manifest_field(man, "size", num, sizeof(num)) || !manifest_field(man, "sha256", sha, sizeof(sha)) ||
            (size = (uint32_t)strtoul(num, NULL, 10)) < 24 || size > LS_C6_SLOT_SIZE || !hex32(sha, digest)) {
            auto_say(LS_C6_FAILED, 0, 0, fr == LS_FETCH_OK ? "Manifest unusable. Nothing changed." :
                     "Cannot fetch the signed C6 manifest. Nothing changed.");
            goto out;
        }
    }
    if (!strcmp(run, target)) {
        if (ls_hosted_promisc_present()) { auto_say(LS_C6_IDLE, 0, 0, "C6 radio firmware is up to date"); goto out; }
        force = true; /* same version without the monitor forwarder: the LakeShark image replaces it */
    } else if (!ls_c6_version_allowed(target, run, false)) {
#if !defined(LS_BOARD_C6_VENDOR_FW)
        if (plain_version(run)) { auto_say(LS_C6_IDLE, 0, 0, "C6 radio firmware is newer than the bundled image; left alone"); goto out; }
#endif
        /* factory or unnumbered build, or a vendor build of another
           ESP-Hosted than this host's: the bundled image replaces it */
        force = true;
    }
    if (!have_sd && !ls_sdcard_mounted()) {
        img = heap_caps_malloc((size_t)size + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!img) { auto_say(LS_C6_FAILED, 0, 0, "Not enough memory to download the C6 image. Nothing changed."); goto out; }
        ls_fetch_req_t q = {.url = C6_BIN_URL, .buf = (char *)img, .cap = size + 1, .bytes = size,
                            .max_bytes = size, .sha256 = digest, .timeout_s = 300, .progress = dl_progress};
        ls_fetch_result_t fr = ls_fetch_run(&q, NULL, NULL);
        if (fr != LS_FETCH_OK) {
            char m[96];
            snprintf(m, sizeof(m), "Download failed: %s. Nothing changed; try again.", ls_fetch_result_text(fr));
            auto_say(LS_C6_FAILED, 0, 0, m);
            goto out;
        }
    } else if (!have_sd) {
        ls_fetch_req_t q = {.url = C6_BIN_URL, .dest = LS_C6_DEFAULT_PATH, .bytes = size, .sha256 = digest,
                            .timeout_s = 300, .flags = LS_FETCH_RESUME, .progress = dl_progress};
        ls_fetch_result_t fr = ls_fetch_run(&q, NULL, NULL);
        if (fr != LS_FETCH_OK) {
            char m[96];
            snprintf(m, sizeof(m), "Download failed: %s. Nothing changed; try again.", ls_fetch_result_text(fr));
            auto_say(LS_C6_FAILED, 0, 0, m);
            goto out;
        }
    }
    /* Image is whole and verified, on the card or in PSRAM. Hand over to the install. */
    ls_act_status_t rc = img ? start_image(NULL, img, size, force, false, true, false)
                             : start(have_sd ? img_path : LS_C6_DEFAULT_PATH, force, false, true);
    if (rc == LS_ACT_OK) {
        img = NULL;                 /* the worker owns it now */
#if LS_HAS_C6_OTA
        if (__atomic_exchange_n(&s_from_boot, false, __ATOMIC_ACQ_REL)) count_boot_try();
#endif
    } else {
        auto_say(LS_C6_FAILED, 0, 0, img ? "Install did not start (busy or battery). Nothing changed."
                                         : "Install did not start (busy or battery). Image kept on the SD card.");
    }
out:
#if LS_HAS_C6_OTA
    __atomic_store_n(&s_from_boot, false, __ATOMIC_RELEASE);
#endif
    free(img);
    free(man);
    s_auto = false;
    ls_task_retire_self();
}

static ls_act_status_t auto_start(void)
{
#if !LS_HAS_C6_OTA
    return LS_ACT_UNAVAILABLE;
#else
    if (s_busy || s_auto || __atomic_load_n(&s_latched, __ATOMIC_ACQUIRE)) return LS_ACT_BUSY;
    s_auto = true;
    if (create_file_worker(auto_worker, "c6_auto", 12288, 3) != pdPASS) {
        s_auto = false;
        return LS_ACT_FAILED;
    }
    return LS_ACT_OK;
#endif
}
static ls_act_status_t auto_action(const ls_args_t *in, ls_val_t *out)
{
    (void)in; (void)out;
    return auto_start();
}

/* ---- At boot the C6 checks itself -----------------------------------------
   A minute after boot, a C6 that does not answer the forwarder ping (factory
   firmware, or the stock 2.12.9) gets the automatic update above, after a
   banner. At most C6_AUTO_TRIES installs per board and firmware (NVS
   ls_c6/auto_n and auto_fw, cleared once the forwarder answers), so a C6
   that will not take the image is not rewritten at every boot. Only an
   install that started counts: a failed download used to count, so a board
   with no card spent both tries on downloads with nowhere to go and never
   tried again. A new P4 firmware starts the count over. */
#if LS_HAS_C6_OTA
#define C6_BOOT_DELAY_S  60
#define C6_ONLINE_WAIT_S 900
#define C6_AUTO_TRIES    2
static volatile bool s_note_pending;
typedef struct { int8_t tries; bool write; } tries_io_t;
/* The running P4 firmware, as a number the count is kept against. */
static uint32_t fw_stamp(void)
{
    uint32_t h = 2166136261u;
    for (const char *v = esp_app_get_description()->version; *v; ++v) h = (h ^ (uint8_t)*v) * 16777619u;
    return h;
}
static esp_err_t tries_nvs(void *ctx)
{
    tries_io_t *t = ctx;
    nvs_handle_t h;
    esp_err_t e = nvs_open("ls_c6", t->write ? NVS_READWRITE : NVS_READONLY, &h);
    if (e != ESP_OK) { if (!t->write) t->tries = 0; return t->write ? e : ESP_OK; }
    if (t->write) {
        e = nvs_set_i8(h, "auto_n", t->tries);
        if (e == ESP_OK) e = nvs_set_u32(h, "auto_fw", fw_stamp());
        if (e == ESP_OK) e = nvs_commit(h);
    } else {
        uint32_t fw = 0;
        if (nvs_get_i8(h, "auto_n", &t->tries) != ESP_OK ||
            nvs_get_u32(h, "auto_fw", &fw) != ESP_OK || fw != fw_stamp()) t->tries = 0;
    }
    nvs_close(h);
    return e;
}
static void count_boot_try(void)
{
    tries_io_t t = {0};
    ls_nvs_run(tries_nvs, &t, 3072);
    t.tries++;
    t.write = true;
    ls_nvs_run(tries_nvs, &t, 3072);
}
static bool c6_notice(ls_notice_t *out)
{
    if (!__atomic_exchange_n(&s_note_pending, false, __ATOMIC_ACQ_REL)) return false;
    snprintf(out->title, sizeof(out->title), "C6 RADIO");
    snprintf(out->body, sizeof(out->body),
             "Updating the Wi-Fi chip so WATCH and TAP work. Keep power on; the board restarts when done.");
    out->hue = TUI_YELLOW;
    out->accent = TUI_YELLOW;
    out->steady = true;
    out->notify_visible = true;
    const ls_app_t *a = ls_app_by_id("update");
    out->screen = a && a->screen ? ls_tui_screen_index_of(a->screen) : -1;
    return true;
}
/* One ping can go unanswered while the C6 is busy (joining Wi-Fi at boot):
   on the bench a C6 that has the forwarder was taken for stock and its
   update started. Ask a few times before deciding it has none. */
static bool forwarder_answers(void)
{
    for (int i = 0; i < 5; i++) {
        if (ls_hosted_promisc_present()) return true;
        vTaskDelay(pdMS_TO_TICKS(3000));
    }
    return false;
}
static void boot_worker(void *arg)
{
    (void)arg;
    char run[32] = "", sd[32];
    vTaskDelay(pdMS_TO_TICKS(C6_BOOT_DELAY_S * 1000));
    if (version(NULL, run)) { ESP_LOGW("c6", "boot check: C6 version unreadable; left alone"); goto out; }
    tries_io_t t = {0};
    ls_nvs_run(tries_nvs, &t, 3072);
#if CONFIG_LS_C6_SDR
    /* Both trial images already include our monitor forwarder. Never
       overwrite the return slot on a missed ping during the trial. */
    ls_c6_sdr_status_t sdr;
    ls_c6_sdr_status(&sdr);
    if (sdr.answers || sdr.running) goto out;
#endif
    if (forwarder_answers()) {
        if (t.tries) { t.tries = 0; t.write = true; ls_nvs_run(tries_nvs, &t, 3072); }
#if CONFIG_LS_C6_IMAGE_IN_STORAGE
        /* The C6 runs the LakeShark image: the copy in storage is spent. */
        if (remove(C6_STORAGE_PATH) == 0) ESP_LOGI("c6", "C6 is current; storage copy of its image removed");
#endif
        goto out;
    }
    if (t.tries >= C6_AUTO_TRIES) {
        ESP_LOGW("c6", "boot check: C6 %s has no monitor forwarder; %d automatic tries used, update by hand", run, t.tries);
        goto out;
    }
    sd_image_version(sd);
    for (int s = 0; !sd[0] && !ls_fetch_online(); s += 5) {
        if (s >= C6_ONLINE_WAIT_S) goto out;
        vTaskDelay(pdMS_TO_TICKS(5000));
    }
    /* Online now, and the C6 has settled: ask again before writing it. */
    if (forwarder_answers()) goto out;
    ESP_LOGW("c6", "boot check: C6 %s has no monitor forwarder; updating it (try %d of %d)", run, t.tries + 1, C6_AUTO_TRIES);
    __atomic_store_n(&s_note_pending, true, __ATOMIC_RELEASE);
    vTaskDelay(pdMS_TO_TICKS(6000));            /* the banner first */
    __atomic_store_n(&s_from_boot, true, __ATOMIC_RELEASE);  /* auto_worker counts it once the install starts */
    if (auto_start() != LS_ACT_OK) {
        __atomic_store_n(&s_from_boot, false, __ATOMIC_RELEASE);
        ESP_LOGW("c6", "boot check: update did not start (busy); next boot tries again");
    }
out:
    ls_task_retire_self();
}
static void boot_check_start(void)
{
#if LS_HAS_C6_HOST_REJOIN
    /* A failed trial handshake must never launch another install. */
    if (ls_board_hw_c6_rejoining()) return;
#endif
    ls_notify_add_probe(c6_notice);
    if (create_file_worker(boot_worker, "c6_boot", 6144, 2) != pdPASS)
        ESP_LOGW("c6", "boot check: no memory for its task");
}
#endif

static bool state(ls_val_t *out)
{
    EXT_RAM_BSS_ATTR static char text[240]; /* only read by UI/value caller, worker never writes it */
    ls_c6_result_t r;
    portENTER_CRITICAL(&s_mux);
    r = s_result;
    portEXIT_CRITICAL(&s_mux);
    snprintf(text, sizeof(text), "%u/%u bytes (%u%%) | %s", (unsigned)r.sent,
             (unsigned)r.size, r.size ? (unsigned)(r.sent * 100 / r.size) : 0,
             r.message[0] ? r.message : "Ready: SD image, provisioned C6 layout required");
    *out = (ls_val_t){.kind = LS_VAL_TEXT, .s = text};
    return true;
}
static bool busy(ls_val_t *out)
{
    *out = (ls_val_t){.kind = LS_VAL_BOOL,
        .i = __atomic_load_n(&s_busy, __ATOMIC_ACQUIRE) || s_auto || __atomic_load_n(&s_latched, __ATOMIC_ACQUIRE)};
    return true;
}
static bool percent(ls_val_t *out)
{
    portENTER_CRITICAL(&s_mux);
    long value = s_result.size ? (long)(s_result.sent * 100 / s_result.size) : 0;
    portEXIT_CRITICAL(&s_mux);
    *out = (ls_val_t){.kind = LS_VAL_INT, .i = value};
    return true;
}
static ls_act_status_t action(const ls_args_t *in, ls_val_t *out)
{
    (void)out;
    return start(in->v[0].s, in->v[1].i != 0, false, false);
}
/* Bounded cache reads only; SD and Hosted RPC stay on c6_update. */
#define C6_NUMBER(fn, expr) \
static bool fn(ls_val_t *out) { \
    portENTER_CRITICAL(&s_mux); long v = (expr); portEXIT_CRITICAL(&s_mux); \
    *out = (ls_val_t){.kind = LS_VAL_INT, .i = v}; return true; }
C6_NUMBER(stage_value, s_result.message[0] ? (long)s_result.stage : LS_C6_IDLE)
C6_NUMBER(sent_value, s_result.sent)
C6_NUMBER(size_value, s_result.size)
C6_NUMBER(boot_value, s_result.boot)
#define C6_TEXT(fn, field) \
static bool fn(ls_val_t *out) { \
    EXT_RAM_BSS_ATTR static char text[32]; portENTER_CRITICAL(&s_mux); \
    snprintf(text, sizeof(text), "%s", field); portEXIT_CRITICAL(&s_mux); \
    *out = (ls_val_t){.kind = LS_VAL_TEXT, .s = text}; return true; }
C6_TEXT(old_value, s_result.old_version)
C6_TEXT(new_value, s_result.new_version)
C6_TEXT(image_value, s_image)
static ls_act_status_t inspect(const ls_args_t *in, ls_val_t *out)
{
    (void)out;
    return start(in->v[0].s, false, true, false);
}
void ls_c6_publish(void)
{
#if LS_HAS_C6_OTA
    boot_check_start();
#endif
    ls_value_publish("c6.stage", NULL, stage_value);
    ls_value_publish("c6.sent", "B", sent_value);
    ls_value_publish("c6.size", "B", size_value);
    ls_value_publish("c6.boot", NULL, boot_value);
    ls_value_publish("c6.old", NULL, old_value);
    ls_value_publish("c6.new", NULL, new_value);
    ls_value_publish("c6.image", NULL, image_value);
    ls_action_register("c6.inspect", "s", LS_CAP_STORE | LS_CAP_POWER, inspect,
                       "Read-only SD image and C6 preflight");
    ls_value_publish("c6.state", NULL, state);
    ls_value_publish("c6.busy", NULL, busy);
    ls_value_publish("c6.percent", "%", percent);
    ls_action_register("c6.auto", "", LS_CAP_STORE | LS_CAP_POWER, auto_action,
                       "Update the C6 radio firmware by itself (SD image, else download); restarts after");
    ls_action_register("c6.update", "sb", LS_CAP_STORE | LS_CAP_POWER, action,
                       "Update C6 from SD (path, force); radios stay off until P4 reboot");
}

/* c6 flash PATH: stream an ESP-Hosted coprocessor image from the card with
   the SDK's own slave OTA, for boards without the T-Display updater (the
   Nano's ESP32-C5). Checks the image is for the coprocessor this build
   talks to, then activates it and restarts the board so both ends start
   clean. Blocking, on the console task; a dev and bench tool. */
#if defined(CONFIG_ESP_HOSTED_CP_TARGET_ESP32C5)
#define COP_CHIP_ID 23
#define COP_NAME "ESP32-C5"
#else
#define COP_CHIP_ID 13
#define COP_NAME "ESP32-C6"
#endif
static int cop_flash(const char *path)
{
    if (strncmp(path, "/sdcard/", 8) || strstr(path, "..")) { puts("c6 flash: use a /sdcard/ path"); return 1; }
    FILE *f = fopen(path, "rb");
    if (!f) { printf("c6 flash: cannot open %s\n", path); return 1; }
    uint8_t *buf = heap_caps_malloc(4096, MALLOC_CAP_SPIRAM);
    size_t n = buf ? fread(buf, 1, 4096, f) : 0;
    if (n < 64 || buf[0] != 0xE9 || buf[12] != COP_CHIP_ID || buf[13] != 0) {
        printf("c6 flash: %s is not an " COP_NAME " app image\n", path);
        fclose(f); heap_caps_free(buf); return 1;
    }
    esp_err_t e = esp_hosted_slave_ota_begin();
    if (e) {
        printf("c6 flash: OTA begin failed: %s (no update slot on the coprocessor?)\n", esp_err_to_name(e));
        fclose(f); heap_caps_free(buf); return 1;
    }
    size_t total = 0;
    while (n > 0) {
        e = esp_hosted_slave_ota_write(buf, (uint32_t)n);
        if (e) break;
        total += n;
        if ((total & 0x3FFFF) < n) printf("c6 flash: %u bytes\n", (unsigned)total);
        n = fread(buf, 1, 4096, f);
    }
    fclose(f); heap_caps_free(buf);
    if (e) { printf("c6 flash: write failed at %u: %s; the running image is untouched\n", (unsigned)total, esp_err_to_name(e)); return 1; }
    e = esp_hosted_slave_ota_end();
    if (e) { printf("c6 flash: image rejected by the coprocessor: %s\n", esp_err_to_name(e)); return 1; }
    e = esp_hosted_slave_ota_activate();
    /* The coprocessor restarts into the new image as it activates it, often
       before its answer gets back, so a failed reply here is the usual case
       and not a failure: the image was checked by ota_end above. */
    if (e == ESP_OK) printf("c6 flash: %u bytes written and activated; restarting the board\n", (unsigned)total);
    else printf("c6 flash: %u bytes written and checked; the coprocessor restarted before answering the activate (%s), "
                "which is normal. Restarting the board; 'c6 ver' and 'c6 mon 8' show the result\n",
                (unsigned)total, esp_err_to_name(e));
    vTaskDelay(pdMS_TO_TICKS(1500));
    esp_restart();
    return 0;
}

int ls_c6_update_command(int argc, char **argv)
{
#if LS_HAS_C6_HOST_REJOIN
    if (argc == 2 && !strcmp(argv[1], "rejoin")) {
        if (!ls_board_hw_c6_rejoining() || ls_ota_working() || ls_c6_sdr_pausing()) {
            puts("c6: rejoin requires an idle trial session");
            return 1;
        }
        puts("c6: restarting P4 only to check automatic return");
        fflush(stdout);
        ls_board_hw_c6_restart_host();
        return 0;
    }
    if (argc == 5 && !strcmp(argv[1], "update") && !strcmp(argv[3], "force") && !strcmp(argv[4], "trial")) {
        ls_act_status_t rc = start_image(argv[2], NULL, 0, true, false, false, true);
        printf("c6: %s\n", rc == LS_ACT_OK ? "trial queued; c6 status shows progress" : ls_act_status_str(rc));
        return rc == LS_ACT_OK ? 0 : 1;
    }
#endif
    if (argc == 3 && !strcmp(argv[1], "flash")) return cop_flash(argv[2]);
    if (argc == 2 && !strcmp(argv[1], "status")) {
        ls_c6_result_t r;
        portENTER_CRITICAL(&s_mux); r = s_result; portEXIT_CRITICAL(&s_mux);
        printf("c6: %u/%u bytes (%u%%): %s\n", (unsigned)r.sent, (unsigned)r.size,
               r.size ? (unsigned)(r.sent * 100 / r.size) : 0,
               r.message[0] ? r.message : "Idle; no update attempted");
        return 0;
    }
    if (argc == 3 && !strcmp(argv[1], "update") && !strcmp(argv[2], "auto")) {
        ls_act_status_t rc = auto_start();
        printf("c6: %s\n", rc == LS_ACT_OK ? "auto update started; c6 status shows progress" : ls_act_status_str(rc));
        return rc == LS_ACT_OK ? 0 : 1;
    }
    if (argc >= 2 && argc <= 4 && !strcmp(argv[1], "update")) {
        const char *path = argc >= 3 ? argv[2] : LS_C6_DEFAULT_PATH;
        bool force = argc == 4 && !strcmp(argv[3], "force");
        if (argc == 4 && !force) goto usage;
        if (argc == 3 && !strcmp(path, "force")) { path = LS_C6_DEFAULT_PATH; force = true; }
        ls_act_status_t rc = start(path, force, false, false);
        printf("c6: %s\n", rc == LS_ACT_OK ? "update queued; c6 status shows progress" : ls_act_status_str(rc));
        return rc == LS_ACT_OK ? 0 : 1;
    }
usage:
    puts("c6 update auto | c6 update [" LS_C6_DEFAULT_PATH "] [force] | c6 status | c6 flash /sdcard/IMAGE.bin\n"
         "Cable recovery only if the C6 no longer boots: docs/TDP4_FIRST_FLASH.md");
    return 1;
}
