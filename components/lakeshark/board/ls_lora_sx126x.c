/* The SX126x backend of ls_lora.c: the code that used to be ls_lora.c, moved
   whole. See ls_lora.h for why BUSY and DIO1 shape it, and ls_lora_priv.h for
   what the dispatcher in ls_lora.c owns (SPI device, BUSY, packet buffer,
   reset, chip detection). */
#include "../core/ls_mem_plain.h"
#include "ls_lora.h"
#include "ls_lora_priv.h"
#include "ls_board_hw.h"
/* RADIOS > ANTENNAS AUTO: the switch follows each retune (absent in host builds). */
#pragma weak ls_board_hw_antenna_follow

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "esp_rom_sys.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "ls_board.h"
#include "ls_spi.h"
#include "ls_xl9535.h"
#include "ls_lora_port.h"
#include "ls_textpack.h"

static const char *TAG = "ls_lora";

/* The ladder is shared with the sweep plan in ls_lora.c, which is the half of
   this that every board has. */
#define BW_LADDER   ls_lora_sx126x_bw_ladder
#define BW_LADDER_N ls_lora_sx126x_bw_ladder_n

/* How long one ls_lora_scan_pass may run before it hands back. */
#define SCAN_PASS_BUDGET_US 20000

#if LS_LORA_WIRED


/* SX1262 opcodes, datasheet table 11-1. */
#define OP_GET_STATUS       0xC0
#define OP_SET_STANDBY      0x80
#define OP_READ_REGISTER    0x1D
#define OP_WRITE_REGISTER   0x0D
#define OP_WRITE_BUFFER     0x0E
#define OP_READ_BUFFER      0x1E
#define OP_SET_TX           0x83
#define OP_SET_RX           0x82
#define OP_SET_RF_FREQ      0x86
#define OP_SET_PKT_TYPE     0x8A
#define OP_SET_TX_PARAMS    0x8E
#define OP_SET_PA_CFG       0x95
#define OP_SET_BUF_BASE     0x8F
#define OP_SET_MOD_PARAMS   0x8B
#define OP_SET_PKT_PARAMS   0x8C
#define OP_SET_DIO_IRQ      0x08
#define OP_GET_IRQ_STATUS   0x12
#define OP_CLR_IRQ_STATUS   0x02
#define OP_SET_DIO2_RFSW    0x9D
#define OP_SET_DIO3_TCXO    0x97
#define OP_CAL              0x89
#define OP_CAL_IMAGE        0x98
#define OP_SET_REGULATOR    0x96
#define OP_SET_FALLBACK     0x93
#define OP_GET_RX_BUF_STAT  0x13
#define OP_GET_PKT_STATUS   0x14
#define OP_GET_RSSI_INST    0x15

#define STANDBY_RC       0x00
/* Standby with the crystal LEFT RUNNING. */

#define STANDBY_XOSC     0x01
#define PKT_TYPE_LORA    0x01

/* IRQ bits, datasheet table 13-29. */
#define IRQ_TX_DONE      (1u << 0)
#define IRQ_RX_DONE      (1u << 1)
#define IRQ_HEADER_ERR   (1u << 5)
#define IRQ_CRC_ERR      (1u << 6)
#define IRQ_TIMEOUT      (1u << 9)

/* Registers touched by hand. */
#define REG_LORA_SYNCWORD   0x0740
#define REG_LORA_RX_CRC     0x076B   /* bit 4: the last header announced a checksum */
#define REG_OCP             0x08E7
#define REG_RX_GAIN         0x08AC
#define REG_TX_CLAMP        0x08D8

/* The one transmit in a thousand that never raises TX_DONE must not wedge the
   sender for good. The longest legal frame here is well under 5 s. */
#define TX_TIMEOUT_MS    8000

/* Forward declarations: the ops table at the bottom is the only user. */
static esp_err_t sx_scan_end(void);
static uint32_t  sx_airtime_ms(int len);

/* One command: opcode, then any parameters, then any reply. The SX1262 is
   full duplex and returns a status byte during the opcode, but nothing here
   needs it, so the transaction is kept simple deliberately. */
static esp_err_t cmd(uint8_t opcode, const uint8_t *tx, size_t tx_len,
                     uint8_t *rx, size_t rx_len)
{
    if (!ls_lora_hw_dev()) return ESP_ERR_INVALID_STATE;
    uint8_t buf[16];
    size_t n = 1 + tx_len + rx_len;
    if (n > sizeof(buf)) return ESP_ERR_INVALID_SIZE;

    /* The BUSY wait and the transaction are one unit: another task's command
       between them would start the part working again under this one. */
    ls_lora_hw_lock();
    if (!ls_lora_hw_wait_not_busy(20)) {
        ls_lora_hw_unlock();
        ESP_LOGW(TAG, "busy stuck high before 0x%02X", opcode);
        return ESP_ERR_TIMEOUT;
    }

    memset(buf, 0, n);
    buf[0] = opcode;
    if (tx && tx_len) memcpy(&buf[1], tx, tx_len);

    esp_err_t err = ls_lora_hw_transfer_bytes(buf, buf, n);
    ls_lora_hw_unlock();
    if (err == ESP_OK && rx && rx_len) memcpy(rx, &buf[1 + tx_len], rx_len);
    return err;
}

static esp_err_t sx_read_reg(uint16_t addr, uint8_t *buf, size_t len)
{
    /* ReadRegister is address high, address low, then one status byte the
       part inserts before the data. That NOP is easy to forget and shifts
       every byte by one, which reads as plausible-but-wrong data. */
    uint8_t tx[3] = { (uint8_t)(addr >> 8), (uint8_t)addr, 0x00 };
    return cmd(OP_READ_REGISTER, tx, sizeof(tx), buf, len);
}

static esp_err_t sx_status(uint8_t *out)
{
    uint8_t st = 0;
    esp_err_t err = cmd(OP_GET_STATUS, NULL, 0, &st, 1);
    if (err == ESP_OK && out) *out = st;
    return err;
}

/* Liveness for the dispatcher: standby, then GetStatus. Whether the byte
   means anything is the dispatcher's call, since it owns the logging. */
esp_err_t ls_lora_sx126x_probe(uint8_t *status)
{
    uint8_t standby = STANDBY_RC;
    cmd(OP_SET_STANDBY, &standby, 1, NULL, 0);
    return sx_status(status);
}

static ls_lora_cfg_t s_cfg;
static bool     s_cfg_valid;
static bool     s_fsk_active;
static ls_lora_cfg_t s_fsk_saved;
static bool     s_fsk_saved_valid, s_fsk_saved_rx;
static uint8_t  s_fsk_bytes;
static bool     s_fsk_rssi_at_sync;
static uint16_t s_fsk_preamble_bits;
static uint8_t  s_fsk_sync_bits;
static bool     s_scanning;        /* a sweep owns the synthesiser */
static bool     s_rx_mode;
/* A receive that could not be armed. Historically DMA bounce allocation
   could fail after RX_DONE and leave the part in standby. Keep retrying other
   transient SPI failures too; sx_poll tries again until the rearm takes. */
static bool     s_rearm;
static bool     s_tx_busy;
static int64_t  s_tx_deadline;

static esp_err_t xfer(const uint8_t *tx, uint8_t *rx, size_t n)
{
    if (!ls_lora_hw_dev() || !ls_lora_hw_pkt()) return ESP_ERR_INVALID_STATE;
    if (n > 259) return ESP_ERR_INVALID_SIZE;
    /* The packet buffer is shared, so it is held from the fill to the copy out. */
    ls_lora_hw_lock();
    if (!ls_lora_hw_wait_not_busy(20)) {
        ls_lora_hw_unlock();
        return ESP_ERR_TIMEOUT;
    }
    esp_err_t err = ls_lora_hw_transfer_bytes(tx, rx, n);
    ls_lora_hw_unlock();
    return err;
}

static esp_err_t write_reg(uint16_t addr, uint8_t value)
{
    uint8_t tx[4] = { OP_WRITE_REGISTER, (uint8_t)(addr >> 8), (uint8_t)addr, value };
    return xfer(tx, NULL, sizeof(tx));
}

/* The chip's bandwidth ladder (BW_LADDER, above). A value between two rungs
   snaps DOWN, so a caller never silently gets a wider channel than it asked
   for - too wide is a receiver that hears its neighbours, which is far
   harder to diagnose than too narrow. */
static uint8_t bw_code(uint32_t hz)
{
    uint8_t code = BW_LADDER[0].code;
    for (int i = 0; i < BW_LADDER_N; i++)
        if (hz >= BW_LADDER[i].hz) code = BW_LADDER[i].code;
    return code;
}

static uint32_t bw_hz_of(uint8_t code)
{
    for (int i = 0; i < BW_LADDER_N; i++)
        if (BW_LADDER[i].code == code) return BW_LADDER[i].hz;
    return 500000;
}

static const ls_lora_cfg_t *sx_cfg(void) { return s_cfg_valid ? &s_cfg : NULL; }

static esp_err_t set_packet_params(uint8_t payload_len)
{
    uint8_t tx[7] = {
        OP_SET_PKT_PARAMS,
        (uint8_t)(s_cfg.preamble >> 8), (uint8_t)s_cfg.preamble,
        (uint8_t)(s_cfg.implicit_rx_bytes != 0),
        s_cfg.implicit_rx_bytes ? s_cfg.implicit_rx_bytes : payload_len,
        (uint8_t)(s_cfg.crc_on ? 1 : 0),
        (uint8_t)(s_cfg.invert_iq ? 1 : 0),
    };
    return xfer(tx, NULL, sizeof(tx));
}

