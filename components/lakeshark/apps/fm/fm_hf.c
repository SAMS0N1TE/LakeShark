#include "fm_hf.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>

static fm_hf_settings_t s_hf = {
    .demod = FM_HF_AM, .narrow = 0, .agc = 1, .nb = 0,
    .rit_hz = 0, .pitch_hz = 700, .step_hz = 0,
};
static volatile uint32_t s_generation;
static const fm_hf_hooks_t *s_hooks;

void fm_hf_install(const fm_hf_hooks_t *hooks) { s_hooks = hooks; }
const fm_hf_settings_t *fm_hf_get(void) { return &s_hf; }
uint32_t fm_hf_generation(void) { return s_generation; }

/* ------------------------------------------------------------- filters -- */

/* Each demod's widths, narrowest first, with the one it starts on and the
   one the v1 word's "narrow" meant. */
#define N_WIDTHS 6
typedef struct {
    uint32_t hz[N_WIDTHS];
    uint8_t  def, narrow;
} width_list_t;

static const width_list_t WIDTHS[FM_HF_DEMOD_COUNT] = {
    [FM_HF_AM]  = { { 3000, 4000, 5000, 6000, 8000, 10000 }, 4, 3 },
    [FM_HF_SAM] = { { 3000, 4000, 5000, 6000, 8000, 10000 }, 4, 3 },
    [FM_HF_USB] = { { 1800, 2100, 2400, 2800, 3000, 3600 },  3, 2 },
    [FM_HF_LSB] = { { 1800, 2100, 2400, 2800, 3000, 3600 },  3, 2 },
    [FM_HF_CW]  = { {  150,  250,  400,  500,  800, 1200 },  3, 1 },
    [FM_HF_DSB] = { { 3000, 4000, 5000, 6000, 8000, 10000 }, 3, 1 },
};
static const uint32_t NFM_WIDTHS[2] = { 12500, 25000 };
#define WFM_WIDTH 200000u

static int width_index_of(const fm_hf_settings_t *s, int demod)
{
    const uint8_t w = s->width[demod];
    if (w >= 1 && w <= N_WIDTHS) return w - 1;
    return s->narrow ? WIDTHS[demod].narrow : WIDTHS[demod].def;
}

/* The fields the v1 word and older callers read follow the current demod. */
static void sync_legacy(void)
{
    const int d = s_hf.demod < FM_HF_DEMOD_COUNT ? s_hf.demod : FM_HF_AM;
    const uint8_t w = s_hf.width[d];
    if (w >= 1 && w <= N_WIDTHS) s_hf.narrow = (uint8_t)(w - 1 < WIDTHS[d].def);
    s_hf.step_hz = fm_rx_step_chosen(fm_rx_of_demod(d));
}

static void changed(void)
{
    sync_legacy();
    ++s_generation;
    if (s_hooks && s_hooks->changed) s_hooks->changed();
}

void fm_hf_set_demod(int demod)
{
    if (demod < 0 || demod >= FM_HF_DEMOD_COUNT) return;
    s_hf.demod = (uint8_t)demod;
    changed();
}

void fm_hf_set_narrow(bool narrow)
{
    const int d = s_hf.demod;
    s_hf.width[d] = (uint8_t)(1 + (narrow ? WIDTHS[d].narrow : WIDTHS[d].def));
    s_hf.narrow = narrow ? 1 : 0;
    changed();
}

void fm_hf_set_cw_lower(bool lower)
{
    if (s_hf.cw_lower == (lower ? 1 : 0)) return;
    s_hf.cw_lower = lower ? 1 : 0;
    changed();
}

int fm_rx_filter_count(int rx)
{
    if (rx == FM_RX_NFM) return 2;
    if (rx == FM_RX_WFM) return 1;
    return fm_rx_demod(rx) >= 0 ? N_WIDTHS : 0;
}

uint32_t fm_rx_filter_at(int rx, int i)
{
    if (i < 0 || i >= fm_rx_filter_count(rx)) return 0;
    if (rx == FM_RX_NFM) return NFM_WIDTHS[i];
    if (rx == FM_RX_WFM) return WFM_WIDTH;
    return WIDTHS[fm_rx_demod(rx)].hz[i];
}

