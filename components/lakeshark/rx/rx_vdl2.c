#include "rx_fm_data.h"
#include "fm_state.h"
#include "fm_lifecycle.h"
#include "vdl2.h"
#include "vdl2_air.h"
#include "acars_app.h"
#include "adsb_state.h"
#include "ls_air_id.h"
#include "ls_decoded.h"
#include "ls_time.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include <string.h>
#include <time.h>

#define PSRAM_CALLOC(sz) heap_caps_calloc(1, (sz), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
#define STATION_GAP_US (30LL * 1000000LL)
#define STATION_SLOTS 4

typedef struct {
    vdl2_t *v;
    uint32_t rate;
    uint32_t station[STATION_SLOTS];
    int64_t station_us[STATION_SLOTS];
} rx_vdl2_t;

static void copy_str(char *dst, size_t cap, const char *src)
{
    size_t n = strlen(src);
    if (n >= cap) n = cap - 1;
    memcpy(dst, src, n);
    dst[n] = 0;
}

static void on_acars(void *user, const vdl2_acars_t *m)
{
    (void)user;
    acars_state_t *st = acars_app_state_mut();
    if (!m->bcs_ok) {
        st->n_bad_crc++;
        return;
    }
    acars_msg_out_t o;
    memset(&o, 0, sizeof(o));
    o.ts_us = esp_timer_get_time();
    o.ts_epoch = ls_time_is_synced() ? (int64_t)time(NULL) : 0;
    o.mode = m->mode;
    const char *reg = m->reg;
    while (*reg == '.') reg++;
    copy_str(o.reg, sizeof(o.reg), reg);
    o.tak = m->ack;
    memcpy(o.label, m->label, 2);
    o.block_id = m->block_id;
    int n = 0;
    if (!m->uplink && m->flight[0]) {
        for (int i = 0; i < 6 && m->flight[i] && m->flight[i] != ' '; i++) o.text[n++] = m->flight[i];
        if (m->text_len > 0) o.text[n++] = ' ';
    }
    int room = ACARS_TEXT_MAX - n;
    int take = m->text_len < room ? m->text_len : room;
    memcpy(o.text + n, m->text, (size_t)take);
    n += take;
    o.text[n] = 0;
    o.text_len = n;
    o.crc_ok = true;
    acars_app_post(&o);
    if (!m->uplink) {
        char flight[7] = "";
        for (int i = 0; i < 6 && m->flight[i] > ' '; i++) flight[i] = m->flight[i];
        adsb_state_heard_text(m->icao ? m->icao : ls_air_icao_of(o.reg), o.reg, flight, ADSB_BY_VDL2, o.ts_us);
    }

    ls_decoded_t d;
    memset(&d, 0, sizeof(d));
    d.kind = LS_DECODED_ACARS;
    d.address = m->icao;
    d.at_us = o.ts_us;
    d.freq_hz = FM.freq_hz;
    copy_str(d.from, sizeof(d.from), o.reg);
    copy_str(d.source, sizeof(d.source), "vdl2");
    char t[sizeof(d.text)];
    int tn = 0;
    t[tn++] = o.label[0] ? o.label[0] : '?';
    t[tn++] = o.label[1] ? o.label[1] : '?';
    t[tn++] = ' ';
    for (int i = 0; i < o.text_len && tn < (int)sizeof(t) - 1; i++) t[tn++] = o.text[i] >= ' ' ? o.text[i] : ' ';
    t[tn] = 0;
    copy_str(d.text, sizeof(d.text), t);
    ls_decoded_publish(&d);
}

static void station_seen(rx_vdl2_t *r, const vdl2_pos_t *p)
{
    const int64_t now = esp_timer_get_time();
    int slot = -1, oldest = 0;
    for (int i = 0; i < STATION_SLOTS; i++) {
        if (r->station[i] == p->icao) {
            slot = i;
            break;
        }
        if (r->station_us[i] < r->station_us[oldest]) oldest = i;
    }
    if (slot < 0) slot = oldest;
    else if (now - r->station_us[slot] < STATION_GAP_US) return;
    r->station[slot] = p->icao;
    r->station_us[slot] = now;
    ls_decoded_t d;
    memset(&d, 0, sizeof(d));
    d.kind = LS_DECODED_ACARS;
    d.address = p->icao;
    d.at_us = now;
    d.freq_hz = FM.freq_hz;
    d.has_pos = true;
    d.lat = p->lat;
    d.lon = p->lon;
    copy_str(d.from, sizeof(d.from), "VDL2 GS");
    copy_str(d.source, sizeof(d.source), "vdl2");
    copy_str(d.text, sizeof(d.text), "ground station");
    ls_decoded_publish(&d);
}

