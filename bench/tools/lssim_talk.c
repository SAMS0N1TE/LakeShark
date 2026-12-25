/* Voice scenes for the pages that draw ls_talk: LSSIM_TALK=1 with P25, DMR
   or NXDN fills an hour of a made-up town's radio traffic, and DMR and NXDN
   get real bursts through their receivers on top, so what is on the air now
   comes from the decoders. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "dmr.h"
#include "dmr_gen.h"
#include "dmr_watch.h"
#include "esp_timer.h"
#include "ls_talk.h"
#include "nxdn_app.h"
#include "nxdn_gen.h"
#include "nxdn_watch.h"
#include "p25_health.h"
#include "p25_state.h"

static uint32_t s_rnd = 77;
static unsigned rnd(unsigned n) { s_rnd = s_rnd * 1103515245u + 12345u; return (s_rnd >> 16) % n; }

typedef struct { uint32_t tg, hz; uint8_t slot, busy, enc; uint32_t unit[5]; const char *name[5]; } group_t;
static group_t P25_TGS[] = {
    {1041, 851012500, 0, 9, 0, {220158, 220147, 220161, 220102, 0}, {"ENGINE 7", "", "LADDER 3", "DISPATCH", ""}},
    {2104, 851262500, 0, 7, 0, {310442, 310417, 310455, 0, 0}, {""}},
    {2051, 851512500, 0, 5, 1, {1407730, 1407744, 0, 0, 0}, {""}},
    {3301, 851762500, 0, 3, 0, {440021, 440038, 0, 0, 0}, {""}},
    {2110, 852012500, 0, 3, 0, {310460, 310417, 0, 0, 0}, {""}},
    {4005, 852262500, 0, 2, 0, {550012, 550019, 0, 0, 0}, {""}},
};
static const group_t DMR_TGS[] = {
    {2051, 462550000, 1, 8, 0, {1234567, 1234590, 1234612, 0, 0}, {"K. ORTEGA", "BASE", ""}},
    {99, 462550000, 1, 3, 0, {1234567, 1234701, 0, 0, 0}, {"K. ORTEGA", ""}},
    {3100, 462550000, 2, 5, 1, {1235001, 1235007, 0, 0, 0}, {""}},
    {16777215, 462550000, 2, 1, 0, {1234590, 0, 0, 0, 0}, {"BASE"}},
};
static const group_t NXDN_TGS[] = {
    {210, 461275000, 0, 8, 0, {1041, 1055, 1003, 0, 0}, {""}},
    {214, 461275000, 0, 4, 0, {1022, 1003, 0, 0, 0}, {""}},
    {900, 461275000, 0, 2, 1, {1100, 1101, 0, 0, 0}, {""}},
};

static void history(const group_t *g, int n, uint8_t sys, uint32_t end_ms)
{
    /* Each group holds conversations; the log wants them in time order. */
    static ls_talk_t all[LS_TALK_MAX];
    int m = 0;
    for (int i = 0; i < n; i++) {
        uint32_t t = 2000u + rnd(120000);
        while (m < LS_TALK_MAX) {
            const int turns = 2 + (int)rnd(5);
            int u = 0;
            for (int k = 0; k < turns && m < LS_TALK_MAX; k++) {
                const uint32_t ms = 1400u + rnd(8200);
                if (t + ms >= end_ms) break;
                ls_talk_t e = {.start_ms = t, .last_ms = t + ms, .tg = g[i].tg, .unit = g[i].unit[u], .hz = g[i].hz, .sys = sys,
                               .slot = g[i].slot, .flags = (uint8_t)(LS_TALK_HEARD | (g[i].enc ? LS_TALK_ENC : 0)),
                               .quality = (uint8_t)(100 - rnd(rnd(6) ? 6 : 45))};
                if (g[i].name[u]) snprintf(e.name, sizeof(e.name), "%s", g[i].name[u]);
                all[m++] = e;
                t += ms + 700u + rnd(2500);
                int next = (int)rnd(5);
                while (!g[i].unit[next] || next == u) { next = (next + 1) % 5; if (next == u) break; }
                u = next;
            }
            t += (uint32_t)(2600000u / (g[i].busy * 10u)) * (5u + rnd(12));
            if (t >= end_ms) break;
        }
    }
    for (int i = 1; i < m; i++)
        for (int k = i; k > 0 && all[k - 1].start_ms > all[k].start_ms; k--) { const ls_talk_t t = all[k]; all[k] = all[k - 1]; all[k - 1] = t; }
    for (int i = 0; i < m; i++) ls_talk_note(&all[i], 0);
}

