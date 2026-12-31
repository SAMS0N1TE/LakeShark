/* Use the same callback, pointer and simulator runtime as the packet tests. */
#define main phase1_unused_main
#include "test_lap_phase1.c"
#undef main
#include "ls_lap_radio_io.h"

extern uint32_t (*ls_lap_api_host_clock)(void);
static uint32_t ms;
static uint32_t clock_ms(void) { return ms; }
static void pump(void) {
    ls_lap_api_callback(false);
    ms += 40;
    ls_lap_radio_service();
    ls_lap_api_callback(true);
}
static void session(unsigned caps, unsigned epoch) {
    begin("lr210", epoch);
    lap_app_t app = {.id = "lr210", .flags = caps};
    ls_lap_radio_begin(&app);
    pump();
}

static void access_checks(void) {
    session(0, 1);
    assert(lap_radio_features() == LAP_IO_EACCES);
    assert(lap_lrscan_start(NULL) == LAP_IO_EACCES);
    assert(lap_zb_start(11) == LAP_IO_EACCES);
    assert(lap_sweep_start(1, 2, 3) == LAP_IO_EACCES);
    end();
    session(LAP_CAP_RADIO_RX, 2);
    int before_removal = lap_zb_start(20);
    assert(before_removal > 0);
    ls_lap_radio_set_backend(&ABSENT);
    for (unsigned i = 0; i < 50; ++i) pump();
    assert(lap_radio_features() == 0);
    assert(lap_lrscan_start(NULL) == LAP_IO_ENOTSUP);
    assert(lap_lrscan_next(1, NULL) == LAP_IO_ENOTSUP);
    assert(lap_lrscan_status(1, NULL) == LAP_IO_ENOTSUP);
    assert(lap_lrscan_stop(1) == LAP_IO_ENOTSUP);
    assert(lap_zb_start(11) == LAP_IO_ENOTSUP);
    assert(lap_zb_hop(1, 12) == LAP_IO_ENOTSUP);
    assert(lap_zb_next(1, NULL) == LAP_IO_ENOTSUP);
    assert(lap_zb_stop(1) == LAP_IO_ENOTSUP);
    assert(lap_sweep_start(1, 2, 3) == LAP_IO_ENOTSUP);
    assert(lap_sweep_result(1, NULL, 1) == LAP_IO_ENOTSUP);
    ls_lap_radio_set_backend(NULL);
    for (unsigned i = 0; i < 50; ++i) pump();
    assert(lap_zb_stop(before_removal) == LAP_IO_ECLOSED);
    assert(lap_radio_features() == (LAP_RADIO_MULTI_SCAN | LAP_RADIO_CHIP_SWEEP |
                                    LAP_RADIO_RX_24GHZ | LAP_RADIO_IEEE802154));
}

static void scan_checks(void) {
    lap_lrscan_config_t c = {.size = sizeof(c), .version = 1, .count = 32, .sync_word = 0x12};
    for (unsigned i = 0; i < c.count; ++i)
        c.channels[i] = (lap_lrscan_channel_t){.frequency_hz = 915000000 + i * 125000,
                                               .bandwidth_hz = 125000, .sf = 7};
    lap_lrscan_packet_t pkt;
    lap_lrscan_status_t st;
    assert(lap_lrscan_start((const void *)1) == LAP_IO_EINVAL);
    c.count = 33;
    assert(lap_lrscan_start(&c) == LAP_IO_EINVAL);
    c.count = 32;
    c.channels[31].sf = 13;
    assert(lap_lrscan_start(&c) == LAP_IO_EINVAL);
    c.channels[31].sf = 5;
    c.channels[31].frequency_hz = 2405000000u;
    assert(lap_lrscan_start(&c) == LAP_IO_EINVAL);
    c.channels[31].frequency_hz = 433000000;
    int h = lap_lrscan_start(&c);
    assert(h > 0);
    c.count = 1;
    assert(lap_zb_start(11) == LAP_IO_EBUSY);
    assert(lap_lrscan_next(h, &pkt) == 0);
    assert(lap_lrscan_next(h, (void *)1) == LAP_IO_EINVAL);
    assert(lap_lrscan_status(h, &st) == 0 && st.state == LAP_IO_QUEUED);
    for (unsigned i = 0; i < 3; ++i) {
        pump();
        assert(lap_lrscan_next(h, &pkt) == 1 && pkt.channel == i);
        assert(pkt.length == 2 && pkt.bytes[1] == i && pkt.crc_ok == (i != 2));
        assert(pkt.rssi_dbm == -75.5f && pkt.snr_db == 6.25f);
    }
    assert(lap_lrscan_status(h, &st) == 0 && st.passes == 3 && st.cads == 96);
    assert(!st.lost && !st.error && st.state == LAP_IO_RUNNING);
    assert(lap_zb_stop(h) == LAP_IO_ECLOSED);
    assert(lap_lrscan_stop(h) == 0 && lap_lrscan_next(h, &pkt) == LAP_IO_ECLOSED);
}