static void on_frame(void *user, const vdl2_frame_t *f)
{
    (void)user;
    vdl2_air_note(f->src.addr, f->src.type, f->dst.addr, f->dst.type, f->control, f->info_len, esp_timer_get_time());
}

static void on_position(void *user, const vdl2_pos_t *p)
{
    if (p->kind == VDL2_POS_STATION) {
        station_seen(user, p);
        return;
    }
    if (adsb_state_replay()) return;
    adsb_aircraft_t *a = adsb_state_find_or_create(p->icao);
    if (!a) return;
    const int64_t now = esp_timer_get_time();
    a->sources |= 1u << ADSB_BY_VDL2;
    a->last_seen_us = a->source_seen_us[ADSB_BY_VDL2] = now;
    a->msg_count++;
    a->good_msg_count++;
    /* This one is a tenth of a degree wide: only for an aircraft that sends no better. */
    if (a->pos_valid && a->pos_from != ADSB_BY_VDL2 && now - a->pos_ts_us < 120000000) return;
    a->pos_from = ADSB_BY_VDL2;
    a->pos_radius_m = 5500;
    a->lat = (float)p->lat;
    a->lon = (float)p->lon;
    a->pos_valid = true;
    a->pos_ts_us = now;
    adsb_state_push_position(a);
    if (p->has_alt) {
        a->altitude = p->alt_ft;
        a->altitude_valid = true;
        a->altitude_ts_us = now;
        adsb_state_push_altitude(a, p->alt_ft);
    }
}

static void *vdl2_attach(struct ls_rx_head *h, const ls_rx_stream_t *s, char *why, size_t n)
{
    (void)h;
    (void)s;
    rx_vdl2_t *r = PSRAM_CALLOC(sizeof(*r));
    if (!r) return NULL;
    const size_t sz = vdl2_size();
    void *mem = sz ? PSRAM_CALLOC(sz) : NULL;
    if (!mem) {
        heap_caps_free(r);
        if (why && n) strncpy(why, sz ? "VDL2: no PSRAM" : "VDL2: decoder module missing", n - 1);
        return NULL;
    }
    const vdl2_sink_t sink = { .frame = on_frame, .acars = on_acars, .position = on_position, .user = r };
    r->v = vdl2_init(mem, &sink);
    if (!r->v) {
        heap_caps_free(mem);
        heap_caps_free(r);
        return NULL;
    }
    return r;
}

static void vdl2_detach_fn(void *st)
{
    rx_vdl2_t *r = st;
    if (!r) return;
    heap_caps_free(r->v);
    heap_caps_free(r);
}

static void vdl2_reset_fn(void *st, ls_rx_reset_t why)
{
    rx_vdl2_t *r = st;
    (void)why;
    vdl2_reset(r->v);
    r->rate = 0;
}

static void vdl2_process_fn(void *st, const ls_rx_block_t *b)
{
    rx_vdl2_t *r = st;
    if (!fm_lifecycle_acars_enter()) return;
    if (b->rate_hz != r->rate) r->rate = vdl2_set_rate(r->v, b->rate_hz) ? b->rate_hz : 0;
    if (r->rate) {
        if (b->input == LS_RX_IQ_U8) vdl2_feed_u8(r->v, b->data, b->n);
        else vdl2_feed_s16(r->v, b->data, b->n);
    }
    fm_lifecycle_acars_leave();
}

static void vdl2_status(const void *st, ls_rx_status_t *out)
{
    const rx_vdl2_t *r = st;
    const vdl2_stats_t *s = vdl2_stats(r->v);
    if (!s) return;
    out->synced = vdl2_in_burst(r->v);
    out->decoded = s->acars;
    out->errors = s->bad_fcs + s->blocks_bad + s->bad_header;
    out->frames = s->frames;
}

const ls_rx_plugin_t rx_vdl2 = {
    .abi = LS_RX_ABI, .id = "vdl2", .name = "VDL2", .sub = "aircraft datalink, D8PSK 10.5 kbaud",
    .maturity = LS_RX_TRYING,
    .needs = { .inputs = LS_RX_IQ_U8 | LS_RX_IQ_S16, .front = LS_RX_FRONT_NONE, .channel_bw_hz = 25000,
               .min_rate_hz = VDL2_MIN_IN, .freq_lo_hz = 136600000u, .freq_hi_hz = 137000000u,
               .rsel_job = -1, .cpu_permille = 150, .flags = LS_RX_F_EXCLUSIVE },
    .doc = "VDL2 ACARS and positions from SDR I/Q into the ACARS list and the MAP. Test: MODE ACARS, 136.975 MHz.",
    .attach = vdl2_attach, .detach = vdl2_detach_fn, .reset = vdl2_reset_fn,
    .process = vdl2_process_fn, .status = vdl2_status,
};
