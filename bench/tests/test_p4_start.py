"""Exercise the installed P4 SDK's boot selection and shutdown dispatch on a host.

Run python bench/tests/test_p4_start.py PATH_TO_IDF. Flash is two RAM records.
"""
from pathlib import Path
import os
import re
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parents[2]
idf = Path(sys.argv[1]) / "components"


def function(source, name):
    match = re.search(r"^\w[\w *]*\b" + name + r"\([^;\n]*\n\{.*?^\}", source, re.M | re.S)
    assert match, name
    return match[0]


def run(folder, name, code):
    exe = folder / (name + ".exe")
    subprocess.run([os.getenv("CC", "gcc"), "-std=c11", "-x", "c", "-", "-o", exe],
                   input=code, text=True, check=True)
    result = subprocess.run([exe])
    print(name, result.returncode, flush=True)
    return result.returncode == 0


def ota(folder):
    config = (root / "boards/m5_corep4x.defaults").read_text()
    flag = "CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE"
    enabled = f"#define {flag} 1\n" if flag + "=y" in config.splitlines() else ""
    update = (idf / "app_update/esp_ota_ops.c").read_text()
    common = (idf / "bootloader_support/src/bootloader_common_loader.c").read_text()
    boot = (idf / "bootloader_support/src/bootloader_utility.c").read_text()
    code = r"""
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#define ESP_LOGD(...)
#define ESP_LOGE(...)
#define ESP_LOGI(...)
#define MAX(a,b) ((a)>(b)?(a):(b))
#define MIN(a,b) ((a)<(b)?(a):(b))
enum { FACTORY_INDEX=-1, INVALID_INDEX=-2, ESP_OK=0, FLASH_SECTOR_SIZE=4096 };
typedef enum { ESP_OTA_IMG_NEW, ESP_OTA_IMG_PENDING_VERIFY, ESP_OTA_IMG_VALID,
    ESP_OTA_IMG_INVALID, ESP_OTA_IMG_ABORTED, ESP_OTA_IMG_UNDEFINED=-1 } esp_ota_img_states_t;
typedef struct { unsigned ota_seq; esp_ota_img_states_t ota_state; unsigned crc; } esp_ota_select_entry_t;
typedef struct { unsigned offset; } pos;
typedef struct { pos ota_info, factory; unsigned app_count; } bootloader_state_t;
static esp_ota_select_entry_t flash[2];
static bool ota_has_initial_contents;
#define esp_flash_encryption_enabled() false
#define bootloader_common_ota_select_crc(s) ((s)->ota_seq)
#define bootloader_common_read_otadata(p,d) (memcpy(d,flash,sizeof flash),ESP_OK)
#define write_otadata(s,addr,enc) (flash[((addr)-1)/FLASH_SECTOR_SIZE]=*(s))
"""
    for fn in ("select_otadata", "ota_select_invalid", "ota_select_valid", "get_active_otadata"):
        code += function(common, "bootloader_common_" + fn) + "\n"
    select = function(boot, "bootloader_utility_get_selected_boot_partition")
    code += select.replace("bootloader_utility_get_selected_boot_partition", "legacy") + "\n"
    code += enabled + function(update, "set_new_state_otadata") + "\n" + select + r"""
#define start() bootloader_utility_get_selected_boot_partition(&board)
int main(void) {
    bootloader_state_t board = {{1},{0},2};
    memset(flash, 0xff, sizeof flash);
    if (start()!=0) return 1;
    flash[0]=(esp_ota_select_entry_t){1,ESP_OTA_IMG_VALID,1};
    flash[1]=(esp_ota_select_entry_t){2,ESP_OTA_IMG_UNDEFINED,2};
    if (start()!=1 || start()!=1) return 2; /* installed by old app */
    flash[1].ota_state=set_new_state_otadata();
    if (flash[1].ota_state!=ESP_OTA_IMG_NEW) return 3;
    if (legacy(&board)!=1 || legacy(&board)!=1 || flash[1].ota_state!=ESP_OTA_IMG_NEW) return 4;
    if (start()!=1 || flash[1].ota_state!=ESP_OTA_IMG_PENDING_VERIFY) return 5;
    if (start()!=0 || flash[1].ota_state!=ESP_OTA_IMG_ABORTED) return 6;
    flash[1].ota_state=set_new_state_otadata();
    if (start()!=1) return 7;
    flash[1].ota_state=ESP_OTA_IMG_VALID;
    if (start()!=1 || start()!=1) return 8;
    return 0;
}
"""
    return run(folder, "rollback", code)


def shutdown(folder):
    app = (root / "main/headless_main.c").read_text()
    begin = app.rindex("#if ", 0, app.index('#include "esp_private/startup_internal.h"'))
    block = app[begin:app.index("/* The card and C6 share SDMMC.", begin)]
    block = re.sub(r"^#include.*$", "", block, flags=re.M)
    block += "#endif\n" * (block.count("#if") - block.count("#endif"))
    sdk = (idf / "esp_system/esp_system.c").read_text()
    code = r"""
#include <stdlib.h>
typedef void (*shutdown_handler_t)(void);
typedef int esp_err_t;
enum { ESP_OK, ESP_ERR_INVALID_STATE, ESP_ERR_NO_MEM };
static int stage;
static void wifi(void) { stage=1; }
static void timer(void) { stage=stage==1 ? 2 : -1; }
static void esp_rom_software_reset_system(void) { exit(stage==2 && FULL ? 0 : 1); }
static void vTaskSuspendAll(void) {}
static void esp_restart_noos(void) { exit(stage==2 && !FULL ? 0 : 2); }
static int (*init)(void);
#define ESP_SYSTEM_INIT_FN(name,group,core,priority) \
    _Static_assert(priority < 101,"must register before timer"); \
    int name(void); static int (*init)(void)=name; int name(void)
"""
    code += sdk[sdk.index("#define SHUTDOWN_HANDLERS_NO"):sdk.index("void esp_restart(void)")]
    code += function(sdk, "esp_restart") + "\n" + block + r"""
int main(void) {
    if (init && init()) return 3;
    if (esp_register_shutdown_handler(timer) || esp_register_shutdown_handler(wifi)) return 4;
    esp_restart();
    return 5;
}
"""
    # Exercise the board gate that now selects the shutdown handler.
    caps = (root / "components/lakeshark/board/ls_caps.h").read_text()
    gate = caps.rindex("#if ", 0, caps.index("#define LS_HAS_SDIO_SYSTEM_RESET"))
    code = caps[gate:caps.index("#endif", gate) + 6] + "\n" + code
    results = []
    for board in ("M5_COREP4X", "T_DISPLAY_P4", "NANO"):
        flags = f"#define CONFIG_LS_BOARD_{board} 1\n#define LS_HAS_SDIO 1\n#define FULL {int(board!='NANO')}\n"
        results.append(run(folder, board, flags + code))
    return all(results)


if __name__ == "__main__":
    if not sys.argv[1] or not (idf / "app_update/esp_ota_ops.c").is_file():
        print("SKIP: the ESP-IDF sources are required for the P4 startup test")
        sys.exit(77)
    with tempfile.TemporaryDirectory() as tmp:
        sys.exit(0 if all([ota(Path(tmp)), shutdown(Path(tmp))]) else 1)