/* -------------------------------------------------------------- DMR -- */
static void feed(const uint8_t *bits, unsigned n)
{
    for (unsigned i = 0; i + 1 < n; i += 2) {
        const int hi = (bits[i >> 3] >> (7u - (i & 7u))) & 1, lo = (bits[(i + 1) >> 3] >> (7u - ((i + 1) & 7u))) & 1;
        dmr_watch_symbol(!hi ? (lo ? 3600 : 1200) : (lo ? -3600 : -1200), 0, 2400, -2400);
    }
}
static void dmr_call(unsigned slot, uint32_t tg, uint32_t unit, uint8_t opts, const char *alias, int step, int lose)
{
    static const uint8_t V[6] = {0x75, 0x5F, 0xD7, 0xDF, 0x75, 0xF7}, D[6] = {0xDF, 0xF5, 0x7D, 0x75, 0xDF, 0x5D};
    static const uint8_t CACH[2][3] = {{0x80, 0x02, 0x02}, {0x88, 0x00, 0x20}};
    static const uint8_t LCSS[6] = {0, DMR_LCSS_FIRST, DMR_LCSS_CONT, DMR_LCSS_CONT, DMR_LCSS_LAST, DMR_LCSS_SINGLE};
    dmr_lc_t lc = {.source = unit, .destination = tg, .service_options = opts};
    uint8_t lc9[9], b[33], block[12] = {0};
    uint32_t frag[4];
    if (unit == 0) { lc.flco = 3; lc.source = 1235001; }      /* one radio to another */
    dmr_lc_pack(&lc, lc9);
    dmr_emb_lc_encode(lc9, frag);
    /* The talker's name goes out in turn with the call: a header, then a block. */
    const int part = step > 0 ? (step - 1) / 6 % 3 : 0;
    if (alias && part) {
        uint8_t ta[9] = {(uint8_t)(3 + part), 0};
        const int n = (int)strlen(alias);
        if (part == 1) ta[2] = (uint8_t)(1u << 6 | (unsigned)n << 1);
        for (int i = part == 1 ? 3 : 2, k = part == 1 ? 0 : 6; i < 9 && k < n; i++, k++) ta[i] = (uint8_t)alias[k];
        dmr_emb_lc_encode(ta, frag);
    }
    if (step < 0) dmr_gen_data_burst(b, D, 7, 9, block);
    else if (step == 0) { dmr_gen_lc_signed(lc9, 1, block); dmr_gen_data_burst(b, D, 7, 1, block); }
    else {
        const int k = (step - 1) % 6;
        dmr_gen_voice_burst(b, k ? NULL : V, k ? dmr_emb_encode(7, false, LCSS[k]) : 0, k && k < 5 ? frag[k - 1] : 0, (unsigned)step);
        if (lose && k == 0 && (step / 6) % lose == 0) dmr_gen_data_burst(b, D, 7, 9, block);
    }
    feed(CACH[slot - 1], 24);
    feed(b, 264);
}
static void dmr_step(int n)
{
    /* Slot 1: a talks to b and back; slot 2: one long encrypted over that
       fades in the middle. */
    static int s1, s2;
    for (int i = 0; i < n; i++) {
        const int turn = s1 / 110;
        dmr_call(1, 2051, turn & 1 ? 1234590 : 1234567, 0, turn & 1 ? "YARD 4" : "ROAD CREW 3", s1 % 110 < 95 ? s1 % 110 : -1, 0);
        if (getenv("LSSIM_DMR_PRIVATE")) dmr_call(2, 1234590, 0, 0, NULL, s2 < 340 ? s2 : -1, 0);
        else dmr_call(2, 3100, 1235001, 0x40, NULL, s2 < 340 ? s2 : -1, s2 < 170 ? 0 : s2 < 200 ? 3 : s2 < 240 ? 2 : s2 < 270 ? 4 : 0);
        s1++; s2++;
        ls_shim_time_advance(60000);
        ls_talk_poll(LS_TALK_DMR);
    }
}