static esp_err_t lora_mod_sync(void)
{
    /* Modulation. LDRO goes on when a symbol runs past ~16 ms, which is
       the datasheet's condition; without it the receiver loses lock on
       the slow spreading factors as the crystal drifts. */
    const uint32_t bw = s_cfg.bw_hz;
    const uint32_t sym_ms = bw ? ((1u << s_cfg.sf) * 1000u) / bw : 0;
    uint8_t tx[5] = { OP_SET_MOD_PARAMS, s_cfg.sf, bw_code(bw), (uint8_t)(s_cfg.cr - 4), (uint8_t)(sym_ms >= 16) };
    esp_err_t err = xfer(tx, NULL, sizeof(tx));
    if (err == ESP_OK) err = set_packet_params(255);
    if (err != ESP_OK) return err;
    /* The sync word lives in a register, not a command. 0x12 private
       becomes 0x1424 - the low nibbles are fixed at 4. */
    write_reg(REG_LORA_SYNCWORD,     (uint8_t)((s_cfg.sync_word & 0xF0) | 0x04));
    write_reg(REG_LORA_SYNCWORD + 1, (uint8_t)(((s_cfg.sync_word & 0x0F) << 4) | 0x04));
    return ESP_OK;
}

static esp_err_t configure_lora(const ls_lora_cfg_t *cfg)
{
    if (!ls_lora_present()) {
        esp_err_t e = ls_lora_start();
        if (e != ESP_OK) return e;
        /* The part that answered may not be ours: never send SX126x
           opcodes to anything else. */
        if (ls_lora_chip() != LS_LORA_CHIP_SX126X) return ESP_ERR_NOT_SUPPORTED;
    }
    if (!cfg) return ESP_ERR_INVALID_ARG;
    if (cfg->sf < 5 || cfg->sf > 12) return ESP_ERR_INVALID_ARG;
    if (cfg->cr < 5 || cfg->cr > 8)  return ESP_ERR_INVALID_ARG;
    if (cfg->power_dbm < -9 || cfg->power_dbm > 22) return ESP_ERR_INVALID_ARG;
    if (cfg->cal_min_mhz >= cfg->cal_max_mhz) return ESP_ERR_INVALID_ARG;

    s_cfg = *cfg;
    s_cfg.bw_hz = bw_hz_of(bw_code(cfg->bw_hz));   /* report what was set */
    s_cfg_valid = false;
    s_rx_mode = false;
    s_tx_busy = false;

    uint8_t b;
    esp_err_t err;

    b = STANDBY_RC;
    if ((err = cmd(OP_SET_STANDBY, &b, 1, NULL, 0)) != ESP_OK) return err;

    /* DCDC. The board has the inductor fitted; LDO would work and burns
       roughly twice the receive current. */
    b = 0x01;
    if ((err = cmd(OP_SET_REGULATOR, &b, 1, NULL, 0)) != ESP_OK) return err;

    /* DIO2 as an RF switch control: high in transmit, low in receive.

       That is TX versus RX and nothing else. It does NOT drive the SKY13453,
       which selects internal antenna against external MMCX1 and is on
       expander IO1 - see ls_lora.h, which said the opposite until the vendor
       README was read properly. The two switches are independent and both
       have to be right before this board transmits. */
    b = 0x01;
    if ((err = cmd(OP_SET_DIO2_RFSW, &b, 1, NULL, 0)) != ESP_OK) return err;

    /* TCXO on DIO3 at 1.6 V, 320 RTC steps of 15.625 us = 5 ms. This must
       come before Calibrate: calibrating against a crystal that has not
       started produces a radio that configures without error and hears
       nothing, which is a miserable thing to debug from the far end. */
    {
        uint8_t tx[5] = { OP_SET_DIO3_TCXO, 0x01, 0x00, 0x01, 0x40 };
        if ((err = xfer(tx, NULL, sizeof(tx))) != ESP_OK) return err;
    }

    /* Re-run the full calibration now the reference is real. */
    b = 0x7F;
    if ((err = cmd(OP_CAL, &b, 1, NULL, 0)) != ESP_OK) return err;
    vTaskDelay(pdMS_TO_TICKS(5));
    if (!ls_lora_hw_wait_not_busy(100)) return ESP_ERR_TIMEOUT;

    {   /* Image calibration for the band actually in use. */
        uint8_t tx[3] = { OP_CAL_IMAGE,
                          (uint8_t)(s_cfg.cal_min_mhz / 4),
                          (uint8_t)(s_cfg.cal_max_mhz / 4) };
        if ((err = xfer(tx, NULL, sizeof(tx))) != ESP_OK) return err;
    }

    b = PKT_TYPE_LORA;
    if ((err = cmd(OP_SET_PKT_TYPE, &b, 1, NULL, 0)) != ESP_OK) return err;

    if (ls_board_hw_antenna_follow) ls_board_hw_antenna_follow(s_cfg.freq_hz);
    {   /* RF frequency in steps of Fxtal / 2^25, Fxtal = 32 MHz. */
        uint64_t steps = ((uint64_t)s_cfg.freq_hz << 25) / 32000000ull;
        uint8_t tx[5] = { OP_SET_RF_FREQ, (uint8_t)(steps >> 24),
                          (uint8_t)(steps >> 16), (uint8_t)(steps >> 8),
                          (uint8_t)steps };
        if ((err = xfer(tx, NULL, sizeof(tx))) != ESP_OK) return err;
    }

    {   /* PA for the SX1262 high-power path. These four are a matched set;
           mixing them with SX1261 values can damage the PA. */
        uint8_t tx[5] = { OP_SET_PA_CFG, 0x04, 0x07, 0x00, 0x01 };
        if ((err = xfer(tx, NULL, sizeof(tx))) != ESP_OK) return err;
    }

    {   /* TX clamp workaround, datasheet 15.2: set bits 1..4 of 0x08D8. */
        uint8_t v = 0;
        sx_read_reg(REG_TX_CLAMP, &v, 1);
        write_reg(REG_TX_CLAMP, (uint8_t)(v | 0x1E));
    }

    {   /* Power and ramp. 40 us is the vendor's ramp for this board. */
        uint8_t tx[3] = { OP_SET_TX_PARAMS, (uint8_t)s_cfg.power_dbm, 0x02 };
        if ((err = xfer(tx, NULL, sizeof(tx))) != ESP_OK) return err;
    }

    write_reg(REG_OCP, 0x38);       /* 140 mA, the SX1262 high-power figure */
    write_reg(REG_RX_GAIN, 0x96);   /* boosted receive gain */

    if ((err = lora_mod_sync()) != ESP_OK) return err;

    {   /* Buffer bases: transmit at 0, receive at 0. */
        uint8_t tx[3] = { OP_SET_BUF_BASE, 0x00, 0x00 };
        if ((err = xfer(tx, NULL, sizeof(tx))) != ESP_OK) return err;
    }

    {   /* Everything worth knowing on the IRQ status word. DIO1 carries the
           same mask because it is the only line brought out on this board. */
        uint16_t mask = IRQ_TX_DONE | IRQ_RX_DONE | IRQ_CRC_ERR |
                        IRQ_HEADER_ERR | IRQ_TIMEOUT;
        if(s_cfg.implicit_rx_bytes)mask|=4|16; /* Preamble/header activity source. */
        uint8_t tx[9] = { OP_SET_DIO_IRQ,
                          (uint8_t)(mask >> 8), (uint8_t)mask,
                          (uint8_t)(mask >> 8), (uint8_t)mask,
                          0, 0, 0, 0 };
        if ((err = xfer(tx, NULL, sizeof(tx))) != ESP_OK) return err;
    }

    {

        uint8_t fb = 0x20;
        if ((err = cmd(OP_SET_FALLBACK, &fb, 1, NULL, 0)) != ESP_OK) return err;
    }

    s_cfg_valid = true;
    ESP_LOGI(TAG, "configured %.4f MHz SF%u BW%lu CR4/%u %+d dBm sync 0x%02X",
             s_cfg.freq_hz / 1e6, (unsigned)s_cfg.sf,
             (unsigned long)s_cfg.bw_hz, (unsigned)s_cfg.cr,
             (int)s_cfg.power_dbm, (unsigned)s_cfg.sync_word);
    return ESP_OK;
}

/* Set while `lora sxprobe` owns the synthesiser; s_cfg_valid is false for
   the same span, which already turns away receive, send and sweep. */
static bool s_probe_active;

static esp_err_t sx_configure(const ls_lora_cfg_t *cfg)
{
    if (s_fsk_active || s_probe_active) return ESP_ERR_INVALID_STATE;
    return configure_lora(cfg);
}

static esp_err_t clear_irq(uint16_t mask)
{
    uint8_t tx[3] = { OP_CLR_IRQ_STATUS, (uint8_t)(mask >> 8), (uint8_t)mask };
    return xfer(tx, NULL, sizeof(tx));
}

static esp_err_t get_irq(uint16_t *out)
{
    uint8_t rx[4] = { OP_GET_IRQ_STATUS, 0, 0, 0 };
    esp_err_t err = xfer(rx, rx, sizeof(rx));
    if (err == ESP_OK && out) *out = (uint16_t)((rx[2] << 8) | rx[3]);
    return err;
}

static esp_err_t sx_receive(void)
{
    if (!s_cfg_valid || s_fsk_active) return ESP_ERR_INVALID_STATE;
    esp_err_t err = clear_irq(0xFFFF);
    if (err == ESP_OK) {
        uint8_t tx[4] = { OP_SET_RX, 0xFF, 0xFF, 0xFF };
        err = xfer(tx, NULL, sizeof(tx));
    }
    if (err == ESP_OK) { s_rx_mode = true; s_tx_busy = false; }
    s_rearm = err != ESP_OK;
    return err;
}

static bool sx_is_receiving(void) { return s_rx_mode; }
static bool s_cw_active;
static bool sx_is_transmitting(void) { return s_tx_busy || s_cw_active; }