int fm_rx_filter_index(int rx)
{
    if (rx == FM_RX_NFM) return s_hf.nfm_narrow ? 0 : 1;
    const int d = fm_rx_demod(rx);
    return d >= 0 ? width_index_of(&s_hf, d) : 0;
}

uint32_t fm_rx_filter_hz(int rx) { return fm_rx_filter_at(rx, fm_rx_filter_index(rx)); }

void fm_rx_set_filter_index(int rx, int i)
{
    const int n = fm_rx_filter_count(rx);
    if (n <= 1) return;
    if (i < 0) i = 0;
    if (i >= n) i = n - 1;
    if (rx == FM_RX_NFM) {
        const uint8_t narrow = i == 0 ? 1 : 0;
        if (s_hf.nfm_narrow == narrow) return;
        s_hf.nfm_narrow = narrow;
    } else {
        const int d = fm_rx_demod(rx);
        if (s_hf.width[d] == (uint8_t)(1 + i)) return;
        s_hf.width[d] = (uint8_t)(1 + i);
    }
    changed();
}

void fm_rx_filter_move(int rx, int direction)
{
    fm_rx_set_filter_index(rx, fm_rx_filter_index(rx) + (direction < 0 ? -1 : 1));
}

void fm_rx_set_filter_hz(int rx, uint32_t hz)
{
    const int n = fm_rx_filter_count(rx);
    if (!hz || n <= 1) return;
    int best = 0;
    uint32_t best_d = UINT32_MAX;
    for (int i = 0; i < n; ++i) {
        const uint32_t w = fm_rx_filter_at(rx, i);
        const uint32_t d = w > hz ? w - hz : hz - w;
        if (d < best_d) { best = i; best_d = d; }
    }
    fm_rx_set_filter_index(rx, best);
}

/* "10Hz" "2.4k" "6.25k" "12.5k" "1M". */
static void hz_label(uint32_t hz, char *out, size_t n)
{
    if (!out || !n) return;
    if (hz < 1000u) snprintf(out, n, "%luHz", (unsigned long)hz);
    else if (hz % 1000000u == 0) snprintf(out, n, "%luM", (unsigned long)(hz / 1000000u));
    else if (hz % 1000u == 0) snprintf(out, n, "%luk", (unsigned long)(hz / 1000u));
    else if (hz % 100u == 0) snprintf(out, n, "%lu.%luk", (unsigned long)(hz / 1000u),
                                      (unsigned long)(hz % 1000u / 100u));
    else snprintf(out, n, "%lu.%02luk", (unsigned long)(hz / 1000u),
                  (unsigned long)(hz % 1000u / 10u));
}

void fm_rx_filter_label(uint32_t hz, char *out, size_t n)
{
    if (hz >= 150000u) { if (out && n) snprintf(out, n, "WIDE"); return; }
    hz_label(hz, out, n);
}

void fm_rx_step_label(uint32_t hz, char *out, size_t n) { hz_label(hz, out, n); }

void fm_hf_set_agc(int agc)
{
    if (agc < 0 || agc > 2) return;
    s_hf.agc = (uint8_t)agc;
    changed();
}

void fm_hf_set_nb(int nb)
{
    if (nb < 0 || nb > 2) return;
    s_hf.nb = (uint8_t)nb;
    changed();
}

void fm_hf_set_rit(int hz)
{
    hz = (hz >= 0 ? hz + FM_HF_RIT_STEP_HZ / 2 : hz - FM_HF_RIT_STEP_HZ / 2) /
         FM_HF_RIT_STEP_HZ * FM_HF_RIT_STEP_HZ;
    if (hz > FM_HF_RIT_MAX_HZ) hz = FM_HF_RIT_MAX_HZ;
    if (hz < -FM_HF_RIT_MAX_HZ) hz = -FM_HF_RIT_MAX_HZ;
    s_hf.rit_hz = (int16_t)hz;
    changed();
}

void fm_hf_rit_step(int direction)
{
    fm_hf_set_rit(s_hf.rit_hz + (direction < 0 ? -FM_HF_RIT_STEP_HZ : FM_HF_RIT_STEP_HZ));
}

