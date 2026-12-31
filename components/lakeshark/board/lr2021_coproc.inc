/* Programs on the LR2021's own CPU. Alex Beal's lr2021-re found the 32 MHz
 * ARCv2 core inside the part and how to run code from its 4 KB Patch RAM;
 * lr2021_pram_image.h is his program (MIT). It adds ActivatePram (0x012D)
 * sub-commands: 9 captures raw I/Q, runs a 256-point FFT and converts to dB
 * on the chip, 1 steps the receiver across a band summing instant RSSI.
 * The host reads 256 bytes a frame back instead of the samples, and does no
 * FFT. Included by the LR20xx board driver for its lock, state and recovery.
 *
 * Nothing here loads Semtech's own patch, so all of PRAM is free. NRESET
 * clears it: every session uploads the program, and ends with the same
 * reset and LoRa reprogram the I/Q stream ends with. */
#include "../core/ls_mem_plain.h"
#include "lr2021_pram_image.h"
#include "lr2021_scan_image.h"
#include "lr2021_ddc_image.h"
#include "lr_fine.h"

#define COP_PRAM_HOST   0x801000u   /* write window */
#define COP_PRAM_CPU    0x101000u   /* where the program runs and reads back */
#define COP_SWEEP_OUT   0x101C80u   /* entry 1: u16 RSSI sums */
#define COP_SWEEP_MAX   400u        /* points per entry-1 call (its buffer holds 448) */
#define COP_FFT_DB      0x807B00u   /* entry 9: 256 x u8 half-dB */

typedef struct {
    uint32_t sessions, frames, sweeps, points, uploads, upload_fail;
    uint32_t input_retries, input_recovered;
    uint32_t last_chip_us, max_chip_us, last_read_us;
    int64_t last_call_us;  /* immediately before issuing the entry-9 call */
    esp_err_t last_error;
} cop_stats_t;
static cop_stats_t s_cop;

/* Radio recovery resets the command status and error register. Keep the last
   failed FFT session's evidence in RAM while the driver still owns the part. */
typedef struct {
    int chip_errors;
    unsigned trace_count;
    struct { uint16_t op, stat; } trace[4];
} cop_evidence_t;
typedef struct {
    const char *stage;
    uint32_t session, hz, frames;
    uint8_t segments;
    esp_err_t error, recovery;
    int returned_segments, capture_pointer;
    cop_evidence_t evidence;
} cop_fft_fault_t;
static cop_fft_fault_t s_fft_fault;

static void cop_evidence_locked(cop_evidence_t *e, esp_err_t err)
{
    e->trace_count = 0;
    e->chip_errors = -1;
    for (unsigned i = 0; i < 4 && i < s_trace_n; i++) {
        const unsigned k = (s_trace_n - 1 - i) % TRACE_N;
        e->trace[i].op = s_trace[k].op;
        e->trace[i].stat = s_trace[k].stat;
        e->trace_count++;
    }
    uint16_t errors;
    if (err == ESP_ERR_INVALID_RESPONSE && lr20xx_get_errors(&errors) == ESP_OK)
        e->chip_errors = errors;
}

/* One command on the packet buffer, the answer after a BUSY wait as long as
   the chip program needs (a 400-point sweep takes most of a second). */
static esp_err_t cop_call_locked(const uint8_t *args, size_t n, uint8_t *out, size_t m, int busy_ms)
{
    uint8_t *pkt = ls_lora_hw_pkt();
    if (!pkt) return ESP_ERR_INVALID_STATE;
    if (2 + n > FIFO_READ_MAX || 2 + m > FIFO_READ_MAX) return ESP_ERR_INVALID_SIZE;
    if (!ls_lora_hw_wait_not_busy(20)) { s_fail_run++; return ESP_ERR_TIMEOUT; }
    pkt[0] = 0x01; pkt[1] = 0x2D;
    memcpy(pkt + 2, args, n);
    esp_err_t err = frame(pkt, 2 + n);
    if (err != ESP_OK) return err;
    if (!ls_lora_hw_wait_not_busy(busy_ms)) { s_fail_run++; return ESP_ERR_TIMEOUT; }
    memset(pkt, 0, 2 + m);
    err = frame(pkt, 2 + (m ? m : 2));
    if (err != ESP_OK) return err;
    if (!lr20xx_stat_plausible(s_stat) || s_stat == 0x0000 || LR20XX_STAT_CMD(s_stat) < LR20XX_CMD_OK)
        return ESP_ERR_INVALID_RESPONSE;
    if (m && out) memcpy(out, pkt + 2, m);
    s_fail_run = 0;
    return ESP_OK;
}

/* ReadRegMem32 of up to 64 words in one answer frame (32 in the capture SPI mode's\n   64-byte frames: callers there ask for 15); bytes in memory order. */
static esp_err_t cop_mem_read_locked(uint32_t addr, uint8_t *out, unsigned words)
{
    uint8_t *pkt = ls_lora_hw_pkt();
    if (!pkt) return ESP_ERR_INVALID_STATE;
    if (!words || words > 64) return ESP_ERR_INVALID_ARG;
    if (!ls_lora_hw_wait_not_busy(20)) { s_fail_run++; return ESP_ERR_TIMEOUT; }
    pkt[0] = (uint8_t)(LR20XX_OP_READ_REG >> 8); pkt[1] = (uint8_t)LR20XX_OP_READ_REG;
    pkt[2] = (uint8_t)(addr >> 16); pkt[3] = (uint8_t)(addr >> 8); pkt[4] = (uint8_t)addr;
    pkt[5] = (uint8_t)words;
    esp_err_t err = frame(pkt, 6);
    if (err != ESP_OK) return err;
    if (!ls_lora_hw_wait_not_busy(20)) { s_fail_run++; return ESP_ERR_TIMEOUT; }
    memset(pkt, 0, 2 + 4 * words);
    err = frame(pkt, 2 + 4 * words);
    if (err != ESP_OK) return err;
    if (!lr20xx_stat_plausible(s_stat) || s_stat == 0x0000 || LR20XX_STAT_CMD(s_stat) < LR20XX_CMD_OK)
        return ESP_ERR_INVALID_RESPONSE;
    /* Words come big-endian off the wire. */
    for (unsigned i = 0; i < words; i++)
        for (unsigned b = 0; b < 4; b++) out[4 * i + b] = pkt[2 + 4 * i + 3 - b];
    return ESP_OK;
}

/* The two programs: pram.bin (sweep, FFT) answers entry 2 "LRC1", scan.bin
   (the channel scanner) "SCN2". One is in PRAM at a time. */
typedef struct { const uint32_t *words; unsigned n; const uint8_t *hello; size_t hello_n; const char *magic; } cop_image_t;
static const uint8_t COP_HELLO_PRAM[2] = {2, 0xAB}, COP_HELLO_SCAN[1] = {2};
static const cop_image_t COP_PRAM = {lr2021_pram_image, LR2021_PRAM_WORDS, COP_HELLO_PRAM, 2, "LRC1"};
static const cop_image_t COP_SCAN = {lr2021_scan_image, LR2021_SCAN_WORDS, COP_HELLO_SCAN, 1, "SCN2"};
/* DDC4 carries the doorbell too (lr2021-chip-programs 3d06664 is in its
   history): one image, the bell is on when its IRQ bits are non-zero. */
static const cop_image_t COP_DDC = {lr2021_ddc_image, LR2021_DDC_WORDS, COP_HELLO_SCAN, 1, "DDC4"};
static const cop_image_t *s_cop_image;

static bool cop_hello_locked(const cop_image_t *img)
{
    uint8_t r[6] = {0};
    return cop_call_locked(img->hello, img->hello_n, r, img == &COP_PRAM ? 6 : 4, 20) == ESP_OK &&
           !memcmp(r, img->magic, 4);
}

/* A successful SPI transaction and CMD_OK do not guarantee that a PRAM
   write stuck. Check the host window while it is still writable. After
   activation only verify the execution window, never patch live code. */
static esp_err_t cop_verify_locked(const cop_image_t *img, uint32_t base)
{
    unsigned repairs = 0;
    for (unsigned i = 0; i < img->n; i += 32) {
        LORA_TABLE static uint8_t b[128];
        LS_PLAIN_STATIC(b);
        const unsigned n = img->n - i > 32 ? 32 : img->n - i;
        esp_err_t err = cop_mem_read_locked(base + 4u * i, b, n);
        if (err != ESP_OK) return err;
        for (unsigned j = 0; j < n; j++) {
            const uint32_t w = b[4 * j] | (uint32_t)b[4 * j + 1] << 8 | (uint32_t)b[4 * j + 2] << 16 |
                               (uint32_t)b[4 * j + 3] << 24;
            const unsigned k = i + j;
            if (w == img->words[k]) continue;
            ESP_LOGW(TAG, "chip program %s at %06lx: expected %08lx, read %08lx",
                     img->magic, (unsigned long)(base + 4u * k),
                     (unsigned long)img->words[k], (unsigned long)w);
            if (base != COP_PRAM_HOST || repairs >= 8) return ESP_ERR_INVALID_CRC;
            repairs++;
            const uint32_t addr = base + 4u * k;
            err = lr20xx_write_reg32(addr, img->words[k]);
            uint32_t check;
            if (err == ESP_OK) err = lr20xx_read_reg32(addr, &check);
            if (err != ESP_OK) return err;
            if (check != img->words[k]) return ESP_ERR_INVALID_CRC;
        }
    }
    if (repairs) ESP_LOGW(TAG, "chip program repaired %u PRAM words", repairs);
    return ESP_OK;
}

/* Standby, the image into PRAM, ActivatePram, the image read back where it
   runs, and its hello. A different program already active goes first, by
   the reset (an active program's write window moves). Under the lock. */
static esp_err_t cop_upload_image_locked(const cop_image_t *img)
{
    if (s_cop_loaded && s_cop_image == img) return ESP_OK;
    if (s_cop_loaded) { s_recovered = false; (void)recover_locked("chip program swap"); }
    s_cop.uploads++;
    /* On P4 the queued DMA path lost whole words during startup, even at
       1 MHz. Use the CPU FIFO for the upload and both verification passes. */
    const bool fifo = ls_lora_hw_pram_begin();
    esp_err_t err = step_ok(lr20xx_set_standby(false), "chip program standby");
    for (unsigned i = 0; err == ESP_OK && i < img->n; i++)
        err = lr20xx_write_reg32(COP_PRAM_HOST + 4u * i, img->words[i]);
    if (err == ESP_OK) err = cop_verify_locked(img, COP_PRAM_HOST);
    if (err == ESP_OK) {
        const uint8_t activate = 0;
        err = lr20xx_write(0x012D, &activate, 1);
        if (err == ESP_OK) err = lr20xx_check_last_ok();
    }
    if (err == ESP_OK) err = cop_verify_locked(img, COP_PRAM_CPU);
    if (err == ESP_OK && !cop_hello_locked(img)) err = ESP_ERR_INVALID_RESPONSE;
    if (fifo) (void)ls_lora_hw_capture_fast(false);
    s_cop_loaded = err == ESP_OK;
    s_cop_image = s_cop_loaded ? img : NULL;
    if (err != ESP_OK) { s_cop.upload_fail++; ESP_LOGW(TAG, "chip program upload: %s", esp_err_to_name(err)); }
    return err;
}
static esp_err_t cop_upload_locked(void) { return cop_upload_image_locked(&COP_PRAM); }

/* The same conditions the I/Q stream asks for: the 1.24 ROM the program was
   built against, and the ordinary LoRa owner with nothing else on the part. */
static esp_err_t cop_state_ok_locked(void)
{
    return s_bound && s_info.lr2021 && s_info.fw_major == 1 && s_info.fw_minor == 24 &&
           lr.cfg_valid && !lr.tx_busy && !lr.scanning && !lr.fsk_active && !ms.active &&
           !s_exp_active ? ESP_OK : ESP_ERR_INVALID_STATE;
}

/* The part back to LoRa the way stream_start leaves it. */
static esp_err_t cop_finish_locked(bool rx, const char *why)
{
    (void)lr20xx_set_standby(false);
    s_recovered = false;
    esp_err_t err = recover_locked(why);
    if (err == ESP_OK) {
        lr.rearm = false;
        err = program_lora();
        if (err == ESP_OK && rx) err = lr_receive();
    }
    return err;
}

/* Receive set up for the capture: LoRa modulation at the bandwidth that sets
   the sample rate (4 x bw: 62.5 kHz -> 250 kS/s), then raw packet type 0x0B.
   The program's entry 9 runs the capture and SetRx itself. */