static esp_err_t sx_send(const uint8_t *data, size_t len)
{
    if(s_cfg.implicit_rx_bytes)return ESP_ERR_INVALID_STATE;
    if (!s_cfg_valid || s_fsk_active) return ESP_ERR_INVALID_STATE;
    if (!data || len == 0) return ESP_ERR_INVALID_ARG;
    if (len > 255) return ESP_ERR_INVALID_SIZE;
    if (s_tx_busy)  return ESP_ERR_INVALID_STATE;

    if (s_scanning) return ESP_ERR_INVALID_STATE;
    if (!ls_lora_hw_pkt())     return ESP_ERR_INVALID_STATE;

    esp_err_t err;
    uint8_t b = STANDBY_RC;
    if ((err = cmd(OP_SET_STANDBY, &b, 1, NULL, 0)) != ESP_OK) return err;
    s_rearm = true;             /* out of receive until the transmit starts */
    if ((err = clear_irq(0xFFFF)) != ESP_OK) return err;
    if ((err = set_packet_params((uint8_t)len)) != ESP_OK) return err;

    /* WriteBuffer: opcode, offset, then the payload. */
    if (!ls_lora_hw_wait_not_busy(20)) return ESP_ERR_TIMEOUT;
    ls_lora_hw_pkt()[0] = OP_WRITE_BUFFER;
    ls_lora_hw_pkt()[1] = 0x00;
    memcpy(&ls_lora_hw_pkt()[2], data, len);
    spi_transaction_t t = { .length = (2 + len) * 8, .tx_buffer = ls_lora_hw_pkt(), .rx_buffer = NULL };
    if ((err = ls_lora_hw_transmit(&t)) != ESP_OK) return err;

    /* A SetTx timeout of 0 means the chip imposes none; the transmit ends
       when it ends. The deadline below is ours, not the chip's. */
    uint8_t tx[4] = { OP_SET_TX, 0x00, 0x00, 0x00 };
    if ((err = xfer(tx, NULL, sizeof(tx))) != ESP_OK) return err;

    s_tx_busy = true;
    s_rx_mode = false;
    s_rearm = false;
    s_tx_deadline = esp_timer_get_time() + (int64_t)TX_TIMEOUT_MS * 1000;
    ESP_LOGI(TAG, "TX begin: %u bytes at %d dBm, estimated %lu ms",
             (unsigned)len, s_cfg.power_dbm,
             (unsigned long)sx_airtime_ms((int)len));
    return ESP_OK;
}

static bool sx_send_done(void)
{
    if (!s_tx_busy) return true;
    uint16_t irq = 0;
    if (get_irq(&irq) == ESP_OK && (irq & (IRQ_TX_DONE | IRQ_TIMEOUT))) {
        clear_irq(0xFFFF);
        s_tx_busy = false;
        ESP_LOGI(TAG, "TX finished: irq=0x%04x", irq);
        return true;
    }
    if (esp_timer_get_time() > s_tx_deadline) {

        ESP_LOGW(TAG, "transmit did not complete in %d ms", TX_TIMEOUT_MS);
        /* A software deadline does not establish that RF has stopped. */
        uint8_t standby = STANDBY_RC;
        if (cmd(OP_SET_STANDBY, &standby, 1, NULL, 0) != ESP_OK) return false;
        clear_irq(0xFFFF);
        s_tx_busy = false;
        return true;
    }
    return false;
}

static bool s_rx_no_crc;
static bool sx_rx_no_crc(void) { return s_rx_no_crc; }

static int sx_poll(uint8_t *buf, size_t max, float *rssi_dbm, float *snr_db)
{
    if (!s_cfg_valid || s_fsk_active || !buf || !max || !ls_lora_hw_pkt()) return 0;
    if (s_rearm && !s_tx_busy && sx_receive() != ESP_OK) return 0;

    /* DIO1 first: one expander read is much cheaper than an SPI round trip
       and this runs in a loop. Low means there is nothing to collect. */
#ifdef LS_BOARD_XL_RADIO_DIO1
    bool dio1 = false;
    if (ls_xl9535_get(LS_BOARD_XL_RADIO_DIO1, &dio1) != ESP_OK || !dio1) return 0;
#else
    /* No expander: DIO1 on its own GPIO when the pin table has one, else
       the IRQ word is read over SPI every time. */
    const int irq_pin = ls_lora_port()->irq_gpio;
    if (irq_pin >= 0 && !gpio_get_level((gpio_num_t)irq_pin)) return 0;
#endif

    uint16_t irq = 0;
    if (get_irq(&irq) != ESP_OK) return 0;
    if (!irq) return 0;
    clear_irq(0xFFFF);

    if (irq & (IRQ_CRC_ERR | IRQ_HEADER_ERR)) { sx_receive(); return -1; }
    if (irq & IRQ_TX_DONE) s_tx_busy = false;
    if (!(irq & IRQ_RX_DONE)) return 0;

    uint8_t st[4] = { OP_GET_RX_BUF_STAT, 0, 0, 0 };
    if (xfer(st, st, sizeof(st)) != ESP_OK) { sx_receive(); return 0; }
    uint8_t len = st[2], off = st[3];
    if (len == 0) { sx_receive(); return 0; }
    if (len > max) len = (uint8_t)max;

    /* ReadBuffer is opcode, offset, one NOP the part uses to turn the bus
       around, then the data. Forgetting that NOP shifts every byte by one -
       the same trap sx_read_reg already documents. */
    if (!ls_lora_hw_wait_not_busy(20)) { sx_receive(); return 0; }
    memset(ls_lora_hw_pkt(), 0, (size_t)3 + len);
    ls_lora_hw_pkt()[0] = OP_READ_BUFFER;
    ls_lora_hw_pkt()[1] = off;
    spi_transaction_t t = { .length = (3 + len) * 8, .tx_buffer = ls_lora_hw_pkt(), .rx_buffer = ls_lora_hw_pkt() };
    if (ls_lora_hw_transmit(&t) != ESP_OK) { sx_receive(); return 0; }
    memcpy(buf, &ls_lora_hw_pkt()[3], len);

    uint8_t ps[4] = { OP_GET_PKT_STATUS, 0, 0, 0 };
    if (xfer(ps, ps, sizeof(ps)) == ESP_OK) {
        if (rssi_dbm) *rssi_dbm = -((float)ps[2]) / 2.0f;
        if (snr_db)   *snr_db   = ((float)(int8_t)ps[3]) / 4.0f;
    }
    uint8_t hdr = 0;
    s_rx_no_crc = !s_cfg.implicit_rx_bytes &&
                  sx_read_reg(REG_LORA_RX_CRC, &hdr, 1) == ESP_OK && !(hdr & 0x10);

    sx_receive();
    return len;
}

static uint8_t fsk_bw_code(uint32_t hz)
{
    static const struct { uint32_t hz; uint8_t code; } bw[] = {
        {4800,0x1f},{5800,0x17},{7300,0x0f},{9700,0x1e},
        {11700,0x16},{14600,0x0e},{19500,0x1d},{23400,0x15},
        {29300,0x0d},{39000,0x1c},{46900,0x14},{58600,0x0c},
        {78200,0x1b},{93800,0x13},{117300,0x0b},{156200,0x1a},
        {187200,0x12},{234300,0x0a},{312000,0x19},{373600,0x11},
        {467000,0x09}
    };
    for (size_t i = 0; i < sizeof(bw) / sizeof(bw[0]); i++)
        if (bw[i].hz == hz) return bw[i].code;
    return 0;
}

/* Fixed length, 32-bit sync, no preamble gate, no CRC and no whitening.

   The CRC is off on purpose and not for lack of hardware. A protocol whose
   CRC uses an initial value the part cannot be told to use has to compute
   its own and carry it inside the payload, and a listener that switched the
   hardware CRC back on would then reject every frame as corrupt. Off is the
   setting that works for both those protocols and for the ones with no CRC
   at all; a caller that wants the radio's own CRC should say so here.

   Transmit and receive both come through here because they must agree on
   every one of these: a frame sent with one preamble length and listened for
   with another is a fault that only shows up on air. */
static esp_err_t fsk_packet_params(uint8_t payload_bytes)
{
    const uint16_t pre = s_fsk_preamble_bits;
    uint8_t packet[] = {OP_SET_PKT_PARAMS, (uint8_t)(pre >> 8), (uint8_t)pre,
                        0, s_fsk_sync_bits, 0, 0, payload_bytes, 1, 0};
    return xfer(packet, NULL, sizeof(packet));
}

static bool sx_fsk_active(void) { return s_fsk_active; }

#include "sx126x_flrc.inc"

static void flrc_close(void);
static esp_err_t sx_fsk_end(void)
{
    if (!s_fsk_active) return ESP_OK;
    uint8_t standby = STANDBY_RC;
    esp_err_t err = cmd(OP_SET_STANDBY, &standby, 1, NULL, 0);
    s_rx_mode = false;
    if (s_fsk_saved_valid) {
        esp_err_t restored = configure_lora(&s_fsk_saved);
        if (restored == ESP_OK && s_fsk_saved_rx) {
            uint8_t rx[] = {OP_SET_RX, 0xff, 0xff, 0xff};
            restored = clear_irq(0xffff);
            if (restored == ESP_OK) restored = xfer(rx, NULL, sizeof(rx));
            s_rx_mode = restored == ESP_OK;
        }
        if (restored != ESP_OK) err = restored;
    } else {
        s_cfg_valid = false;
    }
    s_fsk_active = false;
    flrc_close();
    return err;
}

