/* C6 SETUP: put ESP-Hosted 2.12.9 on the ESP32-C6 beside a P4, from the P4,
   with no USB-to-UART adapter. How to reach the C6 is in c6_port.c.

   T-Display-P4: the C6's BOOT pin is not wired to the P4, so the user holds
   the C6 BOOT button while the P4 resets the C6 over and over until the ROM
   answers. M5 CoreP4X: the P4 holds that line itself.

   -Recover only repairs the slot opposite the verified forwarder image.
   The default setup writes the four files of c6_firmware/ (the same images the adapter
   method writes), blanks the nvs and phy_init areas of that layout so nothing
   from the factory firmware is left in them, checks every area by reading it
   back, then lets the C6 boot. The C6's ROM cannot be overwritten, so a run
   that fails part way is fixed by running it again.

   Uses LakeShark's own partition table: this app sits in ota_0 at 0x10000 and
   installing LakeShark afterwards puts LakeShark back in the same place. */
#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include "c6_port.h"
#include "c6_recovery.h"
#include "esp_loader.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "mbedtls/sha256.h"

#define SETUP_VERSION     "1.0"
#define HOSTED_VERSION    "2.12.9"

#define BLOCK             1024u

extern const uint8_t boot_start[]  asm("_binary_bootloader_bin_start");
extern const uint8_t boot_end[]    asm("_binary_bootloader_bin_end");
extern const uint8_t table_start[] asm("_binary_partition_table_bin_start");
extern const uint8_t table_end[]   asm("_binary_partition_table_bin_end");
extern const uint8_t ota_start[]   asm("_binary_ota_data_initial_bin_start");
extern const uint8_t ota_end[]     asm("_binary_ota_data_initial_bin_end");
extern const uint8_t app_start[]   asm("_binary_network_adapter_bin_start");
extern const uint8_t app_end[]     asm("_binary_network_adapter_bin_end");

typedef struct {
    const char *name;
    uint32_t addr;
    const uint8_t *data;   /* NULL: write 0xFF (blank the area)           */
    uint32_t size;
    const char *sha256;    /* of data; NULL for a blank area               */
} area_t;

/* Hashes from c6_firmware/provenance.json. */
static area_t s_areas[] = {
    {"bootloader",      0x0000,  NULL, 0, "8a1259ac0885ace2aa8197d930f9b7e7f41e272310bab705922f8c90947084c1"},
    {"partition table", 0x8000,  NULL, 0, "dbbebb5ee220599f4b12fb5c43c01c38b59b2720b5df0d14f7d1b857f6524c92"},
    {"nvs (blank)",     0x9000,  NULL, 0x4000, NULL},
    {"otadata",         0xd000,  NULL, 0, "7d2c7ac4888bfd75cd5f56e8d61f69595121183afc81556c876732fd3782c62f"},
    {"phy_init (blank)",0xf000,  NULL, 0x1000, NULL},
#if C6_RECOVER
    {"monitor forwarder", 0x10000, NULL, 0, "69e0a6d9bd5f0913c545b7eade65e9d114535291a01720728286c39ec8e0e57f"},
#else
    {"ESP-Hosted app",  0x10000, NULL, 0, "e27231545b8fe220c573321dfbfd10b79de88cd42e7f01169f0bca967c45197b"},
#endif
};
#define N_AREAS (sizeof(s_areas) / sizeof(s_areas[0]))

static uint8_t s_page[4096];
static uint8_t s_ff[BLOCK];

/* One line for people, and a "C6SETUP <STATE>" token a web page can follow. */
#define SAY(state, ...) do { printf("C6SETUP %s | ", state); printf(__VA_ARGS__); printf("\n"); } while (0)

static void hex(const uint8_t d[32], char out[65])
{
    static const char h[] = "0123456789abcdef";
    for (int i = 0; i < 32; i++) { out[2 * i] = h[d[i] >> 4]; out[2 * i + 1] = h[d[i] & 15]; }
    out[64] = 0;
}

/* The images inside this app are the shipped ones, or nothing is written. */
static bool images_ok(void)
{
    s_areas[0].data = boot_start;  s_areas[0].size = (uint32_t)(boot_end - boot_start);
    s_areas[1].data = table_start; s_areas[1].size = (uint32_t)(table_end - table_start);
    s_areas[3].data = ota_start;   s_areas[3].size = (uint32_t)(ota_end - ota_start);
    s_areas[5].data = app_start;   s_areas[5].size = (uint32_t)(app_end - app_start);
    for (unsigned i = 0; i < N_AREAS; i++) {
        const area_t *a = &s_areas[i];
        if (!a->data) continue;
        uint8_t d[32]; char h[65];
        if (mbedtls_sha256(a->data, a->size, d, 0)) return false;
        hex(d, h);
        if (strcmp(h, a->sha256)) { SAY("FAIL", "the %s inside this setup image is damaged", a->name); return false; }
    }
    return true;
}

/* Reads an area back and checks it is exactly what was written. */
static bool read_error;
static bool area_matches(const area_t *a)
{
    mbedtls_sha256_context sha;
    uint8_t d[32];
    bool blank = !a->data, ok = true;
    mbedtls_sha256_init(&sha);
    mbedtls_sha256_starts(&sha, 0);
    for (uint32_t off = 0; ok && off < a->size;) {
        const uint32_t n = a->size - off < sizeof(s_page) ? a->size - off : sizeof(s_page);
        if (esp_loader_flash_read(c6_port_loader(), s_page, a->addr + off, n) != ESP_LOADER_SUCCESS) { read_error = true; ok = false; break; }
        if (blank) { for (uint32_t i = 0; i < n; i++) if (s_page[i] != 0xff) { ok = false; break; } }
        else mbedtls_sha256_update(&sha, s_page, n);
        off += n;
        vTaskDelay(1);
    }
    mbedtls_sha256_finish(&sha, d);
    mbedtls_sha256_free(&sha);
    if (ok && !blank) { char h[65]; hex(d, h); ok = !strcmp(h, a->sha256); }
    return ok;
}

