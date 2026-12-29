/* FM broadcast extras: options and published snapshots. See fm_bcast.h. */
#include "fm_bcast.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "esp_attr.h"
#include "air_scan.h"
#include "settings.h"

static uint32_t s_opts;
static int s_us;
static bool s_prefer_lr;

void fm_wfm_prefer_lr(bool on)
{
    __atomic_store_n(&s_prefer_lr, on, __ATOMIC_RELEASE);
}

bool fm_wfm_lr_preferred(void)
{
    return __atomic_load_n(&s_prefer_lr, __ATOMIC_ACQUIRE);
}

void fm_wfm_set_us(int us)
{
    __atomic_store_n(&s_us, us == 50 || us == 75 ? us : 0, __ATOMIC_RELEASE);
}

int fm_wfm_us(void)
{
    int us = __atomic_load_n(&s_us, __ATOMIC_ACQUIRE);
    return us ? us : fm_bcast_opt(FM_BC_DE50) ? 50 : 75;
}

uint32_t fm_bcast_options(void) { return __atomic_load_n(&s_opts, __ATOMIC_ACQUIRE); }
bool fm_bcast_opt(uint32_t bit) { return (fm_bcast_options() & bit) != 0; }

void fm_bcast_set_opt(uint32_t bit, bool on)
{
    if (bit == FM_BC_DE50) fm_wfm_set_us(0);
    uint32_t v = fm_bcast_options();
    v = on ? (v | bit) : (v & ~bit);
    __atomic_store_n(&s_opts, v, __ATOMIC_RELEASE);
    settings_set_fm_bcast(v);
}

int fm_bcast_wx_audio(void)
{
    const int v = (int)((fm_bcast_options() & FM_BC_WX_MASK) >> FM_BC_WX_SHIFT);
    return v > 2 ? 0 : v;
}

void fm_bcast_set_wx_audio(int mode)
{
    if (mode < 0 || mode > 2) mode = 0;
    const uint32_t v = (fm_bcast_options() & ~FM_BC_WX_MASK) | ((uint32_t)mode << FM_BC_WX_SHIFT);
    __atomic_store_n(&s_opts, v, __ATOMIC_RELEASE);
    settings_set_fm_bcast(v);
}

/* The weather card is small and changes rarely: a plain copy under the
   same kind of sequence lock. */
static fm_wx_status_t s_wx;
static uint32_t s_wx_lock;

void fm_wx_publish(const fm_wx_status_t *s)
{
    __atomic_add_fetch(&s_wx_lock, 1, __ATOMIC_ACQ_REL);
    const uint32_t pubs = s_wx.pubs + 1;
    memcpy(&s_wx, s, sizeof(s_wx));
    s_wx.pubs = pubs;
    __atomic_add_fetch(&s_wx_lock, 1, __ATOMIC_ACQ_REL);
}

void fm_wx_status(fm_wx_status_t *out)
{
    for (int tries = 0; tries < 16; ++tries) {
        const uint32_t a = __atomic_load_n(&s_wx_lock, __ATOMIC_ACQUIRE);
        if (a & 1) continue;
        memcpy(out, &s_wx, sizeof(*out));
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        if (__atomic_load_n(&s_wx_lock, __ATOMIC_ACQUIRE) == a) return;
    }
    memcpy(out, &s_wx, sizeof(*out));
}

void fm_bcast_load(void)
{
    __atomic_store_n(&s_opts, settings_get_fm_bcast(0), __ATOMIC_RELEASE);
}

/* One writer (the receive task), any number of readers: a sequence lock.
   Odd while a publish is under way; a reader that saw it move copies again. */
static EXT_RAM_BSS_ATTR fm_wfm_status_t s_wfm;
static uint32_t s_wfm_lock;
static uint32_t s_wfm_seq;

static EXT_RAM_BSS_ATTR uint8_t s_hl[FM_WFM_HIST], s_hr[FM_WFM_HIST], s_hq[FM_WFM_HIST];
static EXT_RAM_BSS_ATTR bool s_hm[FM_WFM_HIST];
static int s_hn, s_hpos;
static uint32_t s_good_seen, s_bad_seen;

uint8_t fm_wfm_level_byte(float level)
{
    float v = level <= 1e-4f ? 0.0f : 1.0f + 0.5f * log10f(level);
    if (v < 0.0f) v = 0.0f;
    if (v > 1.0f) v = 1.0f;
    return (uint8_t)(v * 255.0f + 0.5f);
}

