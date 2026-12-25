/* `lora lrft8`: FT8 frames and test carriers from the LR2021's own CPU.
 *
 * The LR2021 has no modulator fine enough for FT8's 6.25 Hz tones, but its
 * synthesizer word 0xF40144 (Hz x 2^20 / 1e6, the fraction dropped) can be
 * rewritten while the part sends a CW carrier (SetTxTestMode 02), and the PLL
 * follows within microseconds (Beal, lr2021-re docs/pram-pll.md). FMC3
 * (lr2021_fmc_image.h, MIT, built for ROM 1.24) runs on the part's CPU: it
 * plays int16 word offsets from a 4 KB ring at 25 kHz, each sample on the
 * part's free-running 32 MHz count (0xF22024), added to the word it finds at
 * start. BUSY stays high while it runs and the ROM's SPI interrupt keeps
 * taking whole frames into its command buffer, where the program reads them.
 *
 * Ported from the dual-LR Nano (radio/lrb: lrb_fmc.c, lrb_fmtx.c cpu_next,
 * lrb_ft8.c). There radio B pulses its interrupt line every 124 samples and a
 * feeder answers each pulse; here DIO11 reaches only the expander, so the
 * host paces the frames on its own clock instead: 124 samples every 4.96 ms
 * after an 8-frame (40 ms) prefill. The two crystals differ by tens of ppm,
 * a few samples over a frame, against 8 frames of slack either way.
 *
 * The word's low 7 bits are ignored (Nano): the carrier moves in
 * 128-word = 122.07 Hz steps. Every sample is put on that grid and what is
 * left over is carried into the next one (first-order error feedback,
 * `qbits` 7; 0 = plain 1-word feedback), so a held tone averages out exactly.
 *
 *   lora lrft8 send <MHz> [even|odd] <message> [at Hz] [dbm N] [ppm X] [dfix ...] [qbits N] [lead ms]
 *   lora lrft8 cw <MHz> <seconds> [dbm N] [ppm X] [dfix ...] [qbits N] [plain]
 *   lora lrft8 steps <MHz> [dbm N] [ppm X] [dfix ...] [qbits N]
 *
 * send: <MHz> is the USB dial, tone 0 goes out at dial + at (1500 Hz). The
 * frame starts 0.5 s into the next even or odd 15 s UTC slot (a fresh GPS RMC,
 * else the system clock, as DIGI takes it); setup and keying take a fraction
 * of a second, so the part keys `lead` (400) ms early and holds tone 0 until
 * the mark. cw: a carrier at <MHz> for 1..300 s (drift measurement); `plain`
 * keys the bare CW with no program, on the grid line under <MHz>. steps:
 * 2 s at <MHz>, then 0.3 s at 0 Hz and 0.3 s at each of 1..120 Hz.
 * dfix A1 T1 A2 T2 takes A1 (1 - e^-t/T1) + A2 (1 - e^-t/T2) Hz off, t from
 * key-up; none by default (`dfix nano` is radio B's 915 MHz fit, as ppm).
 * ppm X asks for f / (1 + X 1e-6), on top of `lora lrfcorr` and txoff (the
 * transmit's own offset above the crystal, +0.055 once lrfcorr is set). dbm -9..0
 * (-9). Every carrier ends at the frame's or the seconds' end, on an error
 * or a TX cancel: standby, then the part's reset and LoRa back. The TX takes
 * the board's normal antenna route (tx_begin/tx_end), whichever antenna the
 * operator picked; one line says which. */
#include "../core/ls_mem_plain.h"
#include "lr2021_fmc_image.h"
#include "ls_gps.h"
#include "ls_time.h"
#include <sys/time.h>

/* lr2021_ft8_enc.c: text -> 79 FT8 tones (DIGI's packer and code). */
bool lrft8_encode(const char *text, uint8_t tones[79], char *echo, size_t cap);
extern bool ls_mesh_radio_hold_bg(bool on) __attribute__((weak));

#define FT8_RATE        25000
#define FT8_K           124u          /* samples a frame: 248 bytes, a multiple of 8 */
#define FT8_FRAME_BYTES (5u + 2u * FT8_K)
#define FT8_PRE         8u            /* frames ahead in the part's ring, 40 ms */
#define FT8_GAP_US      1800          /* the part copies 8 bytes a sample: a frame takes ~1.3 ms */
#define FT8_FRAME_US    ((int64_t)FT8_K * 1000000 / FT8_RATE)   /* 4960 */
#define FT8_CPU_HZ      32000000u
#define FT8_LOOP_EST    118u          /* the program's loop cycles beside the counted delay */
#define FT8_TICK        0xF22024u     /* the part's 32 MHz count (on with the timestamp block) */
#define FT8_PLL         0xF40144u
#define FT8_CTL         0x807F00u     /* FMC3's control block */
#define FT8_IRQ_CLEAR   0xF2A00Cu
#define FT8_BELL        0x80000000u
#define FT8_SPS         4000          /* an FT8 symbol: 1920 samples at 12 kHz, 4000 at 25 kHz */
#define FT8_NN          79
#define FT8_TONE_HZ     6.25f
#define FT8_SLOT_MS     15000
#define FT8_GPS_LAG_MS  250           /* RMC arrives this long after its second (DIGI's default) */
#define FT8_Q15_PER_HZ  34359.738f    /* 2^20 / 1e6 words a hertz, Q15 */
#define FT8_SECS_MAX    300u
#define FT8_PRAM_MARK   0x800FF8u     /* a patch's flag word (lr2021_lab.inc) */
#define FT8_PRAM_MAGIC  0x600DB002u
enum { F_WR, F_RD, F_STOP, F_UND, F_SEEN, F_RINGS, F_MAGIC, F_PLAYED, F_FRAMES, F_BAD, F_SUM, F_MAXK,
       F_BELL, F_PE, F_CA, F_CV, F_PG, F_PULSES, F_TA, F_TP, F_LATE, F_LMAX, F_GUARD, F_N };

