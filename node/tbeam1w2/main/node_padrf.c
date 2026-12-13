/* PAD over the air: the stick as a radio mouse and remote, the way an NRF24
 * dongle mouse works, but sub-GHz with the LR2021 (`pad to radio`).
 *
 * Every frame is 2-FSK, 9600 baud, +/-20 kHz, unshaped, 48 preamble bits,
 * sync word 0x4C535032 ("LSP2"), then 16 bytes, sent as an I/Q burst through
 * the radio library (125 kS/s, LF PA, -9 dBm into the board's PA path: the
 * tested transmit contract). Any LR2021 or SX126x in GFSK packet mode hears
 * it with a fixed 16-byte payload and the chip's CRC and whitening off: the
 * frame is PN9-scrambled here and carries its own tag.
 *
 *   0      kind   'M' mouse, 'K' key, 'D' dial, 'H' hello
 *   1      id     the node's MAC, last byte
 *   2..3   the frame counter, low 16 bits LE (32 bits, kept across power-offs)
 *   4      M: buttons (1 L, 2 R, 4 M)  K: key code  D: dial index  H: pad mode
 *   5..9   M: dx int16 LE, dy int16 LE, wheel int8
 *          D: value int32 LE, place (step = 10^place)
 *          H: the whole counter, uint32 LE
 *   10     the pad mode (0 off, 1 mouse, 2 dial, 3 keys)
 *   11     flags: bit 0 = paired (tag made with the pairing key)
 *   12..15 tag: SipHash-2-4 over bytes 0..11 and the counter's high 16 bits
 *          (LE), low 32 bits LE. Key: the pairing key, or 16 zero bytes when
 *          not paired (then it is only a strong checksum).
 *
 * A receiver keeps the last counter it took from each node and drops any
 * frame that is not newer: a recording played back moves nothing. Hellos
 * (once a second when idle, at least every 5 s) carry the whole counter so a
 * receiver that starts late can find the high half. A key frame goes twice
 * with the same counter; the second is a duplicate to the receiver.
 *
 * `pad pair` makes a 128-bit key (kept in NVS) and sends it as `PD pair` on
 * USB and the P4 link, which is how the NODE app learns it. The link itself
 * is not encrypted: pair where no one is listening. Radio only while no radio
 * job runs: a burst holds the radio for ~25 ms. */
#include "node.h"
#include "node_pad.h"
#include "node_padrf.h"
#include "radio.h"
#include "lr2021_iq_tx.h"
#include <math.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include "esp_mac.h"
#include "esp_random.h"
#include "nvs.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#define RATE 125000u
#define BAUD 9600u
#define DEV 20000.0f
#define PRE_BITS 48
#define TAIL_BITS 8
#define FRAME PADRF_FRAME
#define BITS (PRE_BITS + 32 + FRAME * 8 + TAIL_BITS)
#define PAIRS ((BITS * RATE + BAUD - 1) / BAUD)
#define RADIUS 48.0f

static const char *KEYS[] = {"", "up", "down", "left", "right", "enter", "esc", "vol+", "vol-", "mute", "next", "prev", "play"};

padrf_t RF = {.hz = 915000000u, .power = -18};
static SemaphoreHandle_t mx;
static int8_t iq[PAIRS * 2];
static int acc_dx, acc_dy, acc_w;
static unsigned btn, sent_btn = 0xFF;
static uint8_t keyq[8], kq_n;
static bool dial_dirty;
static int dial_idx, dial_place;
static int32_t dial_val;
static uint8_t id, key[16];
static bool keyed;
static uint32_t ctr, ctr_saved;     /* the next counter; NVS holds one past what may have gone out */

static uint32_t now_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000); }

/* SipHash-2-4 (Aumasson and Bernstein), 64-bit out */
#define ROTL(x, b) (uint64_t)(((x) << (b)) | ((x) >> (64 - (b))))
#define SIPROUND do { v0 += v1; v1 = ROTL(v1, 13); v1 ^= v0; v0 = ROTL(v0, 32); v2 += v3; v3 = ROTL(v3, 16); v3 ^= v2; \
                      v0 += v3; v3 = ROTL(v3, 21); v3 ^= v0; v2 += v1; v1 = ROTL(v1, 17); v1 ^= v2; v2 = ROTL(v2, 32); } while(0)