static esp_err_t cop_tune_input_locked(uint32_t hz, lr20xx_rx_path_t path, cop_evidence_t *e)
{
    for (unsigned attempt = 0;; attempt++) {
        esp_err_t err = lr20xx_calib_fe_hz(hz, path);
        if (err == ESP_OK) err = lr20xx_wait_ready(200);
        if (err == ESP_OK) err = step_ok(lr20xx_set_rf_frequency(hz), "chip program tune");
        if (err != ESP_OK) return err;
        err = step_ok(lr20xx_set_rx_path(path, path == LR20XX_PATH_HF ? 4 : 0), "chip program input");
        if (attempt) {
            if (err == ESP_OK) s_cop.input_recovered++;
            return err;
        }
        if (err != ESP_ERR_INVALID_RESPONSE) return err;
        cop_evidence_locked(e, err);
        if (!(e->chip_errors & LR20XX_ERR_SRC_SATURATION)) return err;   /* other bits may be set too */
        /* On the bench SetRfFrequency could be accepted even when CalibFE
           flagged saturation. SetRxPath then refused the input. */
        s_cop.input_retries++;
        ESP_LOGW(TAG, "FFT input recalibration at %lu Hz, errors 0x%04X",
                 (unsigned long)hz, (unsigned)e->chip_errors);
        e->trace_count = 0; /* A later failure needs its own evidence. */
        err = step_ok(lr20xx_clear_errors(), "chip program clear saturation");
        if (err != ESP_OK) return err;
        vTaskDelay(pdMS_TO_TICKS(5) ? pdMS_TO_TICKS(5) : 1);
    }
}

static esp_err_t cop_program_rx_locked(uint32_t hz, uint32_t bw_hz, uint8_t gain, cop_evidence_t *e)
{
    const lr20xx_rx_path_t path = lr20xx_path_for_hz(hz);
    const lr20xx_lora_bw_t bw = lr20xx_lora_bw_nearest(bw_hz);
    const uint8_t lora = LR20XX_PKT_TYPE_LORA, raw = 0x0B;
    s_pa_lf = false;
    esp_err_t err = step_ok(lr20xx_clear_errors(), "chip program errors");
    if (err == ESP_OK) err = step_ok(lr20xx_write(0x0207, &lora, 1), "chip program packet type");
    if (err == ESP_OK) err = cop_tune_input_locked(hz, path, e);
    if (err == ESP_OK) err = step_ok(lr20xx_lora_set_modulation(7, bw.code, 1, false), "chip program modulation");
    if (err == ESP_OK) err = step_ok(lr20xx_set_agc_gain(gain), "chip program gain");
    if (err == ESP_OK) err = step_ok(lr20xx_write(0x0207, &raw, 1), "chip program raw type");
    return err;
}