void fm_hf_set_pitch(int hz)
{
    if (hz < FM_HF_PITCH_MIN_HZ || hz > FM_HF_PITCH_MAX_HZ) return;
    s_hf.pitch_hz = (uint16_t)(hz / 10 * 10);
    changed();
}

/* The v1 word's HF raster, and fm_hf_step_next's. */
static const uint32_t STEPS[] = { 10, 50, 100, 500, 1000, 5000, 9000, 10000 };
#define N_STEPS ((int)(sizeof(STEPS) / sizeof(STEPS[0])))

static int step_index(uint32_t hz)
{
    for (int i = 0; i < N_STEPS; ++i) if (STEPS[i] == hz) return i;
    return -1;
}

/* Every mode's steps come from this one table. */
static const uint32_t RX_STEPS[FM_RX_STEPS] = {
    10, 50, 100, 250, 500, 1000, 2500, 5000, 6250, 9000, 10000, 12500,
    25000, 100000, 1000000,
};

static int rx_step_index(uint32_t hz)
{
    for (int i = 0; i < FM_RX_STEPS; ++i) if (RX_STEPS[i] == hz) return i;
    return -1;
}

uint32_t fm_rx_step_table(int i) { return i >= 0 && i < FM_RX_STEPS ? RX_STEPS[i] : 0; }

uint32_t fm_rx_step_chosen(int rx)
{
    if (rx < 0 || rx >= FM_RX_COUNT) return 0;
    const uint8_t v = s_hf.step[rx];
    return v >= 1 && v <= FM_RX_STEPS ? RX_STEPS[v - 1] : 0;
}

uint32_t fm_rx_step_at(int rx, uint32_t hz)
{
    const uint32_t chosen = fm_rx_step_chosen(rx);
    if (chosen) return chosen;
    if (rx == FM_RX_NFM) return 12500;
    if (rx == FM_RX_WFM) return 100000;
    const int b = hz < 30000000u ? fm_hf_band_find(hz) : -1;
    const int bd = b >= 0 ? fm_hf_band(b)->demod : -1;
    const bool am_band = bd == FM_HF_AM || bd == FM_HF_SAM;
    switch (rx) {
    case FM_RX_AM: case FM_RX_SAM:
        if (am_band) return fm_hf_band(b)->step_hz;
        if (b >= 0) return 1000;                 /* AM in a ham band */
        return hz < 30000000u ? 5000 : 25000;
    case FM_RX_CW:
        return 50;
    default:                                     /* USB LSB DSB */
        return b >= 0 && !am_band && fm_hf_band(b)->step_hz < 1000 ?
               fm_hf_band(b)->step_hz : 100;
    }
}

void fm_rx_set_step(int rx, uint32_t hz)
{
    if (rx < 0 || rx >= FM_RX_COUNT) return;
    const int i = hz ? rx_step_index(hz) : -1;
    if (hz && i < 0) return;
    const uint8_t v = (uint8_t)(hz ? i + 1 : 0);
    if (s_hf.step[rx] == v) return;
    s_hf.step[rx] = v;
    changed();
}

void fm_rx_step_move(int rx, uint32_t hz, int direction)
{
    const uint32_t now = fm_rx_step_at(rx, hz);
    int i = 0;
    while (i + 1 < FM_RX_STEPS && RX_STEPS[i] < now) ++i;   /* at or above */
    if (direction < 0) { if (RX_STEPS[i] >= now && i > 0) --i; }
    else if (RX_STEPS[i] <= now && i + 1 < FM_RX_STEPS) ++i;
    fm_rx_set_step(rx, RX_STEPS[i]);
}

void fm_rx_step_cycle(int rx, uint32_t hz)
{
    static const uint32_t NFM_L[] = { 5000, 6250, 10000, 12500, 25000, 100000, 0 };
    static const uint32_t WFM_L[] = { 25000, 100000, 1000000, 0 };
    static const uint32_t AM_L[]  = { 1000, 5000, 9000, 10000, 25000, 0 };
    static const uint32_t SSB_L[] = { 10, 50, 100, 500, 1000, 5000, 0 };
    const uint32_t *l = rx == FM_RX_NFM ? NFM_L : rx == FM_RX_WFM ? WFM_L :
                        rx == FM_RX_AM || rx == FM_RX_SAM ? AM_L : SSB_L;
    const uint32_t now = fm_rx_step_at(rx, hz);
    int i = 0;
    while (l[i] && l[i] <= now) ++i;
    fm_rx_set_step(rx, l[i] ? l[i] : l[0]);
}