static void history_push(const fm_wfm_status_t *s)
{
    if (!s->running) { s_hn = 0; s_good_seen = s_bad_seen = 0; return; }
    const uint32_t good = s->rds.blocks_ok + s->rds.blocks_fixed, bad = s->rds.blocks_bad;
    if (good < s_good_seen || bad < s_bad_seen) s_good_seen = s_bad_seen = 0;
    const uint32_t dg = good - s_good_seen, db = bad - s_bad_seen;
    s_good_seen = good;
    s_bad_seen = bad;
    s_hl[s_hpos] = fm_wfm_level_byte(s->lvl_l);
    s_hr[s_hpos] = fm_wfm_level_byte(s->lvl_r);
    s_hq[s_hpos] = !(dg || db) ? 0 : db == 0 ? 1 : dg > db ? 2 : 3;
    s_hm[s_hpos] = !s->stereo;
    s_hpos = (s_hpos + 1) % FM_WFM_HIST;
    if (s_hn < FM_WFM_HIST) s_hn++;
}

int fm_wfm_history(uint8_t *l, uint8_t *r, uint8_t *q, bool *mono, int max)
{
    const int n = s_hn < max ? s_hn : max;
    for (int i = 0; i < n; ++i) {
        const int at = (s_hpos - n + i + 2 * FM_WFM_HIST) % FM_WFM_HIST;
        l[i] = s_hl[at]; r[i] = s_hr[at]; q[i] = s_hq[at]; mono[i] = s_hm[at];
    }
    return n;
}

void fm_wfm_publish(const fm_wfm_status_t *s)
{
    history_push(s);
    __atomic_add_fetch(&s_wfm_lock, 1, __ATOMIC_ACQ_REL);
    if (s_wfm.rds.seq != s->rds.seq || s_wfm.stereo != s->stereo ||
        s_wfm.running != s->running)
        __atomic_add_fetch(&s_wfm_seq, 1, __ATOMIC_RELAXED);
    const uint32_t pubs = s_wfm.pubs + 1;
    memcpy(&s_wfm, s, sizeof(s_wfm));
    s_wfm.pubs = pubs;
    __atomic_add_fetch(&s_wfm_lock, 1, __ATOMIC_ACQ_REL);
}

void fm_wfm_status(fm_wfm_status_t *out)
{
    for (int tries = 0; tries < 16; ++tries) {
        const uint32_t a = __atomic_load_n(&s_wfm_lock, __ATOMIC_ACQUIRE);
        if (a & 1) continue;
        memcpy(out, &s_wfm, sizeof(*out));
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        if (__atomic_load_n(&s_wfm_lock, __ATOMIC_ACQUIRE) == a) return;
    }
    memcpy(out, &s_wfm, sizeof(*out));
}

uint32_t fm_wfm_seq(void) { return __atomic_load_n(&s_wfm_seq, __ATOMIC_RELAXED); }

/* ---- AIR ----------------------------------------------------------------- */

static EXT_RAM_BSS_ATTR fm_air_status_t s_air;
static EXT_RAM_BSS_ATTR uint8_t s_air_levels[AIR_MAX_CH];
static int s_air_nlevels;
static uint32_t s_air_lock;

/* Row 0 is the scanner itself; the others are channels that talked, the one
   quiet longest giving way. Milliseconds in each slot. */
static EXT_RAM_BSS_ATTR uint16_t s_talk[AIR_HITS + 1][FM_AIR_SLOTS];
static EXT_RAM_BSS_ATTR int64_t s_talk_last[AIR_HITS + 1];
static EXT_RAM_BSS_ATTR int16_t s_talk_ch[AIR_HITS + 1];
static EXT_RAM_BSS_ATTR uint8_t s_trace[FM_AIR_TRACE];
static uint32_t s_trace_n;
static int64_t s_talk_slot, s_talk_us, s_trace_us;
static int s_talk_preset;