static const cop_image_t COP_FMC = {lr2021_fmc_image, LR2021_FMC_IMAGE_WORDS, COP_HELLO_SCAN, 1, "FMC3"};
static const uint8_t FT8_STEP_HZ[17] = {1, 2, 3, 4, 5, 6, 8, 10, 12, 16, 20, 24, 32, 48, 64, 96, 120};

/* An LR2021 transmits this far above its crystal as its receiver measures it
   (T-Display +0.065, Nano radio B +0.044 ppm). */
#define LR_TXOFF_PPM 0.055f

typedef enum { FT8_SEND, FT8_CW, FT8_STEPS } ft8_kind_t;

typedef struct {
    ft8_kind_t kind;
    uint32_t hz;              /* asked: tone 0 (send) or the carrier */
    uint32_t set_hz;          /* after ppm */
    int dbm;
    unsigned qbits;
    float ppm, txoff, dfix[4];
    bool plain;
    uint32_t secs;
    uint8_t tones[FT8_NN];
    float *pulse;             /* GFSK pulse over three symbols, 3 * FT8_SPS */
    long t, pad, total;       /* samples since play; tone 0 before the frame; pad + body */
    float last_hz;
    /* dfix terms, e^-t/T now and its step a sample: re-anchored with expf
       once a frame (ft8_fill), a multiply a sample between */
    float dy[2], dr[2];
    int64_t sd;               /* error feedback, Q15 words */
    uint32_t base;            /* the word the program adds offsets to */
    /* results */
    int64_t t_key, t_play;
    unsigned frames, max_late_us;
    uint32_t ctl[F_N];
    bool ctl_ok, stopped;
    const char *phase;
} ft8_job_t;

/* ---- the frequency path -------------------------------------------------- */

/* The dfix terms at sample t exactly; the per-sample step with them. */
static void ft8_drift_anchor(ft8_job_t *j, long t)
{
    const float s = (float)t / (float)FT8_RATE;
    for (int k = 0; k < 2; k++) {
        const float tau = j->dfix[2 * k + 1];
        j->dy[k] = tau > 0 ? expf(-s / tau) : 1.0f;
        j->dr[k] = tau > 0 ? expf(-1.0f / ((float)FT8_RATE * tau)) : 1.0f;
    }
}

/* A1 (1 - e^-t/T1) + A2 (1 - e^-t/T2) at the current sample, then one step on. */
static float ft8_drift_next(ft8_job_t *j)
{
    float d = 0;
    if (j->dfix[1] > 0) d += j->dfix[0] * (1.0f - j->dy[0]);
    if (j->dfix[3] > 0) d += j->dfix[2] * (1.0f - j->dy[1]);
    j->dy[0] *= j->dr[0];
    j->dy[1] *= j->dr[1];
    return d;
}

/* Offset of sample j->t from the carrier, Hz. Past the end it holds. */
static float ft8_hz_at(ft8_job_t *j)
{
    if (j->t >= j->total) return j->last_hz;
    const long t = j->t - j->pad;
    float hz = 0;
    if (j->kind == FT8_STEPS) {
        const long warm = 2L * FT8_RATE, half = 3L * FT8_RATE / 10;
        if (t >= warm) {
            const long k = (t - warm) / half;
            if (k < 34 && (k & 1)) hz = FT8_STEP_HZ[k >> 1];
        }
    } else if (j->kind == FT8_SEND && t >= 0) {
        const int k0 = (int)(t / FT8_SPS);
        float dev = 0;
        for (int k = k0 - 1; k <= k0 + 1; k++) {
            const int kk = k < 0 ? 0 : k >= FT8_NN ? FT8_NN - 1 : k;
            const long idx = t - ((long)k * FT8_SPS - FT8_SPS);
            if (idx >= 0 && idx < 3L * FT8_SPS) dev += (float)j->tones[kk] * j->pulse[idx];
        }
        hz = FT8_TONE_HZ * dev;
    }
    hz -= ft8_drift_next(j);
    j->last_hz = hz;
    return hz;
}

/* One word offset on the synthesizer's grid (lrb_fmtx.c cpu_next): base +
   v is a multiple of 2^qbits and the rest is carried into the next sample,
   so a steady offset averages out exactly and the step noise lands at the
   top of the 25 kHz band. */