void fm_hf_set_step(uint32_t hz)
{
    if (hz != 0 && rx_step_index(hz) < 0) return;
    const int rx = fm_rx_of_demod(s_hf.demod);
    const uint8_t v = (uint8_t)(hz ? rx_step_index(hz) + 1 : 0);
    s_hf.step[rx] = v;
    changed();
}

uint32_t fm_hf_step_next(uint32_t hz)
{
    const int i = step_index(hz);
    return STEPS[i < 0 || i + 1 >= N_STEPS ? 0 : i + 1];
}

uint32_t fm_hf_filter_hz(const fm_hf_settings_t *s)
{
    const int d = s->demod < FM_HF_DEMOD_COUNT ? s->demod : FM_HF_AM;
    return WIDTHS[d].hz[width_index_of(s, d)];
}

static const char *const DEMODS[FM_HF_DEMOD_COUNT] = { "AM", "SAM", "USB", "LSB", "CW", "DSB" };

const char *fm_hf_demod_label(int demod)
{
    return demod >= 0 && demod < FM_HF_DEMOD_COUNT ? DEMODS[demod] : "?";
}

static bool same_word(const char *a, const char *b)
{
    while (*a && *b && tolower((unsigned char)*a) == tolower((unsigned char)*b)) { ++a; ++b; }
    return !*a && !*b;
}

bool fm_hf_demod_parse(const char *text, uint32_t hz, int *demod)
{
    if (!text || !demod) return false;
    for (int i = 0; i < FM_HF_DEMOD_COUNT; ++i)
        if (same_word(text, DEMODS[i])) { *demod = i; return true; }
    if (same_word(text, "ssb")) { *demod = fm_hf_auto_sideband(hz); return true; }
    if (same_word(text, "auto")) { *demod = fm_hf_auto_demod(hz); return true; }
    return false;
}

/* ------------------------------------------------- the receiver's modes -- */

static const char *const RX_LABELS[FM_RX_COUNT] = {
    "NFM", "WFM", "AM", "SAM", "USB", "LSB", "CW", "DSB",
};

const char *fm_rx_label(int rx) { return rx >= 0 && rx < FM_RX_COUNT ? RX_LABELS[rx] : "?"; }

const char *fm_rx_label_now(int rx)
{
    return rx == FM_RX_CW && s_hf.cw_lower ? "CW-L" : fm_rx_label(rx);
}

bool fm_rx_parse(const char *text, uint32_t hz, int *rx, int *cw_lower)
{
    if (!text || !rx) return false;
    static const struct { const char *w; int8_t rx, lower; } WORDS[] = {
        { "nfm", FM_RX_NFM, -1 }, { "fm", FM_RX_NFM, -1 }, { "nbfm", FM_RX_NFM, -1 },
        { "listen", FM_RX_NFM, -1 },
        { "wfm", FM_RX_WFM, -1 }, { "wbfm", FM_RX_WFM, -1 },
        { "am", FM_RX_AM, -1 },
        { "sam", FM_RX_SAM, -1 }, { "am-sync", FM_RX_SAM, -1 }, { "amsync", FM_RX_SAM, -1 },
        { "usb", FM_RX_USB, -1 }, { "lsb", FM_RX_LSB, -1 },
        { "cw", FM_RX_CW, -1 }, { "cwu", FM_RX_CW, 0 }, { "cw-u", FM_RX_CW, 0 },
        { "cwl", FM_RX_CW, 1 }, { "cw-l", FM_RX_CW, 1 }, { "cwr", FM_RX_CW, 1 },
        { "dsb", FM_RX_DSB, -1 },
    };
    for (unsigned i = 0; i < sizeof(WORDS) / sizeof(WORDS[0]); ++i) {
        if (!same_word(text, WORDS[i].w)) continue;
        *rx = WORDS[i].rx;
        if (cw_lower && WORDS[i].lower >= 0) *cw_lower = WORDS[i].lower;
        return true;
    }
    if (same_word(text, "ssb")) { *rx = fm_rx_of_demod(fm_hf_auto_sideband(hz)); return true; }
    if (same_word(text, "auto")) {
        if (hz < 30000000u) *rx = fm_rx_of_demod(fm_hf_auto_demod(hz));
        else if (hz >= 87500000u && hz < 108000000u) *rx = FM_RX_WFM;
        else if (hz >= 108000000u && hz < 137000000u) *rx = FM_RX_AM;
        else *rx = FM_RX_NFM;
        return true;
    }
    return false;
}

