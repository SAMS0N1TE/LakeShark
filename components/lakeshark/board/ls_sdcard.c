/* See ls_sdcard.h for why the vendored BSP cannot mount this board's
   card. This is the board-native mount, shaped like ls_i2c.c. */
#include "ls_sdcard.h"

#include <string.h>

#include "esp_log.h"
#include "esp_vfs_fat.h"
#include "sdmmc_cmd.h"
#include "diskio_sdmmc.h"
#include "driver/sdmmc_host.h"
#include "esp_heap_caps.h"
#include "esp_idf_version.h"
#include "esp_attr.h"
#include "esp_system.h"
#include "soc/soc_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "freertos/idf_additions.h"

#include "ls_board.h"
#include "ls_textpack.h"
#include <stdio.h>
/* The call recorder's writer statistics, when it is linked in. */
void call_archive_debug_print(void) __attribute__((weak));

static const char *TAG = "ls_sdcard";

#if defined(LS_BOARD_SDIO_CLK_GPIO)

static sdmmc_card_t *s_card;
static char          s_name[24];

/* A mount that fails on the filesystem registers its path with the VFS before
   FatFs reads the card, then closes the path's lock when FatFs finds nothing.
   A task that opened or stat'ed a file there in between still holds that
   lock, and closing a held lock asserts: DIAG's SD test died this way on an
   unreadable card while the map engine looked for tiles (issue 33). So once
   boot is past, a mount proves the card on a path no other code opens and
   only then takes the real one. */
#define LS_SDCARD_PROBE "/sdprobe"
static bool s_tried; /* the boot mount has run */
static void (*s_mount_progress)(void);

/* `sd nocard`: one software restart that leaves the card alone, so a release
   check can walk the no-card paths (3.5.3 panicked opening SUB-GHZ on a board
   without a card, and no bench board was ever booted without one). Kept in
   RTC memory and honoured only after a software restart, for that whole boot:
   the reset button or a power cycle brings the card back. */
#define NOCARD_MAGIC 0x5D0FFCA2u
static RTC_NOINIT_ATTR uint32_t s_nocard_magic;
static int8_t s_nocard = -1;   /* -1 not decided yet, 0 normal boot, 1 test boot */

static bool nocard_boot(void)
{
    if (s_nocard < 0) {
        s_nocard = s_nocard_magic == NOCARD_MAGIC && esp_reset_reason() == ESP_RST_SW;
        s_nocard_magic = 0;
    }
    return s_nocard > 0;
}

