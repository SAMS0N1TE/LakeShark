/* Just enough of the IDF's headers for sdmmc_transaction.c on the PC, and the controller's calls,
 * which the model in test_idf_sdmmc_recover.c answers. */
#pragma once
#include <assert.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef int esp_err_t;
#define ESP_OK 0
#define ESP_FAIL -1
#define ESP_ERR_NO_MEM 0x101
#define ESP_ERR_INVALID_ARG 0x102
#define ESP_ERR_INVALID_STATE 0x103
#define ESP_ERR_INVALID_SIZE 0x104
#define ESP_ERR_NOT_FOUND 0x105
#define ESP_ERR_TIMEOUT 0x107
#define ESP_ERR_INVALID_RESPONSE 0x108
#define ESP_ERR_INVALID_CRC 0x109
#define ESP_LOGE(tag, ...) said(__VA_ARGS__)
#define ESP_LOGW(tag, ...) said(__VA_ARGS__)
#define ESP_LOGD(tag, ...) ((void)0)
#define ESP_LOGV(tag, ...) ((void)0)
void said(const char *f, ...);

typedef void *QueueHandle_t, *SemaphoreHandle_t;
typedef uint32_t TickType_t;
#define portMAX_DELAY 0xffffffffu
#define portTICK_PERIOD_MS 1
#define pdMS_TO_TICKS(ms) (ms)
#define pdFALSE 0
#define pdTRUE 1
SemaphoreHandle_t xSemaphoreCreateMutex(void);
void vSemaphoreDelete(SemaphoreHandle_t s);
int xSemaphoreTake(SemaphoreHandle_t s, TickType_t t);
int xSemaphoreGive(SemaphoreHandle_t s);
int xQueueReceive(QueueHandle_t q, void *to, TickType_t t);
void xQueueReset(QueueHandle_t q);
void vTaskDelay(TickType_t t);
int usleep(unsigned us);
int64_t esp_timer_get_time(void);
#define SOC_CACHE_INTERNAL_MEM_VIA_L1CACHE 1
#define SOC_SDMMC_NUM_SLOTS 2
#define ESP_CACHE_MSYNC_FLAG_DIR_C2M 1
#define ESP_CACHE_MSYNC_FLAG_DIR_M2C 2
esp_err_t esp_cache_msync(void *p, size_t n, int flags);
esp_err_t sdmmc_host_check_buffer_alignment(int slot, const void *p, size_t n);

typedef esp_err_t (*volt_cb_t)(void *, int);
typedef struct {
    uint32_t opcode, arg, response[4];
    void *data;
    size_t datalen, buflen, blklen;
    int flags;
    esp_err_t error;
    uint32_t timeout_ms;
    volt_cb_t volt_switch_cb;
    void *volt_switch_cb_arg;
} sdmmc_command_t;
#define SCF_CMD_AC 0
#define SCF_RSP_R1 (SCF_RSP_PRESENT | SCF_RSP_CRC)
#define SCF_CMD_READ 0x0040
#define SCF_RSP_PRESENT 0x0100
#define SCF_RSP_136 0x0200
#define SCF_RSP_CRC 0x0400
#define SCF_WAIT_BUSY 0x2000
#define MMC_GO_IDLE_STATE 0
#define SD_SWITCH_VOLTAGE 11
#define MMC_STOP_TRANSMISSION 12
#define MMC_SEND_STATUS 13
#define MMC_READ_DAT_UNTIL_STOP 11
#define MMC_READ_BLOCK_SINGLE 17
#define MMC_READ_BLOCK_MULTIPLE 18
#define MMC_WRITE_DAT_UNTIL_STOP 20
#define MMC_WRITE_BLOCK_SINGLE 24
#define MMC_WRITE_BLOCK_MULTIPLE 25
#define SD_IO_RW_EXTENDED 53
#define MMC_APP_CMD 55

typedef struct {
    uint32_t cmd_index, response_expect, response_long, check_response_crc, data_expected, rw, send_auto_stop, wait_complete,
             stop_abort_cmd, send_init, card_num, update_clk_reg, volt_switch, use_hold_reg, start_command;
} sdmmc_hw_cmd_t;
#define SDMMC_INTMASK_CD       0x0001u
#define SDMMC_INTMASK_RESP_ERR 0x0002u
#define SDMMC_INTMASK_CMD_DONE 0x0004u
#define SDMMC_INTMASK_DATA_OVER 0x0008u
#define SDMMC_INTMASK_RCRC     0x0040u
#define SDMMC_INTMASK_DCRC     0x0080u
#define SDMMC_INTMASK_RTO      0x0100u
#define SDMMC_INTMASK_DTO      0x0200u
#define SDMMC_INTMASK_HTO      0x0400u
#define SDMMC_INTMASK_VOLT_SW  0x0400u
#define SDMMC_INTMASK_HLE      0x1000u
#define SDMMC_INTMASK_SBE      0x2000u
#define SDMMC_INTMASK_EBE      0x8000u
#define SDMMC_LL_SD_EVENT_MASK 0xffffu
#define SDMMC_IDMAC_INTMASK_TI 0x1u
#define SDMMC_IDMAC_INTMASK_RI 0x2u
#define SDMMC_IDMAC_INTMASK_NI 0x100u

typedef struct { struct { int fifo_reset; } ctrl; uint32_t resp[4]; } sdmmc_dev_t;
extern sdmmc_dev_t SDMMC;
void sdmmc_ll_reset_controller(sdmmc_dev_t *hw);
void sdmmc_ll_reset_dma(sdmmc_dev_t *hw);
void sdmmc_ll_reset_fifo(sdmmc_dev_t *hw);
bool sdmmc_ll_is_controller_reset_done(sdmmc_dev_t *hw);
bool sdmmc_ll_is_dma_reset_done(sdmmc_dev_t *hw);
bool sdmmc_ll_is_fifo_reset_done(sdmmc_dev_t *hw);
void sdmmc_ll_stop_dma(sdmmc_dev_t *hw);
void sdmmc_ll_init_dma(sdmmc_dev_t *hw);
void sdmmc_ll_clear_interrupt(sdmmc_dev_t *hw, uint32_t mask);
void sdmmc_ll_clear_idsts_interrupt(sdmmc_dev_t *hw, uint32_t mask);
void sdmmc_ll_enable_global_interrupt(sdmmc_dev_t *hw, bool on);
bool sdmmc_ll_is_card_detected(sdmmc_dev_t *hw, int slot);
bool sdmmc_ll_is_card_write_protected(sdmmc_dev_t *hw, int slot);
bool sdmmc_ll_is_command_taken(sdmmc_dev_t *hw);
void sdmmc_ll_set_command_arg(sdmmc_dev_t *hw, uint32_t arg);
void sdmmc_ll_set_command(sdmmc_dev_t *hw, sdmmc_hw_cmd_t cmd);
void sdmmc_host_set_cclk_always_on(int slot, bool on);
#define SLOT_CHECK(slot) do { if ((slot) < 0 || (slot) > 1) return ESP_ERR_INVALID_ARG; } while (0)
