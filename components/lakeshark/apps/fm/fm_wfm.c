/* WFM stereo + RDS glue for the FM receive task. See fm_wfm.h. */
#include "fm_wfm.h"

#include <stdio.h>
#include <string.h>
#include <sys/time.h>

#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "fm_bcast.h"
#include "ls_time.h"
#include "wfm_mpx.h"

static const char *TAG = "fm_wfm";

static wfm_mpx_t *s_mpx;          /* PSRAM, made on first use              */
static EXT_RAM_BSS_ATTR int16_t s_disc[FM_DSP_CHUNK / 2];
static EXT_RAM_BSS_ATTR fm_wfm_status_t s_pub;
static fm_ct_trust_t s_ct;
static uint32_t s_ct_seen;
static unsigned s_since_pub;
static EXT_RAM_BSS_ATTR uint8_t s_u8[1024 + 15] __attribute__((aligned(16)));

enum { CAPTURE_IDLE, CAPTURE_ARMED, CAPTURE_ACTIVE, CAPTURE_READY, CAPTURE_READING };
static int s_capture_state;
static unsigned s_capture_bits;
static EXT_RAM_BSS_ATTR uint8_t s_capture[FM_RDS_CAPTURE_BYTES];

static bool capture_move(int from, int to)
{
    return __atomic_compare_exchange_n(&s_capture_state, &from, to, false,
                                       __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
}

bool fm_wfm_capture_arm(void)
{
    return capture_move(CAPTURE_IDLE, CAPTURE_ARMED) ||
           capture_move(CAPTURE_READY, CAPTURE_ARMED);
}

bool fm_wfm_capture_read(uint8_t bits[FM_RDS_CAPTURE_BYTES])
{
    if (!capture_move(CAPTURE_READY, CAPTURE_READING)) return false;
    memcpy(bits, s_capture, sizeof(s_capture));
    __atomic_store_n(&s_capture_state, CAPTURE_IDLE, __ATOMIC_RELEASE);
    return true;
}

static void capture_bit(void *user, int bit)
{
    wfm_mpx_t *mpx = user;
    const unsigned i = s_capture_bits++;
    uint8_t *byte = &s_capture[i / 8];
    *byte = (uint8_t)((i % 8 == 0 ? 0u : (unsigned)*byte << 1) | (unsigned)bit);
    if (s_capture_bits == sizeof(s_capture) * 8) {
        mpx->on_rds_bit = NULL;
        __atomic_store_n(&s_capture_state, CAPTURE_READY, __ATOMIC_RELEASE);
    }
}

static void capture_cancel(void)
{
    if (s_mpx) s_mpx->on_rds_bit = NULL;
    capture_move(CAPTURE_ACTIVE, CAPTURE_IDLE);
    capture_move(CAPTURE_ARMED, CAPTURE_IDLE);
    capture_move(CAPTURE_READY, CAPTURE_IDLE);
}

/* Convert signed LR pairs to offset binary. PIE does eight pairs per
   iteration. A short or unaligned DMA tail uses the same XOR in C. */
static void offset_binary(uint8_t *dst, const uint8_t *src, int n)
{
#if defined(CONFIG_IDF_TARGET_ESP32P4) && defined(__riscv)
    static const uint32_t sign[4] __attribute__((aligned(16))) = {
        0x80808080u, 0x80808080u, 0x80808080u, 0x80808080u
    };
    while (((uintptr_t)src & 15) && n) {
        *dst++ = *src++ ^ 128u;
        --n;
    }
    if (n >= 16) {
        const uint32_t *mask = sign;
        int chunks = n >> 4;
        __asm__ volatile (
            "esp.vld.128.ip q0,%2,16\n"
            "1: esp.vld.128.ip q1,%1,16\n"
            "esp.xorq q1,q1,q0\n"
            "esp.vst.128.ip q1,%0,16\n"
            "addi %3,%3,-1\n"
            "bnez %3,1b\n"
            : "+&r"(dst), "+&r"(src), "+&r"(mask), "+&r"(chunks) :: "memory");
        n &= 15;
    }
#endif
    for (int i = 0; i < n; ++i) dst[i] = src[i] ^ 128u;
}

static bool ensure(void)
{
    if (s_mpx) return true;
    s_mpx = heap_caps_calloc(1, sizeof(*s_mpx), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_mpx) { ESP_LOGE(TAG, "no PSRAM for the multiplex decoder"); return false; }
    wfm_mpx_init(s_mpx);
    return true;
}

void fm_wfm_reset(void)
{
    fm_band_measure(0, NULL, 0, 0, false); /* never span a gap or a retune */
    if (!ensure()) return;
    wfm_mpx_reset(s_mpx);
    memset(&s_ct, 0, sizeof(s_ct));
    s_ct_seen = 0;
    s_since_pub = 0;
    fm_wfm_idle();
}

void fm_wfm_idle(void)
{
    capture_cancel();
    memset(&s_pub, 0, sizeof(s_pub));
    fm_wfm_publish(&s_pub);
}

/* RDS clock time sets the wall clock only when nothing else has (no SNTP,
   no RTC, no GPS) and two CT groups in a row agree. CT is sent on the
   minute, so the time it carries is the time it arrives. */
static void offer_clock(const rds_info_t *rds)
{
    if (!rds->ct_valid || rds->ct_seq == s_ct_seen) return;
    s_ct_seen = rds->ct_seq;
    const bool trusted = fm_ct_trust(&s_ct, rds->ct_unix, esp_timer_get_time());
    if (!trusted || ls_time_is_synced() || fm_bcast_opt(FM_BC_CLOCK_OFF)) return;
#ifdef ESP_PLATFORM
    struct timeval tv = { .tv_sec = (time_t)rds->ct_unix, .tv_usec = 0 };
    settimeofday(&tv, NULL);
    ls_time_note_set();
    ESP_LOGI(TAG, "wall clock set from RDS CT (PI %04X)", rds->pi);
#endif
}

int fm_wfm_block(fm_dsp_t *dsp, bool lr, uint32_t hz, const uint8_t *iq, int iq_len,
                 int16_t *pcm, int max)
{
    if (lr) {
        if (iq_len > 1024) return 0;
        uint8_t *aligned_tail = s_u8 + ((uintptr_t)iq & 15);
        offset_binary(aligned_tail, iq, iq_len);
        iq = aligned_tail;
    }
    if (!ensure()) return lr ? 0 : fm_demod_wide(dsp, iq, iq_len, pcm, max);
    wfm_mpx_set_rds(s_mpx, !fm_bcast_opt(FM_BC_RDS_OFF));
    wfm_mpx_set_mono(s_mpx, lr || fm_bcast_opt(FM_BC_MONO));
    wfm_mpx_deemphasis(s_mpx, fm_wfm_us() == 50);
    /* A hop needs just the discriminator and envelope. Decode the
       multiplex again on return to the operator's station. */
    const bool search = fm_band_busy();
    if (search && s_pub.running) fm_wfm_reset();
    if (search || !s_mpx->rds_on) capture_cancel();
    else if (capture_move(CAPTURE_ARMED, CAPTURE_ACTIVE)) {
        s_capture_bits = 0;
        s_mpx->rds_bit_user = s_mpx;
        s_mpx->on_rds_bit = capture_bit;
    }
    int out = 0, chunks = 0;
    float noise = 0.0f;
    for (int off = 0; off < iq_len; off += FM_DSP_CHUNK) {
        const int n = iq_len - off < FM_DSP_CHUNK ? iq_len - off : FM_DSP_CHUNK;
        const int nd = fm_demod_disc(dsp, iq + off, n, s_disc, FM_DSP_CHUNK / 2);
        noise += dsp->demod_noise;
        chunks++;
        if (search) {
            fm_band_measure(hz, s_disc, nd, dsp->demod_noise, lr);
            continue;
        }
        out += lr ? wfm_mpx_250(s_mpx, s_disc, nd, pcm + out, NULL, max - out)
                  : wfm_mpx_process(s_mpx, s_disc, nd, pcm + out, NULL, max - out);
    }
    /* The noise reading over the whole block, not its last chunk. */
    if (chunks > 1) dsp->demod_noise = noise / (float)chunks;
    if (search) return 0;
    offer_clock(&s_mpx->rds.info);
    s_since_pub += out;
    /* The card when it changes; the meters about eight times a second. */
    if (s_mpx->rds.info.seq != s_pub.rds.seq || s_mpx->stereo != s_pub.stereo ||
        !s_pub.running || s_since_pub >= WFM_MPX_OUT / 8) {
        s_since_pub = 0;
        s_pub.hz = hz;
        s_pub.running = true;
        s_pub.pilot = s_mpx->pilot;
        s_pub.stereo = s_mpx->stereo;
        s_pub.pilot_level = s_mpx->pilot_level;
        s_pub.lvl_l = s_mpx->lvl_l;
        s_pub.lvl_r = s_mpx->lvl_r;
        s_pub.rds_level = s_mpx->rds_level;
        s_pub.rds_hz = wfm_mpx_rds_hz(s_mpx);
        s_pub.rds = s_mpx->rds.info;
        fm_wfm_publish(&s_pub);
    }
    return out;
}

const char *fm_wfm_summary(char *out, int n)
{
    if (!s_mpx) { snprintf(out, (size_t)n, "-"); return out; }
    const rds_info_t *r = &s_mpx->rds.info;
    snprintf(out, (size_t)n, "%s pilot=%d%% rds=%s pi=%04X ps=[%s] grp=%lu ok=%lu fix=%lu bad=%lu",
             s_mpx->stereo ? "STEREO" : "mono", (int)(s_mpx->pilot_level * 100.0f + 0.5f),
             r->synced ? "sync" : "hunt", r->pi, r->ps, (unsigned long)r->groups,
             (unsigned long)r->blocks_ok, (unsigned long)r->blocks_fixed,
             (unsigned long)r->blocks_bad);
    return out;
}
