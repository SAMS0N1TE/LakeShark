/* A card transfer can fail and the card be fine: the controller ran dry in the middle of a write
   because memory or the interrupt came too late, or the card stood still longer than the driver
   waits. The driver frees the controller (bench/patches, sdmmc-timeout-*). The same sectors sent
   again do no harm, so the transfer is repeated once, as soon as the card says it is ready: whoever
   is writing then sees a slow write, not a failed one, and FatFs keeps the file open. A card that is
   gone does not answer the question, and one that is not ready in time is given up; both leave the
   error as it was. Counted, so that the ones that healed are seen too ('sd'). */
#pragma once
#define LS_SD_READY_MS 8000

typedef struct { uint32_t failed, healed; int last_op, last_bytes; esp_err_t last_err; } ls_sd_errors_t;
static ls_sd_errors_t s_sd_errors;

static esp_err_t ls_sd_again(int slot, sdmmc_command_t *cmd, uint32_t rca, esp_err_t (*send)(int, sdmmc_command_t *))
{
    esp_err_t err = send(slot, cmd);
    if (!cmd->data || !rca || (err == ESP_OK && cmd->error == ESP_OK)) return err;
    /* Refused before it reached the card (a bad buffer): the same again would be refused again. */
    if (err != ESP_OK && err != ESP_ERR_TIMEOUT) return err;
    s_sd_errors.failed++;
    s_sd_errors.last_op = (int)cmd->opcode;
    s_sd_errors.last_bytes = (int)cmd->datalen;
    s_sd_errors.last_err = cmd->error != ESP_OK ? cmd->error : err;
    for (int waited = 0; waited < LS_SD_READY_MS; waited += 20) {
        sdmmc_command_t ask = { .opcode = MMC_SEND_STATUS, .arg = rca << 16, .flags = SCF_CMD_AC | SCF_RSP_R1, .timeout_ms = 1000 };
        if (send(slot, &ask) != ESP_OK || ask.error != ESP_OK) return err;
        if ((ask.response[0] & 1u << 8) && (ask.response[0] >> 9 & 15) == 4) {      /* ready for data, waiting for a transfer */
            ESP_LOGW("sdcard", "command %d (%d bytes) failed (0x%x), card ready after %d ms: sent again", (int)cmd->opcode,
                     (int)cmd->datalen, s_sd_errors.last_err, waited);
            err = send(slot, cmd);
            if (err == ESP_OK && cmd->error == ESP_OK) s_sd_errors.healed++;
            return err;
        }
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    ESP_LOGE("sdcard", "card not ready after %d s", LS_SD_READY_MS / 1000);
    return err;
}