/* A site's outbound control channel with nobody talking: aloha most of the
   time, an announcement now and then, a data header for somebody. */
static void control_step(int n)
{
    static const uint8_t D[6] = {0xDF, 0xF5, 0x7D, 0x75, 0xDF, 0x5D}, CACH[2][3] = {{0x80, 0x02, 0x02}, {0x88, 0x00, 0x20}};
    static int at;
    for (int i = 0; i < n; i++, at++) {
        uint8_t block[12] = {0}, b[33];
        const bool data = at % 97 == 40;
        block[0] = data ? 0x02 : (uint8_t)(0x80 | (at % 12 < 9 ? 0x19 : 0x28));
        if (data) { block[4] = 99; block[7] = 41; block[8] = 1; }
        const uint16_t crc = (uint16_t)(dmr_crc_ccitt(block, 10) ^ (data ? DMR_CRC_MASK_DATA_HDR : DMR_CRC_MASK_CSBK));
        block[10] = (uint8_t)(crc >> 8); block[11] = (uint8_t)crc;
        /* A fade of a few seconds shows as a dip in every kind. */
        const bool lost = at % 1500 > 1420;
        dmr_gen_data_burst(b, D, 7, lost ? 9 : data ? 6 : 3, block);
        feed(CACH[at & 1], 24);
        feed(b, 264);
        ls_shim_time_advance(60000);
        ls_talk_poll(LS_TALK_DMR);
    }
}

/* A P25 site with nobody talking, as its receiver publishes it: five minutes
   of control messages, the identity read in the first of them. */
static void quiet_site(void)
{
    extern uint32_t s_tune_freq_hz;
    static p25_health_raw_t raw;
    s_tune_freq_hz = 851112500;
    P25.control_hz = 851112500;
    P25.p25_iden_valid_count = 3;
    raw = (p25_health_raw_t){.net_valid = true, .rfss_valid = true, .wacn = 0xBEE00, .sysid = 0x1A2, .rfss_sysid = 0x1A2,
        .rfss = 2, .site = 14, .control_hz = 851112500, .neighbor_count = 2,
        .neighbors = {{.rfss = 2, .site = 15, .sysid = 0x1A2, .frequency_hz = 851337500}, {.rfss = 2, .site = 9, .sysid = 0x1A2, .frequency_hz = 852062500}}};
    for (int i = 0; i < 1220; i++) {
        if (i % 4 == 0) {
            const int t = i / 4;
            const unsigned site = 3 + rnd(3), units = t % 60 < 14 ? rnd(5) : rnd(8) == 0, data = t % 90 > 80 ? rnd(2) : 0, maker = rnd(3);
            raw.net_generation++; raw.rfss_generation++; raw.neighbor_generation += site - 2;
            raw.msg_site += site; raw.msg_units += units; raw.msg_data += data; raw.tsbk_vendor += maker;
            raw.tsbk_valid += site + units + data + maker + 18 + rnd(6);
            raw.tsbk_invalid += rnd(9) == 0;
            raw.nid_valid += 13;
            p25_health_publish(&raw, (uint32_t)(esp_timer_get_time() / 1000));
        }
        P25.dsd_sync_count += 3 + i % 2;
        ls_talk_poll(LS_TALK_P25);
        ls_shim_time_advance(250000);
    }
}