static esp_err_t sx_fsk_begin(const ls_fsk_cfg_t *cfg)
{
    ls_fsk_cfg_t over_fsk;
    if (cfg && cfg->flrc) {
        const esp_err_t ready = flrc_open(cfg, &over_fsk);
        if (ready != ESP_OK) return ready;
        cfg = &over_fsk;
    }
    if (cfg && (cfg->preamble_detect_bits || cfg->stream ||
                cfg->rx_boost_step || cfg->pulse_shape || cfg->rx_gain_step)) return ESP_ERR_NOT_SUPPORTED;
    if (!cfg || cfg->freq_hz < 150000000u || cfg->freq_hz > 960000000u ||
        cfg->bitrate < 600 || cfg->bitrate > 300000 ||
        cfg->deviation_hz < 600 || cfg->deviation_hz > 200000 ||
        !cfg->payload_bytes || !fsk_bw_code(cfg->bandwidth_hz) ||
        cfg->bitrate + 2 * cfg->deviation_hz > cfg->bandwidth_hz ||
        (cfg->preamble_bits && cfg->preamble_bits < 8) ||
        /* 32, not the part's 64: sync_word is a uint32_t and sx_fsk_begin
           writes four registers from it. Asking the radio to match 40 bits
           would have it match four written bytes and one register nobody set,
           which is a session that hears nothing and says nothing about why. */
        (cfg->sync_bits && (cfg->sync_bits > 32 || cfg->sync_bits % 8)) ||
        cfg->power_dbm < -9 || cfg->power_dbm > 22)
        return ESP_ERR_INVALID_ARG;
    if (s_fsk_active || s_scanning || s_tx_busy || s_probe_active) return ESP_ERR_INVALID_STATE;

    s_fsk_saved_valid = s_cfg_valid;
    s_fsk_saved_rx = s_rx_mode;
    s_fsk_saved = s_cfg;
    ls_lora_cfg_t setup;
    ls_lora_cfg_default(&setup);
    setup.freq_hz = cfg->freq_hz;
    setup.cal_min_mhz = (uint16_t)((cfg->freq_hz / 4000000u) * 4);
    setup.cal_max_mhz = setup.cal_min_mhz + 4;
    setup.power_dbm = cfg->power_dbm;
    s_fsk_preamble_bits = cfg->raw_fsk_tx ? 0 : cfg->preamble_bits ? cfg->preamble_bits : 32;
    s_fsk_sync_bits = cfg->raw_fsk_tx ? 0 : cfg->sync_bits ? cfg->sync_bits : 32;
    s_fsk_active = true;
    esp_err_t err = configure_lora(&setup);
    if (err != ESP_OK) goto fail;

    uint8_t type = 0;
    if ((err = cmd(OP_SET_PKT_TYPE, &type, 1, NULL, 0)) != ESP_OK) goto fail;
    const uint32_t br = (1024000000u + cfg->bitrate / 2) / cfg->bitrate;
    const uint32_t dev = (uint32_t)(((uint64_t)cfg->deviation_hz << 25) / 32000000u);
    uint8_t mod[] = {OP_SET_MOD_PARAMS, (uint8_t)(br >> 16), (uint8_t)(br >> 8),
        (uint8_t)br, 0, fsk_bw_code(cfg->bandwidth_hz),
        (uint8_t)(dev >> 16), (uint8_t)(dev >> 8), (uint8_t)dev};
    if ((err = xfer(mod, NULL, sizeof(mod))) != ESP_OK) goto fail;
    if ((err = fsk_packet_params(cfg->payload_bytes)) != ESP_OK) goto fail;
    for (int i = 0; i < 4; i++) {
        err = write_reg((uint16_t)(0x06c0 + i),
                        (uint8_t)(cfg->sync_word >> (24 - i * 8)));
        if (err != ESP_OK) goto fail;
    }
    if ((err = clear_irq(0xffff)) != ESP_OK) goto fail;
    if (!cfg->raw_fsk_tx) {
        uint8_t rx[] = {OP_SET_RX, 0xff, 0xff, 0xff};
        if ((err = xfer(rx, NULL, sizeof(rx))) != ESP_OK) goto fail;
    }
    s_fsk_bytes = cfg->payload_bytes;
    s_fsk_rssi_at_sync = cfg->rssi_at_sync;
    s_rx_mode = !cfg->raw_fsk_tx;
    return ESP_OK;
fail:
    {
        esp_err_t restored = sx_fsk_end();
        return restored == ESP_OK ? err : restored;
    }
}

static int sx_fsk_poll(uint8_t *buf, size_t size, float *rssi_dbm)
{
    if (!s_fsk_active || !buf || size < (s_flrc.work ? s_flrc.bytes : s_fsk_bytes)) return -1;
    uint16_t irq;
    if (get_irq(&irq) != ESP_OK) return -1;
    if (!(irq & (IRQ_RX_DONE | IRQ_CRC_ERR | IRQ_TIMEOUT))) return 0;
    if (clear_irq(irq) != ESP_OK) return -1;
    if (irq & (IRQ_CRC_ERR | IRQ_TIMEOUT)) return -1;
    uint8_t st[] = {OP_GET_RX_BUF_STAT, 0, 0, 0};
    if (xfer(st, st, sizeof(st)) != ESP_OK || st[2] != s_fsk_bytes) return -1;
    uint8_t rx[258] = {OP_READ_BUFFER, st[3], 0};
    if (xfer(rx, rx, (size_t)s_fsk_bytes + 3) != ESP_OK) return -1;
    int got = s_fsk_bytes;
    if (s_flrc.work) got = flrc_receive(buf, rx + 3);
    else memcpy(buf, rx + 3, s_fsk_bytes);
    uint8_t status[] = {OP_GET_PKT_STATUS, 0, 0, 0, 0};
    if (rssi_dbm) *rssi_dbm = -200.0f;
    if (xfer(status, status, sizeof(status)) == ESP_OK && rssi_dbm)
        *rssi_dbm = -(float)status[s_fsk_rssi_at_sync ? 3 : 4] / 2.0f;
    /* Continuous RX searches for the next sync without restarting. */
    return got;
}

static esp_err_t sx_fsk_send(const uint8_t *data, size_t len)
{
    if (!s_fsk_active || !ls_lora_hw_pkt()) return ESP_ERR_INVALID_STATE;
    if (!data || len == 0)       return ESP_ERR_INVALID_ARG;
    if (len > 255)               return ESP_ERR_INVALID_SIZE;
    if (s_tx_busy || s_scanning) return ESP_ERR_INVALID_STATE;

    esp_err_t err;
    uint8_t b = STANDBY_RC;
    if ((err = cmd(OP_SET_STANDBY, &b, 1, NULL, 0)) != ESP_OK) return err;
    /* Cleared before the buffer write, not after the transmit: a receive
       that was running owns this flag and a failure below must not leave it
       claiming the part is still listening. */
    s_rx_mode = false;
    if ((err = clear_irq(0xFFFF)) != ESP_OK) return err;
    if (s_flrc.work) {
        len = flrc_frame(&data, len);
        if (!len) return ESP_ERR_INVALID_SIZE;
        if ((err = flrc_sync(true)) != ESP_OK) return err;
    }
    /* The length the payload actually is, which is not the session's receive
       length - sx_fsk_receive puts that back. */
    if ((err = fsk_packet_params((uint8_t)len)) != ESP_OK) return err;

    if (!ls_lora_hw_wait_not_busy(20)) return ESP_ERR_TIMEOUT;
    ls_lora_hw_pkt()[0] = OP_WRITE_BUFFER;
    ls_lora_hw_pkt()[1] = 0x00;
    memcpy(&ls_lora_hw_pkt()[2], data, len);
    spi_transaction_t t = { .length = (2 + len) * 8, .tx_buffer = ls_lora_hw_pkt(),
                            .rx_buffer = NULL };
    if ((err = ls_lora_hw_transmit(&t)) != ESP_OK) return err;

    uint8_t tx[4] = { OP_SET_TX, 0x00, 0x00, 0x00 };
    if ((err = xfer(tx, NULL, sizeof(tx))) != ESP_OK) return err;

    s_tx_busy = true;
    s_tx_deadline = esp_timer_get_time() + (int64_t)TX_TIMEOUT_MS * 1000;
    ESP_LOGI(TAG, "FSK TX: %u byte payload behind a %u-bit preamble and a "
             "32-bit sync word, at %d dBm", (unsigned)len,
             (unsigned)s_fsk_preamble_bits, (int)s_cfg.power_dbm);
    return ESP_OK;
}

static esp_err_t sx_fsk_receive(void)
{
    if (!s_fsk_active) return ESP_ERR_INVALID_STATE;
    if (s_tx_busy)     return ESP_ERR_INVALID_STATE;
    esp_err_t err;
    if (s_flrc.work && (err = flrc_sync(false)) != ESP_OK) return err;
    if ((err = fsk_packet_params(s_fsk_bytes)) != ESP_OK) return err;
    if ((err = clear_irq(0xffff)) != ESP_OK) return err;
    uint8_t rx[] = {OP_SET_RX, 0xff, 0xff, 0xff};
    if ((err = xfer(rx, NULL, sizeof(rx))) != ESP_OK) return err;
    s_rx_mode = true;
    return ESP_OK;
}

/* --------------------------------------------------------------- sweep -- */

static ls_lora_cfg_t s_scan_saved;
static bool          s_scan_saved_valid;
static uint32_t      s_scan_min_hz, s_scan_max_hz;
/* The plan in force, the bin count it was made for, and which of its
   looks the next pass takes. SCAN_SETTLE_US and its note moved up
   beside the plan, which is the only thing that reads it now. */
static ls_lora_scan_plan_t s_scan_plan;
static int           s_scan_plan_n;
static int           s_scan_look, s_scan_bin;

/* Bins near the last full start are reached without leaving receive: the
   synthesiser follows its frequency register (0x088B, four bytes) at once.
   Past the span the band inside the VCO may be another one, so the part goes
   through standby again. hop_us is the settling at the widest filter.
   Measured on a steady carrier, 64 bins at 915 and 434 MHz: 900 us a bin
   against 1140, 14 to 18 dB more of it over the same floor. */
static uint32_t s_hop_us = 300, s_hop_span = 4000000;
static uint32_t s_scan_from;             /* where receive last started; 0 not known */
void ls_lora_sx_hop(uint32_t us, uint32_t span_hz) { s_hop_us = us; s_hop_span = span_hz; }

static bool sx_scanning(void) { return s_scanning; }

/* Configure the part for the band in s_scan_min_hz..s_scan_max_hz,
   planned for `n` bins. Built on the configuration the sweep saved rather
   than on s_cfg, because once a sweep is running s_cfg is the previous
   band's scan configuration and not the mesh's. */