static int16_t ft8_word(ft8_job_t *j, float hz)
{
    const int64_t q = (int64_t)lrintf(hz * FT8_Q15_PER_HZ) + j->sd;
    int32_t v;
    if (j->qbits) {
        const int32_t b = (int32_t)(j->base & ((1u << j->qbits) - 1u));
        const unsigned sh = 15 + j->qbits;
        const int64_t k = ((q + ((int64_t)b << 15)) + (1LL << (sh - 1))) >> sh;
        v = (int32_t)(k * (1LL << j->qbits)) - b;
    } else v = (int32_t)(q >> 15);
    if (v > 32767) v = 32767;
    else if (v < -32768) v = -32768;
    j->sd = q - (int64_t)v * 32768;
    return (int16_t)v;
}

/* 0F EE seq 2k, k little-endian int16, seq: one FMC3 frame. */
static void ft8_fill(ft8_job_t *j, uint8_t *f, uint8_t seq)
{
    f[0] = 0x0F; f[1] = 0xEE; f[2] = seq; f[3] = (uint8_t)(2u * FT8_K);
    if (j->dfix[1] > 0 || j->dfix[3] > 0) ft8_drift_anchor(j, j->t);
    for (unsigned i = 0; i < FT8_K; i++) {
        const int16_t v = ft8_word(j, ft8_hz_at(j));
        j->t++;
        f[4 + 2 * i] = (uint8_t)v;
        f[5 + 2 * i] = (uint8_t)((uint16_t)v >> 8);
    }
    f[4 + 2 * FT8_K] = seq;
}