static void owner_checks(void) {
    int h = lap_zb_start(20);
    assert(h > 0);
    ls_lap_instance_t *owner = ls_lap_instance_current();
    ls_lap_instance_t *other = ls_lap_instance_new();
    assert(other);
    ls_lap_api_callback(false);
    assert(ls_lap_instance_select(other));
    session(LAP_CAP_RADIO_RX, 1);
    lap_zb_frame_t frame;
    assert(lap_zb_next(h, &frame) == LAP_IO_ECLOSED);
    assert(lap_zb_stop(h) == LAP_IO_ECLOSED && lap_zb_start(11) == LAP_IO_EBUSY);
    end();
    assert(ls_lap_instance_select(owner));
    ls_lap_api_callback(true);
    assert(lap_zb_stop(h) == 0);
    pump();
    assert(ls_lap_instance_delete(other));
}

static void frame_checks(void) {
    assert(lap_zb_start(10) == LAP_IO_EINVAL && lap_zb_start(27) == LAP_IO_EINVAL);
    int h = lap_zb_start(11);
    lap_zb_frame_t f;
    assert(h > 0 && lap_zb_next(h, &f) == 0);
    pump();
    assert(lap_zb_hop(h, 0) == LAP_IO_EINVAL && lap_zb_hop(h, 26) == 0);
    pump();
    assert(lap_zb_next(h, (void *)1) == LAP_IO_EINVAL);
    assert(lap_zb_next(h, &f) == 1 && f.channel == 11 && f.timestamp_us > 0);
    assert(f.lqi_quarter_db == 28 && f.rssi_half_dbm == -134 && f.fcs_ok);
    assert(lap_zb_next(h, &f) == 1 && f.channel == 26 && f.psdu[2] == 1);
    pump();
    assert(lap_zb_next(h, &f) == 1 && !f.fcs_ok && f.length == 5);
    assert(lap_zb_next(h, &f) == 0);
    end();
    session(LAP_CAP_RADIO_RX, 3);
    assert(lap_zb_next(h, &f) == LAP_IO_ECLOSED);
    int fresh = lap_zb_start(15);
    assert(fresh > 0 && fresh != h && lap_zb_stop(h) == LAP_IO_ECLOSED);
    assert(lap_zb_stop(fresh) == 0);
}