/* ------------------------------------------------------------- NXDN -- */
static void nxdn_live(void)
{
    static uint8_t dib[192 * 140];
    static float dev[192 * 140];
    static int16_t pcm[1024];
    ls_rng_t rng;
    ls_rng_seed(&rng, 9);
    const int max = (int)sizeof(dib);
    int at = 0;
    at = nxdn_gen_control(dib, at, max, 6, 21, 1, 1187, 14);
    nxdn_gen_call_t c = {.ran = 21, .src = 1041, .dst = 210, .call_type = 1, .voice_frames = 70, .outbound = 1, .preamble = 24};
    at = nxdn_gen_call(dib, at, max, &c, &rng, NULL, NULL, 0);
    if (at < 0) return;
    /* Stop inside the call, so it is on the air when the page is drawn. */
    at = at * 4 / 5;
    nxdn_iq_dev(dib, at, 2400, dev);
    int n = 0;
    float y = 0;
    for (int i = 0; i < at; i++)
        for (int k = 0; k < 20; k++) {
            y += ((dev[i] > 1e8f ? 0 : dev[i]) * 8.0f - y) * 0.35f;
            pcm[n++] = (int16_t)y;
            if (n == 1024) { nxdn_samples(pcm, n); n = 0; ls_shim_time_advance(1024 * 1000000LL / 48000); }
        }
}

void lssim_seed_talk(const char *sys)
{
    extern uint32_t s_tune_freq_hz;
    ls_talk_clear();
    /* LSSIM_P25_TGS sets the clock to 65 minutes after this: the same hour for both. */
    const uint32_t end = (getenv("LSSIM_P25_TGS") ? 65u : 62u) * 60000u;
    if (!strcmp(sys, "saved")) {        /* nobody yet: what the card kept, and a control channel */
        void lssim_seed_saved(void);
        ls_shim_time_set((int64_t)end * 1000);
        lssim_seed_saved();
        quiet_site();
    } else if (!strcmp(sys, "noise")) {        /* a level, and nothing in it */
        ls_shim_time_set((int64_t)end * 1000);
        P25.dsd_sync_count = 0;
        P25.dsd_has_sync = false;
        for (int i = 0; i < 160; i++) { ls_talk_poll(LS_TALK_P25); ls_shim_time_advance(250000); }
    } else if (!strcmp(sys, "dmrsite")) {
        s_tune_freq_hz = 851012500;
        ls_shim_time_set((int64_t)end * 1000);
        dmr_watch_reset();
        control_step(5000);
    } else if (!strcmp(sys, "dmr")) {
        s_tune_freq_hz = 851012500;
        ls_shim_time_set((int64_t)end * 1000);
        history(DMR_TGS, 4, LS_TALK_DMR, end - 9000u);
        dmr_watch_reset();
        dmr_step(150);
    } else if (!strcmp(sys, "nxdn")) {
        s_tune_freq_hz = 461275000;
        ls_shim_time_set((int64_t)end * 1000);
        history(NXDN_TGS, 3, LS_TALK_NXDN, end - 1000u);
        nxdn_app_seen();
        nxdn_live();
        nxdn_app_seen();
    } else {
        ls_shim_time_set((int64_t)end * 1000);
        /* The decoder's side of the scene (lssim_seed_p25_calls) has this call on 851.2625. */
        const uint32_t hz = getenv("LSSIM_P25_TGS") ? 851262500u : 851012500u;
        P25_TGS[0].hz = hz; P25_TGS[1].hz = hz == 851262500u ? 851012500u : 851262500u;
        history(P25_TGS, 6, LS_TALK_P25, end - 7000u);
        P25.control_hz = 851112500;
        const ls_talk_t live[] = {
            {.start_ms = end - 4200u, .last_ms = end, .tg = 1041, .unit = 220158, .hz = hz, .sys = LS_TALK_P25, .flags = LS_TALK_HEARD, .quality = 98, .name = "ENGINE 7"},
            {.start_ms = end - 2600u, .last_ms = end, .tg = 2051, .unit = 1407730, .hz = 851512500, .sys = LS_TALK_P25, .flags = LS_TALK_ENC, .quality = LS_TALK_NO_QUALITY},
        };
        for (int i = 0; i < 2; i++) ls_talk_note(&live[i], 0);
    }
}
void lssim_tick_talk(void)
{
    const char *s = getenv("LSSIM_TALK");
    if (s && !strcmp(s, "dmr") && getenv("LSSIM_TALK_RUN")) dmr_step(2);
    if (s && !strcmp(s, "dmrsite")) control_step(1);
}