const char *fm_hf_agc_label(int agc)
{
    static const char *const L[] = { "FAST", "SLOW", "OFF" };
    return agc >= 0 && agc < 3 ? L[agc] : "?";
}

const char *fm_hf_nb_label(int nb)
{
    static const char *const L[] = { "OFF", "LOW", "HIGH" };
    return nb >= 0 && nb < 3 ? L[nb] : "?";
}

/* v1: [31:28] 1, [27:25] demod, [24] narrow, [23:22] agc, [21:20] nb,
   [19:12] pitch/10, [11:8] step index + 1 (0 follows the band). */
#define HF_PACK_V1 1u

uint32_t fm_hf_pack(const fm_hf_settings_t *s)
{
    const int si = s->step_hz ? step_index(s->step_hz) + 1 : 0;
    return (HF_PACK_V1 << 28) | ((uint32_t)s->demod << 25) |
           ((uint32_t)(s->narrow & 1) << 24) | ((uint32_t)s->agc << 22) |
           ((uint32_t)s->nb << 20) | ((uint32_t)(s->pitch_hz / 10) << 12) |
           ((uint32_t)si << 8);
}

bool fm_hf_unpack(uint32_t w, fm_hf_settings_t *s)
{
    if ((w >> 28) != HF_PACK_V1 || (w & 0xffu)) return false;
    const uint32_t demod = (w >> 25) & 7u, agc = (w >> 22) & 3u, nb = (w >> 20) & 3u;
    const uint32_t pitch = ((w >> 12) & 0xffu) * 10u, si = (w >> 8) & 0xfu;
    if (demod >= FM_HF_DEMOD_COUNT || agc > 2 || nb > 2 || si > (uint32_t)N_STEPS ||
        pitch < FM_HF_PITCH_MIN_HZ || pitch > FM_HF_PITCH_MAX_HZ) return false;
    s->demod = (uint8_t)demod;
    s->narrow = (uint8_t)((w >> 24) & 1u);
    s->agc = (uint8_t)agc;
    s->nb = (uint8_t)nb;
    s->pitch_hz = (uint16_t)pitch;
    s->step_hz = si ? STEPS[si - 1] : 0;
    s->rit_hz = 0;
    /* v1 had one narrow choice and one step for all of HF: they seed each
       demod's own until a v2 word (fm_hf_unpack_rx) says otherwise. */
    for (int d = 0; d < FM_HF_DEMOD_COUNT; ++d) {
        s->width[d] = s->narrow ? (uint8_t)(1 + WIDTHS[d].narrow) : 0;
        s->step[fm_rx_of_demod(d)] = s->step_hz ? (uint8_t)(rx_step_index(s->step_hz) + 1) : 0;
    }
    return true;
}

/* rx v1, low word: [31:28] 1, [27:10] six 3-bit filter choices (demod d at
   10 + 3d; 0 its default, else 1 + index), [9] CW lower, [8] NFM 12.5 kHz,
   [7:0] 0. High word: eight 4-bit step choices (mode r at 4r; 0 automatic,
   else 1 + index into RX_STEPS). */
#define RX_PACK_V1 1u