static esp_err_t scan_configure(int n)
{
    ls_lora_scan_plan(s_scan_min_hz, s_scan_max_hz, n, &s_scan_plan);
    /* Measured on a steady carrier in the middle of 21 bins: through 125 kHz and
       narrower the planned time reads it 10 dB low and leaves a rest of it in the
       next bin, twice that is right. At 500 kHz the planned time is. */
    if (s_scan_plan.bw_hz <= 125000u) s_scan_plan.settle_us *= 2;
    s_scan_plan_n = n;
    s_scan_look = 0; s_scan_bin=0; s_scan_from = 0;

    ls_lora_cfg_t sc = s_scan_saved;
    sc.freq_hz     = s_scan_min_hz;
    sc.bw_hz       = s_scan_plan.bw_hz;
    sc.cal_min_mhz = (uint16_t)(s_scan_min_hz / 1000000u);
    sc.cal_max_mhz = (uint16_t)((s_scan_max_hz + 999999u) / 1000000u);

    sc.cal_min_mhz = (uint16_t)((sc.cal_min_mhz / 4) * 4);
    sc.cal_max_mhz = (uint16_t)(((sc.cal_max_mhz + 3) / 4) * 4);

    esp_err_t err = sx_configure(&sc);
    if (err != ESP_OK) return err;
    return sx_receive();
}

static esp_err_t sx_scan_begin(uint32_t min_hz, uint32_t max_hz)
{
    /* The same band again is nothing to do: the waterfall asks once
       a frame. A different band while sweeping is retuned below, in place. */
    if (s_scanning && min_hz == s_scan_min_hz && max_hz == s_scan_max_hz)
        return ESP_OK;
    if (!s_cfg_valid || s_fsk_active) return ESP_ERR_INVALID_STATE;
    /* Never on top of a transmission. The part would be retuned mid-burst
       and the burst would finish somewhere it was never meant to be. */
    if (s_tx_busy) return ESP_ERR_INVALID_STATE;
    if (max_hz <= min_hz) return ESP_ERR_INVALID_ARG;
    if (min_hz < 150000000u || max_hz > 960000000u) return ESP_ERR_INVALID_ARG;

    /* A band change is a retune, not an end and a beginning. */

    const bool retune = s_scanning;
    if (!retune) {
        s_scan_saved = s_cfg;
        s_scan_saved_valid = true;
    }
    s_scan_min_hz = min_hz;
    s_scan_max_hz = max_hz;

    esp_err_t err = scan_configure(LS_LORA_SCAN_BINS);
    if (err != ESP_OK) {
        /* A first begin that fails never had the radio. A retune that fails
           did, and gives it back exactly as ending the sweep would. */
        if (retune) (void)sx_scan_end();
        else        s_scan_saved_valid = false;
        return err;
    }
    s_scanning = true;
    return ESP_OK;
}

static esp_err_t scan_tune(uint32_t hz)
{
    const uint32_t steps = ls_lora_freq_steps(hz);
    uint8_t tx[5] = { OP_SET_RF_FREQ, (uint8_t)(steps >> 24),
                      (uint8_t)(steps >> 16), (uint8_t)(steps >> 8),
                      (uint8_t)steps };
    const esp_err_t err = xfer(tx, NULL, sizeof(tx));
    if (err == ESP_OK && ls_board_hw_antenna_follow) ls_board_hw_antenna_follow(hz);
    return err;
}

static esp_err_t scan_hop(uint32_t hz)
{
    const uint32_t steps = ls_lora_freq_steps(hz);
    uint8_t tx[7] = { OP_WRITE_REGISTER, 0x08, 0x8B, (uint8_t)(steps >> 24), (uint8_t)(steps >> 16),
                      (uint8_t)(steps >> 8), (uint8_t)steps };
    const esp_err_t err = xfer(tx, NULL, sizeof(tx));
    if (err == ESP_OK && ls_board_hw_antenna_follow) ls_board_hw_antenna_follow(hz);
    return err;
}

/* LoRa receive moved in place (ls_lora_rx_retune). Standby on the crystal,
   so the TCXO keeps running; a new image calibration only when the step
   leaves the window the last one covered, then a 32 MHz window from there,
   so a scan list of 2 MHz steps calibrates once a band, not once a step. */
static esp_err_t sx_rx_retune(uint32_t hz)
{
    if (!s_cfg_valid || s_fsk_active || s_scanning || s_tx_busy || s_probe_active)
        return ESP_ERR_INVALID_STATE;
    if (hz < 150000000u || hz > 960000000u) return ESP_ERR_INVALID_ARG;
    uint8_t b = STANDBY_XOSC;
    esp_err_t err = cmd(OP_SET_STANDBY, &b, 1, NULL, 0);
    s_rx_mode = false;
    const uint32_t mhz = hz / 1000000u;
    if (err == ESP_OK && (mhz < s_cfg.cal_min_mhz || mhz >= s_cfg.cal_max_mhz)) {
        s_cfg.cal_min_mhz = (uint16_t)(mhz / 4u * 4u);
        s_cfg.cal_max_mhz = (uint16_t)(s_cfg.cal_min_mhz + 32u);
        uint8_t tx[3] = { OP_CAL_IMAGE, (uint8_t)(s_cfg.cal_min_mhz / 4u), (uint8_t)(s_cfg.cal_max_mhz / 4u) };
        err = xfer(tx, NULL, sizeof(tx));
        if (err == ESP_OK && !ls_lora_hw_wait_not_busy(20)) err = ESP_ERR_TIMEOUT;
    }
    if (err == ESP_OK) err = scan_tune(hz);
    if (err == ESP_OK) s_cfg.freq_hz = hz;
    if (err == ESP_OK) err = sx_receive();
    return err;
}

static int sx_rx_peek(void)
{
    if (!s_cfg_valid || !s_rx_mode || s_fsk_active || s_scanning || s_tx_busy) return -1;
    uint16_t irq = 0;
    if (get_irq(&irq) != ESP_OK) return -1;
    int f = ((irq & 4) ? LS_LORA_PREAMBLE : 0) | ((irq & 16) ? LS_LORA_HEADER : 0);
    if (irq & (IRQ_RX_DONE | IRQ_CRC_ERR | IRQ_HEADER_ERR | IRQ_TIMEOUT)) f |= LS_LORA_END;
    return f;
}

static esp_err_t sx_rx_hop(const ls_lora_cfg_t *c)
{
    if (!s_cfg_valid || s_fsk_active || s_scanning || s_tx_busy || s_probe_active || s_cw_active)
        return ESP_ERR_INVALID_STATE;
    const uint32_t mhz = c->freq_hz / 1000000u;
    if (c->sf < 5 || c->sf > 12 || c->cr < 5 || c->cr > 8 || !c->bw_hz || c->implicit_rx_bytes ||
        s_cfg.implicit_rx_bytes || c->power_dbm != s_cfg.power_dbm || mhz < s_cfg.cal_min_mhz ||
        mhz >= s_cfg.cal_max_mhz)
        return ESP_ERR_NOT_SUPPORTED;
    uint8_t b = STANDBY_XOSC;
    esp_err_t err = cmd(OP_SET_STANDBY, &b, 1, NULL, 0);
    s_rx_mode = false;
    s_cfg_valid = false;
    if (err != ESP_OK) return err;
    s_cfg.freq_hz = c->freq_hz;
    s_cfg.sf = c->sf;
    s_cfg.bw_hz = bw_hz_of(bw_code(c->bw_hz));
    s_cfg.cr = c->cr;
    s_cfg.preamble = c->preamble;
    s_cfg.sync_word = c->sync_word;
    s_cfg.crc_on = c->crc_on;
    s_cfg.invert_iq = c->invert_iq;
    const uint16_t dio = IRQ_TX_DONE | IRQ_RX_DONE | IRQ_CRC_ERR | IRQ_HEADER_ERR | IRQ_TIMEOUT;
    const uint16_t all = dio | 4 | 16;
    uint8_t irq[9] = { OP_SET_DIO_IRQ, (uint8_t)(all >> 8), (uint8_t)all, (uint8_t)(dio >> 8), (uint8_t)dio,
                       0, 0, 0, 0 };
    err = scan_tune(c->freq_hz);
    if (err == ESP_OK) err = lora_mod_sync();
    if (err == ESP_OK) err = xfer(irq, NULL, sizeof(irq));
    if (err != ESP_OK) return err;
    s_cfg_valid = true;
    return sx_receive();
}

static ls_lora_scan_prof_t s_prof;

static void sx_scan_profile(ls_lora_scan_prof_t *out)
{
    if (out) *out = s_prof;
}

/* Semtech status: chip mode 5 is RX; command statuses 3..5 are errors.
   An absent SPI peer (FF/00) must never become a quiet RSSI measurement. */
static bool rssi_status_valid(uint8_t status)
{
    unsigned mode=(status>>4)&7, command=(status>>1)&7;
    /* 0/1 occur before a packet has completed (observed idle RX 0x52). */
    return mode==5 && command!=7 && !(command>=3 && command<=5);
}

