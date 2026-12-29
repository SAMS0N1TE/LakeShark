#include "ls_test.h"
#include "vdl2_gen.h"
#include "ls_rx_head.h"
#include "ls_rx_front.h"
#include "rx_fm_data.h"
#include "acars_app.h"
#include "adsb_state.h"
#include "ls_decoded.h"
#include "esp_timer.h"

#include <stdlib.h>
#include <string.h>

fm_state_t FM;

static ls_rx_head_t H;
static ls_rx_front_t front;
static fm_lr_dsp_t lr;
static fm_dsp_t dsp;

static void head_up(uint32_t hz)
{
    char why[64];
    const ls_rx_stream_t s = { .center_hz = hz, .rate_hz = 256000, .front = LS_RX_FRONT_NONE,
        .inputs = LS_RX_IQ_U8 | LS_RX_IQ_S16 | LS_RX_DISC | LS_RX_ENV | LS_RX_PCM16 };
    ls_rx_head_detach_all(&H);
    ls_rx_head_init(&H, &s);
    fm_lr_init(&lr, 25000);
    fm_dsp_init(&dsp);
    ls_rx_front_init(&front, &dsp, &lr);
    ls_rx_front_bind(&front, &H);
    memset(&FM, 0, sizeof(FM));
    FM.freq_hz = hz;
    acars_app_clear();
    LS_CHECK(ls_rx_head_attach(&H, &rx_vdl2, why, sizeof(why)) >= 0);
}

static void feed(const uint8_t *iq, size_t pairs)
{
    const size_t blk = 8192;
    for (size_t i = 0; i < pairs; i += blk) {
        const size_t n = pairs - i < blk ? pairs - i : blk;
        ls_rx_front_u8(&front, &H, iq + 2 * i, (int)(2 * n), 1000000 + (int64_t)i);
    }
}

static size_t burst(const uint8_t *const *fr, const int *ln, int n, float snr, uint8_t **out)
{
    vdl2_gen_cfg_t g;
    vdl2_gen_default(&g);
    g.rate = 256000.0f;
    g.snr_db = snr;
    g.gain = 0.15f;
    g.seed = 55;
    g.cfo_hz = 1200.0f;
    g.dc = 0.02f;
    g.lead_sym = 200;
    g.tail_sym = 200;
    float *iq;
    const size_t cnt = vdl2_gen_burst(fr, ln, n, &g, &iq);
    *out = malloc(cnt * 2);
    vdl2_gen_quant_u8(iq, cnt, 1.0f, *out);
    free(iq);
    return cnt;
}

LS_CASE(vdl2_plugin_describes_itself)
{
    LS_EQ_STR(rx_vdl2.id, "vdl2");
    LS_CHECK(rx_vdl2.needs.inputs & LS_RX_IQ_U8);
    LS_EQ_UINT(rx_vdl2.needs.front, LS_RX_FRONT_NONE);
    LS_CHECK(rx_vdl2.needs.freq_lo_hz >= 136000000u && rx_vdl2.needs.freq_hi_hz <= 137500000u);
}

LS_CASE(vdl2_acars_downlink_reaches_the_acars_list_and_the_timeline)
{
    head_up(136975000u);
    adsb_state_init();
    ls_shim_time_set(5000000);
    const int rd = ls_decoded_open(LS_DECODED_ACARS);
    vdl2_rng_t r;
    vdl2_rng_seed(&r, 21);
    uint8_t fa[1100];
    const int la = vdl2_gen_acars_frame(fa, &r, 0, 0xA1B2C3u, 70);
    const uint8_t *fp[1] = { fa };
    const int ln[1] = { la };
    uint8_t *iq;
    const size_t n = burst(fp, ln, 1, 1000.0f, &iq);
    feed(iq, n);
    free(iq);
    const acars_state_t *st = acars_app_state();
    LS_EQ_INT(st->msg_count, 1);
    const acars_msg_out_t *m = &st->msgs[(st->msg_head + ACARS_MSG_LOG_MAX - 1) % ACARS_MSG_LOG_MAX];
    LS_CHECK(m->crc_ok);
    LS_EQ_INT(m->text_len > 70, 1);
    LS_CHECK(m->text[0] == 'A' && m->text[1] == 'A');
    ls_decoded_t d;
    uint32_t lost = 0;
    LS_CHECK(ls_decoded_next(rd, &d, &lost));
    LS_EQ_UINT(d.kind, LS_DECODED_ACARS);
    LS_EQ_UINT(d.address, 0xA1B2C3u);
    LS_EQ_UINT(d.freq_hz, 136975000u);
    LS_EQ_STR(d.source, "vdl2");
    ls_decoded_close(rd);
    /* And its aircraft is a row of the same table ADS-B fills. */
    LS_EQ_INT(adsb_state_active_count(), 1);
    const adsb_aircraft_t *a = adsb_state_get(0);
    LS_CHECK(a && a->icao == 0xA1B2C3u && a->sources == 1u << ADSB_BY_VDL2 && a->text_msgs == 1);
    LS_EQ_STR(a->reg, m->reg);
}

LS_CASE(vdl2_xid_position_lands_on_the_map_table)
{
    head_up(136725000u);
    adsb_state_init();
    uint8_t fx[200];
    const int lx = vdl2_gen_xid_frame(fx, 0x4C1234u, 51.4f, -0.5f, 36);
    const uint8_t *fp[1] = { fx };
    const int ln[1] = { lx };
    uint8_t *iq;
    const size_t n = burst(fp, ln, 1, 1000.0f, &iq);
    feed(iq, n);
    free(iq);
    const adsb_aircraft_t *a = NULL;
    for (int i = 0; i < ADSB_MAX_TRACKED; i++) {
        const adsb_aircraft_t *c = adsb_state_get(i);
        if (c && c->active && c->icao == 0x4C1234u) a = c;
    }
    LS_CHECK(a != NULL);
    if (!a) return;
    LS_CHECK(a->pos_valid);
    LS_NEAR(a->lat, 51.4, 0.06);
    LS_NEAR(a->lon, -0.5, 0.06);
    LS_EQ_INT(a->altitude, 36000);
    LS_CHECK(a->sources & 4);
}

LS_CASE(vdl2_plugin_ignores_a_stream_of_noise)
{
    head_up(136975000u);
    const size_t n = 256000u * 4;
    uint8_t *iq = malloc(n * 2);
    uint32_t x = 12345;
    for (size_t i = 0; i < n * 2; i++) {
        x = x * 1664525u + 1013904223u;
        iq[i] = (uint8_t)(120 + ((x >> 24) % 16));
    }
    feed(iq, n);
    free(iq);
    LS_EQ_INT(acars_app_state()->msg_count, 0);
}