static uint64_t le64(const uint8_t *p)
{
    uint64_t v = 0;
    for(int i = 7; i >= 0; i--) v = v << 8 | p[i];
    return v;
}
uint64_t padrf_siphash(const uint8_t k[16], const uint8_t *m, unsigned n)
{
    const uint64_t k0 = le64(k), k1 = le64(k + 8);
    uint64_t v0 = 0x736f6d6570736575ULL ^ k0, v1 = 0x646f72616e646f6dULL ^ k1;
    uint64_t v2 = 0x6c7967656e657261ULL ^ k0, v3 = 0x7465646279746573ULL ^ k1;
    const unsigned end = n - n % 8;
    for(unsigned i = 0; i < end; i += 8) {
        const uint64_t mi = le64(m + i);
        v3 ^= mi; SIPROUND; SIPROUND; v0 ^= mi;
    }
    uint64_t b = (uint64_t)n << 56;
    for(unsigned i = 0; i < n % 8; i++) b |= (uint64_t)m[end + i] << (8 * i);
    v3 ^= b; SIPROUND; SIPROUND; v0 ^= b;
    v2 ^= 0xff; SIPROUND; SIPROUND; SIPROUND; SIPROUND;
    return v0 ^ v1 ^ v2 ^ v3;
}

static void nv_put(const char *k, const void *v, size_t n)
{
    nvs_handle_t h;
    if(nvs_open("node", NVS_READWRITE, &h)) return;
    if(v) nvs_set_blob(h, k, v, n);
    else nvs_erase_key(h, k);
    nvs_commit(h);
    nvs_close(h);
}
static bool nv_get(const char *k, void *v, size_t n)
{
    nvs_handle_t h;
    if(nvs_open("node", NVS_READONLY, &h)) return false;
    size_t got = n;
    const bool ok = !nvs_get_blob(h, k, v, &got) && got == n;
    nvs_close(h);
    return ok;
}

/* the frame, before PN9: the same 16 bytes go out on Wi-Fi */
void padrf_frame(uint8_t f[PADRF_FRAME], uint8_t kind, uint8_t a4, const uint8_t body[5], uint8_t mode, uint32_t c)
{
    static const uint8_t ZERO[16];
    f[0] = kind; f[1] = id; f[2] = (uint8_t)c; f[3] = (uint8_t)(c >> 8);
    f[4] = a4;
    memcpy(f + 5, body, 5);
    f[10] = mode;
    f[11] = keyed ? 1 : 0;
    uint8_t m[14];
    memcpy(m, f, 12);
    m[12] = (uint8_t)(c >> 16); m[13] = (uint8_t)(c >> 24);
    const uint64_t t = padrf_siphash(keyed ? key : ZERO, m, sizeof(m));
    for(int i = 0; i < 4; i++) f[12 + i] = (uint8_t)(t >> (8 * i));
}

/* the next counter; a block of 1024 is set aside in NVS at a time */
static uint32_t next_ctr(void)
{
    if(ctr >= ctr_saved) {
        ctr_saved = ctr + 1024;
        nv_put("pad_ctr", &ctr_saved, sizeof(ctr_saved));
    }
    return ctr++;
}

/* PN9 (x^9 + x^5 + 1, seed 0x1FF), the CC1101 / SX126x whitening sequence */
void padrf_pn9(uint8_t *p, unsigned n)
{
    uint16_t s = 0x1FF;
    for(unsigned i = 0; i < n; i++) {
        p[i] ^= (uint8_t)s;
        for(int b = 0; b < 8; b++) s = (uint16_t)((s >> 1) | (((s ^ (s >> 5)) & 1) << 8));
    }
}