/* One mount or unmount at a time: DIAG, FILES and the console all mount. */
static SemaphoreHandle_t mount_lock(void)
{
    static SemaphoreHandle_t s_lock;
    SemaphoreHandle_t m = __atomic_load_n(&s_lock, __ATOMIC_ACQUIRE);
    if (m) return m;
    SemaphoreHandle_t n = xSemaphoreCreateMutex();
    if (!n) return NULL;
    SemaphoreHandle_t want = NULL;
    if (__atomic_compare_exchange_n(&s_lock, &want, n, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
        return n;
    vSemaphoreDelete(n); /* another task made it first: use theirs */
    return want;
}

/* Raw read-only verification before any application sees the mount. CRC in
 * SDMMC catches bus errors; repeated sector samples catch unstable data. */
static esp_err_t verify_card(sdmmc_card_t *card)
{
    uint8_t *buf=heap_caps_aligned_alloc(64,8192,MALLOC_CAP_INTERNAL|MALLOC_CAP_DMA|MALLOC_CAP_8BIT);
    if(!buf) return ESP_ERR_NO_MEM;
    esp_err_t err=ESP_OK;
    size_t sectors=card->csd.capacity;
    if(card->csd.sector_size!=512 || sectors<8) err=ESP_ERR_INVALID_SIZE;
    for(int i=0;err==ESP_OK && i<3;i++) {
        size_t sector=i==0?0:i==1?sectors/2:sectors-8;
        err=sdmmc_read_sectors(card,buf,sector,8);
        if(err==ESP_OK) err=sdmmc_read_sectors(card,buf+4096,sector,8);
        if(err==ESP_OK && memcmp(buf,buf+4096,4096)) err=ESP_ERR_INVALID_CRC;
    }
    heap_caps_free(buf);
    return err;
}

#if SOC_SDMMC_PSRAM_DMA_CAPABLE && CONFIG_SPIRAM && ESP_IDF_VERSION < ESP_IDF_VERSION_VAL(5, 5, 4)
static esp_err_t sdcard_dma_info(int slot, esp_dma_mem_info_t *info)
{
    esp_err_t err = sdmmc_host_get_dma_info(slot, info);
    if (err == ESP_OK) {
        /* Keep SD transfer buffers out of the internal USB/BLE DMA heap. */
        info->extra_heap_caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
    }
    return err;
}
#endif

#ifdef LS_BOARD_SDCARD_LDO_CHAN
#include "esp_ldo_regulator.h"
/* The slot's I/O rail, held for the life of the boot like the panel's. */
static esp_ldo_channel_handle_t s_sd_ldo;
#endif

#if defined(LS_BOARD_SD_SPI_CS_GPIO)
/* The card is wired to plain GPIOs, one data line: SPI, on the host the LoRa
   and LR bridge drivers leave alone on this board. */
#include "driver/sdspi_host.h"
#include "driver/spi_master.h"
#ifdef LS_BOARD_PIO_SD_DET_N
#include "ls_pio.h"
#endif
#define SD_WHERE "SPI"

static esp_err_t mount_at(const char *path, int *freq_khz, sdmmc_card_t **out)
{
    *out = NULL;
#ifdef LS_BOARD_PIO_SD_DET_N
    bool empty = false;
    if (ls_pio_release(LS_BOARD_PIO_SD_DET_N, true) == ESP_OK) {
        vTaskDelay(pdMS_TO_TICKS(2));
        if (ls_pio_read(LS_BOARD_PIO_SD_DET_N, &empty) == ESP_OK && empty) return ESP_ERR_NOT_FOUND;
    }
#endif
    static bool s_spi;
    esp_err_t err;
    if (!s_spi) {
        const spi_bus_config_t bus = {
            .mosi_io_num = LS_BOARD_SD_SPI_MOSI_GPIO, .miso_io_num = LS_BOARD_SD_SPI_MISO_GPIO,
            .sclk_io_num = LS_BOARD_SD_SPI_SCLK_GPIO, .quadwp_io_num = -1, .quadhd_io_num = -1,
            .max_transfer_sz = 16 * 1024,
        };
        if ((err = spi_bus_initialize(SPI3_HOST, &bus, SPI_DMA_CH_AUTO)) != ESP_OK) return err;
        gpio_pullup_en((gpio_num_t)LS_BOARD_SD_SPI_MISO_GPIO);
        s_spi = true;
    }
    sdmmc_host_t host = SDSPI_HOST_DEFAULT();
    host.slot = SPI3_HOST;
    host.max_freq_khz = *freq_khz > 0 ? *freq_khz : SDMMC_FREQ_DEFAULT;
    sdspi_device_config_t dev = SDSPI_DEVICE_CONFIG_DEFAULT();
    dev.gpio_cs = LS_BOARD_SD_SPI_CS_GPIO;
    dev.host_id = SPI3_HOST;
    const esp_vfs_fat_mount_config_t mount = {
        .format_if_mount_failed = false,                 /* never */
        .max_files = 8,
        .allocation_unit_size = 16 * 1024,
    };
    sdmmc_card_t *card = NULL;
    for (int khz = host.max_freq_khz; ; khz = 10000) {
        host.max_freq_khz = khz;
        err = esp_vfs_fat_sdspi_mount(path, &host, &dev, &mount, &card);
        if (err == ESP_OK) err = verify_card(card);
        if (err == ESP_OK) break;
        if (card) { esp_vfs_fat_sdcard_unmount(path, card); card = NULL; }
        if (err == ESP_FAIL || khz <= 10000) break;      /* no filesystem: speed will not help */
        ESP_LOGW(TAG, "SD %d kHz init/verify failed (%s); retrying 10 MHz", khz, esp_err_to_name(err));
    }
    *freq_khz = host.max_freq_khz;
    *out = card;
    return err;
}
#else
#define SD_WHERE "SDIO1"
/* Background card commands run on their own task, sd_txn.

   The card shares the SDMMC host with the ESP32-C6 link, and IDF serialises
   both slots with one mutex. The C6 reader (sdio_read, priority 23) waits on
   it whenever a card command is in flight, so the task sending the command
   inherits 23, and FreeRTOS drops an inherited priority only once the task
   holds no mutex at all. A card reader holding anything else (carto-idle
   holds its command lock for a whole step, an fread its FILE lock) stayed at
   23 after the command and did its parsing above the UI. On an LR2021
   board with ~95 map cells, carto-idle took 62-90% of core 1 at p23 for 8 s
   after HOME appeared, frames ran up to 850 ms and an app opened in that
   window took 590 ms to present, half drawn on the glass meanwhile.

   A task below the UI hands its command to sd_txn, which holds nothing else,
   so the boost ends with the command; the caller waits on a binary
   semaphore, which lends no priority. sd_txn runs at the caller's current
   priority. The UI and everything above it keep
   calling the host directly: no handoff cost where latency matters. */
#define SD_TXN_BELOW 4   /* ls_tui's priority (compact_ui.cpp) */
static TaskHandle_t      s_txn_task;
static SemaphoreHandle_t s_txn_one, s_txn_go, s_txn_done;
static int               s_txn_slot;
static sdmmc_command_t  *s_txn_cmd;
static esp_err_t         s_txn_err;

static void sd_txn(void *arg)
{
    (void)arg;
    for (;;) {
        xSemaphoreTake(s_txn_go, portMAX_DELAY);
        s_txn_err = sdmmc_host_do_transaction(s_txn_slot, s_txn_cmd);
        xSemaphoreGive(s_txn_done);
    }
}

static esp_err_t sd_send(int slot, sdmmc_command_t *cmd)
{
    if (!s_txn_task) return sdmmc_host_do_transaction(slot, cmd);
    /* Base priority: a background task lent the UI's priority still holds
       whatever made the UI wait, and must not pick up 23 on top. */
    TaskStatus_t me;
    vTaskGetInfo(NULL, &me, pdFALSE, eRunning);
    if (me.uxBasePriority >= SD_TXN_BELOW) return sdmmc_host_do_transaction(slot, cmd);
    xSemaphoreTake(s_txn_one, portMAX_DELAY);
    s_txn_slot = slot;
    s_txn_cmd = cmd;
    vTaskPrioritySet(s_txn_task, uxTaskPriorityGet(NULL));
    xSemaphoreGive(s_txn_go);
    xSemaphoreTake(s_txn_done, portMAX_DELAY);
    const esp_err_t err = s_txn_err;
    xSemaphoreGive(s_txn_one);
    return err;
}

#include "ls_sd_again.h"
static esp_err_t sd_do_transaction(int slot, sdmmc_command_t *cmd)
{
    const sdmmc_card_t *card = s_card;               /* none while mounting: a card that is not up yet is not asked twice */
    esp_err_t err = ls_sd_again(slot, cmd, card ? card->rca : 0, sd_send);
    if (!card && s_mount_progress && cmd->data && err == ESP_OK && cmd->error == ESP_OK)
        s_mount_progress();
    return err;
}

static void sd_txn_start(void)
{
    const UBaseType_t caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
    if (s_txn_task) return;
    if (!s_txn_one) s_txn_one = xSemaphoreCreateMutexWithCaps(caps);
    if (!s_txn_go) s_txn_go = xSemaphoreCreateBinaryWithCaps(caps);
    if (!s_txn_done) s_txn_done = xSemaphoreCreateBinaryWithCaps(caps);
    if (s_txn_one && s_txn_go && s_txn_done &&
        xTaskCreatePinnedToCoreWithCaps(sd_txn, "sd_txn", 4096, NULL, 1, &s_txn_task,
                                        tskNO_AFFINITY, caps) == pdPASS)
        return;
    s_txn_task = NULL;
    ESP_LOGW(TAG, "sd_txn unavailable; card commands run on the caller");
}

/* Mounts the card at `path`: first at *freq_khz (0 = the build's own top
   speed), then at 20 MHz if that will not init or verify. *freq_khz comes
   back as the speed of the last try, so a second mount can start there. */
static esp_err_t mount_at(const char *path, int *freq_khz, sdmmc_card_t **out)
{
    sdmmc_host_t host = SDMMC_HOST_DEFAULT();
    /* The other slot on this board is the ESP32-C6 link, and the
       shared default points at it - which is the whole reason this file
       exists. */
    /* SLOT 0, WHICH IS THE ONE THIS CARD IS PHYSICALLY WIRED TO. */

    host.slot = SDMMC_HOST_SLOT_0;
    /* Deinitializing only our slot preserves the live esp_hosted C6 link. */
    host.flags |= SDMMC_HOST_FLAG_DEINIT_ARG;
    host.deinit_p = sdmmc_host_deinit_slot;
    host.flags &= ~SDMMC_HOST_FLAG_DDR; /* 3.3 V SDR, never UHS/DDR */
    sd_txn_start();
    host.do_transaction = sd_do_transaction;
#ifdef CONFIG_LS_SD_MAX_FREQ_KHZ
    host.max_freq_khz = CONFIG_LS_SD_MAX_FREQ_KHZ;
#endif
    if (*freq_khz > 0) host.max_freq_khz = *freq_khz;
#if SOC_SDMMC_PSRAM_DMA_CAPABLE && CONFIG_SPIRAM && ESP_IDF_VERSION < ESP_IDF_VERSION_VAL(5, 5, 4)
    host.get_dma_info = sdcard_dma_info;
#endif

    sdmmc_slot_config_t slot = SDMMC_SLOT_CONFIG_DEFAULT();
    slot.clk = LS_BOARD_SDIO_CLK_GPIO;
    slot.cmd = LS_BOARD_SDIO_CMD_GPIO;
    slot.d0  = LS_BOARD_SDIO_D0_GPIO;
#if defined(LS_BOARD_SDIO_D1_GPIO)
    slot.d1  = LS_BOARD_SDIO_D1_GPIO;
    slot.d2  = LS_BOARD_SDIO_D2_GPIO;
    slot.d3  = LS_BOARD_SDIO_D3_GPIO;
    slot.width = 4;
#else
    slot.width = 1;
#endif
    /* External 10K pull-ups are fitted; weak internal pulls are unnecessary. */
    slot.flags = 0;

    const esp_vfs_fat_mount_config_t mount = {
        /* NEVER true, and this is the line to read twice. */

        .format_if_mount_failed = false,
#if defined(CONFIG_LS_BOARD_T_DISPLAY_P4) && CONFIG_LS_BOARD_T_DISPLAY_P4
        .max_files = 24, /* cellset + places + download, alongside recordings */
#else
        .max_files = 8,
#endif
        .allocation_unit_size = 16 * 1024,
    };

    sdmmc_card_t *card = NULL;
    esp_err_t err = esp_vfs_fat_sdmmc_mount(path, &host, &slot, &mount, &card);
    if(err==ESP_OK) err=verify_card(card);
    if(err!=ESP_OK && host.max_freq_khz>SDMMC_FREQ_DEFAULT) {
        ESP_LOGW(TAG,"SD %d kHz init/verify failed (%s); retrying 20 MHz",
                 host.max_freq_khz,esp_err_to_name(err));
        if(card) { esp_vfs_fat_sdcard_unmount(path,card); card=NULL; }
        host.max_freq_khz=SDMMC_FREQ_DEFAULT;
        err=esp_vfs_fat_sdmmc_mount(path,&host,&slot,&mount,&card);
        if(err==ESP_OK) err=verify_card(card);
    }
    if (err != ESP_OK && card) { esp_vfs_fat_sdcard_unmount(path, card); card = NULL; }
    *freq_khz = host.max_freq_khz;
    *out = card;
    return err;
}
#endif

/* The first mount at boot lands straight on the real path; later ones prove
   the card on the probe path first (see s_tried). */
static esp_err_t mount_once(int *freq)
{
    if (!s_tried)
        /* Boot's own mount, before the tasks that read the card start. */
        return mount_at(LS_SDCARD_MOUNT, freq, &s_card);
    sdmmc_card_t *probe = NULL;
    esp_err_t err = mount_at(LS_SDCARD_PROBE, freq, &probe);
    if (err == ESP_OK) {
        esp_vfs_fat_sdcard_unmount(LS_SDCARD_PROBE, probe);
        err = mount_at(LS_SDCARD_MOUNT, freq, &s_card);
    }
    return err;
}

#ifdef LS_BOARD_XL_SD_PWR_EN
#include "ls_xl9535.h"
/* The card's rail (SD_PWEN, active low) is switched on at power-up and never
   again. A warm restart - a panic, an update - leaves the card powered in
   whatever state it was in, and a card that then will not answer the init
   sequence stays that way until the battery comes out: the board runs as
   if it had no card, and captures go to internal flash. Off long enough to
   discharge, then on, is a real power-on reset for it. */
static bool power_cycle_card(void)
{
    if (ls_xl9535_out(LS_BOARD_XL_SD_PWR_EN, true) != ESP_OK) return false;
    vTaskDelay(pdMS_TO_TICKS(300));
    if (ls_xl9535_out(LS_BOARD_XL_SD_PWR_EN, false) != ESP_OK) return false;
    vTaskDelay(pdMS_TO_TICKS(50));
    return true;
}
#endif

static esp_err_t mount_locked(void)
{
    if (s_card) return ESP_OK;
    if (nocard_boot()) {
        s_tried = true;
        ESP_LOGW(TAG, "test boot without the card (sd nocard); reset to use it again");
        return ESP_ERR_NOT_FOUND;
    }
#ifdef LS_BOARD_SDCARD_LDO_CHAN
    if (!s_sd_ldo) {
        esp_ldo_channel_config_t ldo = { .chan_id = LS_BOARD_SDCARD_LDO_CHAN, .voltage_mv = 3300 };
        esp_err_t lerr = esp_ldo_acquire_channel(&ldo, &s_sd_ldo);
        if (lerr != ESP_OK) {
            ESP_LOGE(TAG, "SD rail (LDO %d) refused: %s", LS_BOARD_SDCARD_LDO_CHAN, esp_err_to_name(lerr));
            return lerr;
        }
    }
#endif

    int freq = 0;
    esp_err_t err = mount_once(&freq);
#ifdef LS_BOARD_XL_SD_PWR_EN
    /* ESP_FAIL is a card that answered and has no filesystem: power will not
       change that. Anything else may be a card that is there and stuck. With
       no card at all this costs about 0.4 s. */
    if (err != ESP_OK && err != ESP_FAIL && err != ESP_ERR_NO_MEM && power_cycle_card()) {
        ESP_LOGW(TAG, "SD did not answer (%s); power-cycled the card, trying again",
                 esp_err_to_name(err));
        freq = 0;
        err = mount_once(&freq);
    }
#endif
    s_tried = true;
    if (err != ESP_OK) {
        s_card = NULL;
        /* Told apart, because they need different things done about them. */
        if (err == ESP_FAIL)
            ESP_LOGE(TAG, "card found but no readable filesystem on it - "
                          "NOT formatting; mount it elsewhere and look");
#if defined(LS_BOARD_SD_SPI_CS_GPIO)
        else
            ESP_LOGW(TAG, "no card on SPI (cs %d): %s", LS_BOARD_SD_SPI_CS_GPIO, esp_err_to_name(err));
#else
        else
            ESP_LOGE(TAG, "no card on SDIO1 (clk %d cmd %d d0 %d): %s",
                     LS_BOARD_SDIO_CLK_GPIO, LS_BOARD_SDIO_CMD_GPIO,
                     LS_BOARD_SDIO_D0_GPIO, esp_err_to_name(err));
#endif
        return err;
    }

    snprintf(s_name, sizeof(s_name), "%s", s_card->cid.name);
    ESP_LOGI(TAG, "mounted %s at %s, %llu MB, %d bit, %d kHz",
             s_name, LS_SDCARD_MOUNT,
             ((uint64_t)s_card->csd.capacity) * s_card->csd.sector_size
                 / (1024 * 1024),
             1 << s_card->log_bus_width, freq);
    sdmmc_card_print_info(stdout,s_card);
    return ESP_OK;
}

esp_err_t ls_sdcard_mount_boot(void (*progress)(void))
{
    if (s_card) return ESP_OK;
    SemaphoreHandle_t lk = mount_lock();
    if (lk) xSemaphoreTake(lk, portMAX_DELAY);
    if (!s_tried) s_mount_progress = progress;
    const esp_err_t err = mount_locked();
    s_mount_progress = NULL;
    if (lk) xSemaphoreGive(lk);
    return err;
}

esp_err_t ls_sdcard_mount(void) { return ls_sdcard_mount_boot(NULL); }

void ls_sdcard_unmount(void)
{
    SemaphoreHandle_t lk = mount_lock();
    if (lk) xSemaphoreTake(lk, portMAX_DELAY);
    if (s_card) {
        esp_vfs_fat_sdcard_unmount(LS_SDCARD_MOUNT, s_card);
        s_card = NULL;
        s_name[0] = 0;
    }
    if (lk) xSemaphoreGive(lk);
}

bool ls_sdcard_mounted(void) { return s_card != NULL; }

void ls_sdcard_nocard_restart(void)
{
    s_nocard_magic = NOCARD_MAGIC;
    esp_restart();
}

bool ls_sdcard_nocard(void) { return nocard_boot(); }

const char *ls_sdcard_name(void) { return s_card ? s_name : NULL; }

bool ls_sdcard_size(uint64_t *total, uint64_t *free_bytes)
{
    if (total) *total = 0;
    if (free_bytes) *free_bytes = 0;
    if (!s_card) return false;

    uint64_t t = 0, f = 0;
    if (esp_vfs_fat_info(LS_SDCARD_MOUNT, &t, &f) != ESP_OK) return false;
    if (total) *total = t;
    if (free_bytes) *free_bytes = f;
    return true;
}

esp_err_t ls_sdcard_check(uint64_t *total, uint64_t *free_bytes)
{
    if (!ls_sdcard_size(total, free_bytes)) return ESP_FAIL;
    uint8_t *buf = heap_caps_aligned_alloc(64, 512,
        MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA | MALLOC_CAP_8BIT);
    if (!buf) return ESP_ERR_NO_MEM;
    esp_err_t err = sdmmc_read_sectors(s_card, buf, 0, 1);
    heap_caps_free(buf);
    return err;
}

void ls_sdcard_diagnostics(void)
{
    if (!s_card) {
        const esp_err_t err = ls_sdcard_mount();
        if (err != ESP_OK) {
            LS_PRINTF(t_ls_sdcard_sd_not_mounted_s, "sd: not mounted (%s)\n", esp_err_to_name(err));
#if defined(LS_BOARD_SD_SPI_CS_GPIO)
            printf("sd: SPI cs %d sclk %d mosi %d miso %d\n", LS_BOARD_SD_SPI_CS_GPIO,
                   LS_BOARD_SD_SPI_SCLK_GPIO, LS_BOARD_SD_SPI_MOSI_GPIO, LS_BOARD_SD_SPI_MISO_GPIO);
#else
            LS_PRINTF(t_ls_sdcard_sd_sdio1_clk_d, "sd: SDIO1 clk %d cmd %d d0-d3 %d %d %d %d\n",
                   LS_BOARD_SDIO_CLK_GPIO, LS_BOARD_SDIO_CMD_GPIO,
                   LS_BOARD_SDIO_D0_GPIO, LS_BOARD_SDIO_D1_GPIO,
                   LS_BOARD_SDIO_D2_GPIO, LS_BOARD_SDIO_D3_GPIO);
#endif
            return;
        }
    }

    uint64_t total = 0, freeb = 0;
    ls_sdcard_size(&total, &freeb);
    printf("sd: %s at %s\n", s_name, LS_SDCARD_MOUNT);
    LS_PRINTF(t_ls_sdcard_sd_llu_mb_free, "sd: %llu MB free of %llu MB\n",
           freeb / (1024 * 1024), total / (1024 * 1024));
    sdmmc_card_print_info(stdout, s_card);
#ifndef LS_BOARD_SD_SPI_CS_GPIO
    printf("sd: %lu transfers failed since power-up, %lu went through the second time", (unsigned long)s_sd_errors.failed,
           (unsigned long)s_sd_errors.healed);
    if (s_sd_errors.failed) printf("; last: command %d, %d bytes, 0x%x", s_sd_errors.last_op, s_sd_errors.last_bytes, s_sd_errors.last_err);
    printf("\n");
#endif
    if (call_archive_debug_print) call_archive_debug_print();
}

bool ls_sdcard_ff_path(const char *path, char *out, size_t n)
{
    const size_t m = strlen(LS_SDCARD_MOUNT);
    if (!s_card || !path || strncmp(path, LS_SDCARD_MOUNT, m) || (path[m] && path[m] != '/'))
        return false;
    const BYTE pdrv = ff_diskio_get_pdrv_card(s_card);
    if (pdrv == 0xFF) return false;
    const int w = snprintf(out, n, "%u:%s", (unsigned)pdrv, path[m] ? path + m : "/");
    return w > 0 && (size_t)w < n;
}

#else  /* the board declares no SDIO pins */

esp_err_t ls_sdcard_mount(void) { return ESP_ERR_NOT_SUPPORTED; }
esp_err_t ls_sdcard_mount_boot(void (*progress)(void))
{
    (void)progress;
    return ESP_ERR_NOT_SUPPORTED;
}
void ls_sdcard_unmount(void) { }
bool ls_sdcard_mounted(void) { return false; }
void ls_sdcard_nocard_restart(void) { }
bool ls_sdcard_nocard(void) { return false; }
const char *ls_sdcard_name(void) { return NULL; }
bool ls_sdcard_size(uint64_t *total, uint64_t *free_bytes)
{
    if (total) *total = 0;
    if (free_bytes) *free_bytes = 0;
    return false;
}
esp_err_t ls_sdcard_check(uint64_t *total, uint64_t *free_bytes)
{
    ls_sdcard_size(total, free_bytes);
    return ESP_ERR_NOT_SUPPORTED;
}
bool ls_sdcard_ff_path(const char *path, char *out, size_t n)
{
    (void)path; (void)out; (void)n; return false;
}
void ls_sdcard_diagnostics(void)
{
    printf("sd: this board declares no SDIO pins\n");
}

#endif