uint64_t fm_hf_pack_rx(const fm_hf_settings_t *s)
{
    uint32_t lo = RX_PACK_V1 << 28;
    for (int d = 0; d < FM_HF_DEMOD_COUNT; ++d)
        lo |= (uint32_t)(s->width[d] <= N_WIDTHS ? s->width[d] : 0) << (10 + 3 * d);
    lo |= (uint32_t)(s->cw_lower & 1) << 9;
    lo |= (uint32_t)(s->nfm_narrow & 1) << 8;
    uint32_t hi = 0;
    for (int r = 0; r < FM_RX_COUNT; ++r)
        hi |= (uint32_t)(s->step[r] <= FM_RX_STEPS ? s->step[r] : 0) << (4 * r);
    return ((uint64_t)hi << 32) | lo;
}

bool fm_hf_unpack_rx(uint64_t word, fm_hf_settings_t *s)
{
    const uint32_t lo = (uint32_t)word, hi = (uint32_t)(word >> 32);
    if ((lo >> 28) != RX_PACK_V1 || (lo & 0xffu)) return false;
    uint8_t width[FM_HF_DEMOD_COUNT], step[FM_RX_COUNT];
    for (int d = 0; d < FM_HF_DEMOD_COUNT; ++d) {
        width[d] = (uint8_t)((lo >> (10 + 3 * d)) & 7u);
        if (width[d] > N_WIDTHS) return false;
    }
    for (int r = 0; r < FM_RX_COUNT; ++r) {
        step[r] = (uint8_t)((hi >> (4 * r)) & 15u);
        if (step[r] > FM_RX_STEPS) return false;
    }
    memcpy(s->width, width, sizeof(width));
    memcpy(s->step, step, sizeof(step));
    s->cw_lower = (uint8_t)((lo >> 9) & 1u);
    s->nfm_narrow = (uint8_t)((lo >> 8) & 1u);
    return true;
}

void fm_hf_load(const fm_hf_settings_t *s)
{
    s_hf = *s;
    if (s_hf.demod >= FM_HF_DEMOD_COUNT) s_hf.demod = FM_HF_AM;
    /* A caller that only filled the older fields still gets what it set. */
    const int rx = fm_rx_of_demod(s_hf.demod);
    if (!s_hf.step[rx] && s_hf.step_hz && rx_step_index(s_hf.step_hz) >= 0)
        s_hf.step[rx] = (uint8_t)(rx_step_index(s_hf.step_hz) + 1);
    sync_legacy();
    ++s_generation;
}

/* ------------------------------------------------------------ band plan -- */