static bool ft8_pulse_init(ft8_job_t *j)
{
    j->pulse = ls_mem_plain(heap_caps_malloc(sizeof(float) * 3 * FT8_SPS, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!j->pulse) return false;
    /* the GMSK frequency pulse with BT 2.0, as DIGI's synthesizer */
    const float c = 3.14159265f * sqrtf(2.0f / logf(2.0f)) * 2.0f;
    for (int k = 0; k < 3 * FT8_SPS; k++) {
        const float t = ((float)k - 1.5f * (float)FT8_SPS) / (float)FT8_SPS;
        j->pulse[k] = 0.5f * (erff(c * (t + 0.5f)) - erff(c * (t - 0.5f)));
    }
    return true;
}

/* ---- the session ----------------------------------------------------------- */

static void ft8_lease(void)
{
    if (ls_mesh_radio_wanted) (void)ls_mesh_radio_wanted();   /* keeps a background lease */
}

/* Lock held, program in and stopped: FMC3's control block back (memory order). */
static esp_err_t ft8_ctl_read_locked(uint32_t *ctl)
{
    EXT_RAM_BSS_ATTR static uint8_t b[4 * F_N];
    const esp_err_t err = cop_mem_read_locked(FT8_CTL, b, F_N);
    for (unsigned i = 0; err == ESP_OK && i < F_N; i++)
        ctl[i] = b[4 * i] | (uint32_t)b[4 * i + 1] << 8 | (uint32_t)b[4 * i + 2] << 16 | (uint32_t)b[4 * i + 3] << 24;
    return err;
}

/* Keys, plays and ends one transmission. mark_us (esp_timer, 0 = none): the
   frame starts then; the part holds tone 0 from key-up until it. Holds the
   radio lock throughout; any exit after keying goes through standby and the
   part's reset. */
static esp_err_t ft8_session(ft8_job_t *j, int64_t mark_us, const char **why_out)
{
    const char *why = NULL;
    esp_err_t err = ESP_OK, stop = ESP_OK, recovery = ESP_OK;
    bool fast = false, prio = false, antenna = false, playing = false, rx = false;
    const UBaseType_t prio0 = uxTaskPriorityGet(NULL);
    const uint32_t gen = __atomic_load_n(&s_lrtx_cancel_generation, __ATOMIC_ACQUIRE);
    uint32_t cap_hz0 = 0, marker = 0;
    j->phase = "preflight";

    bool locked = false;
    for (int i = 0; i < 20 && !(locked = ls_lora_hw_try_lock()); i++) vTaskDelay(pdMS_TO_TICKS(10));
    if (!locked) { *why_out = "radio lock busy"; return ESP_ERR_INVALID_STATE; }
    const bool bg_mine = ls_mesh_radio_hold_bg != NULL;
    if (!s_bound) why = "radio not bound";
    else if (!s_info.lr2021) why = "LR2021 required";
    else if (s_info.fw_major != 1 || s_info.fw_minor != 24) why = "LR2021 ROM 1.24 required (FMC3 is built for it)";
    else if (!lr.cfg_valid) why = "LoRa configuration invalid";
    else if (lr.tx_busy) why = "radio transmitting";
    else if (lr.scanning) why = "scanner holds the radio";
    else if (lr.fsk_active) why = "FSK session holds the radio";
    else if (ms.active || lr20xx_modes_active()) why = "modem session holds the radio";
    else if (s_exp_active) why = "experiment holds the radio";
    else if (lr20xx_stream_source2_active()) why = "I/Q stream holds the radio";
    else if (s_lrtx_sending) why = "I/Q transmitter holds the radio";
    else if (ls_field_owned && ls_field_owned()) why = "field session holds the radio";
    else if (!bg_mine && ls_mesh_radio_bg && ls_mesh_radio_bg()) why = "background listener holds the radio";
    else if (!tx_hz_ok(j->set_hz) || j->set_hz >= LR20XX_HF_PATH_MIN_HZ) why = "frequency outside the LF transmit band";
    if (!why) {
        const uint32_t secs = j->kind == FT8_SEND ? 15u : j->kind == FT8_STEPS ? 13u : j->secs + 1u;
        const int p = ls_tx_protect(LS_TX_SOCKET, j->dbm, false, secs * 1000000u, esp_timer_get_time());
        if (p) why = p == -23 ? "PA thermal protection" : p == -22 ? "hardware duty limit" : "hardware power limit";
    }
    if (!why && ls_board_hw_antenna_tx_begin() != ESP_OK) why = "antenna TX route failed";
    else if (!why) antenna = true;
    if (!why && (err = lr20xx_read_reg32(FT8_PRAM_MARK, &marker)) != ESP_OK) why = "ROM marker read failed";
    if (why) {
        if (antenna) ls_board_hw_antenna_tx_end();
        ls_lora_hw_unlock();
        *why_out = why;
        return err != ESP_OK ? err : ESP_ERR_INVALID_STATE;
    }

    rx = lr.rx_mode || lr.rearm;
    j->phase = "program";
    /* A patch already active moved PRAM's write window: the reset clears it. */
    if (marker == FT8_PRAM_MAGIC) { s_recovered = false; err = recover_locked("chip ft8 clears a patch"); }
    if (err == ESP_OK && !j->plain) err = cop_upload_image_locked(&COP_FMC);
    if (err == ESP_OK && j->plain) err = step_ok(lr20xx_set_standby(false), "lrft8 standby");
    if (err == ESP_OK && !j->plain) {
        /* FMC3 control block (lrb_fmc_stream_load): bell every frame (bit 31,
           routed to no DIO here), paced by the part's count 1280 a sample */
        uint32_t set[F_N] = {0};
        set[F_BELL] = FT8_BELL; set[F_PE] = FT8_K; set[F_PG] = 25;
        set[F_CA] = FT8_IRQ_CLEAR; set[F_CV] = FT8_BELL;
        set[F_TA] = FT8_TICK; set[F_TP] = FT8_CPU_HZ / FT8_RATE;
        for (unsigned i = 0; err == ESP_OK && i < F_N; i++) err = lr20xx_write_reg32(FT8_CTL + 4u * i, set[i]);
        /* the count runs only with the timestamp block on: SetTimestampSource
           slot 0, source 3 (it stood at 0 after a reset until then) */
        const uint8_t ts_on = 0x03;
        if (err == ESP_OK) err = step_ok(lr20xx_write(0x0216, &ts_on, 1), "lrft8 timestamp count");
    }
    j->phase = "carrier";
    const uint8_t gfsk = LR20XX_PKT_TYPE_GFSK, cw = 0x02;   /* CW is not offered for LR-FHSS */
    if (err == ESP_OK) err = step_ok(lr20xx_set_packet_type(gfsk), "lrft8 packet type");
    if (err == ESP_OK) err = lr20xx_tune_rx(j->set_hz, -1);
    if (err == ESP_OK) err = lr20xx_dcdc_workaround_set();
    if (err == ESP_OK) err = set_pa_lf_locked(j->dbm);
    if (err == ESP_OK && !lr20xx_tx_allowed()) err = ESP_ERR_NOT_SUPPORTED;
    if (err == ESP_OK && lrtx_cancelled(gen)) { err = ESP_ERR_INVALID_STATE; j->phase = "cancelled"; }
    if (err == ESP_OK) {
        lr.tx_busy = true;
        err = step_ok(lr20xx_write(0x020E, &cw, 1), "lrft8 SetTxTestMode CW");
        j->t_key = esp_timer_get_time();
    }
    if (err == ESP_OK) {
        vTaskDelay(pdMS_TO_TICKS(2) ? pdMS_TO_TICKS(2) : 1);
        err = lr20xx_read_reg32(FT8_PLL, &j->base);
        if (err == ESP_OK && !j->base) err = ESP_ERR_INVALID_RESPONSE;
        if (err == ESP_OK) {
            /* on air: a plain carrier on the grid line under the word, the
               program's dither averages to the word itself */
            const double w = j->plain ? (double)(j->base & ~127u) : (double)j->base;
            s_tx_last_asked = j->hz;
            s_tx_last_air = w / 1.048576 * (1.0 + settings_get_lr_fcorr_ppb() * 1e-9) * (1.0 + (double)j->ppm * 1e-6);
        }
    }

    if (err == ESP_OK && j->plain) {
        j->phase = "plain carrier";
        const int64_t end = j->t_key + (int64_t)j->secs * 1000000;
        int64_t lease = 0;
        while (esp_timer_get_time() < end) {
            if (lrtx_cancelled(gen)) { err = ESP_ERR_INVALID_STATE; j->phase = "cancelled"; break; }
            if (esp_timer_get_time() - lease > 1000000) { ft8_lease(); lease = esp_timer_get_time(); }
            vTaskDelay(pdMS_TO_TICKS(10));
        }
    } else if (err == ESP_OK) {
        /* Frames at the Nano's verified radio B clock, 16 MHz, on the
           acquired bus; the console task above the UI while it feeds. */
        j->phase = "fast SPI";
        cap_hz0 = ls_lora_hw_capture_hz();
        err = ls_lora_hw_capture_set_hz(16000000u);
        if (err == ESP_OK) err = ls_lora_hw_capture_fast(true);
        fast = err == ESP_OK;
        if (fast && prio0 < 18) { vTaskPrioritySet(NULL, 18); prio = true; }
        if (err == ESP_OK) {
            j->phase = "play";
            const uint32_t cyc = FT8_CPU_HZ / FT8_RATE - FT8_LOOP_EST;   /* used only if the count stops */
            /* entry 4: n 0 (until the end frame), cyc, step 0, flags 1|2|4 */
            const uint8_t a[14] = {4, 0, 0, 0, 0, (uint8_t)(cyc >> 24), (uint8_t)(cyc >> 16), (uint8_t)(cyc >> 8),
                                   (uint8_t)cyc, 0, 0, 0, 0, 1 | 2 | 4};
            err = lr20xx_write(0x012D, a, sizeof a);
            j->t_play = esp_timer_get_time();
            /* BUSY high: the program took the call and runs */
            bool up = false;
            while (err == ESP_OK && !up && esp_timer_get_time() - j->t_play < 5000)
                up = ls_lora_hw_busy_level() != 0;
            if (err == ESP_OK && !up) err = ESP_ERR_TIMEOUT;
            playing = err == ESP_OK;
        }
        if (playing && mark_us > j->t_play) {
            j->pad = (long)((mark_us - j->t_play) * FT8_RATE / 1000000);
            j->total += j->pad;
        }
        uint8_t *pkt = ls_lora_hw_pkt();
        if (playing && !pkt) err = ESP_ERR_INVALID_STATE;
        const unsigned body = (unsigned)((j->total + FT8_K - 1) / FT8_K);
        const unsigned all = body + FT8_PRE + 1;   /* + the ring's drain, holding the last offset */
        int64_t last_end = j->t_play - FT8_GAP_US, lease = j->t_play;
        uint8_t seq = 0;
        j->phase = "feed";
        while (err == ESP_OK && j->frames < all) {
            if (lrtx_cancelled(gen)) { err = ESP_ERR_INVALID_STATE; j->phase = "cancelled"; break; }
            const int64_t now = esp_timer_get_time();
            const int64_t sched = j->t_play + ((int64_t)j->frames - (int64_t)FT8_PRE) * FT8_FRAME_US;
            const int64_t due = sched > last_end + FT8_GAP_US ? sched : last_end + FT8_GAP_US;
            if (now < due) {
                if (now - lease > 1000000) { ft8_lease(); lease = now; }
                vTaskDelay(1);
                continue;
            }
            if (j->frames >= FT8_PRE && now - sched > (int64_t)j->max_late_us) j->max_late_us = (unsigned)(now - sched);
            ft8_fill(j, pkt, seq);
            err = ls_lora_hw_transfer_bytes(pkt, pkt, FT8_FRAME_BYTES);
            last_end = esp_timer_get_time();
            seq++;
            j->frames++;
        }
        if (playing) {
            /* the end frame (no samples); the program returns, BUSY falls */
            j->phase = err == ESP_OK ? "end" : j->phase;
            const esp_err_t fe = pkt ? ESP_OK : ESP_ERR_INVALID_STATE;
            if (pkt) {
                pkt[0] = 0x0F; pkt[1] = 0xEE; pkt[2] = seq; pkt[3] = 0; pkt[4] = seq;
            }
            const esp_err_t ee = fe == ESP_OK ? ls_lora_hw_transfer_bytes(pkt, pkt, 5) : fe;
            j->stopped = ee == ESP_OK && ls_lora_hw_wait_not_busy(500);
            if (j->stopped) j->ctl_ok = ft8_ctl_read_locked(j->ctl) == ESP_OK;
            else if (err == ESP_OK) err = ee != ESP_OK ? ee : ESP_ERR_TIMEOUT;
        }
    }

    /* Carrier off, then the reset (PRAM cleared, a stuck program ended, the
       carrier certainly off) and LoRa back as it was. */
    stop = step_ok(lr20xx_set_standby(false), "lrft8 carrier off");
    lr.tx_busy = false;
    if (fast) {
        (void)ls_lora_hw_capture_fast(false);
        if (cap_hz0) (void)ls_lora_hw_capture_set_hz(cap_hz0);
    }
    if (prio) vTaskPrioritySet(NULL, prio0);
    if (antenna) ls_board_hw_antenna_tx_end();
    s_recovered = false;
    recovery = recover_locked("chip ft8 finished");
    if (recovery == ESP_OK) {
        lr.rearm = false;
        recovery = program_lora();
        if (recovery == ESP_OK && rx) recovery = lr_receive();
    }
    ls_lora_hw_unlock();
    if (err != ESP_OK && !*why_out) *why_out = j->phase;
    printf("lrft8: carrier off (%s), part reset and LoRa back (%s)\n", esp_err_to_name(stop), esp_err_to_name(recovery));
    return err != ESP_OK ? err : recovery;
}

/* ---- UTC, as DIGI takes it ------------------------------------------------- */

/* UTC in ms at esp_timer time now_us: a fresh RMC (with the receiver's
   output lag), else the system clock when set. NULL source: no clock. */
static int64_t ft8_utc_ms(int64_t now_us, const char **src)
{
    EXT_RAM_BSS_ATTR static ls_gps_state_t g;
    ls_gps_get(&g);
    const int64_t now_ms = now_us / 1000;
    if (g.utc_s && now_ms - (int64_t)g.utc_ms < 3000) {
        *src = "GPS RMC";
        return (int64_t)g.utc_s * 1000 + FT8_GPS_LAG_MS + (now_ms - (int64_t)g.utc_ms);
    }
    if (ls_time_is_synced()) {
        struct timeval tv;
        gettimeofday(&tv, NULL);
        const int64_t since_us = esp_timer_get_time() - now_us;   /* read a little after now_us */
        const int s = ls_time_source();
        *src = s == 2 ? "NTP clock" : s == 3 ? "GPS-set clock" : "RTC clock";
        return (int64_t)tv.tv_sec * 1000 + tv.tv_usec / 1000 - since_us / 1000;
    }
    *src = NULL;
    return 0;
}

/* ---- console ------------------------------------------------------------------ */

static uint32_t ft8_mhz(const char *s)
{
    char *end = NULL;
    const double v = strtod(s, &end);
    if (end == s || *end || !(v > 0) || v > 4000) return 0;
    return (uint32_t)llround(v * 1e6);
}

static void ft8_usage(void)
{
    puts("usage: lora lrft8 send <MHz dial> [even|odd] <message> [at Hz] [dbm -9..0] [ppm X] [txoff X] [dfix A1 T1 A2 T2|nano|off] [qbits 0..10] [lead ms]\n"
         "       lora lrft8 cw <MHz> <seconds 1..300> [dbm N] [ppm X] [txoff X] [dfix ...] [qbits N] [plain]\n"
         "       lora lrft8 steps <MHz> [dbm N] [ppm X] [txoff X] [dfix ...] [qbits N]\n"
         "  txoff: the transmit's offset above lrfcorr, ppm (default +0.055 once lrfcorr is set)\n"
         "  send: tone 0 at dial + at (1500 Hz), 0.5 s into the next 15 s UTC slot; message e.g. \"CQ K1ABC FN42\"\n"
         "  TX goes out whichever antenna is selected (internal or MMCX1), the board's normal route");
}

LR_CMD lrft8_command(int argc, char **argv)
{
    const char *sub = argc > 2 ? argv[2] : "";
    const ft8_kind_t kind = !strcmp(sub, "send") ? FT8_SEND : !strcmp(sub, "cw") ? FT8_CW :
                            !strcmp(sub, "steps") ? FT8_STEPS : (ft8_kind_t)-1;
    const uint32_t mhz_hz = argc > 3 ? ft8_mhz(argv[3]) : 0;
    if ((int)kind < 0 || !mhz_hz) { ft8_usage(); return 1; }
    ft8_job_t *j = heap_caps_calloc(1, sizeof(*j), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!j) { puts("lrft8: out of memory"); return 1; }
    j->kind = kind; j->dbm = -9; j->qbits = 7;
    int parity = -1, lead_ms = 400, rc = 1;
    float at = kind == FT8_SEND ? 1500.0f : 0.0f;
    bool dfix_nano = false, bad = false, held = false, txoff_set = false;
    char text[64] = "", echo[48] = "";
    int64_t mark = 0, slot = 0;
    const char *src = NULL, *why = NULL;
    esp_err_t err = ESP_FAIL;
    int i = 4;
    if (kind == FT8_CW) {
        j->secs = argc > 4 ? (uint32_t)strtoul(argv[4], NULL, 10) : 0;
        if (j->secs < 1 || j->secs > FT8_SECS_MAX) bad = true;
        i = 5;
    }
    for (; i < argc && !bad; i++) {
        const char *a = argv[i];
        const bool val = i + 1 < argc;
        if (!strcmp(a, "even") || !strcmp(a, "odd")) parity = a[0] == 'o';
        else if (!strcmp(a, "plain")) j->plain = true;
        else if (!strcmp(a, "dbm") && val) j->dbm = atoi(argv[++i]);
        else if (!strcmp(a, "ppm") && val) j->ppm = (float)atof(argv[++i]);
        else if (!strcmp(a, "txoff") && val) { j->txoff = (float)atof(argv[++i]); txoff_set = true; }
        else if (!strcmp(a, "qbits") && val) j->qbits = (unsigned)atoi(argv[++i]);
        else if (!strcmp(a, "at") && val) at = (float)atof(argv[++i]);
        else if (!strcmp(a, "lead") && val) lead_ms = atoi(argv[++i]);
        else if (!strcmp(a, "dfix") && val && (!strcmp(argv[i + 1], "off") || !strcmp(argv[i + 1], "nano"))) {
            dfix_nano = !strcmp(argv[++i], "nano");
            if (!dfix_nano) memset(j->dfix, 0, sizeof j->dfix);
        } else if (!strcmp(a, "dfix") && i + 4 < argc) {
            for (int k = 0; k < 4; k++) j->dfix[k] = (float)atof(argv[++i]);
            dfix_nano = false;
        } else if (kind == FT8_SEND) {
            if (strlen(text) + strlen(a) + 2 > sizeof text) bad = true;
            else { if (*text) strcat(text, " "); strcat(text, a); }
        } else bad = true;
    }
    for (char *p = text; *p; p++) if (*p >= 'a' && *p <= 'z') *p = (char)(*p - 32);
    if (j->dbm < LR20XX_TX_POWER_MIN_DBM || j->dbm > 0) { puts("lrft8: dbm -9..0"); bad = true; }
    if (j->qbits > 10) { puts("lrft8: qbits 0..10"); bad = true; }
    if (!(j->ppm >= -100.0f && j->ppm <= 100.0f)) { puts("lrft8: ppm -100..100"); bad = true; }
    if (!(at >= 0.0f && at <= 3000.0f) || (kind == FT8_SEND && at < 100.0f)) { puts("lrft8: at 100..3000 Hz"); bad = true; }
    if (lead_ms < 100 || lead_ms > 1500) { puts("lrft8: lead 100..1500 ms"); bad = true; }
    for (int k = 0; k < 4; k++)
        if (!(j->dfix[k] >= -1000.0f && j->dfix[k] <= 1000.0f)) { puts("lrft8: dfix values within +-1000"); bad = true; break; }
    if (kind == FT8_SEND && !*text) bad = true;
    if (j->plain && kind != FT8_CW) bad = true;
    if (bad) { ft8_usage(); goto out; }

    if (!(j->txoff >= -1.0f && j->txoff <= 1.0f)) { puts("lrft8: txoff -1..1 ppm"); goto out; }
    /* lrfcorr is the crystal as the receiver sees it (`lora lrcell ... set`,
       `lrfcorr learn`). An LR2021's transmit sits above that: +0.065 ppm on
       this T-Display, +0.044 on the Nano's radio B (HackRF on an LTE
       tower at 903 MHz). Added only once lrfcorr is set; `txoff` overrides. */
    if (!txoff_set) j->txoff = settings_get_lr_fcorr_ppb() != 0 ? LR_TXOFF_PPM : 0.0f;
    j->hz = mhz_hz + (uint32_t)lrintf(at);
    const double tx_ppm = (double)j->ppm + (double)j->txoff;
    j->set_hz = tx_ppm == 0.0 ? j->hz : (uint32_t)llround((double)j->hz / (1.0 + tx_ppm * 1e-6));
    if (dfix_nano) {
        /* radio B on the Nano, at 915 MHz: 24.98 Hz / 0.438 s + 27.20 Hz / 5.456 s, as ppm */
        j->dfix[0] = 0.02730f * (float)j->set_hz * 1e-6f; j->dfix[1] = 0.438f;
        j->dfix[2] = 0.02973f * (float)j->set_hz * 1e-6f; j->dfix[3] = 5.456f;
    }
    if (kind == FT8_SEND) {
        if (!lrft8_encode(text, j->tones, echo, sizeof echo)) { printf("lrft8: \"%s\" has no FT8 form\n", text); goto out; }
        if (!ft8_pulse_init(j)) { puts("lrft8: out of memory"); goto out; }
        j->total = (long)FT8_NN * FT8_SPS;
    } else j->total = kind == FT8_CW ? (long)j->secs * FT8_RATE : 2L * FT8_RATE + 34L * (3L * FT8_RATE / 10);

    const char *what = kind == FT8_SEND ? "send" : kind == FT8_CW ? (j->plain ? "cw plain" : "cw") : "steps";
    if (kind == FT8_SEND) printf("lrft8 send: FT8 \"%s\", dial %.6f MHz, tone 0 at %.6f MHz", echo, mhz_hz / 1e6, j->hz / 1e6);
    else printf("lrft8 %s: carrier %.6f MHz", what, j->hz / 1e6);
    if (kind == FT8_CW) printf(" for %lu s", (unsigned long)j->secs);
    printf(" (set %.6f MHz: ppm %+.3f, txoff %+.3f, lrfcorr %+.3f), %d dBm, qbits %u, dfix ", j->set_hz / 1e6,
           (double)j->ppm, (double)j->txoff, settings_get_lr_fcorr_ppb() / 1000.0, j->dbm, j->plain ? 0 : j->qbits);
    if (j->dfix[1] > 0 || j->dfix[3] > 0)
        printf("%.2f Hz / %.3f s + %.2f Hz / %.3f s\n", (double)j->dfix[0], (double)j->dfix[1], (double)j->dfix[2], (double)j->dfix[3]);
    else puts("off");
    /* The operator's antenna choice, never a reason to refuse (ls_board_hw.h). */
    printf("lrft8: TX goes out the %s antenna\n",
           !ls_board_hw_antenna_is_external() ? "internal"
           : ls_board_hw_antenna_mmcx_tx() ? "MMCX1 (external)" : "internal (MMCX1 is set RX ONLY)");

    /* MeshCore off the radio before anything waits for the slot. */
    if (ls_mesh_radio_hold_bg) {
        for (int k = 0; k < 150 && !(held = ls_mesh_radio_hold_bg(true)); k++) vTaskDelay(pdMS_TO_TICKS(10));
        if (!held) { ls_mesh_radio_hold_bg(false); puts("lrft8: refused: MeshCore did not let go of the radio"); goto out; }
    }
    if (kind == FT8_SEND) {
        const int64_t now = esp_timer_get_time();
        const int64_t utc = ft8_utc_ms(now, &src);
        if (src) {
            slot = utc / FT8_SLOT_MS * FT8_SLOT_MS;
            if (utc > slot + 500 - lead_ms - 20) slot += FT8_SLOT_MS;
            if (parity >= 0) while (((slot / FT8_SLOT_MS) & 1) != parity) slot += FT8_SLOT_MS;
            mark = now + (slot + 500 - utc) * 1000;
            const long sod = (long)(slot / 1000 % 86400);
            printf("lrft8 send: slot %02ld:%02ld:%02ld UTC (%s, %s), keying %d ms before the 0.5 s mark\n", sod / 3600,
                   sod / 60 % 60, sod % 60, (slot / FT8_SLOT_MS) & 1 ? "odd" : "even", src, lead_ms);
            const uint32_t gen = __atomic_load_n(&s_lrtx_cancel_generation, __ATOMIC_ACQUIRE);
            int64_t d, lease = now;
            while ((d = mark - (int64_t)lead_ms * 1000 - esp_timer_get_time()) > 0) {
                if (lrtx_cancelled(gen)) { puts("lrft8: cancelled before keying"); goto release; }
                if (esp_timer_get_time() - lease > 1000000) {
                    lease = esp_timer_get_time();
                    if (ls_mesh_radio_wanted && ls_mesh_radio_wanted()) { puts("lrft8: refused: MeshCore wants the radio"); goto release; }
                }
                vTaskDelay(d > 30000 ? pdMS_TO_TICKS(20) : 1);
            }
        } else puts("lrft8 send: no UTC (no fresh GPS fix, clock not set): sending now, not on a slot");
    }

    err = ft8_session(j, mark, &why);
    if (why && !j->t_key) printf("lrft8: refused: %s (%s)\n", why, esp_err_to_name(err));
    else if (why) printf("lrft8: stopped in %s: %s\n", why, esp_err_to_name(err));
    if (j->t_key) {
        const uint32_t b = j->base;
        printf("lrft8: word 0x%08lX (%.4f Hz, low bits 0x%02lX)", (unsigned long)b, b / 1.048576,
               (unsigned long)(b & 127u));
        if (j->plain)
            printf(", plain carrier on the grid line under it: on air %.1f Hz (%+.1f Hz from asked)",
                   s_tx_last_air, s_tx_last_air - (double)j->hz);
        if (mark && j->t_play) {
            const double early = (mark - j->t_play) / 1e6;
            printf(", keyed %.3f s %s the mark%s", fabs(early), early >= 0 ? "before" : "AFTER",
                   early >= 0 ? ", frame on the mark" : ", frame late by that much");
        }
        putchar('\n');
    }
    if (j->t_play) {
        printf("lrft8: %u frames sent, at most %.1f ms behind schedule (%.1f ms of slack)", j->frames, j->max_late_us / 1000.0,
               (double)(FT8_PRE * FT8_FRAME_US) / 1000.0);
        if (!j->stopped) puts("; the program did not stop on the end frame (reset ended it)");
        else if (!j->ctl_ok) puts("; control block read failed");
        else {
            const uint32_t *c = j->ctl;
            printf("\n  chip: %lu frames taken, %lu bad, %lu samples played (%.2f s), underruns %lu, late %lu (max %lu counts)%s\n",
                   (unsigned long)c[F_FRAMES], (unsigned long)c[F_BAD], (unsigned long)c[F_PLAYED],
                   c[F_PLAYED] / (double)FT8_RATE, (unsigned long)c[F_UND], (unsigned long)c[F_LATE],
                   (unsigned long)c[F_LMAX], c[F_STOP] == 0x5449434Bu ? ", COUNT STOPPED: paced by counted cycles" : "");
        }
    }
    rc = err == ESP_OK ? 0 : 1;
release:
    if (held) ls_mesh_radio_hold_bg(false);
out:
    heap_caps_free(j->pulse);
    heap_caps_free(j);
    return rc;
}
