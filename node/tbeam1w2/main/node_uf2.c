/* UF2 MODE: reboot into Adafruit TinyUF2 when it is on the flash (UF2.md).
 *
 * The node uses TinyUF2's partition layout (partitions.csv): the app in ota_0,
 * TinyUF2's drive app in the factory slot "uf2" at 0x810000. TinyUF2's own
 * second-stage bootloader starts that drive app when the app restarts with
 * the reset hint 0x11F2 (its APP_REQUEST_UF2_RESET_HINT, the same call
 * CircuitPython makes), and clears the hint as it does.
 *
 * Installed from the web flasher, the bootloader is ESP-IDF's own, which
 * ignores the hint and starts the node again within a second. The node then
 * sees its request still pending (RTC memory, under 2.5 s by the RTC clock)
 * and asks once more the IDF way: it points otadata at the uf2 slot. TinyUF2
 * writes a dropped file into ota_0 and points otadata back at it, so the
 * node comes back on the new firmware. Without a drop it stays a drive. */
#include "node.h"
#include "node_cfg.h"
#include <stdio.h>
#include <string.h>
#include "esp_attr.h"
#include "esp_flash.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "esp_rtc_time.h"
#include "esp_system.h"
#include "esp_private/system_internal.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define UF2_HINT 0x11F2            /* TinyUF2 bootloader_start.c: APP_REQUEST_UF2_RESET_HINT */
#define ASK_MAGIC 0x55463221u
#define ASK_WINDOW_US 2500000u

static RTC_NOINIT_ATTR uint32_t ask_magic;
static RTC_NOINIT_ATTR uint64_t ask_us;

static const esp_partition_t *slot(void)
{
    return esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_FACTORY, "uf2");
}

/* The bootloader (0x0..0x8000) says "UF2" somewhere: TinyUF2's logs do. Only
 * for the status line; entering works either way. */
static int boot_kind(void)
{
    static int kind = -1;
    if(kind >= 0) return kind;
    static uint8_t b[1024];
    kind = 0;
    for(uint32_t a = 0; a < 0x8000 && !kind; a += sizeof(b) - 2) {
        if(esp_flash_read(NULL, b, a, sizeof(b)) != ESP_OK) break;
        for(size_t i = 0; i + 3 <= sizeof(b); i++)
            if(b[i] == 'U' && b[i + 1] == 'F' && b[i + 2] == '2') { kind = 1; break; }
    }
    return kind;
}

int uf2_state(void)
{
    const esp_partition_t *p = slot();
    if(!p) return UF2_NO_SLOT;
    /* TinyUF2's drive app is the IDF project "tinyuf2"; anything else in the
     * slot (an old firmware's leftovers) is not it */
    esp_app_desc_t d;
    if(esp_ota_get_partition_description(p, &d) != ESP_OK || strncmp(d.project_name, "tinyuf2", 7)) return UF2_EMPTY;
    return UF2_READY;
}

const char *uf2_state_name(int s)
{
    return s == UF2_READY ? "READY" : s == UF2_EMPTY ? "NONE" : "OLD MAP";
}

void uf2_boot_check(void)
{
    if(ask_magic != ASK_MAGIC) return;
    ask_magic = 0;
    const uint64_t now = esp_rtc_get_time_us();
    const esp_reset_reason_t r = esp_reset_reason();
    if(r != ESP_RST_SW || now < ask_us || now - ask_us > ASK_WINDOW_US) return;
    const esp_partition_t *p = slot();
    if(!p || uf2_state() != UF2_READY) return;
    printf("uf2: the bootloader kept the node (not TinyUF2's): otadata to the uf2 slot\n");
    if(esp_ota_set_boot_partition(p) == ESP_OK) esp_restart();
}

void uf2_cmd(int argc, char **argv)
{
    const int s = uf2_state();
    const esp_partition_t *run = esp_ota_get_running_partition();
    if(s == UF2_NO_SLOT) {
        node_emit("ER uf2: no uf2 slot: this flash has the old layout (app at %#lx); flash the full image once (UF2.md)",
                  run ? (unsigned long)run->address : 0ul);
        return;
    }
    const esp_partition_t *p = slot();
    if(s == UF2_EMPTY) {
        node_emit("ER uf2: TinyUF2 is not installed (the uf2 slot at %#lx is empty); install it once: UF2.md", (unsigned long)p->address);
        return;
    }
    esp_app_desc_t d;
    esp_ota_get_partition_description(p, &d);
    if(argc > 1 && !strcmp(argv[1], "info")) {
        node_emit("OK uf2 ready %s %s boot=%s app=%#lx", d.project_name, d.version, boot_kind() ? "tinyuf2" : "idf",
                  run ? (unsigned long)run->address : 0ul);
        return;
    }
    if(!node_cmd_from_host() && node_cmd_from_app()) { node_emit("ER uf2: not from an SD app"); return; }
    node_emit("OK uf2 rebooting into %s %s: drop a .uf2 on the drive (boot=%s)", d.project_name, d.version,
              boot_kind() ? "tinyuf2" : "idf");
    job_stop();
    for(int i = 0; i < 50 && job_current() != JOB_IDLE; i++) vTaskDelay(pdMS_TO_TICKS(20));
    if(cfg_dirty()) cfg_flush();
    oled_note("UF2 MODE");
    vTaskDelay(pdMS_TO_TICKS(400));   /* the line and the note get out */
    (void)esp_reset_reason();         /* links the hint code in, as TinyUF2's README says */
    ask_magic = ASK_MAGIC;
    ask_us = esp_rtc_get_time_us();
    esp_reset_reason_set_hint((esp_reset_reason_t)UF2_HINT);
    esp_restart();
}