static void talk_log(const fm_air_status_t *s, const uint8_t *levels, int n)
{
    if (!s->preset) return;
    const int64_t slot = s->now_us / FM_AIR_SLOT_US;
    if (s->preset != s_talk_preset || slot < s_talk_slot || slot - s_talk_slot >= FM_AIR_SLOTS) {
        memset(s_talk, 0, sizeof(s_talk));
        memset(s_trace, 0, sizeof(s_trace));
        for (int i = 0; i <= AIR_HITS; ++i) { s_talk_ch[i] = -1; s_talk_last[i] = 0; }
        s_talk_preset = s->preset; s_talk_slot = slot; s_talk_us = s->now_us;
    }
    while (s_talk_slot < slot) {
        ++s_talk_slot;
        for (int i = 0; i <= AIR_HITS; ++i) s_talk[i][s_talk_slot % FM_AIR_SLOTS] = 0;
    }
    int64_t ms = (s->now_us - s_talk_us) / 1000;
    if (ms < 0 || ms > 1000) ms = 1000;      /* stopped for a while: that is a gap */
    s_talk_us = s->now_us;
    s_talk[0][slot % FM_AIR_SLOTS] += (uint16_t)ms;
    const bool on = s->phase == AIR_PH_LISTEN && s->listen_ch >= 0;
    if (s->now_us - s_trace_us >= 100000 || s->now_us < s_trace_us) {
        s_trace_us = s->now_us;
        s_trace[s_trace_n % FM_AIR_TRACE] = on && levels && s->listen_ch < n ? levels[s->listen_ch] : 0;
        __atomic_store_n(&s_trace_n, s_trace_n + 1, __ATOMIC_RELEASE);
    }
    if (!on || !s->carrier) return;
    int row = 1;
    for (int i = 1; i <= AIR_HITS; ++i) {
        if (s_talk_ch[i] == s->listen_ch) { row = i; break; }
        if (s_talk_last[i] < s_talk_last[row]) row = i;
    }
    if (s_talk_ch[row] != s->listen_ch) {
        memset(s_talk[row], 0, sizeof(s_talk[row]));
        s_talk_ch[row] = (int16_t)s->listen_ch;
    }
    s_talk[row][slot % FM_AIR_SLOTS] += (uint16_t)ms;
    s_talk_last[row] = s->now_us;
}

void fm_air_talk(int ch, uint8_t out[FM_AIR_SLOTS])
{
    int row = 0;
    for (int i = 1; i <= AIR_HITS; ++i) if (s_talk_ch[i] == ch && s_talk_last[i]) row = i;
    for (int k = 0; k < FM_AIR_SLOTS; ++k) {
        const int at = (int)((s_talk_slot + 1 + k) % FM_AIR_SLOTS);
        const int talk = row ? s_talk[row][at] : 0;
        const int v = talk * FM_AIR_FULL / 5000;
        out[k] = (uint8_t)(talk ? (v < 2 ? 2 : v > FM_AIR_FULL ? FM_AIR_FULL : v) : s_talk[0][at] ? 1 : 0);
    }
}

void fm_air_trace(uint8_t out[FM_AIR_TRACE])
{
    const uint32_t n = __atomic_load_n(&s_trace_n, __ATOMIC_ACQUIRE);
    for (uint32_t k = 0; k < FM_AIR_TRACE; ++k) out[k] = s_trace[(n + k) % FM_AIR_TRACE];
}

void fm_air_publish(const fm_air_status_t *s, const uint8_t *levels, int n)
{
    talk_log(s, levels, n);
    __atomic_add_fetch(&s_air_lock, 1, __ATOMIC_ACQ_REL);
    const uint32_t pubs = s_air.pubs + 1;
    memcpy(&s_air, s, sizeof(s_air));
    s_air.pubs = pubs;
    __atomic_add_fetch(&s_air_lock, 1, __ATOMIC_ACQ_REL);
    /* The band picture tolerates a torn read: it is one byte a channel. */
    if (n > AIR_MAX_CH) n = AIR_MAX_CH;
    if (levels && n > 0) memcpy(s_air_levels, levels, (size_t)n);
    s_air_nlevels = n > 0 ? n : 0;
}

void fm_air_status(fm_air_status_t *out)
{
    for (int tries = 0; tries < 16; ++tries) {
        const uint32_t a = __atomic_load_n(&s_air_lock, __ATOMIC_ACQUIRE);
        if (a & 1) continue;
        memcpy(out, &s_air, sizeof(*out));
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        if (__atomic_load_n(&s_air_lock, __ATOMIC_ACQUIRE) == a) return;
    }
    memcpy(out, &s_air, sizeof(*out));
}

int fm_air_levels(uint8_t *out, int max)
{
    const int n = s_air_nlevels < max ? s_air_nlevels : max;
    memcpy(out, s_air_levels, (size_t)n);
    return n;
}

/* Four requests in flight, one writer (UI) and one reader (receive task). */
static uint32_t s_req[4];
static uint32_t s_req_head, s_req_tail;