static void band_checks(void) {
    const uint32_t lo = 902000000u, hi = 928000000u;
    float dbm[LAP_BAND_COLUMNS];
    lap_band_row_t r;
    assert(lap_band_start(hi, lo, 500) == LAP_IO_EINVAL);
    assert(lap_band_start(1400000000u, 1600000000u, 500) == LAP_IO_EINVAL);
    assert(lap_band_start(lo, hi, 63) == LAP_IO_EINVAL);
    assert(lap_band_start(lo, hi, 641) == LAP_IO_ELIMIT);
    int h = lap_band_start(lo, hi, 500);
    assert(h > 0 && lap_band_row(h, dbm, 500, &r) == 0);
    pump();
    assert(lap_band_row(h, dbm, 499, &r) == LAP_IO_ELIMIT);
    assert(lap_sweep_result(h, dbm, 500) == LAP_IO_ECLOSED);
    assert(lap_band_row(h, dbm, 500, &r) == 500 && r.lo_hz == lo && r.hi_hz == hi && r.points >= 500);
    assert(dbm[250] > dbm[249] + 20);
    assert(lap_band_row(h, dbm, 500, &r) == 0);
    assert(lap_band_tune(h, 906812500u, 906937500u) == 0);
    pump();
    assert(lap_band_row(h, dbm, 500, &r) == 500 && r.hi_hz - r.lo_hz == 125000u && r.serial == 2);
    assert(lap_band_stop(h) == 0 && lap_band_row(h, dbm, 500, &r) == LAP_IO_ECLOSED);
    pump();
}

static void sweep_checks(void) {
    const uint32_t lo = 104000000u;
    assert(lap_sweep_start(lo, lo, 0) == LAP_IO_EINVAL);
    assert(lap_sweep_start(lo, lo - 1, 10) == LAP_IO_EINVAL);
    assert(lap_sweep_start(lo, UINT32_MAX, UINT32_MAX) == LAP_IO_EINVAL);
    assert(lap_sweep_start(lo, lo + 256, 1) == LAP_IO_ELIMIT);
    int h = lap_sweep_start(lo, lo + 255999, 1000);
    float dbm[256];
    assert(h > 0 && lap_sweep_result(h, dbm, 256) == LAP_IO_EAGAIN);
    pump();
    assert(lap_sweep_result(h, dbm, 255) == LAP_IO_ELIMIT);
    assert(lap_sweep_result(h, (void *)1, 256) == LAP_IO_EINVAL);
    assert(lap_sweep_result(h, dbm, 256) == 256);
    assert(dbm[0] == -100 + (int)(104000 % 31) && dbm[255] == -100 + (int)(104255 % 31));
    assert(lap_sweep_result(h, dbm, 256) == LAP_IO_ECLOSED);
    h = lap_sweep_start(2740000000u, 2740000000u, UINT32_MAX);
    assert(h > 0);
    end();
    session(LAP_CAP_RADIO_RX, 4);
    assert(lap_sweep_result(h, dbm, 256) == LAP_IO_ECLOSED);
}

