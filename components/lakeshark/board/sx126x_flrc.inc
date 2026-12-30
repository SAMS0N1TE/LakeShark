/* SPDX-License-Identifier: GPL-3.0-or-later
 * 260 kbps FLRC on the SX1262: its FSK modem at 65 kHz deviation, with the
 * transform and the code in software. It exchanges frames with an LR2021's
 * FLRC modem and with another SX1262. */
#include "ls_flrc_fsk.h"

static struct {
    uint8_t (*work)[16];            /* the decoder's paths; set for a FLRC session */
    uint8_t wire[LS_FLRC_WIRE_MAX];
    uint32_t sync;
    uint8_t cr, bytes;
} s_flrc;

static void flrc_close(void)
{
    heap_caps_free(s_flrc.work);
    s_flrc.work = NULL;
}

static esp_err_t flrc_open(const ls_fsk_cfg_t *cfg, ls_fsk_cfg_t *fsk)
{
    if (s_fsk_active) return ESP_ERR_INVALID_STATE;
    const unsigned coded = (ls_flrc_wire_bits(cfg->flrc_cr, cfg->payload_bytes) + 7) / 8;
    if (cfg->flrc != LS_LORA_FLRC_260 || cfg->flrc_cr > 3 || !cfg->payload_bytes ||
        cfg->payload_bytes > 255 || coded + 5 > LS_FLRC_WIRE_MAX) return ESP_ERR_NOT_SUPPORTED;
    flrc_close();
    s_flrc.work = heap_caps_malloc((8u * cfg->payload_bytes + LS_FLRC_TAIL) * 16u,
                                   MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_flrc.work) return ESP_ERR_NO_MEM;
    s_flrc.sync = cfg->sync_word;
    s_flrc.cr = cfg->flrc_cr;
    s_flrc.bytes = (uint8_t)cfg->payload_bytes;
    *fsk = *cfg;
    fsk->flrc = fsk->flrc_cr = 0;
    fsk->bitrate = 260000;
    fsk->deviation_hz = 65000;
    fsk->bandwidth_hz = 467000;
    fsk->preamble_bits = 64;
    fsk->sync_bits = 32;
    fsk->sync_word = ls_flrc_wire_sync(cfg->sync_word);
    fsk->payload_bytes = (uint8_t)coded;
    return ESP_OK;
}

/* A sender starts with FLRC's own lead-in, a receiver waits for the sync. */
static esp_err_t flrc_sync(bool sending)
{
    const uint32_t word = sending ? 0xAAA43EE2u : ls_flrc_wire_sync(s_flrc.sync);
    esp_err_t err = ESP_OK;
    for (int i = 0; i < 4 && err == ESP_OK; i++)
        err = write_reg((uint16_t)(0x06c0 + i), (uint8_t)(word >> (24 - i * 8)));
    return err;
}

static size_t flrc_frame(const uint8_t **data, size_t len)
{
    if (len != s_flrc.bytes) return 0;
    len = ls_flrc_encode(s_flrc.wire, sizeof(s_flrc.wire), s_flrc.sync, s_flrc.cr, *data, (unsigned)len);
    *data = s_flrc.wire;
    return len;
}

static int flrc_receive(uint8_t *out, const uint8_t *wire)
{
    (void)ls_flrc_decode(out, s_flrc.bytes, s_flrc.sync, s_flrc.cr, wire, s_flrc.work);
    return s_flrc.bytes;
}