void fm_air_request(int req, int arg)
{
    const uint32_t h = __atomic_load_n(&s_req_head, __ATOMIC_RELAXED);
    if (h - __atomic_load_n(&s_req_tail, __ATOMIC_ACQUIRE) >= 4) return;
    s_req[h & 3] = ((uint32_t)req << 24) | ((uint32_t)arg & 0xFFFFFFu);
    __atomic_store_n(&s_req_head, h + 1, __ATOMIC_RELEASE);
}

bool fm_air_take(int *req, int *arg)
{
    const uint32_t t = __atomic_load_n(&s_req_tail, __ATOMIC_RELAXED);
    if (t == __atomic_load_n(&s_req_head, __ATOMIC_ACQUIRE)) return false;
    const uint32_t v = s_req[t & 3];
    __atomic_store_n(&s_req_tail, t + 1, __ATOMIC_RELEASE);
    *req = (int)(v >> 24);
    *arg = (int)(v & 0xFFFFFFu);
    return true;
}

/* ---- SSTV ---------------------------------------------------------------- */

static EXT_RAM_BSS_ATTR fm_sstv_status_t s_sstv;
static uint32_t s_sstv_lock;
static const uint16_t *s_sstv_pix;
static int s_sstv_w, s_sstv_h;

void fm_sstv_publish(const fm_sstv_status_t *s)
{
    __atomic_add_fetch(&s_sstv_lock, 1, __ATOMIC_ACQ_REL);
    const uint32_t pubs = s_sstv.pubs + 1;
    memcpy(&s_sstv, s, sizeof(s_sstv));
    s_sstv.pubs = pubs;
    __atomic_add_fetch(&s_sstv_lock, 1, __ATOMIC_ACQ_REL);
}

void fm_sstv_status(fm_sstv_status_t *out)
{
    for (int tries = 0; tries < 16; ++tries) {
        const uint32_t a = __atomic_load_n(&s_sstv_lock, __ATOMIC_ACQUIRE);
        if (a & 1) continue;
        memcpy(out, &s_sstv, sizeof(*out));
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        if (__atomic_load_n(&s_sstv_lock, __ATOMIC_ACQUIRE) == a) return;
    }
    memcpy(out, &s_sstv, sizeof(*out));
}

void fm_sstv_set_image(const uint16_t *pix, int w, int h)
{
    __atomic_store_n(&s_sstv_pix, NULL, __ATOMIC_RELEASE);
    s_sstv_w = w;
    s_sstv_h = h;
    __atomic_store_n(&s_sstv_pix, pix, __ATOMIC_RELEASE);
}

const uint16_t *fm_sstv_image(int *w, int *h)
{
    const uint16_t *p = __atomic_load_n(&s_sstv_pix, __ATOMIC_ACQUIRE);
    *w = s_sstv_w;
    *h = s_sstv_h;
    return p;
}

bool fm_ct_trust(fm_ct_trust_t *t, int64_t ct_unix, int64_t uptime_us)
{
    if (ct_unix == t->last_ct) return t->agree > 0;
    const int64_t gap = uptime_us - t->last_uptime_us;
    /* The next minute's group, about a minute of uptime later. */
    if (t->last_uptime_us && ct_unix == t->last_ct + 60 &&
        llabs(gap - 60000000LL) < 3000000LL) t->agree++;
    else t->agree = 0;
    t->last_ct = ct_unix;
    t->last_uptime_us = uptime_us;
    return t->agree > 0;
}

/* The receiver owns the dial, the checked-block consumer owns the
   integrator. A channel number travels with each measurement so that a
   stale block can never supply a result for the next tune. */
#include <stdatomic.h>
static atomic_int request, channel, measured;
static atomic_uint generation;
static atomic_uchar quality[FM_BAND_COUNT];
static atomic_uint elapsed;
static atomic_int checked;
static atomic_bool failed;

void fm_band_request(bool start) { atomic_store(&request, start ? 1 : -1); }
bool fm_band_busy(void) { return atomic_load(&channel) != 0; }

void fm_band_snapshot(fm_band_t *out)
{
    out->running = fm_band_busy();
    out->failed = atomic_load(&failed);
    out->elapsed_ms = atomic_load(&elapsed);
    out->checked = atomic_load(&checked);
    for (int i = 0; i < FM_BAND_COUNT; ++i) out->quality[i] = atomic_load(&quality[i]);
}