/* The bits on air -> I/Q, continuous phase. */
static unsigned synth(const uint8_t frame[FRAME])
{
    uint8_t bytes[(BITS + 7) / 8];
    unsigned n = 0;
    for(int i = 0; i < PRE_BITS / 8; i++) bytes[n++] = 0x55;
    bytes[n++] = 0x4C; bytes[n++] = 0x53; bytes[n++] = 0x50; bytes[n++] = 0x32;
    memcpy(bytes + n, frame, FRAME);
    n += FRAME;
    bytes[n++] = 0x55;
    const unsigned bits = n * 8;
    float ph = 0;
    const float step = 2.0f * (float)M_PI * DEV / (float)RATE;
    unsigned k = 0;
    for(; k < PAIRS; k++) {
        const unsigned bit = (unsigned)((uint64_t)k * BAUD / RATE);
        if(bit >= bits) break;
        int one = (bytes[bit >> 3] >> (7 - (bit & 7))) & 1;
        if(RF.invert) one = !one;
        ph += one ? step : -step;
        if(ph > (float)M_PI) ph -= 2.0f * (float)M_PI;
        if(ph < -(float)M_PI) ph += 2.0f * (float)M_PI;
        iq[2 * k] = (int8_t)lrintf(RADIUS * cosf(ph));
        iq[2 * k + 1] = (int8_t)lrintf(RADIUS * sinf(ph));
    }
    return k;
}

static bool send_air(const uint8_t frame[FRAME])
{
    if(job_current() != JOB_IDLE || !radio_ready_n(0)) { RF.busy++; return false; }
    uint8_t f[FRAME];
    memcpy(f, frame, FRAME);
    padrf_pn9(f, FRAME);
    const unsigned pairs = synth(f);
    lr2021_iq_tx t = {.samples = iq, .pairs = pairs, .repeats = 1, .rate_hz = RATE, .frequency_hz = RF.hz,
                      .power_half_db = RF.power, .pa = LR2021_IQ_PA_LF, .flags = LR2021_IQ_TX_CHECKED};
    lr2021_iq_tx_result r;
    const uint64_t t0 = esp_timer_get_time();
    int e = lr2021_iq_transmit(radio_hal_n(0), radio_board_n(0), &t, &r);
    if(e == LR2021_IQ_DATA || e == LR2021_IQ_TIMEOUT) {
        /* a FIFO slip (the S3 was late topping it up): send the same frame again; if the
           first one was heard after all, the receiver counts it as a duplicate */
        RF.last_flags = r.tx_flags;
        RF.last_gap_us = (uint32_t)r.max_service_gap_us;
        RF.retries++;
        e = lr2021_iq_transmit(radio_hal_n(0), radio_board_n(0), &t, &r);
    }
    RF.last_us = (uint32_t)(esp_timer_get_time() - t0);
    RF.air_us = (uint32_t)r.elapsed_us;
    if(e) {
        RF.errors++;
        RF.last_error = e;
        RF.last_flags = r.tx_flags;
        RF.last_gap_us = (uint32_t)r.max_service_gap_us;
        return false;
    }
    RF.frames++;
    return true;
}

/* one frame to every route that takes frames */
static void deliver(uint8_t kind, uint8_t a4, const uint8_t body[5], uint8_t mode, uint32_t c)
{
    uint8_t f[FRAME];
    padrf_frame(f, kind, a4, body, mode, c);
    if(PAD.to & PAD_TO_WIFI) padwifi_send(f);
    if(PAD.to & PAD_TO_RADIO) send_air(f);
}