static uint32_t s_done, s_total;
static int s_shown = -1;

static void progress(uint32_t add)
{
    s_done += add;
    const int pct = (int)((uint64_t)s_done * 100 / s_total);
    if (pct / 5 != s_shown / 5 || pct == 100) { s_shown = pct; SAY("PROGRESS", "%d%%", pct); }
}

static bool write_area(const area_t *a)
{
    esp_loader_flash_cfg_t cfg = {.offset = a->addr, .image_size = a->size, .block_size = BLOCK, .skip_verify = false};
    esp_loader_error_t e = esp_loader_flash_start(c6_port_loader(), &cfg);
    for (uint32_t off = 0; e == ESP_LOADER_SUCCESS && off < a->size;) {
        const uint32_t n = a->size - off < BLOCK ? a->size - off : BLOCK;
        e = esp_loader_flash_write(c6_port_loader(), &cfg, a->data ? a->data + off : s_ff, n);
        off += n;
        progress(n);
        vTaskDelay(1);
    }
    if (e == ESP_LOADER_SUCCESS) e = esp_loader_flash_finish(c6_port_loader(), &cfg);   /* the C6 checks the MD5 */
    if (e != ESP_LOADER_SUCCESS) { SAY("FAIL", "writing the %s failed (error %d)", a->name, (int)e); return false; }
    if (!area_matches(a)) { SAY("FAIL", "the %s did not read back the same", a->name); return false; }
    printf("    %-17s 0x%05" PRIx32 "  %7" PRIu32 " bytes  written and checked\n", a->name, a->addr, a->size);
    return true;
}

#if C6_RECOVER
/* Require an intact copy in one slot, even after an interrupted repair.
 * Neither the OTA selector nor the known good app is a write target. */
static bool recover(void)
{
    area_t app = s_areas[5];
    if (app.size > 0x1e0000 || !area_matches(&s_areas[0]) || !area_matches(&s_areas[1])) {
        SAY("STOP", "Unknown bootloader or partition table");
        return false;
    }
    const bool low = area_matches(&app);
    app.addr = 0x1f0000;
    const bool high = area_matches(&app);
    app.addr = c6_recovery_target(true, !read_error, low, high, app.size);
    if (app.addr == UINT32_MAX) { SAY("STOP", "Read failure or no intact forwarder"); return false; }
    if (!app.addr) { SAY("OK", "Both slots already match"); return true; }
    s_total = app.size;
    SAY("REPAIR", "Only C6 app at 0x%06" PRIx32, app.addr);
    return write_area(&app);
}
#endif

static void finish(bool ok)
{
#if C6_RECOVER
    if (ok) SAY("DONE", "Both C6 slots verified. Restore the P4 app.");
    else SAY("FAILED", "Check the C6 again with the read-only proof.");
#else
    if (ok) {
        SAY("DONE", "The C6 now runs ESP-Hosted " HOSTED_VERSION ". Now install LakeShark.");
    } else {
        SAY("FAILED", "Nothing is broken for good: the C6's ROM is untouched. Reset the board and run C6 SETUP again.");
    }
#endif
    for (;;) vTaskDelay(pdMS_TO_TICKS(60000));
}

void app_main(void)
{
    esp_log_level_set("*", ESP_LOG_WARN);
    memset(s_ff, 0xff, sizeof(s_ff));
    printf("\n");
    SAY("START", "C6 SETUP " SETUP_VERSION " for the %s: installs ESP-Hosted " HOSTED_VERSION " on the C6", c6_port_board);
    if (!images_ok()) finish(false);

    if (!c6_port_begin()) { SAY("FAIL", "this is not a %s", c6_port_board); finish(false); }

    if (!c6_port_boot_wired) SAY("HOLD_BOOT", "Press and HOLD the C6 BOOT button now. Keep holding it.");
    /* With a button there is no time limit: it waits as long as the person
       needs to find it. */
    bool found = false;
    for (int tries = 1; !found; tries++) {
        found = c6_port_connect();
        if (!found && c6_port_boot_wired && tries == 5) { SAY("FAIL", "%s (%d)", c6_port_got_to(), (int)c6_port_error()); c6_port_close(); c6_port_run(); finish(false); }
        if (!found && !c6_port_boot_wired && tries % 4 == 0)
            SAY("HOLD_BOOT", "Still waiting: hold the C6 BOOT button (the small one next to the C6). [try %d, %d]",
                tries, (int)c6_port_error());
    }
    if (!c6_port_boot_wired) SAY("RELEASE_BOOT", "Found the C6. Let go of BOOT now. Do not unplug the board.");
    vTaskDelay(pdMS_TO_TICKS(2000));

#if C6_RECOVER
    const int64_t t0 = esp_timer_get_time();
    bool ok = recover();
#else
    s_total = 0;
    for (unsigned i = 0; i < N_AREAS; i++) s_total += s_areas[i].size;
    SAY("WRITING", "Writing %" PRIu32 " bytes to the C6...", s_total);
    const int64_t t0 = esp_timer_get_time();
    bool ok = true;
    for (unsigned i = 0; ok && i < N_AREAS; i++) ok = write_area(&s_areas[i]);
#endif
    c6_port_close();
    c6_port_run();                   /* let the C6 boot what was written */
    if (ok) printf("    took %d s\n", (int)((esp_timer_get_time() - t0) / 1000000));
    finish(ok);
}