void fm_band_measure(uint32_t hz, const int16_t *disc, int n, float noise, bool lr)
{
    static unsigned epoch;
    static int last, seen;
    static float hiss, sum, power, adjacent, prev;
    static float p1, p2;
    int ch = atomic_load(&channel);
    if (!ch || hz != FM_BAND_HZ(ch - 1)) { last = 0; return; }
    unsigned scan = atomic_load(&generation);
    if (ch != last || epoch != scan) {
        epoch = scan;
        last = ch;
        seen = 0;
        hiss = sum = power = adjacent = prev = 0;
        p1 = p2 = 0;
    }
    /* Discard at least one USB block after the retune. Integrate the
       following 64 ms. Reject unmodulated LO leakage and the same strong
       carrier visible again 100 kHz away. */
    if (seen < 8192) {
        int skip = n < 8192 - seen ? n : 8192 - seen;
        seen += skip;
        if (n == skip) return;
        disc += skip;
        n -= skip;
    }
    if (seen >= 24576) return;
    if (n > 24576 - seen) n = 24576 - seen;
    /* A weak station may have a usable pilot even when noise masks the
       correlation. One Goertzel bin at 19 kHz, before resampling.
       Coefficient = 2 cos(2 pi 19000 / sample rate). */
    const float coeff = lr ? 1.7762729f : 1.7864486f;
    for (int i = 0; i < n; ++i) {
        float next = disc[i] + coeff * p1 - p2;
        p2 = p1;
        p1 = next;
    }
    /* Limiting or quantisation can give pure noise a quiet envelope.
       Broadcast modulation is correlated across neighbouring samples,
       unlike random phase or the jitter of a steady oscillator. */
    for (int i = (3 - (seen & 3)); i < n; i += 4) {
        float x = disc[i];
        sum += x;
        power += x*x;
        adjacent += x * (i ? disc[i-1] : prev);
    }
    if (n) prev = disc[n-1];
    seen += n;
    hiss += noise * n;
    if (seen == 24576) {
        const float mean = sum / 4096, variance = power / 4096 - mean * mean;
        const float covariance = adjacent / 4096 - mean * mean;
        const float quiet = hiss / 16384;
        /* Squared peak deviation in discriminator units. Require at
           least about 2.5 kHz and 20 times the mean white-noise bin
           power. The pilot lamp still requires the tracking PLL. */
        float pilot2 = (p1*p1 + p2*p2 - coeff*p1*p2) / (8192.0f * 8192.0f);
        bool pilot = pilot2 > 320*320 && pilot2 > variance * (80.0f/16384);
        bool carrier = quiet < 0.45f && covariance > 0.10f * variance;
        int q = 0;
        if (fabsf(mean) < 5200 && variance > 10000 && (carrier || pilot)) {
            q = (int)(100 - 100 * quiet);
            if (q < 1) q = 1; /* zero is reserved for an empty channel */
        }
        atomic_store(&measured, (ch << 8) | q);
    }
}

uint32_t fm_band_poll(uint32_t dial, uint32_t ms, bool allowed)
{
    static uint32_t origin, start, hop;
    int cmd = atomic_exchange(&request, 0);
    int ch = atomic_load(&channel);
    if (!ch && (cmd != 1 || !allowed)) return 0;
    if (!ch) {
        origin = dial;
        start = hop = ms;
        atomic_store(&elapsed, 0);
        atomic_store(&checked, 0);
        atomic_store(&failed, false);
        for (int i = 0; i < FM_BAND_COUNT; ++i) atomic_store(&quality[i], 0);
        atomic_fetch_add(&generation, 1);
        atomic_store(&measured, 0);
        atomic_store(&channel, 1);
        return FM_BAND_HZ(0);
    }
    atomic_store(&elapsed, ms - start);
    if (dial != FM_BAND_HZ(ch - 1) || !allowed || cmd < 0) {
        atomic_store(&channel, 0);
        return dial == FM_BAND_HZ(ch - 1) ? origin : 0;
    }
    int result = atomic_load(&measured);
    if ((result >> 8) != ch) {
        if (ms - hop < 1500) return 0;
        atomic_store(&failed, true);
    } else {
        atomic_store(&quality[ch - 1], (uint8_t)result);
        atomic_store(&checked, ch);
        if (ch < FM_BAND_COUNT) {
            hop = ms;
            atomic_store(&channel, ch + 1);
            return FM_BAND_HZ(ch);
        }
    }
    atomic_store(&channel, 0);
    return origin;
}