esp_err_t lr20xx_chip_spectrum(const lr20xx_chip_spec_cfg_t *cfg, lr20xx_chip_spec_sink_t sink,
                               void *ctx, lr20xx_chip_result_t *out)
{
    lr20xx_chip_result_t res = {0};
    if (!cfg || !sink || cfg->nseg < 1 || cfg->nseg > 4 || cfg->gain > 13 ||
        cfg->hz < LR20XX_CHIP_RX_MIN_HZ || cfg->hz > LR20XX_FREQ_MAX_HZ) {
        if (out) { *out = res; out->error = ESP_ERR_INVALID_ARG; }
        return ESP_ERR_INVALID_ARG;
    }
    /* The I/Q stream's ownership flag: a decoder or a second waterfall asking
       for the part meanwhile is refused instead of waiting on the lock. */
    bool expected = false;
    if (!atomic_compare_exchange_strong(&s_iq_live_active, &expected, true)) {
        if (out) { *out = res; out->error = ESP_ERR_INVALID_STATE; }
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t err = ls_lora_hw_lock_live() ? cop_state_ok_locked() : ESP_ERR_TIMEOUT;
    const bool rx = lr.rx_mode || lr.rearm;
    const bool touched = err == ESP_OK;
    if (touched) s_cop.sessions++;
    const char *stage = "upload";
    cop_evidence_t evidence = {0};
    int returned_segments = -1, capture_pointer = -1;
    if (err == ESP_OK) err = cop_upload_locked();
    if (err == ESP_ERR_INVALID_CRC || err == ESP_ERR_INVALID_RESPONSE) {
        /* Activation may have moved the PRAM window. Do not write again
           until NRESET has put it back. Keep the original RX lease. */
        ESP_LOGW(TAG, "FFT program verification failed, resetting and retrying once");
        s_recovered = false;
        const esp_err_t reset = recover_locked("chip FFT retry");
        if (reset == ESP_OK) err = cop_upload_locked();
        else ESP_LOGW(TAG, "FFT retry reset failed: %s", esp_err_to_name(reset));
    }
    if (err == ESP_OK) {
        stage = "rx-setup";
        err = cop_program_rx_locked(cfg->hz, cfg->bw_hz, cfg->gain, &evidence);
    }
    LORA_TABLE static uint8_t db[256];   /* console callers have a small stack */
    LS_PLAIN_STATIC(db);
    while (err == ESP_OK) {
        const uint8_t p[3] = {9, cfg->nseg, 0};
        uint8_t r[4] = {0};
        stage = "fft-call";
        const int64_t t0 = esp_timer_get_time();
        err = cop_call_locked(p, 3, r, 4, 50);
        const int64_t t1 = esp_timer_get_time();
        if (err != ESP_OK) break;
        /* Entry 9 returns the completed segment count and the capture
           pointer in bytes. Reject mismatches before reading the bins. */
        if (r[0] != 0 || r[1] != cfg->nseg ||
            (((unsigned)r[2] << 8) | r[3]) < 512u * cfg->nseg) {
            stage = "fft-segments";
            returned_segments = ((int)r[0] << 8) | r[1];
            capture_pointer = ((int)r[2] << 8) | r[3];
            err = ESP_ERR_INVALID_RESPONSE;
            break;
        }
        stage = "bins-first";
        err = cop_mem_read_locked(COP_FFT_DB, db, 32);
        if (err != ESP_OK) break;
        stage = "bins-second";
        err = cop_mem_read_locked(COP_FFT_DB + 128u, db + 128, 32);
        if (err != ESP_OK) break;
        res.frames++;
        s_cop.frames++;
        s_cop.last_call_us = t0;
        s_cop.last_chip_us = (uint32_t)(t1 - t0);
        if (s_cop.last_chip_us > s_cop.max_chip_us) s_cop.max_chip_us = s_cop.last_chip_us;
        s_cop.last_read_us = (uint32_t)(esp_timer_get_time() - t1);
        if (!sink(ctx, db, s_cop.last_chip_us)) break;
    }
    res.error = err;
    s_cop.last_error = err;
    if (touched && err != ESP_OK) {
        if (!evidence.trace_count) cop_evidence_locked(&evidence, err);
        s_fft_fault = (cop_fft_fault_t){.session=s_cop.sessions, .hz=cfg->hz, .segments=cfg->nseg,
            .frames=res.frames, .stage=stage, .error=err, .evidence=evidence,
            .returned_segments=returned_segments, .capture_pointer=capture_pointer};
    }
    if (touched) res.recovery_error = cop_finish_locked(rx, "chip spectrum finished");
    if (touched && err != ESP_OK) s_fft_fault.recovery = res.recovery_error;
    ls_lora_hw_unlock();
    atomic_store(&s_iq_live_active, false);
    if (out) *out = res;
    return err != ESP_OK ? err : res.recovery_error;
}

static esp_err_t cop_sweep_frame_locked(const lr20xx_chip_sweep_cfg_t *cfg, float *dbm, uint32_t *count)
{
    esp_err_t err = ESP_OK;
    uint32_t done = 0, cal_hz = 0, avg = cfg->avg;
    while (err == ESP_OK && done < cfg->points) {
        const uint32_t f = cfg->start_hz + done * cfg->step_hz;
        uint32_t n = cfg->points - done;
        if (n > COP_SWEEP_MAX) n = COP_SWEEP_MAX;
        /* Never across the LF/HF split, and a new calibration each 10 MHz. */
        uint32_t span = CALIB_FE_STEP_HZ / cfg->step_hz;
        if (span < 1) span = 1;
        if (n > span) n = span;
        while (n > 1 && lr20xx_path_for_hz(f + (n - 1) * cfg->step_hz) != lr20xx_path_for_hz(f)) n--;
        const uint32_t mid = f + (n / 2) * cfg->step_hz;
        if (!cal_hz || (mid > cal_hz ? mid - cal_hz : cal_hz - mid) >= CALIB_FE_STEP_HZ / 2 ||
            lr20xx_path_for_hz(mid) != lr20xx_path_for_hz(cal_hz)) {
            err = step_ok(lr20xx_set_standby(false), "chip sweep standby");
            if (err == ESP_OK) err = lr20xx_calib_fe_hz(mid, lr20xx_path_for_hz(mid));
            if (err == ESP_OK) err = lr20xx_wait_ready(200);
            if (err == ESP_OK) err = step_ok(lr20xx_set_rf_frequency(f), "chip sweep tune");
            if (err == ESP_OK) err = step_ok(lr20xx_set_rx_path(lr20xx_path_for_hz(mid), 0), "chip sweep input");
            if (err == ESP_OK) err = lr20xx_set_rx(0xFFFFFFu);
            if (err != ESP_OK) break;
            cal_hz = mid;
            /* The first point after entering receive reads garbage: settle on one. */
            const uint8_t p1[15] = {1, (uint8_t)(f >> 24), (uint8_t)(f >> 16), (uint8_t)(f >> 8), (uint8_t)f,
                0, 0, 0, 0, 0, 1, (uint8_t)(cfg->dwell >> 8), (uint8_t)cfg->dwell, 0, 1};
            uint8_t r1[2];
            err = cop_call_locked(p1, sizeof(p1), r1, 2, 50);
            if (err != ESP_OK) break;
        }
        const uint32_t st = cfg->step_hz;
        const uint8_t p[15] = {1, (uint8_t)(f >> 24), (uint8_t)(f >> 16), (uint8_t)(f >> 8), (uint8_t)f,
            (uint8_t)(st >> 24), (uint8_t)(st >> 16), (uint8_t)(st >> 8), (uint8_t)st,
            (uint8_t)(n >> 8), (uint8_t)n, (uint8_t)(cfg->dwell >> 8), (uint8_t)cfg->dwell,
            (uint8_t)(avg >> 8), (uint8_t)avg};
        uint8_t r[2] = {0};
        /* About 2 ms a point at dwell 1000; a generous ceiling over that. */
        err = cop_call_locked(p, sizeof(p), r, 2, (int)(n * (cfg->dwell / 300u + 4u) + 50u));
        if (err == ESP_OK && (((uint32_t)r[0] << 8) | r[1]) != n) err = ESP_ERR_INVALID_RESPONSE;
        for (uint32_t i = 0; err == ESP_OK && i < n; i += 64) {
            LORA_TABLE static uint8_t b[128];
            LS_PLAIN_STATIC(b);
            const uint32_t k = n - i > 64 ? 64 : n - i;
            err = cop_mem_read_locked(COP_SWEEP_OUT + 2u * i, b, (k + 1) / 2);
            for (uint32_t j = 0; err == ESP_OK && j < k; j++)
                dbm[done + i + j] = -(float)(b[2 * j] | (uint32_t)b[2 * j + 1] << 8) / (2.0f * (float)avg);
        }
        if (err == ESP_OK) done += n;
    }
    *count = done;
    return err;
}

/* Entry 1 over n points: the part retunes in continuous receive and sums
   `avg` instant RSSI readings per point after `dwell` x16 loop iterations
   (1000 is about 1.4 ms, what a 62.5 kHz filter needs to settle). */
typedef bool (*cop_sweep_sink_t)(void *ctx, int64_t midpoint_us);

static esp_err_t cop_sweep(const lr20xx_chip_sweep_cfg_t *cfg, float *dbm, lr20xx_chip_result_t *out,
                           cop_sweep_sink_t sink, void *ctx)
{
    lr20xx_chip_result_t res = {0};
    const uint32_t avg = cfg ? cfg->avg : 0;
    if (!cfg || !dbm || !cfg->points || !cfg->step_hz || !avg || avg > 64 || cfg->bw_hz == 0 ||
        cfg->start_hz < LR20XX_CHIP_RX_MIN_HZ ||
        cfg->start_hz + (uint64_t)cfg->step_hz * (cfg->points - 1) > LR20XX_FREQ_MAX_HZ) {
        if (out) { *out = res; out->error = ESP_ERR_INVALID_ARG; }
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t err = ls_lora_hw_lock_live() ? cop_state_ok_locked() : ESP_ERR_TIMEOUT;
    const bool rx = lr.rx_mode || lr.rearm;
    const bool touched = err == ESP_OK;
    if (err == ESP_OK) err = cop_upload_locked();
    /* The filter of the scan plan, on GFSK as the host-driven sweep has it;
       one front-end calibration at the start of each stretch of the band. */
    uint32_t done;
    if (err == ESP_OK) {
        const lr20xx_rx_bw_t bw = lr20xx_fsk_rx_bw(cfg->bw_hz);
        uint32_t rate = bw.hz / 4, dev = bw.hz / 8;
        if (rate < 600) rate = 600;
        if (dev < 600) dev = 600;
        const uint8_t gfsk = LR20XX_PKT_TYPE_GFSK;
        err = step_ok(lr20xx_write(0x0207, &gfsk, 1), "chip sweep packet type");
        if (err == ESP_OK) err = step_lr(lr20xx_gfsk_set_modulation(rate, 0, bw.index, dev), "chip sweep modulation");
    }
    do {
        int64_t start = esp_timer_get_time();
        done = 0;
        if (err == ESP_OK) err = cop_sweep_frame_locked(cfg, dbm, &done);
        res.frames += done;
        s_cop.sweeps++;
        s_cop.points += done;
        if (err != ESP_OK || !sink || !sink(ctx, start + (esp_timer_get_time() - start) / 2)) break;
    } while (true);
    res.error = err;
    s_cop.last_error = err;
    if (touched) res.recovery_error = cop_finish_locked(rx, "chip sweep finished");
    ls_lora_hw_unlock();
    if (out) *out = res;
    return err != ESP_OK ? err : res.recovery_error;
}

esp_err_t lr20xx_chip_sweep(const lr20xx_chip_sweep_cfg_t *cfg, float *dbm, lr20xx_chip_result_t *out)
{
    return cop_sweep(cfg, dbm, out, NULL, NULL);
}

/* ---- the RSSI sweep on the chip ------------------------------------------- *
 * lr_scan_pass hands its passes here while the program is loaded: the same
 * plan, filter, front-end calibration every CALIB_FE_STEP_HZ and pass budget,
 * but the chip retunes and reads RSSI itself, one command a pass instead of
 * four or more a point. The looks of a row are one evenly spaced run of
 * n x looks points (ls_lora_scan_look_hz is linear in looks*i + k), each bin
 * keeping its strongest look. lr.scan_bin counts points here, not bins. */
/* The same band from the chip's FFT instead (lr_wide.h), when the caller asked
 * for it (lr20xx_scan_wide): as many true points as the picture has columns,
 * the rate and the filter chosen for them, looks side by side. A row is the
 * mean power over whole passes in WIDE_ROW_US; a band of more points than are
 * kept (a few hundred MHz) is one pass a row, straight into its columns. */
#define WIDE_ROW_US    85000
#define WIDE_BUDGET_US 4000        /* the radio lock is let go this often */
/* What half-dB zero stands for at the widest rate, dBm. The chip brings every
   capture to the same strength, so half the rate is 3 dB more gain: with a
   steady line beside it the noise was 58 dB (1 Hz) under the line at 125 k,
   1 M and 3.3 MS/s alike. About: from a noise of -166 dBm in 1 Hz. */
#define WIDE_DBM(rate) (-184.0f + 10.0f * log10f((float)(rate) / 3330000.0f))
static int s_wide_cols;                           /* asked for; 0 sweeps RSSI */
static bool s_wide, s_wide_off;
static uint8_t s_wide_fails;                      /* in a row: the third is the last this boot */
static uint32_t s_wide_gap_us;                    /* the longest a frequency went unheard lately */
static int64_t s_wide_last;
static int s_wide_stretch;                        /* the calibrated one, of a very wide band */
EXT_RAM_BSS_ATTR static lr_wide_run_t s_wide_run;
#define WIDE_PLAN (s_wide_run.p)

void lr20xx_scan_wide(int cols)
{
    if (cols && !s_wide_cols && s_wide_fails < 3) s_wide_off = false;     /* a new visit */
    s_wide_cols = cols;
}
bool lr20xx_scan_is_wide(void) { return s_wide; }
uint32_t lr20xx_scan_wide_passes(void) { return (uint32_t)s_wide_run.passes; }
uint32_t lr20xx_scan_wide_gap_ms(void) { return (s_wide_gap_us + 999u) / 1000u; }
int lr20xx_scan_wide_cols(void) { return s_wide ? WIDE_PLAN.cols : 0; }
int lr20xx_scan_wide_points(void) { return s_wide ? lr_wide_points(&WIDE_PLAN) : 0; }
int lr20xx_scan_wide_at(void) { return s_wide ? lr_wide_ready(&s_wide_run) : 0; }
bool lr20xx_scan_fft_ok(void)
{ return s_info.lr2021 && s_info.fw_major == 1 && s_info.fw_minor == 24 && !s_cop_off && !s_wide_off; }

/* The front end calibrated at `mid`, then the capture's filter and rate, and
   a stop that keeps them: the program's own capture command inherits both. */
static esp_err_t cop_wide_input_locked(uint32_t mid)
{
    const uint32_t r = WIDE_PLAN.rate;
    const uint8_t start[10] = {WIDE_PLAN.code, (uint8_t)(r >> 24), (uint8_t)(r >> 16), (uint8_t)(r >> 8), (uint8_t)r,
                               0xD0, 0x00, 0x00, 0x08, 0x00}, keep[6] = {0xFF};
    cop_evidence_t e = {0};
    esp_err_t err = lr20xx_set_standby(false);
    if (err == ESP_OK) err = cop_program_rx_locked(mid, 62500, 13, &e);
    if (err == ESP_OK) err = step_ok(lr20xx_write(0x0290, start, sizeof(start)), "wide capture");
    if (err == ESP_OK) err = step_ok(lr20xx_write(0x0290, keep, sizeof(keep)), "wide capture keep");
    if (err == ESP_OK) lr.cal_hz = mid;
    return err;
}
/* The stretch look k lies in, and where that one is calibrated. */
static int cop_wide_stretch(int k, uint32_t *mid)
{
    const uint32_t lo = WIDE_PLAN.lo, span = WIDE_PLAN.hi - lo;
    const int n = span <= LR_WIDE_ONE_CAL ? 1 : (int)((span + LR_WIDE_CAL_HZ - 1) / LR_WIDE_CAL_HZ);
    const int at = (int)((uint64_t)(lr_wide_look_hz(&WIDE_PLAN, k) - lo) * (unsigned)n / span);
    *mid = lo + (uint32_t)((uint64_t)span * (2u * (unsigned)at + 1u) / (2u * (unsigned)n));
    return at;
}
static EXT_RAM_BSS_ATTR lr_fine_run_t s_fine_run;
static bool s_fine;                    /* the band is heard whole in each capture */
static unsigned s_fine_shot;
static int64_t s_fine_armed;           /* when the capture running now began, 0 without */
static bool cop_wide_fits(void)
{
    if (s_wide_cols <= 0 || s_wide_off) return false;
    s_fine = lr_fine_plan(&s_fine_run, lr.scan_min_hz, lr.scan_max_hz, s_wide_cols);
    if (s_fine) WIDE_PLAN = s_fine_run.p;
    return s_fine || lr_wide_plan(&WIDE_PLAN, lr.scan_min_hz, lr.scan_max_hz, s_wide_cols);
}
static esp_err_t cop_wide_setup_locked(void)
{
    uint32_t mid;
    s_wide_stretch = cop_wide_stretch(0, &mid);
    s_wide_last = 0; s_wide_gap_us = 0;
    lr_wide_start(&s_wide_run);
    s_fine_armed = 0; s_fine_shot = 0;
    if (s_fine) lr_fine_start(&s_fine_run);
    return cop_wide_input_locked(mid);
}

static int cop_wide_failed(esp_err_t err)
{
    ESP_LOGW(TAG, "wide view: %s, swept from here", esp_err_to_name(err));
    s_cop.last_error = err;
    s_wide_off = true;
    if (s_wide_fails < 3) s_wide_fails++;
    s_wide = s_cop_scan = s_cop_scan_rx = false;
    s_recovered = false;
    (void)recover_locked("wide view failed");
    lr.scan_plan_n = 0;
    return 0;
}
/* A narrow view: one capture after another, read and started again before the
   transform, so the chip listens while the P4 works. The lock is let go while
   a capture runs. */
static esp_err_t cop_fine_arm_locked(void)
{
    const uint32_t r = WIDE_PLAN.rate;
    const uint8_t start[10] = {WIDE_PLAN.code, (uint8_t)(r >> 24), (uint8_t)(r >> 16), (uint8_t)(r >> 8), (uint8_t)r,
                               0xD0, 0x00, 0x00, 0x08, 0x00}, go[3] = {0xFF, 0xFF, 0xFF};
    esp_err_t err = lr20xx_set_rf_frequency(lr_fine_hz(&s_fine_run, s_fine_shot));
    if (err == ESP_OK) err = step_ok(lr20xx_write(0x0290, start, sizeof(start)), "narrow capture");
    if (err == ESP_OK) err = step_ok(lr20xx_write(LR20XX_OP_SET_RX, go, sizeof(go)), "narrow capture start");
    s_fine_armed = err == ESP_OK ? esp_timer_get_time() : 0;
    return err;
}
static int cop_fine_pass_locked(float *dbm, int n, bool *row_done)
{
    static EXT_RAM_BSS_ATTR int8_t iq[2 * LR_FINE_SAMPLES];
    static int64_t row_t0;
    const uint8_t stop[6] = {0xFF};
    esp_err_t err = ESP_OK;
    if (!s_fine_armed) {
        row_t0 = esp_timer_get_time();
        err = lr20xx_set_standby(true);
        if (err == ESP_OK) err = cop_fine_arm_locked();
        return err == ESP_OK ? n : cop_wide_failed(err);
    }
    const int64_t took = esp_timer_get_time() - s_fine_armed, need = LR_FINE_SAMPLES * 1000000LL / WIDE_PLAN.rate + 200;
    if (took < need) return n;
    uint8_t at[2] = {0};
    err = lr20xx_read(0x0291, NULL, 0, at, 2);
    if (err == ESP_OK && at[0] < 0x20) {
        if (took < need + 20000) return n;
        err = ESP_ERR_TIMEOUT;
    }
    const unsigned shot = s_fine_shot;
    /* The bank is the capture's until it is stopped. */
    if (err == ESP_OK) err = step_ok(lr20xx_write(0x0290, stop, sizeof(stop)), "narrow capture stop");
    if (err == ESP_OK) err = lr20xx_set_standby(true);
    for (unsigned i = 0; err == ESP_OK && i < sizeof(iq); i += 256) err = cop_mem_read_locked(0x804000u + i, (uint8_t *)iq + i, 64);
    const uint32_t gap = (uint32_t)(esp_timer_get_time() - s_fine_armed - need);
    s_wide_gap_us -= s_wide_gap_us / 64;
    if (gap > s_wide_gap_us) s_wide_gap_us = gap;
    s_fine_shot++;
    if (err == ESP_OK) err = cop_fine_arm_locked();
    if (err != ESP_OK) return cop_wide_failed(err);
    lr_fine_add(&s_fine_run, shot, iq);
    s_cop.frames++;
    s_wide_run.passes = s_fine_run.shots;
    const int64_t now = esp_timer_get_time();
    if (s_fine_run.shots < 2 || now - row_t0 < WIDE_ROW_US) return n;
    lr_fine_dbm(&s_fine_run, WIDE_DBM(WIDE_PLAN.rate) + 64.3f, dbm);
    lr.prof.settle_us = (uint32_t)((now - row_t0) / s_fine_run.shots);
    lr.prof.standby_us = lr.prof.tune_us = lr.prof.rx_us = lr.prof.rssi_us = 0;
    lr_fine_row(&s_fine_run);
    row_t0 = now;
    s_wide_fails = 0;
    if (row_done) *row_done = true;
    return n;
}
static int cop_wide_pass_locked(float *dbm, int n, bool *row_done)
{
    static int64_t row_t0;
    const int64_t t0 = esp_timer_get_time();
    esp_err_t err = ESP_OK;
    unsigned done = 0;
    bool row = false;
    do {
        const int k = lr_wide_look(&s_wide_run);
        const int64_t now = esp_timer_get_time();
        if (!s_wide_run.at) row_t0 = now;
        if (!k) {
            const uint32_t gap = s_wide_last ? (uint32_t)(now - s_wide_last) : 0;
            s_wide_gap_us -= s_wide_gap_us / 64;
            if (gap > s_wide_gap_us) s_wide_gap_us = gap;
            s_wide_last = now;
        }
        EXT_RAM_BSS_ATTR static uint8_t db[256];
        const uint8_t p[3] = {9, 1, 0};
        uint8_t r[4] = {0};
        uint32_t mid;
        const int stretch = cop_wide_stretch(k, &mid);
        if (stretch != s_wide_stretch) { err = cop_wide_input_locked(mid); s_wide_stretch = stretch; }
        if (err == ESP_OK) err = lr20xx_set_standby(true);
        if (err == ESP_OK) err = lr20xx_set_rf_frequency(lr_wide_look_hz(&WIDE_PLAN, k));
        /* The chip answers when its 256 samples are in and transformed. */
        if (err == ESP_OK) err = cop_call_locked(p, 3, r, 4, 50 + (int)(256000u / WIDE_PLAN.rate));
        if (err == ESP_OK && (r[0] || r[1] != 1 || (((unsigned)r[2] << 8) | r[3]) < 512u)) err = ESP_ERR_INVALID_RESPONSE;
        if (err == ESP_OK) err = cop_mem_read_locked(COP_FFT_DB, db, 32);
        if (err == ESP_OK) err = cop_mem_read_locked(COP_FFT_DB + 128u, db + 128, 32);
        if (err != ESP_OK) break;
        done++;
        row = lr_wide_feed(&s_wide_run, db, esp_timer_get_time() - row_t0 >= WIDE_ROW_US);
    } while (!row && esp_timer_get_time() - t0 < WIDE_BUDGET_US);
    if (err != ESP_OK) return cop_wide_failed(err);
    /* A row that takes a while is handed over as far as it is. */
    if (row || !lr_wide_whole(&WIDE_PLAN)) lr_wide_dbm(&s_wide_run, WIDE_DBM(WIDE_PLAN.rate), dbm);
    if (row) s_wide_fails = 0;
    if (row && row_done) *row_done = true;
    s_cop.frames += done;
    lr.prof.settle_us = (uint32_t)((esp_timer_get_time() - t0) / (int64_t)done);
    lr.prof.standby_us = lr.prof.tune_us = lr.prof.rx_us = lr.prof.rssi_us = 0;
    return n;
}

static void cop_scan_arm_locked(void)
{
    s_cop_scan = s_cop_scan_rx = s_wide = false;
    if (lr.scan_min_hz < LR20XX_CHIP_RX_MIN_HZ) return;     /* the host-driven sweep does the low end */
    if (s_cop_off || !s_info.lr2021 || s_info.fw_major != 1 || s_info.fw_minor != 24) return;
    if (cop_upload_locked() == ESP_OK) s_cop_scan = true;
    else { s_cop_off = true; return; }   /* the host-driven sweep from here on this boot */
    if (!cop_wide_fits()) return;
    if (cop_wide_setup_locked() == ESP_OK) { s_wide = true; return; }
    s_wide_off = true;
    if (s_wide_fails < 3) s_wide_fails++;
    s_cop_scan = false;
    s_recovered = false;
    (void)recover_locked("wide view refused");
    lr.scan_plan_n = 0;      /* the next pass plans again, and sweeps */
}

static void cop_scan_stop_locked(void)
{
    if (!s_cop_scan) return;
    s_cop_scan = s_cop_scan_rx = s_wide = false;
    (void)lr20xx_set_standby(false);
    s_recovered = false;
    (void)recover_locked("chip sweep finished");
}

static uint32_t cop_point_hz(uint32_t j, int n, int looks)
{
    const int64_t span = (int64_t)(lr.scan_max_hz - lr.scan_min_hz);
    const int64_t num = 2LL * j - looks + 1, den = 2LL * looks * (n - 1);
    int64_t off = span * num / den;
    if (off < 0) off = 0;
    if (off > span) off = span;
    return lr.scan_min_hz + (uint32_t)off;
}

static int cop_scan_pass_locked(float *dbm, int n, bool *row_done)
{
    if (n < 2) return 0;
    if (s_wide) return n != WIDE_PLAN.cols ? 0 : s_fine ? cop_fine_pass_locked(dbm, n, row_done) : cop_wide_pass_locked(dbm, n, row_done);
    const int looks = lr.scan_plan.looks > 0 ? lr.scan_plan.looks : 1;
    const uint32_t total = (uint32_t)n * (uint32_t)looks;
    const uint32_t step = (uint32_t)(((uint64_t)(lr.scan_max_hz - lr.scan_min_hz) * 2u) /
                                     (2ull * (uint64_t)looks * (uint64_t)(n - 1)));
    /* dwell 1000 is about 1.4 ms of chip loop: the plan's settle time in those units. */
    uint32_t dwell = lr.scan_plan.settle_us * 1000u / 1400u;
    if (dwell < 20) dwell = 20;
    if (dwell > 65535) dwell = 65535;
    uint32_t per_pass = SCAN_PASS_BUDGET_US / (lr.scan_plan.settle_us + 150u);
    if (per_pass < 1) per_pass = 1;
    if (per_pass > COP_SWEEP_MAX) per_pass = COP_SWEEP_MAX;
    uint32_t j = (uint32_t)lr.scan_bin;
    if (j >= total) j = 0;
    const uint32_t f = cop_point_hz(j, n, looks);
    const int64_t t0 = esp_timer_get_time();
    esp_err_t err = ESP_OK;
    const uint32_t moved = f > lr.cal_hz ? f - lr.cal_hz : lr.cal_hz - f;
    if (!s_cop_scan_rx || moved >= CALIB_FE_STEP_HZ || lr20xx_path_for_hz(f) != lr20xx_path_for_hz(lr.cal_hz)) {
        err = lr20xx_set_standby(true);
        if (err == ESP_OK) err = lr20xx_calib_fe_hz_checked(f, lr20xx_path_for_hz(f));
        if (err == ESP_OK) { lr.cal_hz = f; err = lr20xx_set_rf_frequency(f); }
        if (err == ESP_OK) err = lr20xx_set_rx(0xFFFFFFu);
        if (err == ESP_OK) {
            /* The first point after entering receive reads garbage: settle on one. */
            const uint8_t p1[15] = {1, (uint8_t)(f >> 24), (uint8_t)(f >> 16), (uint8_t)(f >> 8), (uint8_t)f,
                0, 0, 0, 0, 0, 1, (uint8_t)(dwell >> 8), (uint8_t)dwell, 0, 1};
            uint8_t r1[2];
            err = cop_call_locked(p1, sizeof(p1), r1, 2, 50);
        }
        s_cop_scan_rx = err == ESP_OK;
    }
    /* This pass: within the budget, the calibrated stretch and one input. */
    uint32_t c = total - j;
    if (c > per_pass) c = per_pass;
    while (c > 1) {
        const uint32_t last = cop_point_hz(j + c - 1, n, looks);
        if (last - lr.cal_hz < CALIB_FE_STEP_HZ && lr20xx_path_for_hz(last) == lr20xx_path_for_hz(f)) break;
        c--;
    }
    if (err == ESP_OK) {
        const uint8_t p[15] = {1, (uint8_t)(f >> 24), (uint8_t)(f >> 16), (uint8_t)(f >> 8), (uint8_t)f,
            (uint8_t)(step >> 24), (uint8_t)(step >> 16), (uint8_t)(step >> 8), (uint8_t)step,
            (uint8_t)(c >> 8), (uint8_t)c, (uint8_t)(dwell >> 8), (uint8_t)dwell, 0, 1};
        uint8_t r[2] = {0};
        err = cop_call_locked(p, sizeof(p), r, 2, (int)(c * (dwell / 300u + 4u) + 50u));
        if (err == ESP_OK && (((uint32_t)r[0] << 8) | r[1]) != c) err = ESP_ERR_INVALID_RESPONSE;
    }
    for (uint32_t m = 0; err == ESP_OK && m < c; m += 64) {
        LORA_TABLE static uint8_t b[128];
        LS_PLAIN_STATIC(b);
        const uint32_t k = c - m > 64 ? 64 : c - m;
        err = cop_mem_read_locked(COP_SWEEP_OUT + 2u * m, b, (k + 1) / 2);
        for (uint32_t q = 0; err == ESP_OK && q < k; q++) {
            const uint32_t jj = j + m + q, i = jj / (uint32_t)looks;
            const float v = -(float)(b[2 * q] | (uint32_t)b[2 * q + 1] << 8) / 2.0f;
            if (jj % (uint32_t)looks == 0 || v > dbm[i]) dbm[i] = v;
        }
    }
    if (err != ESP_OK) {
        /* The host-driven sweep takes over: the reset, then a fresh plan. */
        ESP_LOGW(TAG, "chip sweep pass: %s, host sweep from here", esp_err_to_name(err));
        s_cop.last_error = err;
        s_cop_off = true;
        s_cop_scan = s_cop_scan_rx = false;
        s_recovered = false;
        (void)recover_locked("chip sweep failed");
        lr.scan_plan_n = 0;
        return 0;
    }
    s_cop.sweeps++;
    s_cop.points += c;
    lr.prof.settle_us = (uint32_t)((esp_timer_get_time() - t0) / (int64_t)c);
    lr.prof.standby_us = lr.prof.tune_us = lr.prof.rx_us = lr.prof.rssi_us = 0;
    j += c;
    if (j >= total) { j = 0; if (row_done) *row_done = true; }
    lr.scan_bin = (int)j;
    return n;
}

/* ---- many LoRa channels on one radio (scan.bin) ---------------------------- *
 * The chip hops its channel table running CAD on each (preamble-only CAD by
 * default, no false alarms in lr2021-re's runs), stays on the first channel
 * that shows a real preamble and parks on the packet. Here the host polls the
 * IRQ word for RxDone, reads the packet and resumes. Entry 4: op 1 start
 * (n, CAD symbols, preamble wait symbols, CAD flags), 3 resume, 2 status,
 * 0 stop; each answers ten LE words. Table at 0x807800, 8 bytes a channel. */
#define COP_SCAN_TAB 0x807800u
static const uint8_t COP_CAD_PEAK[2][8] = {
    {60, 60, 60, 64, 64, 66, 70, 74},   /* one-symbol CAD, SF5..SF12 */
    {56, 56, 56, 58, 58, 60, 64, 68},   /* two symbols */
};

static esp_err_t cop_scan_op_locked(uint8_t op, const uint8_t *extra, size_t n, uint32_t w[10])
{
    uint8_t p[8] = {4, op};
    if (n > sizeof(p) - 2) return ESP_ERR_INVALID_ARG;
    if (n) memcpy(p + 2, extra, n);
    uint8_t r[40] = {0};
    esp_err_t err = cop_call_locked(p, 2 + n, r, sizeof(r), 50);
    for (unsigned i = 0; err == ESP_OK && w && i < 10; i++)
        w[i] = r[4 * i] | (uint32_t)r[4 * i + 1] << 8 | (uint32_t)r[4 * i + 2] << 16 | (uint32_t)r[4 * i + 3] << 24;
    return err;
}

esp_err_t lr20xx_chip_scan_counters_locked(lr20xx_chip_scan_stats_t *stats)
{
    uint32_t w[10];
    esp_err_t err = cop_scan_op_locked(2, NULL, 0, w);
    if (err == ESP_OK && stats)
        *stats = (lr20xx_chip_scan_stats_t){.cads = w[1], .falses = w[2], .rx_lost = w[3],
                                           .packets = w[4], .passes = w[5]};
    return err;
}

/* scan.bin entry 1 returns the channel on CAD, before sync or RX. */
static esp_err_t cop_cad_watch_locked(const lr20xx_chip_scan_cfg_t *cfg, lr20xx_cad_sink_t sink,
                                      void *ctx, lr20xx_chip_result_t *res)
{
    const uint8_t args[] = {1, cfg->n, cfg->cad_symbols, 0, 8, cfg->cad_flags, 0, 0, 1};
    /* Entry 4 opens the ROM IRQ gate itself. Entry 1 needs CadDone and CadDetected enabled. */
    const uint32_t cad_irqs = (1u << 20) | (1u << 7);
    esp_err_t err = step_lr(lr20xx_write_reg_mask32(0x80060cu, cad_irqs, cad_irqs), "CAD IRQ gate");
    if (err != ESP_OK) return err;
    /* Slow SFs on a narrow filter can take seconds for a single pass. */
    uint32_t budget_ms = 50;
    for (unsigned i = 0; i < cfg->n; i++) {
        const lr20xx_chip_chan_t *ch = &cfg->chans[i];
        uint32_t bw = lr20xx_lora_bw_nearest(ch->bw_hz).hz;
        budget_ms += 2 + ((1u << ch->sf) * (cfg->cad_symbols + 3u) * 1000u + bw - 1) / bw;
    }
    const bool slept = ls_lora_hw_busy_sleep(true) == ESP_OK;
    bool inverted = false;
    int64_t flip_us = esp_timer_get_time() + 90000;
    for (;;) {
        /* Leave the command's full BUSY timeout inside the sampling window. */
        if (cfg->cad_deadline_us && esp_timer_get_time() + (budget_ms+20)*1000 >= cfg->cad_deadline_us) break;
        uint8_t reply[8];
        err = cop_call_locked(args, sizeof(args), reply, sizeof(reply), (int)budget_ms);
        if (err != ESP_OK) break;
        unsigned tried = reply[3] * 256u + reply[4];
        int hit = reply[0] == 0xff ? -1 : (int)reply[0];
        if (tried == 0 || tried > cfg->n ||
            (hit < 0 ? tried != cfg->n : hit + 1 != (int)tried)) {
            err = ESP_ERR_INVALID_RESPONSE;
            break;
        }
        res->frames += hit >= 0;
        int64_t now = esp_timer_get_time();
        if (!sink(ctx, tried, hit, now)) break;
        /* The ExpressLRS UID selects the preamble polarity. */
        if (now >= flip_us) {
            inverted = !inverted;
            err = step_lr(lr20xx_lora_set_packet(10, 255, false, true, inverted), "CAD polarity");
            if (err != ESP_OK) break;
            flip_us = now + 90000;
        }
    }
    if (slept) (void)ls_lora_hw_busy_sleep(false);
    return err;
}

static esp_err_t cop_lora_scan(const lr20xx_chip_scan_cfg_t *cfg, lr20xx_chip_scan_sink_t sink,
                               lr20xx_cad_sink_t cad, void *ctx, lr20xx_chip_scan_stats_t *stats,
                               lr20xx_chip_result_t *out)
{
    lr20xx_chip_result_t res = {0};
    if (stats) memset(stats, 0, sizeof(*stats));
    bool bad = !cfg || (!sink && !cad) || !cfg->chans || cfg->n < 1 || cfg->n > 32 || cfg->cad_symbols < 1 || cfg->cad_symbols > 2;
    for (unsigned i = 0; !bad && i < cfg->n; i++) {
        const lr20xx_chip_chan_t *c = &cfg->chans[i];
        bad = c->sf < 5 || c->sf > 12 || !ls_lora_packet_rx_hz_ok(lr_caps(), c->hz) || c->hz < LR20XX_CHIP_RX_MIN_HZ ||
              lr20xx_path_for_hz(c->hz) != lr20xx_path_for_hz(cfg->chans[0].hz);
    }
    if (bad) {
        if (out) { *out = res; out->error = ESP_ERR_INVALID_ARG; }
        return ESP_ERR_INVALID_ARG;
    }
    bool expected = false;
    if (!atomic_compare_exchange_strong(&s_iq_live_active, &expected, true)) {
        if (out) { *out = res; out->error = ESP_ERR_INVALID_STATE; }
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t err = ls_lora_hw_lock_live() ? cop_state_ok_locked() : ESP_ERR_TIMEOUT;
    const bool rx = lr.rx_mode || lr.rearm;
    const bool touched = err == ESP_OK;
    if (touched) s_cop.sessions++;
    const lr20xx_chip_chan_t *c0 = touched ? &cfg->chans[0] : NULL;
    if (err == ESP_OK) {
        lr.programmed = lr.rx_mode = lr.rearm = false;
        err = setup_radio(LR20XX_PKT_TYPE_LORA, c0->hz);
    }
    if (err == ESP_OK) err = cop_upload_image_locked(&COP_SCAN);
    if (err == ESP_OK) {
        const lr20xx_lora_bw_t bw = lr20xx_lora_bw_nearest(c0->bw_hz);
        err = step_lr(lr20xx_lora_set_modulation(c0->sf, bw.code, 1, lr20xx_lora_ldro(c0->sf, bw.hz)), "scan modulation");
    }
    if (err == ESP_OK) err = step_lr(lr20xx_lora_set_packet(c0->sf <= 8 ? 32 : 16, 255, false, true, false), "scan packet");
    if (err == ESP_OK && !cad) err = step_lr(lr20xx_lora_set_syncword(cfg->sync_word), "scan syncword");
    if (err == ESP_OK) {
        /* Fallback FS keeps the synthesizer running between hops; a detected
           preamble stops the short RX timeout of a CAD hit. */
        const uint8_t fs = 3, stop_on_preamble = 1;
        err = step_ok(lr20xx_write(0x0206, &fs, 1), "scan fallback");
        if (err == ESP_OK) err = step_ok(lr20xx_write(0x0209, &stop_on_preamble, 1), "scan preamble stop");
    }
    for (unsigned i = 0; err == ESP_OK && i < cfg->n; i++) {
        const lr20xx_chip_chan_t *c = &cfg->chans[i];
        const lr20xx_lora_bw_t bw = lr20xx_lora_bw_nearest(c->bw_hz);
        const uint32_t mod0 = (uint32_t)(c->sf << 4) | bw.code, mod1 = 0x10u | (lr20xx_lora_ldro(c->sf, bw.hz) ? 1u : 0u);
        /* Clamped: the -O2 Nano build cannot prove the caller's SF 5-12 /
           1-2 CAD symbol range and stops on array-bounds. */
        const unsigned cad_i = cfg->cad_symbols >= 2 ? 1u : 0u;
        const unsigned sf_i = c->sf >= 5 && c->sf <= 12 ? (unsigned)(c->sf - 5) : 0u;
        const uint32_t peak = COP_CAD_PEAK[cad_i][sf_i];
        /* Zero leaves the host's packet parameters, including IQ polarity, in place. */
        const uint32_t pre = cad ? 0 : (c->sf <= 8 ? 32u : 16u);
        err = lr20xx_write_reg32(COP_SCAN_TAB + 8u * i, c->hz);
        if (err == ESP_OK) err = lr20xx_write_reg32(COP_SCAN_TAB + 8u * i + 4u, mod0 | mod1 << 8 | peak << 16 | pre << 24);
    }
    if (err == ESP_OK) err = step_ok(lr20xx_clear_irq(LR20XX_IRQ_ALL), "scan irq");
    if (cad) {
        if (err == ESP_OK) err = cop_cad_watch_locked(cfg, cad, ctx, &res);
        goto finish;
    }
    uint32_t w[10] = {0};
    if (err == ESP_OK) {
        const uint8_t start[4] = {cfg->n, cfg->cad_symbols, 8, cfg->cad_flags};
        err = cop_scan_op_locked(1, start, sizeof(start), w);
    }
    LORA_TABLE static uint8_t data[256];
    while (err == ESP_OK) {
        if (!sink(ctx, NULL)) break;
        bool pending = false;
        uint32_t irq = 0;
        err = lr20xx_irq_pending(&pending, &irq);
        if (err != ESP_OK) break;
        if (!(irq & LR20XX_IRQ_RX_DONE)) {
            /* Between packets the chip runs the scan itself with BUSY low. */
            ls_lora_hw_unlock();
            vTaskDelay(pdMS_TO_TICKS(cfg->poll_ms ? cfg->poll_ms : 5));
            ls_lora_hw_lock();
            continue;
        }
        lr20xx_chip_packet_t p = {.crc_ok = !(irq & (LR20XX_IRQ_CRC_ERROR | LR20XX_IRQ_LORA_HDR_ERROR)), .data = data};
        uint16_t len = 0;
        if (lr20xx_get_rx_pkt_length(&len) == ESP_OK && len && len <= 255 &&
            lr20xx_read_rx_fifo(data, len) == ESP_OK) p.len = (uint8_t)len;
        lr20xx_lora_pkt_status_t ps;
        if (lr20xx_get_lora_packet_status(&ps) == ESP_OK) { p.rssi_dbm = ps.rssi_dbm; p.snr_db = ps.snr_db; p.fei_hz = ps.fei_hz; }
        (void)lr20xx_clear_rx_fifo();
        /* The resume clears RxDone and answers which channel it came in on. */
        err = cop_scan_op_locked(3, NULL, 0, w);
        if (err != ESP_OK) break;
        p.channel = (uint8_t)(w[0] >> 8);
        res.frames++;
        if (p.len && !sink(ctx, &p)) break;
    }
    if (touched) (void)lr20xx_chip_scan_counters_locked(stats);
    if (touched) (void)cop_scan_op_locked(0, NULL, 0, NULL);
finish:
    res.error = err;
    s_cop.last_error = err;
    if (touched) res.recovery_error = cop_finish_locked(rx, "chip scan finished");
    ls_lora_hw_unlock();
    atomic_store(&s_iq_live_active, false);
    if (out) *out = res;
    return err != ESP_OK ? err : res.recovery_error;
}

esp_err_t lr20xx_chip_lora_scan(const lr20xx_chip_scan_cfg_t *cfg, lr20xx_chip_scan_sink_t sink, void *ctx,
                                lr20xx_chip_scan_stats_t *stats, lr20xx_chip_result_t *out)
{
    return cop_lora_scan(cfg, sink, NULL, ctx, stats, out);
}

esp_err_t lr20xx_chip_cad_scan(const lr20xx_chip_scan_cfg_t *cfg, lr20xx_cad_sink_t sink,
                               void *ctx, lr20xx_chip_result_t *out)
{
    return cop_lora_scan(cfg, NULL, sink, ctx, NULL, out);
}

/* lora lrscan <MHz[,MHz...] | start:stop:step MHz> [sf 7] [bw kHz 62.5] [seconds 30] [sync 0x12]:
   every packet heard on any of the channels, with the channel it came in on. */
extern bool ls_mesh_radio_hold(bool on) __attribute__((weak));
typedef struct { int64_t end; uint32_t packets; const lr20xx_chip_chan_t *chans; } cop_scan_probe_t;
static bool cop_scan_probe_sink(void *ctx, const lr20xx_chip_packet_t *p)
{
    cop_scan_probe_t *s = ctx;
    if (!p) return esp_timer_get_time() < s->end;
    s->packets++;
    printf("lrscan: %.3f s ch=%u %.4f MHz len=%u crc=%s rssi=%.1f snr=%.1f fei=%ld data=",
           (double)(esp_timer_get_time() % 100000000) / 1e6, p->channel,
           p->channel < 32 ? s->chans[p->channel].hz / 1e6 : 0.0, p->len, p->crc_ok ? "ok" : "bad",
           (double)p->rssi_dbm, (double)p->snr_db, (long)p->fei_hz);
    for (unsigned i = 0; i < p->len && i < 48; i++) printf("%02X", p->data[i]);
    printf(p->len > 48 ? "...\n" : "\n");
    return true;
}
LR_CMD lrscan_command(int argc, char **argv)
{
    LORA_TABLE static lr20xx_chip_chan_t chans[32];
    unsigned n = 0;
    float sf = 7, bw = 62.5f, secs = 30;
    unsigned sync = 0x12;
    if (argc >= 3) {
        float a, b, st;
        if (sscanf(argv[2], "%f:%f:%f", &a, &b, &st) == 3 && st > 0 && b >= a) {
            for (float f = a; f <= b + st / 2 && n < 32; f += st) chans[n++].hz = (uint32_t)(f * 1e6f + 0.5f);
        } else {
            for (char *s = argv[2]; *s && n < 32;) {
                chans[n++].hz = (uint32_t)(strtof(s, &s) * 1e6f + 0.5f);
                if (*s == ',') s++; else break;
            }
        }
    }
    if (argc > 3) sf = strtof(argv[3], NULL);
    if (argc > 4) bw = strtof(argv[4], NULL);
    if (argc > 5) secs = strtof(argv[5], NULL);
    if (argc > 6) sync = (unsigned)strtoul(argv[6], NULL, 0);
    if (argc < 3 || argc > 7 || !n || sf < 5 || sf > 12 || bw < 7 || bw > 1000 || secs <= 0 || secs > 3600 || sync > 255) {
        puts("usage: lora lrscan <MHz[,MHz..] | start:stop:step> [sf 7] [bw kHz 62.5] [seconds 30] [sync 0x12]");
        return 1;
    }
    for (unsigned i = 0; i < n; i++) { chans[i].sf = (uint8_t)sf; chans[i].bw_hz = (uint32_t)(bw * 1000); }
    /* MeshCore gives the radio up for the scan, and gets it back after. */
    bool held = false;
    if (ls_mesh_radio_hold) {
        for (int i = 0; i < 300 && !(held = ls_mesh_radio_hold(true)); i++) vTaskDelay(pdMS_TO_TICKS(10));
        if (!held) { ls_mesh_radio_hold(false); puts("lrscan: MeshCore did not release the radio"); return 1; }
    }
    const lr20xx_chip_scan_cfg_t cfg = {.chans = chans, .n = (uint8_t)n, .sync_word = (uint8_t)sync,
                                        .cad_symbols = 1, .cad_flags = 0x10, .poll_ms = 5};
    cop_scan_probe_t probe = {.end = esp_timer_get_time() + (int64_t)(secs * 1e6f), .chans = chans};
    printf("lrscan: %u channels %.4f..%.4f MHz SF%u BW%.1f for %.0f s\n", n, chans[0].hz / 1e6,
           chans[n - 1].hz / 1e6, (unsigned)sf, (double)bw, (double)secs);
    lr20xx_chip_scan_stats_t st;
    lr20xx_chip_result_t r;
    const esp_err_t err = lr20xx_chip_lora_scan(&cfg, cop_scan_probe_sink, &probe, &st, &r);
    if (held) ls_mesh_radio_hold(false);
    printf("lrscan done: packets=%lu cads=%lu false=%lu lost=%lu passes=%lu result=%s recovery=%s\n",
           (unsigned long)probe.packets, (unsigned long)st.cads, (unsigned long)st.falses, (unsigned long)st.rx_lost,
           (unsigned long)st.passes, esp_err_to_name(r.error), esp_err_to_name(r.recovery_error));
    return err != ESP_OK;
}

/* ---- down-conversion on the chip (experiment, ddc.bin) -------------------- *
 * lora lrchipddc [MHz] [seconds] [dec] [shift] [T]: the 576k raw route streams into
 * the chip's own RAM, the chip mixes by fs/4 and decimates (CIC), and the host
 * reads its output ring in PRAM. Reports whether the chip kept up (isr_max
 * against T, overruns) and what reached the host. The FIFO belongs to the
 * program while it runs, so nothing here reads it. */
#define COP_DDC_RING      0x804000u   /* the idle capture bank: 4 KB, 16 ms at 125k pairs/s */
#define COP_DDC_BLK       256u
#define COP_DDC_BLK_DATA  252u
#define COP_DDC_BLK_PAIRS (COP_DDC_BLK_DATA / 2)
#define COP_DDC_NBLK      16u
/* -1: the default (lr20xx_chip_ddc_live: counted at 1 MS/s); 0..8: that many,
   not counted. */
static atomic_int s_chip_skip_override = -1;
/* lora lrchipskip [auto|0..8]: the pairs the chip program puts back at each
   buffer switch, for every chip session until a reboot (RAM only). A number
   turns the per-switch count off (A/B checks). */
LR_CMD lrchipskip_command(int argc, char **argv)
{
    if (argc > 3) { puts("usage: lora lrchipskip [auto|0..8]"); return 1; }
    if (argc == 3) {
        char *end = NULL;
        const long v = strcmp(argv[2], "auto") ? strtol(argv[2], &end, 0) : -1;
        if ((end && *end) || v < -1 || v > 8) { puts("usage: lora lrchipskip [auto|0..8]"); return 1; }
        atomic_store(&s_chip_skip_override, (int)v);
    }
    const int v = atomic_load(&s_chip_skip_override);
    if (v < 0) puts("lrchipskip: auto (1 MS/s: counted each switch, 2 if a count fails; else 0); applies when a chip session starts");
    else printf("lrchipskip: %d a switch, not counted, until a reboot; applies when a chip session starts\n", v);
    return 0;
}
int lr20xx_chip_skip_setting(void) { return atomic_load(&s_chip_skip_override); }
/* The live form for the I/Q session: runs until the sink says stop. The
   sink gets decimated int8 pairs in order, first_pair counting output pairs;
   a lapped ring shows as a jump in first_pair, which the session treats as
   any other gap. The caller holds the mesh off the radio, as for the stream. */
esp_err_t lr20xx_chip_ddc_live(const lr20xx_chip_ddc_cfg_t *cfg, lr20xx_chip_ddc_sink_t sink, void *ctx,
                               lr20xx_chip_ddc_result_t *out)
{
    lr20xx_chip_ddc_result_t res = {0};
    if (!cfg || !sink || !cfg->dec || cfg->dec > 64 || cfg->shift > 16 || cfg->gain > 13 ||
        (cfg->t && (cfg->t < 64 || cfg->t > 484)) || !ls_lora_packet_rx_hz_ok(lr_caps(), cfg->lo_hz)) {
        if (out) { *out = res; out->error = ESP_ERR_INVALID_ARG; }
        return ESP_ERR_INVALID_ARG;
    }
    bool expected = false;
    if (!atomic_compare_exchange_strong(&s_iq_live_active, &expected, true)) {
        if (out) { *out = res; out->error = ESP_ERR_INVALID_STATE; }
        return ESP_ERR_INVALID_STATE;
    }
    atomic_store(&s_iq_live_cancel, false);   /* a cancel meant for an earlier run */
    /* The gain: the caller's, or the I/Q setting as the raw routes take it.
       The chip's AGC does not keep a strong signal off the 6-bit input's
       rails (12-08, T-Display: a -9 dBm carrier across the bench came out at
       full scale, products at -12 dBc), so auto is a fixed step the host
       moves: 13 with boost 7 to start, down on a peak near full scale (the
       same carrier settled at step 4, products at -33 dBc). On noise both
       read the same level. */
    const int gmode = cfg->lrgain ? iq_mode() : (int)cfg->gain;
    const uint8_t gain0 = (uint8_t)(gmode == LS_IQ_GAIN_AUTO ? 13 : gmode);
    /* The output's full scale: 6-bit input (+-32) times the CIC's gain, shifted. */
    const uint32_t full = ls_iqagc_chip_full(cfg->dec, cfg->shift, cfg->order3);
    const lr20xx_iq_config_t c = {.route = cfg->code ? LR20XX_IQ_SOURCE1 : LR20XX_IQ_SOURCE0_576,
                                  .code = cfg->code, .frequency_hz = cfg->lo_hz, .gain = gain0,
                                  .path = lr20xx_path_for_hz(cfg->lo_hz)};
    uint8_t route[11];
    lr20xx_iq_format_t fmt;
    const unsigned t = cfg->t ? cfg->t : 448;
    esp_err_t err = ls_lora_hw_lock_live() ? cop_state_ok_locked() : ESP_ERR_TIMEOUT;
    const bool rx = lr.rx_mode || lr.rearm;
    const bool touched = err == ESP_OK;
    if (err == ESP_OK && !lr20xx_iq_route_build(c.route, c.code, 0, route, &res.in_rate_hz, &fmt)) err = ESP_ERR_INVALID_ARG;
    /* The doorbell needs the interrupt wire; without one it runs as before. */
    const ls_lora_port_t *port = ls_lora_port();
    const bool bell = cfg->bell && port->irq_gpio >= 0 && port->irq_dio >= 0;
    if (err == ESP_OK) err = cop_upload_image_locked(&COP_DDC);
    if (err == ESP_OK && bell) {
        err = step_ok(lr20xx_set_dio_irq((uint8_t)port->irq_dio, cfg->bell), "ddc bell route");
        if (err == ESP_OK) (void)lr20xx_clear_irq(cfg->bell);
        if (err == ESP_OK) err = ls_lora_hw_irq_wake(true);
    }
    if (err == ESP_OK) capture_clock_saved_locked();
    const uint32_t spi_hz = ls_lora_hw_capture_hz();
    if (err == ESP_OK) err = ls_lora_hw_capture_fast(true);
    const bool fast = err == ESP_OK;
    if (err == ESP_OK) err = iq_program_route_locked(&c);
    if (err == ESP_OK) err = step_ok(lr20xx_write(0x0290, route, 11), "ddc route");
    /* The radio answers ring reads after its own interrupt work: sleep on BUSY, not spin. */
    const bool slept = err == ESP_OK && !cfg->spin && ls_lora_hw_busy_sleep(true) == ESP_OK;
    const uint8_t clear_flags[] = {0x3F, 0x3F};
    if (err == ESP_OK) err = step_ok(lr20xx_write(0x0114, clear_flags, 2), "ddc FIFO flags");
    if (err == ESP_OK) err = step_ok(lr20xx_set_rx(0xFFFFFFu), "ddc SetRx");
    /* SetRx can reset the fixed gain on some boards (lr2021-sdr): again after it. */
    if (err == ESP_OK) err = step_ok(lr20xx_set_agc_gain(gain0), "ddc gain");
    /* `lora lrgain` reports this run as it does a raw one. */
    memset(&s_iqagc, 0, sizeof(s_iqagc));
    s_iqagc.mode = gmode;
    if (err == ESP_OK) { s_iqagc.gain = gain0; iq_report(); }
    s_iqagc.since_us = s_iqagc.last_change_us = esp_timer_get_time();
    /* The FIFO stops when full and the pairs that arrive before the program's
       handler restarts it at the other buffer are lost: 2 at 1 MS/s, at every
       switch (12-04, T-Display: a carrier at the channel stepped 180 degrees
       each buffer and came out as two false lines). The program puts them back
       (DDC3, start byte 11), keeping its mix and decimator on time. The
       handler's latency varies (3 of 288 switches lost 1 or 3), so at 1 MS/s
       DDC4 counts each switch's loss on the part's 32 MHz count (start byte
       12: log2 of the counts a sample, 5), with 2 as the fallback. Other rates
       are unmeasured: 0 unless asked. `lora lrchipskip` overrides it for
       every session until a reboot (A/B checks; a number is not counted). */
    const int ovr = atomic_load(&s_chip_skip_override);
    const bool fixed = cfg->skip_set || ovr >= 0;
    res.skip = cfg->skip_set ? cfg->skip : ovr >= 0 ? (uint32_t)ovr : res.in_rate_hz == 1000000u ? 2u : 0u;
    const uint8_t tsh = !fixed && res.in_rate_hz == 1000000u ? 5u : 0u;
    /* the count runs only with the timestamp block on (SetTimestampSource
       slot 0, source 3, as lrft8 does); the program checks that it moves */
    const uint8_t ts_on = 0x03;
    if (err == ESP_OK && tsh) err = step_ok(lr20xx_write(0x0216, &ts_on, 1), "ddc timestamp count");
    if (err == ESP_OK) {
        /* DDC4 start: doorbell IRQ bits (4, BE; 0 = no bell) and blocks a
           ring at bytes 7..11, then skip and tsh. */
        const uint32_t bell_bits = bell ? cfg->bell : 0;
        const uint8_t start[14] = {6, 1, (uint8_t)(t >> 8), (uint8_t)t, cfg->dec, cfg->shift,
                                   (uint8_t)((cfg->plus ? 1 : 0) | (cfg->order3 ? 2 : 0)),
                                   (uint8_t)(bell_bits >> 24), (uint8_t)(bell_bits >> 16),
                                   (uint8_t)(bell_bits >> 8), (uint8_t)bell_bits,
                                   cfg->bell_every ? cfg->bell_every : 1, (uint8_t)res.skip, tsh};
        uint8_t r[48];
        err = cop_call_locked(start, sizeof(start), r, sizeof(r), 20);
    }
    /* A setup refused at the I/Q clock: the fallback below steps it down. */
    const esp_err_t setup_err = fast ? err : ESP_OK;
    uint32_t seen = ls_lora_hw_irq_edges();
    const uint32_t edges0 = seen;
    /* ddc.bin's ring: 16 blocks of 256 bytes, 252 of output pairs and the
       block's sequence number (1, 2, ...) written last. A block whose number
       is the one expected is complete; one already newer means the ring
       lapped. Reads are paced on the block period, so few find nothing. */
    LORA_TABLE static uint8_t buf[COP_DDC_BLK];
    uint32_t blk = 1;
    uint64_t first = 0;
    const int64_t period_us = res.in_rate_hz ? (int64_t)COP_DDC_BLK_PAIRS * cfg->dec * 1000000 / res.in_rate_hz : 1000;
    int64_t due = esp_timer_get_time();
    bool more = true;
    unsigned tmo_run = 0;
    int64_t last_block = due;
    while (err == ESP_OK && more) {
        /* A stop from outside, checked on every pass: the sink, the other
           way to stop, runs only when a block arrives. */
        if (atomic_load(&s_iq_live_cancel)) break;
        int64_t now = esp_timer_get_time();
        if (now < due && bell) {
            /* Caught up: sleep until the chip rings (the edge count, kept by
               the ISR, also covers a notification a BUSY sleep swallowed). */
            if (ls_lora_hw_irq_edges() == seen) {
                res.waits++;
                if (!ulTaskNotifyTake(pdTRUE, 2)) res.wait_timeouts++;
            }
            seen = ls_lora_hw_irq_edges();
            due = 0;
            continue;
        }
        if (now < due) { vTaskDelay(1); continue; }
        const int64_t r0 = now;
        err = cop_mem_read_locked(COP_DDC_RING + ((blk - 1) & (COP_DDC_NBLK - 1)) * COP_DDC_BLK, buf,
                                  COP_DDC_BLK / 4);
        now = esp_timer_get_time();
        res.read_us += (uint32_t)(now - r0);
        res.reads++;
        /* A host stall (a flash write holds both cores) can outlast a BUSY
           wait: the answer is lost, the next command is clean. Try again;
           four in a row is a radio that stopped. */
        if (err == ESP_ERR_TIMEOUT && ++tmo_run < 4) { res.timeouts++; err = ESP_OK; continue; }
        if (err != ESP_OK) break;
        tmo_run = 0;
        const uint32_t seq = buf[COP_DDC_BLK_DATA] | (uint32_t)buf[COP_DDC_BLK_DATA + 1] << 8 |
                             (uint32_t)buf[COP_DDC_BLK_DATA + 2] << 16 | (uint32_t)buf[COP_DDC_BLK_DATA + 3] << 24;
        if (seq == blk) {
            if (s_iqagc.mode == LS_IQ_GAIN_AUTO) {
                /* The host AGC, on this block's peak against the same
                   thresholds as the raw routes (IQAGC_CLIP, IQAGC_QUIET). */
                const int top = ls_iqagc_chip_peak(buf, COP_DDC_BLK_DATA, full);
                if (top > s_iqagc.peak) s_iqagc.peak = top;
            }
            rx_meter_block(&lr_meter, buf, COP_DDC_BLK_DATA, 1, 0, full, (uint32_t)now);
            if (cfg->lrgain) iqagc_after_drain(now);
            more = sink(ctx, buf, COP_DDC_BLK_DATA, first);
            first += COP_DDC_BLK_PAIRS; res.out_pairs += COP_DDC_BLK_PAIRS;
            blk++;
            last_block = now;
            if (bell) due = now;                        /* drain what is there, then sleep */
            else {
                due += period_us;
                if (due < now - 8 * period_us) due = now;   /* far behind: read straight on */
            }
        } else if (seq > blk && seq - blk < 0x10000000u) {
            /* Lapped: that slot already holds a newer block. Skip to just past it. */
            res.laps++;
            res.lapped_bytes += (seq + 1 - blk) * COP_DDC_BLK_DATA;
            first += (uint64_t)(seq + 1 - blk) * COP_DDC_BLK_PAIRS;
            blk = seq + 1;
            last_block = now;
            due = now;
        } else {
            res.early++;                       /* not written yet */
            due = now + period_us / 4;
            if (bell) {
                /* a latched line has to fall before the next ring can rise */
                if (cfg->bell_clear) (void)lr20xx_clear_irq(cfg->bell);
                due = INT64_MAX;
            }
            /* A program that writes nothing would spin here for good with
               the radio held (blank FM, then the 11-25 UI freeze). End it:
               the session then takes the ordinary route. */
            if (now - last_block >= LR20XX_LIVE_IDLE_US) err = ESP_ERR_TIMEOUT;
        }
    }
    if (touched) {
        const uint8_t st[2] = {6, 2}, stop[2] = {6, 0};
        uint8_t r[76] = {0};
        if (cop_call_locked(st, 2, r, sizeof(r), 20) == ESP_OK) {
#define COP_LE32(o) (r[o] | (uint32_t)r[(o) + 1] << 8 | (uint32_t)r[(o) + 2] << 16 | (uint32_t)r[(o) + 3] << 24)
            res.chip_bufs = COP_LE32(0);
            res.chip_maxl = COP_LE32(4);
            res.chip_overruns = COP_LE32(8);
            res.chip_busy_max = COP_LE32(12);
            res.chip_pairs_in = COP_LE32(24);
            res.chip_pairs_out = COP_LE32(28);
            res.chip_filled = COP_LE32(52);
            res.chip_measured = COP_LE32(56);
            res.chip_lost = COP_LE32(60);
            res.chip_bad = COP_LE32(64);
            res.chip_lost_max = COP_LE32(68);
            res.tsh = COP_LE32(72);
            if (bell) res.rings = COP_LE32(48);
#undef COP_LE32
        }
        (void)cop_call_locked(stop, 2, r, sizeof(r), 20);
        if (bell) {
            (void)ls_lora_hw_irq_wake(false);
            res.edges = ls_lora_hw_irq_edges() - edges0;
        }
        if (slept) (void)ls_lora_hw_busy_sleep(false);
        (void)ls_lora_hw_capture_fast(false);
        capture_clock_check_locked(setup_err, spi_hz);
    }
    res.error = err;
    if (touched) res.recovery_error = cop_finish_locked(rx, "chip ddc finished");
    ls_lora_hw_unlock();
    atomic_store(&s_iq_live_active, false);
    if (out) *out = res;
    return err != ESP_OK ? err : res.recovery_error;
}

/* lora lrchipddc [MHz 915] [seconds 5] [dec 8] [shift 6] [code 0x19] [order 2|3]:
   lr20xx_chip_ddc_live on its own, with MeshCore held off; reports what reached
   the host, the host's time in reads and a spectrum of 2048 output pairs. */
typedef struct { int64_t t0, end; uint32_t snap_n, got; uint8_t snap[16384]; } cop_ddc_probe_t;
/* Both cores' idle run time (FreeRTOS run-time stats, microseconds). */
static void cop_idle_us(uint32_t idle[2])
{
    for (BaseType_t core = 0; core < 2; core++) {
        TaskStatus_t info;
        vTaskGetInfo(xTaskGetIdleTaskHandleForCore(core), &info, pdFALSE, eRunning);
        idle[core] = info.ulRunTimeCounter;
    }
}
static EXT_RAM_BSS_ATTR cop_ddc_probe_t s_ddc_probe;
static bool cop_ddc_probe_sink(void *ctx, const uint8_t *iq8, size_t bytes, uint64_t first)
{
    (void)first;
    cop_ddc_probe_t *p = ctx;
    const int64_t now = esp_timer_get_time();
    p->got += bytes;
    /* 8192 pairs from one second in: the spectrum below takes the first 2048, dump all. */
    if (now - p->t0 > 1000000 && p->snap_n < sizeof(p->snap)) {
        const uint32_t k = sizeof(p->snap) - p->snap_n < bytes ? sizeof(p->snap) - p->snap_n : bytes;
        memcpy(p->snap + p->snap_n, iq8, k);
        p->snap_n += k;
    }
    return now < p->end;
}
LR_CMD lrddc_command(int argc, char **argv)
{
    /* Words anywhere after the command: t=N sets the program's FIFO buffer
       (bytes), dump prints the 2048 snapshot pairs as hex for a host to read. */
    unsigned fifo_t = 0, skip = 0;
    bool dump = false, skip_set = false;
    char *pos[13];
    int npos = 0;
    for (int i = 0; i < argc; i++) {
        if (i >= 2 && !strncmp(argv[i], "t=", 2)) fifo_t = (unsigned)strtoul(argv[i] + 2, NULL, 0);
        else if (i >= 2 && !strncmp(argv[i], "skip=", 5)) { skip = (unsigned)strtoul(argv[i] + 5, NULL, 0); skip_set = true; }
        else if (i >= 2 && !strcmp(argv[i], "dump")) dump = true;
        else if (npos < 13) pos[npos++] = argv[i];
    }
    argc = npos;
    argv = pos;
    const float mhz = argc > 2 ? strtof(argv[2], NULL) : 915.0f, secs = argc > 3 ? strtof(argv[3], NULL) : 5.0f;
    const unsigned dec = argc > 4 ? (unsigned)strtoul(argv[4], NULL, 0) : 8;
    const unsigned shift = argc > 5 ? (unsigned)strtoul(argv[5], NULL, 0) : 6;
    const unsigned code = argc > 6 ? (unsigned)strtoul(argv[6], NULL, 0) : 0x19;
    const unsigned order = argc > 7 ? (unsigned)strtoul(argv[7], NULL, 0) : 2;
    const bool spin = argc > 8 && strtoul(argv[8], NULL, 0) == 0;   /* sleep 0: poll BUSY */
    /* doorbell: IRQ bits the chip sets (0 = off), blocks per ring, clear after each wake */
    const uint32_t bellm = argc > 9 ? (uint32_t)strtoul(argv[9], NULL, 0) : 0;
    const unsigned every = argc > 10 ? (unsigned)strtoul(argv[10], NULL, 0) : 1;
    const bool bclear = argc > 11 ? strtoul(argv[11], NULL, 0) != 0 : true;
    if (argc > 12 || code > 255 || mhz < 150 || mhz > 960 || secs <= 0 || secs > 60 || !dec || dec > 64 ||
        shift > 16 || (order != 2 && order != 3) || (fifo_t && (fifo_t < 64 || fifo_t > 484)) || skip > 8 ||
        !every || every > 255) {
        puts("usage: lora lrchipddc [MHz 915] [seconds 5] [dec 8] [shift 6] [code 0x19 (0 = 576k)] [order 2|3] [sleep 1|0]"
             " [bell IRQ bits, 0 off] [blocks a ring 1] [clear 1|0] [t=64..484] [skip=0..8] [dump]");
        return 1;
    }
    bool held = false;
    if (ls_mesh_radio_hold) {
        for (int i = 0; i < 300 && !(held = ls_mesh_radio_hold(true)); i++) vTaskDelay(pdMS_TO_TICKS(10));
        if (!held) { ls_mesh_radio_hold(false); puts("lrddc: MeshCore did not release the radio"); return 1; }
    }
    /* One second of the board as it is, then the run, both cores' busy share each. */
    uint32_t i0[2], i1[2], i2[2];
    cop_idle_us(i0);
    const int64_t b0 = esp_timer_get_time();
    vTaskDelay(pdMS_TO_TICKS(1000));
    cop_idle_us(i1);
    const int64_t b1 = esp_timer_get_time();
    cop_ddc_probe_t *p = &s_ddc_probe;
    p->t0 = esp_timer_get_time();
    p->end = p->t0 + (int64_t)(secs * 1e6f);
    p->snap_n = p->got = 0;
    const lr20xx_chip_ddc_cfg_t c = {.lo_hz = (uint32_t)(mhz * 1e6f + 0.5f), .code = (uint8_t)code,
                                     .dec = (uint8_t)dec, .shift = (uint8_t)shift, .lrgain = true, .order3 = order == 3, .spin = spin,
                                     .t = (uint16_t)fifo_t, .skip = (uint8_t)skip, .skip_set = skip_set,
                                     .bell = bellm, .bell_every = (uint8_t)every, .bell_clear = bclear};
    lr20xx_chip_ddc_result_t r;
    const esp_err_t err = lr20xx_chip_ddc_live(&c, cop_ddc_probe_sink, p, &r);
    const uint32_t us = (uint32_t)(esp_timer_get_time() - p->t0);
    cop_idle_us(i2);
    if (held) ls_mesh_radio_hold(false);
    const unsigned rate = r.in_rate_hz;
    const double base_us = (double)(b1 - b0);
    printf("lrddc: cpu busy before core0 %.0f%% core1 %.0f%% | during core0 %.0f%% core1 %.0f%%\n",
           100.0 - 100.0 * (uint32_t)(i1[0] - i0[0]) / base_us, 100.0 - 100.0 * (uint32_t)(i1[1] - i0[1]) / base_us,
           100.0 - 100.0 * (uint32_t)(i2[0] - i1[0]) / us, 100.0 - 100.0 * (uint32_t)(i2[1] - i1[1]) / us);
    printf("lrddc: %.4f MHz in %u S/s, CIC%u / %u -> %u S/s, %.2f s\n", (double)mhz, rate, order, dec, rate / dec, us / 1e6);
    printf("lrddc: chip overruns=%lu busy_max=%lu (of 448); host got %lu pairs (%.0f/s), laps %lu, early reads %lu, timeouts %lu\n",
           (unsigned long)r.chip_overruns, (unsigned long)r.chip_busy_max, (unsigned long)r.out_pairs,
           us ? r.out_pairs * 1e6 / us : 0.0, (unsigned long)r.laps, (unsigned long)r.early, (unsigned long)r.timeouts);
    printf("lrddc: host time in reads %lu us of %lu (%.0f%%), %lu reads, %.0f us a read; result=%s recovery=%s\n",
           (unsigned long)r.read_us, (unsigned long)us, us ? 100.0 * r.read_us / us : 0.0, (unsigned long)r.reads,
           r.reads ? (double)r.read_us / r.reads : 0.0, esp_err_to_name(r.error), esp_err_to_name(r.recovery_error));
    /* The program's own view: pairs it processed against the time it ran
       says whether samples go missing before the mix (a FIFO switch). */
    printf("lrddc: chip t=%u bufs=%lu max bytes at a switch=%lu pairs in=%lu (%.0f/s, %.1f a buffer) out=%lu, "
           "skip %lu a switch, filled %lu\n",
           fifo_t ? fifo_t : 448, (unsigned long)r.chip_bufs, (unsigned long)r.chip_maxl,
           (unsigned long)r.chip_pairs_in, us ? r.chip_pairs_in * 1e6 / us : 0.0,
           r.chip_bufs ? (double)r.chip_pairs_in / r.chip_bufs : 0.0, (unsigned long)r.chip_pairs_out,
           (unsigned long)r.skip, (unsigned long)r.chip_filled);
    printf("lrddc: gain %s, step %d at the end, %lu up, %lu down, %lu refused\n",
           s_iqagc.mode == LS_IQ_GAIN_AUTO ? "auto" : s_iqagc.mode == LS_IQ_GAIN_CHIP ? "chip AGC" : "fixed",
           s_iqagc.gain, (unsigned long)s_iqagc.ups, (unsigned long)s_iqagc.downs, (unsigned long)s_iqagc.write_errors);
    printf("lrddc: counted switches %lu (2^%lu counts a sample), pairs lost %lu (%.3f a switch, most %lu), fallbacks %lu\n",
           (unsigned long)r.chip_measured, (unsigned long)r.tsh, (unsigned long)r.chip_lost,
           r.chip_measured ? (double)r.chip_lost / r.chip_measured : 0.0, (unsigned long)r.chip_lost_max,
           (unsigned long)r.chip_bad);
    if (dump && p->snap_n == sizeof(p->snap)) {
        for (unsigned o = 0; o < sizeof(p->snap); o += 64) {
            printf("lrddc iq %04x ", o);
            for (unsigned k = 0; k < 64; k++) printf("%02x", p->snap[o + k]);
            printf("\n");
        }
    }
    if (bellm)
        printf("lrddc: doorbell %08lX every %u block(s)%s: chip rang %lu, host saw %lu edges, slept %lu times, %lu woke by timeout\n",
               (unsigned long)bellm, every, bclear ? ", cleared each wake" : "", (unsigned long)r.rings,
               (unsigned long)r.edges, (unsigned long)r.waits, (unsigned long)r.wait_timeouts);
    if (p->snap_n >= 4096 && rate) {
        /* Hann-windowed DFT, 256 bins across the output rate, averaged over 8 windows of 256. */
        static EXT_RAM_BSS_ATTR float pw[256], cs[256], sn[256], win[256];
        const double fo = (double)rate / dec;
        for (unsigned k = 0; k < 256; k++) {
            cs[k] = cosf(2.0f * (float)M_PI * k / 256.0f); sn[k] = sinf(2.0f * (float)M_PI * k / 256.0f);
            win[k] = 0.5f - 0.5f * cs[k]; pw[k] = 0;
        }
        for (unsigned wdw = 0; wdw < 8; wdw++) {
            const int8_t *x = (const int8_t *)p->snap + wdw * 512;
            for (unsigned b = 0; b < 256; b++) {
                float re = 0, im = 0;
                for (unsigned n = 0, ph = 0; n < 256; n++, ph = (ph + b) & 255) {
                    const float i = x[2 * n] * win[n], q = x[2 * n + 1] * win[n];
                    re += i * cs[ph] + q * sn[ph]; im += q * cs[ph] - i * sn[ph];
                }
                pw[b] += re * re + im * im;
            }
        }
        unsigned top = 0;
        for (unsigned b = 1; b < 256; b++) if (pw[b] > pw[top]) top = b;
        float lo = 1e30f, hi = 0;
        for (unsigned b = 0; b < 256; b++) { if (pw[b] < lo) lo = pw[b]; if (pw[b] > hi) hi = pw[b]; }
        for (int it = 0; it < 40; it++) {   /* the median bin, by bisection */
            const float m = 0.5f * (lo + hi);
            unsigned below = 0;
            for (unsigned b = 0; b < 256; b++) below += pw[b] < m;
            if (below < 128) lo = m; else hi = m;
        }
        const float med = 0.5f * (lo + hi);
        const int tb = top < 128 ? (int)top : (int)top - 256;
        printf("lrddc spectrum: peak %+.0f Hz, %.1f dB over the median bin (%.0f Hz bins)\n",
               tb * fo / 256.0, 10.0 * log10((double)(pw[top] / (med > 0 ? med : 1))), fo / 256.0);
        printf("lrddc bins:");
        for (unsigned k = 0; k < 256; k++) printf(" %d", (int)lroundf(10.0f * log10f(pw[(k + 128) & 255] + 1.0f)));
        printf("\n");
    }
    return err != ESP_OK;
}

void lr20xx_chip_stats(lr20xx_chip_stats_t *out)
{
    if (!out) return;
    out->sessions = s_cop.sessions; out->frames = s_cop.frames;
    out->sweeps = s_cop.sweeps; out->points = s_cop.points;
    out->uploads = s_cop.uploads; out->upload_fail = s_cop.upload_fail;
    out->last_chip_us = s_cop.last_chip_us; out->max_chip_us = s_cop.max_chip_us;
    out->last_read_us = s_cop.last_read_us; out->last_error = s_cop.last_error;
}

/* lora lrchip [frames [hz [nseg]]] | lora lrchip sweep <start> <stop> <step> [dwell] */
typedef struct { uint32_t want, got; int64_t t0, t_end; uint32_t peak_bin; uint8_t peak; } cop_probe_t;
static bool cop_probe_sink(void *ctx, const uint8_t *db, uint32_t chip_us)
{
    (void)chip_us;
    cop_probe_t *p = ctx;
    if (!p->got) p->t0 = esp_timer_get_time();
    p->got++;
    for (unsigned i = 0; i < 256; i++)
        if (db[i] > p->peak && i) { p->peak = db[i]; p->peak_bin = i; }
    p->t_end = esp_timer_get_time();
    return p->got < p->want;
}
/* A bounded observation: retain the FFT codes, then print after recovery.
   The timestamp is the P4 callback arrival following the SPI bin read. */
typedef struct {
    int64_t arrival_us, call_us;
    uint32_t chip_us;
    uint8_t bins[256];
} cop_frame_t;

typedef struct {
    unsigned count, capacity;
    cop_frame_t *frames;
    int64_t first_us, last_us;
} cop_capture_t;

static bool cop_capture_sink(void *ctx, const uint8_t *bins, uint32_t chip_us)
{
    cop_capture_t *capture = ctx;
    const int64_t now = esp_timer_get_time();
    if (!capture->count) capture->first_us = now;
    capture->last_us = now;
    if (capture->frames) {
        cop_frame_t *frame = &capture->frames[capture->count];
        frame->arrival_us = now;
        frame->call_us = s_cop.last_call_us;
        frame->chip_us = chip_us;
        memcpy(frame->bins, bins, sizeof(frame->bins));
    }
    capture->count++;
    return capture->count < capture->capacity;
}

static int cop_frames_command(int argc, char **argv)
{
    uint32_t hz, count, segments;
    const bool span = !strcmp(argv[2], "span");
    const bool timed = !strcmp(argv[2], "timed");
    if (argc != 6 || !probe_number(argv[3], LR20XX_FREQ_MAX_HZ, &hz) || hz < LR20XX_FREQ_MIN_HZ ||
        !probe_number(argv[4], 128, &count) || !count ||
        !probe_number(argv[5], 4, &segments) || !segments) {
        puts("usage: lora lrchip <frames|span|timed> <Hz> <1..128 frames> <1..4 segments>");
        return 1;
    }
    cop_capture_t capture = {.capacity = count};
    if (!span) {
        capture.frames = ls_mem_plain(heap_caps_malloc(count * sizeof(cop_frame_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        if (!capture.frames) { puts("lrchip frames: out of memory"); return 1; }
    }
    const lr20xx_chip_spec_cfg_t cfg = {.hz = hz, .bw_hz = 62500, .nseg = (uint8_t)segments, .gain = 0};
    lr20xx_chip_result_t result;
    esp_err_t err = lr20xx_chip_spectrum(&cfg, cop_capture_sink, &capture, &result);
    if (span) {
        printf("lrchip span: hz=%lu segments=%lu frames=%u first_us=%lld last_us=%lld result=%s recovery=%s\n",
               (unsigned long)hz, (unsigned long)segments, capture.count,
               (long long)capture.first_us, (long long)capture.last_us,
               esp_err_to_name(err), esp_err_to_name(result.recovery_error));
        return err != ESP_OK || result.recovery_error != ESP_OK || capture.count != count;
    }
    static const char digits[] = "0123456789abcdef";
    for (unsigned i = 0; i < capture.count; i++) {
        const cop_frame_t *frame = &capture.frames[i];
        /* Both timestamps are on the P4. Neither is an ADC sample clock. */
        if (timed)
            printf("lrchip timing: %u call_us=%lld chip_us=%lu arrival_us=%lld\n",
                   i, (long long)frame->call_us, (unsigned long)frame->chip_us,
                   (long long)frame->arrival_us);
        for (unsigned part = 0; part < 4; part++) {
            char hex[129];
            for (unsigned j = 0; j < 64; j++) {
                uint8_t code = frame->bins[part * 64 + j];
                hex[2*j] = digits[code >> 4];
                hex[2*j+1] = digits[code & 15];
            }
            hex[128] = 0;
            printf("lrchip bins: %u %lld %u %s\n", i, (long long)frame->arrival_us, part, hex);
        }
    }
    heap_caps_free(capture.frames);
    printf("lrchip frames: hz=%lu segments=%lu frames=%u result=%s recovery=%s\n",
           (unsigned long)hz, (unsigned long)segments, capture.count,
           esp_err_to_name(err), esp_err_to_name(result.recovery_error));
    return err != ESP_OK || result.recovery_error != ESP_OK || capture.count != count;
}

LR_CMD cop_command(int argc, char **argv)
{
    if (argc == 4 && !strcmp(argv[2], "stats") && !strcmp(argv[3], "calib")) {
        if (!ls_lora_hw_lock_wait()) return lr_busy();
        const uint32_t attempts = s_cop.input_retries, recovered = s_cop.input_recovered;
        ls_lora_hw_unlock();
        printf("lrchip calibration: input_retries=%lu input_recovered=%lu\n",
               (unsigned long)attempts, (unsigned long)recovered);
        return 0;
    }
    if (argc == 3 && !strcmp(argv[2], "fault")) {
        if (!ls_lora_hw_lock_wait()) return lr_busy();
        const cop_fft_fault_t f = s_fft_fault;
        ls_lora_hw_unlock();
        if (!f.stage) { puts("lrchip fault: none"); return 0; }
        printf("lrchip fault: session=%lu hz=%lu segments=%u frames=%lu stage=%s chip_errors=%d returned_segments=%d pointer=%d trace=",
               (unsigned long)f.session, (unsigned long)f.hz, (unsigned)f.segments,
               (unsigned long)f.frames, f.stage, f.evidence.chip_errors, f.returned_segments, f.capture_pointer);
        for (unsigned i = 0; i < f.evidence.trace_count; i++)
            printf("%s%04X>%04X", i ? "," : "", (unsigned)f.evidence.trace[i].op, (unsigned)f.evidence.trace[i].stat);
        printf(" result=%s recovery=%s\n", esp_err_to_name(f.error), esp_err_to_name(f.recovery));
        return 0;
    }
    if (argc >= 3 && (!strcmp(argv[2], "frames") || !strcmp(argv[2], "span") ||
                      !strcmp(argv[2], "timed")))
        return cop_frames_command(argc, argv);
    if (argc >= 3 && !strcmp(argv[2], "cpu")) {
        /* Both cores' busy share over a window, from the idle tasks' run time. */
        uint32_t a[2], b[2], ms = argc > 3 ? (uint32_t)strtoul(argv[3], NULL, 0) : 3000;
        if (ms < 100 || ms > 60000) ms = 3000;
        cop_idle_us(a);
        const int64_t t0 = esp_timer_get_time();
        vTaskDelay(pdMS_TO_TICKS(ms));
        cop_idle_us(b);
        const double us = (double)(esp_timer_get_time() - t0);
        printf("lrchip cpu: core0 %.0f%% core1 %.0f%% busy over %lu ms\n", 100.0 - 100.0 * (uint32_t)(b[0] - a[0]) / us,
               100.0 - 100.0 * (uint32_t)(b[1] - a[1]) / us, (unsigned long)ms);
        return 0;
    }
    if (argc == 3 && !strcmp(argv[2], "stats")) {
        printf("lrchip stats: sessions=%lu frames=%lu sweep_passes=%lu points=%lu uploads=%lu fail=%lu loaded=%d "
               "scan=%s settle_us=%lu wide_gap_ms=%lu last=%s\n", (unsigned long)s_cop.sessions, (unsigned long)s_cop.frames,
               (unsigned long)s_cop.sweeps, (unsigned long)s_cop.points, (unsigned long)s_cop.uploads,
               (unsigned long)s_cop.upload_fail, s_cop_loaded, s_cop_off ? "host" : s_wide ? "wide" : s_cop_scan ? "chip (active)" : "chip",
               (unsigned long)lr.prof.settle_us, (unsigned long)lr20xx_scan_wide_gap_ms(), esp_err_to_name(s_cop.last_error));
        return 0;
    }
    if (argc == 4 && !strcmp(argv[2], "scan") && (!strcmp(argv[3], "on") || !strcmp(argv[3], "off"))) {
        /* Takes effect when the next sweep plans (a new band, or the next start). */
        s_cop_off = !strcmp(argv[3], "off");
        printf("lrchip scan: %s from the next sweep\n", s_cop_off ? "host-driven" : "on the chip");
        return 0;
    }
    if (argc > 2 && !strcmp(argv[2], "sweep")) {
        uint32_t a = 0, b = 0, s = 0, dwell = 1000;
        if (argc < 6 || argc > 7 || !probe_number(argv[3], 0xFFFFFFFFu, &a) || !probe_number(argv[4], 0xFFFFFFFFu, &b) ||
            !probe_number(argv[5], 0xFFFFFFFFu, &s) || !s || b < a || (b - a) / s >= 4000 ||
            (argc == 7 && !probe_number(argv[6], 65535, &dwell))) {
            puts("usage: lora lrchip sweep <start Hz> <stop Hz> <step Hz> [dwell]");
            return 1;
        }
        const uint32_t n = (b - a) / s + 1;
        float *dbm = ls_mem_plain(heap_caps_malloc(n * sizeof(float), MALLOC_CAP_SPIRAM));
        if (!dbm) return 1;
        const lr20xx_chip_sweep_cfg_t c = {.start_hz = a, .step_hz = s, .points = (uint16_t)n,
            .dwell = (uint16_t)dwell, .avg = 4, .bw_hz = 62500};
        lr20xx_chip_result_t r;
        const int64_t t0 = esp_timer_get_time();
        const esp_err_t err = lr20xx_chip_sweep(&c, dbm, &r);
        const uint32_t ms = (uint32_t)((esp_timer_get_time() - t0) / 1000);
        unsigned top = 0;
        for (unsigned i = 1; i < r.frames; i++) if (dbm[i] > dbm[top]) top = i;
        for (unsigned i = 0; i < r.frames; i += r.frames > 64 ? r.frames / 64 : 1)
            printf("lrchip: %lu %.1f\n", (unsigned long)(a + i * s), (double)dbm[i]);
        printf("lrchip sweep: points=%lu ms=%lu strongest=%lu Hz %.1f dBm result=%s recovery=%s\n",
               (unsigned long)r.frames, (unsigned long)ms, (unsigned long)(a + top * s),
               r.frames ? (double)dbm[top] : 0.0, esp_err_to_name(r.error), esp_err_to_name(r.recovery_error));
        heap_caps_free(dbm);
        return err != ESP_OK;
    }
    uint32_t frames = 200, hz = lr.cfg_valid ? lr.cfg.freq_hz : 915000000u, nseg = 1;
    if (argc > 5 || (argc > 2 && !probe_number(argv[2], 100000, &frames)) ||
        (argc > 3 && !probe_number(argv[3], LR20XX_FREQ_MAX_HZ, &hz)) ||
        (argc > 4 && (!probe_number(argv[4], 4, &nseg) || !nseg)) || !frames) {
        puts("usage: lora lrchip [frames [Hz [nseg 1..4]]] | lora lrchip sweep <start> <stop> <step> [dwell]");
        return 1;
    }
    cop_probe_t p = {.want = frames};
    const lr20xx_chip_spec_cfg_t c = {.hz = hz, .bw_hz = 62500, .nseg = (uint8_t)nseg, .gain = 0};
    lr20xx_chip_result_t r;
    const esp_err_t err = lr20xx_chip_spectrum(&c, cop_probe_sink, &p, &r);
    const int64_t us = p.t_end - p.t0;
    const int bin = p.peak_bin < 128 ? (int)p.peak_bin : (int)p.peak_bin - 256;
    printf("lrchip: frames=%lu fps=%.1f chip_us=%lu max_chip_us=%lu read_us=%lu peak=%+.1f kHz %.1f dB uploads=%lu fail=%lu result=%s recovery=%s\n",
           (unsigned long)r.frames, us > 0 && p.got > 1 ? (p.got - 1) * 1e6 / (double)us : 0.0,
           (unsigned long)s_cop.last_chip_us, (unsigned long)s_cop.max_chip_us, (unsigned long)s_cop.last_read_us,
           bin * 250.0 / 256.0, p.peak / 2.0, (unsigned long)s_cop.uploads, (unsigned long)s_cop.upload_fail,
           esp_err_to_name(r.error), esp_err_to_name(r.recovery_error));
    return err != ESP_OK;
}