/* Pages for the pager log: three hours of a channel, every text made up, each
   sent as a POCSAG waveform with noise and read by the board's decoder. */
#include "ls_pager_log.h"
#include <time.h>
#include "pocsag.h"
#include "pocsag_gen.h"
static fm_page_t s_page_one;
static int64_t s_page_ts, s_page_epoch;
static const fm_page_t *page_one(int i) { return i ? NULL : &s_page_one; }
/* A page as the receiver's own decoder made it, put at its place on the clock. */
static void page_out(void *user, const fm_page_t *pg)
{
    (void)user;
    s_page_one = *pg;
    s_page_one.ts_us = s_page_ts;
    s_page_one.ts_epoch = s_page_epoch;
    ls_pager_take(1, page_one);
}
static void page_send(uint32_t ric, char type, int baud, const char *text)
{
    enum { CAP = 48000 * 6 };
    static float *wave;
    static pocsag_ctx_t *dec[2];
    pocsag_ctx_t **d = &dec[baud == 512];
    if (!wave) wave = malloc(sizeof(float) * CAP);
    if (!*d) { *d = pocsag_create_sink(page_out, NULL, baud); pocsag_quiet(*d, true); }
    pocsag_tx_cfg_t c;
    pocsag_tx_defaults(&c);
    c.baud = baud;
    c.noise = 0.15f;
    size_t n;
    if (type == 'N') {                      /* digits, four bits each, the low one first */
        static const char D[] = "0123456789*U -)(";
        uint8_t bits[256];
        size_t k = 0;
        for (const char *p = text; *p && k + 4 <= sizeof(bits); p++) {
            const char *at = strchr(D, *p);
            for (int b = 0; b < 4; b++) bits[k++] = (uint8_t)((at ? (int)(at - D) : 12) >> b & 1);
        }
        while (k % 20) { for (int b = 0; b < 4; b++) bits[k++] = (uint8_t)(12 >> b & 1); }
        n = pocsag_tx_page_raw(&c, ric, 0, bits, k, wave, CAP);
    } else n = pocsag_tx_page(&c, ric, 3, type == 'T' ? "" : text, wave, CAP);
    if (n && n <= CAP) pocsag_process(*d, wave, (int)n);
}
void lssim_seed_pages(void)
{
    static const struct { uint32_t ric; char type; uint16_t baud; const char *text; } P[] = {
        {1234560, 'A', 1200, "TABLE 14 READY AT THE FRONT DESK"},
        {1234561, 'A', 1200, "TABLE 14 READY AT THE FRONT DESK"},
        {1234562, 'A', 1200, "TABLE 14 READY AT THE FRONT DESK"},
        {1847203, 'N', 1200, "555-0142"},
        {1234567, 'A', 512, "FORKLIFT 2 TO LOADING BAY 5"},
        {2044161, 'T', 1200, ""},
        {1500002, 'A', 1200, "DPW CREW 2 WATER MAIN BREAK RT 3 AND ELM, BRING THE LARGE PUMP"},
        {1847203, 'N', 1200, "555-0177"},
        {1234560, 'A', 1200, "TABLE 14 RELEASED, PARTY OF SIX MOVED TO THE PATIO"},
        {1660018, 'A', 512, "BOILER ROOM 2 HIGH TEMP 212F"},
        {1660018, 'A', 512, "BOILER ROOM 2 NORMAL 164F"},
    };
    const int64_t now = esp_timer_get_time(), wall = (int64_t)time(NULL);
    unsigned rnd = 77;
    for (int s = 3 * 3600; s > 2; ) {
        rnd = rnd * 1103515245u + 12345u;
        const int k = (int)((rnd >> 16) % (sizeof(P) / sizeof(P[0])));
        const int burst = k < 3 ? 3 : 1, from = k < 3 ? 0 : k;
        for (int b = 0; b < burst; b++) {
            s_page_ts = now - (int64_t)(s - b) * 1000000 - b;
            s_page_epoch = wall - s + b;
            page_send(P[from + b].ric, P[from + b].type, P[from + b].baud, P[from + b].text);
        }
        s -= 20 + (int)((rnd >> 8) % 190);
    }
}

