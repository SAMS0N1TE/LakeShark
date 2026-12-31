/* The LR20xx backend of ls_lora.c: the command layer, the receive-only Mode S
   session, and LoRa packets, FSK sessions and the RSSI sweep with the same
   semantics as ls_lora_sx126x.c. Only ls_lora_read_reg answers
   ESP_ERR_NOT_SUPPORTED. See ls_lora_lr20xx.h for the protocol notes and the
   transmit rule. */
#include "core/ls_mem_plain.h"
#include "ls_tx_unlock.h"
#include "ls_lora.h"
#include "ls_lora_priv.h"
#include "ls_lora_lr20xx.h"
#include "ls_lora_iqagc.h"

#include <math.h>
#include <errno.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <stdatomic.h>

#include "esp_attr.h"
#include "esp_cpu.h"
#include "esp_log.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "driver/gpio.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "ls_board.h"
#include "ls_board_hw.h"
#include "ls_xl9535.h"
#include "settings.h"
#include "ls_lora_port.h"

/* The Nano (runtime pins: LoRa on a header) is short of internal RAM. There
   the LoRa hot paths run from flash and task-only tables live in PSRAM; the
   T-Display keeps them in IRAM / DRAM. ISRs stay IRAM_ATTR everywhere. */
#if defined(LS_BOARD_PINS_RUNTIME) && LS_BOARD_PINS_RUNTIME
#define LORA_HOT
#define LORA_TABLE EXT_RAM_BSS_ATTR
#else
#define LORA_HOT IRAM_ATTR
#define LORA_TABLE
#endif

#include "ls_textpack.h"

#if LS_HAS_LORA_LR20XX_PROBE && LS_LORA_WIRED

static const char *TAG = "ls_lora_lr";

/* A `lora lr...` handler, never inlined into lr20xx_clock_command: each
   command pays only its own frame on the console task's 4 KB stack. With
   them inlined the dispatcher's frame was 960 bytes under every command,
   and 'lora lrfcorr' overflowed the stack (crumbs #66, #67). */
#define LR_CMD static __attribute__((noinline)) int

#define FRAME_MAX 24   /* opcode + args, or Stat + up to 14 data bytes, with room */

static uint16_t s_stat;
static uint32_t s_irq;
static bool     s_bound;
static lr20xx_info_t s_info;
static bool s_tcxo, s_dcdc, s_xtal_fallback, s_tcxo_retry;
static esp_err_t s_cal_result = ESP_ERR_INVALID_STATE;
static uint16_t s_cal_errors;
static void err_names(uint16_t errors, char *out, size_t n);
/* The frequency last accepted by SetRfFrequency, and whether the LF PA has
   been programmed since the part was last tuned to where it may not transmit.
   lr20xx_set_tx reads both and nothing else decides. */
static uint32_t s_rf_hz;
static bool     s_pa_lf;
static bool     s_pa_hf;
/* lr2021_coproc.inc's program is in PRAM and active since the last reset:
   it is not uploaded again (an active program's write window moves). */
static bool     s_cop_loaded;
/* The sweep runs on the chip; it is receiving there; off for this boot. */
static bool     s_cop_scan, s_cop_scan_rx, s_cop_off;
/* A fixed receive gain step is in the part (SetAgcGain with a nonzero step), so
   whoever wants the AGC back knows it has to say so. A reset clears it. */
static bool     s_agc_forced;
static bool s_exp_active, s_exp_reset;
static lr20xx_engine_t s_exp_engine;
/* Owned by the background receiver, outside the public experiment API. */
#define LR20XX_ENGINE_ZB ((lr20xx_engine_t)0x7e)
static unsigned s_exp_preset, s_exp_channel, s_exp_fec;
static size_t zb_kept;          /* bytes of an 802.15.4 frame still arriving; its rest dies with the FIFO */

/* ------------------------------------------------------------------ pure -- */

bool LORA_HOT lr20xx_stat_plausible(uint16_t stat)
{
    if (stat & 0xF000u) return false;           /* bits 15:12 are defined 0 */
    if (stat & 0x0008u) return false;           /* rfu */
    if (LR20XX_STAT_RESET_SRC(stat) > 2) return false;
    if (LR20XX_STAT_MODE(stat) > LR20XX_MODE_TX) return false;
    return true;
}

lr20xx_rx_path_t lr20xx_path_for_hz(uint32_t hz)
{
    return hz >= LR20XX_HF_PATH_MIN_HZ ? LR20XX_PATH_HF : LR20XX_PATH_LF;
}

uint16_t lr20xx_calib_fe_word(uint32_t hz, lr20xx_rx_path_t path)
{
    /* The word names the 4 MHz cell that holds hz (cell N is N*4 to N*4+4
       MHz), so it is the step below. Rounding to the nearest step calibrated
       the neighbouring cell: measured on the LR2021, 910.525 MHz lost 18 dB
       and 315 MHz raised RXFREQ_NO_FE_CAL on every poll. */
    if (hz < LR20XX_CALIB_FE_MIN_HZ && hz >= LR20XX_FREQ_MIN_HZ) hz = LR20XX_CALIB_FE_MIN_HZ;
    const uint32_t steps = hz / 4000000u;
    if (steps == 0 || steps > 0x7FFFu) return 0;
    return (uint16_t)(steps | (path == LR20XX_PATH_HF ? 0x8000u : 0u));
}

float lr20xx_rssi_dbm(uint8_t b0, uint8_t b1)
{
    const unsigned raw = ((unsigned)b0 << 1) | ((unsigned)b1 & 1u);
    return -(float)raw / 2.0f;
}

/* ---------------------------------------------------------------- frames -- */

uint16_t LORA_HOT lr20xx_last_stat(void) { return s_stat; }
uint32_t lr20xx_last_irq(void)  { return s_irq; }

/* The last few frames, opcode and the Stat each one clocked back: Stat in a
   command's own frame is the status of the command before it, so a failed
   check can say which command the chip refused. */
#define TRACE_N 6
static struct { uint16_t op, stat; } s_trace[TRACE_N];
static unsigned s_trace_n;
static uint16_t s_last_op;
static uint16_t s_refused_op;
static uint32_t s_refused_n;

uint16_t lr20xx_refused_op(uint32_t *count)
{
    if (count) *count = s_refused_n;
    return s_refused_op;
}

static void trace_dump(void)
{
    char line[TRACE_N * 16 + 1] = "";
    size_t o = 0;
    for (unsigned i = 0; i < TRACE_N && i < s_trace_n; i++) {
        const unsigned k = (s_trace_n - 1 - i) % TRACE_N;
        o += (size_t)snprintf(line + o, sizeof(line) - o, " %04X>%04X",
                              (unsigned)s_trace[k].op, (unsigned)s_trace[k].stat);
    }
    ESP_LOGW(TAG, "frames, newest first (op>stat it returned):%s", line);
}

/* The part restarted under the driver: some frame's Stat carried a reset
   source, or the driver reset it itself. GetStatus clears the source, and the
   checks after every command are GetStatus, so a restart seen by one of them
   was lost to the poll that would have reprogrammed the part: it kept going on
   a part that had forgotten its packet type and refused everything. Whoever
   reprograms the part takes the flag. */
static bool s_reset_seen;
/* Commands refused or timed out one after another, cleared by one the part
   accepted. A run of WEDGE_RUN is a part that has stopped taking commands. */
#define WEDGE_RUN 3
static unsigned s_fail_run;

static bool take_reset(uint16_t stat)
{
    const bool r = s_reset_seen || (lr20xx_stat_plausible(stat) && LR20XX_STAT_RESET_SRC(stat) != 0);
    s_reset_seen = false;
    if (r) s_agc_forced = false;
    return r;
}

static esp_err_t LORA_HOT frame(uint8_t *io, size_t n)
{
    spi_device_handle_t dev = ls_lora_hw_dev();
    if (!dev) return ESP_ERR_INVALID_STATE;
    const uint16_t op = n >= 2 ? (uint16_t)((io[0] << 8) | io[1]) : 0;
    esp_err_t err = ls_lora_hw_transfer_bytes(io, io, n);
    if (err == ESP_OK && n >= 2) {
        s_stat = (uint16_t)((io[0] << 8) | io[1]);
        if (lr20xx_stat_plausible(s_stat) && LR20XX_STAT_RESET_SRC(s_stat) != 0) s_reset_seen = true;
        else if (s_stat != 0 && s_last_op && lr20xx_stat_plausible(s_stat) &&
                 LR20XX_STAT_CMD(s_stat) < LR20XX_CMD_OK) {
            s_refused_op = s_last_op;
            s_refused_n++;
        }
        if (op) s_last_op = op;
        s_trace[s_trace_n % TRACE_N].op = op;
        s_trace[s_trace_n % TRACE_N].stat = s_stat;
        s_trace_n++;
    }
    return err;
}

/* Every command below holds the SPI lock from its BUSY wait to its last frame
   (ls_lora_priv.h). A read is two frames with a BUSY wait between them, and a
   frame from another task in that gap is read back as the answer; the Stat the
   composite commands judge afterwards is s_stat, which any frame overwrites. */
#define LOCKED_RET(type, expr)                                                \
    do { if (!ls_lora_hw_lock_wait()) return LOCKED_BUSY_##type;              \
         type r_ = (expr); ls_lora_hw_unlock(); return r_; } while (0)

/* A console command that found the part in another receiver's hands. */
static int lr_busy(void) { puts("lora: radio busy, another receiver holds it"); return 1; }

static esp_err_t write_locked(uint16_t op, const uint8_t *args, size_t n)
{
    if (1 + 1 + n > FRAME_MAX || (n && !args)) return ESP_ERR_INVALID_SIZE;
    if (!ls_lora_hw_wait_not_busy(20)) {
        ESP_LOGW(TAG, "busy stuck high before 0x%04X", (unsigned)op);
        s_fail_run++;
        return ESP_ERR_TIMEOUT;
    }
    uint8_t buf[FRAME_MAX];
    const size_t len = 2 + n;
    buf[0] = (uint8_t)(op >> 8);
    buf[1] = (uint8_t)op;
    if (n) memcpy(&buf[2], args, n);
    esp_err_t err = frame(buf, len);
    if (err == ESP_OK && len >= 6)
        s_irq = ((uint32_t)buf[2] << 24) | ((uint32_t)buf[3] << 16) |
                ((uint32_t)buf[4] << 8) | buf[5];
    return err;
}

extern void ls_lap_lr_tx_key(uint64_t us) __attribute__((weak));

esp_err_t lr20xx_write(uint16_t op, const uint8_t *args, size_t n)
{
    if (!ls_lora_hw_lock_wait()) return ESP_ERR_TIMEOUT;
    const bool mark = op == LR20XX_OP_SET_TX && ls_lap_lr_tx_key;
    const uint64_t us = mark ? esp_timer_get_time() : 0;
    esp_err_t e = write_locked(op, args, n);
    if (mark && e == ESP_OK)
        ls_lap_lr_tx_key(us);
    ls_lora_hw_unlock();
    return e;
}

/* Read answers per opcode, for `lora lrreads`: how many carried CMD_DAT; how
   many came back first as the part's default stream (CMD_OK and the IRQ word,
   the frame clocked before the answer was ready: RadioLib issue #1857); how
   many of those never turned into an answer; and how many said anything else
   (a refusal, or a bus that reads as nothing). */
#define READ_STAT_SLOTS 24
typedef struct { uint16_t op; uint32_t dat, early, refused, other; } read_stat_t;
static read_stat_t s_read_stat[READ_STAT_SLOTS];

static read_stat_t *LORA_HOT read_stat_slot(uint16_t op)
{
    for (int i = 0; i < READ_STAT_SLOTS; i++) {
        if (s_read_stat[i].op == op) return &s_read_stat[i];
        if (!s_read_stat[i].op) { s_read_stat[i].op = op; return &s_read_stat[i]; }
    }
    return NULL;
}

/* Set only by lr20xx_read_stamped, under the lock: the CPU cycle count just
   before the request frame, whose chip-select edge GetTimestampValue counts to. */
static uint32_t *s_read_stamp;

static esp_err_t LORA_HOT read_locked(uint16_t op, const uint8_t *args, size_t n,
                             uint8_t *out, size_t m)
{
    if (2 + n > FRAME_MAX || 2 + m > FRAME_MAX || m > 14 || (n && !args))
        return ESP_ERR_INVALID_SIZE;
    if (!ls_lora_hw_wait_not_busy(20)) {
        ESP_LOGW(TAG, "busy stuck high before read 0x%04X", (unsigned)op);
        s_fail_run++;
        return ESP_ERR_TIMEOUT;
    }
    uint8_t buf[FRAME_MAX];
    buf[0] = (uint8_t)(op >> 8);
    buf[1] = (uint8_t)op;
    if (n) memcpy(&buf[2], args, n);
    if (s_read_stamp) *s_read_stamp = esp_cpu_get_cycle_count();
    esp_err_t err = frame(buf, 2 + n);
    if (err != ESP_OK) return err;

    /* The step that is easy to forget: the part is preparing the answer and
       BUSY says so. Clocking the second frame early reads nothing. BUSY rises
       a moment after the first frame ends, so it is not sampled at once: a
       BUSY that has not risen yet reads the same as an answer that is ready. */
    esp_rom_delay_us(1);
    if (!ls_lora_hw_wait_not_busy(20)) {
        ESP_LOGW(TAG, "busy stuck high after the first frame of read 0x%04X",
                 (unsigned)op);
        s_fail_run++;
        return ESP_ERR_TIMEOUT;
    }
    memset(buf, 0, 2 + m);
    err = frame(buf, 2 + m);
    read_stat_t *rs = read_stat_slot(op);
    if (err == ESP_OK && LR20XX_STAT_CMD(s_stat) == LR20XX_CMD_OK) {
        /* An answer says CMD_DAT. CMD_OK with the IRQ word behind it is the
           default stream: this frame came before the answer did, and its
           bytes are not the answer (a packet length read this way is the top
           of the IRQ word, 4 on a plain RxDone). The answer is still to come,
           so clock it again, once. */
        if (rs) rs->early++;
        esp_rom_delay_us(1);
        if (!ls_lora_hw_wait_not_busy(20)) {
            ESP_LOGW(TAG, "busy stuck high before the answer to read 0x%04X", (unsigned)op);
            s_fail_run++;
            return ESP_ERR_TIMEOUT;
        }
        memset(buf, 0, 2 + m);
        err = frame(buf, 2 + m);
        if (err == ESP_OK && LR20XX_STAT_CMD(s_stat) == LR20XX_CMD_OK) {
            if (rs) rs->refused++;
            ESP_LOGW(TAG, "read 0x%04X: no answer, only the default stream (stat 0x%04X)",
                     (unsigned)op, (unsigned)s_stat);
            s_fail_run++;
            return ESP_ERR_INVALID_RESPONSE;
        }
    }
    if (rs && err == ESP_OK) {
        if (LR20XX_STAT_CMD(s_stat) == LR20XX_CMD_DAT) rs->dat++;
        else rs->other++;
    }
    /* A refusal (CMD_FAIL, CMD_PERR) or a bus that reads as nothing carries no
       answer: its bytes are not copied out as if they were one. */
    if (err == ESP_OK && (!lr20xx_stat_plausible(s_stat) || s_stat == 0x0000 ||
                          LR20XX_STAT_CMD(s_stat) < LR20XX_CMD_OK))
        return ESP_ERR_INVALID_RESPONSE;
    if (err == ESP_OK && out && m) memcpy(out, &buf[2], m);
    return err;
}

esp_err_t lr20xx_read(uint16_t op, const uint8_t *args, size_t n,
                      uint8_t *out, size_t m)
{
    LOCKED_RET(esp_err_t, read_locked(op, args, n, out, m));
}

static esp_err_t read_stamped_locked(uint16_t op, const uint8_t *args, size_t n,
                                     uint8_t *out, size_t m, uint32_t *cyc)
{
    s_read_stamp = cyc;
    const esp_err_t e = read_locked(op, args, n, out, m);
    s_read_stamp = NULL;
    return e;
}
esp_err_t lr20xx_read_stamped(uint16_t op, const uint8_t *args, size_t n,
                              uint8_t *out, size_t m, uint32_t *cyc)
{
    LOCKED_RET(esp_err_t, read_stamped_locked(op, args, n, out, m, cyc));
}

/* -------------------------------------------------------------- commands -- */

static esp_err_t get_status_locked(lr20xx_status_t *out)
{
    if (!ls_lora_hw_wait_not_busy(20)) {
        ESP_LOGW(TAG, "busy stuck high before GetStatus");
        s_fail_run++;
        return ESP_ERR_TIMEOUT;
    }
    uint8_t buf[6] = { LR20XX_OP_GET_STATUS >> 8, (uint8_t)LR20XX_OP_GET_STATUS, 0, 0, 0, 0 };
    esp_err_t err = frame(buf, sizeof(buf));
    if (err != ESP_OK) return err;
    s_irq = ((uint32_t)buf[2] << 24) | ((uint32_t)buf[3] << 16) |
            ((uint32_t)buf[4] << 8) | buf[5];
    if (out) { out->stat = s_stat; out->irq = s_irq; }
    return ESP_OK;
}

esp_err_t lr20xx_get_status(lr20xx_status_t *out)
{
    LOCKED_RET(esp_err_t, get_status_locked(out));
}

esp_err_t lr20xx_get_version(uint8_t *major, uint8_t *minor)
{
    uint8_t v[2] = { 0, 0 };
    esp_err_t err = lr20xx_read(LR20XX_OP_GET_VERSION, NULL, 0, v, sizeof(v));
    if (err != ESP_OK) return err;
    if (major) *major = v[0];
    if (minor) *minor = v[1];
    return ESP_OK;
}

esp_err_t lr20xx_check_last_ok(void)
{
    lr20xx_status_t st;
    esp_err_t err = lr20xx_get_status(&st);
    if (err != ESP_OK) return err;
    if (!lr20xx_stat_plausible(st.stat) || LR20XX_STAT_CMD(st.stat) != LR20XX_CMD_OK) {
        /* A part that has stopped answering is named every few seconds, not on
           every one of the hundreds of refusals its users then collect. */
        static int64_t s_said_us;
        const int64_t now = esp_timer_get_time();
        if (s_fail_run < 3 || now - s_said_us > 5000000) {
            s_said_us = now;
            ESP_LOGW(TAG, "last command not accepted: stat 0x%04X (cmd status %u)%s",
                     (unsigned)st.stat, (unsigned)LR20XX_STAT_CMD(st.stat),
                     s_fail_run >= 3 ? " (more like it held back for 5 s)" : "");
            trace_dump();
        }
        s_fail_run++;
        return ESP_ERR_INVALID_RESPONSE;
    }
    s_fail_run = 0;
    return ESP_OK;
}

static esp_err_t probe_locked(lr20xx_info_t *info)
{
    lr20xx_status_t st;
    esp_err_t err = lr20xx_get_status(&st);
    if (err != ESP_OK) return err;
    /* All zeros and all ones are a bus nobody drives. Zeros are a "plausible"
       Stat, so they are refused here and not left to the version check alone. */
    if (st.stat == 0x0000 || !lr20xx_stat_plausible(st.stat)) return ESP_ERR_NOT_FOUND;

    uint8_t major = 0, minor = 0;
    err = lr20xx_get_version(&major, &minor);
    if (err != ESP_OK) return err;
    if (!lr20xx_stat_plausible(lr20xx_last_stat())) return ESP_ERR_NOT_FOUND;
    /* LR2021 is 1.24; LR2012 and LR2022 are both 2.0 (datasheet 6.7.2). A
       different minor on major 1 is still an LR2021, only a firmware the
       datasheet does not list. */
    if (major != 1 && major != 2) return ESP_ERR_NOT_FOUND;

    if (info) {
        info->fw_major = major;
        info->fw_minor = minor;
        info->stat = st.stat;
        info->lr2021 = major == 1;
    }
    if (major == 1 && minor != 0x18)
        ESP_LOGW(TAG, "LR2021 firmware 1.%u, not the 1.24 the datasheet lists",
                 (unsigned)minor);
    return ESP_OK;
}

esp_err_t lr20xx_probe(lr20xx_info_t *info)
{
    LOCKED_RET(esp_err_t, probe_locked(info));
}

bool lr20xx_bound_info(lr20xx_info_t *out)
{
    if (out) *out = s_info;
    return s_bound;
}

void lr20xx_bind(const lr20xx_info_t *info)
{
    if (info) s_info = *info;
    s_bound = true;
    s_reset_seen = false;       /* the probe's GetStatus read the reset source; nothing is configured yet */
    s_fail_run = 0;
    /* Start the IRQ poll from nothing pending. */
    (void)lr20xx_clear_irq(LR20XX_IRQ_ALL);
}

esp_err_t lr20xx_set_standby(bool xosc)
{
    const uint8_t mode = xosc ? 1 : 0;
    return lr20xx_write(LR20XX_OP_SET_STANDBY, &mode, 1);
}

/* The synthesizer setting that puts `hz` on air with a reference that runs
   `ppb` fast: hz / (1 + ppb * 1e-9), rounded to the nearest hertz. s_rf_hz
   and everything else keep the nominal frequency; only the frame differs. */
uint32_t lr20xx_fcorr_hz(uint32_t hz, int32_t ppb)
{
    if (!ppb || ppb > LS_LR_FCORR_MAX_PPB || ppb < -LS_LR_FCORR_MAX_PPB) return hz;
    const int64_t den = 1000000000ll + ppb;
    const int64_t num = (int64_t)hz * 1000000000ll;
    return (uint32_t)((num + den / 2) / den);
}

double lr20xx_fcorr_exact(uint32_t hz, int32_t ppb)
{
    if (!ppb || ppb > LS_LR_FCORR_MAX_PPB || ppb < -LS_LR_FCORR_MAX_PPB) return (double)hz;
    return (double)hz * 1e9 / (1e9 + (double)ppb);
}

/* The transmit grid (header). word = floor(Hz x 2^20 / 1e6), the carrier
   floor(word / 128) x 128 words: line k = floor(Hz x 128 / 15625), at
   k x 15625 / 128 Hz. Measured 12-04 on the T-Display's LR at 915 MHz
   (asked +60 Hz: +0.3; +90 Hz, the next block: +121.1) and on the Nano's
   radio B; other bands assumed the same. */
static uint64_t grid_line_of(uint32_t prog_hz) { return (uint64_t)prog_hz * 128u / 15625u; }
static double grid_line_hz(uint64_t k) { return (double)k * 15625.0 / 128.0; }

double lr20xx_tx_grid_floor_hz(uint32_t prog_hz) { return grid_line_hz(grid_line_of(prog_hz)); }

uint32_t lr20xx_tx_grid_nearest(uint32_t prog_hz, double want_hz, double *line_hz)
{
    const uint64_t k = want_hz > 0 ? (uint64_t)llround(want_hz * 128.0 / 15625.0) : 0;
    if (line_hz) *line_hz = grid_line_hz(k);
    if (grid_line_of(prog_hz) == k) return prog_hz;
    /* 1.008..2 Hz above the line: the word is 1..2 above its multiple of 128
       whether the part floors or rounds the hertz. */
    return (uint32_t)(k * 15625u / 128u) + 2u;
}

void lr20xx_tx_grid_for(uint32_t hz, int32_t ppb, lr20xx_tx_grid_t *out)
{
    if (!out) return;
    const double scale = (ppb && ppb <= LS_LR_FCORR_MAX_PPB && ppb >= -LS_LR_FCORR_MAX_PPB) ? 1.0 + ppb * 1e-9 : 1.0;
    double line = 0;
    out->asked_hz = hz;
    out->prog_hz = lr20xx_fcorr_hz(hz, ppb);
    out->floor_hz = lr20xx_tx_grid_floor_hz(out->prog_hz) * scale;
    out->tx_prog_hz = lr20xx_tx_grid_nearest(out->prog_hz, lr20xx_fcorr_exact(hz, ppb), &line);
    out->nearest_hz = line * scale;
}

/* What the part holds: the hertz last sent by SetRfFrequency, whether that
   was a transmit's grid retune (the receive tune is sent again before the
   next SetRx), and the last transmit keyed, for the readouts. */
static uint32_t s_prog_hz;
static bool     s_tx_retuned;
static uint32_t s_tx_last_asked;
static double   s_tx_last_air;

bool lr20xx_tx_last(uint32_t *asked_hz, double *on_air_hz)
{
    if (asked_hz) *asked_hz = s_tx_last_asked;
    if (on_air_hz) *on_air_hz = s_tx_last_air;
    return s_tx_last_asked != 0;
}

static void put_rf_hz(uint8_t a[4], uint32_t nominal_hz)
{
    const uint32_t hz = lr20xx_fcorr_hz(nominal_hz, settings_get_lr_fcorr_ppb());
    a[0] = (uint8_t)(hz >> 24); a[1] = (uint8_t)(hz >> 16);
    a[2] = (uint8_t)(hz >> 8);  a[3] = (uint8_t)hz;
}

/* The frequency word of a tune below LR20XX_ROM_TUNE_MIN_HZ, 0 for any
   other: what set_rx_locked writes before it starts the receiver. */
static uint32_t s_low_word;

/* SetRfFrequency with these four bytes, or the lowest one it takes and our
   word kept for the receiver's start. */
static esp_err_t send_rf_hz(const uint8_t a[4])
{
    const uint32_t hz = ((uint32_t)a[0] << 24) | ((uint32_t)a[1] << 16) | ((uint32_t)a[2] << 8) | a[3];
    s_low_word = 0;
    if (hz >= LR20XX_ROM_TUNE_MIN_HZ) return lr20xx_write(LR20XX_OP_SET_RF_FREQUENCY, a, 4);
    /* The registers are known on this ROM only. */
    if (!s_info.lr2021 || s_info.fw_major != 1 || s_info.fw_minor != 24) return ESP_ERR_NOT_SUPPORTED;
    const uint32_t m = LR20XX_ROM_TUNE_MIN_HZ;
    const uint8_t b[4] = { (uint8_t)(m >> 24), (uint8_t)(m >> 16), (uint8_t)(m >> 8), (uint8_t)m };
    const esp_err_t err = lr20xx_write(LR20XX_OP_SET_RF_FREQUENCY, b, sizeof(b));
    if (err == ESP_OK) s_low_word = (uint32_t)((((uint64_t)hz << 20) + 500000u) / 1000000u);
    return err;
}

/* Lock held, the part tuned (s_rf_hz) and in standby, about to key: the
   carrier onto the grid line nearest s_rf_hz. *line_prog (if given) gets
   that line in programmed hertz, for an I/Q stream to rotate the rest off. */
static esp_err_t tx_grid_tune_locked(double *line_prog)
{
    if (!s_rf_hz) return ESP_OK;
    const int32_t ppb = settings_get_lr_fcorr_ppb();
    const double want = lr20xx_fcorr_exact(s_rf_hz, ppb);
    const uint32_t cur = s_prog_hz ? s_prog_hz : lr20xx_fcorr_hz(s_rf_hz, ppb);
    double line = 0;
    const uint32_t p = lr20xx_tx_grid_nearest(cur, want, &line);
    esp_err_t err = ESP_OK;
    if (p != cur) {
        const uint8_t a[4] = { (uint8_t)(p >> 24), (uint8_t)(p >> 16), (uint8_t)(p >> 8), (uint8_t)p };
        err = send_rf_hz(a);
        if (err == ESP_OK) { s_prog_hz = p; s_tx_retuned = true; }
        else line = lr20xx_tx_grid_floor_hz(cur);
    }
    if (line_prog) *line_prog = line;
    s_tx_last_asked = s_rf_hz;
    s_tx_last_air = line * (lr20xx_fcorr_exact(s_rf_hz, 0) / want);
    return err;
}

/* Lock held, in standby: the exact receive tune back after a transmit
   moved the part to a grid line. */
static esp_err_t rx_tune_back_locked(void)
{
    if (!s_tx_retuned || !s_rf_hz) return ESP_OK;
    uint8_t a[4];
    put_rf_hz(a, s_rf_hz);
    const esp_err_t err = send_rf_hz(a);
    if (err == ESP_OK) {
        s_tx_retuned = false;
        s_prog_hz = ((uint32_t)a[0] << 24) | ((uint32_t)a[1] << 16) | ((uint32_t)a[2] << 8) | a[3];
    }
    return err;
}

/* ---------------------------------------------------- RSSI calibration --

   Semtech's measured gain and noise figure for each of the 27 receive gain
   steps (G1..G11, then G12 and G13 with LNA boost 0..7), from the LoRa USP
   v1.3.0 reference BSP (examples/radio_hal/ral_lr20xx_bsp.c, Clear BSD,
   Semtech 2025): the numbers the part turns into the RSSI it reports. The
   part ships with one LF table; Semtech measured three, and the 490 MHz one
   is the closer fit at 433. Gain is dB in 8.2 fixed point (signed, 10 bits),
   noise figure dB in 6.2. SetRssiCalibration 0x0205: a byte saying which
   tables follow (bit 0 LF, bit 1 HF), then 3 bytes a step.

   Measured at three places; the part tunes 84 MHz - 2.74 GHz. Across the
   LF path (to 1.5 GHz) each step is a straight line between the 490 MHz
   table and the 868/915 one (taken as 890 MHz), carried on at the same slope
   to 300 MHz and to 1 GHz and held flat past them: an estimate that never
   wanders far from a measurement. The HF path (1.5 - 2.74 GHz) has the one
   2.4 GHz table. A bench measurement would replace the estimate.

   Sent at init (LF + HF) and again, LF only, when a retune moves to another
   10 MHz step of the estimate. 'lora lrrssical' shows it, and holds the
   490 or 868 table as measured for an A/B. */
#define RSSI_CAL_STEPS      27
#define RSSI_CAL_LF_A_HZ    490000000u   /* the 490 MHz table              */
#define RSSI_CAL_LF_B_HZ    890000000u   /* the 868/915 MHz table          */
#define RSSI_CAL_LF_LO_HZ   300000000u   /* slope carried this far, then flat */
#define RSSI_CAL_LF_HI_HZ   1000000000u
#define RSSI_CAL_BUCKET_HZ  10000000u
typedef struct { int16_t gain_q2; uint8_t nf_q2; } rssi_cal_step_t;
static const rssi_cal_step_t RSSI_CAL_LF_868_915[RSSI_CAL_STEPS] = {
    { -32,219}, {  -8,204}, {  16,194}, {  36,175}, {  56,156}, {  73,137}, {  90,122},
    { 112, 95}, { 130, 62}, { 152, 41}, { 173, 26}, { 190, 16}, { 196, 13}, { 200, 13},
    { 202, 13}, { 203, 12}, { 205, 12}, { 207, 12}, { 208, 12}, { 214, 12}, { 220, 11},
    { 223, 11}, { 226, 10}, { 227, 10}, { 228, 11}, { 230, 10}, { 232,  9},
};
static const rssi_cal_step_t RSSI_CAL_LF_490[RSSI_CAL_STEPS] = {
    { -46,221}, { -22,205}, {   2,190}, {  24,169}, {  44,147}, {  63,130}, {  84,113},
    { 104, 87}, { 138, 46}, { 158, 30}, { 181, 18}, { 200, 13}, { 196, 13}, { 208, 13},
    { 210, 13}, { 211, 13}, { 215, 12}, { 217, 12}, { 218, 12}, { 224, 12}, { 228, 12},
    { 231, 12}, { 234, 12}, { 237, 11}, { 238, 11}, { 240, 10}, { 242, 10},
};
static const rssi_cal_step_t RSSI_CAL_HF_2G4[RSSI_CAL_STEPS] = {
    { -58,240}, { -34,221}, { -10,208}, {   7,190}, {  25,171}, {  40,153}, {  53,137},
    {  77,113}, { 102, 89}, { 126, 65}, { 146, 47}, { 163, 34}, { 166, 32}, { 168, 31},
    { 170, 30}, { 171, 30}, { 172, 29}, { 176, 26}, { 175, 27}, { 187, 29}, { 190, 29},
    { 193, 27}, { 194, 26}, { 195, 26}, { 196, 25}, { 198, 24}, { 199, 24},
};

#define RSSI_CAL_NONE (-1)
static int s_rssi_cal_lf = RSSI_CAL_NONE;   /* the 10 MHz step the part holds   */
static const rssi_cal_step_t *s_rssi_cal_hold;   /* 'lora lrrssical 490|868' */
static esp_err_t s_rssi_cal_err = ESP_OK;
/* After a failed status read the table on the chip is unknown. Keep the
   last accepted selection and restore it on the next applicable tune. */
static uint8_t s_rssi_cal_pending;    /* LF 1, LF and HF 3 */
static int64_t s_rssi_cal_retry_us;
static rssi_cal_step_t s_rssi_cal_est[RSSI_CAL_STEPS];
/* The last LF frequency asked for: a reset forgets s_rf_hz, and the part
   comes back up for the band it is about to be tuned to. */
static uint32_t s_rssi_cal_hz;

/* The step of the estimate a frequency falls in; 0 for "not tuned yet",
   which takes the 868/915 table as measured, as Semtech's BSP does. */
static int rssi_cal_bucket(uint32_t hz)
{
    if (!hz) return 0;
    if (hz < RSSI_CAL_LF_LO_HZ) hz = RSSI_CAL_LF_LO_HZ;
    if (hz > RSSI_CAL_LF_HI_HZ) hz = RSSI_CAL_LF_HI_HZ;
    return (int)((hz + RSSI_CAL_BUCKET_HZ / 2) / RSSI_CAL_BUCKET_HZ);
}
static int rssi_cal_round(float v) { return (int)(v < 0 ? v - 0.5f : v + 0.5f); }
/* The LF table for a bucket, into s_rssi_cal_est. */
static const rssi_cal_step_t *rssi_cal_lf_est(int bucket)
{
    if (!bucket) return RSSI_CAL_LF_868_915;
    const float f = (float)bucket * (float)RSSI_CAL_BUCKET_HZ;
    const float t = (f - (float)RSSI_CAL_LF_A_HZ) / (float)(RSSI_CAL_LF_B_HZ - RSSI_CAL_LF_A_HZ);
    for (int i = 0; i < RSSI_CAL_STEPS; i++) {
        const rssi_cal_step_t a = RSSI_CAL_LF_490[i], b = RSSI_CAL_LF_868_915[i];
        int g = rssi_cal_round((float)a.gain_q2 + t * (float)(b.gain_q2 - a.gain_q2));
        int n = rssi_cal_round((float)a.nf_q2 + t * (float)(b.nf_q2 - a.nf_q2));
        if (g < -512) g = -512;
        if (g > 511) g = 511;          /* 10-bit signed */
        if (n < 0) n = 0;
        if (n > 255) n = 255;
        s_rssi_cal_est[i].gain_q2 = (int16_t)g;
        s_rssi_cal_est[i].nf_q2 = (uint8_t)n;
    }
    return s_rssi_cal_est;
}
static uint8_t *rssi_cal_put(uint8_t *at, const rssi_cal_step_t *t)
{
    for (int i = 0; i < RSSI_CAL_STEPS; i++) {
        const uint16_t g = (uint16_t)t[i].gain_q2;
        *at++ = (uint8_t)(g >> 8); *at++ = (uint8_t)g; *at++ = t[i].nf_q2;
    }
    return at;
}
/* The lock is taken here (it nests), and the frame goes from the one DMA
   buffer, as the FIFO writes do: 165 bytes is past FRAME_MAX. */
static esp_err_t rssi_cal_send(const rssi_cal_step_t *lf, const rssi_cal_step_t *hf)
{
    if (!ls_lora_hw_lock_wait()) return ESP_ERR_TIMEOUT;
    esp_err_t err = ESP_OK;
    uint8_t *pkt = ls_lora_hw_pkt();
    if (!pkt) err = ESP_ERR_INVALID_STATE;
    else if (!ls_lora_hw_wait_not_busy(20)) { s_fail_run++; err = ESP_ERR_TIMEOUT; }
    if (err == ESP_OK) {
        pkt[0] = 0x02; pkt[1] = 0x05;
        pkt[2] = (uint8_t)((lf ? 0x01 : 0) | (hf ? 0x02 : 0));
        uint8_t *at = &pkt[3];
        if (lf) at = rssi_cal_put(at, lf);
        if (hf) at = rssi_cal_put(at, hf);
        err = frame(pkt, (size_t)(at - pkt));
        /* The part answers in the next frame's status. */
        if (err == ESP_OK) err = lr20xx_check_last_ok();
    }
    ls_lora_hw_unlock();
    s_rssi_cal_pending = err == ESP_OK ? 0 : (hf ? 3 : 1);
    s_rssi_cal_retry_us = 0;
    s_rssi_cal_err = err;
    if (err == ESP_OK && lf) s_rssi_cal_lf = s_rssi_cal_hold ? RSSI_CAL_NONE : rssi_cal_bucket(s_rssi_cal_hz);
    if (err != ESP_OK) ESP_LOGW(TAG, "RSSI calibration not taken: %s", esp_err_to_name(err));
    return err;
}
/* Before a retune: the LF table for where it is going, if that is another
   step of the estimate. A failure is logged and never stops the retune. The
   step is taken from hz, which s_rf_hz becomes once the retune lands. */
static void rssi_cal_follow(uint32_t hz)
{
    const bool low = hz < LR20XX_HF_PATH_MIN_HZ;
    if (low) s_rssi_cal_hz = hz;
    if (s_rssi_cal_pending) {
        if (!low && s_rssi_cal_pending == 1) return;
        if (esp_timer_get_time() < s_rssi_cal_retry_us) return;
        const rssi_cal_step_t *lf = s_rssi_cal_hold ? s_rssi_cal_hold :
            rssi_cal_lf_est(rssi_cal_bucket(s_rssi_cal_hz));
        const rssi_cal_step_t *hf = s_rssi_cal_pending == 3 ? RSSI_CAL_HF_2G4 : NULL;
        if (rssi_cal_send(lf, hf) != ESP_OK)
            s_rssi_cal_retry_us = esp_timer_get_time() + 1000000;
        return;
    }
    if (!low) return;
    if (s_rssi_cal_hold || s_rssi_cal_lf == RSSI_CAL_NONE) return;
    const int b = rssi_cal_bucket(hz);
    if (b == s_rssi_cal_lf) return;
    if (rssi_cal_send(rssi_cal_lf_est(b), NULL) == ESP_OK) s_rssi_cal_lf = b;
}

/* RADIOS > ANTENNAS AUTO: the switch follows each retune (ls_board_hw.c; absent in host builds). */
#pragma weak ls_board_hw_antenna_follow
esp_err_t lr20xx_set_rf_frequency(uint32_t hz)
{
    if (hz < LR20XX_FREQ_MIN_HZ || hz > LR20XX_FREQ_MAX_HZ) return ESP_ERR_INVALID_ARG;
    rssi_cal_follow(hz);
    uint8_t a[4];
    put_rf_hz(a, hz);
    /* Forgotten before the frame goes out, so a frame that fails cannot leave
       a transmit armed for a frequency the part may now be on. */
    if (LS_TX_UNLOCKED_BUILD ? (hz >= LR20XX_HF_PATH_MIN_HZ) != s_pa_hf
                       : (hz >= LR20XX_TX_FREQ_LIMIT_HZ || hz < LR20XX_TX_FREQ_MIN_HZ)) s_pa_lf = false;
    s_rf_hz = 0;
    s_prog_hz = 0;
    s_tx_retuned = false;
    const esp_err_t err = send_rf_hz(a);
    if (err == ESP_OK) {
        s_rf_hz = hz;
        if (ls_board_hw_antenna_follow) ls_board_hw_antenna_follow(hz);
        s_prog_hz = ((uint32_t)a[0] << 24) | ((uint32_t)a[1] << 16) | ((uint32_t)a[2] << 8) | a[3];
    }
    return err;
}

esp_err_t lr20xx_set_rx_path(lr20xx_rx_path_t path, uint8_t boost)
{
    if ((int)path != LR20XX_PATH_LF && (int)path != LR20XX_PATH_HF) return ESP_ERR_INVALID_ARG;
    if (boost > 7) return ESP_ERR_INVALID_ARG;
    const uint8_t a[2] = { (uint8_t)path, boost };
    return lr20xx_write(LR20XX_OP_SET_RX_PATH, a, sizeof(a));
}

esp_err_t lr20xx_calib_fe(const uint16_t words[3])
{
    if (!words) return ESP_ERR_INVALID_ARG;
    const uint8_t a[6] = { (uint8_t)(words[0] >> 8), (uint8_t)words[0],
                           (uint8_t)(words[1] >> 8), (uint8_t)words[1],
                           (uint8_t)(words[2] >> 8), (uint8_t)words[2] };
    return lr20xx_write(LR20XX_OP_CALIB_FE, a, sizeof(a));
}

esp_err_t lr20xx_calib_fe_hz(uint32_t hz, lr20xx_rx_path_t path)
{
    const uint16_t w = lr20xx_calib_fe_word(hz, path);
    if (!w) return ESP_ERR_INVALID_ARG;
    const uint16_t words[3] = { w, 0, 0 };
    return lr20xx_calib_fe(words);
}

/* GetErrors bit 14: RSSI saturated during the self-reception cancellation
   (SRC) calibration. Datasheet Rev 2.2 calls bits 12-15 RFU; Semtech's own
   driver (v2.1.0, LR20XX_SYSTEM_ERRORS_SRC_SATURATION_CALIB_MASK) names it,
   "may come from an interferer". RadioLib's setFrequency runs CalibFE again
   on that one cause, 5 ms apart; any other refusal is final. */
#define LR20XX_ERR_SRC_SATURATION 0x4000u
#define CALIB_FE_TRIES            3
static uint32_t s_calfe_saturated;

/* CalibFE holds BUSY while it measures. On the board (2026-12-23) a search
   over the cellular bands found it held past the 20 ms every command waits,
   and the sweep it belonged to failed. */
#define CALIB_FE_BUSY_MS  200
#define CALIB_FE_USUAL_US 20000
static uint32_t s_calfe_long, s_calfe_max_us;
static esp_err_t calib_fe_wait(void)
{
    const int64_t t0 = esp_timer_get_time();
    const esp_err_t err = lr20xx_wait_ready(CALIB_FE_BUSY_MS);
    const uint32_t us = (uint32_t)(esp_timer_get_time() - t0);
    if (us > s_calfe_max_us) s_calfe_max_us = us;
    if (us > CALIB_FE_USUAL_US) {
        s_calfe_long++;
        ESP_LOGD(TAG, "CalibFE held BUSY %lu us", (unsigned long)us);
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "busy stuck high %d ms after CalibFE", CALIB_FE_BUSY_MS);
        s_fail_run++;
    }
    return err;
}

esp_err_t lr20xx_calib_fe_checked(const uint16_t words[3])
{
    esp_err_t err = ESP_ERR_INVALID_RESPONSE;
    /* The part answered every one of these frames: a refusal for saturation
       must not count toward the reset a part that stopped answering gets. */
    const unsigned fail_run = s_fail_run;
    for (int i = 0; i < CALIB_FE_TRIES; i++) {
        /* Cleared before a retry only: a clear before every CalibFE would cost
           each tune a frame. A bit 14 left from earlier costs at most the two
           retries. */
        if (i) {
            err = lr20xx_clear_errors();
            if (err != ESP_OK) return err;
            vTaskDelay(pdMS_TO_TICKS(5) ? pdMS_TO_TICKS(5) : 1);
        }
        err = lr20xx_calib_fe(words);
        if (err == ESP_OK) err = calib_fe_wait();
        if (err == ESP_OK) err = lr20xx_check_last_ok();
        if (err != ESP_ERR_INVALID_RESPONSE) return err;   /* accepted, or the bus failed */
        uint16_t errors = 0;
        if (lr20xx_get_errors(&errors) != ESP_OK || !(errors & LR20XX_ERR_SRC_SATURATION))
            return err;
        s_fail_run = fail_run;
        s_calfe_saturated++;
        ESP_LOGW(TAG, "CalibFE: a strong signal saturated it (errors 0x%04X), try %d of %d",
                 (unsigned)errors, i + 1, CALIB_FE_TRIES);
    }
    return err;
}

esp_err_t lr20xx_calib_fe_hz_checked(uint32_t hz, lr20xx_rx_path_t path)
{
    const uint16_t w = lr20xx_calib_fe_word(hz, path);
    if (!w) return ESP_ERR_INVALID_ARG;
    const uint16_t words[3] = { w, 0, 0 };
    return lr20xx_calib_fe_checked(words);
}

/* In Rx on a hand-written word: is the synthesiser on it? Without the lock
   bit the receiver hears some other frequency, so stop it and say so. */
static esp_err_t low_lock_wait(void)
{
    uint32_t v = 0;
    esp_err_t err = ESP_OK;
    for (int i = 0; i < 20 && err == ESP_OK; i++) {
        err = lr20xx_read_reg32(LR20XX_REG_SYNTH_STATUS, &v);
        if (err == ESP_OK && (v >> 31)) return ESP_OK;
        esp_rom_delay_us(100);
    }
    (void)lr20xx_set_standby(true);
    ESP_LOGW(TAG, "no synthesiser lock at %lu Hz (%08lX)", (unsigned long)s_rf_hz, (unsigned long)v);
    return err == ESP_OK ? ESP_ERR_NOT_FOUND : err;
}

static esp_err_t set_rx_locked(uint32_t timeout)
{
    const uint8_t a[3] = { (uint8_t)(timeout >> 16), (uint8_t)(timeout >> 8), (uint8_t)timeout };
    esp_err_t err = rx_tune_back_locked();
    if (err == ESP_OK && s_low_word) err = lr20xx_write_reg32(LR20XX_REG_SYNTH_WORD, s_low_word);
    if (err == ESP_OK) err = lr20xx_write(LR20XX_OP_SET_RX, a, sizeof(a));
    if (err == ESP_OK && s_low_word) err = low_lock_wait();
    return err;
}

esp_err_t lr20xx_set_rx(uint32_t timeout)
{
    if (timeout > 0xFFFFFFu) return ESP_ERR_INVALID_ARG;
    LOCKED_RET(esp_err_t, set_rx_locked(timeout));
}

static esp_err_t get_rssi_inst_locked(float *dbm)
{
    uint8_t d[2] = { 0, 0 };
    esp_err_t err = lr20xx_read(LR20XX_OP_GET_RSSI_INST, NULL, 0, d, sizeof(d));
    if (err != ESP_OK) return err;
    /* The answer comes back behind the Stat of the read. Refuse a bus that
       reads as nothing, and a part that says the read failed. */
    const uint16_t s = lr20xx_last_stat();
    if (!lr20xx_stat_plausible(s) || s == 0x0000 || LR20XX_STAT_CMD(s) < LR20XX_CMD_OK)
        return ESP_ERR_INVALID_RESPONSE;
    if (dbm) *dbm = lr20xx_rssi_dbm(d[0], d[1]);
    return ESP_OK;
}

esp_err_t lr20xx_get_rssi_inst(float *dbm)
{
    LOCKED_RET(esp_err_t, get_rssi_inst_locked(dbm));
}

esp_err_t lr20xx_get_errors(uint16_t *errors)
{
    uint8_t d[2] = { 0, 0 };
    esp_err_t err = lr20xx_read(LR20XX_OP_GET_ERRORS, NULL, 0, d, sizeof(d));
    if (err == ESP_OK && errors) *errors = (uint16_t)((d[0] << 8) | d[1]);
    return err;
}

esp_err_t lr20xx_clear_errors(void)
{
    return lr20xx_write(LR20XX_OP_CLEAR_ERRORS, NULL, 0);
}

esp_err_t lr20xx_clear_irq(uint32_t mask)
{
    const uint8_t a[4] = { (uint8_t)(mask >> 24), (uint8_t)(mask >> 16),
                           (uint8_t)(mask >> 8), (uint8_t)mask };
    return lr20xx_write(LR20XX_OP_CLEAR_IRQ, a, sizeof(a));
}

esp_err_t lr20xx_get_and_clear_irq(uint32_t *irq)
{
    uint8_t d[4] = { 0, 0, 0, 0 };
    esp_err_t err = lr20xx_read(LR20XX_OP_GET_CLEAR_IRQ, NULL, 0, d, sizeof(d));
    if (err == ESP_OK && irq)
        *irq = ((uint32_t)d[0] << 24) | ((uint32_t)d[1] << 16) | ((uint32_t)d[2] << 8) | d[3];
    return err;
}

esp_err_t lr20xx_irq_pending(bool *pending, uint32_t *irq)
{
    lr20xx_status_t st;
    esp_err_t err = lr20xx_get_status(&st);
    if (err != ESP_OK) return err;
    if (!lr20xx_stat_plausible(st.stat)) return ESP_ERR_INVALID_RESPONSE;
    if (pending) *pending = LR20XX_STAT_IRQ(st.stat) != 0;
    if (irq) *irq = st.irq;
    return ESP_OK;
}

esp_err_t lr20xx_tune_rx(uint32_t hz, int boost)
{
    if (hz < LR20XX_FREQ_MIN_HZ || hz > LR20XX_FREQ_MAX_HZ) return ESP_ERR_INVALID_ARG;
    if (boost < -1 || boost > 7) return ESP_ERR_INVALID_ARG;
    const lr20xx_rx_path_t path = lr20xx_path_for_hz(hz);
    const uint8_t b = boost >= 0 ? (uint8_t)boost : (path == LR20XX_PATH_HF ? 4 : 0);

    esp_err_t err = lr20xx_calib_fe_hz_checked(hz, path);
    if (err == ESP_OK) err = lr20xx_set_rf_frequency(hz);
    if (err == ESP_OK) err = lr20xx_check_last_ok();
    if (err == ESP_OK) err = lr20xx_set_rx_path(path, b);
    if (err == ESP_OK) err = lr20xx_check_last_ok();
    return err;
}

/* ----------------------------------------- DIO, FIFO and OOK commands ----- */

esp_err_t lr20xx_set_dio_function(uint8_t dio, uint8_t func, uint8_t pull)
{
    if (dio < 5 || dio > 11 || func > 0xF || pull > 3) return ESP_ERR_INVALID_ARG;
    /* DIO5 takes only the pull-up in sleep: any other value fails the command,
       and the whole radio setup with it. The older T-LR2021 V0.2 switches on
       DIO5 (issue 11). */
    if (dio == 5) pull = LR20XX_DIO_PULL_UP;
    const uint8_t a[2] = { dio, (uint8_t)((func << 4) | pull) };
    return lr20xx_write(LR20XX_OP_SET_DIO_FUNCTION, a, sizeof(a));
}

esp_err_t lr20xx_set_dio_rf_switch(uint8_t dio, uint8_t config)
{
    if (dio < 5 || dio > 11 || (config & 0xE0)) return ESP_ERR_INVALID_ARG;
    const uint8_t a[2] = { dio, config };
    return lr20xx_write(LR20XX_OP_SET_DIO_RFSW, a, sizeof(a));
}

esp_err_t lr20xx_set_dio_irq(uint8_t dio, uint32_t irq_mask)
{
    if (dio < 5 || dio > 11) return ESP_ERR_INVALID_ARG;
    const uint8_t a[5] = { dio, (uint8_t)(irq_mask >> 24), (uint8_t)(irq_mask >> 16),
                           (uint8_t)(irq_mask >> 8), (uint8_t)irq_mask };
    return lr20xx_write(LR20XX_OP_SET_DIO_IRQ, a, sizeof(a));
}

esp_err_t lr20xx_wait_ready(int timeout_ms)
{
    return ls_lora_hw_wait_not_busy(timeout_ms) ? ESP_OK : ESP_ERR_TIMEOUT;
}

static esp_err_t calibrate_locked(uint8_t blocks)
{
    if (blocks & 0x90) return ESP_ERR_INVALID_ARG;   /* rfu bits 7 and 4 */
    s_cal_result = lr20xx_write(LR20XX_OP_CALIBRATE, &blocks, 1);
    if (s_cal_result == ESP_OK) s_cal_result = lr20xx_wait_ready(s_tcxo ? 300 : 200);
    if (s_cal_result == ESP_OK) s_cal_result = lr20xx_check_last_ok();
    s_cal_errors = 0;
    const esp_err_t err = lr20xx_get_errors(&s_cal_errors);
    if (s_cal_result == ESP_OK) s_cal_result = err;
    if (s_cal_result == ESP_OK && s_cal_errors) s_cal_result = ESP_ERR_INVALID_RESPONSE;
    return s_cal_result;
}

esp_err_t lr20xx_calibrate(uint8_t blocks)
{
    LOCKED_RET(esp_err_t, calibrate_locked(blocks));
}

/* The part's temperature and supply, refreshed from standby by the setup
   at most every 30 s. 11-bit readings; Vbe and the crystal sensor agree
   within 0.3 C on the board (2026-11-21). A failed reading keeps the last. */
#define HEALTH_EVERY_US (30 * 1000000LL)
/* Written under the radio lock, read by DIAG without it (an I/Q stream can
   hold the lock for minutes): a sequence count, odd while a write is under
   way, and a reader that copies until it sees the same even count twice. */
static struct { int16_t temp_c10; uint16_t vbat_mv; int64_t at_us; uint32_t read_us; bool ok; } s_health;
static volatile uint32_t s_health_seq;
static int64_t s_health_try_us;

/* Only accessed under the radio lock. Retry a failed measurement reset
   before the next scheduled sample, even when the first read failed. */
static bool s_health_needs_clear;
static bool health_meas_clear(void)
{
    s_health_needs_clear = lr20xx_write_reg_mask32(0xF40500u, 0x3u << 8, 0) != ESP_OK;
    return !s_health_needs_clear;
}

static void health_read_locked(void)
{
    const int64_t t0 = esp_timer_get_time();
    if (s_health_try_us && t0 - s_health_try_us < HEALTH_EVERY_US) return;
    s_health_try_us = t0;
    const unsigned fail_run = s_fail_run;
    uint8_t t[2] = {0}, v[2] = {0};
    const uint8_t a_t = (1u << 3) | 3u, a_v = (1u << 3) | 3u;   /* unit format, 11 bits, Vbe */
    esp_err_t err = ESP_FAIL;
    if (!s_health_needs_clear || health_meas_clear()) {
        err = read_locked(LR20XX_OP_GET_TEMP, &a_t, 1, t, 2);
        if (!health_meas_clear()) err = ESP_FAIL;
        if (err == ESP_OK) {
            err = read_locked(LR20XX_OP_GET_VBAT, &a_v, 1, v, 2);
            if (!health_meas_clear()) err = ESP_FAIL;
        }
    }
    /* A part that will not answer a measurement is not a wedged radio: the
       reading is skipped, and the refusals do not count toward a reset. */
    s_fail_run = fail_run;
    if (err != ESP_OK) return;
    const int raw = ((t[0] << 8) | t[1]) >> 3;          /* Temp(12:5).(4:0) */
    s_health_seq++;
    __sync_synchronize();
    s_health.temp_c10 = (int16_t)((raw * 10) / 32);
    s_health.vbat_mv = (uint16_t)(((v[0] & 0x1F) << 8) | v[1]);
    s_health.at_us = esp_timer_get_time();
    s_health.read_us = (uint32_t)(s_health.at_us - t0);
    s_health.ok = true;
    __sync_synchronize();
    s_health_seq++;
}

bool lr20xx_chip_health(lr20xx_health_t *out)
{
    for (int tries = 0; tries < 8; tries++) {
        const uint32_t a = s_health_seq;
        __sync_synchronize();
        const typeof(s_health) h = s_health;
        __sync_synchronize();
        if ((a & 1u) || a != s_health_seq) continue;
        if (!h.ok) return false;
        if (out) {
            out->temp_c10 = h.temp_c10;
            out->vbat_mv = h.vbat_mv;
            out->age_s = (uint32_t)((esp_timer_get_time() - h.at_us) / 1000000);
            out->read_us = h.read_us;
        }
        return true;
    }
    return false;
}

/* LilyGO InitLr2021 order; retain the receive paths' calibration mask. */
static esp_err_t initialize_locked(void)
{
    s_tcxo = (settings_get_lr_tcxo() || s_tcxo_retry) && !s_xtal_fallback;
    s_dcdc = settings_get_lr_dcdc();
    esp_err_t err = lr20xx_set_standby(false);
    if (err == ESP_OK) err = lr20xx_check_last_ok();
    if (err == ESP_OK) err = lr20xx_clear_errors();
    if (err == ESP_OK) err = lr20xx_check_last_ok();
    if (err == ESP_OK && s_tcxo) {
        const uint32_t ticks = LR20XX_TCXO_DELAY_TICKS;
        /* the port's supply: 3.3 V for the board's module */
        const uint8_t a[5] = { ls_lora_port()->tcxo_code, (uint8_t)(ticks >> 24),
                              (uint8_t)(ticks >> 16), (uint8_t)(ticks >> 8), (uint8_t)ticks };
        err = lr20xx_write(LR20XX_OP_SET_TCXO_MODE, a, sizeof(a));
        if (err == ESP_OK) err = lr20xx_wait_ready(1200);
        if (err == ESP_OK) err = lr20xx_check_last_ok();
    }
    const uint8_t reg = s_dcdc ? 2 : 0;   /* SetRegMode: 0 LDO, 2 DCDC */
    if (err == ESP_OK) err = lr20xx_write(LR20XX_OP_SET_REG_MODE, &reg, 1);
    if (err == ESP_OK) err = lr20xx_check_last_ok();
    if (err == ESP_OK) err = lr20xx_set_fallback_standby_rc();
    if (err == ESP_OK) err = lr20xx_check_last_ok();
    if (err == ESP_OK) err = lr20xx_clear_irq(LR20XX_IRQ_ALL);
    if (err == ESP_OK) err = lr20xx_check_last_ok();
    if (err == ESP_OK)
        err = lr20xx_calibrate(LR20XX_CAL_LF_RC | LR20XX_CAL_HF_RC | LR20XX_CAL_PLL |
                               LR20XX_CAL_AAF | LR20XX_CAL_MU | LR20XX_CAL_PA_OFF);
    /* A reset forgot the tables; the part reports RSSI on its own until they
       are back. Not a reason to fail the bring-up. */
    s_rssi_cal_lf = RSSI_CAL_NONE;
    s_rssi_cal_pending = 0;
    if (err == ESP_OK)
        (void)rssi_cal_send(s_rssi_cal_hold ? s_rssi_cal_hold : rssi_cal_lf_est(rssi_cal_bucket(s_rssi_cal_hz)),
                            RSSI_CAL_HF_2G4);
    uint16_t errors = 0;
    const esp_err_t eerr = lr20xx_get_errors(&errors);
    if (s_tcxo && eerr == ESP_OK && (errors & ((1u << 0) | (1u << 2)))) {
        s_xtal_fallback = true;
        ESP_LOGW(TAG, "TCXO errors 0x%04X, trying the crystal", (unsigned)errors);
        err = ls_lora_hw_reset();
        s_cop_loaded = false;
        s_reset_seen = true;
        s_agc_forced = false;
        if (err == ESP_OK) err = initialize_locked();
        /* A module with a crystal and no TCXO (Waveshare Core2021-XF) fails
           the TCXO start every boot. When the crystal then comes up clean,
           keep it, so later boots start on it without the failed attempt. */
        uint16_t xerr = 0;
        if (err == ESP_OK && lr20xx_get_errors(&xerr) == ESP_OK &&
            !(xerr & ((1u << 0) | (1u << 2))) && settings_get_lr_tcxo()) {
            if (settings_set_lr_tcxo(false))
                ESP_LOGW(TAG, "no TCXO on this module: crystal saved ('lora lrclk tcxo' undoes); "
                              "a crystal is off by tens of ppm, 'lora lrfcorr learn' measures it");
        }
    } else if (!s_tcxo && !s_xtal_fallback && !s_tcxo_retry && eerr == ESP_OK &&
               (errors & ((1u << 0) | (1u << 2)))) {
        /* Saved as crystal but the oscillator did not start: a TCXO module
           after a module swap. Try the TCXO for this boot; the saved choice
           stays until 'lora lrclk' changes it. */
        s_tcxo_retry = true;
        ESP_LOGW(TAG, "crystal errors 0x%04X, trying the TCXO for this boot", (unsigned)errors);
        err = ls_lora_hw_reset();
        s_cop_loaded = false;
        s_reset_seen = true;
        s_agc_forced = false;
        if (err == ESP_OK) err = initialize_locked();
    }
#ifdef ESP_PLATFORM   /* a measurement of the part itself; the host fakes have nothing to measure */
    if (err == ESP_OK) health_read_locked();
#endif
    return err;
}

esp_err_t lr20xx_initialize(void)
{
    LOCKED_RET(esp_err_t, initialize_locked());
}

esp_err_t lr20xx_set_fallback_standby_rc(void)
{
    const uint8_t mode = LR20XX_FALLBACK_STBY_RC;
    return lr20xx_write(LR20XX_OP_SET_FALLBACK, &mode, 1);
}

esp_err_t lr20xx_set_packet_type_ook(void)
{
    const uint8_t type = LR20XX_PKT_TYPE_OOK;
    return lr20xx_write(LR20XX_OP_SET_PACKET_TYPE, &type, 1);
}

esp_err_t lr20xx_set_agc_gain(uint8_t step)
{
    if (step > LR20XX_MODES_GAIN_MAX) return ESP_ERR_INVALID_ARG;
    const esp_err_t err = lr20xx_write(LR20XX_OP_SET_AGC_GAIN, &step, 1);
    if (err == ESP_OK) s_agc_forced = step != 0;
    return err;
}

esp_err_t lr20xx_clear_rx_fifo(void)
{
    return lr20xx_write(LR20XX_OP_CLEAR_RX_FIFO, NULL, 0);
}

static esp_err_t LORA_HOT get_rx_fifo_level_locked(uint16_t *level)
{
    uint8_t d[2] = { 0, 0 };
    esp_err_t err = read_locked(LR20XX_OP_GET_RX_FIFO_LVL, NULL, 0, d, sizeof(d));
    if (err != ESP_OK) return err;
    const uint16_t s = lr20xx_last_stat();
    if (!lr20xx_stat_plausible(s) || s == 0x0000 || LR20XX_STAT_CMD(s) < LR20XX_CMD_OK)
        return ESP_ERR_INVALID_RESPONSE;
    if (level) *level = (uint16_t)((d[0] << 8) | d[1]);
    return ESP_OK;
}

esp_err_t lr20xx_get_rx_fifo_level(uint16_t *level)
{
    LOCKED_RET(esp_err_t, get_rx_fifo_level_locked(level));
}

static bool LORA_HOT read_stat_ok(void);

#define FIFO_READ_MAX 257   /* the 259-byte packet buffer less the two Stat bytes */

#if LS_HAS_LAKE_TV && !LS_TV_RX_USB
/* LAKE TV's receive session sets this while it holds the bus at the fast
   capture clock: shorter FIFO reads there keep FLRC reception from
   stalling. 0 leaves every other session as it was. */
static size_t s_rx_chunk;
#endif

static esp_err_t LORA_HOT read_rx_fifo_locked(uint8_t *dst, size_t n)
{
    uint8_t *pkt = ls_lora_hw_pkt();
    if (!pkt) return ESP_ERR_INVALID_STATE;
    if (!dst || n == 0 || n > FIFO_READ_MAX) return ESP_ERR_INVALID_ARG;
    /* Two opcode/status bytes leave 62 payload bytes in the CPU SPI FIFO.
       Keep caller/sink block sizes and continuity accounting unchanged. */
    size_t max_payload = ls_lora_hw_capture_active() ? 62u : FIFO_READ_MAX;
#if LS_HAS_LAKE_TV && !LS_TV_RX_USB
    if (s_rx_chunk) max_payload = s_rx_chunk;
#endif
    while (n) {
        const size_t part = n > max_payload ? max_payload : n;
        if (!ls_lora_hw_wait_not_busy(20)) {
            ESP_LOGW(TAG, "busy stuck high before the FIFO read");
            s_fail_run++;
            return ESP_ERR_TIMEOUT;
        }
        memset(pkt, 0, 2 + part);
        pkt[0] = (uint8_t)(LR20XX_OP_READ_RX_FIFO >> 8);
        pkt[1] = (uint8_t)LR20XX_OP_READ_RX_FIFO;
        esp_err_t err = frame(pkt, 2 + part);
        if (err != ESP_OK) return err;
        /* Do not let a later chunk hide an error in an earlier status. */
        if (ls_lora_hw_capture_active() && !read_stat_ok()) return ESP_ERR_INVALID_RESPONSE;
        memcpy(dst, &pkt[2], part);
        dst += part;
        n -= part;
    }
    return ESP_OK;
}

/* The packet buffer is the one DMA buffer, so it is held from the fill to the
   copy out. */
esp_err_t lr20xx_read_rx_fifo(uint8_t *dst, size_t n)
{
    LOCKED_RET(esp_err_t, read_rx_fifo_locked(dst, n));
}

/* 6.2.2: Addr(3), Mask(4), Data(4). Only the bits of Mask change. */
esp_err_t lr20xx_write_reg_mask32(uint32_t addr, uint32_t mask, uint32_t data)
{
    if (addr > 0xFFFFFFu) return ESP_ERR_INVALID_ARG;
    const uint8_t a[11] = { (uint8_t)(addr >> 16), (uint8_t)(addr >> 8), (uint8_t)addr,
                            (uint8_t)(mask >> 24), (uint8_t)(mask >> 16), (uint8_t)(mask >> 8), (uint8_t)mask,
                            (uint8_t)(data >> 24), (uint8_t)(data >> 16), (uint8_t)(data >> 8), (uint8_t)data };
    return lr20xx_write(LR20XX_OP_WRITE_REG_MASK, a, sizeof(a));
}

/* 6.2.3 with Len 1: Addr(3), Len(1); the answer is Stat then four data bytes. */
esp_err_t lr20xx_read_reg32(uint32_t addr, uint32_t *value)
{
    if (addr > 0xFFFFFFu) return ESP_ERR_INVALID_ARG;
    const uint8_t a[4] = { (uint8_t)(addr >> 16), (uint8_t)(addr >> 8), (uint8_t)addr, 1 };
    uint8_t d[4] = { 0, 0, 0, 0 };
    if (!ls_lora_hw_lock_wait()) return ESP_ERR_TIMEOUT;
    esp_err_t err = lr20xx_read(LR20XX_OP_READ_REG, a, sizeof(a), d, sizeof(d));
    const uint16_t s = lr20xx_last_stat();
    ls_lora_hw_unlock();
    if (err != ESP_OK) return err;
    if (!lr20xx_stat_plausible(s) || s == 0x0000 || LR20XX_STAT_CMD(s) < LR20XX_CMD_OK)
        return ESP_ERR_INVALID_RESPONSE;
    if (value) *value = ((uint32_t)d[0] << 24) | ((uint32_t)d[1] << 16) | ((uint32_t)d[2] << 8) | d[3];
    return ESP_OK;
}

esp_err_t lr20xx_ook_set_modulation(uint32_t bitrate_bps, uint8_t pulse_shape,
                                    uint8_t rx_bw, uint8_t depth)
{
    if (bitrate_bps == 0 || (bitrate_bps & 0x80000000u) || depth > 1)
        return ESP_ERR_INVALID_ARG;
    const uint8_t a[7] = { (uint8_t)(bitrate_bps >> 24), (uint8_t)(bitrate_bps >> 16),
                           (uint8_t)(bitrate_bps >> 8), (uint8_t)bitrate_bps,
                           pulse_shape, rx_bw, depth };
    return lr20xx_write(LR20XX_OP_SET_OOK_MOD, a, sizeof(a));
}

esp_err_t lr20xx_ook_set_packet_fixed(uint16_t pre_len_tx, uint16_t payload_len,
                                      uint8_t crc_type)
{
    if (crc_type > 4) return ESP_ERR_INVALID_ARG;
    /* byte 4: rfu(3:0) | addr_comp(1:0) = 0 | pkt_format(1:0) = 0, fixed length;
       byte 7: Crc(3:0) in the high nibble, Manchester(3:0) = 0, off. */
    const uint8_t a[6] = { (uint8_t)(pre_len_tx >> 8), (uint8_t)pre_len_tx, 0x00,
                           (uint8_t)(payload_len >> 8), (uint8_t)payload_len,
                           (uint8_t)(crc_type << 4) };
    return lr20xx_write(LR20XX_OP_SET_OOK_PKT, a, sizeof(a));
}

esp_err_t lr20xx_ook_set_sync_none(void)
{
    /* Syncword(31:0) = 0, bit_order 1 (MSB first, as RadioLib's ADS-B setup),
       nb_bits(6:0) = 0: nothing is matched after the preamble pattern. */
    const uint8_t a[5] = { 0, 0, 0, 0, 0x80 };
    return lr20xx_write(LR20XX_OP_SET_OOK_SYNC, a, sizeof(a));
}

esp_err_t lr20xx_ook_set_detector(uint16_t pattern, uint8_t length_bits, uint8_t repeats)
{
    if (length_bits < 1 || length_bits > 16 || repeats > 31) return ESP_ERR_INVALID_ARG;
    /* The part answers a parameter error, measured on an LR2021 FW 1.24 over
       50 patterns, unless the length is even and the first two chips (bits 0
       and 1) differ; refused here so the caller hears why at once. */
    if ((length_bits & 1u) || !((pattern ^ (pattern >> 1)) & 1u)) return ESP_ERR_INVALID_ARG;
    /* byte 4 pattern_length(3:0) is the length minus one; byte 6 is sw_is_raw 0,
       sfd_kind 0 (falling edge) and sfd_length 0, all required for ADS-B. */
    const uint8_t a[5] = { (uint8_t)(pattern >> 8), (uint8_t)pattern,
                           (uint8_t)(length_bits - 1), repeats, 0x00 };
    return lr20xx_write(LR20XX_OP_SET_OOK_DETECTOR, a, sizeof(a));
}

static esp_err_t get_ook_packet_status_locked(lr20xx_ook_pkt_status_t *out)
{
    uint8_t d[6] = { 0 };
    esp_err_t err = lr20xx_read(LR20XX_OP_GET_OOK_PKT_STAT, NULL, 0, d, sizeof(d));
    if (err != ESP_OK) return err;
    const uint16_t s = lr20xx_last_stat();
    if (!lr20xx_stat_plausible(s) || s == 0x0000 || LR20XX_STAT_CMD(s) < LR20XX_CMD_OK)
        return ESP_ERR_INVALID_RESPONSE;
    if (out) {
        /* Table 16-9: pkt_len(2), rssi_avg(8:1), RssiHigh(8:1), then a byte
           with rssi_avg(0) in bit 2 and RssiHigh(0) in bit 0, then Lqi. */
        out->pkt_len = (uint16_t)((d[0] << 8) | d[1]);
        out->rssi_avg_dbm  = -(float)(((unsigned)d[2] << 1) | ((d[4] >> 2) & 1u)) / 2.0f;
        out->rssi_high_dbm = -(float)(((unsigned)d[3] << 1) | (d[4] & 1u)) / 2.0f;
        out->lqi = d[5];
    }
    return ESP_OK;
}

esp_err_t lr20xx_get_ook_packet_status(lr20xx_ook_pkt_status_t *out)
{
    LOCKED_RET(esp_err_t, get_ook_packet_status_locked(out));
}

lr20xx_rx_bw_t lr20xx_wide_rx_bw(uint32_t min_hz)
{
    /* Table 11-4, the four rungs at 2 MHz and above, narrowest first. */
    static const lr20xx_rx_bw_t ladder[] = {
        { 2222222u, 192 }, { 2666667u, 128 }, { 2857143u, 64 }, { 3076923u, 0 },
    };
    for (size_t i = 0; i < sizeof(ladder) / sizeof(ladder[0]); i++)
        if (ladder[i].hz >= min_hz) return ladder[i];
    return ladder[sizeof(ladder) / sizeof(ladder[0]) - 1];
}

/* Table 11-4, the rungs from 3076.9 kHz to 512.8 kHz, widest first. */
const lr20xx_rx_bw_t lr20xx_ook_rx_bw_table[] = {
    { 3076923u, 0 },   { 2857143u, 64 },  { 2666667u, 128 }, { 2222222u, 192 },
    { 1333333u, 136 }, { 1111111u, 200 }, { 888889u, 144 },  { 769231u, 24 },
    { 740741u, 208 },  { 714286u, 88 },   { 666667u, 152 },  { 615385u, 32 },
    { 571429u, 96 },   { 555556u, 216 },  { 533333u, 160 },  { 512821u, 17 },
};
const int lr20xx_ook_rx_bw_table_n =
    (int)(sizeof(lr20xx_ook_rx_bw_table) / sizeof(lr20xx_ook_rx_bw_table[0]));

lr20xx_rx_bw_t lr20xx_ook_rx_bw_nearest(uint32_t hz)
{
    int best = 0;
    uint32_t best_d = UINT32_MAX;
    for (int i = 0; i < lr20xx_ook_rx_bw_table_n; i++) {
        const uint32_t w = lr20xx_ook_rx_bw_table[i].hz;
        const uint32_t d = w > hz ? w - hz : hz - w;
        if (d < best_d) { best_d = d; best = i; }      /* strictly less: a tie keeps the wider */
    }
    return lr20xx_ook_rx_bw_table[best];
}

/* The interrupts the session reads. RxDone drives it; the rest are how a
   dropped or failed reception shows up. */
#define MODES_IRQ_MASK (LR20XX_IRQ_RX_DONE | LR20XX_IRQ_TIMEOUT | LR20XX_IRQ_CRC_ERROR | \
                        LR20XX_IRQ_LEN_ERROR | LR20XX_IRQ_CMD_ERROR | LR20XX_IRQ_ERROR)

static esp_err_t configure_dios_mask(uint32_t irq_mask)
{
    esp_err_t err = ESP_OK;
    /* The port's table: the board's own (LS_BOARD_LR20XX_RFSW_TABLE), or a
       header module's. Nothing transmits on the HF path, so a table that
       routes Tx HF to the antenna is refused before a single frame goes out.
       Tx LF is the transmit state this driver uses. */
    const ls_lora_port_t *port = ls_lora_port();
    for (int i = 0; !LS_TX_UNLOCKED_BUILD && i < port->rfsw_n; i++)
        if (port->rfsw[i].config & LR20XX_RFSW_TX_HF) {
            ESP_LOGE(TAG, "RF switch table sets the HF transmit state on DIO%u", (unsigned)port->rfsw[i].dio);
            return ESP_ERR_INVALID_ARG;
        }
    for (int i = 0; i < port->rfsw_n && err == ESP_OK; i++) {
        err = lr20xx_set_dio_function(port->rfsw[i].dio, LR20XX_DIO_FUNC_RF_SWITCH, LR20XX_DIO_PULL_AUTO);
        if (err == ESP_OK) err = lr20xx_check_last_ok();
        if (err == ESP_OK) err = lr20xx_set_dio_rf_switch(port->rfsw[i].dio, port->rfsw[i].config);
        if (err == ESP_OK) err = lr20xx_check_last_ok();
    }
    if (port->irq_dio >= 0) {
        if (err == ESP_OK)
            err = lr20xx_set_dio_function((uint8_t)port->irq_dio, LR20XX_DIO_FUNC_IRQ, LR20XX_DIO_PULL_NONE);
        if (err == ESP_OK) err = lr20xx_check_last_ok();
        if (err == ESP_OK) err = lr20xx_set_dio_irq((uint8_t)port->irq_dio, irq_mask);
        if (err == ESP_OK) err = lr20xx_check_last_ok();
    }
    return err;
}

esp_err_t lr20xx_configure_dios(void)
{
    return configure_dios_mask(MODES_IRQ_MASK);
}

/* ------------------------------ LoRa, GFSK and LF transmit commands ------ */

esp_err_t lr20xx_set_packet_type(uint8_t type)
{
    return lr20xx_write(LR20XX_OP_SET_PACKET_TYPE, &type, 1);
}

/* RadioLib's LR2021 table, narrowest first. 101.5625, 203.125, 406.25 and
   812.5 kHz are rounded to the nearest hertz; the airtime they give is within
   a microsecond a symbol. The four below 31.25 kHz (7.8125, 10.417, 15.625
   and 20.833 kHz) are RFU in datasheet Rev 2.2; RadioLib measured them
   working against an SX1262 (its #1929, commit 16567089). */
const lr20xx_lora_bw_t lr20xx_lora_bw_table[] = {
    {    7813, 0x00 }, {   10417, 0x08 }, {   15625, 0x01 }, {   20833, 0x09 },
    {   31250, 0x02 }, {   41667, 0x0A }, {   62500, 0x03 }, {   83333, 0x0B },
    {  101563, 0x0C }, {  125000, 0x04 }, {  203125, 0x0D }, {  250000, 0x05 },
    {  406250, 0x0E }, {  500000, 0x06 }, {  812500, 0x0F }, { 1000000, 0x07 },
};
const int lr20xx_lora_bw_table_n =
    (int)(sizeof(lr20xx_lora_bw_table) / sizeof(lr20xx_lora_bw_table[0]));

lr20xx_lora_bw_t lr20xx_lora_bw_nearest(uint32_t hz)
{
    int best = 0;
    uint32_t best_d = UINT32_MAX;
    for (int i = 0; i < lr20xx_lora_bw_table_n; i++) {
        const uint32_t w = lr20xx_lora_bw_table[i].hz;
        const uint32_t d = w > hz ? w - hz : hz - w;
        if (d < best_d) { best_d = d; best = i; }      /* strictly less: a tie keeps the narrower */
    }
    return lr20xx_lora_bw_table[best];
}

bool lr20xx_lora_ldro(uint8_t sf, uint32_t bw_hz)
{
    /* 2^SF / BW >= 16 ms, kept in integers so it agrees exactly with the
       decision the airtime sum makes. */
    if (!bw_hz || sf > 12) return false;
    return ((uint64_t)1 << sf) * 1000000ull >= 16000ull * bw_hz;
}

esp_err_t lr20xx_lora_set_modulation(uint8_t sf, uint8_t bw_code, uint8_t cr, bool ldro)
{
    if (sf < 5 || sf > 12 || bw_code > 0x0F || cr < 1 || cr > 4) return ESP_ERR_INVALID_ARG;
    const uint8_t a[2] = { (uint8_t)((sf << 4) | bw_code), (uint8_t)((cr << 4) | (ldro ? 1 : 0)) };
    return lr20xx_write(LR20XX_OP_SET_LORA_MOD, a, sizeof(a));
}

esp_err_t lr20xx_lora_set_packet(uint16_t preamble, uint8_t payload_len, bool implicit,
                                 bool crc_on, bool invert_iq)
{
    const uint8_t a[4] = { (uint8_t)(preamble >> 8), (uint8_t)preamble, payload_len,
                           (uint8_t)((implicit ? 4 : 0) | (crc_on ? 2 : 0) | (invert_iq ? 1 : 0)) };
    return lr20xx_write(LR20XX_OP_SET_LORA_PKT, a, sizeof(a));
}

esp_err_t lr20xx_lora_set_syncword(uint8_t sync_word)
{
    return lr20xx_write(LR20XX_OP_SET_LORA_SYNC, &sync_word, 1);
}

/* A read whose Stat says it was answered. */
static bool LORA_HOT read_stat_ok(void)
{
    const uint16_t s = lr20xx_last_stat();
    return lr20xx_stat_plausible(s) && s != 0x0000 && LR20XX_STAT_CMD(s) >= LR20XX_CMD_OK;
}

esp_err_t lr20xx_get_lora_packet_status(lr20xx_lora_pkt_status_t *out)
{
    uint8_t d[9] = { 0 };
    if (!ls_lora_hw_lock_wait()) return ESP_ERR_TIMEOUT;
    esp_err_t err = lr20xx_read(LR20XX_OP_GET_LORA_PKT_ST, NULL, 0, d, sizeof(d));
    if (err == ESP_OK && !read_stat_ok()) err = ESP_ERR_INVALID_RESPONSE;
    ls_lora_hw_unlock();
    if (err != ESP_OK) return err;
    if (out) {
        /* SNR in quarter dB; the packet RSSI is byte 3 with its half-dB bit in
           bit 1 of byte 5. */
        out->snr_db = (float)(int8_t)d[2] / 4.0f;
        out->length = d[1]; out->cr = d[0] & 15; out->crc = d[0] & 0x10;
        out->detector = (d[5] >> 2) & 15;
        const uint32_t raw = ((uint32_t)d[6] << 16) | ((uint32_t)d[7] << 8) | d[8];
        out->fei_hz = (int32_t)(raw & 0x7fffff) - (int32_t)(raw & 0x800000);
        out->rssi_dbm = -(float)(((unsigned)d[3] << 1) | ((d[5] >> 1) & 1u)) / 2.0f;
    }
    return ESP_OK;
}

esp_err_t lr20xx_get_rx_pkt_length(uint16_t *len)
{
    uint8_t d[2] = { 0, 0 };
    if (!ls_lora_hw_lock_wait()) return ESP_ERR_TIMEOUT;
    esp_err_t err = lr20xx_read(LR20XX_OP_GET_RX_PKT_LEN, NULL, 0, d, sizeof(d));
    if (err == ESP_OK && !read_stat_ok()) err = ESP_ERR_INVALID_RESPONSE;
    ls_lora_hw_unlock();
    if (err == ESP_OK && len) *len = (uint16_t)((d[0] << 8) | d[1]);
    return err;
}

/* Side detector bytes: SF[7:4], PPM[2], IQ[0]; omitted slots disable.
   Validate the receive constraints before sending anything. */
esp_err_t lr20xx_lora_side_config(uint8_t main_sf, uint32_t bw_hz,
                                 const lr20xx_side_det_t *side, size_t count)
{
    if (main_sf < 5 || main_sf > 12 || count > 3 || (count && !side) ||
        (bw_hz >= 500000 && count > (main_sf >= 10 ? 1u : 2u))) return ESP_ERR_INVALID_ARG;
    uint8_t d[3];
    for (size_t i = 0; i < count; i++) {
        if (side[i].sf <= main_sf || side[i].sf > 12 || side[i].sf - main_sf > 4 ||
            side[i].ppm > 1 || side[i].iq > 1) return ESP_ERR_INVALID_ARG;
        for (size_t j = 0; j < i; j++) if (side[i].sf == side[j].sf) return ESP_ERR_INVALID_ARG;
        d[i] = (uint8_t)((side[i].sf << 4) | (side[i].ppm << 2) | side[i].iq);
    }
    return lr20xx_write(LR20XX_OP_SET_LORA_SIDE_CFG, d, count);
}
esp_err_t lr20xx_lora_side_sync(const uint8_t *sync, size_t count)
{
    if (count > 3 || (count && !sync)) return ESP_ERR_INVALID_ARG;
    return lr20xx_write(LR20XX_OP_SET_LORA_SIDE_SYNC, sync, count);
}
esp_err_t lr20xx_zwave_params(uint8_t rate, uint8_t bw, uint8_t filter,
                             uint8_t length, uint16_t preamble, uint8_t detect, bool fifo_fcs)
{
    if (rate > 3 || filter > 2) return ESP_ERR_INVALID_ARG;
    const uint8_t d[] = {rate, bw, filter, length, preamble >> 8, (uint8_t)preamble, detect, fifo_fcs};
    return lr20xx_write(LR20XX_OP_SET_ZWAVE_PARAMS, d, sizeof(d));
}
esp_err_t lr20xx_zwave_homeid(uint32_t homeid)
{
    const uint8_t d[] = {homeid >> 24, homeid >> 16, homeid >> 8, homeid};
    return lr20xx_write(LR20XX_OP_SET_ZWAVE_HOMEID, d, sizeof(d));
}
esp_err_t lr20xx_zwave_scan_config(const lr20xx_zwave_channel_t *channels, size_t count,
                                  uint8_t filter, bool fifo_fcs)
{
    /* FRAME_MAX holds the three-channel US scan. Four channels need a larger
       command frame and are deliberately refused here. */
    if (!channels || count < 2 || count > 3 || filter > 2) return ESP_ERR_INVALID_ARG;
    uint8_t d[19] = { (uint8_t)(count << 4), 0, filter, fifo_fcs };
    for (size_t i = 0; i < count; i++) {
        if (channels[i].hz < LR20XX_CHIP_RX_MIN_HZ || channels[i].hz > LR20XX_FSK_RX_MAX_HZ ||
            channels[i].rate > 3 || !channels[i].dwell) return ESP_ERR_INVALID_ARG;
        d[1] |= channels[i].rate << (2 * i);
        const uint32_t hz = channels[i].hz;
        d[4+5*i] = hz >> 24; d[5+5*i] = hz >> 16; d[6+5*i] = hz >> 8;
        d[7+5*i] = hz; d[8+5*i] = channels[i].dwell;
    }
    return lr20xx_write(LR20XX_OP_SET_ZWAVE_SCAN_CFG, d, 4+5*count);
}
esp_err_t lr20xx_zwave_scan(void) { return lr20xx_write(LR20XX_OP_SET_ZWAVE_SCAN, NULL, 0); }
esp_err_t lr20xx_wisun_mode(uint8_t mode, uint8_t bw)
{
    if (mode > 7) return ESP_ERR_INVALID_ARG;
    const uint8_t d[] = {mode, bw};
    return lr20xx_write(LR20XX_OP_SET_WISUN_MODE, d, sizeof(d));
}
esp_err_t lr20xx_wisun_packet(bool crc16, bool whitening, bool computed_crc,
                             uint8_t fec, uint16_t length, uint8_t preamble, uint8_t detect)
{
    if (fec > 3 || length > 2047) return ESP_ERR_INVALID_ARG;
    const uint8_t d[] = {(crc16 << 5) | (whitening << 4) | (computed_crc << 3) | fec,
                         length >> 8, (uint8_t)length, preamble, detect};
    return lr20xx_write(LR20XX_OP_SET_WISUN_PKT, d, sizeof(d));
}
esp_err_t lr20xx_engine_stats(bool wisun, lr20xx_engine_stats_t *out)
{
    if (!out) return ESP_ERR_INVALID_ARG;
    uint8_t d[6];
    if (!ls_lora_hw_lock_wait()) return ESP_ERR_TIMEOUT;
    esp_err_t err = lr20xx_read(wisun ? LR20XX_OP_GET_WISUN_STATS : LR20XX_OP_GET_ZWAVE_STATS, NULL, 0, d, sizeof(d));
    if (err == ESP_OK && !read_stat_ok()) err = ESP_ERR_INVALID_RESPONSE;
    ls_lora_hw_unlock();
    if (err == ESP_OK) {
        out->packets = (d[0] << 8) | d[1]; out->crc_errors = (d[2] << 8) | d[3];
        out->length_errors = (d[4] << 8) | d[5];
    }
    return err;
}
esp_err_t lr20xx_engine_status(bool wisun, lr20xx_engine_packet_t *out)
{
    if (!out) return ESP_ERR_INVALID_ARG;
    uint8_t d[8];
    if (!ls_lora_hw_lock_wait()) return ESP_ERR_TIMEOUT;
    esp_err_t err = lr20xx_read(wisun ? LR20XX_OP_GET_WISUN_STATUS : LR20XX_OP_GET_ZWAVE_STATUS, NULL, 0, d, wisun ? 8 : 7);
    if (err == ESP_OK && !read_stat_ok()) err = ESP_ERR_INVALID_RESPONSE;
    ls_lora_hw_unlock();
    if (err == ESP_OK) {
        memset(out, 0, sizeof(*out));
        const unsigned o = wisun ? 2 : 0;
        out->length = (d[o] << 8) | d[o+1];
        out->rssi_dbm = -d[o+2] - ((d[wisun ? 6 : 5] >> 2) & 1) * 0.5f;
        if (wisun) { out->phr = (d[0] << 8) | d[1]; out->sync = d[6] >> 7; }
        else { out->rate = d[4]; out->channel = d[5] >> 3; }
    }
    return err;
}

/* Table 11-4, every rung, narrowest first: each width 40 MHz / (D * M * 2^E)
   once, with the code of the smallest E where two codes give the same width,
   which is the one RadioLib's LR2021 table uses for every width it lists. */
const lr20xx_rx_bw_t lr20xx_fsk_rx_bw_table[] = {
    {    3472, 231 }, {    4167, 167 }, {    4340, 223 }, {    4464, 103 },
    {    4808,  39 }, {    5208, 159 }, {    5580,  95 }, {    5787, 215 },
    {    6010,  31 }, {    6944, 230 }, {    7440,  87 }, {    8013,  23 },
    {    8333, 166 }, {    8681, 222 }, {    8929, 102 }, {    9615,  38 },
    {   10417, 158 }, {   11161,  94 }, {   11574, 214 }, {   12019,  30 },
    {   13889, 229 }, {   14881,  86 }, {   16026,  22 }, {   16667, 165 },
    {   17361, 221 }, {   17857, 101 }, {   19231,  37 }, {   20833, 157 },
    {   22321,  93 }, {   23148, 213 }, {   24038,  29 }, {   27778, 228 },
    {   29762,  85 }, {   32051,  21 }, {   33333, 164 }, {   34722, 220 },
    {   35714, 100 }, {   38462,  36 }, {   41667, 156 }, {   44643,  92 },
    {   46296, 212 }, {   48077,  28 }, {   55556, 227 }, {   59524,  84 },
    {   64103,  20 }, {   66667, 163 }, {   69444, 219 }, {   71429,  99 },
    {   76923,  35 }, {   83333, 155 }, {   89286,  91 }, {   92593, 211 },
    {   96154,  27 }, {  111111, 226 }, {  119048,  83 }, {  128205,  19 },
    {  133333, 162 }, {  138889, 218 }, {  142857,  98 }, {  153846,  34 },
    {  166667, 154 }, {  178571,  90 }, {  185185, 210 }, {  192308,  26 },
    {  222222, 225 }, {  238095,  82 }, {  256410,  18 }, {  266667, 161 },
    {  277778, 217 }, {  285714,  97 }, {  307692,  33 }, {  333333, 153 },
    {  357143,  89 }, {  370370, 209 }, {  384615,  25 }, {  444444, 224 },
    {  476190,  81 }, {  512821,  17 }, {  533333, 160 }, {  555556, 216 },
    {  571429,  96 }, {  615385,  32 }, {  666667, 152 }, {  714286,  88 },
    {  740741, 208 }, {  769231,  24 }, {  888889, 144 }, {  952381,  80 },
    { 1025641,  16 }, { 1111111, 200 }, { 1333333, 136 }, { 1428571,  72 },
    { 1538462,   8 }, { 2222222, 192 }, { 2666667, 128 }, { 2857143,  64 },
    { 3076923,   0 },
};
const int lr20xx_fsk_rx_bw_table_n =
    (int)(sizeof(lr20xx_fsk_rx_bw_table) / sizeof(lr20xx_fsk_rx_bw_table[0]));

lr20xx_rx_bw_t lr20xx_fsk_rx_bw(uint32_t hz)
{
    for (int i = 0; i < lr20xx_fsk_rx_bw_table_n; i++)
        if (lr20xx_fsk_rx_bw_table[i].hz >= hz) return lr20xx_fsk_rx_bw_table[i];
    return lr20xx_fsk_rx_bw_table[lr20xx_fsk_rx_bw_table_n - 1];
}

void lr20xx_scan_plan(uint32_t min_hz, uint32_t max_hz, int n,
                      ls_lora_scan_plan_t *out, lr20xx_rx_bw_t *rung)
{
    if (!out) return;
    lr20xx_rx_bw_t bw = lr20xx_fsk_rx_bw(500000u);
    out->looks = 1;
    if (n > 1 && max_hz > min_hz) {
        const uint64_t span = (uint64_t)(max_hz - min_hz);
        const uint64_t gaps = (uint64_t)(n - 1);
        bw = lr20xx_fsk_rx_bw_table[lr20xx_fsk_rx_bw_table_n - 1];
        for (int i = 0; i < lr20xx_fsk_rx_bw_table_n; i++) {
            const lr20xx_rx_bw_t r = lr20xx_fsk_rx_bw_table[i];
            if (r.hz >= LR20XX_SCAN_BW_MIN_HZ && (uint64_t)r.hz * gaps >= span) { bw = r; break; }
        }
        const uint64_t covered = (uint64_t)bw.hz * gaps;
        if (covered < span) {
            uint64_t looks = (span + covered - 1) / covered;
            if (looks > LS_LORA_SCAN_LOOKS_MAX) looks = LS_LORA_SCAN_LOOKS_MAX;
            out->looks = (int)looks;
        }
    }
    out->bw_hz = bw.hz;
    out->settle_us = ls_lora_scan_settle_us(bw.hz);
    if (rung) *rung = bw;
}

esp_err_t lr20xx_gfsk_set_modulation(uint32_t bitrate_bps, uint8_t pulse_shape,
                                     uint8_t rx_bw, uint32_t deviation_hz)
{
    /* Bit 31 of the rate selects 1/256 bps units; whole bps here. */
    if (bitrate_bps == 0 || (bitrate_bps & 0x80000000u) || deviation_hz > 0xFFFFFFu)
        return ESP_ERR_INVALID_ARG;
    const uint8_t a[9] = { (uint8_t)(bitrate_bps >> 24), (uint8_t)(bitrate_bps >> 16),
                           (uint8_t)(bitrate_bps >> 8), (uint8_t)bitrate_bps,
                           pulse_shape, rx_bw, (uint8_t)(deviation_hz >> 16),
                           (uint8_t)(deviation_hz >> 8), (uint8_t)deviation_hz };
    return lr20xx_write(LR20XX_OP_SET_GFSK_MOD, a, sizeof(a));
}

esp_err_t lr20xx_gfsk_set_packet_fixed(uint16_t preamble_bits, uint8_t detect_bits,
                                       uint16_t payload_len)
{
    if (detect_bits > 32 || detect_bits % 8) return ESP_ERR_INVALID_ARG;
    /* Preamble(2), preamble detector length in bits (0 is off), then long
       preamble, length-in-bits, address filter and packet format all 0 (fixed
       length), payload length(2), and CRC type 0 with whitening 0. */
    const uint8_t a[7] = { (uint8_t)(preamble_bits >> 8), (uint8_t)preamble_bits, detect_bits, 0x00,
                           (uint8_t)(payload_len >> 8), (uint8_t)payload_len, 0x00 };
    return lr20xx_write(LR20XX_OP_SET_GFSK_PKT, a, sizeof(a));
}

esp_err_t lr20xx_gfsk_set_syncword(uint32_t sync_word, uint8_t bits)
{
    if (bits < 8 || bits > 32 || bits % 8) return ESP_ERR_INVALID_ARG;
    /* Eight sync bytes, the word right-aligned in them, then the bit order
       (bit 7, MSB first) and the length in bits. The top `bits` of sync_word
       are what an SX126x matches with the same session, so they are the ones
       placed. */
    uint8_t a[9] = { 0 };
    const uint32_t w = bits == 32 ? sync_word : sync_word >> (32 - bits);
    for (int i = 0; i < bits / 8; i++) a[7 - i] = (uint8_t)(w >> (8 * i));
    a[8] = (uint8_t)(0x80 | bits);
    return lr20xx_write(LR20XX_OP_SET_GFSK_SYNC, a, sizeof(a));
}

esp_err_t lr20xx_get_gfsk_packet_status(lr20xx_gfsk_pkt_status_t *out)
{
    uint8_t d[6] = { 0 };
    if (!ls_lora_hw_lock_wait()) return ESP_ERR_TIMEOUT;
    esp_err_t err = lr20xx_read(LR20XX_OP_GET_GFSK_PKT_ST, NULL, 0, d, sizeof(d));
    if (err == ESP_OK && !read_stat_ok()) err = ESP_ERR_INVALID_RESPONSE;
    ls_lora_hw_unlock();
    if (err != ESP_OK) return err;
    if (out) {
        /* pkt_len(2), RssiAvg(8:1), RssiSync(8:1), then a byte with
           RssiAvg(0) in bit 2 and RssiSync(0) in bit 0. */
        out->pkt_len = (uint16_t)((d[0] << 8) | d[1]);
        out->rssi_avg_dbm  = -(float)(((unsigned)d[2] << 1) | ((d[4] >> 2) & 1u)) / 2.0f;
        out->rssi_sync_dbm = -(float)(((unsigned)d[3] << 1) | (d[4] & 1u)) / 2.0f;
    }
    return ESP_OK;
}

esp_err_t lr20xx_get_gfsk_rx_stats(lr20xx_gfsk_rx_stats_t *out)
{
    uint8_t d[14] = { 0 };
    if (!ls_lora_hw_lock_wait()) return ESP_ERR_TIMEOUT;
    esp_err_t err = lr20xx_read(LR20XX_OP_GET_GFSK_RX_STATS, NULL, 0, d, sizeof(d));
    if (err == ESP_OK && !read_stat_ok()) err = ESP_ERR_INVALID_RESPONSE;
    ls_lora_hw_unlock();
    if (err != ESP_OK) return err;
    if (out) {
        uint16_t *f[7] = { &out->received, &out->crc_errors, &out->length_errors,
                           &out->preamble_detections, &out->sync_ok, &out->sync_fail,
                           &out->timeouts };
        for (int i = 0; i < 7; i++) *f[i] = (uint16_t)((d[2 * i] << 8) | d[2 * i + 1]);
    }
    return ESP_OK;
}

/* ---- FLRC --------------------------------------------------------------- */

esp_err_t lr20xx_flrc_set_modulation(uint8_t rate_code, uint8_t cr, uint8_t pulse_shape)
{
    if (rate_code > 7 || cr > 3 || (pulse_shape && pulse_shape != 4 && pulse_shape != 5 && pulse_shape != 7))
        return ESP_ERR_INVALID_ARG;
    /* 18.4.1: bitrate_bw, then cr(7:4) with pulse_shape(3:0). */
    const uint8_t a[2] = { rate_code, (uint8_t)((cr << 4) | pulse_shape) };
    return lr20xx_write(LR20XX_OP_SET_FLRC_MOD, a, sizeof(a));
}

esp_err_t lr20xx_flrc_set_packet_fixed(uint8_t preamble_code, uint16_t payload_len)
{
    if (preamble_code > 7 || payload_len > 511) return ESP_ERR_INVALID_ARG;
    /* 18.4.2: preamble_len(5:2) | sync_word_len(1:0) with 2 = four bytes;
       then tx_syncword(7:6) = slot 1, match_sync_word(5:3) = slot 1,
       header_type(2) = 1 fixed length, crc_type(1:0) = 0 none; then the
       payload length, big-endian. */
    const uint8_t a[4] = { (uint8_t)((preamble_code << 2) | 0x02),
                           (uint8_t)((1u << 6) | (1u << 3) | (1u << 2) | 0x00),
                           (uint8_t)(payload_len >> 8), (uint8_t)payload_len };
    return lr20xx_write(LR20XX_OP_SET_FLRC_PKT, a, sizeof(a));
}

esp_err_t lr20xx_flrc_set_syncword(uint8_t slot, uint32_t sync_word)
{
    if (slot < 1 || slot > 3) return ESP_ERR_INVALID_ARG;
    /* 18.4.5: the slot, then the word's bytes MSB first. */
    const uint8_t a[5] = { slot, (uint8_t)(sync_word >> 24), (uint8_t)(sync_word >> 16),
                           (uint8_t)(sync_word >> 8), (uint8_t)sync_word };
    return lr20xx_write(LR20XX_OP_SET_FLRC_SYNC, a, sizeof(a));
}

esp_err_t lr20xx_get_flrc_packet_status(lr20xx_flrc_pkt_status_t *out)
{
    uint8_t d[8] = { 0 };
    if (!ls_lora_hw_lock_wait()) return ESP_ERR_TIMEOUT;
    esp_err_t err = lr20xx_read(LR20XX_OP_GET_FLRC_PKT_ST, NULL, 0, d, sizeof(d));
    if (err == ESP_OK && !read_stat_ok()) err = ESP_ERR_INVALID_RESPONSE;
    ls_lora_hw_unlock();
    if (err != ESP_OK) return err;
    if (out) {
        /* 18.4.4: pkt_len(2), RssiAvg(8:1), RssiSync(8:1), a byte with
           RssiAvg(0) in bit 2, RssiSync(0) in bit 0 and the sync slot in
           7:4, then the frequency offset, 24-bit signed. */
        out->pkt_len = (uint16_t)((d[0] << 8) | d[1]);
        out->rssi_avg_dbm  = -(float)(((unsigned)d[2] << 1) | ((d[4] >> 2) & 1u)) / 2.0f;
        out->rssi_sync_dbm = -(float)(((unsigned)d[3] << 1) | (d[4] & 1u)) / 2.0f;
        int32_t fo = (int32_t)(((uint32_t)d[5] << 16) | ((uint32_t)d[6] << 8) | d[7]);
        if (fo & 0x800000) fo -= 0x1000000;
        out->freq_offset_hz = fo;
    }
    return ESP_OK;
}

esp_err_t lr20xx_write_reg32(uint32_t addr, uint32_t data)
{
    if (addr > 0xFFFFFFu) return ESP_ERR_INVALID_ARG;
    const uint8_t a[7] = { (uint8_t)(addr >> 16), (uint8_t)(addr >> 8), (uint8_t)addr,
                           (uint8_t)(data >> 24), (uint8_t)(data >> 16), (uint8_t)(data >> 8),
                           (uint8_t)data };
    return lr20xx_write(LR20XX_OP_WRITE_REG32, a, sizeof(a));
}

/* The registers and values of RadioLib's LR2021 DC-DC workaround. */
#define REG_DCDC_SWITCHER   0xF20024u
#define REG_DCDC_ADC_CTRL   0xF40200u
#define REG_DCDC_FREQ_LF    0x80004Cu
#define DCDC_FREQ_LF_2M8    2936012u      /* 2.8 MHz x 1.048576 */
#define DCDC_FREQ_LF_4M3    4508876u      /* 4.3 MHz x 1.048576 */

static esp_err_t dcdc_switcher(uint32_t a, uint32_t b)
{
    esp_err_t err = lr20xx_write_reg_mask32(REG_DCDC_SWITCHER, 0x0Fu << 20, a << 20);
    if (err == ESP_OK) err = lr20xx_check_last_ok();
    if (err == ESP_OK) err = lr20xx_write_reg_mask32(REG_DCDC_SWITCHER, 0x0Fu << 16, b << 16);
    if (err == ESP_OK) err = lr20xx_check_last_ok();
    return err;
}

/* Both end by setting the frequency again, as RadioLib's do. */
static esp_err_t dcdc_finish(uint32_t freq_lf)
{
    esp_err_t err = lr20xx_write_reg32(REG_DCDC_FREQ_LF, freq_lf);
    if (err == ESP_OK) err = lr20xx_check_last_ok();
    if (err == ESP_OK && s_rf_hz) err = lr20xx_set_rf_frequency(s_rf_hz);
    if (err == ESP_OK) err = lr20xx_check_last_ok();
    return err;
}

static esp_err_t dcdc_set_locked(void)
{
    uint32_t adc = 0;
    esp_err_t err = lr20xx_read_reg32(REG_DCDC_ADC_CTRL, &adc);
    const uint32_t ana_dec = (adc >> 8) & 7u;
    /* The decimation the modulation chose. On the LF input 1 and 2 take the
       slower switcher settings; the HF input, where only receive-only
       sessions and sweeps go, always takes the plain ones, as RadioLib's
       workaround does above its 1500 MHz cut-off. */
    const bool hf = s_rf_hz >= LR20XX_HF_PATH_MIN_HZ;
    if (err == ESP_OK)
        err = (!hf && (ana_dec == 1 || ana_dec == 2)) ? dcdc_switcher(11, 13) : dcdc_switcher(15, 15);
    if (err == ESP_OK) err = dcdc_finish(ana_dec == 1 ? DCDC_FREQ_LF_4M3 : DCDC_FREQ_LF_2M8);
    return err;
}

/* LDO: no switcher to retime, but the frequency is still sent again after
   the modulation, as the workaround always did before the LDO split. */
static esp_err_t rf_again_locked(void)
{
    if (!s_rf_hz) return ESP_OK;
    esp_err_t err = lr20xx_set_rf_frequency(s_rf_hz);
    if (err == ESP_OK) err = lr20xx_check_last_ok();
    return err;
}

static esp_err_t dcdc_reset_locked(void)
{
    if (!s_dcdc) return rf_again_locked();
    esp_err_t err = dcdc_switcher(15, 15);
    if (err == ESP_OK) err = dcdc_finish(DCDC_FREQ_LF_2M8);
    return err;
}

esp_err_t lr20xx_dcdc_workaround_set(void)
{
    LOCKED_RET(esp_err_t, s_dcdc ? dcdc_set_locked() : rf_again_locked());
}

esp_err_t lr20xx_dcdc_workaround_reset(void)
{
    LOCKED_RET(esp_err_t, dcdc_reset_locked());
}

/* RadioLib's LR2021 LF table, one entry a dB from -9 dBm: PA duty cycle and
   slices for SetPaConfig, and the power byte for SetTxParams. */
static const lr20xx_pa_lf_t PA_LF[] = {
    { 1, 1,  8 }, { 2, 2,  1 }, { 2, 2,  3 }, { 2, 2,  5 }, { 1, 2, 13 }, { 2, 1, 13 },
    { 2, 2, 11 }, { 2, 2, 13 }, { 3, 1, 12 }, { 1, 1, 18 }, { 1, 1, 20 }, { 1, 1, 23 },
    { 1, 1, 27 }, { 1, 1, 33 }, { 1, 2, 26 }, { 1, 2, 31 }, { 1, 3, 27 }, { 1, 1, 37 },
    { 1, 2, 40 }, { 2, 1, 38 }, { 2, 2, 39 }, { 2, 4, 40 }, { 2, 7, 41 }, { 3, 2, 39 },
    { 3, 3, 39 }, { 3, 6, 38 }, { 4, 3, 37 }, { 4, 5, 37 }, { 4, 7, 38 }, { 5, 3, 37 },
    { 5, 6, 37 }, { 6, 7, 35 },
};

lr20xx_pa_lf_t lr20xx_pa_lf_for_dbm(int dbm)
{
    if (dbm < LR20XX_TX_POWER_MIN_DBM) dbm = LR20XX_TX_POWER_MIN_DBM;
    if (dbm > LR20XX_TX_POWER_MAX_DBM) dbm = LR20XX_TX_POWER_MAX_DBM;
    return PA_LF[dbm - LR20XX_TX_POWER_MIN_DBM];
}

static bool tx_hz_ok(uint32_t hz)
{
    if (LS_TX_UNLOCKED_BUILD) return hz >= LR20XX_TX_UNLOCKED_MIN_HZ && hz <= LR20XX_FREQ_MAX_HZ;
    if (LS_TX_UNLOCKED) return hz >= LR20XX_TX_UNLOCKED_MIN_HZ && hz < LR20XX_TX_FREQ_LIMIT_HZ;
    return hz >= LR20XX_TX_FREQ_MIN_HZ && hz < LR20XX_TX_FREQ_LIMIT_HZ;
}

bool lr20xx_tx_allowed(void)
{
    return tx_hz_ok(s_rf_hz);
}

static esp_err_t set_pa_hf_locked(int dbm)
{
    int half_db = dbm * 2;
    if (half_db < LR20XX_TX_HF_POWER_MIN_HALF_DB) half_db = LR20XX_TX_HF_POWER_MIN_HALF_DB;
    if (half_db > LR20XX_TX_HF_POWER_MAX_HALF_DB) half_db = LR20XX_TX_HF_POWER_MAX_HALF_DB;
    const uint8_t sel = 0x01;
    const uint8_t cfg[3] = { 0x80, 0x67, 28 };
    const uint8_t txp[2] = { (uint8_t)(int8_t)half_db, LR20XX_TX_RAMP_48US };
    esp_err_t err = lr20xx_write(LR20XX_OP_SEL_PA, &sel, 1);
    if (err == ESP_OK) err = lr20xx_check_last_ok();
    if (err == ESP_OK) err = lr20xx_write(LR20XX_OP_SET_PA_CONFIG, cfg, sizeof(cfg));
    if (err == ESP_OK) err = lr20xx_check_last_ok();
    if (err == ESP_OK) err = lr20xx_write(LR20XX_OP_SET_TX_PARAMS, txp, sizeof(txp));
    if (err == ESP_OK) err = lr20xx_check_last_ok();
    if (err == ESP_OK) { s_pa_lf = true; s_pa_hf = true; }
    return err;
}

static esp_err_t set_pa_lf_locked(int dbm)
{
    s_pa_lf = false;
    s_pa_hf = false;
    if (!lr20xx_tx_allowed()) return ESP_ERR_NOT_SUPPORTED;
    if (LS_TX_UNLOCKED_BUILD && s_rf_hz >= LR20XX_HF_PATH_MIN_HZ) return set_pa_hf_locked(dbm);
    const lr20xx_pa_lf_t pa = lr20xx_pa_lf_for_dbm(dbm);
    /* SelPa 0 is the LF PA. SetPaConfig: PaSel 0 (LF) in bit 7 with the LF
       mode (0, full single-ended) below it; LF duty cycle and slices; and the
       HF duty cycle at 0x10, RadioLib's "HF PA not used". */
    const uint8_t sel = 0x00;
    const uint8_t cfg[3] = { 0x00, (uint8_t)((pa.duty << 4) | pa.slices), 0x10 };
    const uint8_t txp[2] = { (uint8_t)pa.power, LR20XX_TX_RAMP_48US };
    esp_err_t err = lr20xx_write(LR20XX_OP_SEL_PA, &sel, 1);
    if (err == ESP_OK) err = lr20xx_check_last_ok();
    if (err == ESP_OK) err = lr20xx_write(LR20XX_OP_SET_PA_CONFIG, cfg, sizeof(cfg));
    if (err == ESP_OK) err = lr20xx_check_last_ok();
    if (err == ESP_OK) err = lr20xx_write(LR20XX_OP_SET_TX_PARAMS, txp, sizeof(txp));
    if (err == ESP_OK) err = lr20xx_check_last_ok();
    if (err == ESP_OK) s_pa_lf = true;
    return err;
}

esp_err_t lr20xx_set_pa_lf(int dbm)
{
    LOCKED_RET(esp_err_t, set_pa_lf_locked(dbm));
}

esp_err_t lr20xx_clear_tx_fifo(void)
{
    return lr20xx_write(LR20XX_OP_CLEAR_TX_FIFO, NULL, 0);
}

static esp_err_t write_tx_fifo_locked(const uint8_t *data, size_t len)
{
    uint8_t *pkt = ls_lora_hw_pkt();
    if (!pkt) return ESP_ERR_INVALID_STATE;
    if (!data || len == 0) return ESP_ERR_INVALID_ARG;
    if (len > 255) return ESP_ERR_INVALID_SIZE;
    if (!ls_lora_hw_wait_not_busy(20)) {
        ESP_LOGW(TAG, "busy stuck high before the FIFO write");
        s_fail_run++;
        return ESP_ERR_TIMEOUT;
    }
    pkt[0] = (uint8_t)(LR20XX_OP_WRITE_TX_FIFO >> 8);
    pkt[1] = (uint8_t)LR20XX_OP_WRITE_TX_FIFO;
    memcpy(&pkt[2], data, len);
    return frame(pkt, 2 + len);
}

/* The packet buffer is the one DMA buffer, held from the fill to the frame. */
esp_err_t lr20xx_write_tx_fifo(const uint8_t *data, size_t len)
{
    LOCKED_RET(esp_err_t, write_tx_fifo_locked(data, len));
}

static esp_err_t set_tx_locked(void)
{
    if (!lr20xx_tx_allowed() || !s_pa_lf || s_pa_hf != (s_rf_hz >= LR20XX_HF_PATH_MIN_HZ)) {
        ESP_LOGE(TAG, "transmit refused at %lu Hz%s", (unsigned long)s_rf_hz,
                 LS_TX_UNLOCKED && s_rf_hz < LR20XX_TX_UNLOCKED_MIN_HZ ?
                 ": transmit starts at 104 MHz, lower was not tested" :
                 s_pa_lf ? "" : " (LF PA not programmed)");
        return ESP_ERR_NOT_SUPPORTED;
    }
    const uint8_t a[3] = { 0, 0, 0 };
    esp_err_t err = tx_grid_tune_locked(NULL);
    if (err == ESP_OK) err = lr20xx_write(LR20XX_OP_SET_TX, a, sizeof(a));
    return err;
}

esp_err_t lr20xx_set_tx(void)
{
    LOCKED_RET(esp_err_t, set_tx_locked());
}

/* ------------------------------------------------- Mode S session -------- */

/* Defined with the packet paths' state below. After a sequence the part refused:
   whether to run it again, once after a pause and once behind a reset of the
   part. `n` counts the goes so far. */
static bool retry_gate(unsigned n, esp_err_t err, const char *what);
/* A part that has stopped taking commands is reset before a poll uses it. */
static void heal(void);

#define MODES_FRAME   LR20XX_MODES_FRAME_BYTES
#define MODES_QMAX    9                     /* whole Mode S frames in the 256-byte FIFO */
#define MODES_STALE_POLLS 3

LORA_TABLE static struct {
    bool     active;
    /* The OOK session rather than Mode S: the same machinery, its numbers
       from lr20xx_ook_rx_begin rather than the Mode S constants. */
    bool     generic;
    uint32_t freq_hz;
    int      gain;
    uint32_t bitrate;
    uint16_t pattern;
    uint8_t  pattern_bits, repeats;
    uint16_t frame;                         /* bytes a frame                     */
    uint8_t  q[MODES_QMAX * MODES_FRAME];   /* frames read, not yet handed out   */
    uint8_t  q_n, q_pos;
    float    q_rssi;                        /* level of the last frame in q      */
    uint16_t leftover;                      /* FIFO bytes beyond whole frames    */
    uint8_t  stale;
    uint8_t  recal_tries;                   /* front-end recalibrations done this session */
    uint16_t err_named;
    uint16_t refused_named[4];
    uint8_t  refused_named_n;
    uint32_t refused_seen;
    /* A GetStatus that is not the session's own (the console's) cleared the
       reset source this poll would have seen. It saw it instead, and says so. */
    bool     reset_seen;
    /* What the console may change while the session runs. begin() sets the
       defaults; configure_session() programs whatever is here, so a chip reset
       is recovered with the same tuning. */
    int      boost;
    uint32_t bw_hz;
    uint8_t  bw_index;
    bool     thresh_set;
    int      thresh_level;
    lr20xx_modes_stats_t stats;
} ms;

bool lr20xx_modes_active(void) { return ms.active; }

void lr20xx_modes_stats(lr20xx_modes_stats_t *out)
{
    if (out) *out = ms.stats;
}

/* The antenna switch, on RF1 unless the user has chosen MMCX1. */
static void select_antenna(void)
{
#if defined(LS_BOARD_XL_RF_SW_VCTL) && defined(LS_BOARD_LR20XX_RF1_VCTL_LEVEL)
    if (ls_board_hw_antenna_is_external()) {
        ESP_LOGI(TAG, "antenna: MMCX1 selected in settings, RF1 not forced");
        return;
    }
    const esp_err_t err = ls_xl9535_out(LS_BOARD_XL_RF_SW_VCTL, LS_BOARD_LR20XX_RF1_VCTL_LEVEL);
    if (err != ESP_OK) ESP_LOGW(TAG, "antenna switch write failed: %s", esp_err_to_name(err));
#endif
}

static esp_err_t step_ok(esp_err_t err, const char *what)
{
    if (err == ESP_OK) err = lr20xx_check_last_ok();
    if (err != ESP_OK) ESP_LOGE(TAG, "modes: %s failed: %s", what, esp_err_to_name(err));
    return err;
}

static esp_err_t check_mode(unsigned want)
{
    lr20xx_status_t st;
    esp_err_t err = lr20xx_get_status(&st);
    if (err != ESP_OK) return err;
    if (!lr20xx_stat_plausible(st.stat) || LR20XX_STAT_CMD(st.stat) != LR20XX_CMD_OK ||
        LR20XX_STAT_MODE(st.stat) != want) {
        ESP_LOGE(TAG, "modes: expected chip mode %u, stat 0x%04X", want, (unsigned)st.stat);
        return ESP_ERR_INVALID_RESPONSE;
    }
    return ESP_OK;
}

typedef struct {
    unsigned mode, offset;
    bool last_kept, copied;
    uint32_t inspected, mismatch, reject, faults, command_us, poll_us, polls;
} air_stats_t;
static air_stats_t air_rx;
static unsigned air_request;
static esp_err_t air_start_locked(void);
static esp_err_t air_restore_locked(bool rx);
static unsigned air_filter_locked(unsigned n);

static esp_err_t arm_rx(void)
{
    air_rx.offset=0;
    ms.q_n = ms.q_pos = 0;
    ms.leftover = 0;
    ms.stale = 0;
    esp_err_t err = step_ok(lr20xx_clear_rx_fifo(), "ClearRxFifo");
    if (err == ESP_OK) err = step_ok(lr20xx_clear_irq(LR20XX_IRQ_ALL), "ClearIrq");
    if (err == ESP_OK) err = lr20xx_set_rx(0xFFFFFFu);
    if (err == ESP_OK) err = check_mode(LR20XX_MODE_RX);
    (void)lr20xx_refused_op(&ms.refused_seen);
    return err;
}

/* The detection threshold override, when there is one. It follows
   SetOokModulationParams, which is where the chip derives its own from the
   bandwidth (22.1.2), so it is applied after every one. No frame otherwise. */
static esp_err_t apply_threshold(void)
{
    if (!ms.thresh_set) return ESP_OK;
    const uint32_t raw = (uint32_t)(ms.thresh_level + LR20XX_OOK_DET_THRESHOLD_BIAS);
    return step_ok(lr20xx_write_reg_mask32(LR20XX_REG_OOK_DET_THRESHOLD, LR20XX_OOK_DET_THRESHOLD_MASK,
                                           raw << 20),
                   "OOK detection threshold");
}

/* Everything from standby to receive. */
static esp_err_t configure_session_once(uint32_t freq_hz, int gain)
{
    esp_err_t err = lr20xx_initialize();
    if (err != ESP_OK) return err;
    select_antenna();
    err = lr20xx_configure_dios();
    if (err == ESP_OK) err = step_ok(lr20xx_set_packet_type_ook(), "SetPacketType");
    if (err == ESP_OK) err = lr20xx_tune_rx(freq_hz, ms.boost);
    if (err == ESP_OK)
        err = step_ok(lr20xx_ook_set_modulation(ms.bitrate, 0, ms.bw_index, 0),
                      "SetOokModulationParams");
    if (err == ESP_OK) err = apply_threshold();
    if (err == ESP_OK)
        err = step_ok(lr20xx_ook_set_packet_fixed(16, ms.frame, 0), "SetOokPacketParams");
    if (err == ESP_OK) err = step_ok(lr20xx_ook_set_sync_none(), "SetOokSyncword");
    if (err == ESP_OK)
        err = step_ok(lr20xx_ook_set_detector(ms.pattern, ms.pattern_bits, ms.repeats),
                      "SetOokDetector");
    if (err == ESP_OK) err = step_ok(lr20xx_set_agc_gain((uint8_t)gain), "SetAgcGainManual");
    if (err == ESP_OK) err = arm_rx();
    return err;
}

static esp_err_t configure_session(uint32_t freq_hz, int gain)
{
    esp_err_t err;
    unsigned n = 0;
    do err = configure_session_once(freq_hz, gain); while (retry_gate(n++, err, "Mode S setup"));
    if (err == ESP_OK) s_reset_seen = false;      /* all of it was just programmed */
    return err;
}

esp_err_t lr20xx_modes_begin(uint32_t freq_hz, int gain_step)
{
    if (!s_bound) return ESP_ERR_INVALID_STATE;
    if (ms.active) return ESP_ERR_INVALID_STATE;
    if (freq_hz < LR20XX_MODES_FREQ_MIN_HZ || freq_hz > LR20XX_MODES_FREQ_MAX_HZ ||
        gain_step < 0 || gain_step > LR20XX_MODES_GAIN_MAX)
        return ESP_ERR_INVALID_ARG;
    if (!ls_lora_hw_pkt()) return ESP_ERR_INVALID_STATE;

    memset(&ms, 0, sizeof(ms));
    ms.freq_hz = freq_hz;
    ms.gain = gain_step;
    ms.boost = LR20XX_MODES_RX_BOOST;
    ms.bitrate = LR20XX_MODES_BITRATE_BPS;
    ms.pattern = LR20XX_MODES_PATTERN;
    ms.pattern_bits = LR20XX_MODES_PATTERN_BITS;
    ms.frame = MODES_FRAME;
    {
        const lr20xx_rx_bw_t bw = lr20xx_wide_rx_bw(LR20XX_MODES_RX_BW_HZ);
        ms.bw_hz = bw.hz;
        ms.bw_index = bw.index;
    }
    esp_err_t err = configure_session(freq_hz, gain_step);
    if (err != ESP_OK) {
        (void)lr20xx_set_standby(false);      /* leave it quiet */
        return err;
    }
    ms.active = true;
    ESP_LOGI(TAG, "Mode S session: %lu Hz, gain step %d", (unsigned long)freq_hz, gain_step);
    return ESP_OK;
}

esp_err_t lr20xx_ook_rx_begin(const lr20xx_ook_rx_cfg_t *cfg)
{
    if (!s_bound) return ESP_ERR_INVALID_STATE;
    if (ms.active) return ESP_ERR_INVALID_STATE;
    if (!cfg || cfg->freq_hz < LR20XX_FREQ_MIN_HZ || cfg->freq_hz > LR20XX_OOK_RX_MAX_HZ ||
        cfg->bitrate_bps < LR20XX_OOK_BITRATE_MIN || cfg->bitrate_bps > LR20XX_FSK_BITRATE_MAX ||
        !cfg->rx_bw_hz || cfg->rx_bw_hz > lr20xx_fsk_rx_bw_table[lr20xx_fsk_rx_bw_table_n - 1].hz ||
        cfg->pattern_bits < 1 || cfg->pattern_bits > 16 || cfg->repeats > 31 ||
        cfg->frame_bytes < 1 || cfg->frame_bytes > LR20XX_OOK_FRAME_MAX ||
        cfg->gain_step < 0 || cfg->gain_step > LR20XX_MODES_GAIN_MAX ||
        cfg->boost < -1 || cfg->boost > 7)
        return ESP_ERR_INVALID_ARG;
    if (!ls_lora_hw_pkt()) return ESP_ERR_INVALID_STATE;

    memset(&ms, 0, sizeof(ms));
    ms.generic = true;
    ms.freq_hz = cfg->freq_hz;
    ms.gain = cfg->gain_step;
    ms.boost = cfg->boost >= 0 ? cfg->boost
                               : (lr20xx_path_for_hz(cfg->freq_hz) == LR20XX_PATH_HF ? 4 : 0);
    ms.bitrate = cfg->bitrate_bps;
    ms.pattern = cfg->pattern;
    ms.pattern_bits = cfg->pattern_bits;
    ms.repeats = cfg->repeats;
    ms.frame = cfg->frame_bytes;
    {
        const lr20xx_rx_bw_t bw = lr20xx_fsk_rx_bw(cfg->rx_bw_hz);
        ms.bw_hz = bw.hz;
        ms.bw_index = bw.index;
    }
    esp_err_t err = configure_session(ms.freq_hz, ms.gain);
    if (err != ESP_OK) {
        (void)lr20xx_set_standby(false);      /* leave it quiet */
        ms.generic = false;
        return err;
    }
    ms.active = true;
    ESP_LOGI(TAG, "OOK session: %lu Hz, %lu bps, filter %lu Hz, %u-byte frames",
             (unsigned long)ms.freq_hz, (unsigned long)ms.bitrate, (unsigned long)ms.bw_hz,
             (unsigned)ms.frame);
    return ESP_OK;
}

bool lr20xx_ook_rx_active(void) { return ms.active && ms.generic; }

esp_err_t lr20xx_modes_set_gain(int gain_step)
{
    if (gain_step < 0 || gain_step > LR20XX_MODES_GAIN_MAX) return ESP_ERR_INVALID_ARG;
    if (!ms.active) return ESP_ERR_INVALID_STATE;
    if (gain_step == ms.gain) return ESP_OK;
    /* The step is written in standby, where RadioLib's ADS-B setup writes it,
       and Rx is armed again. */
    esp_err_t err = step_ok(lr20xx_set_standby(false), "SetStandby");
    if (err == ESP_OK) err = step_ok(lr20xx_set_agc_gain((uint8_t)gain_step), "SetAgcGainManual");
    if (err == ESP_OK) err = arm_rx();
    if (err == ESP_OK) ms.gain = gain_step;
    return err;
}

/* The same shape for every knob: standby, the one command, Rx again. Standby
   first because the part refuses these in Rx (5.1.1, 8.1.1) and because the
   pump's poll must never find it half-programmed; the SPI lock the dispatcher
   holds keeps the pump out for the whole of it. */
static esp_err_t retune_enter(void)
{
    if (!ms.active) return ESP_ERR_INVALID_STATE;
    return step_ok(lr20xx_set_standby(false), "SetStandby");
}

esp_err_t lr20xx_modes_set_boost(int boost)
{
    if (boost < 0 || boost > 7) return ESP_ERR_INVALID_ARG;
    if (!ms.active) return ESP_ERR_INVALID_STATE;
    if (boost == ms.boost) return ESP_OK;
    esp_err_t err = retune_enter();
    if (err == ESP_OK)
        err = step_ok(lr20xx_set_rx_path(lr20xx_path_for_hz(ms.freq_hz), (uint8_t)boost), "SetRxPath");
    if (err == ESP_OK) { ms.boost = boost; err = arm_rx(); }
    return err;
}

esp_err_t lr20xx_modes_set_rx_bw(uint32_t hz, uint32_t *chosen_hz)
{
    if (!ms.active) return ESP_ERR_INVALID_STATE;
    const lr20xx_rx_bw_t bw = lr20xx_ook_rx_bw_nearest(hz);
    if (chosen_hz) *chosen_hz = bw.hz;
    if (bw.index == ms.bw_index) return ESP_OK;
    esp_err_t err = retune_enter();
    if (err == ESP_OK)
        err = step_ok(lr20xx_ook_set_modulation(ms.bitrate, 0, bw.index, 0),
                      "SetOokModulationParams");
    if (err == ESP_OK) { ms.bw_hz = bw.hz; ms.bw_index = bw.index; err = apply_threshold(); }
    if (err == ESP_OK) err = arm_rx();
    return err;
}

esp_err_t lr20xx_modes_set_threshold(int level_db)
{
    if (level_db < LR20XX_OOK_DET_LEVEL_MIN || level_db > LR20XX_OOK_DET_LEVEL_MAX)
        return ESP_ERR_INVALID_ARG;
    if (!ms.active) return ESP_ERR_INVALID_STATE;
    if (ms.thresh_set && ms.thresh_level == level_db) return ESP_OK;
    esp_err_t err = retune_enter();
    if (err == ESP_OK) {
        ms.thresh_set = true;
        ms.thresh_level = level_db;
        err = apply_threshold();
    }
    if (err == ESP_OK) err = arm_rx();
    return err;
}

esp_err_t lr20xx_modes_clear_threshold(void)
{
    if (!ms.active) return ESP_ERR_INVALID_STATE;
    if (!ms.thresh_set) return ESP_OK;
    ms.thresh_set = false;
    esp_err_t err = retune_enter();
    if (err == ESP_OK)
        err = step_ok(lr20xx_ook_set_modulation(ms.bitrate, 0, ms.bw_index, 0),
                      "SetOokModulationParams");
    if (err == ESP_OK) err = arm_rx();
    return err;
}

esp_err_t lr20xx_modes_tuning(lr20xx_modes_tuning_t *out)
{
    if (!ms.active) return ESP_ERR_INVALID_STATE;
    if (out) {
        out->gain_step = ms.gain;
        out->boost = ms.boost;
        out->rx_bw_hz = ms.bw_hz;
        out->thresh_override = ms.thresh_set;
        out->thresh_level = ms.thresh_level;
    }
    return ESP_OK;
}

esp_err_t lr20xx_modes_read_threshold(int *raw)
{
    if (!ms.active) return ESP_ERR_INVALID_STATE;
    uint32_t v = 0;
    const esp_err_t err = lr20xx_read_reg32(LR20XX_REG_OOK_DET_THRESHOLD, &v);
    if (err == ESP_OK && raw) *raw = (int)((v & LR20XX_OOK_DET_THRESHOLD_MASK) >> 20);
    return err;
}

esp_err_t lr20xx_modes_end(void)
{
    if (!ms.active) return ESP_OK;
    esp_err_t first = step_ok(lr20xx_set_standby(false), "SetStandby");
    esp_err_t e = lr20xx_clear_irq(LR20XX_IRQ_ALL);
    if (first == ESP_OK) first = e;
    e = lr20xx_clear_rx_fifo();
    if (first == ESP_OK) first = e;
    ms.active = false;
    ms.generic = false;
    ms.q_n = ms.q_pos = 0;
    return first;
}

static int deliver(uint8_t *buf, float *rssi_dbm)
{
    memcpy(buf, &ms.q[(size_t)ms.q_pos * ms.frame], ms.frame);
    ms.q_pos++;
    if (rssi_dbm) *rssi_dbm = (ms.q_pos == ms.q_n) ? ms.q_rssi : NAN;
    if (ms.q_pos == ms.q_n) ms.q_n = ms.q_pos = 0;
    ms.stats.frames++;
    return ms.frame;
}

static esp_err_t discard_rx_fifo(void)
{
    static uint8_t scratch[64];
    uint16_t level = 0;
    esp_err_t err = lr20xx_get_rx_fifo_level(&level);
    while (err == ESP_OK && level) {
        const uint16_t part = level > sizeof(scratch) ? (uint16_t)sizeof(scratch) : level;
        err = lr20xx_read_rx_fifo(scratch, part);
        level = (uint16_t)(level - part);
    }
    return err;
}

static esp_err_t restart_rx_empty(void)
{
    air_rx.offset=0;
    esp_err_t err = step_ok(lr20xx_set_standby(true), "SetStandby");
    if (err == ESP_OK) err = step_ok(lr20xx_clear_rx_fifo(), "ClearRxFifo");
    if (err == ESP_OK) err = lr20xx_set_rx(0xFFFFFFu);
    if (err == ESP_OK) err = check_mode(LR20XX_MODE_RX);
    (void)lr20xx_refused_op(&ms.refused_seen);
    return err;
}

/* Read what the FIFO holds. `rxdone` says a packet finished; without it this
   is only a look at bytes left over from before. */
static esp_err_t drain_fifo(bool rxdone)
{
    uint16_t level = 0;
    esp_err_t err = lr20xx_get_rx_fifo_level(&level);
    if (err != ESP_OK) return err;

    const unsigned whole = level / ms.frame;
    if (whole == 0) {
        if (!rxdone && level && level == ms.leftover) {
            /* The same few bytes with nothing arriving: half a packet from
               before an overflow. They shift every frame after them. */
            if (++ms.stale >= MODES_STALE_POLLS) {
                ms.stats.overflows++;
                ms.leftover = 0;
                ms.stale = 0;
                return restart_rx_empty();
            }
        } else {
            ms.stale = 0;
        }
        ms.leftover = level;
        return ESP_OK;
    }

    const unsigned qmax = (unsigned)sizeof(ms.q) / ms.frame;
    unsigned n = whole > qmax ? qmax : whole;
    const bool filtering = !ms.generic && air_rx.mode && !air_rx.faults;
    unsigned kept=n;
    if (filtering) {
        kept=air_filter_locked(n);
        if (kept>n) return ESP_FAIL;
    } else {
        err = lr20xx_read_rx_fifo(ms.q, (size_t)n * ms.frame);
        if (err != ESP_OK) return err;
    }
    ms.q_n = (uint8_t)kept;
    ms.q_pos = 0;
    ms.leftover = (uint16_t)(level - n * ms.frame);
    ms.stale = 0;

    /* A full FIFO has lost its tail, so what is left cannot be trusted to be
       aligned to a frame. */
    lr20xx_ook_pkt_status_t ps;
    ms.q_rssi = NAN;
    if ((!filtering || air_rx.last_kept) && lr20xx_get_ook_packet_status(&ps) == ESP_OK) ms.q_rssi = ps.rssi_high_dbm;

    if (level >= 256) {
        ms.stats.overflows++;
        ms.leftover = 0;
        err = restart_rx_empty();
        if (err != ESP_OK) return err;
    }
    return ESP_OK;
}

#define LR20XX_ERR_RXFREQ_NO_FE_CAL 0x0200u

static const char *const ERR_NAMES[] = {
    "HF_XOSC", "LF_XOSC", "PLL_LOCK", "LF_RC_CAL", "HF_RC_CAL", "PLL_CAL", "AAF_CAL",
    "IMG_CAL", "CHIP_BUSY", "RXFREQ_NO_FE_CAL",
};

/* The GetErrors bits by name, for the log. */
static void err_names(uint16_t errors, char *out, size_t n)
{
    size_t o = 0;
    out[0] = 0;
    for (unsigned i = 0; i < sizeof(ERR_NAMES) / sizeof(ERR_NAMES[0]) && o + 1 < n; i++)
        if (errors & (1u << i))
            o += (size_t)snprintf(out + o, n - o, "%s%s", o ? "|" : "", ERR_NAMES[i]);
}

/* Reads and clears the chip's error word; returns it (0 when none or unread). */
static uint16_t note_chip_errors(void)
{
    uint16_t errors = 0;
    if (lr20xx_get_errors(&errors) != ESP_OK || errors == 0) return 0;
    ms.stats.chip_errors++;
    const uint16_t fresh = (uint16_t)(errors & ~ms.err_named);
    if (fresh) {
        ms.err_named |= fresh;
        char names[64];
        err_names(fresh, names, sizeof(names));
        ESP_LOGW(TAG, "modes: chip errors 0x%04X %s (each named once a session, 'lora status' counts them)",
                 (unsigned)errors, names);
    }
    (void)lr20xx_clear_errors();
    return errors;
}

static const char *op_name(uint16_t op)
{
    switch (op) {
    case LR20XX_OP_READ_RX_FIFO:     return "ReadRxFifo";
    case LR20XX_OP_GET_STATUS:       return "GetStatus";
    case LR20XX_OP_GET_ERRORS:       return "GetErrors";
    case LR20XX_OP_CLEAR_ERRORS:     return "ClearErrors";
    case LR20XX_OP_CLEAR_IRQ:        return "ClearIrq";
    case LR20XX_OP_GET_RX_FIFO_LVL:  return "GetRxFifoLevel";
    case LR20XX_OP_CLEAR_RX_FIFO:    return "ClearRxFifo";
    case LR20XX_OP_SET_STANDBY:      return "SetStandby";
    case LR20XX_OP_SET_RX:           return "SetRx";
    case LR20XX_OP_GET_OOK_PKT_STAT: return "GetOokPacketStatus";
    default:                         return "";
    }
}

static void note_refused_command(void)
{
    ms.stats.cmd_errors++;
    uint32_t n = 0;
    const uint16_t op = lr20xx_refused_op(&n);
    const bool seen = n != ms.refused_seen;
    ms.refused_seen = n;
    if (seen) ms.stats.refused_op = op;
    const uint16_t key = seen ? op : 0;
    for (unsigned i = 0; i < ms.refused_named_n; i++)
        if (ms.refused_named[i] == key) return;
    if (ms.refused_named_n >= sizeof(ms.refused_named) / sizeof(ms.refused_named[0])) return;
    ms.refused_named[ms.refused_named_n++] = key;
    if (seen)
        ESP_LOGI(TAG, "modes: the part refused 0x%04X %s; receiving goes on, 'lora status' counts refusals",
                 (unsigned)op, op_name(op));
    else
        ESP_LOGI(TAG, "modes: CmdError raised with no refused command in Stat; receiving goes on");
}

/* The part had no front-end calibration for the Rx frequency (bit 9). Standby,
   CalibFE and the frequency again, Rx armed from an empty FIFO. The second
   try calibrates the cell and both its neighbours in the one command. */
static esp_err_t recalibrate_front_end(unsigned attempt)
{
    esp_err_t err = step_ok(lr20xx_set_standby(false), "SetStandby");
    if (err != ESP_OK) return err;
    if (attempt < 2) {
        err = lr20xx_tune_rx(ms.freq_hz, ms.boost);
    } else {
        const lr20xx_rx_path_t path = lr20xx_path_for_hz(ms.freq_hz);
        const uint16_t w = lr20xx_calib_fe_word(ms.freq_hz, path);
        const uint16_t words[3] = { w, (uint16_t)(w + 1), (uint16_t)(w > 1 ? w - 1 : w) };
        err = lr20xx_calib_fe(words);
        /* BUSY covers all three calibrations. Give them three command
           budgets before the normal GetStatus check. */
        if (err == ESP_OK && !ls_lora_hw_wait_not_busy(60)) err = ESP_ERR_TIMEOUT;
        err = step_ok(err, "CalibFE");
        if (err == ESP_OK) err = step_ok(lr20xx_set_rf_frequency(ms.freq_hz), "SetRfFrequency");
        if (err == ESP_OK) err = step_ok(lr20xx_set_rx_path(path, (uint8_t)ms.boost), "SetRxPath");
    }
    if (err == ESP_OK) err = arm_rx();
    return err;
}

/* At most this many recalibrations in a session; after that the error is only
   counted, so a part that keeps raising it costs neither time nor log. */
#define RECAL_MAX 2

/* Rx armed again after the part was seen out of it. It is asked once more
   first: the part comes back to Rx by itself after some packets, and SetRx and
   ClearRxFifo are refused in Rx, which an arm taken from the earlier reading
   did every time at a high capture rate. */
static esp_err_t rearm_rx(void)
{
    lr20xx_status_t st;
    if (lr20xx_get_status(&st) == ESP_OK && lr20xx_stat_plausible(st.stat) &&
        LR20XX_STAT_MODE(st.stat) == LR20XX_MODE_RX && LR20XX_STAT_RESET_SRC(st.stat) == 0)
        return ESP_OK;
    return arm_rx();
}

int lr20xx_modes_poll(uint8_t *buf, size_t size, float *rssi_dbm)
{
    if (!ms.active || !buf || size < ms.frame) return -1;
    if (ms.q_pos < ms.q_n) return deliver(buf, rssi_dbm);
    heal();

    lr20xx_status_t st;
    if (lr20xx_get_status(&st) != ESP_OK || !lr20xx_stat_plausible(st.stat)) {
        ms.stats.bus_errors++;
        return -2;
    }
    ms.stats.polls++;
    const unsigned mode = LR20XX_STAT_MODE(st.stat);

    /* A reset source in Stat means the part restarted under us (GetStatus
       cleared it when the session began). Everything it knew is gone. */
    if (take_reset(st.stat) || ms.reset_seen) {
        ms.reset_seen = false;
        ms.stats.resets++;
        ESP_LOGW(TAG, "modes: chip reset (stat 0x%04X), reprogramming", (unsigned)st.stat);
        if (configure_session(ms.freq_hz, ms.gain) != ESP_OK) {
            ms.stats.bus_errors++;
            return -2;
        }
        return 0;
    }

    const uint32_t irq = st.irq;
    const bool rxdone = (irq & LR20XX_IRQ_RX_DONE) != 0;
    if (irq & LR20XX_IRQ_CMD_ERROR) note_refused_command();
    if (irq & (LR20XX_IRQ_ERROR | LR20XX_IRQ_CMD_ERROR)) {
        const bool spent = ms.recal_tries > RECAL_MAX;      /* gave up, and said so */
        const uint16_t e = note_chip_errors();
        if (e & LR20XX_ERR_RXFREQ_NO_FE_CAL) {
            if (ms.recal_tries < RECAL_MAX) {
                ms.stats.rearms++;
                if (recalibrate_front_end(++ms.recal_tries) != ESP_OK) {
                    ms.stats.bus_errors++;
                    return -2;
                }
                return 0;
            }
            if (!spent) {
                ms.recal_tries = RECAL_MAX + 1;
                ESP_LOGW(TAG, "modes: no front-end calibration at %lu Hz after %d tries, receiving anyway",
                         (unsigned long)ms.freq_hz, RECAL_MAX);
            }
        }
    }
    /* Cleared before the FIFO is read, so a packet that finishes while it is
       read raises RxDone again rather than being lost with this one. */
    if (irq & MODES_IRQ_MASK) {
        if (lr20xx_clear_irq(irq & MODES_IRQ_MASK) != ESP_OK) {
            ms.stats.bus_errors++;
            return -2;
        }
    }

    if (rxdone || ms.leftover) {
        if (drain_fifo(rxdone) != ESP_OK) {
            /* RxDone is already cleared; marking the FIFO as not known to be
               empty makes the next poll look again instead of leaving the
               frame that raised it behind. */
            if (!ms.leftover) ms.leftover = 1;
            ms.stats.bus_errors++;
            return -2;
        }
    }

    /* A timeout, an error or a command the part refused can leave it out of
       Rx. Rx is armed again, from an empty FIFO, unless a frame is waiting. */
    if (mode != LR20XX_MODE_RX && ms.q_pos >= ms.q_n) {
        ms.stats.rearms++;
        if (rearm_rx() != ESP_OK) {
            ms.stats.bus_errors++;
            return -2;
        }
        return 0;
    }

    if (ms.q_pos < ms.q_n) return deliver(buf, rssi_dbm);
    return 0;
}

/* ---------------------------------------------------- ls_lora backend ---- */

static esp_err_t nsup(void) { return ESP_ERR_NOT_SUPPORTED; }

static uint32_t lr_caps(void)
{
    /* Implemented: LoRa packets and FSK sessions (both transmitting on the LF
       path only), instantaneous RSSI, and the receive-only Mode S session.
       The two silicon bits are facts about the part (3 MHz OOK/FSK filter; the
       HF input is LR2021/LR2022 only), not a promise of more than the
       receive-only sweep and FSK listener there that LS_LORA_CAP_RX_WIDE
       names. */
    uint32_t c = LS_LORA_CAP_LORA | LS_LORA_CAP_FSK | LS_LORA_CAP_RSSI_INST |
                 LS_LORA_CAP_WIDE_RX_BW | LS_LORA_CAP_MODES_RX | LS_LORA_CAP_RX_WIDE |
                 LS_LORA_CAP_FSK_STREAM | LS_LORA_CAP_FSK_DETECT;
    if (s_info.lr2021 && s_info.fw_major == 1 && s_info.fw_minor == 24) c |= LS_LORA_CAP_CHIP_PROGRAMS;
    if (s_info.lr2021) c |= LS_LORA_CAP_BAND_1G5_2G5 | LS_LORA_CAP_RX_EXT | LS_LORA_CAP_FLRC;
    return c;
}

static const char *lr_name(void)
{
    return s_info.lr2021 ? "LR2021" : "LR2012/LR2022";
}

static esp_err_t lr_status(uint8_t *out)
{
    lr20xx_status_t st;
    esp_err_t err = lr20xx_get_status(&st);
    if (err == ESP_OK && out) *out = (uint8_t)st.stat;
    return err;
}

static esp_err_t lr_read_reg(uint16_t a, uint8_t *b, size_t l)
{ (void)a; (void)b; (void)l; return nsup(); }

/* ------------------------------------- LoRa packets, FSK, the sweep ----- */

/* What the packet paths read on the IRQ word: the Mode S set, TxDone, and the
   LoRa header error. The same mask goes on the IRQ DIO. */
#define PKT_IRQ_MASK (MODES_IRQ_MASK | LR20XX_IRQ_TX_DONE | LR20XX_IRQ_LORA_HDR_ERROR)

/* The one transmit in a thousand that never raises TxDone must not wedge the
   sender for good. The longest legal frame here is well under 5 s. */
#define TX_TIMEOUT_MS        8000
/* How long one ls_lora_scan_pass may run before it hands back. */
#define SCAN_PASS_BUDGET_US  20000
/* RadioLib's front-end calibration policy: once the part has moved 20 MHz
   from where CalibFE last ran, it runs again. A retune across a 4 MHz cell
   inside that keeps the old calibration, and costs nothing measurable:
   `lora lrprobe ... cal=` on this board's LR2021 (2.21 tree), tone level
   within 0.5 dB with CalibFE in the tone's own cell, the next cell (10 kHz
   away) or 16 to 68 MHz away, at 320, 448 and 928 MHz (the TCXO's and P4
   crystal's harmonics) and off air at 800 MHz, gain fixed, no error bits. */
#define CALIB_FE_STEP_HZ     20000000u

/* The packet paths' state. PSRAM: no DMA reaches it, and internal RAM is the
   one thing this board is short of. */
static EXT_RAM_BSS_ATTR struct {
    ls_lora_cfg_t cfg;            /* as configured, bandwidth as set        */
    uint8_t  bw_code;
    bool     cfg_valid;
    /* The part holds cfg. A Mode S session, an FSK session, a sweep or a chip
       reset clears it, and the next receive or send programs the part again
       in full: packet type, modulation, everything. */
    bool     programmed;
    bool     rx_mode;
    /* A receive that could not be armed, tried again by every poll, as the
       SX126x backend does. */
    bool     rearm;
    bool     tx_busy;
    int64_t  tx_deadline;
    uint32_t cal_hz;              /* where CalibFE last ran                 */
    /* Whether LoRa was receiving when an FSK session, a sweep or a Mode S
       session took the part; only one of them can hold it at a time. */
    bool     restore_rx;

    bool     fsk_active;
    /* The session as it was asked for, and whether the part has lost it (a
       restart, or a reset the driver did): the next poll programs it again. */
    ls_fsk_cfg_t fsk_cfg;
    bool     fsk_stale;
    /* The receive that could not be armed is tried again after this, not by
       every poll: a part refusing commands was sent a dozen of them every 20 ms. */
    int64_t  rearm_after_us;
    uint32_t fsk_freq_hz;
    uint8_t  fsk_bytes;
    bool     fsk_rssi_at_sync;
    uint16_t fsk_pre_bits;
    uint8_t  fsk_sync_bits;
    uint8_t  fsk_detect_bits;
    int8_t   fsk_power;
    /* A stream session: the bytes taken from the packet now arriving, and
       whether the next ones read do not follow the last (a new packet, or
       bytes lost to a full buffer). */
    bool     fsk_stream;
    bool     fsk_stream_prefix, fsk_stream_trigger;
    bool     fsk_stream_fresh;
    uint16_t fsk_stream_taken;

    bool     scanning;
    uint32_t scan_min_hz, scan_max_hz;
    ls_lora_scan_plan_t scan_plan;
    int      scan_plan_n, scan_look, scan_bin;
    ls_lora_scan_prof_t prof;
} lr;

static esp_err_t lr_fsk_end(void);
static esp_err_t lr_scan_end(void);
static uint32_t  lr_airtime_ms(int len);

/* ---- a part that stops taking commands --------------------------------- */

/* The same command sequence is refused by a part that is not ready (just reset,
   or still calibrating), and by one that has wedged and refuses everything
   until it is reset. The first is cured by waiting, the second only by a reset
   through NRESET, so a refused sequence is run again after a pause, and a
   second time behind a reset. Only refusals and timeouts qualify: a bad
   argument is the caller's. */
static bool recoverable(esp_err_t err)
{
    return err == ESP_ERR_INVALID_RESPONSE || err == ESP_ERR_TIMEOUT;
}

/* A reset is not repeated sooner than this, and after one that did not bring
   the part back, later: a dead part must not stall every poll on the lock. */
#define RECOVER_GAP_MIN_US   1000000
#define RECOVER_GAP_MAX_US  32000000
static int64_t s_recover_at_us, s_recover_gap_us = RECOVER_GAP_MIN_US;
static bool    s_recovered;

/* NRESET, the wait, and the identification again. The part then holds nothing
   it was told, and whoever owns it is told so. The lock is held. */
static esp_err_t recover_locked(const char *why)
{
    const int64_t now = esp_timer_get_time();
    if (s_recovered && now - s_recover_at_us < s_recover_gap_us) return ESP_ERR_INVALID_STATE;
    s_recovered = true;
    s_recover_at_us = now;
    /* Never at the I/Q clock: on a bus that fails there (issue 34, keyboard
       on the T-Display header) the identification after the reset read
       zeros, the part was called gone and every retry waited longer. The
       session that held the bus finds out from its next command. */
    if (ls_lora_hw_capture_active()) (void)ls_lora_hw_capture_fast(false);
    if (!strcmp(why, "IQ stream finished") || !strncmp(why, "chip ", 5))
        ESP_LOGD(TAG, "%s: resetting the part (last stat 0x%04X)", why, (unsigned)s_stat);
    else
        ESP_LOGW(TAG, "%s: resetting the part (last stat 0x%04X)", why, (unsigned)s_stat);

    esp_err_t err = ls_lora_hw_reset();
    s_cop_loaded = false;
    lr20xx_info_t info;
    for (int i = 0; err == ESP_OK && i < 5; i++) {
        err = probe_locked(&info);
        if (err != ESP_OK) vTaskDelay(pdMS_TO_TICKS(20));
    }
    /* Issue 34 (keyboard on the T-Display header): after a refused session
       the part often read zeros through the short reset and the next ones,
       and stayed off until the radio was turned off and on. Two longer
       resets before giving up, each logged with the bus as the pads see it. */
    static const uint16_t LONG_LOW_MS[] = { 20, 50 }, LONG_SETTLE_MS[] = { 300, 700 };
    for (int k = 0; err != ESP_OK && k < 2; k++) {
        char bus[112];
        ls_lora_hw_bus_snapshot(bus, sizeof(bus));
        ESP_LOGW(TAG, "no answer after a reset (%s; %s): holding reset %u ms, then %u ms to start",
                 esp_err_to_name(err), bus, LONG_LOW_MS[k], LONG_SETTLE_MS[k]);
        err = ls_lora_hw_reset_long(LONG_LOW_MS[k], LONG_SETTLE_MS[k]);
        for (int i = 0; err == ESP_OK && i < 5; i++) {
            err = probe_locked(&info);
            if (err != ESP_OK) vTaskDelay(pdMS_TO_TICKS(20));
        }
        if (err == ESP_OK) ESP_LOGW(TAG, "the part answered after the %s reset", k ? "second long" : "long");
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "the part did not come back from a reset: %s", esp_err_to_name(err));
        if (s_recover_gap_us < RECOVER_GAP_MAX_US) s_recover_gap_us *= 2;
        return err;
    }
    s_recover_gap_us = RECOVER_GAP_MIN_US;
    s_info = info;
    s_fail_run = 0;
    s_reset_seen = true;
    s_agc_forced = false;
    lr.cal_hz = 0;
    lr.programmed = false;
    lr.rx_mode = false;
    lr.tx_busy = false;
    lr.rearm = lr.cfg_valid && !lr.fsk_active && !lr.scanning && !s_exp_active && !ms.active;
    lr.rearm_after_us = 0;
    lr.fsk_stale = lr.fsk_active;
    lr.scan_plan_n = 0;
    ms.reset_seen = ms.active;
    s_exp_reset = s_exp_active;
    return lr20xx_initialize();
}

static bool retry_gate(unsigned n, esp_err_t err, const char *what)
{
    if (err == ESP_OK || !recoverable(err) || n >= 2) return false;
    const bool again = n == 0 && s_fail_run < WEDGE_RUN;
    /* A reset still waiting out its gap fails at once: issue 34's log was a
       screenful of these a second. Say so once, not every time. */
    const bool waiting = !again && s_recovered && esp_timer_get_time() - s_recover_at_us < s_recover_gap_us;
    static int64_t s_quiet_said_us;
    if (!waiting || esp_timer_get_time() - s_quiet_said_us > 5000000) {
        ESP_LOGW(TAG, "%s refused (%s)%s", what, esp_err_to_name(err),
                 again ? ", again" : waiting ? ", radio off until its next reset" : ", reset and again");
        if (waiting) s_quiet_said_us = esp_timer_get_time();
    }
    if (again) {
        vTaskDelay(pdMS_TO_TICKS(15));
        return true;
    }
    return recover_locked(what) == ESP_OK;
}

static void heal(void)
{
    if (s_fail_run >= WEDGE_RUN) (void)recover_locked("part not taking commands");
}

static esp_err_t step_lr(esp_err_t err, const char *what)
{
    if (err == ESP_OK) err = lr20xx_check_last_ok();
    if (err != ESP_OK) {
        /* A refusal names the chip's errors, then clears them, so the next
           refusal names its own. */
        uint16_t e = 0;
        char names[64] = "";
        if (err == ESP_ERR_INVALID_RESPONSE && lr20xx_get_errors(&e) == ESP_OK && e) {
            err_names(e, names, sizeof(names));
            (void)lr20xx_clear_errors();
        }
        ESP_LOGE(TAG, "%s failed: %s, chip errors 0x%04X %s", what, esp_err_to_name(err), (unsigned)e, names);
    }
    return err;
}

static esp_err_t expect_mode(unsigned want)
{
    lr20xx_status_t st;
    esp_err_t err = lr20xx_get_status(&st);
    if (err != ESP_OK) return err;
    if (!lr20xx_stat_plausible(st.stat) || LR20XX_STAT_CMD(st.stat) != LR20XX_CMD_OK ||
        LR20XX_STAT_MODE(st.stat) != want) {
        ESP_LOGE(TAG, "expected chip mode %u, stat 0x%04X", want, (unsigned)st.stat);
        return ESP_ERR_INVALID_RESPONSE;
    }
    return ESP_OK;
}

/* System setup, DIOs, packet type and receive tune. The PA is not touched. */
static esp_err_t setup_radio(uint8_t pkt_type, uint32_t freq_hz)
{
    esp_err_t err = lr20xx_initialize();
    if (err != ESP_OK) return err;
    select_antenna();
    err = configure_dios_mask(PKT_IRQ_MASK);
    if (err == ESP_OK) err = step_lr(lr20xx_set_packet_type(pkt_type), "SetPacketType");
    if (err == ESP_OK) err = lr20xx_dcdc_workaround_reset();
    if (err == ESP_OK) err = lr20xx_tune_rx(freq_hz, -1);
    if (err == ESP_OK) lr.cal_hz = freq_hz;
    return err;
}

/* lr.cfg into the part. Standby afterwards, or on failure. */
/* Measured on the board 2026-11-21, SF7 125 kHz, an SX1262 sending off
   frequency: the default LoRa receiver lost every frame from 32 kHz off;
   with 0xF30A2C bits 17:16 = 1 (datasheet 9.7, Semtech's driver: frequency
   error up to +/-33% of the bandwidth) every offset to 45 kHz decoded as at
   0 Hz. Crystal-only modules (the Waveshare Core2021) sit ~20 kHz off at 900
   MHz. Once per setup, after the modulation. */
#define LORA_FREQ_TOL_REG   0xF30A2Cu
#define LORA_FREQ_TOL_MASK  0x00030000u
#define LORA_FREQ_TOL_WIDE  0x00010000u
static esp_err_t lora_wide_tolerance(void)
{
    esp_err_t err = lr20xx_write_reg_mask32(LORA_FREQ_TOL_REG, LORA_FREQ_TOL_MASK, LORA_FREQ_TOL_WIDE);
    return step_lr(err, "LoRa frequency tolerance");
}

/* GetLoraPacketStatus' coding rate is the OR of every header since reset
   (meshtastic/lr2021-cr-probe; on the board 2026-11-21 4/5, 4/8, 4/6 read 1,
   5, 7). The latch is the low nibble of RAM word 0x8003C4: cleared in
   standby before each receive, the next frame reads its own rate (1, 4, 1).
   Only ever in standby, so no header can land between read and write. */
#define LORA_CR_LATCH_ADDR  0x8003C4u
static void lora_cr_latch_clear(void)
{
    /* An undocumented RAM word: only on the ROM it was measured on (1.24). */
    if (s_info.fw_major != 1 || s_info.fw_minor != 24) return;
    (void)lr20xx_write_reg_mask32(LORA_CR_LATCH_ADDR, 0x0000000Fu, 0);
}

static esp_err_t program_lora_once(void)
{
    const ls_lora_cfg_t *c = &lr.cfg;
    lr.programmed = false;
    lr.rx_mode = false;
    lr.tx_busy = false;
    esp_err_t err = setup_radio(LR20XX_PKT_TYPE_LORA, c->freq_hz);
    if (err == ESP_OK)
        err = step_lr(lr20xx_lora_set_modulation(c->sf, lr.bw_code, (uint8_t)(c->cr - 4),
                                                 lr20xx_lora_ldro(c->sf, c->bw_hz)),
                      "SetLoraModulationParams");
    /* After the modulation, where RadioLib applies it. RadioLib also applies
       it after SetRxPath, which the tune has already sent; the modulation is
       what decides the settings, so once after it covers both. */
    if (err == ESP_OK) err = lr20xx_dcdc_workaround_set();
    if (err == ESP_OK)
        err = step_lr(lr20xx_lora_set_packet(c->preamble, c->implicit_rx_bytes?c->implicit_rx_bytes:255, c->implicit_rx_bytes!=0, c->crc_on, c->invert_iq),
                      "SetLoraPacketParams");
    if (err == ESP_OK) err = step_lr(lr20xx_lora_set_syncword(c->sync_word), "SetLoraSyncword");
    if (err == ESP_OK) err = lora_wide_tolerance();
    if (err == ESP_OK && tx_hz_ok(c->freq_hz))
        err = lr20xx_set_pa_lf(c->power_dbm);
    if (err == ESP_OK) lr.programmed = true;
    else (void)lr20xx_set_standby(false);
    return err;
}

static esp_err_t program_lora(void)
{
    esp_err_t err;
    unsigned n = 0;
    do err = program_lora_once(); while (retry_gate(n++, err, "LoRa setup"));
    if (err == ESP_OK) s_reset_seen = false;
    return err;
}

static esp_err_t configure_lora(const ls_lora_cfg_t *cfg)
{
    if (!cfg) return ESP_ERR_INVALID_ARG;
    if (cfg->sf < 5 || cfg->sf > 12) return ESP_ERR_INVALID_ARG;
    if (cfg->cr < 5 || cfg->cr > 8)  return ESP_ERR_INVALID_ARG;
    if (cfg->power_dbm < LR20XX_TX_POWER_MIN_DBM || cfg->power_dbm > LR20XX_TX_POWER_MAX_DBM)
        return ESP_ERR_INVALID_ARG;
    if (cfg->cal_min_mhz >= cfg->cal_max_mhz) return ESP_ERR_INVALID_ARG;
    if (cfg->freq_hz < LR20XX_FREQ_MIN_HZ) return ESP_ERR_INVALID_ARG;
    /* HF configurations are receive-only. setup_radio tunes/calibrates the
       RX input; lr_send and the command layer retain their LF-only guards. */
    if (!ls_lora_packet_rx_hz_ok(lr_caps(), cfg->freq_hz)) return ESP_ERR_NOT_SUPPORTED;
    if (!ls_lora_hw_pkt()) return ESP_ERR_INVALID_STATE;

    const lr20xx_lora_bw_t bw = lr20xx_lora_bw_nearest(cfg->bw_hz);
    lr.cfg = *cfg;
    lr.cfg.bw_hz = bw.hz;                    /* report what was set */
    lr.bw_code = bw.code;
    lr.cfg_valid = false;
    lr.rearm = false;
    /* The image calibration band has no LR20xx command: CalibFE runs at the
       frequency in use instead. The band is still checked, as on the SX126x. */
    const esp_err_t err = program_lora();
    if (err != ESP_OK) return err;
    lr.cfg_valid = true;
    ESP_LOGI(TAG, "configured %.4f MHz SF%u BW%lu CR4/%u %+d dBm sync 0x%02X",
             lr.cfg.freq_hz / 1e6, (unsigned)lr.cfg.sf, (unsigned long)lr.cfg.bw_hz,
             (unsigned)lr.cfg.cr, (int)lr.cfg.power_dbm, (unsigned)lr.cfg.sync_word);
    return ESP_OK;
}

static esp_err_t lr_configure(const ls_lora_cfg_t *cfg)
{
    if (lr.fsk_active || lr.scanning || s_exp_active || lr20xx_modes_active()) return ESP_ERR_INVALID_STATE;
    return configure_lora(cfg);
}

static const ls_lora_cfg_t *lr_cfg(void) { return lr.cfg_valid ? &lr.cfg : NULL; }

/* Standby, the receive length back to the most (a transmit set its own), an
   empty FIFO, and continuous Rx. SetRx is refused in Rx (6.3.5), hence the
   standby. */
static esp_err_t arm_lora_rx(void)
{
    esp_err_t err = step_lr(lr20xx_set_standby(false), "SetStandby");
    if (err == ESP_OK)
        err = step_lr(lr20xx_lora_set_packet(lr.cfg.preamble, lr.cfg.implicit_rx_bytes?lr.cfg.implicit_rx_bytes:255, lr.cfg.implicit_rx_bytes!=0, lr.cfg.crc_on,
                                             lr.cfg.invert_iq), "SetLoraPacketParams");
    if (err == ESP_OK) err = step_lr(lr20xx_clear_rx_fifo(), "ClearRxFifo");
    if (err == ESP_OK) err = step_lr(lr20xx_clear_irq(LR20XX_IRQ_ALL), "ClearIrq");
    if (err == ESP_OK) lora_cr_latch_clear();
    if (err == ESP_OK) err = lr20xx_set_rx(0xFFFFFFu);
    if (err == ESP_OK) err = expect_mode(LR20XX_MODE_RX);
    lr.rx_mode = err == ESP_OK;
    if (lr.rx_mode) lr.tx_busy = false;
    return err;
}

/* Give the part back to LoRa after an FSK session, a sweep or a Mode S
   session had it, as the SX126x backend's fsk_end does: programmed again in
   full, and receiving if it was. On failure the configuration stays, and the
   receive is left for the next poll to retry. */
static esp_err_t restore_lora(bool rx)
{
    if (!lr.cfg_valid) return ESP_OK;
    esp_err_t err = program_lora();
    if (err == ESP_OK && rx) err = arm_lora_rx();
    lr.rearm = rx && err != ESP_OK;
    return err;
}

static esp_err_t lr_receive(void)
{
    if (!lr.cfg_valid || lr.fsk_active || lr.scanning || s_exp_active || lr20xx_modes_active())
        return ESP_ERR_INVALID_STATE;
    heal();
    if (s_reset_seen) {
        /* Something saw the part restart: it holds none of the configuration. */
        s_reset_seen = false;
        lr.programmed = false;
        lr.rx_mode = false;
    }
    esp_err_t err = ESP_OK;
    if (lr.programmed && lr.rx_mode) {
        /* Already listening: nothing to do, as on the SX126x, and no standby,
           which would drop a packet half received. The chip is asked. */
        lr20xx_status_t st;
        err = lr20xx_get_status(&st);
        if (err == ESP_OK && lr20xx_stat_plausible(st.stat) &&
            LR20XX_STAT_MODE(st.stat) == LR20XX_MODE_RX && LR20XX_STAT_RESET_SRC(st.stat) == 0) {
            lr.rearm = false;
            return ESP_OK;
        }
        if (err == ESP_OK && LR20XX_STAT_RESET_SRC(st.stat) != 0) lr.programmed = false;
        err = ESP_OK;
    }
    if (!lr.programmed) err = program_lora();
    if (err == ESP_OK) err = arm_lora_rx();
    lr.rearm = err != ESP_OK;
    return err;
}

static bool lr_is_receiving(void) { return lr.rx_mode; }
static bool lr_is_transmitting(void) { return lr.tx_busy; }

/* After the payload is in the Tx FIFO: SetTx, which refuses anything but the
   LF PA below 1 GHz, then the bookkeeping the SX126x backend keeps. */
static esp_err_t start_tx(size_t len, int8_t power_dbm, const char *what)
{
    const esp_err_t err = step_lr(lr20xx_set_tx(), "SetTx");
    if (err != ESP_OK) return err;
    lr.tx_busy = true;
    lr.rx_mode = false;
    lr.rearm = false;
    /* At the narrow bandwidths a LoRa packet outlasts the fixed limit (32
       bytes at SF12, 7.8 kHz: ~29 s): the deadline follows the airtime. */
    uint32_t limit_ms = TX_TIMEOUT_MS;
    if (!lr.fsk_active) {
        const uint32_t air = lr_airtime_ms((int)len);
        if (air + air / 4 + 1000 > limit_ms) limit_ms = air + air / 4 + 1000;
    }
    lr.tx_deadline = esp_timer_get_time() + (int64_t)limit_ms * 1000;
    ESP_LOGI(TAG, "%s: %u bytes at %d dBm, %lu Hz (on air %.1f, grid %+.1f Hz)", what, (unsigned)len, (int)power_dbm,
             (unsigned long)s_rf_hz, s_tx_last_air, s_tx_last_air - (double)s_rf_hz);
    return ESP_OK;
}

static esp_err_t load_tx_fifo(const uint8_t *data, size_t len)
{
    esp_err_t err = step_lr(lr20xx_clear_tx_fifo(), "ClearTxFifo");
    if (err == ESP_OK) err = step_lr(lr20xx_write_tx_fifo(data, len), "WriteRadioTxFifo");
    return err;
}

static esp_err_t lr_send(const uint8_t *data, size_t len)
{
    if(lr.cfg.implicit_rx_bytes)return ESP_ERR_INVALID_STATE;
    if (!lr.cfg_valid || lr.fsk_active) return ESP_ERR_INVALID_STATE;
    if (!data || len == 0) return ESP_ERR_INVALID_ARG;
    if (len > 255) return ESP_ERR_INVALID_SIZE;
    if (lr.tx_busy || lr.scanning || s_exp_active || lr20xx_modes_active()) return ESP_ERR_INVALID_STATE;
    if (!ls_lora_hw_pkt()) return ESP_ERR_INVALID_STATE;
    if (!tx_hz_ok(lr.cfg.freq_hz)) return ESP_ERR_NOT_SUPPORTED;

    esp_err_t err = ESP_OK;
    if (!lr.programmed && (err = program_lora()) != ESP_OK) { lr.rearm = true; return err; }
    if ((err = step_lr(lr20xx_set_standby(false), "SetStandby")) != ESP_OK) return err;
    lr.rx_mode = false;
    lr.rearm = true;            /* out of receive until the transmit starts */
    if ((err = step_lr(lr20xx_clear_irq(LR20XX_IRQ_ALL), "ClearIrq")) != ESP_OK) return err;
    err = step_lr(lr20xx_lora_set_packet(lr.cfg.preamble, (uint8_t)len, false, lr.cfg.crc_on,
                                         lr.cfg.invert_iq), "SetLoraPacketParams");
    if (err == ESP_OK) err = load_tx_fifo(data, len);
    if (err == ESP_OK) err = start_tx(len, lr.cfg.power_dbm, "TX begin");
    if (err == ESP_OK)
        ESP_LOGI(TAG, "TX estimated %lu ms", (unsigned long)lr_airtime_ms((int)len));
    return err;
}

/* TxDone or Timeout on the IRQ word read over SPI, or our own deadline.
   Either way the part goes back to standby with its interrupts cleared; the
   fallback mode has normally put it there already. */
static bool lr_send_done(void)
{
    if (!lr.tx_busy) return true;
    lr20xx_status_t st;
    const bool read = lr20xx_get_status(&st) == ESP_OK && lr20xx_stat_plausible(st.stat);
    const bool done = read && (st.irq & (LR20XX_IRQ_TX_DONE | LR20XX_IRQ_TIMEOUT)) != 0;
    const bool reset = read && LR20XX_STAT_RESET_SRC(st.stat) != 0;
    if (!done && !reset && esp_timer_get_time() <= lr.tx_deadline) return false;

    if (reset) {
        ESP_LOGW(TAG, "chip reset during a transmit (stat 0x%04X)", (unsigned)st.stat);
        lr.programmed = false;
    } else if (!done) {
        ESP_LOGW(TAG, "transmit did not complete in %d ms", TX_TIMEOUT_MS);
    }
    if (lr20xx_set_standby(false) != ESP_OK) return false;
    (void)lr20xx_clear_irq(LR20XX_IRQ_ALL);
    lr.tx_busy = false;
    if (done) ESP_LOGI(TAG, "TX finished: irq=0x%08lx", (unsigned long)st.irq);
    return true;
}

/* What LoRa receive has seen since boot or 'lora lrrx reset': the numbers a
   frequency correction is judged by. A packet lost to a header or CRC error
   means the preamble and sync word were found and the rest did not decode,
   the signature of a reference offset beyond what the bandwidth tolerates. */
static struct {
    uint32_t ok, crc_err, hdr_err, len_err;
    float rssi_dbm, snr_db;
    int32_t fei_hz;
    uint32_t freq_hz;
    int32_t fcorr_ppb;
    int64_t at_us;
} s_rxs;

/* Interrupt line gate. With the module's interrupt DIO wired to lora.irq,
   lr_poll reads the status over SPI only while the line is high, plus once a
   second in case a chip reset or a dead line hides an event, so an idle
   receiver puts no SPI traffic next to the radio. A status read that finds an
   event pending while the line read low counts as a miss; three turn the gate
   off. 'lora lrirq [on|off]' shows and sets it. */
#define IRQ_GATE_FALLBACK_US 1000000
static bool s_irq_gate = true;
static uint32_t s_irq_reads, s_irq_skips, s_irq_misses;
static int64_t s_irq_last_read_us;

static void rx_stat_error(uint32_t irq)
{
    if (irq & LR20XX_IRQ_LORA_HDR_ERROR) s_rxs.hdr_err++;
    else if (irq & LR20XX_IRQ_CRC_ERROR) s_rxs.crc_err++;
    else s_rxs.len_err++;
    ESP_LOGI(TAG, "rx lost: %s (ok %lu, header %lu, crc %lu) at %lu Hz, correction %+.3f ppm",
             (irq & LR20XX_IRQ_LORA_HDR_ERROR) ? "header error" :
             (irq & LR20XX_IRQ_CRC_ERROR) ? "CRC error" : "length error",
             (unsigned long)s_rxs.ok, (unsigned long)s_rxs.hdr_err, (unsigned long)s_rxs.crc_err,
             (unsigned long)lr.cfg.freq_hz, settings_get_lr_fcorr_ppb() / 1000.0);
}

static void rx_stat_ok(const lr20xx_lora_pkt_status_t *ps, size_t len)
{
    s_rxs.ok++;
    s_rxs.rssi_dbm = ps->rssi_dbm;
    s_rxs.snr_db = ps->snr_db;
    s_rxs.fei_hz = ps->fei_hz;
    s_rxs.freq_hz = lr.cfg.freq_hz;
    s_rxs.fcorr_ppb = settings_get_lr_fcorr_ppb();
    s_rxs.at_us = esp_timer_get_time();
    ESP_LOGI(TAG, "rx ok: %u bytes rssi %.1f dBm snr %.2f dB fei %+ld Hz (correction %+.3f ppm)",
             (unsigned)len, (double)ps->rssi_dbm, (double)ps->snr_db, (long)ps->fei_hz,
             s_rxs.fcorr_ppb / 1000.0);
}

static bool s_rx_no_crc;
static bool lr_rx_no_crc(void) { return s_rx_no_crc; }

static int lr_poll(uint8_t *buf, size_t max, float *rssi_dbm, float *snr_db)
{
    if (!lr.cfg_valid || lr.fsk_active || lr.scanning || s_exp_active || lr20xx_modes_active() ||
        !buf || !max || !ls_lora_hw_pkt())
        return 0;
    if (lr.rearm && !lr.tx_busy) {
        const int64_t now = esp_timer_get_time();
        if (now < lr.rearm_after_us) return 0;
        if (lr_receive() != ESP_OK) {
            lr.rearm_after_us = now + 250000;
            return 0;
        }
    }
    if (!lr.rx_mode && !lr.tx_busy) return 0;

    const ls_lora_port_t *port = ls_lora_port();
    const bool gated = s_irq_gate && port->irq_gpio >= 0 && port->irq_dio >= 0;
    const bool line = gated && gpio_get_level((gpio_num_t)port->irq_gpio);
    const int64_t now_us = esp_timer_get_time();
    if (gated && !line && now_us - s_irq_last_read_us < IRQ_GATE_FALLBACK_US) {
        s_irq_skips++;
        return 0;
    }
    s_irq_last_read_us = now_us;
    s_irq_reads++;

    /* Stat and the IRQ word in one six-byte frame. */
    lr20xx_status_t st;
    if (lr20xx_get_status(&st) != ESP_OK || !lr20xx_stat_plausible(st.stat)) return 0;
    if (take_reset(st.stat)) {
        /* It restarted and holds none of the configuration. The next poll
           programs it again and listens. */
        ESP_LOGW(TAG, "chip reset (stat 0x%04X), reprogramming", (unsigned)st.stat);
        lr.programmed = false;
        lr.rx_mode = false;
        lr.tx_busy = false;
        lr.rearm = true;
        return 0;
    }
    const uint32_t irq = st.irq & PKT_IRQ_MASK;
    if (gated && !line && irq && ++s_irq_misses >= 3) {
        s_irq_gate = false;
        ESP_LOGW(TAG, "interrupt line GPIO%d read low with 0x%08lx pending, 3 times: polling over SPI again",
                 port->irq_gpio, (unsigned long)irq);
    }
    const bool left_rx = LR20XX_STAT_MODE(st.stat) != LR20XX_MODE_RX;
    if (irq && lr20xx_clear_irq(irq) != ESP_OK) return 0;
    if (irq & LR20XX_IRQ_TX_DONE) lr.tx_busy = false;
    /* Continuous Rx stays in Rx after a packet. One that left it for any
       other reason is armed again by the next poll. */
    if (lr.rx_mode && !lr.tx_busy && left_rx) lr.rearm = true;

    if (irq & (LR20XX_IRQ_CRC_ERROR | LR20XX_IRQ_LORA_HDR_ERROR | LR20XX_IRQ_LEN_ERROR)) {
        (void)discard_rx_fifo();
        rx_stat_error(irq);
        return -1;
    }
    if (!(irq & LR20XX_IRQ_RX_DONE)) return 0;

    uint16_t len = 0;
    if (lr20xx_get_rx_pkt_length(&len) != ESP_OK || len == 0 || len > 255) {
        (void)discard_rx_fifo();
        return 0;
    }
    const size_t n = len < max ? len : max;
    if (lr20xx_read_rx_fifo(buf, n) != ESP_OK) {
        (void)discard_rx_fifo();
        return 0;
    }
    lr20xx_lora_pkt_status_t ps;
    s_rx_no_crc = false;
    if (lr20xx_get_lora_packet_status(&ps) == ESP_OK) {
        s_rx_no_crc = !ps.crc && !lr.cfg.implicit_rx_bytes;
        if (rssi_dbm) *rssi_dbm = ps.rssi_dbm;
        if (snr_db)   *snr_db   = ps.snr_db;
        rx_stat_ok(&ps, n);
    }
    /* Whatever of the packet was not read goes, so the next one starts at the
       head of the FIFO; RadioLib clears it after every read. */
    (void)discard_rx_fifo();
    return (int)n;
}

/* Valid whenever the part is receiving, however it got there. The chip is
   asked, in the same read: the Stat that comes back with the answer says
   whether it was receiving when it measured, so no GetStatus goes first.
   Half the frames of asking twice, which is what sets how fast a burst can
   be timed. */
/* Semtech lr20xx_system_types.h: SYNC_WORD_HEADER_VALID is bit 6.
 * https://github.com/Lora-net/SWL2001/blob/master/lbm_lib/smtc_modem_core/radio_drivers/lr20xx_driver/inc/lr20xx_system_types.h */
static int lr_activity(float *dbm)
{
    if(!lr.cfg_valid || !lr.rx_mode || lr.fsk_active || lr.scanning ||
       s_exp_active || lr20xx_modes_active() || lr.tx_busy)return -1;
    lr20xx_status_t st;
    if(lr20xx_get_status(&st)!=ESP_OK || !lr20xx_stat_plausible(st.stat) || take_reset(st.stat))return -1;
    if(st.irq&(LR20XX_IRQ_ERROR|LR20XX_IRQ_CMD_ERROR))return -1;
    int flags=((st.irq&LR20XX_IRQ_PREAMBLE_DETECTED)?LS_LORA_PREAMBLE:0)|
              ((st.irq&(1u<<6))?LS_LORA_HEADER:0);
    uint32_t end=LR20XX_IRQ_RX_DONE|LR20XX_IRQ_TIMEOUT|LR20XX_IRQ_CRC_ERROR|
                 LR20XX_IRQ_LORA_HDR_ERROR|LR20XX_IRQ_LEN_ERROR;
    if(st.irq&end)flags|=LS_LORA_END;
    if((st.irq&LR20XX_IRQ_RX_DONE) && !(st.irq&(LR20XX_IRQ_CRC_ERROR|LR20XX_IRQ_LORA_HDR_ERROR))) {
        flags|=LS_LORA_HEADER;
        lr20xx_lora_pkt_status_t ps;
        if(lr20xx_get_lora_packet_status(&ps)!=ESP_OK)return -1;
        if(dbm)*dbm=ps.rssi_dbm;
    } else if((flags&3) && lr20xx_get_rssi_inst(dbm)!=ESP_OK)return -1;
    if(lr20xx_clear_irq(st.irq)!=ESP_OK)return -1;
    if((st.irq&end) || LR20XX_STAT_MODE(st.stat)!=LR20XX_MODE_RX) {
        if(discard_rx_fifo()!=ESP_OK || lr_receive()!=ESP_OK)return -1;
    }
    return flags;
}

static esp_err_t lr_rssi_inst(float *dbm)
{
    float v = 0;
    const esp_err_t err = lr20xx_get_rssi_inst(&v);
    if (err != ESP_OK) return err;
    if (LR20XX_STAT_MODE(lr20xx_last_stat()) != LR20XX_MODE_RX) return ESP_ERR_INVALID_STATE;
    if (dbm) *dbm = v;
    return ESP_OK;
}

static uint32_t lr_airtime_ms(int len)
{
    if (!lr.cfg_valid || len < 0) return 0;
    /* Semtech AN1200.13 in microseconds, the formula ls_lora_sx126x.c uses,
       with the bandwidth as set and the LDRO decision this part makes. This
       feeds a duty-cycle budget. */
    const uint32_t bw = lr.cfg.bw_hz;
    const uint32_t sf = lr.cfg.sf;
    if (!bw) return 0;

    const uint64_t ts_us = ((uint64_t)(1u << sf) * 1000000ull) / bw;
    const int de  = lr20xx_lora_ldro((uint8_t)sf, bw) ? 1 : 0;
    const int crc = lr.cfg.crc_on ? 1 : 0;

    const int num = 8 * len - 4 * (int)sf + 28 + 16 * crc;   /* explicit header */
    const int den = 4 * ((int)sf - 2 * de);
    int ceil_term = den > 0 ? (num + den - 1) / den : 0;
    if (ceil_term < 0) ceil_term = 0;
    const int payload_symb = 8 + ceil_term * (int)lr.cfg.cr;

    const uint64_t preamble_us = ts_us * lr.cfg.preamble + (ts_us * 425) / 100; /* +4.25 */
    const uint64_t payload_us  = ts_us * (uint64_t)payload_symb;
    return (uint32_t)((preamble_us + payload_us + 999) / 1000);
}

/* ---- FSK sessions -------------------------------------------------------- */

/* Fixed length, no CRC and no whitening, for the reasons ls_lora_sx126x.c
   gives; transmit and receive both come through here so they agree on every
   field. The preamble detector is the caller's: receive passes the
   session's, transmit 0. */
static esp_err_t fsk_packet(uint16_t payload_bytes, uint8_t detect_bits)
{
    /* An FLRC session: the same fixed-length frame on the FLRC engine, its
       preamble in 4-bit steps (code 0 is 4 bits, 7 is 32). */
    if (lr.fsk_cfg.flrc) {
        const unsigned code = lr.fsk_pre_bits >= 32 ? 7u : lr.fsk_pre_bits < 4 ? 0u : lr.fsk_pre_bits / 4u - 1u;
        return step_lr(lr20xx_flrc_set_packet_fixed((uint8_t)code, payload_bytes), "SetFlrcPacketParams");
    }
    return step_lr(lr20xx_gfsk_set_packet_fixed(lr.fsk_pre_bits, detect_bits, payload_bytes),
                   "SetGfskPacketParams");
}

/* A stream session asks for the longest packet the field holds; the part
   ends it at 8191 bytes. */
#define FSK_STREAM_PACKET 0xFFFFu
#define FSK_FIFO_BYTES    256u

static uint16_t fsk_rx_bytes(void)
{
    return lr.fsk_stream ? FSK_STREAM_PACKET : lr.fsk_bytes;
}

static esp_err_t fsk_arm_rx(void)
{
    esp_err_t err = step_lr(lr20xx_clear_rx_fifo(), "ClearRxFifo");
    if (err == ESP_OK) err = step_lr(lr20xx_clear_irq(LR20XX_IRQ_ALL), "ClearIrq");
    if (err == ESP_OK) err = lr20xx_set_rx(0xFFFFFFu);
    if (err == ESP_OK) err = expect_mode(LR20XX_MODE_RX);
    lr.rx_mode = err == ESP_OK;
    /* Whatever a stream had read belongs to the packet just dropped. */
    lr.fsk_stream_taken = 0;
    lr.fsk_stream_trigger = true;
    lr.fsk_stream_fresh = true;
    return err;
}

static bool lr_fsk_active(void) { return lr.fsk_active; }

static esp_err_t lr_fsk_end(void)
{
    if (!lr.fsk_active) return ESP_OK;
    esp_err_t err = step_lr(lr20xx_set_standby(false), "SetStandby");
    lr.rx_mode = false;
    lr.tx_busy = false;          /* standby ended any transmit in flight */
    lr.fsk_active = false;
    /* LoRa listens on the AGC: a step the session held does not stay behind it. */
    if (s_agc_forced) (void)step_lr(lr20xx_set_agc_gain(0), "SetAgcGainManual");
    const esp_err_t restored = restore_lora(lr.restore_rx);
    if (restored != ESP_OK) err = restored;
    return err;
}

/* lr.fsk_cfg into the part, from standby to listening; run again when the part
   has lost it. */
static esp_err_t fsk_program_once(void)
{
    const ls_fsk_cfg_t *cfg = &lr.fsk_cfg;
    if (cfg->flrc) {
        /* FLRC: packet type 0x05, SetFlrcModulationParams (code, CR, no
           shaping), the DC-DC retiming for whatever decimation that chose,
           the fixed packet, the sync word in slot 1, the PA, Rx. */
        esp_err_t err = setup_radio(LR20XX_PKT_TYPE_FLRC, lr.fsk_freq_hz);
        if (err == ESP_OK)
            err = step_lr(lr20xx_flrc_set_modulation((uint8_t)(cfg->flrc - 1), cfg->flrc_cr, 0),
                          "SetFlrcModulationParams");
        if (err == ESP_OK) err = lr20xx_dcdc_workaround_set();
        if (err == ESP_OK) err = fsk_packet(lr.fsk_bytes, 0);
        if (err == ESP_OK) err = step_lr(lr20xx_flrc_set_syncword(1, cfg->sync_word), "SetFlrcSyncword");
        if (err == ESP_OK && tx_hz_ok(cfg->freq_hz)) err = lr20xx_set_pa_lf(cfg->power_dbm);
        if (err == ESP_OK && (cfg->rx_gain_step || s_agc_forced))
            err = step_lr(lr20xx_set_agc_gain(cfg->rx_gain_step), "SetAgcGainManual");
        if (err == ESP_OK) err = fsk_arm_rx();
        return err;
    }
    const lr20xx_rx_bw_t bw = lr20xx_fsk_rx_bw(cfg->bandwidth_hz);
    esp_err_t err = setup_radio(LR20XX_PKT_TYPE_GFSK, lr.fsk_freq_hz);
    if (err == ESP_OK && cfg->rx_boost_step)
        err = step_lr(lr20xx_set_rx_path(lr20xx_path_for_hz(lr.fsk_freq_hz),
                                         (uint8_t)(cfg->rx_boost_step - 1)), "SetRxPath");
    if (err == ESP_OK)
        err = step_lr(lr20xx_gfsk_set_modulation(cfg->bitrate, cfg->pulse_shape, bw.index, cfg->deviation_hz),
                      "SetGfskModulationParams");
    if (err == ESP_OK) err = lr20xx_dcdc_workaround_set();
    if (err == ESP_OK) err = fsk_packet(fsk_rx_bytes(), lr.fsk_detect_bits);
    if (err == ESP_OK)
        err = step_lr(lr20xx_gfsk_set_syncword(cfg->sync_word, lr.fsk_sync_bits), "SetGfskSyncword");
    /* Above 960 MHz the session only listens: the PA is not programmed, so
       lr20xx_set_tx refuses whatever is asked of it there. */
    if (err == ESP_OK && tx_hz_ok(cfg->freq_hz))
        err = lr20xx_set_pa_lf(cfg->power_dbm);
    /* The chip's AGC, unless a step is asked for. Nothing is sent for the AGC
       unless an earlier session left a step in the part: 0 is the AGC. */
    if (err == ESP_OK && (cfg->rx_gain_step || s_agc_forced))
        err = step_lr(lr20xx_set_agc_gain(cfg->rx_gain_step), "SetAgcGainManual");
    if (err == ESP_OK) err = fsk_arm_rx();
    return err;
}

static esp_err_t fsk_program(void)
{
    esp_err_t err;
    unsigned n = 0;
    do err = fsk_program_once(); while (retry_gate(n++, err, "FSK setup"));
    if (err == ESP_OK) s_reset_seen = false;
    return err;
}

/* Every field of ls_fsk_cfg_t as the SX126x backend reads it, with one
   difference: the filter is this part's Table 11-4 rung at or above
   bandwidth_hz (what ls_lora_fsk_bw_snap returns with an LR20xx bound), not
   only an exact rung, so a caller that worked from the SX126x ladder still
   gets a filter no narrower than it asked for. A stream session is the
   exception to the payload and filter checks: it has no payload length,
   and it samples the signal at a bitrate above the signal's own. */
/* An FLRC session's own checks: the LR2021 (not the LR2022/LR2012), a code
   from Table 18-1, a fixed payload, a whole 32-bit sync word, a band the
   transmitter can use. None of the GFSK filter rules apply. */
/* LAKE TV's 2.4 GHz channel: only its own receive session (the station's
   sync word and the session's PA setting) is let past the sub-GHz limit. */
static bool flrc_tv_band(const ls_fsk_cfg_t *cfg)
{
#if LS_HAS_LAKE_TV && !LS_TV_RX_USB
    return cfg->freq_hz >= 2402000000u && cfg->freq_hz <= 2481500000u &&
           cfg->sync_word == 0x5ac3e19du && cfg->power_dbm == -9;
#else
    (void)cfg;
    return false;
#endif
}

static bool flrc_cfg_ok(const ls_fsk_cfg_t *cfg)
{
    return s_info.lr2021 && cfg->flrc >= 1 && cfg->flrc <= 8 && cfg->flrc_cr <= 3 &&
           cfg->payload_bytes && !cfg->stream && !cfg->stream_sync_prefix && !cfg->rssi_at_sync &&
           (!cfg->sync_bits || cfg->sync_bits == 32) && !cfg->preamble_detect_bits && !cfg->rx_boost_step &&
           !cfg->pulse_shape && cfg->rx_gain_step <= LR20XX_MODES_GAIN_MAX &&
           (!cfg->preamble_bits || cfg->preamble_bits >= 4) &&
           (flrc_tv_band(cfg) || (cfg->freq_hz >= 150000000u && cfg->freq_hz <= LS_LORA_RX_NARROW_MAX_HZ)) &&
           cfg->power_dbm >= LR20XX_TX_POWER_MIN_DBM && cfg->power_dbm <= LR20XX_TX_POWER_MAX_DBM;
}

static esp_err_t lr_fsk_begin(const ls_fsk_cfg_t *cfg)
{
    if (cfg && cfg->flrc && !flrc_cfg_ok(cfg)) return ESP_ERR_INVALID_ARG;
    if (cfg && !cfg->flrc && cfg->flrc_cr) return ESP_ERR_INVALID_ARG;
    /* Receive reaches 1100 MHz on the LF input, where the Mode S session
       already works, so UAT at 978 MHz can be heard, and 1500-2500 MHz on the
       HF input of a part that has one; a transmit above 960 MHz is still
       refused by lr20xx_set_tx. The engine runs to 2 Mbps. */
    if (!cfg || (!cfg->flrc && (!ls_lora_rx_range_ok(lr_caps(), cfg->freq_hz, cfg->freq_hz) ||
        cfg->bitrate < LR20XX_FSK_BITRATE_MIN || cfg->bitrate > LR20XX_FSK_BITRATE_MAX ||
        cfg->deviation_hz < 600 || cfg->deviation_hz > LR20XX_FSK_DEVIATION_MAX ||
        (!cfg->stream && !cfg->payload_bytes) || !cfg->bandwidth_hz ||
        cfg->bandwidth_hz > lr20xx_fsk_rx_bw_table[lr20xx_fsk_rx_bw_table_n - 1].hz ||
        (!cfg->stream && cfg->bitrate + 2 * cfg->deviation_hz > cfg->bandwidth_hz) ||
        (cfg->stream && cfg->rssi_at_sync) ||
        (cfg->stream_sync_prefix && (!cfg->stream || (cfg->sync_bits && cfg->sync_bits != 32))) ||
        (cfg->preamble_bits && cfg->preamble_bits < 8) ||
        /* 32 at most: sync_word is a uint32_t, as on the SX126x. */
        (cfg->sync_bits && (cfg->sync_bits > 32 || cfg->sync_bits % 8)) ||
        cfg->preamble_detect_bits > 32 || cfg->preamble_detect_bits % 8 ||
        cfg->rx_boost_step > 8 || cfg->rx_gain_step > LR20XX_MODES_GAIN_MAX ||
        cfg->power_dbm < LR20XX_TX_POWER_MIN_DBM || cfg->power_dbm > LR20XX_TX_POWER_MAX_DBM)))
        return ESP_ERR_INVALID_ARG;
    if (lr.fsk_active || lr.scanning || lr.tx_busy || s_exp_active || lr20xx_modes_active())
        return ESP_ERR_INVALID_STATE;
    if (!ls_lora_hw_pkt()) return ESP_ERR_INVALID_STATE;

    const lr20xx_rx_bw_t bw = lr20xx_fsk_rx_bw(cfg->bandwidth_hz);
    /* Datasheet 11.1.3: the packet engine demodulates only with a filter no
       wider than 8 x the bitrate and a modulation index 2*dev/rate up to
       8.33. Measured 2026-11-21: 4800 baud at +/-25 kHz from an SX1262 (a
       58.6 kHz filter, h = 10.4) decodes nothing at 433.92, 868.3 or 915 MHz,
       with the signal at -52 dBm; 4800 at +/-5 kHz and 9600 or 50000 at
       +/-25 kHz decode every frame. A stream session samples above the
       signal's own rate, so this is about packet sessions only. */
    if (!cfg->flrc && !cfg->stream && (bw.hz > 8u * cfg->bitrate || 600u * cfg->deviation_hz > 2500u * cfg->bitrate))
        ESP_LOGW(TAG, "FSK %lu baud +/-%lu Hz in a %lu Hz filter is past the packet engine's limits "
                 "(filter <= 8 x rate, 2*dev/rate <= 8.33): expect no packets",
                 (unsigned long)cfg->bitrate, (unsigned long)cfg->deviation_hz, (unsigned long)bw.hz);
    lr.restore_rx = lr.rx_mode || lr.rearm;
    lr.fsk_active = true;
    lr.programmed = false;
    lr.rx_mode = false;
    lr.rearm = false;
    lr.fsk_cfg = *cfg;
    lr.fsk_stale = false;
    lr.fsk_freq_hz = cfg->freq_hz;
    lr.fsk_power = cfg->power_dbm;
    lr.fsk_bytes = cfg->payload_bytes;
    lr.fsk_pre_bits = cfg->preamble_bits ? cfg->preamble_bits : 32;
    lr.fsk_sync_bits = cfg->sync_bits ? cfg->sync_bits : 32;
    lr.fsk_detect_bits = cfg->preamble_detect_bits;
    lr.fsk_rssi_at_sync = cfg->rssi_at_sync;
    lr.fsk_stream = cfg->stream;
    lr.fsk_stream_prefix = cfg->stream_sync_prefix;

    const esp_err_t err = fsk_program();
    if (err != ESP_OK) {
        const esp_err_t restored = lr_fsk_end();
        return restored == ESP_OK ? err : restored;
    }
    /* Logged when the numbers change; a caller that restarts the same
       listener (a polarity search) is not a line every few seconds. */
    static struct { bool stream; uint32_t f, br, dev, bw; bool set; } logged;
    const bool same = logged.set && logged.stream == cfg->stream && logged.f == cfg->freq_hz &&
                      logged.br == cfg->bitrate && logged.dev == cfg->deviation_hz && logged.bw == bw.hz;
    logged.set = true; logged.stream = cfg->stream; logged.f = cfg->freq_hz;
    logged.br = cfg->bitrate; logged.dev = cfg->deviation_hz; logged.bw = bw.hz;
    if (same) return ESP_OK;
    if (cfg->flrc) {
        ESP_LOGI(TAG, "FLRC session: %lu Hz, %lu kbps raw, CR code %u", (unsigned long)cfg->freq_hz,
                 (unsigned long)ls_lora_flrc_kbps(cfg->flrc), (unsigned)cfg->flrc_cr);
        return ESP_OK;
    }
    ESP_LOGI(TAG, "FSK %s: %lu Hz, %lu bps, deviation %lu Hz, filter %lu Hz",
             cfg->stream ? "stream" : "session", (unsigned long)cfg->freq_hz,
             (unsigned long)cfg->bitrate, (unsigned long)cfg->deviation_hz, (unsigned long)bw.hz);
    return ESP_OK;
}

/* Which check a received packet failed, so a count of "radio errors" can be
   traced: irq 0 is a status read that failed, a len equal to the session's
   is the FIFO read. Every sixteenth, from the first. */
static int fsk_rx_fault(uint32_t irq, uint16_t len)
{
    static uint32_t n;
    if (!(n++ & 15)) ESP_LOGW(TAG, "FSK rx error %lu: irq 0x%08lX len %u", (unsigned long)n, (unsigned long)irq, len);
    return -1;
}

static int lr_fsk_poll(uint8_t *buf, size_t size, float *rssi_dbm)
{
    if (!lr.fsk_active || lr.fsk_stream || !buf || size < lr.fsk_bytes) return -1;
    heal();
    lr20xx_status_t st;
    if (lr20xx_get_status(&st) != ESP_OK || !lr20xx_stat_plausible(st.stat)) return fsk_rx_fault(0, 0);
    if (take_reset(st.stat) || lr.fsk_stale) {
        /* The part restarted, or the driver reset it: it listens to nothing
           until it is told again. */
        ESP_LOGW(TAG, "FSK session: part restarted (stat 0x%04X), reprogramming", (unsigned)st.stat);
        lr.fsk_stale = false;
        lr.cal_hz = 0;
        if (fsk_program() != ESP_OK) { lr.fsk_stale = true; return -1; }
        return 0;
    }
    const uint32_t irq = st.irq & (LR20XX_IRQ_RX_DONE | LR20XX_IRQ_CRC_ERROR |
                                   LR20XX_IRQ_TIMEOUT | LR20XX_IRQ_LEN_ERROR);
    if (!irq) return 0;
    if (lr20xx_clear_irq(irq) != ESP_OK) return fsk_rx_fault(0, 0);
    if (irq & (LR20XX_IRQ_CRC_ERROR | LR20XX_IRQ_TIMEOUT | LR20XX_IRQ_LEN_ERROR)) {
        (void)discard_rx_fifo();
        return fsk_rx_fault(irq, 0);
    }
    uint16_t len = 0;
    if (lr20xx_get_rx_pkt_length(&len) != ESP_OK || len != lr.fsk_bytes ||
        lr20xx_read_rx_fifo(buf, lr.fsk_bytes) != ESP_OK) {
        (void)discard_rx_fifo();
        return fsk_rx_fault(irq, len);
    }
    if (rssi_dbm) *rssi_dbm = lr.fsk_rssi_at_sync ? NAN : -200.0f;
    if (lr.fsk_cfg.flrc) {
        lr20xx_flrc_pkt_status_t fs;
        if (lr20xx_get_flrc_packet_status(&fs) == ESP_OK && rssi_dbm) *rssi_dbm = fs.rssi_avg_dbm;
        return lr.fsk_bytes;
    }
    lr20xx_gfsk_pkt_status_t ps;
    if (lr20xx_get_gfsk_packet_status(&ps) == ESP_OK && rssi_dbm)
        *rssi_dbm = lr.fsk_rssi_at_sync ? ps.rssi_sync_dbm : ps.rssi_avg_dbm;
    /* Continuous Rx looks for the next sync word without being restarted. */
    return lr.fsk_bytes;
}

/* A stream session's bytes as they arrive. On RxDone the packet's last
   bytes are read, as many as its length says are still in the buffer, and
   the receive is armed again, which empties the buffer: nothing of the next
   packet is ever read as the end of this one. */
static int lr_fsk_stream_read(uint8_t *buf, size_t size, bool *restarted)
{
    if (restarted) *restarted = false;
    if (!lr.fsk_active || !lr.fsk_stream || !buf || size < FSK_FIFO_BYTES) return -1;
    heal();
    lr20xx_status_t st;
    if (lr20xx_get_status(&st) != ESP_OK || !lr20xx_stat_plausible(st.stat)) return -1;
    if (take_reset(st.stat) || lr.fsk_stale) {
        ESP_LOGW(TAG, "FSK stream: part restarted (stat 0x%04X), reprogramming", (unsigned)st.stat);
        lr.fsk_stale = false;
        lr.cal_hz = 0;
        if (fsk_program() != ESP_OK) { lr.fsk_stale = true; return -1; }
        return 0;
    }
    const bool done = (st.irq & LR20XX_IRQ_RX_DONE) != 0;
    uint16_t level = 0;
    if (lr20xx_get_rx_fifo_level(&level) != ESP_OK || level > FSK_FIFO_BYTES) return -1;
    size_t want = level;
    if (done) {
        uint16_t len = 0;
        if (lr20xx_get_rx_pkt_length(&len) == ESP_OK)
            want = len > lr.fsk_stream_taken ? (size_t)(len - lr.fsk_stream_taken) : 0;
        if (want > level) want = level;
    }
    const size_t prefix = want && lr.fsk_stream_prefix && lr.fsk_stream_trigger ? 4 : 0;
    if (want > size - prefix) want = size - prefix;
    if (prefix) {
        for (int i = 0; i < 4; i++) buf[i] = (uint8_t)(lr.fsk_cfg.sync_word >> (24 - 8 * i));
    }
    size_t n = 0;
    while (n < want) {
        const size_t part = want - n > 255 ? 255 : want - n;
        if (lr20xx_read_rx_fifo(buf + prefix + n, part) != ESP_OK) {
            /* What left the buffer is unknown: start clean. */
            (void)lr20xx_set_standby(false);
            (void)fsk_arm_rx();
            return -1;
        }
        n += part;
    }
    if (n && restarted) *restarted = lr.fsk_stream_fresh;
    if (n) { lr.fsk_stream_fresh = false; lr.fsk_stream_trigger = false; }
    lr.fsk_stream_taken = (uint16_t)(lr.fsk_stream_taken + n);
    /* A full buffer has dropped what arrived after it filled. */
    if (level >= FSK_FIFO_BYTES) lr.fsk_stream_fresh = true;
    if (done || LR20XX_STAT_MODE(st.stat) != LR20XX_MODE_RX) {
        (void)lr20xx_set_standby(false);
        if (fsk_arm_rx() != ESP_OK) return n ? (int)(n + prefix) : -1;
    }
    return (int)(n + prefix);
}

static esp_err_t lr_fsk_send(const uint8_t *data, size_t len)
{
    if (!lr.fsk_active || !ls_lora_hw_pkt() || lr.fsk_stream) return ESP_ERR_INVALID_STATE;
    if (!data || len == 0)          return ESP_ERR_INVALID_ARG;
    if (len > 255)                  return ESP_ERR_INVALID_SIZE;
    if (lr.tx_busy || lr.scanning)  return ESP_ERR_INVALID_STATE;
    if (!tx_hz_ok(lr.fsk_freq_hz)) return ESP_ERR_NOT_SUPPORTED;

    esp_err_t err = step_lr(lr20xx_set_standby(false), "SetStandby");
    if (err != ESP_OK) return err;
    /* Cleared before the FIFO write: a failure below must not leave the flag
       claiming the part is still listening. */
    lr.rx_mode = false;
    if ((err = step_lr(lr20xx_clear_irq(LR20XX_IRQ_ALL), "ClearIrq")) != ESP_OK) return err;
    /* The length this payload is, not the session's receive length;
       lr_fsk_receive puts that back. */
    if ((err = fsk_packet((uint16_t)len, 0)) != ESP_OK) return err;
    if ((err = load_tx_fifo(data, len)) != ESP_OK) return err;
    err = start_tx(len, lr.fsk_power, "FSK TX");
    if (err == ESP_OK)
        ESP_LOGI(TAG, "FSK TX behind a %u-bit preamble and a %u-bit sync word",
                 (unsigned)lr.fsk_pre_bits, (unsigned)lr.fsk_sync_bits);
    return err;
}

/* One OOK burst from inside an FSK session: the session has put the
   frequency and the PA where they belong, so only the packet type, the
   modulation and the packet change. The session is marked stale, and the
   next FSK call puts GFSK back. */
static esp_err_t lr_ook_send(const uint8_t *chips, size_t len, uint32_t chip_bps)
{
    if (!lr.fsk_active || !ls_lora_hw_pkt() || lr.fsk_stream) return ESP_ERR_INVALID_STATE;
    if (!chips || len == 0)         return ESP_ERR_INVALID_ARG;
    if (len > 255)                  return ESP_ERR_INVALID_SIZE;
    if (chip_bps < LR20XX_OOK_BITRATE_MIN || chip_bps > LR20XX_FSK_BITRATE_MAX)
        return ESP_ERR_INVALID_ARG;
    if (lr.tx_busy || lr.scanning)  return ESP_ERR_INVALID_STATE;
    if (!tx_hz_ok(lr.fsk_freq_hz)) return ESP_ERR_NOT_SUPPORTED;

    esp_err_t err = step_lr(lr20xx_set_standby(false), "SetStandby");
    if (err != ESP_OK) return err;
    lr.rx_mode = false;
    lr.fsk_stale = true;
    if ((err = step_lr(lr20xx_clear_irq(LR20XX_IRQ_ALL), "ClearIrq")) != ESP_OK) return err;
    const lr20xx_rx_bw_t bw = lr20xx_fsk_rx_bw(chip_bps * 2u);
    if ((err = step_lr(lr20xx_set_packet_type_ook(), "SetPacketType")) != ESP_OK) return err;
    if ((err = step_lr(lr20xx_ook_set_modulation(chip_bps, 0, bw.index, 0),
                       "SetOokModulationParams")) != ESP_OK) return err;
    /* After the modulation, as fsk_program and program_lora do: the
       workaround (on LDO, the RF frequency sent again) does not survive
       the switch to the OOK packet type. */
    if ((err = lr20xx_dcdc_workaround_set()) != ESP_OK) return err;
    /* No preamble and no sync: the chips are the whole signal. */
    if ((err = step_lr(lr20xx_ook_set_packet_fixed(0, (uint16_t)len, 0),
                       "SetOokPacketParams")) != ESP_OK) return err;
    if ((err = step_lr(lr20xx_ook_set_sync_none(), "SetOokSyncword")) != ESP_OK) return err;
    if ((err = lr20xx_set_pa_lf(lr.fsk_power)) != ESP_OK) return err;
    if ((err = load_tx_fifo(chips, len)) != ESP_OK) return err;
    return start_tx(len, lr.fsk_power, "OOK TX");
}

/* A session the part has lost (it restarted, or the driver reset it) is put
   back before the call that found it out does its own work. */
static esp_err_t fsk_refresh(void)
{
    heal();
    if (!lr.fsk_stale) return ESP_OK;
    lr.fsk_stale = false;
    const esp_err_t err = fsk_program();
    if (err != ESP_OK) lr.fsk_stale = true;
    return err;
}

static esp_err_t lr_fsk_receive(void)
{
    if (!lr.fsk_active) return ESP_ERR_INVALID_STATE;
    if (lr.tx_busy)     return ESP_ERR_INVALID_STATE;
    {
        const esp_err_t r = fsk_refresh();
        if (r != ESP_OK) return r;
    }
    /* Standby first: SetRx is refused in Rx, and this may be asked of a
       session that is already listening. */
    esp_err_t err = step_lr(lr20xx_set_standby(false), "SetStandby");
    if (err == ESP_OK) err = fsk_packet(fsk_rx_bytes(), lr.fsk_detect_bits);
    if (err == ESP_OK) err = fsk_arm_rx();
    return err;
}

/* Standby with the crystal running, CalibFE when the move is a big one (the
   sweep's rule), the new frequency, and Rx again: the modulation, packet and
   DC-DC settings stay as the session set them. One input only, because the
   path and its boost belong to the session's setup. */
/* LoRa receive moved in place (ls_lora_rx_retune): the FSK retune's steps on
   the LoRa session, the input never changing under it. */
static esp_err_t lr_rx_retune(uint32_t hz)
{
    if (!lr.cfg_valid || !lr.programmed || lr.fsk_active || lr.scanning || lr.tx_busy || s_exp_active ||
        lr20xx_modes_active())
        return ESP_ERR_INVALID_STATE;
    if (!ls_lora_packet_rx_hz_ok(lr_caps(), hz) || lr20xx_path_for_hz(hz) != lr20xx_path_for_hz(lr.cfg.freq_hz))
        return ESP_ERR_INVALID_ARG;
    /* Standby on the crystal, so the TCXO keeps running, the new frequency,
       receive. No front-end calibration here. On the board (2026-11-15) a
       CalibFE sent from this path, LoRa Rx then standby, was refused every
       time, with GetErrors bit 14 (reserved in datasheet rev 2.2), and the
       next setup's CalibFE at that frequency failed too, BUSY stuck high,
       until the part was reset. Ruled out: a strong signal (`lora lrprobe`
       calibrates the same 881 MHz cleanly from idle), a pending
       RXFREQ_NO_FE_CAL (ClearErrors first changed nothing), standby RC
       versus XOSC, the DC-DC workaround reset. The calibration of the last
       full configure stands; a scan reconfigures at every lease hand-back
       (every 2 s). Past ~10 MHz from it image rejection is weaker, which an
       RSSI sweep tolerates. lr_fsk_retune still calibrates on this pattern;
       not yet seen failing. */
    esp_err_t err = step_lr(lr20xx_set_standby(true), "SetStandby");
    lr.rx_mode = false;
    if (err == ESP_OK) err = step_lr(lr20xx_set_rf_frequency(hz), "SetRfFrequency");
    if (err == ESP_OK) lr.cfg.freq_hz = hz;
    /* Receive again straight from the crystal: arm_lora_rx's standby RC would
       stop the TCXO and every step would wait for it to start again. */
    if (err == ESP_OK) err = step_lr(lr20xx_clear_rx_fifo(), "ClearRxFifo");
    if (err == ESP_OK) err = step_lr(lr20xx_clear_irq(LR20XX_IRQ_ALL), "ClearIrq");
    if (err == ESP_OK) err = lr20xx_set_rx(0xFFFFFFu);
    if (err == ESP_OK) err = expect_mode(LR20XX_MODE_RX);
    lr.rx_mode = err == ESP_OK;
    return err;
}

static esp_err_t lr_fsk_retune(uint32_t hz)
{
    if (!lr.fsk_active || lr.tx_busy) return ESP_ERR_INVALID_STATE;
    if (!ls_lora_rx_range_ok(lr_caps(), hz, hz) ||
        lr20xx_path_for_hz(hz) != lr20xx_path_for_hz(lr.fsk_freq_hz))
        return ESP_ERR_INVALID_ARG;
    {
        const esp_err_t r = fsk_refresh();
        if (r != ESP_OK) return r;
    }
    esp_err_t err = step_lr(lr20xx_set_standby(true), "SetStandby");
    lr.rx_mode = false;
    const uint32_t moved = hz > lr.cal_hz ? hz - lr.cal_hz : lr.cal_hz - hz;
    if (err == ESP_OK && moved >= CALIB_FE_STEP_HZ) {
        err = lr20xx_calib_fe_hz_checked(hz, lr20xx_path_for_hz(hz));
        if (err != ESP_OK) ESP_LOGE(TAG, "CalibFE failed: %s", esp_err_to_name(err));
        if (err == ESP_OK) lr.cal_hz = hz;
    }
    if (err == ESP_OK) err = step_lr(lr20xx_set_rf_frequency(hz), "SetRfFrequency");
    if (err == ESP_OK) lr.fsk_freq_hz = hz;
    if (err == ESP_OK) err = fsk_arm_rx();
    return err;
}

/* ---- the RSSI sweep ------------------------------------------------------- */

static bool lr_scanning(void) { return lr.scanning; }
/* The sweep on the radio's own CPU (lr2021_coproc.inc). */
static void cop_scan_arm_locked(void);
static void cop_scan_stop_locked(void);
static int cop_scan_pass_locked(float *dbm, int n, bool *row_done);

/* GFSK receive on the band, planned for `n` bins on this part's own filter
   table (lr20xx_scan_plan), so a wide band takes a filter up to 3 MHz and
   far fewer looks than the SX126x's 500 kHz would need. The tune picks the
   input from the band, which never crosses from one to the other. */
static esp_err_t scan_configure(int n)
{
    lr20xx_rx_bw_t bw;
    lr20xx_scan_plan(lr.scan_min_hz, lr.scan_max_hz, n, &lr.scan_plan, &bw);
    lr.scan_plan_n = n;
    lr.scan_look = 0;
    lr.scan_bin = 0;

    /* Nothing is demodulated: the rate and deviation only have to be ones the
       part takes with this filter. */
    uint32_t rate = bw.hz / 4, dev = bw.hz / 8;
    if (rate < 600) rate = 600;
    if (dev < 600)  dev = 600;
    esp_err_t err;
    unsigned tries = 0;
    do {
        err = setup_radio(LR20XX_PKT_TYPE_GFSK, lr.scan_min_hz);
        if (err == ESP_OK)
            err = step_lr(lr20xx_gfsk_set_modulation(rate, 0, bw.index, dev), "SetGfskModulationParams");
        if (err == ESP_OK) err = lr20xx_dcdc_workaround_set();
    } while (retry_gate(tries++, err, "sweep setup"));
    if (err == ESP_OK) s_reset_seen = false;
    if (err == ESP_OK) cop_scan_arm_locked();
    return err;
}

static esp_err_t lr_scan_begin(uint32_t min_hz, uint32_t max_hz)
{
    /* The same band again is nothing to do: the waterfall asks once a frame.
       A different band while sweeping is retuned below, in place. */
    if (lr.scanning && min_hz == lr.scan_min_hz && max_hz == lr.scan_max_hz) return ESP_OK;
    if (!lr.cfg_valid || lr.fsk_active || s_exp_active || lr20xx_modes_active()) return ESP_ERR_INVALID_STATE;
    /* Never on top of a transmission. */
    if (lr.tx_busy) return ESP_ERR_INVALID_STATE;
    if (max_hz <= min_hz) return ESP_ERR_INVALID_ARG;
    /* 150-1100 MHz on the LF input, 1500-2500 MHz on the HF one. */
    if (!ls_lora_rx_range_ok(lr_caps(), min_hz, max_hz)) return ESP_ERR_INVALID_ARG;

    const bool retune = lr.scanning;
    if (!retune) lr.restore_rx = lr.rx_mode || lr.rearm;
    lr.programmed = false;
    lr.rx_mode = false;
    lr.rearm = false;
    lr.scan_min_hz = min_hz;
    lr.scan_max_hz = max_hz;

    const esp_err_t err = scan_configure(LS_LORA_SCAN_BINS);
    if (err != ESP_OK) {
        /* A first begin that fails gives LoRa the part back; a retune that
           fails ends the sweep, which does the same. */
        if (retune) (void)lr_scan_end();
        else        (void)restore_lora(lr.restore_rx);
        return err;
    }
    lr.scanning = true;
    return ESP_OK;
}

static void lr_scan_profile(ls_lora_scan_prof_t *out)
{
    if (out) *out = lr.prof;
}

/* The part's RSSI, believed only from a Stat that says it is receiving. */
/* SetCca (6.3.15) for a window, its Timeout IRQ, then GetCcaResult's peak
   at half-dB resolution (7.3.8). Under the lock, from standby on the tune. */
#define SCAN_CCA_EXTRA_US 100u
static bool s_scan_cca;
static esp_err_t scan_cca_peak(uint32_t window_us, float *peak)
{
    const uint32_t ticks = window_us * 32u;
    const uint8_t a[3] = { (uint8_t)(ticks >> 16), (uint8_t)(ticks >> 8), (uint8_t)ticks };
    esp_err_t err = lr20xx_clear_irq(LR20XX_IRQ_TIMEOUT);
    if (err == ESP_OK) err = lr20xx_write(LR20XX_OP_SET_CCA, a, sizeof a);
    const int64_t deadline = esp_timer_get_time() + window_us + 5000;
    bool done = false;
    if (err == ESP_OK) esp_rom_delay_us(window_us);
    while (err == ESP_OK && !done) {
        uint32_t irq = 0;
        err = lr20xx_get_and_clear_irq(&irq);
        done = (irq & LR20XX_IRQ_TIMEOUT) != 0;
        if (!done && esp_timer_get_time() > deadline) err = ESP_ERR_TIMEOUT;
    }
    uint8_t r[4] = {0};
    if (err == ESP_OK) err = lr20xx_read(LR20XX_OP_GET_CCA_RESULT, NULL, 0, r, sizeof r);
    if (err == ESP_OK && peak) *peak = -(float)((r[1] << 1) | ((r[3] >> 1) & 1u)) / 2.0f;
    return err;
}

static bool scan_rssi(float *dbm)
{
    return lr20xx_get_rssi_inst(dbm) == ESP_OK &&
           LR20XX_STAT_MODE(lr20xx_last_stat()) == LR20XX_MODE_RX;
}

static int lr_scan_pass(float *dbm, int n, bool *row_done)
{
    if (row_done) *row_done = false;
    if (!lr.scanning || !dbm || n <= 0) return 0;
    heal();
    if (s_reset_seen) {
        /* The part restarted: the sweep's modulation and tune went with it. */
        s_reset_seen = false;
        lr.scan_plan_n = 0;
    }
    /* A bin count the plan was not made for is planned again, once. The wide
       view is as many columns as were asked for and nothing else. */
    if (lr20xx_scan_is_wide() && n == lr20xx_scan_wide_cols()) lr.scan_plan_n = n;
    if (n != lr.scan_plan_n && scan_configure(n) != ESP_OK) return 0;
    if (!lr.scan_plan_n) return 0;       /* the wide view was refused just now */
    /* Turned off mid-sweep (lora lrchip scan off): the reset, then a host plan. */
    if (s_cop_scan && s_cop_off) { cop_scan_stop_locked(); lr.scan_plan_n = 0; return 0; }
    if (s_cop_scan) return cop_scan_pass_locked(dbm, n, row_done);

    const int looks = lr.scan_plan.looks > 0 ? lr.scan_plan.looks : 1;
    const int k = (lr.scan_look >= 0 && lr.scan_look < looks) ? lr.scan_look : 0;

    uint32_t t_standby = 0, t_tune = 0, t_rx = 0, t_settle = 0, t_rssi = 0;
    int64_t mark;
    int got = 0;
    bool failed = false;
    const int64_t pass_start = esp_timer_get_time();
    for (int i = lr.scan_bin; i < n; i++) {
        const uint32_t hz = ls_lora_scan_look_hz(lr.scan_min_hz, lr.scan_max_hz, n, i, looks, k);

        /* Standby with the crystal left running, as on the SX126x. */
        mark = esp_timer_get_time();
        if (lr20xx_set_standby(true) != ESP_OK) { failed = true; break; }
        t_standby += (uint32_t)(esp_timer_get_time() - mark);

        mark = esp_timer_get_time();
        const uint32_t moved = hz > lr.cal_hz ? hz - lr.cal_hz : lr.cal_hz - hz;
        if (moved >= CALIB_FE_STEP_HZ) {
            if (lr20xx_calib_fe_hz_checked(hz, lr20xx_path_for_hz(hz)) != ESP_OK) { failed = true; break; }
            lr.cal_hz = hz;
        }
        if (lr20xx_set_rf_frequency(hz) != ESP_OK) { failed = true; break; }
        t_tune += (uint32_t)(esp_timer_get_time() - mark);

        float v = 0;
        if (s_scan_cca && !s_low_word) {
            /* The chip's clear-channel measurement: it receives for the
               window and keeps the peak itself, so a burst anywhere in the
               window counts, not only one at the instant of a read. */
            mark = esp_timer_get_time();
            if (scan_cca_peak(lr.scan_plan.settle_us + SCAN_CCA_EXTRA_US, &v) != ESP_OK) { failed = true; break; }
            t_rssi += (uint32_t)(esp_timer_get_time() - mark);
        } else {
            mark = esp_timer_get_time();
            if (lr20xx_set_rx(0xFFFFFFu) != ESP_OK) { failed = true; break; }
            t_rx += (uint32_t)(esp_timer_get_time() - mark);

            mark = esp_timer_get_time();
            esp_rom_delay_us(lr.scan_plan.settle_us);
            t_settle += (uint32_t)(esp_timer_get_time() - mark);

            mark = esp_timer_get_time();
            if (!scan_rssi(&v)) { failed = true; break; }
            t_rssi += (uint32_t)(esp_timer_get_time() - mark);
        }

        /* The first look of a row writes; every later one keeps the peak. */
        if (k == 0 || v > dbm[i]) dbm[i] = v;
        got++;
        lr.scan_bin = i + 1;
        if (esp_timer_get_time() - pass_start >= SCAN_PASS_BUDGET_US) break;
    }

    if (got) {
        lr.prof.standby_us = t_standby / (uint32_t)got;
        lr.prof.tune_us    = t_tune    / (uint32_t)got;
        lr.prof.rx_us      = t_rx      / (uint32_t)got;
        lr.prof.settle_us  = t_settle  / (uint32_t)got;
        lr.prof.rssi_us    = t_rssi    / (uint32_t)got;
    }

    if (failed) { lr.scan_bin = 0; lr.scan_look = 0; return 0; }
    if (lr.scan_bin == n) {
        lr.scan_bin = 0;
        lr.scan_look = (k + 1) % looks;
        if (row_done) *row_done = (k + 1 == looks);
    }
    return n;
}

static int lr_scan_sweep(float *dbm, int n)
{
    if (!lr.scanning || !dbm || n <= 0) return 0;
    /* Every look of one row, the lock taken a pass at a time, as on the
       SX126x: between passes another task may use the part. */
    if (!ls_lora_hw_lock_wait()) return 0;
    lr.scan_look = 0;
    lr.scan_bin = 0;
    ls_lora_hw_unlock();
    bool done = false;
    int got = 0;
    while (!done) {
        if (!ls_lora_hw_lock_wait()) return 0;
        got = lr_scan_pass(dbm, n, &done);
        ls_lora_hw_unlock();
        if (got < n) break;
    }
    return got;
}

static esp_err_t lr_scan_end(void)
{
    if (!lr.scanning) return ESP_OK;
    lr.scanning = false;
    lr.scan_plan_n = 0;          /* the next sweep plans afresh */
    cop_scan_stop_locked();      /* NRESET clears the chip program */
    if (!lr.cfg_valid) return ESP_ERR_INVALID_STATE;
    return restore_lora(lr.restore_rx);
}

/* ---- the Mode S session, against the packet paths ------------------------ */

/* The ADS-B app takes the part from the mesh as an FSK session does, so a
   LoRa configuration may be live underneath. The session reprograms all of
   it; ending the session gives LoRa the part back as lr_fsk_end does. */
typedef esp_err_t (*session_start_fn)(const void *arg);

/* Take the part from LoRa for a Mode S or OOK session; a start refused before
   anything was sent leaves LoRa holding it, and one that failed part way
   gives it back. */
static esp_err_t session_begin(session_start_fn start, const void *arg)
{
    if (lr.fsk_active || lr.scanning || lr.tx_busy || s_exp_active || lr20xx_modes_active())
        return ESP_ERR_INVALID_STATE;
    const bool was_programmed = lr.programmed, was_rx = lr.rx_mode, was_rearm = lr.rearm;
    lr.restore_rx = was_rx || was_rearm;
    lr.programmed = false;
    lr.rx_mode = false;
    lr.rearm = false;
    const esp_err_t err = start(arg);
    if (err == ESP_ERR_INVALID_ARG || err == ESP_ERR_INVALID_STATE) {
        /* Refused before a frame went out: LoRa still holds the part. */
        lr.programmed = was_programmed;
        lr.rx_mode = was_rx;
        lr.rearm = was_rearm;
        return err;
    }
    if (err != ESP_OK) (void)restore_lora(lr.restore_rx);
    return err;
}

static esp_err_t session_end(void)
{
    const esp_err_t err = lr20xx_modes_end();
    const esp_err_t restored = restore_lora(lr.restore_rx);
    return err != ESP_OK ? err : restored;
}

static const lr20xx_zwave_channel_t US_ZWAVE[] = {
    {908420000u, 1, 19}, {908400000u, 2, 34}, {916000000u, 3, 8},
};
static esp_err_t exp_arm(void)
{
    esp_err_t err = step_ok(lr20xx_set_standby(false), "SetStandby");
    if (err == ESP_OK) err = step_ok(lr20xx_clear_rx_fifo(), "ClearRxFifo");
    zb_kept = 0;
    if (err == ESP_OK) err = step_ok(lr20xx_clear_irq(LR20XX_IRQ_ALL), "ClearIrq");
    if (err == ESP_OK && s_exp_engine == LR20XX_ENGINE_LORAMON) lora_cr_latch_clear();
    if (err == ESP_OK) err = step_ok(s_exp_engine == LR20XX_ENGINE_ZWAVE ?
                                    lr20xx_zwave_scan() : lr20xx_set_rx(0xFFFFFFu), "Experimental Rx");
    return err;
}
static esp_err_t exp_program_once(void)
{
    if (s_exp_engine == (lr20xx_engine_t)0x7F) return lr20xx_set_standby(false);   /* lrx own */
    if (s_exp_engine == LR20XX_ENGINE_ZB) {
        uint32_t hz = 2405000000u + (s_exp_channel - 11) * 5000000u;
        esp_err_t err = setup_radio(LR20XX_PKT_TYPE_OQPSK, hz);
        /* PN32, auto BW, max PHR, 32 preamble bits, unfiltered with FCS in FIFO. */
        const uint8_t params[] = {0, 0xff, 127, 0, 32, 1};
        if (err == ESP_OK) err = step_ok(lr20xx_write(LR20XX_OP_SET_OQPSK_PARAMS,
                                       params, sizeof params), "OQPSK params");
        if (err == ESP_OK) err = lr20xx_dcdc_workaround_set();
        if (err == ESP_OK) err = exp_arm();
        if (err != ESP_OK) (void)lr20xx_set_standby(false);
        return err;
    }
    if (s_exp_engine == LR20XX_ENGINE_BLE) {
        /* Advertising channels 37, 38, 39 sit at 2402, 2426, 2480 MHz. Whitening
           seeds with the channel index (bit 6 set), bit reversed: 0x53 for 37. */
        const unsigned ch = s_exp_channel;
        const uint32_t hz = ch == 37 ? 2402000000u : ch == 38 ? 2426000000u : 2480000000u;
        unsigned seed = 0x40u | ch, whit = 0;
        for (unsigned i = 0; i < 7; i++) whit |= ((seed >> i) & 1u) << (6 - i);
        esp_err_t err = setup_radio(LR20XX_PKT_TYPE_BLE, hz);
        const uint8_t mod[2] = { (uint8_t)s_exp_preset, 0xFF };
        if (err == ESP_OK) err = step_ok(lr20xx_write(LR20XX_OP_SET_BLE_MOD, mod, 2), "BLE modulation");
        const uint8_t chp[9] = { 0x00, (uint8_t)whit, 0x55, 0x55, 0x55, 0x8E, 0x89, 0xBE, 0xD6 };
        if (err == ESP_OK) err = step_ok(lr20xx_write(LR20XX_OP_SET_BLE_CHANNEL, chp, 9), "BLE channel");
        if (err == ESP_OK) err = lr20xx_dcdc_workaround_set();
        if (err == ESP_OK) err = exp_arm();
        if (err != ESP_OK) (void)lr20xx_set_standby(false);
        return err;
    }
    const bool lora = s_exp_engine == LR20XX_ENGINE_LORAMON;
    const uint32_t hz = lora ? (s_exp_preset ? 906875000u : 910525000u) :
                        s_exp_engine == LR20XX_ENGINE_ZWAVE ? 908420000u :
                        s_exp_preset == 2 ? 902600000u + s_exp_channel * 600000u :
                        902200000u + s_exp_channel * 200000u;
    esp_err_t err = setup_radio(lora ? LR20XX_PKT_TYPE_LORA :
                               s_exp_engine == LR20XX_ENGINE_ZWAVE ? LR20XX_PKT_TYPE_ZWAVE : LR20XX_PKT_TYPE_WISUN, hz);
    if (lora) {
        const uint8_t sf = s_exp_preset == 0 ? 7 : s_exp_preset == 1 ? 8 : 9;
        const uint32_t bw = s_exp_preset ? 250000u : 62500u;
        const uint8_t sync = s_exp_preset ? 0x2B : 0x12;
        const lr20xx_lora_bw_t b = lr20xx_lora_bw_nearest(bw);
        const lr20xx_side_det_t sides[] = {
            {sf+1, lr20xx_lora_ldro(sf+1, bw), 0},
            {sf+2, lr20xx_lora_ldro(sf+2, bw), 0},
            {sf+3, lr20xx_lora_ldro(sf+3, bw), 0},
        };
        const uint8_t syncs[] = {sync, sync, sync};
        if (err == ESP_OK) err = step_ok(lr20xx_lora_set_modulation(sf, b.code, 1, lr20xx_lora_ldro(sf, bw)), "LoRa modulation");
        if (err == ESP_OK) err = step_ok(lr20xx_lora_set_packet(16, 255, false, true, false), "LoRa packet");
        if (err == ESP_OK) err = step_ok(lr20xx_lora_set_syncword(sync), "LoRa sync");
        if (err == ESP_OK) err = step_ok(lr20xx_lora_side_config(sf, bw, sides, 3), "LoRa sides");
        if (err == ESP_OK) err = step_ok(lr20xx_lora_side_sync(syncs, 3), "LoRa side sync");
        if (err == ESP_OK) err = lora_wide_tolerance();
    } else if (s_exp_engine == LR20XX_ENGINE_ZWAVE) {
        if (err == ESP_OK) err = step_ok(lr20xx_zwave_params(1, lr20xx_fsk_rx_bw(200000).index, 0, 255, 0, 32, true), "Z-Wave params");
        if (err == ESP_OK) err = step_ok(lr20xx_zwave_scan_config(US_ZWAVE, 3, 0, true), "Z-Wave scan config");
    } else {
        static const uint8_t modes[] = {1, 2, 4};
        static const uint32_t widths[] = {200000, 250000, 400000};
        if (err == ESP_OK) err = step_ok(lr20xx_wisun_mode(modes[s_exp_preset], lr20xx_fsk_rx_bw(widths[s_exp_preset]).index), "Wi-SUN mode");
        if (err == ESP_OK) err = step_ok(lr20xx_wisun_packet(false, true, true, s_exp_fec, 0, 8, 24), "Wi-SUN packet");
    }
    if (err == ESP_OK) err = lr20xx_dcdc_workaround_set();
    if (err == ESP_OK) err = exp_arm();
    if (err != ESP_OK) (void)lr20xx_set_standby(false);
    return err;
}
static esp_err_t exp_program(void)
{
    esp_err_t err;
    unsigned n = 0;
    do err = exp_program_once(); while (retry_gate(n++, err, "experiment setup"));
    if (err == ESP_OK) s_reset_seen = false;
    return err;
}
static esp_err_t exp_begin_locked(lr20xx_engine_t engine, unsigned preset, unsigned channel, unsigned fec)
{
    /* Not an LR2021 (an SX126x socket, or an LR2012/LR2022 without the engines): not a state, a fact. */
    if (!s_bound || !s_info.lr2021) return ESP_ERR_NOT_SUPPORTED;
    if (s_exp_active || lr.fsk_active || lr.scanning || lr.tx_busy || lr20xx_modes_active())
        return ESP_ERR_INVALID_STATE;
    lr.restore_rx = lr.rx_mode || lr.rearm;
    lr.programmed = lr.rx_mode = lr.rearm = false;
    s_exp_reset = false;
    s_exp_engine = engine; s_exp_preset = preset; s_exp_channel = channel; s_exp_fec = fec;
    const esp_err_t err = exp_program();
    s_exp_active = err == ESP_OK;
    if (err != ESP_OK) (void)restore_lora(lr.restore_rx);
    return err;
}
esp_err_t lr20xx_exp_begin(lr20xx_engine_t engine, unsigned preset, unsigned channel, unsigned fec)
{
    if (engine == LR20XX_ENGINE_BLE) {
        if (preset > 3 || channel < 37 || channel > 39) return ESP_ERR_INVALID_ARG;
    } else
    if (engine > LR20XX_ENGINE_WISUN || preset > 2 || channel > (engine == LR20XX_ENGINE_WISUN && preset == 2 ? 41u : 128u) || fec > 3) return ESP_ERR_INVALID_ARG;
    LOCKED_RET(esp_err_t, exp_begin_locked(engine, preset, channel, fec));
}
static int exp_poll_locked(uint8_t *buf, size_t size, lr20xx_engine_packet_t *out, int64_t *rx_us)
{
    if (!s_exp_active || !buf || !size || !out) return -1;
    heal();
    lr20xx_status_t st;
    if (lr20xx_get_status(&st) != ESP_OK || !lr20xx_stat_plausible(st.stat)) return -1;
    if (s_exp_reset || take_reset(st.stat)) {
        s_exp_reset = true;
        if (exp_program() != ESP_OK) return -1;
        s_exp_reset = false;
        return 0;
    }
    if (!(st.irq & LR20XX_IRQ_RX_DONE)) {
        if (st.irq) (void)lr20xx_clear_irq(st.irq);
        if (LR20XX_STAT_MODE(st.stat) != LR20XX_MODE_RX) return exp_arm() == ESP_OK ? 0 : -1;
        return 0;
    }
    if ((st.irq & LR20XX_IRQ_LEN_ERROR) ||
        (s_exp_engine != LR20XX_ENGINE_ZB && (st.irq & LR20XX_IRQ_CRC_ERROR))) {
        (void)exp_arm(); return -1;
    }
    if (rx_us) *rx_us = esp_timer_get_time();
    esp_err_t err;
    uint16_t zb_level = 0;
    memset(out, 0, sizeof(*out));
    if (s_exp_engine == LR20XX_ENGINE_LORAMON) {
        lr20xx_lora_pkt_status_t p;
        err = lr20xx_get_lora_packet_status(&p);
        if (err == ESP_OK) {
            out->length = p.length; out->rssi_dbm = p.rssi_dbm; out->snr_db = p.snr_db;
            out->cr = p.cr; out->detector = p.detector; out->fei_hz = p.fei_hz;
        }
    } else if (s_exp_engine == LR20XX_ENGINE_ZB) {
        uint8_t d[7];
        /* A later RxDone must stay latched while these bytes are drained. */
        err = lr20xx_clear_irq(st.irq);
        if (err == ESP_OK) err = read_locked(LR20XX_OP_GET_OQPSK_STATUS, NULL, 0, d, sizeof d);
        if (err == ESP_OK && !read_stat_ok()) err = ESP_ERR_INVALID_RESPONSE;
        if (err == ESP_OK) {
            out->length = (uint16_t)((d[1] << 8) | d[2]);
            if (d[0] != out->length || out->length < 2 || out->length > 127)
                err = ESP_ERR_INVALID_SIZE;
            /* Only the newest PHR survives a missed IRQ, and an ACK follows the
               frame it answers within half a millisecond. Hand over all the
               FIFO holds: zb_receive splits it on the FCS (ls_154_split). */
            if (err == ESP_OK) err = get_rx_fifo_level_locked(&zb_level);
            if (err == ESP_OK && !zb_level) return 0;   /* drained with the frame before it */
            if (err == ESP_OK && zb_level > size) err = ESP_ERR_INVALID_SIZE;
            out->rssi_dbm = -((int)d[3] * 2 + ((d[5] >> 2) & 1)) * 0.5f;
            out->snr_db = d[6] * 0.25f;  /* OQPSK LQI */
        }
    } else if (s_exp_engine == LR20XX_ENGINE_BLE) {
        uint8_t d[6] = {0};
        err = lr20xx_read(LR20XX_OP_GET_BLE_STATUS, NULL, 0, d, sizeof d);
        if (err == ESP_OK && !read_stat_ok()) err = ESP_ERR_INVALID_RESPONSE;
        if (err == ESP_OK) {
            out->length = (uint16_t)((d[0] << 8) | d[1]);
            out->rssi_dbm = -(float)(((unsigned)d[2] << 1) | (d[4] >> 2 & 1u)) / 2.0f;
            out->snr_db = (float)d[5] / 4.0f;   /* LQI, 0.25 dB steps */
        }
    } else err = lr20xx_engine_status(s_exp_engine == LR20XX_ENGINE_WISUN, out);
    int n = -1;
    if (err == ESP_OK) {
        /* The DMA FIFO is 256 bytes. Longer Wi-SUN PSDUs are counted with
           their PHR, then dropped; they must not be parsed as complete MACs. */
        if (s_exp_engine == LR20XX_ENGINE_ZB) {
            if (lr20xx_read_rx_fifo(buf, zb_level) == ESP_OK) n = zb_level;
        } else if (out->length > size || out->length > 255) n = -2;
        else if (out->length && lr20xx_read_rx_fifo(buf, out->length) == ESP_OK) n = out->length;
    }
    if (s_exp_engine == LR20XX_ENGINE_ZB && n > 0) return n;
    if (exp_arm() != ESP_OK) return -1;
    return n;
}
int lr20xx_exp_poll(uint8_t *buf, size_t size, lr20xx_engine_packet_t *out)
{ LOCKED_RET(int, s_exp_engine == LR20XX_ENGINE_ZB ? -1 : exp_poll_locked(buf, size, out, NULL)); }
static esp_err_t exp_end_locked(void)
{
    esp_err_t err = ESP_OK;
    if (s_exp_active) {
        err = lr20xx_set_standby(false);
        (void)lr20xx_clear_irq(LR20XX_IRQ_ALL); (void)lr20xx_clear_rx_fifo();
        s_exp_active = false;
        const esp_err_t restored = restore_lora(lr.restore_rx);
        if (err == ESP_OK) err = restored;
    }
    return err;
}
esp_err_t lr20xx_exp_end(void)
{
    LOCKED_RET(esp_err_t, s_exp_active && s_exp_engine == LR20XX_ENGINE_ZB ?
               ESP_ERR_INVALID_STATE : exp_end_locked());
}

typedef struct { uint32_t freq_hz; int gain_step; } modes_args_t;

static esp_err_t modes_start(const void *arg)
{
    const modes_args_t *a = arg;
    air_rx=(air_stats_t){0};
    if (air_request && s_bound && s_info.lr2021 && s_info.fw_major==1 && s_info.fw_minor==24 &&
        lr.cfg_valid && a->freq_hz==1090000000u && a->gain_step>=0 && a->gain_step<=LR20XX_MODES_GAIN_MAX) {
        if (air_start_locked()==ESP_OK) air_rx.mode=air_request;
        else {
            air_rx.faults++;
            s_recovered=false;
            esp_err_t reset=recover_locked("chip air fallback");
            if (reset!=ESP_OK) return reset;
        }
    }
    esp_err_t err=lr20xx_modes_begin(a->freq_hz,a->gain_step);
    if (err!=ESP_OK && air_rx.mode) {
        s_recovered=false;
        (void)recover_locked("chip air setup failed");
        air_rx.mode=0;
    }
    return err;
}

static esp_err_t lr_modes_begin(uint32_t freq_hz, int gain_step)
{
    const modes_args_t a = { freq_hz, gain_step };
    return session_begin(modes_start, &a);
}

static bool lr_modes_active(void) { return lr20xx_modes_active() && !lr20xx_ook_rx_active(); }

static int lr_modes_poll(uint8_t *buf, size_t size, float *rssi_dbm)
{
    if (!lr_modes_active()) return -1;
    int64_t start=esp_timer_get_time();
    int n=lr20xx_modes_poll(buf,size,rssi_dbm);
    air_rx.poll_us+=(uint32_t)(esp_timer_get_time()-start);
    air_rx.polls++;
    return n;
}
static esp_err_t lr_modes_set_gain(int gain_step) { return lr20xx_modes_set_gain(gain_step); }

static esp_err_t lr_modes_end(void)
{
    if (!lr_modes_active()) return ESP_OK;
    if (!air_rx.mode) return session_end();
    esp_err_t end=lr20xx_modes_end();
    esp_err_t restored=air_restore_locked(lr.restore_rx);
    return end==ESP_OK ? restored : end;
}

static esp_err_t ook_start(const void *arg)
{
    const ls_ook_cfg_t *c = arg;
    const lr20xx_ook_rx_cfg_t r = {
        .freq_hz = c->freq_hz,
        .bitrate_bps = c->bitrate,
        .rx_bw_hz = c->bandwidth_hz,
        .pattern = c->pattern,
        .pattern_bits = c->pattern_bits,
        .repeats = c->repeats,
        .frame_bytes = c->frame_bytes,
        .gain_step = c->gain_step,
        .boost = c->boost,
    };
    return lr20xx_ook_rx_begin(&r);
}

static esp_err_t lr_ook_begin(const ls_ook_cfg_t *cfg)
{
    if (!cfg) return ESP_ERR_INVALID_ARG;
    return session_begin(ook_start, cfg);
}

static bool lr_ook_active(void) { return lr20xx_ook_rx_active(); }

static int lr_ook_poll(uint8_t *buf, size_t size, float *rssi_dbm)
{ return lr_ook_active() ? lr20xx_modes_poll(buf, size, rssi_dbm) : -1; }

static esp_err_t lr_ook_end(void)
{
    return lr_ook_active() ? session_end() : ESP_OK;
}
static esp_err_t lr_modes_tuning(ls_lora_modes_tuning_t *out)
{
    lr20xx_modes_tuning_t t;
    const esp_err_t err = lr20xx_modes_tuning(&t);
    if (err == ESP_OK && out) {
        out->gain_step = t.gain_step;
        out->boost = t.boost;
        out->rx_bw_hz = t.rx_bw_hz;
        out->thresh_override = t.thresh_override;
        out->thresh_level = t.thresh_level;
    }
    return err;
}
static esp_err_t lr_modes_set_boost(int boost) { return lr20xx_modes_set_boost(boost); }
static esp_err_t lr_modes_set_bw(uint32_t hz, uint32_t *chosen) { return lr20xx_modes_set_rx_bw(hz, chosen); }
static esp_err_t lr_modes_set_thresh(int level_db, bool automatic)
{
    return automatic ? lr20xx_modes_clear_threshold() : lr20xx_modes_set_threshold(level_db);
}
static esp_err_t lr_modes_read_thresh(int *raw) { return lr20xx_modes_read_threshold(raw); }

static void lr_diagnostics(void)
{
    /* Gather with the bus held, print with it free: a console that is slow to
       drain must not stall the Mode S session's polls behind a printf. */
    if (!ls_lora_hw_lock_wait()) { (void)lr_busy(); return; }
    const bool experimental = s_exp_active;
    const bool session = lr20xx_modes_active() || experimental;
    lr20xx_status_t st = { 0, 0 };
    const esp_err_t err = lr20xx_get_status(&st);
    /* GetStatus clears the reset source, and the session's poll is what reads
       it. If it was set, the poll must still see it. */
    if (session && err == ESP_OK && LR20XX_STAT_RESET_SRC(st.stat) != 0) {
        if (experimental) s_exp_reset = true;
        else ms.reset_seen = true;
    }
    uint8_t major = s_info.fw_major, minor = s_info.fw_minor;
    esp_err_t verr = ESP_OK, eerr = ESP_OK;
    uint16_t errors = 0;
    lr20xx_modes_stats_t mstat;
    lr20xx_modes_stats(&mstat);
    lr20xx_modes_tuning_t tune = { 0, 0, 0, false, 0 };
    if (session) (void)lr20xx_modes_tuning(&tune);
    if (err == ESP_OK && !session) {
        verr = lr20xx_get_version(&major, &minor);
        eerr = lr20xx_get_errors(&errors);
    }
    const int busy = ls_lora_hw_busy_level();
    const ls_lora_cfg_t cfg = lr.cfg;
    /* Read only, never ResetRxStats, and not asked of a part that has just
       restarted: it has no packet type to count in. */
    lr20xx_gfsk_rx_stats_t fstat = { 0 };
    esp_err_t ferr = ESP_ERR_INVALID_STATE;
    if (err == ESP_OK && !session && lr.fsk_active && !lr.tx_busy &&
        LR20XX_STAT_RESET_SRC(st.stat) == 0)
        ferr = lr20xx_get_gfsk_rx_stats(&fstat);
    const bool cfg_valid = lr.cfg_valid, programmed = lr.programmed, rx = lr.rx_mode;
    const bool fsk = lr.fsk_active, scanning = lr.scanning, tx = lr.tx_busy;
    const bool stream = lr.fsk_stream;
    ls_lora_hw_unlock();

    if (err != ESP_OK) {
        printf("lora: GetStatus failed: %s\n", esp_err_to_name(err));
        return;
    }
    if (experimental) {
        LS_PRINTF(fmt_ls_lora_lr20xx_lora_lr2021_experiment_receive, "lora: LR2021 experiment receive session, stat=0x%04X irq=0x%08lX busy=%d\n",
               (unsigned)st.stat, (unsigned long)st.irq, busy);
        return;
    }
    if (session) {
        /* The session owns the part. Version, error and register reads are not
           sent: the version is the one read at start-up, and nothing here
           changes the chip's state. */
        LS_PRINTF(fmt_ls_lora_lr20xx_lora_fw_read_at, "lora: %s FW %u.%u (read at start) stat=0x%04X mode=%u cmd=%u reset-src=%u"
               " irq-pending=%u irq=0x%08lX busy=%d\n",
               lr_name(), (unsigned)major, (unsigned)minor, (unsigned)st.stat,
               (unsigned)LR20XX_STAT_MODE(st.stat), (unsigned)LR20XX_STAT_CMD(st.stat),
               (unsigned)LR20XX_STAT_RESET_SRC(st.stat), (unsigned)LR20XX_STAT_IRQ(st.stat),
               (unsigned long)st.irq, busy);
        LS_PRINTF(fmt_ls_lora_lr20xx_lora_session_active_only, "lora: %s session active - only GetStatus was sent; the chip's error word"
               " and version are not re-read so the session is not disturbed\n",
               lr20xx_ook_rx_active() ? "OOK" : "Mode S");
    } else {
        LS_PRINTF(fmt_ls_lora_lr20xx_lora_fw_stat_0x, "lora: %s FW %u.%u%s stat=0x%04X mode=%u cmd=%u reset-src=%u irq-pending=%u"
               " irq=0x%08lX errors=0x%04X%s busy=%d\n",
               lr_name(), (unsigned)major, (unsigned)minor, verr == ESP_OK ? "" : "(read failed)",
               (unsigned)st.stat, (unsigned)LR20XX_STAT_MODE(st.stat),
               (unsigned)LR20XX_STAT_CMD(st.stat), (unsigned)LR20XX_STAT_RESET_SRC(st.stat),
               (unsigned)LR20XX_STAT_IRQ(st.stat), (unsigned long)st.irq, (unsigned)errors,
               eerr == ESP_OK ? "" : "(read failed)", busy);
    }
    fputs(LS_TEXT(msg_ls_lora_lr20xx_lora_lr20xx_backend_lora, "lora: LR20xx backend: LoRa packets, FSK sessions, the RSSI sweep and a"
           " receive-only Mode S session. Transmit is on the LF path below 1 GHz only."
           " The IRQ word is polled over SPI.\n"), stdout);
    if (cfg_valid)
        LS_PRINTF(fmt_ls_lora_lr20xx_lora_lora_mhz_sf, "lora: LoRa %.4f MHz SF%u BW%lu CR4/%u %+d dBm sync 0x%02X: %s%s\n",
               cfg.freq_hz / 1e6, (unsigned)cfg.sf, (unsigned long)cfg.bw_hz, (unsigned)cfg.cr,
               (int)cfg.power_dbm, (unsigned)cfg.sync_word,
               tx ? "transmitting" : rx ? "receiving" : "idle",
               programmed ? "" : ", reprogrammed on next use");
    else
        printf("lora: LoRa not configured\n");
    if (fsk) printf("lora: FSK %s active\n", stream ? "stream" : "session");
    if (fsk && ferr == ESP_OK)
        LS_PRINTF(fmt_ls_lora_lr20xx_lora_fsk_rx_stats, "lora: FSK rx stats: received=%u crc=%u length=%u preamble=%u sync-ok=%u"
               " sync-fail=%u timeout=%u\n", (unsigned)fstat.received, (unsigned)fstat.crc_errors,
               (unsigned)fstat.length_errors, (unsigned)fstat.preamble_detections,
               (unsigned)fstat.sync_ok, (unsigned)fstat.sync_fail, (unsigned)fstat.timeouts);
    if (scanning) printf("lora: sweep active\n");
    if (session) {
        LS_PRINTF(fmt_ls_lora_lr20xx_lora_session_on_polls, "lora: %s session on: polls=%lu frames=%lu rearms=%lu resets=%lu"
               " overflows=%lu chip-errors=%lu cmd-errors=%lu bus-errors=%lu\n",
               lr20xx_ook_rx_active() ? "OOK" : "Mode S", (unsigned long)mstat.polls, (unsigned long)mstat.frames, (unsigned long)mstat.rearms,
               (unsigned long)mstat.resets, (unsigned long)mstat.overflows,
               (unsigned long)mstat.chip_errors, (unsigned long)mstat.cmd_errors, (unsigned long)mstat.bus_errors);
        if (mstat.refused_op)
            LS_PRINTF(fmt_ls_lora_lr20xx_lora_session_refused_op, "lora: last command the part refused: 0x%04X %s\n",
                      (unsigned)mstat.refused_op, op_name(mstat.refused_op));
        LS_PRINTF(fmt_ls_lora_lr20xx_lora_mode_s_tuning, "lora: Mode S tuning: gain step %d%s, boost %d, rx bw %lu Hz, detection threshold %s",
               tune.gain_step, tune.gain_step == 0 ? " (AGC)" : "", tune.boost,
               (unsigned long)tune.rx_bw_hz, tune.thresh_override ? "override" : "chip's own");
        if (tune.thresh_override) printf(" %d dB", tune.thresh_level);
        printf("\n");
    }
}

/* Strict unsigned parsing: reject signs, whitespace, overflow and trailing text. */
static bool probe_number(const char *s, uint32_t limit, uint32_t *out);

/* `lora lrgain read [n]`: the receive gain the LR2021 is using now, from the
   lr2021-sdr research (research/agc-readback; on a board, the step matched a
   forced step for all 13 in LoRa RX). 0xF30154 bits 23:20 are the step in use
   (1..13) and 19:16 the manual setting (0 = AGC); 0xF3012C bits 26:18 the
   step's gain value (139 at step 13 down to 16 at step 1, LoRa RX only; under
   the FSK setup the I/Q routes use it reads otherwise); 0xF301A8 bits 26:18
   the instantaneous RSSI, dBm = -raw/2. Valid only while receiving. No dB per
   step has been measured yet, so none is claimed. A running I/Q stream holds
   the radio for its whole session: then this says so instead of waiting. */
static int gain_read_command(int argc, char **argv)
{
    uint32_t n = 1;
    if (argc > 4 || (argc == 4 && (!probe_number(argv[3], 50, &n) || !n))) {
        puts("usage: lora lrgain read [1..50]");
        return 1;
    }
    for (uint32_t i = 0; i < n; i++) {
        if (i) vTaskDelay(pdMS_TO_TICKS(20));
        if (!ls_lora_hw_try_lock()) { puts("lrgain: an I/Q stream holds the radio; ask again when it stops"); return 1; }
        uint32_t agc = 0, value = 0, rssi = 0;
        esp_err_t e = lr20xx_read_reg32(0xF30154u, &agc);
        if (e == ESP_OK) e = lr20xx_read_reg32(0xF3012Cu, &value);
        if (e == ESP_OK) e = lr20xx_read_reg32(0xF301A8u, &rssi);
        const uint16_t stat = lr20xx_last_stat();
        ls_lora_hw_unlock();
        if (e != ESP_OK) { printf("lrgain: read failed: %s\n", esp_err_to_name(e)); return 1; }
        const unsigned step = agc >> 20 & 15u, manual = agc >> 16 & 15u;
        const unsigned value9 = value >> 18 & 0x1FFu, rssi9 = rssi >> 18 & 0x1FFu;
        const bool rx = LR20XX_STAT_MODE(stat) == LR20XX_MODE_RX;
        printf("lrgain: step %u of 13 (%s), gain value %u, RSSI %.1f dBm%s\n", step,
               manual ? "manual" : "AGC", value9, -(double)rssi9 / 2, rx ? "" : "  (not receiving: not valid)");
    }
    return 0;
}

static bool probe_number(const char *s, uint32_t limit, uint32_t *out)
{
    if (!s || *s < '0' || *s > '9') return false;
    char *end;
    errno = 0;
    unsigned long v = strtoul(s, &end, 0);
    if (errno || end == s || *end || v > limit) return false;
    *out = (uint32_t)v;
    return true;
}

LR_CMD memory_probe_command(int argc, char **argv)
{
    uint32_t addr = 0, count = 1;
    if (argc < 3 || argc > 4 || !probe_number(argv[2], 0xFFFFFCu, &addr) ||
        (addr & 3u) || (argc == 4 && !probe_number(argv[3], 16, &count)) ||
        count == 0 || addr > 0x1000000u - count * 4u) {
        puts(LS_TEXT(msg_ls_lora_lr20xx_usage_lora_lrmem_aligned, "usage: lora lrmem <aligned address, e.g. 0x800FF8> [words 1..16]"));
        return 1;
    }
    /* One command/response pair per word, holding the bus across the bounded
       snapshot. No reset, standby, memory write, or automatic retry. Printing
       happens after unlock. These sequential words are not an atomic IQ capture. */
    uint32_t words[16];
    unsigned done = 0;
    if (!ls_lora_hw_lock_wait()) return lr_busy();
    esp_err_t err = s_bound ? ESP_OK : ESP_ERR_INVALID_STATE;
    while (err == ESP_OK && done < count) {
        err = lr20xx_read_reg32(addr + done * 4u, &words[done]);
        if (err == ESP_OK) done++;
    }
    ls_lora_hw_unlock();
    for (unsigned i = 0; i < done; i++)
        printf("lrmem: 0x%06lX 0x%08lX\n", (unsigned long)(addr + i * 4u), (unsigned long)words[i]);
    printf("lrmem: words=%u requested=%lu result=%s\n", done, (unsigned long)count, esp_err_to_name(err));
    return err == ESP_OK ? 0 : 1;
}

/* Assembled from a small ARC test routine. The result word starts at zero;
   only the ARC routine computes and writes 0x373F373F there. */
static const uint32_t pram_proof[25] = {
    0x600DB002u, 0x00000001u, 0x00101010u, 0x00000000u,
    0x0F80200Au, 0x10600010u, 0x0F80210Au, 0x9BDF1357u,
    0x0F80220Au, 0xACE02468u, 0x00812107u, 0x00401800u,
    0x0080204Au, 0x07C02020u
};

static esp_err_t proof_write(uint32_t addr, uint32_t value)
{
    esp_err_t err = lr20xx_write_reg32(addr, value);
    if (err == ESP_OK) err = lr20xx_check_last_ok();
    return err;
}

LR_CMD pram_proof_command(int argc)
{
    if (argc != 2) { puts("usage: lora lrproof"); return 1; }
    uint32_t saved[25], marker = 0, observed = 0, recovered_signature = 0;
    const char *phase = "preflight";
    esp_err_t restore = ESP_OK, recovery = ESP_OK;
    if (!ls_lora_hw_lock_wait()) return lr_busy();
    /* This proof is tied to the inspected 1.24 ROM and the ordinary LoRa
       owner. Never disturb a transmit, scanner, or alternate modem session. */
    esp_err_t err = s_bound && s_info.lr2021 && s_info.fw_major == 1 &&
        s_info.fw_minor == 24 && lr.cfg_valid && !lr.tx_busy && !lr.scanning &&
        !lr.fsk_active && !ms.active && !s_exp_active ? ESP_OK : ESP_ERR_INVALID_STATE;
    const bool rx = lr.rx_mode || lr.rearm;
    if (err == ESP_OK) err = lr20xx_read_reg32(0x800FF8u, &marker);
    if (err == ESP_OK && marker == 0x600DB002u) err = ESP_ERR_INVALID_STATE;
    /* Also refuse a live uploaded header even if it did not set vendor magic. */
    for (unsigned i = 0; err == ESP_OK && i < 25; i++)
        err = lr20xx_read_reg32(0x801000u + 4u * i, &saved[i]);
    if (err == ESP_OK && saved[0] == 0x600DB002u) err = ESP_ERR_INVALID_STATE;
    bool touched = false, mapped = false;
    if (err == ESP_OK) {
        touched = true;
        err = step_ok(lr20xx_set_standby(false), "PRAM proof standby");
    }
    phase = "upload";
    for (unsigned i = 0; err == ESP_OK && i < 25; i++)
        err = proof_write(0x801000u + 4u * i, pram_proof[i]);
    if (err == ESP_OK) phase = "verify";
    for (unsigned i = 0; err == ESP_OK && i < 25; i++) {
        uint32_t value = 0;
        err = lr20xx_read_reg32(0x801000u + 4u * i, &value);
        if (err == ESP_OK && value != pram_proof[i]) err = ESP_ERR_INVALID_RESPONSE;
    }
    if (err == ESP_OK) {
        phase = "execute";
        const uint8_t enable = 0;
        err = lr20xx_write(0x012D, &enable, 1);
        mapped = err == ESP_OK;
        if (err == ESP_OK) err = lr20xx_check_last_ok();
    }
    if (err == ESP_OK) { phase = "result"; err = lr20xx_read_reg32(0x101060u, &observed); }
    if (err == ESP_OK && observed != 0x373F373Fu) err = ESP_ERR_INVALID_RESPONSE;
    if (touched) {
        /* Remove the executable header first, then restore every saved word.
           Reset clears the ROM's patch pointers and instruction mapping. */
        for (unsigned i = 0; restore == ESP_OK && i < 25; i++)
            restore = proof_write((mapped ? 0x101000u : 0x801000u) + 4u * i, saved[i]);
        s_recovered = false;
        recovery = recover_locked("PRAM execution proof finished");
        /* A wedged core may only accept the rollback after NRESET. */
        if (recovery == ESP_OK) {
            if (restore != ESP_OK) (void)lr20xx_read_reg32(0x801060u, &recovered_signature);
            /* NRESET does not retain this SRAM reliably. Restore again using
               the reset mapping, then verify the final byte-for-byte state. */
            restore = ESP_OK;
            for (unsigned i = 0; restore == ESP_OK && i < 25; i++)
                restore = proof_write(0x801000u + 4u * i, saved[i]);
            for (unsigned i = 0; restore == ESP_OK && i < 25; i++) {
                uint32_t value = 0;
                restore = lr20xx_read_reg32(0x801000u + 4u * i, &value);
                if (restore == ESP_OK && value != saved[i]) restore = ESP_ERR_INVALID_RESPONSE;
            }
        }
        if (recovery == ESP_OK) {
            lr.rearm = false;
            recovery = program_lora();
            if (recovery == ESP_OK && rx) recovery = lr_receive();
        }
    }
    ls_lora_hw_unlock();
    LS_PRINTF(fmt_ls_lora_lr20xx_lrproof_signature_0x_expected, "lrproof: signature=0x%08lX expected=0x373F373F result=%s restore=%s recovery=%s\n",
           (unsigned long)observed, esp_err_to_name(err), esp_err_to_name(restore), esp_err_to_name(recovery));
    LS_PRINTF(fmt_ls_lora_lr20xx_lrproof_phase_post_reset, "lrproof: phase=%s post-reset-signature=0x%08lX\n", phase, (unsigned long)recovered_signature);
    return err == ESP_OK && restore == ESP_OK && recovery == ESP_OK ? 0 : 1;
}

/* FW 1.24's 0x0290 group configures a finite internal signal capture.
   Source 2 is consumed as signed halfword pairs by ROM routine 0x6E50.
   Its signal meaning and sample clock still require RF validation. */
esp_err_t lr20xx_capture_source2(uint32_t *captured, uint32_t *saved,
                               size_t capacity, lr20xx_capture_result_t *out)
{
    if (!out) return ESP_ERR_INVALID_ARG;
    memset(out, 0, sizeof(*out));
    out->phase = "arguments";
    out->capture_error = ESP_ERR_INVALID_ARG;
    const uintptr_t a = (uintptr_t)captured, b = (uintptr_t)saved;
    if (!captured || !saved || capacity < LR20XX_CAPTURE_WORDS ||
        (a > b ? a - b : b - a) < LR20XX_CAPTURE_WORDS * sizeof(uint32_t))
        return ESP_ERR_INVALID_ARG;
    const int64_t started = esp_timer_get_time();
    uint32_t status = 0, magic = 0;
    unsigned done = 0, count = 0;
    esp_err_t restore = ESP_OK, recovery = ESP_OK;
    const char *phase = "preflight";
    esp_err_t err = !ls_lora_hw_lock_live() ? ESP_ERR_TIMEOUT : s_bound && s_info.lr2021 && s_info.fw_major == 1 &&
        s_info.fw_minor == 24 && lr.cfg_valid && !lr.tx_busy && !lr.scanning &&
        !lr.fsk_active && !ms.active && !s_exp_active ? ESP_OK : ESP_ERR_INVALID_STATE;
    const bool rx = lr.rx_mode || lr.rearm;
    const uint32_t hz = lr.cfg.freq_hz;
    const uint32_t bw = lr.cfg.bw_hz;
    /* HackRF tone sweeps established 4*BW and positive spectral orientation
       for these profiles on FW1.24. Do not extrapolate unknown settings. */
    const uint32_t rate = hz == 910525000u && lr.cfg.sf == 7 &&
        (bw == 31250 || bw == 62500 || bw == 125000 || bw == 250000) ? bw * 4 : 0;
    if (err == ESP_OK) err = lr20xx_read_reg32(0x800FF8u, &magic);
    if (err == ESP_OK && magic == 0x600DB002u) err = ESP_ERR_INVALID_STATE;
    for (unsigned i = 0; err == ESP_OK && i < 256; i++)
        err = lr20xx_read_reg32(0x802000u + 4u * i, &saved[i]);
    bool touched = false;
    if (err == ESP_OK) {
        touched = true;
        phase = "standby";
        err = step_ok(lr20xx_set_standby(false), "capture standby");
    }
    if (err == ESP_OK) {
        /* Keep current modem settings (FF), mode=2, source=2, bank=4
           (offset 0x2000), no delay, last word index=255, no extra IRQ. */
        const uint8_t args[] = {0xFF, 0, 0, 0, 0, 0x92, 0, 0, 0, 0xFF, 0};
        phase = "configure";
        err = step_ok(lr20xx_write(0x0290, args, sizeof(args)), "capture configuration");
    }
    if (err == ESP_OK) { phase = "trigger"; err = arm_lora_rx(); }
    if (err == ESP_OK) {
        phase = "completion";
        const int64_t deadline = esp_timer_get_time() + 100000;
        do {
            err = lr20xx_read_reg32(0xF30054u, &status);
            if (err != ESP_OK || (status & 0x03000000u) == 0x03000000u) break;
            vTaskDelay(pdMS_TO_TICKS(1));
        } while (esp_timer_get_time() < deadline);
        if (err == ESP_OK && (status & 0x03000000u) != 0x03000000u) err = ESP_ERR_TIMEOUT;
    }
    if (err == ESP_OK) { phase = "stop"; err = step_ok(lr20xx_set_standby(false), "capture stop"); }
    if (err == ESP_OK) {
        uint8_t bytes[2] = {0};
        phase = "length";
        err = lr20xx_read(0x0291, NULL, 0, bytes, sizeof(bytes));
        if (err == ESP_OK && !read_stat_ok()) err = ESP_ERR_INVALID_RESPONSE;
        count = ((unsigned)bytes[0] << 8) | bytes[1];
        if (err == ESP_OK && count != 1024) err = ESP_ERR_INVALID_SIZE;
    }
    if (err == ESP_OK) phase = "readback";
    while (err == ESP_OK && done < 256) {
        err = lr20xx_read_reg32(0x802000u + 4u * done, &captured[done]);
        if (err == ESP_OK) done++;
    }
    if (touched) {
        s_recovered = false;
        recovery = recover_locked("finite capture finished");
        if (recovery == ESP_OK) {
            for (unsigned i = 0; restore == ESP_OK && i < 256; i++)
                restore = proof_write(0x802000u + 4u * i, saved[i]);
            for (unsigned i = 0; restore == ESP_OK && i < 256; i++) {
                uint32_t check = 0;
                restore = lr20xx_read_reg32(0x802000u + 4u * i, &check);
                if (restore == ESP_OK && check != saved[i]) restore = ESP_ERR_INVALID_RESPONSE;
            }
            lr.rearm = false;
            recovery = program_lora();
            if (recovery == ESP_OK && rx) recovery = lr_receive();
        } else restore = ESP_ERR_INVALID_STATE;
    }
    ls_lora_hw_unlock();
    *out = (lr20xx_capture_result_t) {
        .frequency_hz = hz, .status = status, .bytes = count, .words = done,
        .bandwidth_hz = bw, .sample_rate_hz = rate,
        .elapsed_us = esp_timer_get_time() - started, .phase = phase,
        .capture_error = err, .restore_error = restore, .recovery_error = recovery
    };
    return err != ESP_OK ? err : restore != ESP_OK ? restore : recovery;
}

LR_CMD capture_probe_command(int argc)
{
    if (argc != 2) { puts("usage: lora lrcap"); return 1; }
    uint32_t *saved = malloc(2u * 1024u);
    if (!saved) { puts("lrcap: allocation failed"); return 1; }
    uint32_t *captured = saved + 256;
    lr20xx_capture_result_t result;
    const esp_err_t err = lr20xx_capture_source2(captured, saved, 256, &result);
    printf("lrcap-meta: bw=%lu sample_rate=%lu iq=%u\n", (unsigned long)result.bandwidth_hz,
           (unsigned long)result.sample_rate_hz, result.sample_rate_hz ? 1u : 0u);
    for (unsigned i = 0; i < result.words; i++)
        printf("lrcap: %03u 0x%08lX\n", i, (unsigned long)captured[i]);
    LS_PRINTF(fmt_ls_lora_lr20xx_lrcap_source_2_hz, "lrcap: source=2 hz=%lu status=0x%08lX bytes=%u words=%u phase=%s result=%s restore=%s recovery=%s\n",
           (unsigned long)result.frequency_hz, (unsigned long)result.status,
           result.bytes, result.words, result.phase, esp_err_to_name(result.capture_error),
           esp_err_to_name(result.restore_error), esp_err_to_name(result.recovery_error));
    free(saved);
    return err == ESP_OK ? 0 : 1;
}

/* Experimental session setting. No register changes outside exclusive capture. */
static unsigned s_iq_fifo_capacity = 1024;
static esp_err_t iq_fifo_verify(void)
{
    uint32_t base = 0, size = 0;
    esp_err_t e = lr20xx_read_reg32(0xF30028u, &base);
    if (e == ESP_OK) e = lr20xx_read_reg32(0xF30030u, &size);
    /* ROM 1.24 reads the base back as a RAM offset, dropping bit 23. */
    if (e == ESP_OK && ((base != 0x804400u && base != 0x4400u) || size != 0x3E8u))
        e = ESP_ERR_INVALID_RESPONSE;
    return e;
}

/* The dedicated capture task reserves notification index 0 for this one-shot
   timer. Keep both timer-deadline and ISR-fire timestamps so field logs can
   distinguish a late timer interrupt from delayed task scheduling. */
typedef struct {
    TaskHandle_t task;
    volatile int64_t deadline_us;
    volatile int64_t fired_us;
    /* The task the timer interrupt found running on its core: when the
       capture task resumes late, who held the core it waits for. */
    volatile TaskHandle_t held_by;
} iq_wake_context_t;

static void IRAM_ATTR iq_wake(void *arg)
{
    iq_wake_context_t *wake = arg;
    wake->fired_us = esp_timer_get_time();
#ifdef ESP_PLATFORM
    wake->held_by = xTaskGetCurrentTaskHandleForCore(esp_cpu_get_core_id());
#endif
    BaseType_t woken = pdFALSE;
    vTaskNotifyGiveFromISR(wake->task, &woken);
    if (woken) esp_timer_isr_dispatch_need_yield();
}

#include "../radio/rx_gain.h"
#pragma weak rx_lr_choice
static atomic_int iq_owner = -1;
static rx_meter_t lr_meter;
rx_meter_t *rx_lr_meter(void) { return &lr_meter; }

/* The receiver binds after acquiring its lease and unbinds after the last
   drain. Unrelated streams keep the console default. */
void rx_lr_bind(int app, bool active)
{
    if (active) {
        /* A caller about to start a waterfall consumer may still be
           refused by the session lock. Leave the current reader alone. */
        int vacant = -1;
        if (!atomic_compare_exchange_strong(&iq_owner,&vacant,app)) return;
        lr_meter.stamp = 0;
        lr_meter.applied = 0;
        lr_meter.read_step = 0;
    } else {
        atomic_compare_exchange_strong(&iq_owner, &app, -1);
    }
}

/* Gain on the raw I/Q stream. The chip AGC matches the top step on weak
   signals but costs about 20 dB of SNR on strong ones (measured), so by
   default the host picks a fixed step: start at 13 with boost 7, the best
   weak-signal setting, drop one step when samples near clipping, and climb
   back after a quiet spell. LS_IQ_GAIN_CHIP keeps the chip AGC; 1..13 pins
   a step. Apps with a lease can override the default. */
static int s_iq_gain_mode = LS_IQ_GAIN_AUTO;
/* The mode for the next I/Q session, for callers that measure a level and
   need it to hold (lrb gw test pins it while A reads radio B). Returns the
   mode it replaced. */
int lr20xx_iq_gain_mode_swap(int mode) { const int was = s_iq_gain_mode; s_iq_gain_mode = mode; return was; }
static ls_iqagc_t s_iqagc;

static int iq_mode(void)
{
    int app = iq_owner;
    if (app < 0 || !rx_lr_choice) return s_iq_gain_mode;
    int step = rx_lr_choice(app);
    return step ? step : LS_IQ_GAIN_AUTO;
}

static void iq_report(void)
{
    /* Read once per change under the stream lock. A missing or invalid
       reply leaves the last successful command visible as unverified. */
    uint32_t reg = 0;
    int step = 0;
    if (iq_owner >= 0 && lr20xx_read_reg32(0xF30154u,&reg) == ESP_OK)
        step = (reg >> 20) & 15;
    lr_meter.read_step = step > 0 && step <= 13 ? step : 0;
    lr_meter.applied = lr_meter.read_step ? lr_meter.read_step : s_iqagc.gain;
    lr_meter.automatic = s_iqagc.mode == LS_IQ_GAIN_AUTO;
}

static int LORA_HOT iqagc_peak(const uint8_t *d, size_t n, int peak)
{
    for (size_t i = 0; i + 1 < n; i += 2) {
        int v = (int16_t)(d[i] | (d[i + 1] << 8));
        if (v < 0) v = -v;
        if (v > peak) peak = v;
    }
    return peak;
}

/* IQ8 is the top byte of the same scale (lr20xx_iq_expand8 multiplies by
   256), so its peak meets the same 16-bit thresholds: clip at |v| >= 102,
   quiet below 23. */
static int LORA_HOT iqagc_peak8(const uint8_t *d, size_t n, int peak)
{
    int top = peak >> 8;
    for (size_t i = 0; i < n; ++i) {
        int v = (int8_t)d[i];
        if (v < 0) v = -v;
        if (v > top) top = v;
    }
    return top << 8 > peak ? top << 8 : peak;
}

static void iqagc_set_locked(int gain)
{
    const uint8_t g = (uint8_t)gain;
    if (write_locked(LR20XX_OP_SET_AGC_GAIN, &g, 1) == ESP_OK) s_iqagc.gain = gain;
    else s_iqagc.write_errors++;
}

/* Stream start, under the lock: put the chosen gain in force. */
static esp_err_t iqagc_begin_locked(uint32_t hz, int mode)
{
    memset(&s_iqagc, 0, sizeof(s_iqagc));
    s_iqagc.mode = mode;
    const int gain = mode == LS_IQ_GAIN_AUTO ? 13 : mode;
    const lr20xx_rx_path_t path = lr20xx_path_for_hz(hz);
    const uint8_t rp[2] = { (uint8_t)path, (uint8_t)(gain >= 12 ? 7 : (path == LR20XX_PATH_HF ? 4 : 0)) };
    esp_err_t err = write_locked(LR20XX_OP_SET_RX_PATH, rp, 2);
    const uint8_t g = (uint8_t)gain;
    if (err == ESP_OK) err = write_locked(LR20XX_OP_SET_AGC_GAIN, &g, 1);
    if (err == ESP_OK) s_iqagc.gain = gain;
    s_iqagc.since_us = s_iqagc.last_change_us = esp_timer_get_time();
    return err;
}

/* After a drain: one step at most, down fast, up slowly. */
static void LORA_HOT iqagc_after_drain(int64_t now)
{
    if (iq_owner >= 0) {
        const int mode = iq_mode();
        if (mode != s_iqagc.mode) {
            if (mode > 0) {
                iqagc_set_locked(mode);
                if (s_iqagc.gain != mode) return;
            }
            s_iqagc.mode = mode;
            s_iqagc.peak = 0;
            s_iqagc.since_us = s_iqagc.last_change_us = now;
            iq_report();
        }
    }
    const int want = ls_iqagc_decide(&s_iqagc, now);
    if (want) { iqagc_set_locked(want); iq_report(); }
}

/* The legacy sink keeps its IQ16 API and <=1 KiB blocks. General sinks
   receive per-block rate/format; no consumer translation is needed. */
typedef struct {
    lr20xx_iq_sink_t legacy;
    lr20xx_iq_block_sink_t block;
    void *context;
} iq_delivery_t;

static bool LORA_HOT iq_deliver(const iq_delivery_t *sink, const uint8_t *data,
        size_t bytes, uint64_t first, const lr20xx_stream_result_t *out)
{
    return sink->block ? sink->block(sink->context, data, bytes, first,
            out->sample_rate_hz, out->format) : sink->legacy(sink->context, data, bytes, first);
}

static void iq_note_flags(lr20xx_stream_result_t *out, uint8_t flags, int64_t started)
{
    const uint8_t fresh = flags & ~out->fifo_flags;
    if (fresh & 0x10) out->overflows++;
    if (fresh & 0x20) out->underflows++;
    if ((flags & 0x30) && out->first_fifo_error_us < 0)
        out->first_fifo_error_us = esp_timer_get_time() - started;
    out->fifo_flags |= flags;
}

static esp_err_t LORA_HOT iq_check_flags(lr20xx_stream_result_t *out, int64_t started)
{
    uint8_t flags[2] = {0};
    esp_err_t err = read_locked(0x011B, NULL, 0, flags, 2);
    if (err == ESP_OK && !read_stat_ok()) err = ESP_ERR_INVALID_RESPONSE;
    if (err == ESP_OK) {
        iq_note_flags(out, flags[0], started);
        if (flags[0] & 0x30) err = ESP_ERR_INVALID_RESPONSE;
    }
    return err;
}

static void LORA_HOT iq_publish(const iq_delivery_t *sink, const uint8_t *pending,
        size_t bytes, lr20xx_stream_result_t *out)
{
    const unsigned pair_bytes = out->format == LR20XX_IQ8 ? 2 : 4;
    for (size_t off = 0; off < bytes && !out->stopped_by_sink;) {
        const size_t n = bytes - off > 1024 ? 1024 : bytes - off;
        if (!iq_deliver(sink, pending + off, n, out->validated_bytes / pair_bytes, out))
            out->stopped_by_sink = true;
        else out->validated_bytes += n;
        off += n;
    }
}

/* One 0x0001 command, not repeated 62-byte FIFO commands. frame has a
   padded 1024-byte internal allocation for the CPU tail's word access. */
static int64_t s_iq_busy_us; /* BUSY wait of the last FIFO read */
static esp_err_t LORA_HOT iq_read_fifo(uint8_t *frame_data, size_t n)
{
    const int64_t busy_start = esp_timer_get_time();
    const bool ready = ls_lora_hw_wait_not_busy(20);
    s_iq_busy_us = esp_timer_get_time() - busy_start;
    if (!ready) return ESP_ERR_TIMEOUT;
    memset(frame_data, 0, n + 2);
    frame_data[1] = 1;
    esp_err_t err = ls_lora_hw_capture_frame(frame_data, n + 2);
    if (err == ESP_OK) {
        s_stat = (uint16_t)((frame_data[0] << 8) | frame_data[1]);
        if (!read_stat_ok()) err = ESP_ERR_INVALID_RESPONSE;
    }
    return err;
}

/* Longest a live drain loop runs without blocking before it rests a tick. */
#define LR20XX_LIVE_MAX_UNRESTED_US 20000

/* lr20xx_stream_live_cancel: read on every poll of a live run. */
static atomic_bool s_iq_live_cancel;
void lr20xx_stream_live_cancel(void) { atomic_store(&s_iq_live_cancel, true); }

/* lr20xx_stream_source2_hopping: short blocks, and a sink that may move us. */
static bool s_iq_hopping, s_iq_moved;
esp_err_t LORA_HOT lr20xx_stream_live_tune(uint32_t hz)
{
    if (!s_iq_hopping || !ls_lora_hw_locked_by_me()) return ESP_ERR_INVALID_STATE;
    if (hz < LR20XX_ROM_TUNE_MIN_HZ || hz >= LR20XX_HF_PATH_MIN_HZ) return ESP_ERR_INVALID_ARG;
    uint8_t a[4];
    put_rf_hz(a, hz);
    const uint8_t clear_flags[] = {0x3F, 0x3F};
    /* On the crystal: standby RC would stop the TCXO. The stream's route and
       FIFO mapping stay as they are. SetRx can reset the fixed gain. */
    esp_err_t err = lr20xx_set_standby(true);
    if (err == ESP_OK) err = send_rf_hz(a);
    if (err == ESP_OK) {
        s_rf_hz = hz;
        s_prog_hz = ((uint32_t)a[0] << 24) | ((uint32_t)a[1] << 16) | ((uint32_t)a[2] << 8) | a[3];
        err = lr20xx_set_rx(0xFFFFFFu);
    }
    if (err == ESP_OK) err = lr20xx_set_agc_gain((uint8_t)s_iqagc.gain);
    if (err == ESP_OK) err = lr20xx_clear_rx_fifo();
    if (err == ESP_OK) err = lr20xx_write(0x0114, clear_flags, 2);
    s_iq_moved = true;
    return err;
}

static esp_err_t LORA_HOT iq_stream_loop(unsigned duration_ms, const iq_delivery_t *sink,
        lr20xx_stream_result_t *out, bool checked, bool live,
        unsigned capacity, uint8_t *data, uint8_t *pending, size_t *tail_bytes,
        esp_timer_handle_t wake_timer, iq_wake_context_t *wake)
{
    const int64_t started = esp_timer_get_time();
    int64_t previous_poll = started, previous_drain = started;
    size_t unchecked_bytes = 0;
    const unsigned pair_bytes = out->format == LR20XX_IQ8 ? 2 : 4;
    /* IQ16 keeps the 1024-byte batches its consumers are sized for (FM holds
       at most 320 pairs a block); the wide IQ8 routes check every 4 KiB as
       lr2021-sdr does. */
    const size_t batch = out->format == LR20XX_IQ8 ? 4096u : s_iq_hopping ? 256u : 1024u;
    bool woke = false;
    int64_t rested_at = started;
    uint64_t rested_bytes = 0;
    size_t pending_bytes = *tail_bytes;
    esp_err_t err = ESP_OK;
    int64_t last_data = started;
    while (err == ESP_OK && !out->stopped_by_sink &&
           (live || esp_timer_get_time() - started < (int64_t)duration_ms * 1000)) {
        /* A stop asked from outside ends a live run here, samples or not:
           the sink, the other way to stop, runs only when a batch arrives. */
        if (live && atomic_load(&s_iq_live_cancel)) { out->stopped_by_sink = true; break; }
        const uint64_t bytes_before = out->bytes;
        int64_t now = esp_timer_get_time(), gap = now - previous_poll;
        if (gap > out->max_service_gap_us) out->max_service_gap_us = gap;
        previous_poll = now;
        const uint32_t spi_start = ls_lora_hw_spi_bytes();
        uint16_t level = 0;
        err = get_rx_fifo_level_locked(&level);
        const int64_t level_us = esp_timer_get_time() - now;
        if (level_us > out->max_level_us) out->max_level_us = level_us;
        out->polls++;
        if (woke && level > out->max_wake_fifo_level) out->max_wake_fifo_level = level;
        woke = false;
        if (level > out->max_fifo_level) out->max_fifo_level = level;
        /* Full is conservatively treated as loss even before reading flags. */
        if (err == ESP_OK && level >= capacity) {
            out->full_check = 1;
            out->full_check_us = level_us;
            err = ESP_ERR_INVALID_SIZE;
        }
        size_t remaining = level - level % pair_bytes;
        /* Drain the observed backlog without another two-frame level query
           between chunks. Every SPI read stays within the transport buffer. */
        while (err == ESP_OK && remaining) {
            size_t n = remaining > 1020u ? 1020u : remaining;
            const int64_t read_start = esp_timer_get_time();
            err = iq_read_fifo(data, n);
            if (err == ESP_OK) {
                const uint8_t *samples = data + 2;
                const int64_t drained = esp_timer_get_time();
                if (drained - read_start > out->max_read_us) out->max_read_us = drained - read_start;
                if (s_iq_busy_us > out->max_busy_us) out->max_busy_us = s_iq_busy_us;
                if (drained - previous_drain > out->max_drain_gap_us)
                    out->max_drain_gap_us = drained - previous_drain;
                previous_drain = drained;
                const uint64_t first_pair = out->bytes / pair_bytes;
                out->bytes += n;
                /* IQ16 from source 2 carries 7-bit values: low byte zero, full
                   scale +-16128 (measured 12-03 on a -9 dBm carrier a few cm
                   away: every sample at +-63 x 256). Doubled, it meets the
                   same thresholds as IQ8; without this the AGC never saw a clip
                   and sat at gain 13 under any signal. */
                if (out->format == LR20XX_IQ16) {
                    const int p = iqagc_peak(samples, n, 0) * 2;
                    if (p > s_iqagc.peak) s_iqagc.peak = p;
                }
                else if (s_iqagc.mode == LS_IQ_GAIN_AUTO)
                    s_iqagc.peak = iqagc_peak8(samples, n, s_iqagc.peak);
                const bool word = out->format == LR20XX_IQ16;
                rx_meter_block(&lr_meter, samples + word, n - word, word ? 2 : 1,
                               0, word ? 64 : 128, (uint32_t)drained);
                if (checked) {
                    size_t off = 0;
                    while (off < n && err == ESP_OK && !out->stopped_by_sink) {
                        const size_t room = batch - pending_bytes;
                        const size_t part = n - off < room ? n - off : room;
                        memcpy(pending + pending_bytes, samples + off, part);
                        pending_bytes += part; off += part;
                        if (pending_bytes == batch) {
                            const int64_t pub_start = esp_timer_get_time();
                            err = iq_check_flags(out, started);
                            if (err == ESP_OK) {
                                iq_publish(sink, pending, pending_bytes, out);
                                pending_bytes = 0;
                                if (s_iq_moved) off = n;
                            }
                            const int64_t pub_us = esp_timer_get_time() - pub_start;
                            if (pub_us > out->max_publish_us) out->max_publish_us = pub_us;
                        }
                    }
                    if (out->stopped_by_sink) break;
                    if (s_iq_moved) {                /* nothing measured before the move still counts */
                        s_iq_moved = false;
                        remaining = n;
                    }
                } else {
                    unchecked_bytes += n;
                    if (unchecked_bytes >= batch) {
                        err = iq_check_flags(out, started);
                        unchecked_bytes = 0;
                    }
                    if (err == ESP_OK && !iq_deliver(sink, samples, n, first_pair, out)) {
                        out->stopped_by_sink = true; break;
                    }
                }
            }
            remaining -= n;
        }
        if (err == ESP_OK) {
            const int64_t agc_start = esp_timer_get_time();
            iqagc_after_drain(agc_start);
            const int64_t agc_us = esp_timer_get_time() - agc_start;
            if (agc_us > out->max_agc_us) out->max_agc_us = agc_us;
        }
        const int64_t drain_us = esp_timer_get_time() - now;
        const uint32_t spi_bytes = ls_lora_hw_spi_bytes() - spi_start;
        if (drain_us > out->max_drain_us) {
            out->max_drain_us = drain_us;
            out->worst_drain_spi_bytes = spi_bytes;
        }
        if (spi_bytes > out->max_drain_spi_bytes) out->max_drain_spi_bytes = spi_bytes;
        /* A live run that reads nothing for LR20XX_LIVE_IDLE_US ends: its
           owner waits for it while it holds the radio, and with no samples
           the sink never runs to stop it (blank FM spectrum, then a UI
           freeze). Checked after a read, so a host stall the FIFO rode out
           is not taken for silence. */
        if (out->bytes != bytes_before) last_data = esp_timer_get_time();
        else if (live && err == ESP_OK && !out->stopped_by_sink &&
                 esp_timer_get_time() - last_data >= LR20XX_LIVE_IDLE_US)
            err = ESP_ERR_TIMEOUT;
        /* Re-measure after SPI and sink work: the pre-drain level says nothing
           about the remaining headroom. At 500 bytes/ms, 256 bytes leaves
           1536 us before full, well over the 400 us sleep and wake-to-read.
           A drain lasts long enough that the residual is never 32 bytes:
           at that threshold the loop never slept and starved core 0.
           A high residual goes straight back to draining, never to sleep. */
        if (wake_timer && err == ESP_OK && !out->stopped_by_sink) {
            uint16_t residual = 0;
            err = get_rx_fifo_level_locked(&residual);
            out->polls++;
            if (residual > out->max_fifo_level) out->max_fifo_level = residual;
            if (err == ESP_OK && residual >= capacity) {
                out->full_check = 2;
                /* Includes work after the drain timestamp. Time only this failure. */
                out->full_check_us = esp_timer_get_time() - (now + drain_us);
                err = ESP_ERR_INVALID_SIZE;
            }
            const unsigned byte_rate = out->sample_rate_hz * pair_bytes;
            const unsigned headroom_us = err == ESP_OK ?
                (unsigned)((capacity - residual) * 1000000ull / byte_rate) : 0;
            /* At 500 kB/s and up (narrow IQ16 is exactly 500 kB/s) a
               1020-byte drain takes long enough that the residual rarely
               ends at 256 bytes, so the loop never slept, starved the idle
               task and tripped the watchdog (whose register dump then cost
               139 ms of samples). Any rate sleeps whenever a quarter of the
               headroom is worth it, never past the headroom. */
            const unsigned quarter_us = headroom_us / 4;
            unsigned sleep_us = 0;
            if (err == ESP_OK && byte_rate > 500000) {
                /* Past narrow IQ16's 500 kB/s: the raw routes (576k IQ8 is
                   1.152 MB/s, the 1024-byte FIFO full in 889 us). A quarter
                   of the headroom let it reach 858 bytes before the next
                   read, and a wake 150 us late or a 160 us level query then
                   overflowed it (LR bridge). Sleep only while it
                   stays under three quarters at the wake even that late;
                   otherwise drain again at once. At 576k that is still about
                   190 us of every ~400 us cycle, so the idle task runs. */
                const unsigned target = capacity * 3 / 4;
                const int64_t budget = residual < target ?
                    (int64_t)(target - residual) * 1000000 / byte_rate - LR20XX_RAW_WAKE_MARGIN_US : 0;
                if (budget >= LR20XX_FAST_MIN_SLEEP_US)
                    sleep_us = budget < LR20XX_LIVE_WAKE_US ? (unsigned)budget : LR20XX_LIVE_WAKE_US;
            } else if (err == ESP_OK && (residual <= LR20XX_LIVE_SLEEP_LEVEL ||
                                         quarter_us >= LR20XX_FAST_MIN_SLEEP_US)) {
                sleep_us = residual <= LR20XX_LIVE_SLEEP_LEVEL &&
                    byte_rate < 500000 ? LR20XX_LIVE_WAKE_US :
                    quarter_us < LR20XX_LIVE_WAKE_US ? quarter_us : LR20XX_LIVE_WAKE_US;
                if (!sleep_us) sleep_us = 1;
            }
            const int64_t post_checked = esp_timer_get_time();
            const int64_t post_poll_us = post_checked - (now + drain_us);
            if (post_poll_us > out->max_post_poll_us)
                out->max_post_poll_us = post_poll_us;
            const int64_t unrested = post_checked - rested_at;
            if (sleep_us) {
                wake->deadline_us = esp_timer_get_time() + sleep_us;
                wake->fired_us = 0;
                err = esp_timer_start_once(wake_timer, sleep_us ? sleep_us : 1);
                if (err == ESP_OK) {
                    (void)ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
                    const int64_t resumed = esp_timer_get_time();
                    const int64_t fired = wake->fired_us;
                    const int64_t isr_late = fired - wake->deadline_us;
                    const int64_t resume_late = resumed - fired;
                    const int64_t late = resumed - wake->deadline_us;
                    if (late > out->max_wake_latency_us) out->max_wake_latency_us = late;
                    if (isr_late > out->max_wake_isr_lateness_us)
                        out->max_wake_isr_lateness_us = isr_late;
                    if (resume_late > out->max_wake_resume_us) {
                        out->max_wake_resume_us = resume_late;
                        const TaskHandle_t h = wake->held_by;
                        snprintf(out->max_wake_holder, sizeof(out->max_wake_holder), "%s",
                                 h ? pcTaskGetName(h) : "?");
                    }
                    if (resume_late > 250) out->late_resumes++;
                    out->wakes++;
                    woke = true;
                }
            }
            /* Draining back to back never blocks, and the stream task sits
               above everything on core 0 but the Wi-Fi link and the timers:
               once the drains could no longer find headroom to sleep in, the
               LR board's burst capture ran 10+ minutes without a rest, IDLE0
               tripped the task watchdog every 5 s, each register dump stalled
               the panel (blue flashes) and the console never answered
               (about 24 min after boot). One tick now, even at
               the price of a FIFO overrun, which the run reports as a gap. */
            const bool force = !woke && live && err == ESP_OK &&
                               unrested >= LR20XX_LIVE_MAX_UNRESTED_US;
            if (woke || force) {
                if (unrested > out->max_unrested_us) {
                    out->max_unrested_us = unrested;
                    out->unrested_bytes = out->bytes - rested_bytes;
                }
                if (force) {
                    out->forced_rests++;
                    vTaskDelay(1);
                }
                rested_at = esp_timer_get_time();
                rested_bytes = out->bytes;
            }
        }
    }
    out->elapsed_us = esp_timer_get_time() - started;
    out->tail_since_drain_us = out->elapsed_us - (previous_drain - started);
    *tail_bytes = pending_bytes;
    return err;
}

/* Mode 1 directs raw source samples into the ordinary RX FIFO. */
/* `lora lrprobe`: one receive-only I/Q session at any frequency, bandwidth,
   gain, boost and input, outside the app gates. The session's own recovery
   puts the configured LoRa receive back afterwards. Never transmits: the PA
   is forgotten before tuning and no Tx command is sent. */
static struct {
    bool active;
    uint32_t hz, bw_hz;
    uint8_t bw_code, gain, boost;
    lr20xx_rx_path_t path;
    uint16_t errors_tuned;
    esp_err_t tune_err;
    /* cal=: calibrate at these (kHz) instead of at hz, to measure what a
       calibration made elsewhere costs. 0 = unused. */
    uint32_t cal_khz[3];
    uint32_t cal_us;
} s_probe;

static esp_err_t probe_program_locked(void)
{
    s_pa_lf = false;
    uint16_t errors = 0;
    esp_err_t err = lr20xx_clear_errors();
    uint16_t words[3] = { lr20xx_calib_fe_word(s_probe.hz, s_probe.path), 0, 0 };
    if (s_probe.cal_khz[0])
        for (int i = 0; i < 3; i++)
            words[i] = s_probe.cal_khz[i] ? lr20xx_calib_fe_word(s_probe.cal_khz[i] * 1000u,
                           lr20xx_path_for_hz(s_probe.cal_khz[i] * 1000u)) : 0;
    if (err == ESP_OK && words[0]) {
        const int64_t t0 = esp_timer_get_time();
        err = lr20xx_calib_fe(words);
        if (err == ESP_OK) err = lr20xx_wait_ready(200);
        s_probe.cal_us = (uint32_t)(esp_timer_get_time() - t0);
    }
    if (err == ESP_OK) {
        const uint32_t hz = s_probe.hz;
        uint8_t a[4];
        put_rf_hz(a, hz);
        s_rf_hz = 0;
        s_prog_hz = 0;
        s_tx_retuned = false;
        err = send_rf_hz(a);
        if (err == ESP_OK) {
            s_rf_hz = hz;
            s_prog_hz = ((uint32_t)a[0] << 24) | ((uint32_t)a[1] << 16) | ((uint32_t)a[2] << 8) | a[3];
        }
    }
    if (err == ESP_OK) err = lr20xx_set_rx_path(s_probe.path, s_probe.boost);
    if (err == ESP_OK) err = lr20xx_lora_set_modulation(7, s_probe.bw_code, 1, false);
    if (err == ESP_OK && s_probe.gain <= 13) err = lr20xx_set_agc_gain(s_probe.gain);
    if (lr20xx_get_errors(&errors) == ESP_OK) s_probe.errors_tuned = errors;
    s_probe.tune_err = err;
    return err;
}

/* Receive-only setup ported from MIT lr2021-sdr lr2021_iq_dev.c.
   Raw routes deliberately never write LoRa packet parameters. */
static esp_err_t iq_program_route_locked(const lr20xx_iq_config_t *c)
{
    s_pa_lf = false;
    const uint8_t type = c->route == LR20XX_IQ_SOURCE2 ? 0 : 2;
    esp_err_t err = step_ok(lr20xx_clear_errors(), "IQ errors");
    if (err == ESP_OK) err = step_ok(lr20xx_write(0x0207, &type, 1), "IQ packet type");
    if (err == ESP_OK) err = lr20xx_calib_fe_hz(c->frequency_hz, c->path);
    if (err == ESP_OK) err = lr20xx_wait_ready(200);
    if (err == ESP_OK) err = step_ok(lr20xx_set_rf_frequency(c->frequency_hz), "IQ tune");
    if (err == ESP_OK) err = step_ok(lr20xx_set_rx_path(c->path,
        c->gain >= 12 ? 7 : c->path == LR20XX_PATH_HF ? 4 : 0), "IQ input");
    if (err == ESP_OK) err = step_ok(lr20xx_set_agc_gain(c->gain), "IQ gain");
    if (c->route == LR20XX_IQ_SOURCE2) {
        if (err == ESP_OK) err = step_ok(lr20xx_lora_set_modulation(7, 2, 1, false), "IQ LoRa modulation");
    } else {
        const uint8_t code = c->route == LR20XX_IQ_SOURCE0_576 ? 0x11 :
                             c->route == LR20XX_IQ_SOURCE0_250 ? 26 : c->code;
        const uint8_t mod[9] = {0, 0, 0x27, 0x10, 0, code, 0, 0x13, 0x88};
        if (err == ESP_OK) err = step_ok(lr20xx_write(0x0240, mod, sizeof(mod)), "IQ FSK modulation");
    }
    return err;
}

/* On a T-Display with the keyboard fitted the radio's bus (GPIO 2/3/4) also
   runs out through the keyboard's 2x8 header, and there commands at the
   26.67 MHz capture clock come back refused: the first command of every I/Q
   session, then the stop (issue 34; 12-05 bench: the on-chip route's first
   fast command, every time, and at 16 MHz a few commands later). Commands
   outside a session run at 2 MHz and are fine. A session whose setup or stop
   is refused at the fast clock moves I/Q sessions one clock down
   (26.67, 20, 16, 13.33, 10, 8 MHz), saved; 'lora lrspi 26' goes back. */
#define CAPTURE_HZ_FAST  26666666u
static unsigned s_fast_refusals;
/* lr_wf_session.c: the on-chip route, given up for the boot after a refused
   start, is tried again at the new clock. */
extern void lr_wf_chip_retry(void) __attribute__((weak));
static void capture_clock_check_locked(esp_err_t wire_err, uint32_t spi_hz)
{
    if (wire_err != ESP_ERR_INVALID_RESPONSE || spi_hz != ls_lora_hw_capture_hz()) return;
    s_fast_refusals++;
    /* 12-06 bench, keyboard on, bus pulls on: 26.67 MHz refused 3/3,
       20 MHz and below passed 10/10. One rung down per refusal. */
    const uint32_t below = ls_lora_hw_capture_hz_below(spi_hz);
    if (!below || ls_lora_hw_capture_set_hz(below) != ESP_OK) return;
    const bool saved = settings_set_lr_spi_hz(below);
    ESP_LOGW(TAG, "I/Q session refused at %.2f MHz: the radio bus runs them at %.2f MHz from now on%s",
             spi_hz / 1e6, below / 1e6, saved ? " (saved; 'lora lrspi 26' goes back)" : "");
    if (lr_wf_chip_retry) lr_wf_chip_retry();
}
/* The saved clock, before a session takes the bus. */
#pragma weak ls_keypad_present
extern bool ls_keypad_present(void);
static void capture_clock_saved_locked(void)
{
    uint32_t hz = settings_get_lr_spi_hz();
    /* Issue 34: with the keyboard on, the step down after a refusal cost the
       radio until it was turned off and on (the reset after it read zeros).
       Nothing saved and a keyboard: start at 20 MHz, which passed on the bench
       with the keyboard's T-MixRF parked (26.67 was refused once). */
    if (!hz && ls_keypad_present && ls_keypad_present()) hz = 20000000u;
    if (hz && hz != ls_lora_hw_capture_hz()) (void)ls_lora_hw_capture_set_hz(hz);
}

static esp_err_t stream_start(const lr20xx_iq_config_t *config, unsigned duration_ms,
        const iq_delivery_t *sink, lr20xx_stream_result_t *out, bool checked, bool live)
{
    if (!out) return ESP_ERR_INVALID_ARG;
    memset(out, 0, sizeof(*out));
    out->capture_error = ESP_ERR_INVALID_ARG;
    out->first_fifo_error_us = -1;
    if (!sink || (!sink->legacy && !sink->block) || (!duration_ms && !live) ||
        duration_ms > (config ? 120000u : checked ? 60000u : 250u)) return ESP_ERR_INVALID_ARG;
    const lr20xx_iq_route_t route = config ? config->route : LR20XX_IQ_SOURCE2;
    if (config && (config->frequency_hz < LR20XX_FREQ_MIN_HZ || config->frequency_hz > LR20XX_FREQ_MAX_HZ ||
                   config->gain > 13 || (config->path != LR20XX_PATH_LF && config->path != LR20XX_PATH_HF)))
        return ESP_ERR_INVALID_ARG;
    if (!lr20xx_iq_route_build(route, config ? config->code : 0,
            !config && s_probe.active ? 4u * s_probe.bw_hz : 125000,
            out->route_bytes, &out->sample_rate_hz, &out->format)) return ESP_ERR_INVALID_ARG;
    out->spi_hz = ls_lora_hw_capture_hz();
    /* Console callers have a small stack. Internal buffers: 1024-byte padded
       wire frame + one validation batch (iq_stream_loop's: 4096 bytes for the
       wide IQ8 routes, 1024 for IQ16), all released after capture. No
       allocation in the sink/drain loop. IQ16 asks for 2 KiB, not 5: P25 and
       FM start one of these on every retune, and with P25 running the board
       has had 7 KiB of internal RAM free, the largest block 2 KiB. */
    const size_t batch_bytes = out->format == LR20XX_IQ8 ? 4096u : 1024u;
    uint8_t *data = heap_caps_malloc(1024u + batch_bytes, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!data) { out->capture_error = ESP_ERR_NO_MEM; return ESP_ERR_NO_MEM; }
    esp_timer_handle_t wake_timer = NULL;
    iq_wake_context_t wake_context = {
        .task = xTaskGetCurrentTaskHandle(),
        .deadline_us = 0,
        .fired_us = 0,
    };
    if (live || config) {
        const esp_timer_create_args_t timer_args = {
            .callback = iq_wake, .arg = &wake_context,
            .dispatch_method = ESP_TIMER_ISR, .name = "lr_iq_wake",
        };
        esp_err_t timer_err = esp_timer_create(&timer_args, &wake_timer);
        if (timer_err != ESP_OK) {
            heap_caps_free(data);
            out->capture_error = timer_err;
            return timer_err;
        }
        (void)ulTaskNotifyTake(pdTRUE, 0);
    }
    uint8_t *pending = data + 1024;
    esp_err_t err = !ls_lora_hw_lock_live() ? ESP_ERR_TIMEOUT : s_bound && s_info.lr2021 && s_info.fw_major == 1 &&
        s_info.fw_minor == 24 && lr.cfg_valid && !lr.tx_busy && !lr.scanning &&
        !lr.fsk_active && !ms.active && !s_exp_active ? ESP_OK : ESP_ERR_INVALID_STATE;
    if (err == ESP_OK && !config && lr.cfg.bw_hz != 31250 && !s_probe.active) err = ESP_ERR_NOT_SUPPORTED;
    const bool rx = lr.rx_mode || lr.rearm;
    uint32_t magic = 0;
    if (err == ESP_OK) err = lr20xx_read_reg32(0x800FF8u, &magic);
    if (err == ESP_OK && magic == 0x600DB002u) err = ESP_ERR_INVALID_STATE;
    const unsigned capacity = config ? 1024 : s_iq_fifo_capacity;
    out->fifo_capacity = capacity;
    if (live && capacity != 1024) err = ESP_ERR_NOT_SUPPORTED;
    const bool touched = err == ESP_OK;
    if (err == ESP_OK) capture_clock_saved_locked();
    out->spi_hz = ls_lora_hw_capture_hz();
    if (err == ESP_OK) err = ls_lora_hw_capture_fast(true);
    if (err == ESP_OK) err = step_ok(lr20xx_set_standby(false), "IQ stream standby");
    if (err == ESP_OK && config) err = iq_program_route_locked(config);
    else if (err == ESP_OK && s_probe.active) err = probe_program_locked();
    /* Probes pin their own gain unless they ask for the host's (14). */
    memset(&s_iqagc, 0, sizeof(s_iqagc));
    if (err == ESP_OK && !config && !s_probe.active)
        err = step_ok(iqagc_begin_locked(lr.cfg.freq_hz, iq_mode()), "IQ gain");
    else if (err == ESP_OK && !config && s_probe.active && s_probe.gain == 14)
        err = step_ok(iqagc_begin_locked(s_probe.hz, LS_IQ_GAIN_AUTO), "IQ gain");
    /* A raw route on the host gain: input and step as source 2 would set them
       at this LO, written over the route's own just above. */
    else if (err == ESP_OK && config && config->host_gain)
        err = step_ok(iqagc_begin_locked(config->frequency_hz, iq_mode()), "IQ gain");
    if (err == ESP_OK) err = step_ok(lr20xx_write(0x0290, out->route_bytes, 11), "IQ stream configuration");
    /* CalibFE and SRAM capture must not run during this locked session.
       Recovery resets the FIFO mapping and reinitializes calibration. */
    if (err == ESP_OK && capacity == 1024) err = proof_write(0xF30028u, 0x804400u);
    if (err == ESP_OK && capacity == 1024) err = proof_write(0xF30030u, 0x3E8u);
    if (err == ESP_OK && capacity == 1024) err = iq_fifo_verify();
    /* Flags latch independently of IRQ enables. Clear stale state here;
       the acquisition boundary below discards startup data and flags. */
    const uint8_t clear_flags[] = {0x3F, 0x3F};
    if (err == ESP_OK) err = step_ok(lr20xx_write(0x0114, clear_flags, 2), "clear FIFO flags");
    if (err == ESP_OK) err = route == LR20XX_IQ_SOURCE2 ? arm_lora_rx() :
        step_ok(lr20xx_set_rx(0xFFFFFFu), "raw IQ SetRx");
    /* lr2021-sdr lr2021_iq.c: SetRx can reset the fixed gain on some
       boards. Always apply it again, including existing source-2 sessions. */
    const uint8_t gain = config && !config->host_gain ? config->gain :
        !config && s_probe.active && s_probe.gain != 14 ? s_probe.gain : (uint8_t)s_iqagc.gain;
    if (err == ESP_OK) err = step_ok(lr20xx_set_agc_gain(gain), "IQ post-RX gain");
    if (err == ESP_OK) iq_report();
    if (err == ESP_OK && capacity == 1024) err = iq_fifo_verify();
    /* RX startup can already fill the tiny FIFO while the ROM is returning
       SetRx/GetStatus. Define the stream after discarding that startup data. */
    if (err == ESP_OK) err = lr20xx_clear_rx_fifo();
    if (err == ESP_OK) err = lr20xx_write(0x0114, clear_flags, 2);
    size_t pending_bytes = 0;
    const esp_err_t setup_err = err;
    const int64_t acquisition_started = esp_timer_get_time();
    if (err == ESP_OK) err = iq_stream_loop(duration_ms, sink, out, checked,
            live, capacity, data, pending, &pending_bytes, wake_timer, &wake_context);
    if (touched) {
        /* Check sticky flags after the last delivered block, before stopping.
           SetStandby can leave the producer running during its transition;
           overflow of that unread tail does not invalidate preceding data.
           No further samples are delivered after this continuity check. */
        uint8_t flags[2] = {0};
        esp_err_t flags_err = lr20xx_read(0x011B, NULL, 0, flags, 2);
        if (flags_err == ESP_OK && !read_stat_ok()) flags_err = ESP_ERR_INVALID_RESPONSE;
        if (flags_err == ESP_OK) iq_note_flags(out, flags[0], acquisition_started);
        if (checked && err == ESP_OK && flags_err == ESP_OK && !(flags[0] & 0x30) && pending_bytes) {
            if (!out->stopped_by_sink) iq_publish(sink, pending, pending_bytes, out);
        }
        esp_err_t stop_err = step_ok(lr20xx_set_standby(false), "IQ stream stop");
        if (err == ESP_OK) err = stop_err != ESP_OK ? stop_err : flags_err;
        if (err == ESP_OK && (flags[0] & 0x30u)) err = ESP_ERR_INVALID_RESPONSE;
        if (err == ESP_OK && !out->bytes) err = ESP_ERR_TIMEOUT;
        (void)ls_lora_hw_capture_fast(false);
        capture_clock_check_locked(setup_err != ESP_OK ? setup_err : stop_err, out->spi_hz);
        s_recovered = false;
        out->recovery_error = recover_locked("IQ stream finished");
        if (out->recovery_error != ESP_OK && stop_err != ESP_OK) {
            /* A session that would not stop can leave the part mid-command:
               reset it again after a pause instead of leaving it for the
               rate-limited heal, which kept it off until a reboot. */
            ESP_LOGW(TAG, "IQ stream did not stop and the reset failed (%s): resetting again",
                     esp_err_to_name(out->recovery_error));
            vTaskDelay(pdMS_TO_TICKS(50));
            s_recovered = false;
            out->recovery_error = recover_locked("IQ stream stop failed");
        }
        if (out->recovery_error == ESP_OK) {
            lr.rearm = false;
            out->recovery_error = program_lora();
            if (out->recovery_error == ESP_OK && rx) out->recovery_error = lr_receive();
        }
    }
    out->capture_error = err;
    ls_lora_hw_unlock();
    if (wake_timer) {
        (void)esp_timer_stop(wake_timer);
        (void)esp_timer_delete(wake_timer);
    }
    heap_caps_free(data);
    return err != ESP_OK ? err : out->recovery_error;
}

esp_err_t lr20xx_stream_source2(unsigned duration_ms, lr20xx_iq_sink_t sink,
                              void *context, lr20xx_stream_result_t *out)
{
    const iq_delivery_t delivery = {.legacy = sink, .context = context};
    return stream_start(NULL, duration_ms, &delivery, out, false, false);
}

esp_err_t lr20xx_stream_source2_checked(unsigned duration_ms, lr20xx_iq_sink_t sink,
                                      void *context, lr20xx_stream_result_t *out)
{
    const iq_delivery_t delivery = {.legacy = sink, .context = context};
    return stream_start(NULL, duration_ms, &delivery, out, true, false);
}

static atomic_bool s_iq_live_active;
bool lr20xx_stream_source2_active(void) { return atomic_load(&s_iq_live_active); }

esp_err_t lr20xx_stream_source2_live(lr20xx_iq_sink_t sink, void *context,
                                    lr20xx_stream_result_t *out)
{
    bool expected = false;
    if (!atomic_compare_exchange_strong(&s_iq_live_active, &expected, true)) {
        if (out) { memset(out, 0, sizeof(*out)); out->capture_error = ESP_ERR_INVALID_STATE; }
        return ESP_ERR_INVALID_STATE;
    }
    atomic_store(&s_iq_live_cancel, false);   /* a cancel meant for an earlier run */
    const iq_delivery_t delivery = {.legacy = sink, .context = context};
    esp_err_t err = stream_start(NULL, 0, &delivery, out, true, true);
    atomic_store(&s_iq_live_active, false);
    return err;
}

esp_err_t lr20xx_stream_source2_hopping(lr20xx_iq_sink_t sink, void *context,
                                        lr20xx_stream_result_t *out)
{
    if (atomic_load(&s_iq_live_active)) return ESP_ERR_INVALID_STATE;
    s_iq_moved = false;
    s_iq_hopping = true;
    const esp_err_t err = lr20xx_stream_source2_live(sink, context, out);
    s_iq_hopping = false;
    return err;
}

esp_err_t lr20xx_stream_live(const lr20xx_iq_config_t *config, lr20xx_iq_block_sink_t sink,
                             void *context, lr20xx_stream_result_t *out)
{
    if (!config || !sink || !out) {
        if (out) { memset(out, 0, sizeof(*out)); out->capture_error = ESP_ERR_INVALID_ARG; }
        return ESP_ERR_INVALID_ARG;
    }
    bool expected = false;
    if (!atomic_compare_exchange_strong(&s_iq_live_active, &expected, true)) {
        memset(out, 0, sizeof(*out)); out->capture_error = ESP_ERR_INVALID_STATE;
        return ESP_ERR_INVALID_STATE;
    }
    atomic_store(&s_iq_live_cancel, false);   /* a cancel meant for an earlier run */
    const iq_delivery_t delivery = {.block = sink, .context = context};
    const esp_err_t err = stream_start(config, 0, &delivery, out, true, true);
    atomic_store(&s_iq_live_active, false);
    return err;
}


esp_err_t lr20xx_stream(const lr20xx_iq_config_t *config, unsigned duration_ms,
        lr20xx_iq_block_sink_t sink, void *context, lr20xx_stream_result_t *out)
{
    if (!config || !sink || !out || !duration_ms || duration_ms > 120000) {
        if (out) { memset(out, 0, sizeof(*out)); out->capture_error = ESP_ERR_INVALID_ARG; }
        return ESP_ERR_INVALID_ARG;
    }
    bool expected = false;
    if (!atomic_compare_exchange_strong(&s_iq_live_active, &expected, true)) {
        memset(out, 0, sizeof(*out)); out->capture_error = ESP_ERR_INVALID_STATE;
        return ESP_ERR_INVALID_STATE;
    }
    if (!ls_lora_hw_try_lock()) {
        atomic_store(&s_iq_live_active, false);
        memset(out, 0, sizeof(*out)); out->capture_error = ESP_ERR_INVALID_STATE;
        return ESP_ERR_INVALID_STATE;
    }
    const iq_delivery_t delivery = {.block = sink, .context = context};
    const esp_err_t err = stream_start(config, duration_ms, &delivery, out, true, false);
    ls_lora_hw_unlock();
    atomic_store(&s_iq_live_active, false);
    return err;
}


typedef struct { uint8_t *data; size_t bytes, capacity; } iq_collect_t;
static bool iq_collect(void *context, const uint8_t *data, size_t bytes, uint64_t first_pair)
{
    iq_collect_t *c = context;
    (void)first_pair;
    size_t n = bytes < c->capacity - c->bytes ? bytes : c->capacity - c->bytes;
    memcpy(c->data + c->bytes, data, n);
    c->bytes += n;
    return c->bytes < c->capacity;
}
static bool iq_discard(void *context, const uint8_t *data, size_t bytes, uint64_t first_pair)
{ (void)context; (void)data; (void)bytes; (void)first_pair; return true; }

typedef struct { uint32_t bytes, blocks; } iq_checked_probe_t;
static bool iq_checked_probe_sink(void *context, const uint8_t *data, size_t bytes, uint64_t first)
{
    iq_checked_probe_t *p = context;
    (void)data;
    if (first != p->bytes / 4) return false;
    p->bytes += bytes; p->blocks++;
    return true;
}
LR_CMD checked_fifo_probe_command(int argc, char **argv)
{
    uint32_t duration = 1000;
    if (argc > 3 || (argc == 3 && (!probe_number(argv[2], 3000, &duration) || !duration))) {
        puts(LS_TEXT(msg_ls_lora_lr20xx_usage_lora_lrfifo_check, "usage: lora lrfifo-check [duration_ms:1..3000]")); return 1;
    }
    iq_checked_probe_t p = {0}; lr20xx_stream_result_t r;
    UBaseType_t priority = uxTaskPriorityGet(NULL);
    vTaskDelay(1);
    vTaskPrioritySet(NULL, configMAX_PRIORITIES - 2);
    esp_err_t e = lr20xx_stream_source2_checked(duration, iq_checked_probe_sink, &p, &r);
    vTaskPrioritySet(NULL, priority);
    LS_PRINTF(fmt_ls_lora_lr20xx_lrfifo_check_read_validated, "lrfifo-check: read=%lu validated=%lu blocks=%lu elapsed_us=%lld max_level=%lu max_service_gap_us=%lld flags=0x%02X result=%s recovery=%s\n",
        (unsigned long)r.bytes, (unsigned long)r.validated_bytes, (unsigned long)p.blocks,
        (long long)r.elapsed_us, (unsigned long)r.max_fifo_level, (long long)r.max_service_gap_us,
        r.fifo_flags, esp_err_to_name(e), esp_err_to_name(r.recovery_error));
    return e == ESP_OK && !r.stopped_by_sink && r.validated_bytes ? 0 : 1;
}

LR_CMD capture_fifo_probe_command(int argc, char **argv)
{
    uint32_t duration = 100;
    uint32_t wait_ms = 0;
    long threshold = 0;
    if (argc == 6) {
        char *end;
        threshold = strtol(argv[4], &end, 10);
        if (!*argv[4] || *end || threshold < -130 || threshold > -20 ||
            !probe_number(argv[5], 60000, &wait_ms) || !wait_ms) return 1;
    }
    if ((argc > 4 && argc != 6) || (argc >= 3 && (!probe_number(argv[2], 250, &duration) || !duration)) ||
        (argc >= 4 && strcmp(argv[3], "dump") && strcmp(argv[3], "hex"))) {
        puts(LS_TEXT(msg_ls_lora_lr20xx_usage_lora_lrfifo_duration, "usage: lora lrfifo [duration_ms:1..250 [dump|hex [trigger_dBm wait_ms:1..60000]]]")); return 1;
    }
    /* Buffer acquisition before printing: console traffic cannot meet FIFO timing. */
    size_t capacity = argc == 2 ? 4096 : argc >= 4 ? duration * 500u + 512u : 0;
    /* Cache misses while copying a long window to PSRAM can stall FIFO service. */
#ifdef ESP_PLATFORM
    uint8_t *data = capacity ? heap_caps_malloc(capacity, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) : NULL;
    if (capacity && !data) {
        data = malloc(capacity);
        if (data) puts(LS_TEXT(msg_ls_lora_lr20xx_lrfifo_internal_buffer_unavailable, "lrfifo: internal buffer unavailable; using general heap, continuity checks remain enabled"));
    }
#else
    uint8_t *data = capacity ? malloc(capacity) : NULL;
#endif
    if (capacity && !data) { puts("lrfifo: insufficient capture memory"); return 1; }
    if (wait_ms) {
        float peak = -200.0f, rssi = -200.0f;
        bool triggered = false;
        esp_err_t trigger_err = ESP_OK;
        const int64_t deadline = esp_timer_get_time() + (int64_t)wait_ms * 1000;
        while (esp_timer_get_time() < deadline) {
            trigger_err = lr20xx_get_rssi_inst(&rssi);
            if (trigger_err != ESP_OK) break;
            if (rssi > peak) peak = rssi;
            if (rssi >= threshold) { triggered = true; break; }
            vTaskDelay(pdMS_TO_TICKS(5));
        }
        LS_PRINTF(fmt_ls_lora_lr20xx_lrfifo_trigger_fired_peak, "lrfifo-trigger: fired=%u peak=%.1f threshold=%ld result=%s\n",
               (unsigned)triggered, (double)peak, threshold, esp_err_to_name(trigger_err));
        if (!triggered) { free(data); return 1; }
    }
    iq_collect_t collected = {data, 0, capacity};
    lr20xx_stream_result_t result;
#ifdef ESP_PLATFORM
    const UBaseType_t priority = uxTaskPriorityGet(NULL);
    if (priority < 18) vTaskPrioritySet(NULL, 18);
#endif
    const esp_err_t err = lr20xx_stream_source2(duration, data ? iq_collect : iq_discard, &collected, &result);
#ifdef ESP_PLATFORM
    vTaskPrioritySet(NULL, priority);
#endif
    if (argc >= 4 && !strcmp(argv[3], "hex")) {
        uint32_t crc = 0xFFFFFFFFu;
        const char digits[] = "0123456789ABCDEF";
        for (size_t i = 0; i < collected.bytes; i += 64) {
            char line[129];
            size_t n = collected.bytes-i < 64 ? collected.bytes-i : 64;
            for (size_t j=0; j<n; j++) {
                uint8_t byte=data[i+j];
                line[2*j]=digits[byte>>4]; line[2*j+1]=digits[byte&15];
                crc ^= byte;
                for (unsigned bit=0; bit<8; bit++) crc=(crc>>1) ^ ((crc&1) ? 0xEDB88320u : 0);
            }
            line[2*n]=0;
            printf("lrfifo-hex: %06u %s\n", (unsigned)i, line);
        }
        printf("lrfifo-crc32: %08lX bytes=%u encoding=iq16le\n", (unsigned long)~crc, (unsigned)collected.bytes);
    } else for (size_t i = 0; i < collected.bytes; i += 4)
        printf("lrfifo: %04u 0x%02X%02X%02X%02X\n", (unsigned)(i/4),
               data[i+3], data[i+2], data[i+1], data[i]);
    LS_PRINTF(fmt_ls_lora_lr20xx_lrfifo_bytes_max_level, "lrfifo: bytes=%lu max_level=%lu polls=%lu elapsed_us=%lld flags=0x%02X result=%s recovery=%s\n",
           (unsigned long)result.bytes, (unsigned long)result.max_fifo_level,
           (unsigned long)result.polls, (long long)result.elapsed_us, result.fifo_flags,
           esp_err_to_name(result.capture_error), esp_err_to_name(result.recovery_error));
    free(data);
    return err == ESP_OK ? 0 : 1;
}

/* In-place radix-2 FFT of n (a power of two) complex floats, re/im interleaved. */
static void probe_fft(float *x, unsigned n)
{
    for (unsigned i = 1, j = 0; i < n; i++) {
        unsigned bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) {
            float t = x[2*i]; x[2*i] = x[2*j]; x[2*j] = t;
            t = x[2*i+1]; x[2*i+1] = x[2*j+1]; x[2*j+1] = t;
        }
    }
    for (unsigned len = 2; len <= n; len <<= 1) {
        const float a = -2.0f * (float)M_PI / (float)len;
        for (unsigned k = 0; k < len / 2; k++) {
            const float wr = cosf(a * (float)k), wi = sinf(a * (float)k);
            for (unsigned i = k; i < n; i += len) {
                const unsigned j = i + len / 2;
                const float tr = x[2*j] * wr - x[2*j+1] * wi;
                const float ti = x[2*j] * wi + x[2*j+1] * wr;
                x[2*j] = x[2*i] - tr; x[2*j+1] = x[2*i+1] - ti;
                x[2*i] += tr; x[2*i+1] += ti;
            }
        }
    }
}

static int probe_cmp_float(const void *a, const void *b)
{
    const float x = *(const float *)a, y = *(const float *)b;
    return x < y ? -1 : x > y;
}

/* Averaged 1024-bin spectrum of iq16le pairs: DC, RMS, floor (median bin)
   and the three strongest tones away from DC. One line, for host sweeps. */
static void probe_report(const uint8_t *data, size_t bytes, uint32_t rate)
{
    enum { N = 1024 };
    const size_t pairs = bytes / 4;
    float *buf = malloc(sizeof(float) * (2 * N + N + N));
    if (!buf || pairs < N) { puts("lrprobe: too few samples for analysis"); free(buf); return; }
    float *pw = buf + 2 * N, *sorted = pw + N;
    memset(pw, 0, sizeof(float) * N);
    double si = 0, sq = 0, ss = 0;
    for (size_t p = 0; p < pairs; p++) {
        const int16_t i = (int16_t)(data[4*p] | (data[4*p+1] << 8));
        const int16_t q = (int16_t)(data[4*p+2] | (data[4*p+3] << 8));
        si += i; sq += q; ss += (double)i * i + (double)q * q;
    }
    const float mi = (float)(si / pairs), mq = (float)(sq / pairs);
    const unsigned segs = (unsigned)(pairs / N);
    for (unsigned s = 0; s < segs; s++) {
        const uint8_t *d = data + (size_t)s * N * 4;
        for (unsigned k = 0; k < N; k++) {
            const float w = 0.5f - 0.5f * cosf(2.0f * (float)M_PI * (float)k / (float)N);
            buf[2*k]   = ((float)(int16_t)(d[4*k]   | (d[4*k+1] << 8)) - mi) * w;
            buf[2*k+1] = ((float)(int16_t)(d[4*k+2] | (d[4*k+3] << 8)) - mq) * w;
        }
        probe_fft(buf, N);
        for (unsigned k = 0; k < N; k++) pw[k] += buf[2*k] * buf[2*k] + buf[2*k+1] * buf[2*k+1];
    }
    memcpy(sorted, pw, sizeof(float) * N);
    qsort(sorted, N, sizeof(float), probe_cmp_float);
    const float floor_p = sorted[N / 2] > 0 ? sorted[N / 2] : 1e-9f;
    const double rms = sqrt(ss / pairs);
    LS_PRINTF(fmt_ls_lora_lr20xx_lrprobe_spec_rate_segs, "lrprobe-spec: rate=%lu segs=%u dc=%.1f,%.1f rms=%.1f (%.1f dBFS) floor=%.1f dB",
           (unsigned long)rate, segs, (double)mi, (double)mq, rms,
           20.0 * log10(rms / 32768.0 + 1e-12), 10.0 * log10((double)floor_p));
    unsigned taken[3] = {0};
    for (unsigned t = 0; t < 3; t++) {
        unsigned best = 0; float bp = -1;
        for (unsigned k = 0; k < N; k++) {
            if (k < 3 || k > N - 3) continue;            /* DC and its leakage */
            bool near = false;
            for (unsigned u = 0; u < t; u++) {
                const int d = (int)k - (int)taken[u];
                if (d > -4 && d < 4) near = true;
            }
            if (!near && pw[k] > bp) { bp = pw[k]; best = k; }
        }
        taken[t] = best;
        const long off = (long)((int64_t)(best < N / 2 ? (int)best : (int)best - N) * rate / N);
        printf(" pk%u=%+ldHz:%+.1f", t + 1, off, 10.0 * log10((double)(bp > 0 ? bp : 1e-9f) / floor_p));
    }
    printf("\n");
    free(buf);
}

/* Keep only the last 1024 complete pairs; FFT and IQ8 expansion run after
   capture has returned, never while servicing the FIFO. */
typedef struct { uint8_t *data; size_t bytes; } iq_route_tail_t;
static bool iq_route_tail(void *context, const uint8_t *data, size_t bytes,
        uint64_t first_pair, uint32_t rate, lr20xx_iq_format_t format)
{
    iq_route_tail_t *tail = context;
    (void)first_pair; (void)rate;
    const size_t capacity = format == LR20XX_IQ8 ? 2048 : 4096;
    if (bytes > capacity) { data += bytes - capacity; bytes = capacity; }
    if (tail->bytes + bytes > capacity) {
        const size_t drop = tail->bytes + bytes - capacity;
        memmove(tail->data, tail->data + drop, tail->bytes - drop);
        tail->bytes -= drop;
    }
    memcpy(tail->data + tail->bytes, data, bytes);
    tail->bytes += bytes;
    return true;
}

LR_CMD lrroute_command(int argc, char **argv)
{
    uint32_t khz = 0, gain = 13, secs = 10;
    lr20xx_iq_config_t c = {.route = LR20XX_IQ_SOURCE2};
    bool ok = argc >= 4 && argc <= 7 && probe_number(argv[2], LR20XX_FREQ_MAX_HZ / 1000, &khz) &&
        khz >= LR20XX_FREQ_MIN_HZ / 1000;
    if (ok) {
        if (!strcmp(argv[3], "s2")) c.route = LR20XX_IQ_SOURCE2;
        else if (!strcmp(argv[3], "s0-576")) c.route = LR20XX_IQ_SOURCE0_576;
        else if (!strcmp(argv[3], "s0-250")) c.route = LR20XX_IQ_SOURCE0_250;
        else {
            c.route = LR20XX_IQ_SOURCE1;
            if (!strcmp(argv[3], "s1-500")) c.code = 0x1A;  /* the radio refuses 0x04 and 0x0B */
            else if (!strcmp(argv[3], "s1-666")) c.code = 0x12;
            else if (!strcmp(argv[3], "s1-800")) c.code = 0x21;
            else if (!strcmp(argv[3], "s1-1000")) c.code = 0x19;
            /* Any source-1 filter code, for finding which the radio takes. */
            else if (!strncmp(argv[3], "s1-x", 4) && argv[3][4]) {
                char *end = NULL;
                const unsigned long v = strtoul(argv[3] + 4, &end, 16);
                ok = end && !*end && v <= 0xFF;
                c.code = (uint8_t)v;
            }
            else ok = false;
        }
    }
    if (ok && argc > 4) ok = probe_number(argv[4], 13, &gain);
    if (ok && argc > 5) ok = probe_number(argv[5], 120, &secs) && secs;
    c.frequency_hz = khz * 1000u; c.gain = (uint8_t)gain;
    c.path = lr20xx_path_for_hz(c.frequency_hz);
    if (ok && argc > 6) {
        if (!strcmp(argv[6], "lf")) c.path = LR20XX_PATH_LF;
        else if (!strcmp(argv[6], "hf")) c.path = LR20XX_PATH_HF;
        else ok = !strcmp(argv[6], "auto");
    }
    if (!ok) {
        puts(LS_TEXT(msg_ls_lora_lr20xx_usage_lora_lrroute_khz, "usage: lora lrroute <kHz 104000..2740000> <s2|s0-576|s1-500|s1-666|s1-800|s1-1000> [gain 0..13] [secs 1..120] [lf|hf|auto]"));
        return 1;
    }
    if (lr20xx_stream_source2_active()) { puts("lrroute: another I/Q stream is active"); return 1; }
    iq_route_tail_t tail = {.data = heap_caps_malloc(4096, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)};
    if (!tail.data) { puts("lrroute: no tail buffer"); return 1; }
    lr20xx_stream_result_t r;
    const UBaseType_t priority = uxTaskPriorityGet(NULL);
    vTaskDelay(1);
    vTaskPrioritySet(NULL, configMAX_PRIORITIES - 2);
    const esp_err_t err = lr20xx_stream(&c, secs * 1000, iq_route_tail, &tail, &r);
    vTaskPrioritySet(NULL, priority);
    const unsigned pair_bytes = r.format == LR20XX_IQ8 ? 2 : 4;
    printf("lrroute: %s route=", argv[3]);
    for (unsigned i = 0; i < 11; ++i) printf("%s%02X", i ? " " : "", r.route_bytes[i]);
    LS_PRINTF(fmt_ls_lora_lr20xx_nominal_rate_format_bytes, " nominal_rate=%lu format=%s bytes=%llu pairs=%llu achieved_pairs_s=%.1f elapsed_us=%lld "
           "overflow=%lu underflow=%lu first_error_us=%lld peak_fifo=%lu worst_drain_gap_us=%lld "
           "spi_hz=%lu flags=0x%02X result=%s recovery=%s\n",
           (unsigned long)r.sample_rate_hz, r.format == LR20XX_IQ8 ? "iq8" : "iq16le",
           (unsigned long long)r.bytes, (unsigned long long)(r.bytes / pair_bytes),
           r.elapsed_us ? (double)(r.bytes / pair_bytes) * 1000000.0 / r.elapsed_us : 0,
           (long long)r.elapsed_us, (unsigned long)r.overflows, (unsigned long)r.underflows,
           (long long)r.first_fifo_error_us, (unsigned long)r.max_fifo_level,
           (long long)r.max_drain_gap_us, (unsigned long)r.spi_hz, r.fifo_flags,
           esp_err_to_name(err), esp_err_to_name(r.recovery_error));
    /* A plausible spectrum from a partial tail can hide a failed acquisition.
       Report timing after capture, outside the FIFO service loop. */
    const bool valid = err == ESP_OK && r.recovery_error == ESP_OK &&
                       r.overflows == 0 && r.underflows == 0;
    if (!valid) {
        printf("lrroute: spectrum withheld, poll_gap_us=%lld isr_late_us=%lld resume_us=%lld\n",
               (long long)r.max_service_gap_us, (long long)r.max_wake_isr_lateness_us,
               (long long)r.max_wake_resume_us);
        printf("lrroute: tail_since_drain_us=%lld full_check=%u full_check_us=%lld "
               "poll_us=%lld post_poll_us=%lld read_us=%lld publish_us=%lld agc_us=%lld\n",
               (long long)r.tail_since_drain_us, (unsigned)r.full_check,
               (long long)r.full_check_us, (long long)r.max_level_us,
               (long long)r.max_post_poll_us, (long long)r.max_read_us,
               (long long)r.max_publish_us,
               (long long)r.max_agc_us);
    } else if (r.format == LR20XX_IQ8 && tail.bytes) {
        int16_t *expanded = malloc(tail.bytes * 2);
        if (expanded) {
            lr20xx_iq_expand8(tail.data, expanded, tail.bytes / 2);
            probe_report((const uint8_t *)expanded, tail.bytes * 2, r.sample_rate_hz);
            free(expanded);
        } else puts("lrroute: no FFT expansion memory");
    } else if (tail.bytes) probe_report(tail.data, tail.bytes, r.sample_rate_hz);
    heap_caps_free(tail.data);
    return valid ? 0 : 1;
}

LR_CMD lrprobe_command(int argc, char **argv)
{
    uint32_t khz = 0, bw = 31250, gain = 0, ms = 40;
    int boost = -1;
    lr20xx_rx_path_t path = 0;
    bool auto_path = true, hex = false;
    /* A last word cal=<kHz>[,<kHz>[,<kHz>]] calibrates there instead. */
    uint32_t cal_khz[3] = { 0, 0, 0 };
    bool ok = true;
    if (argc > 3 && !strncmp(argv[argc - 1], "cal=", 4)) {
        char *p = argv[argc - 1] + 4;
        for (int i = 0; ok && i < 3 && *p; i++) {
            char *e;
            const unsigned long v = strtoul(p, &e, 10);
            ok = e != p && v >= 30000 && v <= 3800000 && (*e == ',' || !*e);
            cal_khz[i] = (uint32_t)v;
            p = *e == ',' ? e + 1 : e;
        }
        ok = ok && !*p;
        argc--;
    }
    ok = ok && argc >= 3 && probe_number(argv[2], 3800000, &khz) && khz >= 30000;
    /* The four narrow bandwidths' source-2 rates (4 x bandwidth) are what
       this measures; the delivered rate is bytes over elapsed_us. */
    if (ok && argc > 3) ok = probe_number(argv[3], 250000, &bw) &&
        (bw == 7813 || bw == 10417 || bw == 15625 || bw == 20833 ||
         bw == 31250 || bw == 62500 || bw == 125000 || bw == 250000);
    if (ok && argc > 4) ok = probe_number(argv[4], 14, &gain);   /* 14: host auto */
    if (ok && argc > 5) { char *e; long b = strtol(argv[5], &e, 10); ok = *argv[5] && !*e && b >= -1 && b <= 7; boost = (int)b; }
    if (ok && argc > 6) {
        if (!strcmp(argv[6], "lf")) { path = LR20XX_PATH_LF; auto_path = false; }
        else if (!strcmp(argv[6], "hf")) { path = LR20XX_PATH_HF; auto_path = false; }
        else ok = !strcmp(argv[6], "auto");
    }
    if (ok && argc > 7) ok = probe_number(argv[7], 250, &ms) && ms;
    if (ok && argc > 8) { hex = !strcmp(argv[8], "hex"); ok = hex; }
    if (!ok || argc > 9) {
        puts(LS_TEXT(msg_ls_lora_lr20xx_usage_lora_lrprobe_khz, "usage: lora lrprobe <kHz 30000..3800000> [bw 31250|62500|125000|250000] [gain 0..13, 14 auto]"
             " [boost -1..7] [lf|hf|auto] [ms 1..250] [hex]   (receive only)"));
        puts("       narrow bw 7813|10417|15625|20833; last word cal=<kHz>[,<kHz>[,<kHz>]] calibrates there");
        return 1;
    }
    const uint32_t hz = khz * 1000u;
    if (auto_path) path = lr20xx_path_for_hz(hz);
    const lr20xx_lora_bw_t b = lr20xx_lora_bw_nearest(bw);
    const uint32_t rate = 4u * bw;
    size_t capacity = (size_t)ms * rate / 1000u * 4u;
    if (capacity > 96u * 1024u) capacity = 96u * 1024u;
#ifdef ESP_PLATFORM
    uint8_t *data = heap_caps_malloc(capacity, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
#else
    uint8_t *data = NULL;
#endif
    const bool internal = data != NULL;
    if (!data) data = malloc(capacity);
    if (!data) { puts("lrprobe: no capture memory"); return 1; }

    if (!ls_lora_hw_lock_wait()) { free(data); return lr_busy(); }
    s_probe = (__typeof__(s_probe)){ .active = true, .hz = hz, .bw_hz = bw, .bw_code = b.code,
        .gain = (uint8_t)gain, .path = path,
        .boost = (uint8_t)(boost >= 0 ? boost : (path == LR20XX_PATH_HF ? 4 : 0)),
        .cal_khz = { cal_khz[0], cal_khz[1], cal_khz[2] } };
    ls_lora_hw_unlock();
    iq_collect_t collected = {data, 0, capacity};
    lr20xx_stream_result_t result;
#ifdef ESP_PLATFORM
    const UBaseType_t priority = uxTaskPriorityGet(NULL);
    if (priority < 18) vTaskPrioritySet(NULL, 18);
#endif
    const esp_err_t err = lr20xx_stream_source2(ms, iq_collect, &collected, &result);
#ifdef ESP_PLATFORM
    vTaskPrioritySet(NULL, priority);
#endif
    ls_lora_hw_lock();
    const uint16_t errors = s_probe.errors_tuned;
    const esp_err_t tune_err = s_probe.tune_err;
    const uint32_t cal_us = s_probe.cal_us;
    s_probe.active = false;
    ls_lora_hw_unlock();
    if (cal_khz[0])
        printf("lrprobe-cal: at %lu,%lu,%lu kHz (tuned %lu), %lu us\n", (unsigned long)cal_khz[0],
               (unsigned long)cal_khz[1], (unsigned long)cal_khz[2], (unsigned long)khz, (unsigned long)cal_us);
    else
        printf("lrprobe-cal: at the tuned cell, %lu us\n", (unsigned long)cal_us);

    char names[96];
    err_names(errors, names, sizeof names);
    LS_PRINTF(fmt_ls_lora_lr20xx_lrprobe_f_khz_path, "lrprobe: f=%lu kHz path=%s bw=%lu rate=%lu gain=%lu boost=%u tune=%s errors=0x%04X%s%s "
           "bytes=%u buf=%s max_level=%lu polls=%lu elapsed_us=%lld flags=0x%02X result=%s recovery=%s\n",
           (unsigned long)khz, path == LR20XX_PATH_HF ? "HF" : "LF", (unsigned long)bw, (unsigned long)rate,
           (unsigned long)gain, (unsigned)(boost >= 0 ? boost : (path == LR20XX_PATH_HF ? 4 : 0)),
           esp_err_to_name(tune_err), errors, names[0] ? " " : "", names,
           (unsigned)collected.bytes, internal ? "int" : "psram",
           (unsigned long)result.max_fifo_level, (unsigned long)result.polls, (long long)result.elapsed_us,
           result.fifo_flags, esp_err_to_name(result.capture_error), esp_err_to_name(result.recovery_error));
    if (gain == 14)
        LS_PRINTF(fmt_ls_lora_lr20xx_lrprobe_agc_final_ups, "lrprobe-agc: final=%d ups=%lu downs=%lu write_errors=%lu\n", s_iqagc.gain,
               (unsigned long)s_iqagc.ups, (unsigned long)s_iqagc.downs, (unsigned long)s_iqagc.write_errors);
    if (collected.bytes) probe_report(data, collected.bytes, rate);
    if (hex) {
        for (size_t i = 0; i < collected.bytes; i += 64) {
            char line[129];
            const size_t n = collected.bytes - i < 64 ? collected.bytes - i : 64;
            for (size_t j = 0; j < n; j++) snprintf(line + 2 * j, 3, "%02X", data[i + j]);
            printf("lrprobe-hex: %06u %s\n", (unsigned)i, line);
        }
        puts("lrprobe-hex: end");
    }
    free(data);
    return err == ESP_OK ? 0 : 1;
}

/* `lora lrble <37|38|39> [seconds] [1m|2m|s2|s8]`: receive-only BLE
   advertising on the LR2021's 2.4 GHz input. One line per advert. */
LR_CMD lrble_command(int argc, char **argv)
{
    uint32_t ch = 37, secs = 10, preset = 0;
    bool ok = argc >= 3 && probe_number(argv[2], 39, &ch) && ch >= 37;
    if (ok && argc > 3) ok = probe_number(argv[3], 600, &secs) && secs;
    if (ok && argc > 4) {
        static const char *const names[] = {"1m", "2m", "s2", "s8"};
        ok = false;
        for (uint32_t i = 0; i < 4; i++) if (!strcmp(argv[4], names[i])) { preset = i; ok = true; }
    }
    if (!ok || argc > 5) { puts(LS_TEXT(msg_ls_lora_lr20xx_usage_lora_lrble_37, "usage: lora lrble <37|38|39> [seconds 1..600] [1m|2m|s2|s8]")); return 1; }
    esp_err_t err = lr20xx_exp_begin(LR20XX_ENGINE_BLE, preset, ch, 0);
    if (err != ESP_OK) { printf("lrble: start %s\n", esp_err_to_name(err)); return 1; }
    LORA_TABLE static uint8_t frame[260];
    LORA_TABLE static uint8_t seen[64][6];
    unsigned nseen = 0, good = 0, bad = 0;
    const int64_t end = esp_timer_get_time() + (int64_t)secs * 1000000;
    static const char *const types[] = {"ADV_IND", "DIRECT", "NONCONN", "SCAN_REQ", "SCAN_RSP",
                                        "CONN_REQ", "SCAN_IND", "EXT_ADV"};
    while (esp_timer_get_time() < end) {
        lr20xx_engine_packet_t p;
        const int n = lr20xx_exp_poll(frame, sizeof frame, &p);
        if (n < 0) { bad++; vTaskDelay(1); continue; }
        if (n < 8) { vTaskDelay(1); continue; }
        good++;
        const unsigned type = frame[0] & 0x0F, len = frame[1];
        const uint8_t *adv = frame + 2;
        bool known = false;
        for (unsigned i = 0; i < nseen; i++) if (!memcmp(seen[i], adv, 6)) known = true;
        if (!known && nseen < 64) memcpy(seen[nseen++], adv, 6);
        char name[32] = "";
        for (unsigned o = 8; o + 1 < (unsigned)n && o < 2u + len; ) {
            const unsigned l = frame[o], t = frame[o + 1];
            if (!l || o + 1 + l > (unsigned)n) break;
            if ((t == 0x08 || t == 0x09) && l > 1) {
                const unsigned k = l - 1 < sizeof name - 1 ? l - 1 : sizeof name - 1;
                for (unsigned j = 0; j < k; j++) {
                    const char c = (char)frame[o + 2 + j];
                    name[j] = c >= 32 && c < 127 ? c : '.';
                }
                name[k] = 0;
            }
            o += 1 + l;
        }
        LS_PRINTF(fmt_ls_lora_lr20xx_lrble_ch_len_rssi, "lrble: ch%lu %-8s %02X:%02X:%02X:%02X:%02X:%02X%s len=%u rssi=%.1f lqi=%.2f%s%s\n",
               (unsigned long)ch, type < 8 ? types[type] : "?", adv[5], adv[4], adv[3], adv[2], adv[1], adv[0],
               frame[0] & 0x40 ? "r" : "p", len, (double)p.rssi_dbm, (double)p.snr_db,
               name[0] ? " name=" : "", name);
    }
    err = lr20xx_exp_end();
    LS_PRINTF(fmt_ls_lora_lr20xx_lrble_done_ch_adverts, "lrble: done ch%lu %lus adverts=%u devices=%u errors=%u end=%s\n", (unsigned long)ch,
           (unsigned long)secs, good, nseen, bad, esp_err_to_name(err));
    return 0;
}

/* Bench-only commands (BLE I/Q captures and the printer connection follower,
 * which names one bench printer): in a dev-console build only, not in what
 * users run. */
#if defined(CONFIG_LS_DEV_CONSOLE) && CONFIG_LS_DEV_CONSOLE
#define LR_BENCH_CMDS 1
#else
#define LR_BENCH_CMDS 0
#endif
#if LR_BENCH_CMDS
/* Short, checked 1 Msps receive-only captures on the first BLE advertising
 * channel. Buffer samples before any serial output. Failed bursts emit stats
 * only; downstream offset estimates require a contiguous, full-size window. */
static bool ble_iq_collect(void *ctx, const uint8_t *data, size_t n, uint64_t first,
                           uint32_t rate, lr20xx_iq_format_t format)
{
    iq_collect_t *out = ctx;
    if (format != LR20XX_IQ8 || rate != 1000000 || first != out->bytes / 2) return false;
    return iq_collect(ctx, data, n, first);
}

LR_CMD lrbleiq_command(int argc, char **argv)
{
    uint32_t ms = 20;
    bool hex = argc == 4 && !strcmp(argv[3], "hex");
    if (argc > 4 || (argc > 2 && (!probe_number(argv[2], 100, &ms) || ms < 20)) ||
        (argc == 4 && !hex)) {
        puts("usage: lora lrbleiq [ms 20..100 [hex]]");
        return 1;
    }
    const size_t goal = (size_t)ms * 2000u;
    iq_collect_t capture = {.capacity = goal, .data = malloc(goal)};
    if (!capture.data) { puts("lrbleiq: no buffer"); return 1; }
    const lr20xx_iq_config_t config = {.route = LR20XX_IQ_SOURCE1, .code = 0x19,
        .frequency_hz = 2402000000u, .path = LR20XX_PATH_HF, .gain = 13};
    lr20xx_stream_result_t r;
    UBaseType_t priority = uxTaskPriorityGet(NULL);
    vTaskDelay(1);
    vTaskPrioritySet(NULL, configMAX_PRIORITIES - 2);
    /* The checked stream releases up to 4096 bytes per validated batch. */
    esp_err_t err = lr20xx_stream(&config, ms + 3, ble_iq_collect, &capture, &r);
    vTaskPrioritySet(NULL, priority);
    bool complete = err == ESP_OK && capture.bytes == goal && !r.overflows && !r.underflows;
    printf("lrbleiq: ms=%lu validated_pairs=%u read_bytes=%llu elapsed_us=%lld "
           "overflow=%lu underflow=%lu first_error_us=%lld peak_fifo=%lu gap_us=%lld "
           "spi_hz=%lu flags=%02X capture=%s restore=%s complete=%u\n",
           (unsigned long)ms, (unsigned)(capture.bytes/2), (unsigned long long)r.bytes,
           (long long)r.elapsed_us, (unsigned long)r.overflows, (unsigned long)r.underflows,
           (long long)r.first_fifo_error_us, (unsigned long)r.max_fifo_level,
           (long long)r.max_drain_gap_us, (unsigned long)r.spi_hz, r.fifo_flags,
           esp_err_to_name(r.capture_error), esp_err_to_name(r.recovery_error), complete);
    if (complete && hex) {
        static const char digits[] = "0123456789abcdef";
        for (size_t i = 0; i < goal; i += 64) {
            char line[129];
            size_t n = goal - i < 64 ? goal - i : 64;
            for (size_t j = 0; j < n; j++) {
                const uint8_t pair_byte = capture.data[i + j];
                line[2*j] = digits[pair_byte >> 4]; line[2*j+1] = digits[pair_byte & 15];
            }
            line[2*n] = 0;
            printf("lrbleiq-hex %u %s\n", (unsigned)i, line);
        }
        puts("lrbleiq-hex end");
    }
    free(capture.data);
    return complete ? 0 : 1;
}

#include "lr2021_printer_bench.inc"
#endif /* LR_BENCH_CMDS */
#include "lr2021_tx_upload.inc"
#include "lr2021_coproc.inc"
#include "lr2021_air.inc"
#ifdef ESP_PLATFORM
#include "lr2021_survey.inc"
#if CONFIG_LS_LR_LAB_CMDS
#include "lr2021_ft8tx.inc"
#endif
#endif
#if LS_TX_UNLOCKED_BUILD   /* bench probes: never in a release image */
#include "lr2021_lab.inc"
#endif

/* lr.cfg programmed again after something the frames depend on changed
   (the clock, the regulator, the frequency correction), receiving again if it
   was; the other sessions are rebuilt the way they were. Under the lock. */
static esp_err_t reprogram_locked(const char *why)
{
    const bool rx = lr.rx_mode || lr.rearm;
    const int bins = lr.scan_plan_n ? lr.scan_plan_n : LS_LORA_SCAN_BINS;
    s_recovered = false;
    esp_err_t err = recover_locked(why);
    if (err != ESP_OK) return err;
    if (ms.active) err = configure_session(ms.freq_hz, ms.gain);
    else if (s_exp_active) err = exp_program();
    else if (lr.fsk_active) err = fsk_program();
    else if (lr.scanning) err = scan_configure(bins);
    else if (lr.cfg_valid) {
        err = program_lora();
        if (err == ESP_OK && rx) err = lr_receive();
    }
    return err;
}

/* "-12.5", "+3", "0": ppm with up to three decimals, into ppb. */
static bool parse_ppm(const char *s, int32_t *ppb)
{
    char *end = NULL;
    errno = 0;
    const double v = strtod(s, &end);
    if (end == s || *end || errno || !isfinite(v)) return false;
    const double p = v * 1000.0;
    if (p > LS_LR_FCORR_MAX_PPB || p < -LS_LR_FCORR_MAX_PPB) return false;
    *ppb = (int32_t)(p < 0 ? p - 0.5 : p + 0.5);
    return true;
}

/* One frequency's transmit grid: where a receive tune sits, where a plain
   tune would transmit (floor) and where this driver transmits (nearest). */
static void print_tx_grid(uint32_t f, int32_t ppb)
{
    lr20xx_tx_grid_t g;
    lr20xx_tx_grid_for(f, ppb, &g);
    printf("lora: TX at %.6f MHz goes out at %.1f Hz (%+.1f Hz, the nearest 122.07 Hz grid line; "
           "a plain tune would give %+.1f Hz); RX accuracy depends on the capture mode\n",
           f / 1e6, g.nearest_hz, g.nearest_hz - (double)f, g.floor_hz - (double)f);
}

static void print_fcorr(int32_t ppb)
{
    const uint32_t f = lr.cfg_valid ? lr.cfg.freq_hz : 869618000u;
    const int64_t shift = (int64_t)lr20xx_fcorr_hz(f, ppb) - (int64_t)f;
    printf("lora: lrfcorr %+.3f ppm: %.6f MHz is programmed as %.6f MHz (%+lld Hz)\n",
           ppb / 1000.0, f / 1e6, (f + shift) / 1e6, (long long)shift);
    print_tx_grid(f, ppb);
}

/* lora lrtxgrid [MHz] - the transmit grid at the LoRa frequency (or MHz), and
   the last transmit keyed: asked against on air. */
LR_CMD txgrid_command(int argc, char **argv)
{
    uint32_t f = lr.cfg_valid ? lr.cfg.freq_hz : 0;
    if (argc == 3) {
        char *end = NULL;
        const double mhz = strtod(argv[2], &end);
        f = (end != argv[2] && !*end && mhz >= LR20XX_FREQ_MIN_HZ / 1e6 && mhz <= LR20XX_FREQ_MAX_HZ / 1e6)
            ? (uint32_t)llround(mhz * 1e6) : 0;
        if (!f) { puts("usage: lora lrtxgrid [MHz]"); return 1; }
    } else if (argc != 2) { puts("usage: lora lrtxgrid [MHz]"); return 1; }
    if (f) print_tx_grid(f, settings_get_lr_fcorr_ppb());
    uint32_t asked = 0;
    double air = 0;
    if (lr20xx_tx_last(&asked, &air))
        printf("lora: last TX asked %.6f MHz, on air %.6f MHz (%+.1f Hz)\n", asked / 1e6, air / 1e6, air - (double)asked);
    else puts("lora: no TX since boot");
    return 0;
}

/* lora lrfcorr [ppm] - the reference error of this module, saved.
   Positive when the crystal runs fast: the radio then sits that far above
   the frequency it was told, and the correction sets it lower. It is the
   crystal as the receiver sees it (`lora lrcell ... set`, `learn`); the
   transmit sits ~0.05 ppm above that (12-04), which `lrft8` adds. */
/* lora lrfcorr learn [secs] - set the correction from the frequency error of
   LoRa packets heard from a reference transmitter (a TCXO board on the same
   settings). Takes the median FEI of good packets heard under the current
   correction, so one stray transmitter does not move it. */
#define FCORR_LEARN_MAX 64
static int fcorr_learn(int secs)
{
    if (!s_bound || !lr.cfg_valid) { puts("lora: lrfcorr learn: LoRa is not configured"); return 1; }
    const int32_t start_ppb = settings_get_lr_fcorr_ppb();
    int32_t fei[FCORR_LEARN_MAX];
    int n = 0;
    if (!ls_lora_hw_lock_wait()) return lr_busy();
    uint32_t seen = s_rxs.ok;
    ls_lora_hw_unlock();
    const esp_err_t rxe = ls_lora_receive();
    if (rxe != ESP_OK) { printf("lora: lrfcorr learn: receive: %s\n", esp_err_to_name(rxe)); return 1; }
    printf("lora: lrfcorr learn: listening %d s at %.4f MHz for packets from a reference board\n",
           secs, lr.cfg.freq_hz / 1e6);
    const int64_t end = esp_timer_get_time() + (int64_t)secs * 1000000;
    while (esp_timer_get_time() < end && n < FCORR_LEARN_MAX) {
        uint8_t pkt[256];
        float prssi, psnr;
        (void)ls_lora_poll(pkt, sizeof(pkt), &prssi, &psnr);   /* drives the receive and its stats */
        vTaskDelay(pdMS_TO_TICKS(20));
        if (!ls_lora_hw_lock_wait()) return lr_busy();
        const typeof(s_rxs) r = s_rxs;
        ls_lora_hw_unlock();
        if (r.ok == seen) continue;
        seen = r.ok;
        if (r.fcorr_ppb != start_ppb || r.snr_db < -5.0f) continue;
        fei[n++] = r.fei_hz;
        printf("lora: lrfcorr learn: packet %d fei %+ld Hz snr %.1f dB\n", n, (long)r.fei_hz, (double)r.snr_db);
    }
    if (n < 3) {
        printf("lora: lrfcorr learn: %d packet%s heard, need 3; correction unchanged. At more than "
               "about a quarter of the bandwidth off, packets fail their header: learn at a wider "
               "bandwidth first (lora config MHz sf 250)\n", n, n == 1 ? "" : "s");
        return 1;
    }
    for (int i = 1; i < n; i++)              /* insertion sort: n <= 64 */
        for (int j = i; j > 0 && fei[j] < fei[j - 1]; j--) { int32_t t = fei[j]; fei[j] = fei[j - 1]; fei[j - 1] = t; }
    const int32_t med = (n & 1) ? fei[n / 2] : (int32_t)(((int64_t)fei[n / 2 - 1] + fei[n / 2]) / 2);
    /* FEI is how far the sender sits above where this radio listened: this
       radio is that much low, so its correction (+ = runs fast) goes down. */
    const int64_t want = (int64_t)start_ppb - ((int64_t)med * 1000000000LL) / (int64_t)lr.cfg.freq_hz;
    if (want > LS_LR_FCORR_MAX_PPB || want < -LS_LR_FCORR_MAX_PPB) {
        printf("lora: lrfcorr learn: %+.3f ppm is outside the +-%d ppm the radio accepts; unchanged\n",
               want / 1000.0, LS_LR_FCORR_MAX_PPB / 1000);
        return 1;
    }
    if (!ls_lora_hw_lock_wait()) return lr_busy();
    esp_err_t err = ESP_OK;
    if (lr.tx_busy) err = ESP_ERR_INVALID_STATE;
    else if (!settings_set_lr_fcorr_ppb((int32_t)want)) err = ESP_ERR_INVALID_STATE;
    else err = reprogram_locked("frequency correction change");
    ls_lora_hw_unlock();
    printf("lora: lrfcorr learn: median fei %+ld Hz over %d packets\n", (long)med, n);
    print_fcorr(settings_get_lr_fcorr_ppb());
    if (err != ESP_OK) printf("lora: lrfcorr: %s\n", esp_err_to_name(err));
    return err == ESP_OK ? 0 : 1;
}

LR_CMD fcorr_command(int argc, char **argv)
{
    if (argc == 2) { print_fcorr(settings_get_lr_fcorr_ppb()); return 0; }
    if (argc >= 3 && !strcmp(argv[2], "learn")) {
        const int secs = argc > 3 ? atoi(argv[3]) : 60;
        if (argc > 4 || secs < 5 || secs > 600) { puts("usage: lora lrfcorr learn [5..600 s]"); return 1; }
        return fcorr_learn(secs);
    }
    int32_t ppb = 0;
    if (argc != 3 || !parse_ppm(argv[2], &ppb)) {
        printf("usage: lora lrfcorr [ppm | learn [secs]]   (-%d..%d, + when the crystal runs fast; `lora lrcell <MHz> cal set` measures it)\n",
               LS_LR_FCORR_MAX_PPB / 1000, LS_LR_FCORR_MAX_PPB / 1000);
        return 1;
    }
    if (!ls_lora_hw_lock_wait()) return lr_busy();
    esp_err_t err = ESP_OK;
    if (lr.tx_busy) err = ESP_ERR_INVALID_STATE;
    else if (ppb != settings_get_lr_fcorr_ppb()) {
        if (!settings_set_lr_fcorr_ppb(ppb)) err = ESP_ERR_INVALID_STATE;
        else if (s_bound) err = reprogram_locked("frequency correction change");
    }
    ls_lora_hw_unlock();
    print_fcorr(settings_get_lr_fcorr_ppb());
    if (err != ESP_OK) printf("lora: lrfcorr: %s\n", esp_err_to_name(err));
    return err == ESP_OK ? 0 : 1;
}

/* lora lrirq test: CmdError on demand (a write the chip refuses: 0xF2A008,
   its force-IRQ register) and the line watched for 50 ms. It should rise
   within microseconds of the frame and fall when the poller, or this, clears
   the bit (CmdError is in the routed mask). */
static int irq_line_test(const ls_lora_port_t *p)
{
    const gpio_num_t g = (gpio_num_t)p->irq_gpio;
    const int before = gpio_get_level(g);
    const int64_t t0 = esp_timer_get_time();
    const esp_err_t we = lr20xx_write_reg_mask32(0xF2A008u, 0xFFFFFFFFu, 0);
    const int64_t t1 = esp_timer_get_time();
    int64_t rise = -1, fall = -1;
    while (esp_timer_get_time() - t1 < 50000) {
        const int l = gpio_get_level(g);
        const int64_t now = esp_timer_get_time();
        if (l && rise < 0) rise = now - t1;
        if (!l && rise >= 0) { fall = now - t1; break; }
    }
    lr20xx_status_t st = { 0 };
    const esp_err_t se = lr20xx_get_status(&st);
    (void)lr20xx_clear_irq(LR20XX_IRQ_CMD_ERROR);
    const int after = gpio_get_level(g);
    printf("lora: lrirq test: DIO%d -> GPIO%d: before %d; refused write (%s, %lld us frame); line rose %lld us after it, "
           "fell %lld us after it (-1: not seen in 50 ms); IRQ word then 0x%08lX (%s); after clearing %d\n",
           p->irq_dio, p->irq_gpio, before, esp_err_to_name(we), (long long)(t1 - t0), (long long)rise, (long long)fall,
           (unsigned long)st.irq, esp_err_to_name(se), after);
    return rise >= 0 && !after ? 0 : 1;
}

/* lora lrirq [on|off|test] - the interrupt line gate on LoRa status reads. */
LR_CMD irq_gate_command(int argc, char **argv)
{
    if (argc == 3 && !strcmp(argv[2], "test")) {
        const ls_lora_port_t *p = ls_lora_port();
        if (p->irq_gpio < 0 || p->irq_dio < 0) { puts("lora: lrirq: no interrupt line"); return 1; }
        return irq_line_test(p);
    }
    if (argc == 3 && (!strcmp(argv[2], "on") || !strcmp(argv[2], "off"))) {
        s_irq_gate = !strcmp(argv[2], "on");
        s_irq_reads = s_irq_skips = s_irq_misses = 0;
    } else if (argc != 2) {
        puts("usage: lora lrirq [on|off]");
        return 1;
    }
    const ls_lora_port_t *p = ls_lora_port();
    if (p->irq_gpio < 0 || p->irq_dio < 0) {
        printf("lora: lrirq: no interrupt line (lora.irq %d, DIO %d): status read over SPI every poll\n",
               p->irq_gpio, p->irq_dio);
        return 0;
    }
    printf("lora: lrirq %s: DIO%d to GPIO%d, line %s; status reads %lu, skipped %lu, misses %lu\n",
           s_irq_gate ? "on" : "off", p->irq_dio, p->irq_gpio,
           gpio_get_level((gpio_num_t)p->irq_gpio) ? "high" : "low", (unsigned long)s_irq_reads,
           (unsigned long)s_irq_skips, (unsigned long)s_irq_misses);
    return 0;
}

/* lora lrrx [reset] - LoRa receive outcomes, for judging a correction. */
LR_CMD rxstat_command(int argc, char **argv)
{
    if (argc == 3 && !strcmp(argv[2], "reset")) {
        if (!ls_lora_hw_lock_wait()) return lr_busy();
        memset(&s_rxs, 0, sizeof(s_rxs));
        ls_lora_hw_unlock();
        puts("lora: lrrx counters cleared");
        return 0;
    }
    if (argc != 2) { puts("usage: lora lrrx [reset]"); return 1; }
    if (!ls_lora_hw_lock_wait()) return lr_busy();
    const typeof(s_rxs) r = s_rxs;
    ls_lora_hw_unlock();
    printf("lora: lrrx ok %lu, header errors %lu, crc errors %lu, length errors %lu, correction now %+.3f ppm\n",
           (unsigned long)r.ok, (unsigned long)r.hdr_err, (unsigned long)r.crc_err,
           (unsigned long)r.len_err, settings_get_lr_fcorr_ppb() / 1000.0);
    if (r.ok)
        printf("lora: last good packet %llds ago at %.4f MHz: rssi %.1f dBm snr %.2f dB fei %+ld Hz "
               "(correction %+.3f ppm)\n",
               (long long)((esp_timer_get_time() - r.at_us) / 1000000), r.freq_hz / 1e6,
               (double)r.rssi_dbm, (double)r.snr_db, (long)r.fei_hz, r.fcorr_ppb / 1000.0);
    return 0;
}

/* lora lrstat | lrclk [tcxo|xtal] | lrreg [dcdc|ldo]; -1 for anything else. */
LR_CMD clock_reg_command(int argc, char **argv)
{
    const bool clock = argc > 1 && !strcmp(argv[1], "lrclk");
    const bool reg = argc > 1 && !strcmp(argv[1], "lrreg");
    if (!clock && !reg && !(argc > 1 && !strcmp(argv[1], "lrstat"))) return -1;
    if (!ls_lora_hw_lock_wait()) return lr_busy();
    if (!s_bound) {
        ls_lora_hw_unlock();
        puts("lora: LR20xx is not initialized");
        return 1;
    }
    if (!clock && !reg) {
        uint16_t errors = 0;
        const esp_err_t err = lr20xx_get_errors(&errors);
        const bool tcxo = s_tcxo, dcdc = s_dcdc, fallback = s_xtal_fallback;
        const esp_err_t cal = s_cal_result;
        const uint16_t cal_errors = s_cal_errors;
        ls_lora_hw_unlock();
        char names[128];
        err_names(errors, names, sizeof(names));
        LS_PRINTF(fmt_ls_lora_lr20xx_lora_clock_reg_errors, "lora: clock=%s%s reg=%s errors=0x%04X %s (%s) calibration=%s errors=0x%04X\n",
               tcxo ? "tcxo" : "xtal", fallback ? " (boot fallback)" : "",
               dcdc ? "dcdc" : "ldo", (unsigned)errors, names, esp_err_to_name(err),
               esp_err_to_name(cal), (unsigned)cal_errors);
        lr20xx_health_t h;
        if (lr20xx_chip_health(&h))
            printf("lora: chip %.1f C, supply %u mV, read %lu s ago in %lu us\n", h.temp_c10 / 10.0,
                   (unsigned)h.vbat_mv, (unsigned long)h.age_s, (unsigned long)h.read_us);
        return err == ESP_OK ? 0 : 1;
    }
    const bool current = clock ? settings_get_lr_tcxo() : settings_get_lr_dcdc();
    if (argc == 2) {
        ls_lora_hw_unlock();
        printf("lora: %s=%s\n", argv[1], clock ? (current ? "tcxo" : "xtal") : (current ? "dcdc" : "ldo"));
        return 0;
    }
    const char *on = clock ? "tcxo" : "dcdc", *off = clock ? "xtal" : "ldo";
    if (argc != 3 || (strcmp(argv[2], on) && strcmp(argv[2], off))) {
        ls_lora_hw_unlock();
        printf("usage: lora %s [%s|%s]\n", argv[1], on, off);
        return 1;
    }
    const bool value = !strcmp(argv[2], on);
    esp_err_t err = ESP_OK;
    if (value != current) {
        if (lr.tx_busy) err = ESP_ERR_INVALID_STATE;
        else if (!(clock ? settings_set_lr_tcxo(value) : settings_set_lr_dcdc(value)))
            err = ESP_ERR_INVALID_STATE;
        else {
            /* an explicit choice starts over: the next start tries it first */
            if (clock) { s_xtal_fallback = false; s_tcxo_retry = false; }
            err = reprogram_locked("clock/regulator change");
        }
    }
    const bool fell_back = clock && value && s_xtal_fallback;
    ls_lora_hw_unlock();
    printf("lora: %s=%s: %s\n", argv[1], value ? on : off, esp_err_to_name(err));
    if (fell_back) puts("lora: the TCXO did not start on this module: running and saved as xtal");
    return err == ESP_OK ? 0 : 1;
}

/* `lora lrreads [reset]`: read answers by command status, per opcode. */
LR_CMD lrreads_command(int argc, char **argv)
{
    if (argc != 2 && (argc != 3 || strcmp(argv[2], "reset"))) {
        puts("usage: lora lrreads [reset]"); return 1;
    }
    puts("lrreads: answers by command status since boot (dat: CMD_DAT; early: default stream first,"
         " clocked again; refused: never answered; other: any other status)");
    for (int i = 0; i < READ_STAT_SLOTS; i++) {
        if (!ls_lora_hw_lock_wait()) return lr_busy();
        const read_stat_t r = s_read_stat[i];
        ls_lora_hw_unlock();
        if (!r.op) break;
        printf("lrreads: 0x%04X dat=%lu early=%lu refused=%lu other=%lu\n", (unsigned)r.op,
               (unsigned long)r.dat, (unsigned long)r.early,
               (unsigned long)r.refused, (unsigned long)r.other);
    }
    if (!ls_lora_hw_lock_wait()) return lr_busy();
    const uint32_t saturated = s_calfe_saturated;
    const uint32_t held = s_calfe_long, held_us = s_calfe_max_us;
    if (argc == 3) { memset(s_read_stat, 0, sizeof(s_read_stat)); s_calfe_saturated = s_calfe_long = s_calfe_max_us = 0; }
    ls_lora_hw_unlock();
    printf("lrreads: CalibFE saturated and repeated %lu times\n", (unsigned long)saturated);
    printf("lrreads: CalibFE busy past 20 ms %lu times, longest %lu us\n", (unsigned long)held, (unsigned long)held_us);
    return 0;
}

/* 'lora lrrssical [auto|490|868]': which LF RSSI table the part holds, and
   an A/B: 490 or 868 holds that table whatever the tuning (until auto or a
   reboot); auto follows the band again and sends its table now. */
static int lrrssical_command(int argc, char **argv)
{
    if (argc == 3 && (!strcmp(argv[2], "490") || !strcmp(argv[2], "868") || !strcmp(argv[2], "auto"))) {
        const bool fixed = strcmp(argv[2], "auto") != 0;
        const rssi_cal_step_t *lf = !fixed ? rssi_cal_lf_est(rssi_cal_bucket(s_rssi_cal_hz)) :
                                    !strcmp(argv[2], "490") ? RSSI_CAL_LF_490 : RSSI_CAL_LF_868_915;
        const esp_err_t err = rssi_cal_send(lf, RSSI_CAL_HF_2G4);
        if (err == ESP_OK) {
            s_rssi_cal_hold = fixed ? lf : NULL;
            s_rssi_cal_lf = fixed ? RSSI_CAL_NONE : rssi_cal_bucket(s_rssi_cal_hz);
        }
        printf("lrrssical: %s, sent: %s\n", argv[2], esp_err_to_name(err));
        return err == ESP_OK ? 0 : 1;
    }
    if (argc != 2) { puts("usage: lora lrrssical [auto|490|868]"); return 1; }
    if (s_rssi_cal_pending) {
        printf("lrrssical: table unconfirmed, retry pending, last send %s\n",
               esp_err_to_name(s_rssi_cal_err));
        return 0;
    }
    const int top = RSSI_CAL_STEPS - 1;
    const rssi_cal_step_t *now = s_rssi_cal_hold ? s_rssi_cal_hold :
        s_rssi_cal_lf == RSSI_CAL_NONE ? NULL : rssi_cal_lf_est(s_rssi_cal_lf);
    if (now)
        printf("lrrssical: %s, LF table %s%.0f MHz: top step %.2f dB gain, %.2f dB NF; last send %s\n",
               s_rssi_cal_hold ? "held" : "auto",
               s_rssi_cal_hold ? "as measured near " : "estimated for ",
               s_rssi_cal_hold == RSSI_CAL_LF_490 ? 490.0 : s_rssi_cal_hold ? 890.0 :
               s_rssi_cal_lf ? s_rssi_cal_lf * (RSSI_CAL_BUCKET_HZ / 1e6) : 890.0,
               now[top].gain_q2 / 4.0, now[top].nf_q2 / 4.0, esp_err_to_name(s_rssi_cal_err));
    else printf("lrrssical: the part's own table; last send %s\n", esp_err_to_name(s_rssi_cal_err));
    return 0;
}

#ifdef ESP_PLATFORM
#include "lr2021_zb.inc"
#if CONFIG_LS_LR_LAB_CMDS
#include "lr2021_cell.inc"
#endif
#if LS_HAS_LAKE_TV && !LS_TV_RX_USB
#include "lr2021_tv.inc"
#endif
#endif

int lr20xx_clock_command(int argc, char **argv)
{
#ifdef ESP_PLATFORM
    if (argc > 1 && !strcmp(argv[1], "zb")) return zb_command(argc, argv);
#if LS_HAS_LAKE_TV && !LS_TV_RX_USB
    if (argc > 1 && !strcmp(argv[1], "tv")) return tv_console(argc, argv);
#endif
#endif
    if (argc > 1 && !strcmp(argv[1], "lrrssical")) {
        if (!ls_lora_hw_lock_wait()) return lr_busy();
        const int rc = lrrssical_command(argc, argv);
        ls_lora_hw_unlock();
        return rc;
    }
    if (argc > 1 && !strcmp(argv[1], "lrroute")) return lrroute_command(argc, argv);
    if (argc > 1 && !strcmp(argv[1], "lrreads")) return lrreads_command(argc, argv);
    if (argc > 1 && !strcmp(argv[1], "lrspi")) {
        static const struct { const char *mhz; uint32_t hz; } RUNG[] = {
            {"26", 26666666u}, {"20", 20000000u}, {"16", 16000000u},
            {"13", 13333333u}, {"10", 10000000u}, {"8", 8000000u},
        };
        uint32_t want = 0;
        for (size_t i = 0; argc == 3 && i < sizeof(RUNG) / sizeof(RUNG[0]); i++)
            if (!strcmp(argv[2], RUNG[i].mhz)) want = RUNG[i].hz;
        if (argc != 2 && (argc != 3 || !want)) {
            puts("usage: lora lrspi [26|20|16|13|10|8]  (MHz, saved)"); return 1;
        }
        if (lr20xx_stream_source2_active() || !ls_lora_hw_try_lock()) {
            puts("lrspi: radio busy"); return 1;
        }
        esp_err_t err = want ? ls_lora_hw_capture_set_hz(want) : ESP_OK;
        if (want && err == ESP_OK) {
            (void)settings_set_lr_spi_hz(want);
            s_fast_refusals = 0;
            if (lr_wf_chip_retry) lr_wf_chip_retry();
        }
        const uint32_t saved = settings_get_lr_spi_hz();
        printf("lrspi: capture_spi_hz=%lu saved=%.2f MHz%s refusals=%u result=%s\n", (unsigned long)ls_lora_hw_capture_hz(),
               (saved ? saved : CAPTURE_HZ_FAST) / 1e6, saved ? "" : " (default)", s_fast_refusals, esp_err_to_name(err));
        ls_lora_hw_unlock();
        return err == ESP_OK ? 0 : 1;
    }
    if (argc > 1 && (!strcmp(argv[1], "lrcpu") || !strcmp(argv[1], "lrpull"))) {
        const bool cpu = !strcmp(argv[1], "lrcpu");
        if (argc == 3 && strcmp(argv[2], "on") && strcmp(argv[2], "off")) {
            printf("usage: lora %s [on|off]\n", argv[1]); return 1;
        }
        esp_err_t err = ESP_OK;
        if (argc == 3) {
            if (lr20xx_stream_source2_active() || !ls_lora_hw_try_lock()) { puts("radio busy"); return 1; }
            const bool on = !strcmp(argv[2], "on");
            if (cpu) ls_lora_hw_set_fast_cpu(on); else err = ls_lora_hw_set_bus_pulls(on);
            ls_lora_hw_unlock();
        }
        if (cpu) printf("lrcpu: I/Q frames by %s (RAM only)\n", ls_lora_hw_fast_cpu() ? "CPU registers" : "IDF polled transactions");
        else printf("lrpull: bus pulls %s (SCLK down, MOSI/MISO up; RAM only) %s\n",
                    ls_lora_hw_bus_pulls() ? "on" : "off", esp_err_to_name(err));
        return err == ESP_OK ? 0 : 1;
    }
    if (argc > 1 && !strcmp(argv[1], "lrdma")) {
        if (argc == 3 && (!strcmp(argv[2], "on") || !strcmp(argv[2], "off")))
            ls_lora_hw_capture_set_dma(!strcmp(argv[2], "on"));
        else if (argc != 2) { puts("usage: lora lrdma [on|off]"); return 1; }
        printf("lrdma: FIFO reads by %s%s\n", ls_lora_hw_capture_dma_ready() ? "DMA" : "CPU registers",
               ls_lora_hw_capture_dma() && !ls_lora_hw_capture_dma_ready() ? " (DMA asked for, no buffers)" : "");
        return 0;
    }
    if (argc > 1 && !strcmp(argv[1], "lrfcorr")) return fcorr_command(argc, argv);
    if (argc > 1 && !strcmp(argv[1], "lrtxgrid")) return txgrid_command(argc, argv);
    if (argc > 1 && !strcmp(argv[1], "lrrx")) return rxstat_command(argc, argv);
    if (argc > 1 && !strcmp(argv[1], "lrirq")) return irq_gate_command(argc, argv);
    if (argc > 1 && !strcmp(argv[1], "lrtx-upload")) return lrtx_upload_command(argc, argv);
    if (argc > 1 && !strcmp(argv[1], "lrtx-send")) return lrtx_send_command(argc, argv);
    if (argc > 1 && !strcmp(argv[1], "lrfifo-size")) {
        uint32_t n = 0;
        if (argc != 2 && (argc != 3 || !probe_number(argv[2], 1024, &n) ||
                         (n != 256 && n != 1024))) {
            puts("usage: lora lrfifo-size [256|1024]"); return 1;
        }
        if (!ls_lora_hw_lock_wait()) return lr_busy();
        if (argc == 3) s_iq_fifo_capacity = n;
        printf("lrfifo-size: %u (next raw-IQ session)\n", s_iq_fifo_capacity);
        ls_lora_hw_unlock();
        return 0;
    }
    if (argc > 1 && !strcmp(argv[1], "lrfifo")) return capture_fifo_probe_command(argc, argv);
    if (argc > 1 && !strcmp(argv[1], "lrprobe")) return lrprobe_command(argc, argv);
#if LR_BENCH_CMDS
    if (argc > 1 && !strcmp(argv[1], "lrbleiq")) return lrbleiq_command(argc, argv);
    if (argc > 1 && !strcmp(argv[1], "lrbleconn")) return lrbleconn_command(argc, argv);
#endif
    if (argc > 1 && !strcmp(argv[1], "lrble")) return lrble_command(argc, argv);
    if (argc > 1 && !strcmp(argv[1], "lrgain")) {
        if (argc >= 3 && !strcmp(argv[2], "read")) return gain_read_command(argc, argv);
        if (argc == 3) {
            uint32_t g = 0;
            if (!strcmp(argv[2], "auto")) s_iq_gain_mode = LS_IQ_GAIN_AUTO;
            else if (!strcmp(argv[2], "chip")) s_iq_gain_mode = LS_IQ_GAIN_CHIP;
            else if (probe_number(argv[2], 13, &g) && g) s_iq_gain_mode = (int)g;
            else { puts("usage: lora lrgain [auto|chip|1..13]"); return 1; }
        } else if (argc != 2) { puts("usage: lora lrgain [auto|chip|1..13]"); return 1; }
        const int m = s_iq_gain_mode;
        char mode[12];
        if (m == LS_IQ_GAIN_AUTO) snprintf(mode, sizeof mode, "auto");
        else if (m == LS_IQ_GAIN_CHIP) snprintf(mode, sizeof mode, "chip");
        else snprintf(mode, sizeof mode, "fixed %d", m);
        LS_PRINTF(fmt_ls_lora_lr20xx_lrgain_mode_next_i, "lrgain: mode=%s (next I/Q session) | last session: step=%d ups=%lu downs=%lu write_errors=%lu\n",
               mode, s_iqagc.gain, (unsigned long)s_iqagc.ups, (unsigned long)s_iqagc.downs,
               (unsigned long)s_iqagc.write_errors);
        return 0;
    }
    if (argc > 1 && !strcmp(argv[1], "lrfifo-check")) return checked_fifo_probe_command(argc, argv);
    if (argc > 1 && !strcmp(argv[1], "lrmem")) return memory_probe_command(argc, argv);
    if (argc > 1 && !strcmp(argv[1], "lrproof")) return pram_proof_command(argc);
    if (argc > 1 && !strcmp(argv[1], "lrair")) return air_command(argc, argv);
    if (argc > 1 && !strcmp(argv[1], "lrchip")) return cop_command(argc, argv);
    if (argc > 1 && !strcmp(argv[1], "lrscan")) return lrscan_command(argc, argv);
    if (argc > 1 && !strcmp(argv[1], "lrchipddc")) return lrddc_command(argc, argv);
    if (argc > 1 && !strcmp(argv[1], "lrchipskip")) return lrchipskip_command(argc, argv);
    if (argc > 1 && !strcmp(argv[1], "lrcap")) return capture_probe_command(argc);
#ifdef ESP_PLATFORM
#if CONFIG_LS_LR_LAB_CMDS
    if (argc > 1 && !strcmp(argv[1], "lrft8")) return lrft8_command(argc, argv);
    if (argc > 1 && !strcmp(argv[1], "lrcell")) return lrcell_command(argc, argv);
#endif
#endif
#if LS_TX_UNLOCKED_BUILD
    if (argc > 1 && !strcmp(argv[1], "lrx")) return lrx_command(argc, argv);
#endif
    return clock_reg_command(argc, argv);
}

static void lr_stop(void)
{
    /* The part may have lost power: forget the sessions and the
       configuration, send it nothing. */
    s_exp_active = false;
#ifdef ESP_PLATFORM
    atomic_store(&zb_recording, 0);
#endif
    memset(&ms, 0, sizeof(ms));
    memset(&lr, 0, sizeof(lr));
    s_bound = false;
    memset(&s_info, 0, sizeof(s_info));
    s_stat = 0;
    s_irq = 0;
    s_rf_hz = 0;
    s_prog_hz = 0;
    s_tx_retuned = false;
    s_pa_lf = false;
    s_agc_forced = false;
    s_reset_seen = false;
    s_fail_run = 0;
    s_recovered = false;
    s_recover_gap_us = RECOVER_GAP_MIN_US;
}

#if LS_BOARD_DEVIATION
#include "lr2021_deviation_packet.inc"
#endif

const ls_lora_ops_t ls_lora_lr20xx_ops = {
    .kind = LS_LORA_CHIP_LR20XX,
    .name = "LR20xx",
    .caps = lr_caps,
    .status = lr_status,
    .read_reg = lr_read_reg,
    .configure = lr_configure,
    .cfg = lr_cfg,
    .receive = lr_receive,
    .is_receiving = lr_is_receiving,
    .is_transmitting = lr_is_transmitting,
    .send = lr_send,
    .send_done = lr_send_done,
    .poll = lr_poll,
    .rx_no_crc = lr_rx_no_crc,
    .activity = lr_activity,
    .rssi_inst = lr_rssi_inst,
    .airtime_ms = lr_airtime_ms,
    .fsk_begin = lr_fsk_begin,
    .fsk_poll = lr_fsk_poll,
    .fsk_send = lr_fsk_send,
    .ook_send = lr_ook_send,
    .fsk_receive = lr_fsk_receive,
    .fsk_end = lr_fsk_end,
    .fsk_active = lr_fsk_active,
    .fsk_retune = lr_fsk_retune,
    .rx_retune = lr_rx_retune,
    .fsk_stream_read = lr_fsk_stream_read,
    .scan_begin = lr_scan_begin,
    .scan_sweep = lr_scan_sweep,
    .scan_pass = lr_scan_pass,
    .scan_end = lr_scan_end,
    .scanning = lr_scanning,
    .scan_profile = lr_scan_profile,
    .modes_begin = lr_modes_begin,
    .modes_poll = lr_modes_poll,
    .modes_set_gain = lr_modes_set_gain,
    .modes_end = lr_modes_end,
    .modes_active = lr_modes_active,
    .modes_tuning = lr_modes_tuning,
    .modes_set_boost = lr_modes_set_boost,
    .modes_set_bw = lr_modes_set_bw,
    .modes_set_thresh = lr_modes_set_thresh,
    .modes_read_thresh = lr_modes_read_thresh,
    .ook_begin = lr_ook_begin,
    .ook_poll = lr_ook_poll,
    .ook_end = lr_ook_end,
    .ook_active = lr_ook_active,
    .diagnostics = lr_diagnostics,
    .stop = lr_stop,
    .name_fn = lr_name,
};

#else  /* no LoRa socket, or this board does not probe for an LR20xx */

/* REC, P25 and the LR waterfall session link on every board and ask the
   I/Q stream first; with no LR20xx it is never active and never starts. */
esp_err_t lr20xx_stream(const lr20xx_iq_config_t *config, unsigned duration_ms,
        lr20xx_iq_block_sink_t sink, void *context, lr20xx_stream_result_t *result)
{
    (void)config; (void)duration_ms; (void)sink; (void)context;
    if (result) { memset(result, 0, sizeof(*result)); result->capture_error = ESP_ERR_NOT_SUPPORTED; }
    return ESP_ERR_NOT_SUPPORTED;
}
bool lr20xx_stream_source2_active(void) { return false; }
void lr20xx_stream_live_cancel(void) {}
esp_err_t lr20xx_chip_spectrum(const lr20xx_chip_spec_cfg_t *cfg, lr20xx_chip_spec_sink_t sink,
                               void *ctx, lr20xx_chip_result_t *out)
{
    (void)cfg; (void)sink; (void)ctx;
    if (out) { memset(out, 0, sizeof(*out)); out->error = ESP_ERR_NOT_SUPPORTED; }
    return ESP_ERR_NOT_SUPPORTED;
}
esp_err_t lr20xx_chip_sweep(const lr20xx_chip_sweep_cfg_t *cfg, float *dbm, lr20xx_chip_result_t *out)
{
    (void)cfg; (void)dbm;
    if (out) { memset(out, 0, sizeof(*out)); out->error = ESP_ERR_NOT_SUPPORTED; }
    return ESP_ERR_NOT_SUPPORTED;
}
void lr20xx_scan_wide(int cols) { (void)cols; }
bool lr20xx_scan_fft_ok(void) { return false; }
int lr20xx_scan_wide_cols(void) { return 0; }
int lr20xx_scan_wide_points(void) { return 0; }
int lr20xx_scan_wide_at(void) { return 0; }
bool lr20xx_scan_is_wide(void) { return false; }
uint32_t lr20xx_scan_wide_passes(void) { return 0; }
uint32_t lr20xx_scan_wide_gap_ms(void) { return 0; }
void lr20xx_chip_stats(lr20xx_chip_stats_t *out) { if (out) memset(out, 0, sizeof(*out)); }
bool lr20xx_chip_health(lr20xx_health_t *out) { (void)out; return false; }
esp_err_t lr20xx_chip_ddc_live(const lr20xx_chip_ddc_cfg_t *cfg, lr20xx_chip_ddc_sink_t sink, void *ctx,
                               lr20xx_chip_ddc_result_t *out)
{
    (void)cfg; (void)sink; (void)ctx;
    if (out) { memset(out, 0, sizeof(*out)); out->error = ESP_ERR_NOT_SUPPORTED; }
    return ESP_ERR_NOT_SUPPORTED;
}
esp_err_t lr20xx_chip_scan_counters_locked(lr20xx_chip_scan_stats_t *stats)
{ (void)stats; return ESP_ERR_NOT_SUPPORTED; }
#ifdef ESP_PLATFORM
#include "lr2021_survey.h"
esp_err_t lr20xx_link_window(lr_link_detect_t *link, lr_link_cursor_t *cursor, int64_t end,
                             lr_survey_keep_t keep, lr_link_window_t *out)
{ (void)link; (void)cursor; (void)end; (void)keep; (void)out; return ESP_ERR_NOT_SUPPORTED; }
esp_err_t lr20xx_reader_window(int64_t end, lr_survey_keep_t keep, lr_reader_detect_t *out)
{ (void)end; (void)keep; (void)out; return ESP_ERR_NOT_SUPPORTED; }
esp_err_t lr20xx_detect_readers(unsigned seconds, lr_reader_detect_t *out)
{ (void)seconds; (void)out; return ESP_ERR_NOT_SUPPORTED; }
esp_err_t lr20xx_detect_links(unsigned seconds, lr_link_survey_t *out)
{ (void)seconds; (void)out; return ESP_ERR_NOT_SUPPORTED; }
int lr20xx_detect_command(int argc, char **argv)
{ (void)argc; (void)argv; puts("lora: survey requires an LR2021"); return 1; }
#endif
esp_err_t lr20xx_chip_cad_scan(const lr20xx_chip_scan_cfg_t *cfg, lr20xx_cad_sink_t sink,
                               void *ctx, lr20xx_chip_result_t *out)
{
    (void)cfg; (void)sink; (void)ctx;
    if (out) { memset(out, 0, sizeof(*out)); out->error = ESP_ERR_NOT_SUPPORTED; }
    return ESP_ERR_NOT_SUPPORTED;
}
esp_err_t lr20xx_chip_lora_scan(const lr20xx_chip_scan_cfg_t *cfg, lr20xx_chip_scan_sink_t sink, void *ctx,
                                lr20xx_chip_scan_stats_t *stats, lr20xx_chip_result_t *out)
{
    (void)cfg; (void)sink; (void)ctx;
    if (stats) memset(stats, 0, sizeof(*stats));
    if (out) { memset(out, 0, sizeof(*out)); out->error = ESP_ERR_NOT_SUPPORTED; }
    return ESP_ERR_NOT_SUPPORTED;
}
esp_err_t lr20xx_stream_source2_live(lr20xx_iq_sink_t sink, void *context,
                                    lr20xx_stream_result_t *result)
{
    (void)sink; (void)context; (void)result;
    return ESP_ERR_NOT_SUPPORTED;
}
esp_err_t lr20xx_stream_live(const lr20xx_iq_config_t *config, lr20xx_iq_block_sink_t sink,
                             void *context, lr20xx_stream_result_t *result)
{
    (void)config; (void)sink; (void)context;
    if (result) { memset(result, 0, sizeof(*result)); result->capture_error = ESP_ERR_NOT_SUPPORTED; }
    return ESP_ERR_NOT_SUPPORTED;
}
lr20xx_rx_path_t lr20xx_path_for_hz(uint32_t hz) { (void)hz; return LR20XX_PATH_LF; }
esp_err_t lr20xx_set_agc_gain(uint8_t step) { (void)step; return ESP_ERR_NOT_SUPPORTED; }
/* The TUI's LR2021 experiments link everywhere it is built. */
esp_err_t lr20xx_get_gfsk_rx_stats(lr20xx_gfsk_rx_stats_t *out)
{
    if (out) memset(out, 0, sizeof(*out));
    return ESP_ERR_NOT_SUPPORTED;
}
esp_err_t lr20xx_exp_begin(lr20xx_engine_t engine, unsigned preset, unsigned channel, unsigned fec)
{
    (void)engine; (void)preset; (void)channel; (void)fec;
    return ESP_ERR_NOT_SUPPORTED;
}
int lr20xx_exp_poll(uint8_t *buf, size_t size, lr20xx_engine_packet_t *out)
{
    (void)buf; (void)size; (void)out;
    return 0;
}
esp_err_t lr20xx_exp_end(void) { return ESP_OK; }

esp_err_t lr20xx_zb_start(unsigned channel) { (void)channel; return ESP_ERR_NOT_SUPPORTED; }
esp_err_t lr20xx_zb_listen(unsigned channel) { (void)channel; return ESP_ERR_NOT_SUPPORTED; }
esp_err_t lr20xx_zb_hop(unsigned channel) { (void)channel; return ESP_ERR_NOT_SUPPORTED; }
esp_err_t lr20xx_zb_stop(void) { return ESP_ERR_NOT_SUPPORTED; }
bool lr20xx_zb_read(lr20xx_zb_frame_t *out) { (void)out; return false; }

#endif