static void task(void *arg)
{
    (void)arg;
    uint32_t hello_at = 0, any_hello = 0;
    for(;;) {
        if(!(PAD.to & (PAD_TO_RADIO | PAD_TO_WIFI))) { vTaskDelay(pdMS_TO_TICKS(100)); continue; }
        const uint32_t now = now_ms();
        uint8_t kind = 0, a3 = 0, body[5] = {0}, k = 0;
        xSemaphoreTake(mx, portMAX_DELAY);
        if(kq_n) {
            k = keyq[0];
            memmove(keyq, keyq + 1, --kq_n);
        } else if(dial_dirty) {
            kind = 'D'; a3 = (uint8_t)dial_idx;
            memcpy(body, &dial_val, 4);
            body[4] = (uint8_t)dial_place;
            dial_dirty = false;
        } else if(acc_dx || acc_dy || acc_w || btn != sent_btn || (btn && now - hello_at >= 300)) {
            const int dx = acc_dx < -32767 ? -32767 : acc_dx > 32767 ? 32767 : acc_dx;
            const int dy = acc_dy < -32767 ? -32767 : acc_dy > 32767 ? 32767 : acc_dy;
            const int w = acc_w < -127 ? -127 : acc_w > 127 ? 127 : acc_w;
            kind = 'M'; a3 = (uint8_t)btn;
            body[0] = (uint8_t)dx; body[1] = (uint8_t)(dx >> 8); body[2] = (uint8_t)dy; body[3] = (uint8_t)(dy >> 8);
            body[4] = (uint8_t)(int8_t)w;
            acc_dx -= dx; acc_dy -= dy; acc_w -= w;
            sent_btn = btn;
        }
        xSemaphoreGive(mx);
        const uint8_t mode = (uint8_t)PAD.mode;
        if(!kind && !k && (now - hello_at >= 1000 || now - any_hello >= 5000)) {
            kind = 'H'; a3 = mode;   /* the whole counter, for a receiver that starts late */
        } else if(kind && now - any_hello >= 5000) {
            /* busy for 5 s: this one goes after a hello */
            const uint32_t c = next_ctr();
            uint8_t hb[5] = {(uint8_t)c, (uint8_t)(c >> 8), (uint8_t)(c >> 16), (uint8_t)(c >> 24), 0};
            deliver('H', mode, hb, mode, c);
            any_hello = now;
        }
        if(k) {   /* a key goes twice, same counter: a lost frame does not lose the key */
            const uint32_t c = next_ctr();
            deliver('K', k, body, mode, c);
            if(PAD.to & PAD_TO_RADIO) {   /* the second copy on the air only; Wi-Fi does not lose frames that way */
                uint8_t f[FRAME];
                padrf_frame(f, 'K', k, body, mode, c);
                send_air(f);
            }
            hello_at = now;
        } else if(kind == 'H') {
            const uint32_t c = next_ctr();
            const uint8_t hb[5] = {(uint8_t)c, (uint8_t)(c >> 8), (uint8_t)(c >> 16), (uint8_t)(c >> 24), 0};
            deliver('H', a3, hb, mode, c);
            hello_at = any_hello = now;
        } else if(kind) {
            deliver(kind, a3, body, mode, next_ctr());
            hello_at = now;
        } else {
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }
        RF.rate_hz = RF.last_us ? 1e6f / (float)(RF.last_us > 10000 ? RF.last_us : 10000) : 0;
        /* the radio paces itself (~75 ms a frame); Wi-Fi alone: 50 a second at most */
        vTaskDelay(pdMS_TO_TICKS(RF.gap_ms ? RF.gap_ms : (PAD.to & PAD_TO_RADIO) ? 0 : 20));
    }
}

void padrf_mouse(int dx, int dy, unsigned buttons, int wheel)
{
    if(!mx) return;
    xSemaphoreTake(mx, portMAX_DELAY);
    acc_dx += dx; acc_dy += dy; acc_w += wheel;
    btn = buttons & 7;
    xSemaphoreGive(mx);
}

void padrf_key(const char *name)
{
    if(!mx) return;
    for(unsigned i = 1; i < sizeof(KEYS) / sizeof(KEYS[0]); i++)
        if(!strcmp(name, KEYS[i])) {
            xSemaphoreTake(mx, portMAX_DELAY);
            if(kq_n < sizeof(keyq)) keyq[kq_n++] = (uint8_t)i;
            xSemaphoreGive(mx);
            return;
        }
}

void padrf_dial(int idx, double value, int place)
{
    if(!mx) return;
    xSemaphoreTake(mx, portMAX_DELAY);
    dial_idx = idx;
    dial_val = (int32_t)llround(value);
    dial_place = place;
    dial_dirty = true;
    xSemaphoreGive(mx);
}