/* A VDL2 channel for ten minutes: each frame a D8PSK burst with noise at the
   rate an RTL-SDR gives, read by the board's decoder. */
#include "../../components/lakeshark/apps/vdl2/vdl2.h"
#include "vdl2_air.h"
#include "vdl2_gen.h"
static int64_t s_vdl2_us;
static void vdl2_out(void *user, const vdl2_frame_t *f) { (void)user; vdl2_air_note(f->src.addr, f->src.type, f->dst.addr, f->dst.type, f->control, f->info_len, s_vdl2_us); }
void lssim_seed_vdl2(void)
{
    static const uint32_t AC[] = {0xA4C2F1, 0xA0B377, 0xC01A2B, 0x4CA87D, 0xAD1190};
    void *mem = calloc(1, vdl2_size());
    const vdl2_sink_t sink = {.frame = vdl2_out};
    vdl2_t *v = mem ? vdl2_init(mem, &sink) : NULL;
    if (!v) return;
    vdl2_set_rate(v, 256000);
    vdl2_rng_t r;
    vdl2_rng_seed(&r, 5);
    const int64_t now = esp_timer_get_time();
    static uint8_t f[VDL2_MAX_FRAME];
    for (int s = 595; s > 1; ) {
        const uint32_t icao = AC[vdl2_rng_u32(&r) % 5 * (vdl2_rng_u32(&r) % 4) / 3];
        const unsigned what = vdl2_rng_u32(&r) % 8;
        int n;
        if (what < 3) n = vdl2_gen_acars_frame(f, &r, (int)(vdl2_rng_u32(&r) & 1), icao, 20 + (int)(vdl2_rng_u32(&r) % 100));
        else if (what == 3) n = vdl2_gen_xid_frame(f, icao, 28.5f, -81.4f, 30);
        else {
            const int up = what & 1;
            n = vdl2_gen_addr(f, up ? 1 : 4, 0, up ? icao : 0x0abcde, 0);
            n += vdl2_gen_addr(f + n, up ? 4 : 1, 0, up ? 0x0abcde : icao, 1);
            f[n++] = 0x01;
        }
        const uint8_t *fr[1] = {f};
        const int ln[1] = {n};
        vdl2_gen_cfg_t g;
        vdl2_gen_default(&g);
        g.rate = 256000.0f; g.snr_db = 26; g.gain = 0.15f; g.seed = vdl2_rng_u32(&r); g.lead_sym = 120; g.tail_sym = 60;
        float *iq = NULL;
        const size_t c = vdl2_gen_burst(fr, ln, 1, &g, &iq);
        s_vdl2_us = now - (int64_t)s * 1000000;
        if (iq) vdl2_feed_f32(v, iq, c);
        free(iq);
        s -= 2 + (int)(vdl2_rng_u32(&r) % 9);
    }
    free(mem);
}