static int sx_scan_pass(float *dbm, int n, bool *row_done)
{
    if (row_done) *row_done = false;
    if (!s_scanning || !dbm || n <= 0) return 0;
    /* A bin count the plan was not made for is planned again, once:
       the filter depends on the spacing and the spacing on the count. */
    if (n != s_scan_plan_n && scan_configure(n) != ESP_OK) return 0;

    const int looks = s_scan_plan.looks > 0 ? s_scan_plan.looks : 1;
    const int k = (s_scan_look >= 0 && s_scan_look < looks) ? s_scan_look : 0;

    uint32_t t_standby = 0, t_tune = 0, t_rx = 0, t_settle = 0, t_rssi = 0;
    int64_t mark;

    int got = 0; bool failed=false;
    const int64_t pass_start=esp_timer_get_time();
    for (int i = s_scan_bin; i < n; i++) {
        const uint32_t hz = ls_lora_scan_look_hz(s_scan_min_hz, s_scan_max_hz,
                                                 n, i, looks, k);

        uint8_t b = STANDBY_XOSC;
        mark = esp_timer_get_time();
        const uint32_t away = hz > s_scan_from ? hz - s_scan_from : s_scan_from - hz;
        if (s_hop_us && s_scan_from && away <= s_hop_span) {
            if (scan_hop(hz) != ESP_OK) {failed=true;break;}
            t_tune += (uint32_t)(esp_timer_get_time() - mark);
            mark = esp_timer_get_time();
            esp_rom_delay_us(s_scan_plan.settle_us * s_hop_us / ls_lora_scan_settle_us(0));
            goto look;
        }
        if (cmd(OP_SET_STANDBY, &b, 1, NULL, 0) != ESP_OK) {failed=true;break;}
        s_scan_from = hz;
        t_standby += (uint32_t)(esp_timer_get_time() - mark);

        mark = esp_timer_get_time();
        if (scan_tune(hz) != ESP_OK) {failed=true;break;}
        t_tune += (uint32_t)(esp_timer_get_time() - mark);

        uint8_t rx_cmd[4] = { OP_SET_RX, 0xFF, 0xFF, 0xFF };
        mark = esp_timer_get_time();
        if (xfer(rx_cmd, NULL, sizeof(rx_cmd)) != ESP_OK) {failed=true;break;}
        t_rx += (uint32_t)(esp_timer_get_time() - mark);

        mark = esp_timer_get_time();
        esp_rom_delay_us(s_scan_plan.settle_us);
    look:
        t_settle += (uint32_t)(esp_timer_get_time() - mark);

        uint8_t r[3] = { OP_GET_RSSI_INST, 0, 0 };
        mark = esp_timer_get_time();
        if (xfer(r, r, sizeof(r)) != ESP_OK || !rssi_status_valid(r[1])) {failed=true;break;}
        t_rssi += (uint32_t)(esp_timer_get_time() - mark);

        /* The first look of a row writes; every later one keeps the
           peak, so a bin reports the strongest thing anywhere in its slice. */
        const float v = -((float)r[2]) / 2.0f;
        if (k == 0 || v > dbm[i]) dbm[i] = v;
        got++;s_scan_bin=i+1;
        if(esp_timer_get_time()-pass_start>=SCAN_PASS_BUDGET_US)break;
    }

    if (got) {
        s_prof.standby_us = t_standby / (uint32_t)got;
        s_prof.tune_us    = t_tune    / (uint32_t)got;
        s_prof.rx_us      = t_rx      / (uint32_t)got;
        s_prof.settle_us  = t_settle  / (uint32_t)got;
        s_prof.rssi_us    = t_rssi    / (uint32_t)got;
    }

    if(failed){s_scan_from=0;s_scan_bin=0;s_scan_look=0;return 0;}
    if (s_scan_bin == n) {
        s_scan_bin=0;
        s_scan_look = (k + 1) % looks;
        if (row_done) *row_done = (k + 1 == looks);
    }
    return n;
}

static int sx_scan_sweep(float *dbm, int n)
{
    if (!s_scanning || !dbm || n <= 0) return 0;
    /* Every look of one row, starting from the first. The console
       prints a single sweep and has no frame to spread the looks across, so
       it waits for all of them; the waterfall calls sx_scan_pass. */
    /* The lock is taken a pass at a time, not for the sweep: a pass is bounded
       by SCAN_PASS_BUDGET_US and the sweep is as many of them as there are
       looks. Between passes another task may use the part; the next pass
       carries on from s_scan_bin, as the waterfall's passes already do. */
    ls_lora_hw_lock();
    s_scan_look = 0; s_scan_bin=0;
    ls_lora_hw_unlock();
    bool done = false;
    int got = 0;
    while (!done) {
        ls_lora_hw_lock();
        got = sx_scan_pass(dbm, n, &done);
        ls_lora_hw_unlock();
        if (got < n) break;
    }
    return got;
}

static esp_err_t sx_scan_end(void)
{
    if (!s_scanning) return ESP_OK;
    s_scanning = false;
    s_scan_plan_n = 0;   /* the next sweep plans afresh */
    if (!s_scan_saved_valid) return ESP_ERR_INVALID_STATE;

    const ls_lora_cfg_t back = s_scan_saved;
    s_scan_saved_valid = false;
    esp_err_t err = sx_configure(&back);
    if (err != ESP_OK) return err;
    return sx_receive();
}

/* SX126x datasheet table 13-29: preamble bit 2, valid header bit 4.
 * Read IRQ directly: activity need not be mapped onto the board's DIO. */
static int sx_activity(float *dbm)
{
    if(!s_cfg_valid || !s_rx_mode || s_fsk_active || s_scanning || s_tx_busy)return -1;
    uint16_t irq=0;
    if(get_irq(&irq)!=ESP_OK)return -1;
    int flags=((irq&4)?LS_LORA_PREAMBLE:0)|((irq&16)?LS_LORA_HEADER:0);
    uint16_t end=IRQ_RX_DONE|IRQ_CRC_ERR|IRQ_HEADER_ERR|IRQ_TIMEOUT;
    if(irq&end)flags|=LS_LORA_END;
    if((irq&IRQ_RX_DONE) && !(irq&(IRQ_CRC_ERR|IRQ_HEADER_ERR))) {
        flags|=LS_LORA_HEADER;
        uint8_t r[5]={OP_GET_PKT_STATUS,0,0,0,0};
        if(xfer(r,r,sizeof(r))!=ESP_OK)return -1;
        if(dbm)*dbm=-(float)r[2]/2;
    } else if(flags&3) {
        uint8_t r[3]={OP_GET_RSSI_INST,0,0};
        if(xfer(r,r,sizeof(r))!=ESP_OK || !rssi_status_valid(r[1]))return -1;
        if(dbm)*dbm=-(float)r[2]/2;
    }
    if(clear_irq(irq)!=ESP_OK)return -1;
    if((irq&end) && sx_receive()!=ESP_OK)return -1;
    return flags;
}

static esp_err_t sx_rssi_inst(float *dbm)
{
    if (!s_cfg_valid || !s_rx_mode) return ESP_ERR_INVALID_STATE;
    uint8_t rx[3] = { OP_GET_RSSI_INST, 0, 0 };
    esp_err_t err = xfer(rx, rx, sizeof(rx));
    if (err == ESP_OK && !rssi_status_valid(rx[1])) err=ESP_ERR_INVALID_RESPONSE;
    if (err == ESP_OK && dbm) *dbm = -((float)rx[2]) / 2.0f;
    return err;
}

static uint32_t sx_airtime_ms(int len)
{
    if (!s_cfg_valid || len < 0) return 0;
    /* Semtech AN1200.13, in microseconds throughout. This feeds a duty-cycle
       budget, and a budget built on a rounded guess is how a device ends up
       transmitting more than its licence allows. */
    const uint32_t bw = s_cfg.bw_hz;
    const uint32_t sf = s_cfg.sf;
    if (!bw) return 0;

    uint64_t ts_us = ((uint64_t)(1u << sf) * 1000000ull) / bw;
    uint32_t sym_ms = (uint32_t)(ts_us / 1000);
    int de  = sym_ms >= 16 ? 1 : 0;
    int crc = s_cfg.crc_on ? 1 : 0;

    int num = 8 * len - 4 * (int)sf + 28 + 16 * crc;   /* explicit header */
    int den = 4 * ((int)sf - 2 * de);
    int ceil_term = den > 0 ? (num + den - 1) / den : 0;
    if (ceil_term < 0) ceil_term = 0;
    int payload_symb = 8 + ceil_term * (int)s_cfg.cr;

    uint64_t preamble_us = ts_us * s_cfg.preamble + (ts_us * 425) / 100; /* +4.25 */
    uint64_t payload_us  = ts_us * (uint64_t)payload_symb;
    return (uint32_t)((preamble_us + payload_us + 999) / 1000);
}

static void sx_diagnostics(void)
{
    uint8_t st = 0;
    const esp_err_t st_err = sx_status(&st);
    if (st_err != ESP_OK)
        LS_PRINTF(fmt_ls_lora_sx126x_lora_status_read_failed, "lora: status read failed: %s (zeros below are not the part's)\n",
               esp_err_to_name(st_err));
    if (s_rearm) fputs(LS_TEXT(msg_ls_lora_sx126x_lora_receive_not_armed, "lora: receive not armed yet - retried on every poll\n"), stdout);
    /* 0x0740 is the LoRa sync word. Its reset value is known, so reading it
       distinguishes a working SPI path from a wire that merely is not shorted. */
    uint8_t sync[2] = { 0, 0 };
    sx_read_reg(0x0740, sync, sizeof(sync));
    LS_PRINTF(fmt_ls_lora_sx126x_lora_status_0x_mode, "lora: status=0x%02X mode=%u cmd=%u syncword=0x%02X%02X busy=%d\n",
           st, (unsigned)((st >> 4) & 7), (unsigned)((st >> 1) & 7),
           sync[0], sync[1], ls_lora_hw_busy_level());
    fputs(LS_TEXT(msg_ls_lora_sx126x_lora_dio1_is_expander, "lora: DIO1 is expander IO17 - polled over I2C, ~10 ms floor. "
           "Receive is fine; anything with a turnaround deadline is not.\n"), stdout);
}

static uint32_t sx_caps(void)
{
    return LS_LORA_CAP_LORA | LS_LORA_CAP_FSK | LS_LORA_CAP_RSSI_INST;
}

/* ------------------------------------------------------ carrier tone -- */

/* SetTxContinuousWave: the plain carrier the Doppler radar lights the room
   with. The dispatcher has checked the band and the power. The normal LoRa
   bring-up sets the frequency, PA and power, then the tone starts and runs
   until cw_end, which puts back the configuration that was in force.
   s_cfg_valid is false for the span, so receive, send and sweep are turned
   away rather than interleaved; is_transmitting says true, so the antenna
   route stays on transmit. */
#define OP_SET_TX_CW 0xD1
static bool s_cw_had_cfg, s_cw_was_rx;
static ls_lora_cfg_t s_cw_saved;