#define K(x) ((uint32_t)(x) * 1000u)
#define B(n, lo, hi, dial, d, kind, step) \
    { n, K(lo), K(hi), (uint32_t)(dial), FM_HF_##d, FM_HF_KIND_##kind, step }

/* Broadcast bands per the ITU HF broadcast allocations, the amateur bands of
   ITU Region 2 (US band plan voice segments for the dial), CB channels 1-40,
   and the time stations: WWV/WWVH on 2.5 to 20 MHz, CHU on its three. */
static const fm_hf_band_t BANDS[] = {
    B("MW bcast",   530,   1700,  1000000, AM,  BROADCAST, 10000),
    B("160m ham",  1800,   2000,  1900000, LSB, HAM,         100),
    B("120m SW",   2300,   2495,  2400000, AM,  BROADCAST,  5000),
    B("WWV 2.5",   2500,   2500,  2500000, AM,  TIME,       1000),
    B("90m SW",    3200,   3400,  3300000, AM,  BROADCAST,  5000),
    B("CHU 3.33",  3330,   3330,  3330000, AM,  TIME,       1000),
    B("80m ham",   3500,   4000,  3850000, LSB, HAM,         100),
    B("75m SW",    3900,   4000,  3950000, AM,  BROADCAST,  5000),
    B("60m SW",    4750,   5060,  4900000, AM,  BROADCAST,  5000),
    B("WWV 5",     5000,   5000,  5000000, AM,  TIME,       1000),
    B("60m ham",   5330,   5407,  5357000, USB, HAM,         100),
    B("49m SW",    5900,   6200,  6050000, AM,  BROADCAST,  5000),
    B("40m ham",   7000,   7300,  7185000, LSB, HAM,         100),
    B("41m SW",    7200,   7450,  7350000, AM,  BROADCAST,  5000),
    B("CHU 7.85",  7850,   7850,  7850000, AM,  TIME,       1000),
    B("31m SW",    9400,   9900,  9650000, AM,  BROADCAST,  5000),
    B("WWV 10",   10000,  10000, 10000000, AM,  TIME,       1000),
    B("30m ham",  10100,  10150, 10120000, CW,  HAM,          50),
    B("25m SW",   11600,  12100, 11850000, AM,  BROADCAST,  5000),
    B("22m SW",   13570,  13870, 13720000, AM,  BROADCAST,  5000),
    B("20m ham",  14000,  14350, 14230000, USB, HAM,         100),
    B("CHU 14.67",14670,  14670, 14670000, AM,  TIME,       1000),
    B("WWV 15",   15000,  15000, 15000000, AM,  TIME,       1000),
    B("19m SW",   15100,  15800, 15400000, AM,  BROADCAST,  5000),
    B("16m SW",   17480,  17900, 17700000, AM,  BROADCAST,  5000),
    B("17m ham",  18068,  18168, 18130000, USB, HAM,         100),
    B("15m SW",   18900,  19020, 18960000, AM,  BROADCAST,  5000),
    B("WWV 20",   20000,  20000, 20000000, AM,  TIME,       1000),
    B("15m ham",  21000,  21450, 21300000, USB, HAM,         100),
    B("13m SW",   21450,  21850, 21650000, AM,  BROADCAST,  5000),
    B("12m ham",  24890,  24990, 24950000, USB, HAM,         100),
    B("11m SW",   25670,  26100, 25850000, AM,  BROADCAST,  5000),
    B("CB 11m",   26965,  27405, 27185000, AM,  CB,        10000),
    B("10m ham",  28000,  29700, 28400000, USB, HAM,         100),
};
#define N_BANDS ((int)(sizeof(BANDS) / sizeof(BANDS[0])))

int fm_hf_band_count(void) { return N_BANDS; }
const fm_hf_band_t *fm_hf_band(int i) { return i >= 0 && i < N_BANDS ? &BANDS[i] : NULL; }

int fm_hf_band_find(uint32_t hz)
{
    /* A station first (it sits inside broadcast and ham bands), then the
       narrowest band holding hz: where 41m broadcasting overlaps the top of
       40m (7.2-7.3 MHz) that is broadcasting, which is what is heard there. */
    int best = -1;
    uint32_t best_w = UINT32_MAX;
    for (int i = 0; i < N_BANDS; ++i) {
        const fm_hf_band_t *b = &BANDS[i];
        if (b->lo_hz == b->hi_hz) {
            if (hz + 5000u >= b->lo_hz && hz <= b->lo_hz + 5000u) return i;
            continue;
        }
        if (hz >= b->lo_hz && hz <= b->hi_hz && b->hi_hz - b->lo_hz < best_w) {
            best = i;
            best_w = b->hi_hz - b->lo_hz;
        }
    }
    return best;
}

int fm_hf_auto_demod(uint32_t hz)
{
    const int i = fm_hf_band_find(hz);
    return i >= 0 ? BANDS[i].demod : FM_HF_AM;
}

int fm_hf_auto_sideband(uint32_t hz)
{
    if (hz >= 5330000u && hz <= 5407000u) return FM_HF_USB;   /* 60 m: USB by rule */
    return hz < 10000000u ? FM_HF_LSB : FM_HF_USB;
}

uint32_t fm_hf_step_at(uint32_t hz)
{
    return fm_rx_step_at(fm_rx_of_demod(s_hf.demod), hz);
}

void fm_hf_tune(uint32_t hz, int demod)
{
    if (demod < 0 || demod >= FM_HF_DEMOD_COUNT) demod = fm_hf_auto_demod(hz);
    s_hf.demod = (uint8_t)demod;
    s_hf.rit_hz = 0;
    changed();
    if (s_hooks && s_hooks->tune) s_hooks->tune(hz);
}

bool fm_hf_band_apply(int i)
{
    const fm_hf_band_t *b = fm_hf_band(i);
    if (!b) return false;
    /* The band's own step for its mode, until one is chosen again. */
    s_hf.step[fm_rx_of_demod(b->demod)] = 0;
    fm_hf_tune(b->dial_hz, b->demod);
    return true;
}