/* API 2.11: the frequency fields, the transmit offset and the receive route. */
static void lr211_checks(void) {
    /* lrft8's f / (1 + 0.055e-6), and only once a correction is set. */
    assert(ls_lap_lr_tx_hz(915000000u, -249) == 914999950u);
    assert(ls_lap_lr_tx_hz(2450000000ull, 1000) == 2449999865ull);
    assert(ls_lap_lr_tx_hz(915000000u, 0) == 915000000u);
    lap_radio_info2_t f;
    memset(&f, 0xff, sizeof(f));
    ls_lap_lr_freq_fill(&f, -249, 299999999);
    assert(f.rx_ppb == -249 && f.tx_offset_ppb == 55 && f.correction == LAP_CORR_SAVED && !f.reserved2);
    assert(f.tx_step_hz == 122.0703125f);
    assert(f.freq_flags == (LAP_FREQ_TX_GRID | LAP_FREQ_TX_IQ_EXACT | LAP_FREQ_WARMING));
    ls_lap_lr_freq_fill(&f, 0, 300000000);
    assert(!f.rx_ppb && !f.tx_offset_ppb && f.correction == LAP_CORR_NONE);
    assert(f.freq_flags == (LAP_FREQ_TX_GRID | LAP_FREQ_TX_IQ_EXACT));
    ls_lap_lr_freq_fill(&f, 5, -1);
    assert(!(f.freq_flags & LAP_FREQ_WARMING));

    /* The SIM radio, as an app sees it. */
    end();
    session(LAP_CAP_RADIO_RX, 5);
    lap_radio_info2_t info;
    assert(lap_radio_info2(0, &info, sizeof(info)) == 0 && info.version == 2 && info.size == 520);
    assert(info.rx_ppb == -249 && info.tx_offset_ppb == 55 && info.correction == LAP_CORR_SAVED);
    assert(info.tx_step_hz == 122.0703125f && !(info.freq_flags & LAP_FREQ_WARMING));
    assert(ls_lap_rx24_sim_step("lrfcorr=0,1"));
    pump();
    assert(lap_radio_info2(0, &info, sizeof(info)) == 0);
    assert(!info.rx_ppb && !info.tx_offset_ppb && info.correction == LAP_CORR_NONE);
    assert(info.freq_flags & LAP_FREQ_WARMING);
    assert(ls_lap_rx24_sim_step("lrfcorr=-249"));
    pump();
    assert(lap_radio_info2(0, &info, sizeof(info)) == 0 && info.rx_ppb == -249);

    lap_rx_route_t route;
    assert(lap_rx_route(1, &route, sizeof(route)) == LAP_RX_EINVAL);
    lap_rx_config_t cfg = {915000000u, 0, LAP_GAIN_AUTO, LAP_RX_SPECTRUM_ONLY};
    int h = lap_rx_open(0, &cfg);
    assert(h > 0 && lap_rx_route(h, &route, sizeof(route)) == LAP_RX_EAGAIN);
    pump();
    assert(lap_rx_state(h) == LAP_RX_RUNNING);
    assert(lap_rx_route(h, &route, sizeof(route) - 1) == LAP_RX_EINVAL);
    assert(lap_rx_route(h, (void *)1, sizeof(route)) == LAP_RX_EINVAL);
    assert(lap_rx_route(h, &route, sizeof(route)) == 0);
    assert(route.size == sizeof(route) && route.version == 1 && route.route == LAP_RX_ROUTE_CHIP);
    assert(route.flags == LAP_RX_ROUTE_FILLED && route.input_rate_hz == 1000000 && route.lo_offset_hz == -250000);
    assert(route.runs == 1 && !route.lost_pairs && !route.gaps && !route.overflows && !route.reserved);
    assert(lap_rx_tune(h, 915500000u) == 0);
    pump();
    assert(lap_rx_route(h, &route, sizeof(route)) == 0 && route.runs == 2);
    lap_rx_close(h);
    pump();
    assert(lap_rx_route(h, &route, sizeof(route)) == LAP_RX_EINVAL);

    /* A USB SDR has no correction or route to report. */
    extern bool ls_lap_radio_sim_hackrf;
    ls_lap_radio_sim_hackrf = true;
    assert(ls_lap_rx24_sim_step("lrfcorr=-249"));   /* asks for a list refresh */
    pump();
    assert(lap_radio_info2(0, &info, sizeof(info)) == 0 && info.version == 2);
    assert(info.correction == LAP_CORR_NONE && !info.rx_ppb && !info.tx_offset_ppb);
    assert(info.tx_step_hz == 0.0f && !info.freq_flags);
    h = lap_rx_open(0, &cfg);
    assert(h > 0);
    pump();
    assert(lap_rx_state(h) == LAP_RX_RUNNING);
    assert(lap_rx_route(h, &route, sizeof(route)) == LAP_RX_EUNSUPPORTED);
    lap_rx_close(h);
    pump();
    ls_lap_radio_sim_hackrf = false;
    assert(ls_lap_rx24_sim_step("lrfcorr=-249"));
    pump();
}

int main(void) {
    ls_lap_api_host_clock = clock_ms;
    access_checks();
    scan_checks();
    owner_checks();
    frame_checks();
    sweep_checks();
    band_checks();
    lr211_checks();
    end();
    puts("API 2.10 LR2021 receive and API 2.11 frequency/route contracts passed");
    return 0;
}