static esp_err_t sx_cw_end(void)
{
    if (!s_cw_active) return ESP_OK;
    uint8_t b = STANDBY_RC;
    esp_err_t err = cmd(OP_SET_STANDBY, &b, 1, NULL, 0);
    s_cw_active = false;
    if (s_cw_had_cfg) {
        const esp_err_t r = configure_lora(&s_cw_saved);
        if (r == ESP_OK && s_cw_was_rx) (void)sx_receive();
        if (err == ESP_OK) err = r;
    }
    ESP_LOGI(TAG, "tone off");
    return err;
}

static esp_err_t sx_cw_setup(uint32_t hz, int dbm)
{
    if (s_fsk_active || s_scanning || s_tx_busy || s_probe_active || s_cw_active)
        return ESP_ERR_INVALID_STATE;
    s_cw_had_cfg = s_cfg_valid;
    s_cw_was_rx = s_rx_mode || s_rearm;
    s_cw_saved = s_cfg;
    ls_lora_cfg_t c;
    if (s_cfg_valid) c = s_cfg; else ls_lora_cfg_default(&c);
    c.freq_hz = hz;
    c.power_dbm = (int8_t)dbm;
    const uint32_t lo = (hz / 1000000u / 4u) * 4u;
    c.cal_min_mhz = (uint16_t)lo;
    c.cal_max_mhz = (uint16_t)(lo + 4u);
    esp_err_t err = configure_lora(&c);
    s_cfg_valid = false;
    s_rx_mode = s_rearm = false;
    s_cw_active = true;
    if (err != ESP_OK) (void)sx_cw_end();
    return err;
}

static esp_err_t sx_cw_begin(uint32_t hz, int dbm)
{
    esp_err_t err = sx_cw_setup(hz, dbm);
    if (err != ESP_OK) return err;
    err = cmd(OP_SET_TX_CW, NULL, 0, NULL, 0);
    if (err != ESP_OK) (void)sx_cw_end();
    return err;
}

#include "sx126x_ook_keyer.inc"

static esp_err_t sx_ook_edges(uint32_t hz,int dbm,const int32_t *edges,size_t count)
{
    esp_err_t err = sx_cw_setup(hz, dbm);
    if (err != ESP_OK) return err;
    const uint8_t standby = STANDBY_XOSC;
    err = cmd(OP_SET_STANDBY, &standby, 1, NULL, 0);
    const esp_err_t keyed = err == ESP_OK ? sx_keyer_run(edges, count) : err;
    if (keyed != ESP_ERR_NOT_SUPPORTED) {
        const esp_err_t stopped = sx_cw_end();
        return keyed == ESP_OK ? stopped : keyed;
    }
    /* No timer for it on this board: the task keys it. The clock starts once the
       radio has finished its setup, or the first pulses are rushed to catch up. */
    ls_lora_set_burst_mode(true);
    if (!ls_lora_hw_wait_not_busy(20)) err = ESP_ERR_TIMEOUT;
    int64_t until = esp_timer_get_time();
    for (size_t i = 0; i < count && err == ESP_OK; i++) {
        const int32_t us = edges[i];
        if (us > 0) err = cmd(OP_SET_TX_CW, NULL, 0, NULL, 0);
        else if (i) err = cmd(OP_SET_STANDBY, &standby, 1, NULL, 0);
        until += us > 0 ? us : -(int64_t)us;
        if (err != ESP_OK) break;
        /* Keep scheduled edge times across SPI calls. Yield on long runs. */
        while (until - esp_timer_get_time() > 2 * portTICK_PERIOD_MS * 1000)
            vTaskDelay(1);
        const int64_t left=until-esp_timer_get_time();
        if (left>0) esp_rom_delay_us((uint32_t)left);
    }
    ls_lora_set_burst_mode(false);
    const esp_err_t stopped = sx_cw_end();
    return err == ESP_OK ? stopped : err;
}

#if LS_BOARD_DEVIATION
#include "sx126x_sign_iq.inc"
#endif

static void sx_stop(void)
{
#if LS_BOARD_DEVIATION
    __atomic_store_n(&s_slope_active, false, __ATOMIC_RELEASE);
#endif
    /* Reset invalidates every session and the configuration cached for it. */
    s_cfg_valid = s_fsk_active = s_scanning = false;
    s_rx_mode = s_rearm = s_tx_busy = false;
    s_scan_saved_valid = false;
    s_cw_active = false;
}

/* ------------------------------------------------------------- sxprobe -- */

/* `lora sxprobe`: how far the synthesiser, the image calibration and the
   receiver go, one tune at a time. Each step is CalibrateImage (optional),
   SetRfFrequency, SetRx continuous in GFSK at a narrow filter, then
   GetDeviceErrors, GetStatus and a run of GetRssiInst reads. Receive only:
   no SetTx is sent anywhere below, the PA and TX power are whatever the
   normal configuration path set, and the LoRa configuration that was in force
   is put back at the end. s_cfg_valid stays false for the span, so every
   other caller is turned away rather than interleaved. */

#define OP_GET_DEV_ERRORS   0x17
#define OP_CLR_DEV_ERRORS   0x07
#define SXPROBE_MAX_POINTS  2001
#define SXPROBE_MAX_READS   64
#define SXPROBE_READ_GAP_US 200

typedef struct {
    uint32_t khz;
    uint32_t us;
    uint16_t err_cal, err_rx, rsum;
    uint8_t  st_cal, st_rx, reads, rmin, rmax;  /* raw RSSI: dBm = -raw/2 */
} sxprobe_row_t;

static esp_err_t sx_dev_errors(uint16_t *errors, uint8_t *status)
{
    uint8_t r[3] = { 0, 0, 0 };
    esp_err_t err = cmd(OP_GET_DEV_ERRORS, NULL, 0, r, sizeof(r));
    if (err == ESP_OK) {
        if (status) *status = r[0];
        if (errors) *errors = (uint16_t)((r[1] << 8) | r[2]);
    }
    return err;
}

static void sx_clear_dev_errors(void)
{
    const uint8_t z[2] = { 0, 0 };
    cmd(OP_CLR_DEV_ERRORS, z, sizeof(z), NULL, 0);
}

static void sxprobe_step(uint32_t khz, bool cal, unsigned reads, uint32_t settle_us,
                         sxprobe_row_t *row)
{
    const int64_t t0 = esp_timer_get_time();
    memset(row, 0, sizeof(*row));
    row->khz = khz;
    row->rmin = 255;
    uint8_t b;
    ls_lora_hw_lock();
    if (cal) {
        /* CalibrateImage takes 4 MHz units in one byte each, so 1020 MHz is
           the highest band it can be asked for; above that it is clamped and
           the row says what the part made of it. */
        b = STANDBY_RC;
        cmd(OP_SET_STANDBY, &b, 1, NULL, 0);
        sx_clear_dev_errors();
        uint32_t mhz = khz / 1000u, f1 = mhz / 4u, f2 = (mhz + 3u) / 4u;
        if (f2 <= f1) f2 = f1 + 1u;
        if (f1 > 254u) f1 = 254u;
        if (f2 > 255u) f2 = 255u;
        const uint8_t ci[2] = { (uint8_t)f1, (uint8_t)f2 };
        cmd(OP_CAL_IMAGE, ci, sizeof(ci), NULL, 0);
        ls_lora_hw_wait_not_busy(100);
        sx_dev_errors(&row->err_cal, &row->st_cal);
    }
    b = STANDBY_XOSC;
    cmd(OP_SET_STANDBY, &b, 1, NULL, 0);
    sx_clear_dev_errors();
    bool ok = scan_tune(khz * 1000u) == ESP_OK;
    const uint8_t rx[3] = { 0xFF, 0xFF, 0xFF };
    if (ok) ok = cmd(OP_SET_RX, rx, sizeof(rx), NULL, 0) == ESP_OK;
    if (ok) esp_rom_delay_us(settle_us);
    sx_status(&row->st_rx);
    sx_dev_errors(&row->err_rx, NULL);
    for (unsigned i = 0; ok && i < reads; i++) {
        uint8_t r[3] = { OP_GET_RSSI_INST, 0, 0 };
        if (xfer(r, r, sizeof(r)) == ESP_OK && rssi_status_valid(r[1])) {
            row->reads++;
            row->rsum = (uint16_t)(row->rsum + r[2]);
            if (r[2] < row->rmin) row->rmin = r[2];
            if (r[2] > row->rmax) row->rmax = r[2];
        }
        esp_rom_delay_us(SXPROBE_READ_GAP_US);
    }
    ls_lora_hw_unlock();
    row->us = (uint32_t)(esp_timer_get_time() - t0);
}

static bool sxprobe_number(const char *s, uint32_t max, uint32_t *out)
{
    if (!s || !*s) return false;
    char *end = NULL;
    const unsigned long v = strtoul(s, &end, 0);
    if (*end || v > max) return false;
    *out = (uint32_t)v;
    return true;
}