void padrf_status(char *out, unsigned cap)
{
    snprintf(out, cap, "radio=%s mhz=%.3f pwr=%d frames=%lu busy=%lu err=%lu retry=%lu lasterr=%d flags=%02x gap_us=%lu last_us=%lu air_us=%lu paired=%s id=%02x ctr=%lu%s",
             PAD.to & PAD_TO_RADIO ? "on" : "off", RF.hz / 1e6, RF.power, (unsigned long)RF.frames,
             (unsigned long)RF.busy, (unsigned long)RF.errors, (unsigned long)RF.retries, RF.last_error,
             RF.last_flags, (unsigned long)RF.last_gap_us, (unsigned long)RF.last_us, (unsigned long)RF.air_us,
             keyed ? "yes" : "no", id, (unsigned long)ctr, RF.invert ? " inv" : "");
}

/* pad radio [MHz] [pwr=half-dB] [gap=ms] [inv|norm] */
void padrf_cmd(int argc, char **argv)
{
    for(int i = 2; i < argc; i++) {
        const char *a = argv[i];
        if(!strncmp(a, "pwr=", 4)) {
            const int p = atoi(a + 4);
            if(p < LR2021_IQ_TX_MIN_POWER || p > LR2021_IQ_TX_MAX_POWER) { node_emit("ER pad radio pwr %d..%d (half dB)", LR2021_IQ_TX_MIN_POWER, LR2021_IQ_TX_MAX_POWER); return; }
            RF.power = p;
        } else if(!strncmp(a, "gap=", 4)) {
            const int g = atoi(a + 4);
            RF.gap_ms = (uint16_t)(g < 0 ? 0 : g > 1000 ? 1000 : g);
        } else if(!strcmp(a, "inv")) RF.invert = true;
        else if(!strcmp(a, "norm")) RF.invert = false;
        else {
            const double mhz = atof(a);
            if(mhz < 150 || mhz > 960) { node_emit("ER pad radio: 150..960 MHz"); return; }
            RF.hz = (uint32_t)llround(mhz * 1e6);
        }
    }
    const int32_t cfg[3] = {(int32_t)RF.hz, RF.power, RF.invert};
    nv_put("pad_rf", cfg, sizeof(cfg));
    char s[200];
    padrf_status(s, sizeof(s));
    node_emit("PD %s", s);
}

bool padrf_paired(void) { return keyed; }
uint8_t padrf_id(void) { return id; }

/* pad pair [new|off]: make (or forget) the key the frames are tagged with */
void padrf_pair(int argc, char **argv)
{
    const char *a = argc > 2 ? argv[2] : "";
    if(!strcmp(a, "off")) {
        keyed = false;
        memset(key, 0, sizeof(key));
        nv_put("pad_key", NULL, 0);
        pad_say("PD pair %02x off", id);
        return;
    }
    if(!keyed || !strcmp(a, "new")) {
        esp_fill_random(key, sizeof(key));
        keyed = true;
        nv_put("pad_key", key, sizeof(key));
    }
    char hex[33];
    for(int i = 0; i < 16; i++) snprintf(hex + 2 * i, 3, "%02x", key[i]);
    pad_say("PD pair %02x %s ctr=%lu", id, hex, (unsigned long)ctr);
}

void padrf_init(void)
{
    uint8_t mac[6];
    esp_read_mac(mac, ESP_MAC_BT);
    id = mac[5];
    int32_t cfg[3];
    if(nv_get("pad_rf", cfg, sizeof(cfg)) && cfg[0] >= 150000000 && cfg[0] <= 960000000 &&
       cfg[1] >= LR2021_IQ_TX_MIN_POWER && cfg[1] <= LR2021_IQ_TX_MAX_POWER) {
        RF.hz = (uint32_t)cfg[0]; RF.power = cfg[1]; RF.invert = cfg[2] != 0;
    }
    keyed = nv_get("pad_key", key, sizeof(key));
    if(!nv_get("pad_ctr", &ctr_saved, sizeof(ctr_saved))) ctr_saved = 0;
    ctr = ctr_saved;     /* never below anything that may have gone out before */
    mx = xSemaphoreCreateMutex();
    xTaskCreatePinnedToCore(task, "padrf", 4096, NULL, 4, NULL, 0);
}