int ls_lora_sx126x_probe_command(int argc, char **argv)
{
    if (argc < 2 || strcmp(argv[1], "sxprobe")) return -1;
    uint32_t start = 0, stop = 0, step = 25, bw = 4800, reads = 8, settle = 2000;
    uint8_t bw_code_v = 0, gain = 0x96;
    int cal_mode = 1;  /* 0 none, 1 once, 2 each */
    bool ok = argc >= 3 && sxprobe_number(argv[2], 4095000, &start) && start >= 1000;
    stop = start;
    if (ok && argc > 3) ok = sxprobe_number(argv[3], 4095000, &stop) && stop >= start;
    if (ok && argc > 4) ok = sxprobe_number(argv[4], 1000000, &step) && step;
    if (ok && argc > 5) {
        uint32_t v = 0;
        ok = sxprobe_number(argv[5], 467000, &v);
        if (ok && !strncmp(argv[5], "0x", 2)) { ok = v <= 0xFF; bw_code_v = (uint8_t)v; bw = 0; }
        else if (ok) { bw = v; bw_code_v = fsk_bw_code(v); ok = bw_code_v != 0; }
    } else {
        bw_code_v = fsk_bw_code(bw);
    }
    if (ok && argc > 6) {
        uint32_t v = 0;
        if (!strcmp(argv[6], "boost")) gain = 0x96;
        else if (!strcmp(argv[6], "save")) gain = 0x94;
        else if ((ok = sxprobe_number(argv[6], 0xFF, &v))) gain = (uint8_t)v;
    }
    if (ok && argc > 7) ok = sxprobe_number(argv[7], SXPROBE_MAX_READS, &reads) && reads;
    if (ok && argc > 8) ok = sxprobe_number(argv[8], 20000, &settle);
    if (ok && argc > 9) {
        if (!strcmp(argv[9], "none")) cal_mode = 0;
        else if (!strcmp(argv[9], "once")) cal_mode = 1;
        else if (!strcmp(argv[9], "each")) cal_mode = 2;
        else ok = false;
    }
    const uint32_t points = ok ? (stop - start) / step + 1u : 0;
    if (!ok || argc > 10 || points > SXPROBE_MAX_POINTS) {
        puts(LS_TEXT(msg_ls_lora_sx126x_usage_lora_sxprobe_start, "usage: lora sxprobe <start_kHz 1000..4095000> [stop_kHz] [step_kHz] "
             "[bw Hz from the FSK table, or 0xNN raw code] [boost|save|0xNN rx gain] "
             "[reads 1..64] [settle_us 0..20000] [none|once|each image cal]   "
             "(receive only, at most 2001 points)"));
        return 1;
    }
    /* After `mesh stop` the part has been forgotten; bring it back the way
       configure_lora would, and never send SX126x opcodes to anything else. */
    if (!ls_lora_present()) (void)ls_lora_start();
    if (!ls_lora_present() || ls_lora_chip() != LS_LORA_CHIP_SX126X) {
        puts("sxprobe: no SX126x answering");
        return 1;
    }
    sxprobe_row_t *rows = ls_mem_plain(heap_caps_malloc(points * sizeof(*rows), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!rows) rows = malloc(points * sizeof(*rows));
    if (!rows) { puts("sxprobe: no memory"); return 1; }

    if (!ls_lora_hw_lock_wait()) { free(rows); puts("sxprobe: radio busy, another receiver holds it"); return 1; }
    if (s_fsk_active || s_scanning || s_tx_busy || s_probe_active) {
        ls_lora_hw_unlock();
        free(rows);
        puts(LS_TEXT(msg_ls_lora_sx126x_sxprobe_the_radio_is, "sxprobe: the radio is busy (FSK session, sweep or transmit) - stop it first"));
        return 1;
    }
    const bool had_cfg = s_cfg_valid, was_rx = s_rx_mode || s_rearm;
    const ls_lora_cfg_t saved = s_cfg;

    /* The normal bring-up (TCXO, regulator, Calibrate, PA settings exactly as
       the LoRa path sets them) at the first tune, then over to GFSK. */
    ls_lora_cfg_t setup;
    ls_lora_cfg_default(&setup);
    setup.freq_hz = start * 1000u;
    uint32_t cal_lo = (start / 1000u / 4u) * 4u;
    if (cal_lo > 1016u) cal_lo = 1016u;
    setup.cal_min_mhz = (uint16_t)cal_lo;
    setup.cal_max_mhz = (uint16_t)(cal_lo + 4u);
    esp_err_t err = configure_lora(&setup);
    s_cfg_valid = false;
    s_rx_mode = s_rearm = false;
    s_probe_active = true;
    uint8_t st_mod = 0, gain_rb = 0;
    if (err == ESP_OK) {
        uint8_t type = 0;
        err = cmd(OP_SET_PKT_TYPE, &type, 1, NULL, 0);
    }
    if (err == ESP_OK) {
        uint32_t brate = bw ? bw / 4u : 4800u, fdev = bw ? bw / 8u : 2400u;
        if (brate < 600u) brate = 600u;
        if (fdev < 600u) fdev = 600u;
        const uint32_t br = (1024000000u + brate / 2u) / brate;
        const uint32_t dev = (uint32_t)(((uint64_t)fdev << 25) / 32000000u);
        uint8_t mod[] = { OP_SET_MOD_PARAMS, (uint8_t)(br >> 16), (uint8_t)(br >> 8),
                          (uint8_t)br, 0, bw_code_v,
                          (uint8_t)(dev >> 16), (uint8_t)(dev >> 8), (uint8_t)dev };
        err = xfer(mod, NULL, sizeof(mod));
        sx_status(&st_mod);
    }
    if (err == ESP_OK) {
        uint8_t pkt[] = { OP_SET_PKT_PARAMS, 0, 32, 0x04, 32, 0, 0, 16, 1, 0 };
        err = xfer(pkt, NULL, sizeof(pkt));
    }
    for (int i = 0; err == ESP_OK && i < 4; i++)
        err = write_reg((uint16_t)(0x06C0 + i), (uint8_t)(0x5A + 0x11 * i));
    if (err == ESP_OK) err = write_reg(REG_RX_GAIN, gain);
    if (err == ESP_OK) sx_read_reg(REG_RX_GAIN, &gain_rb, 1);
    ls_lora_hw_unlock();

    const int64_t t0 = esp_timer_get_time();
    uint32_t done = 0;
    for (; err == ESP_OK && done < points; done++) {
        const bool cal = cal_mode == 2 || (cal_mode == 1 && done == 0);
        sxprobe_step(start + done * step, cal, reads, settle, &rows[done]);
        if ((done & 15u) == 15u) vTaskDelay(1);
    }
    const int64_t elapsed = esp_timer_get_time() - t0;

    ls_lora_hw_lock();
    uint8_t gain_end = 0;
    sx_read_reg(REG_RX_GAIN, &gain_end, 1);
    uint8_t b = STANDBY_RC;
    cmd(OP_SET_STANDBY, &b, 1, NULL, 0);
    s_probe_active = false;
    esp_err_t restore = ESP_OK;
    if (had_cfg) {
        restore = configure_lora(&saved);
        if (restore == ESP_OK && was_rx) restore = sx_receive();
    } else {
        s_cfg_valid = false;
    }
    ls_lora_hw_unlock();

    LS_PRINTF(fmt_ls_lora_sx126x_sxprobe_start_stop_step, "sxprobe: start=%lu stop=%lu step=%lu kHz bw=%lu code=0x%02X gain=0x%02X "
           "readback=0x%02X/0x%02X reads=%lu settle_us=%lu cal=%s modst=0x%02X setup=%s "
           "points=%lu elapsed_ms=%lld\n",
           (unsigned long)start, (unsigned long)stop, (unsigned long)step, (unsigned long)bw,
           bw_code_v, gain, gain_rb, gain_end, (unsigned long)reads, (unsigned long)settle,
           cal_mode == 0 ? "none" : cal_mode == 1 ? "once" : "each", st_mod,
           esp_err_to_name(err), (unsigned long)done, (long long)(elapsed / 1000));
    puts(LS_TEXT(msg_ls_lora_sx126x_sxp_khz_err_cal, "sxp,khz,err_cal,err_rx,st_cal,st_rx,n,avg_dbm,max_dbm,min_dbm,us"));
    for (uint32_t i = 0; i < done; i++) {
        const sxprobe_row_t *r = &rows[i];
        if (r->reads)
            LS_PRINTF(fmt_ls_lora_sx126x_sxp, "sxp,%lu,%04X,%04X,%02X,%02X,%u,%.1f,%.1f,%.1f,%lu\n",
                   (unsigned long)r->khz, r->err_cal, r->err_rx, r->st_cal, r->st_rx,
                   r->reads, -(float)r->rsum / (2.0f * r->reads), -(float)r->rmin / 2.0f,
                   -(float)r->rmax / 2.0f, (unsigned long)r->us);
        else
            printf("sxp,%lu,%04X,%04X,%02X,%02X,0,,,,%lu\n",
                   (unsigned long)r->khz, r->err_cal, r->err_rx, r->st_cal, r->st_rx,
                   (unsigned long)r->us);
    }
    printf("sxprobe: end restore=%s rx=%s\n", esp_err_to_name(restore),
           had_cfg ? (was_rx ? "resumed" : "standby") : "none configured");
    free(rows);
    return restore == ESP_OK && err == ESP_OK ? 0 : 1;
}

#if LS_BOARD_DEVIATION
#include "sx126x_deviation_packet.inc"
#endif

const ls_lora_ops_t ls_lora_sx126x_ops = {
    .kind = LS_LORA_CHIP_SX126X,
    .name = "SX126x",
    .caps = sx_caps,
    .status = sx_status,
    .read_reg = sx_read_reg,
    .configure = sx_configure,
    .cfg = sx_cfg,
    .receive = sx_receive,
    .is_receiving = sx_is_receiving,
    .is_transmitting = sx_is_transmitting,
    .send = sx_send,
    .send_done = sx_send_done,
    .poll = sx_poll,
    .rx_no_crc = sx_rx_no_crc,
    .activity = sx_activity,
    .rssi_inst = sx_rssi_inst,
    .rx_retune = sx_rx_retune,
    .rx_peek = sx_rx_peek,
    .rx_hop = sx_rx_hop,
    .airtime_ms = sx_airtime_ms,
    .fsk_begin = sx_fsk_begin,
    .fsk_poll = sx_fsk_poll,
    .fsk_send = sx_fsk_send,
    .ook_edges = sx_ook_edges,
    .cw_begin = sx_cw_begin,
    .cw_end = sx_cw_end,
    .fsk_receive = sx_fsk_receive,
    .fsk_end = sx_fsk_end,
    .fsk_active = sx_fsk_active,
    .scan_begin = sx_scan_begin,
    .scan_sweep = sx_scan_sweep,
    .scan_pass = sx_scan_pass,
    .scan_end = sx_scan_end,
    .scanning = sx_scanning,
    .scan_profile = sx_scan_profile,
    .diagnostics = sx_diagnostics,
    .stop = sx_stop,
};

#else  /* board declares no LoRa: nothing to bind */

int ls_lora_sx126x_probe_command(int argc, char **argv)
{
    if (argc < 2 || strcmp(argv[1], "sxprobe")) return -1;
    puts("sxprobe: this board has no SX126x");
    return 1;
}

#endif
