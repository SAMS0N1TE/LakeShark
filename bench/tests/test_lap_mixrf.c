/* API 2.15 lap_mixrf_*: permission, ownership, limits, clocks and clean-up,
   through the real app layer onto the simulated keyboard (ls_mixrf_sim.c).
   The worker side is test_mixrf_live.c. */
#define main phase1_unused_main
#include "test_lap_phase1.c"
#undef main
#include "ls_lap_radio_io.h"
#include "ls_mixrf.h"

extern uint32_t (*ls_lap_api_host_clock)(void);
bool ls_mixrf_sim_command(const char *c);
void ls_mixrf_sim_reset(void);
static uint32_t ms = 50000;
static uint32_t clock_ms(void) { return ms; }
static unsigned epoch;
static void session(unsigned caps) {
    ls_lap_api_begin("mix", ++epoch, ms); ls_lap_sys_begin();
    ls_lap_api_callback(true);
    lap_app_t app = {.id = "mix", .flags = caps};
    ls_lap_radio_begin(&app);
}
static ls_mixrf_status_t hw(void) { ls_mixrf_status_t s; ls_mixrf_snapshot(&s); return s; }
static lap_mixrf_status_t status(void) { lap_mixrf_status_t s; assert(lap_mixrf_status(&s, sizeof(s)) == 0); return s; }

static void permission(void) {
    lap_mixrf_status_t s; lap_mixrf_spectrum_t sp; lap_mixrf_level_t l;
    session(LAP_CAP_RADIO_TX);
    assert(lap_mixrf_sweep(433000000, 50000, 64, NULL) == LAP_RX_EACCES);
    assert(lap_mixrf_sweep(433000000, 50000, 65, NULL) == LAP_RX_EACCES);
    assert(lap_mixrf_listen(433920000, true, NULL) == LAP_RX_EACCES);
    assert(lap_mixrf_activity() == LAP_RX_EACCES && lap_mixrf_packets(76, 1, 8, true) == LAP_RX_EACCES);
    assert(lap_mixrf_packets(-1, 1, 8, true) == LAP_RX_EACCES && lap_mixrf_nfc(true) == LAP_RX_EACCES);
    assert(lap_mixrf_status(&s, sizeof(s)) == LAP_RX_EACCES && lap_mixrf_spectrum(&sp) == LAP_RX_EACCES && lap_mixrf_level(0, &l) == LAP_RX_EACCES);
    assert(!hw().ready);                    /* refused before the keyboard is touched */
    end();
    session(LAP_CAP_RADIO_RX);
    ls_lap_api_callback(false);             /* another task, or after the app's turn */
    assert(lap_mixrf_sweep(433000000, 50000, 64, NULL) == LAP_RX_EINVAL && lap_mixrf_status(&s, sizeof(s)) == LAP_RX_EINVAL);
    lap_mixrf_stop(LAP_MIXRF_ALL);
    ls_lap_api_callback(true);
    end();
}

static void limits(void) {
    session(LAP_CAP_RADIO_RX);
    lap_mixrf_profile_t p = {.bandwidth_khz = 203, .fsk = 1, .bitrate = 9600};
    assert(lap_mixrf_sweep(433000000, 50000, 64, &p) == 0);
    /* a refused request leaves the running one alone */
    assert(lap_mixrf_sweep(433000000, 50000, 1, &p) == LAP_RX_ERANGE && lap_mixrf_sweep(433000000, 50000, 65, &p) == LAP_RX_ERANGE);
    assert(lap_mixrf_sweep(433000000, 50000, -1, &p) == LAP_RX_ERANGE && lap_mixrf_sweep(433000000, 50000, 258, &p) == LAP_RX_ERANGE);
    assert(lap_mixrf_sweep(433000000, 0, 8, &p) == LAP_RX_ERANGE && lap_mixrf_sweep(433000000, UINT32_MAX, 64, &p) == LAP_RX_ERANGE);
    assert(lap_mixrf_sweep(347000000, 1000000, 64, &p) == LAP_RX_ERANGE);     /* across two ranges */
    assert(lap_mixrf_listen(0, true, &p) == LAP_RX_ERANGE && lap_mixrf_listen(500000000, true, &p) == LAP_RX_ERANGE);
    p.bandwidth_khz = 200;
    assert(lap_mixrf_listen(433920000, true, &p) == LAP_RX_ERANGE);
    p.bandwidth_khz = 203; p.bitrate = 0;
    assert(lap_mixrf_sweep(433000000, 50000, 8, &p) == LAP_RX_ERANGE);
    assert(lap_mixrf_listen(433920000, true, (const void *)1) == LAP_RX_EINVAL);
    assert(lap_mixrf_packets(126, 1, 8, true) == LAP_RX_ERANGE && lap_mixrf_packets(-1, 1, 8, true) == LAP_RX_ERANGE);
    assert(lap_mixrf_packets(256, 1, 8, true) == LAP_RX_ERANGE && lap_mixrf_packets(76, 0x1000000, 8, true) == LAP_RX_ERANGE);
    assert(lap_mixrf_packets(76, 1, 0, true) == LAP_RX_ERANGE && lap_mixrf_packets(76, 1, 33, true) == LAP_RX_ERANGE);
    assert(lap_mixrf_packets(76, 1, 256 + 8, true) == LAP_RX_ERANGE);
    lap_mixrf_status_t s = status();
    assert(s.mine == LAP_MIXRF_SUBGHZ && s.mode[0] == LAP_MIXRF_SWEEP && s.mode[1] == LAP_MIXRF_IDLE);
    end();
}

static void reads(void) {
    session(LAP_CAP_RADIO_RX);
    lap_mixrf_spectrum_t sp; lap_mixrf_level_t l; lap_mixrf_burst_t b; lap_mixrf_row_t r; lap_mixrf_packet_t p; lap_mixrf_nfc_point_t n;
    assert(lap_mixrf_spectrum((void *)1) == LAP_RX_EINVAL && lap_mixrf_level(0, NULL) == LAP_RX_EINVAL);
    /* The screen's readings from before are not the app's. */
    ls_mixrf_start();
    assert(ls_mixrf_listen(433920000, true, (ls_mixrf_profile_t){false, 650, 3800}));
    memset(&l, 0xff, sizeof(l));
    assert(lap_mixrf_level(0, &l) == 0 && !l.ms && !l.hz && !l.level);
    ls_mixrf_stop();

    ms = 61000;
    assert(lap_mixrf_listen(433920000, true, NULL) == 0);
    ms += 450;
    unsigned levels = 0;
    while (lap_mixrf_level(levels, &l) > 0) {
        assert(l.hz == 433920000 && l.level < 0 && l.level > -1100 && l.level % 5 == 0);
        /* lap_millis, not the board's clock: this app opened at ms - lap_millis(). The bench lets it go on
           by up to 15 ms within a frame. */
        const uint32_t at = lap_millis();
        assert(l.ms <= at && l.ms + 450 + 15 >= at);
        levels++;
    }
    assert(levels == 5);                    /* 61.0 to 61.4 s, none from before the start */
    assert(lap_mixrf_level(LAP_MIXRF_LEVELS_MAX, &l) == 0 && lap_mixrf_level(UINT32_MAX, &l) == 0);
    assert(lap_mixrf_burst(&b) == 0 && !b.count);
    ms = 66000;
    assert(lap_mixrf_burst(&b) == 1 && b.hz == 433920000 && !b.fsk && !b.clipped);
    assert(b.count == 50 && b.total == 50 && b.us[0] > 0 && b.us[1] < 0);
    const uint32_t caught = b.ms;
    ms += 100;
    assert(lap_mixrf_burst(&b) == 1 && b.ms == caught);       /* the same catch keeps its time */
    assert(lap_mixrf_spectrum(&sp) == 0);
    const lap_mixrf_profile_t fsk = {.bandwidth_khz = 203, .fsk = 1, .bitrate = 9600};
    assert(lap_mixrf_listen(868350000, true, &fsk) == 0 && lap_mixrf_burst(&b) == 0);   /* a new job starts empty */
    ms += 4000;
    assert(lap_mixrf_burst(&b) == 1 && b.fsk && b.hz == 868350000);

    assert(lap_mixrf_sweep(433000000, 50000, 33, &fsk) == 0);
    ms += 1000;
    assert(lap_mixrf_spectrum(&sp) == 1 && sp.bins == 33 && sp.first_hz == 433000000 && sp.step_hz == 50000);
    assert(sp.level[32] > -1100 && sp.level[32] < 0 && sp.level[33] == INT16_MIN && sp.level[63] == INT16_MIN);
    ls_mixrf_spectrum_t raw;                                  /* half dBm there, tenths here */
    assert(ls_mixrf_spectrum(&raw) && sp.level[0] == raw.dbm2[0] * 5 && sp.level[32] == raw.dbm2[32] * 5);
    assert(lap_mixrf_level(0, &l) == 0);

    assert(lap_mixrf_row(0, &r) == 0 && lap_mixrf_activity() == 0);
    ms += 20000;
    unsigned rows = 0, hits = 0;
    uint32_t before = UINT32_MAX;
    for (; lap_mixrf_row(rows, &r) > 0; rows++) {
        assert(r.ms < before);
        before = r.ms;
        for (int c = 0; c < LAP_MIXRF_CHANNELS; c++) { assert(r.hit[c] <= 1); hits += r.hit[c]; }
    }
    assert(rows == LAP_MIXRF_ROWS_MAX && hits > 32 && lap_mixrf_packet(0, &p) == 0);
    assert(lap_mixrf_packets(76, 0xe7e7e7, 8, true) == 0 && lap_mixrf_row(0, &r) == 0);
    ms += 3000;
    assert(lap_mixrf_packet(0, &p) == 1 && p.channel == 76 && p.length == 8 && p.crc == 1);
    assert(lap_mixrf_packet(LAP_MIXRF_PACKETS_MAX, &p) == 0 && !p.length);

    assert(lap_mixrf_nfc(false) == 0);
    ls_mixrf_sim_command("mixrf=reader");
    ms += 20000;
    assert(lap_mixrf_nfc_point(0, &n) == 1 && !n.card && n.level == 1 && status().field);
    assert(lap_mixrf_nfc_point(LAP_MIXRF_POINTS_MAX, &n) == 0);
    ls_mixrf_sim_command("mixrf=card");
    assert(lap_mixrf_nfc(true) == 0);
    ms += 1000;
    assert(lap_mixrf_nfc_point(0, &n) == 1 && n.card && n.result == 3 && n.level > 8);
    lap_mixrf_status_t s = status();
    assert(s.size == sizeof(s) && s.version == 1 && s.ready && s.present == LAP_MIXRF_ALL && s.mine == LAP_MIXRF_ALL && s.running == LAP_MIXRF_ALL);
    assert(s.mode[0] == LAP_MIXRF_SWEEP && s.mode[1] == LAP_MIXRF_PACKETS && s.mode[2] == LAP_MIXRF_CARDS);
    assert(s.owner[0] == LAP_MIXRF_MINE && s.owner[1] == LAP_MIXRF_MINE && s.owner[2] == LAP_MIXRF_MINE && s.card && !s.field && s.text[0]);

    /* An app built with a shorter struct gets only what it has room for. */
    memset(&s, 0xee, sizeof(s));
    assert(lap_mixrf_status(&s, 16) == 0 && s.size == 16 && s.hz == 0xeeeeeeeeu);
    assert(lap_mixrf_status(&s, 4) == LAP_RX_EINVAL && lap_mixrf_status((void *)1, sizeof(s)) == LAP_RX_EINVAL);
    ls_mixrf_sim_command("mixrf=");
    lap_mixrf_stop(LAP_MIXRF_24G);
    s = status();
    assert(s.mine == (LAP_MIXRF_SUBGHZ | LAP_MIXRF_NFC) && s.owner[1] == LAP_MIXRF_FREE && lap_mixrf_packet(0, &p) == 0);
    /* What the screen hears on a radio the app has let go of is not the app's. */
    assert(ls_mixrf_packets(76, 0xe7e7e7, 8, true));
    ms += 3000;
    ls_mixrf_packet_t heard;
    assert(ls_mixrf_packet(0, &heard) && lap_mixrf_packet(0, &p) == 0);
    ls_mixrf_stop();
    end();
    assert(!hw().cc_owner && !hw().scan_owner && !hw().nfc_owner);          /* the rest ends with the app */
}

static void ownership(void) {
    /* Whoever was first keeps it: REC, FIND, the MIXRF screen, lap_edges. */
    static const struct { ls_mixrf_owner_t who; uint8_t says; } HOLD[] = {
        {LS_MIXRF_OWNER_MONITOR, LAP_MIXRF_SCREEN}, {LS_MIXRF_OWNER_REC, LAP_MIXRF_REC}, {LS_MIXRF_OWNER_FIND, LAP_MIXRF_FIND},
        {LS_MIXRF_OWNER_FIND_2, LAP_MIXRF_FIND}, {LS_MIXRF_OWNER_APP, LAP_MIXRF_APP}};
    session(LAP_CAP_RADIO_RX);
    ls_mixrf_start();
    for (unsigned i = 0; i < sizeof(HOLD) / sizeof(HOLD[0]); i++) {
        assert(ls_mixrf_receive_owned(HOLD[i].who, true, 315000000) && ls_mixrf_scan_owned(HOLD[i].who, true));
        assert(lap_mixrf_sweep(433000000, 50000, 8, NULL) == LAP_RX_EBUSY && lap_mixrf_listen(433920000, true, NULL) == LAP_RX_EBUSY);
        assert(lap_mixrf_activity() == LAP_RX_EBUSY && lap_mixrf_packets(76, 1, 8, true) == LAP_RX_EBUSY);
        lap_mixrf_stop(LAP_MIXRF_ALL);
        lap_mixrf_status_t s = status();
        assert(hw().cc_owner == HOLD[i].who && hw().scan_owner == HOLD[i].who && hw().frequency == 315000000);
        assert(!s.mine && s.owner[0] == HOLD[i].says && s.owner[1] == HOLD[i].says && s.owner[2] == LAP_MIXRF_FREE);
        ls_mixrf_release(HOLD[i].who, LS_MIXRF_SUBGHZ | LS_MIXRF_24G);
    }
    assert(ls_mixrf_nfc_auto(true) && lap_mixrf_nfc(true) == LAP_RX_EBUSY && status().owner[2] == LAP_MIXRF_SCREEN);
    ls_mixrf_stop();
    /* And the other way round: nobody takes the app's. */
    assert(lap_mixrf_sweep(433000000, 50000, 8, NULL) == 0 && lap_mixrf_activity() == 0 && lap_mixrf_nfc(true) == 0);
    ls_mixrf_stop();
    assert(!ls_mixrf_listen(433920000, true, (ls_mixrf_profile_t){false, 650, 3800}) && !ls_mixrf_scan(true) && !ls_mixrf_nfc_auto(true));
    assert(!ls_mixrf_receive_owned(LS_MIXRF_OWNER_APP, true, 433920000));
    assert(status().mine == LAP_MIXRF_ALL);

    /* A second app (a service, say) waits until the first has let go. */
    ls_lap_instance_t *first = ls_lap_instance_current(), *second = ls_lap_instance_new();
    assert(second);
    ls_lap_api_callback(false);
    assert(ls_lap_instance_select(second));
    session(LAP_CAP_RADIO_RX);
    lap_mixrf_level_t l;
    assert(lap_mixrf_listen(433920000, false, NULL) == LAP_RX_EBUSY && lap_mixrf_nfc(false) == LAP_RX_EBUSY);
    assert(status().owner[0] == LAP_MIXRF_APP && !status().mine && lap_mixrf_level(0, &l) == 0);
    lap_mixrf_stop(LAP_MIXRF_ALL);              /* not its to stop */
    end();                                  /* nor to end */
    assert(ls_lap_instance_select(first));
    ls_lap_api_callback(true);
    assert(status().mine == LAP_MIXRF_ALL);
    ls_lap_sys_hide();                      /* a service hidden keeps its radios */
    assert(status().mine == LAP_MIXRF_ALL);
    lap_mixrf_stop(LAP_MIXRF_ALL);
    assert(!status().mine);
    ls_lap_api_callback(false);
    assert(ls_lap_instance_select(second));
    session(LAP_CAP_RADIO_RX);
    assert(lap_mixrf_listen(433920000, false, NULL) == 0 && status().mode[0] == LAP_MIXRF_LISTEN);
    end();
    assert(!hw().cc_owner && ls_lap_instance_select(first));
    ls_lap_api_callback(true);
    assert(ls_lap_instance_delete(second));
    end();
}

static void keyboard(void) {
    ls_mixrf_sim_reset();
    session(LAP_CAP_RADIO_RX);
    assert(!status().ready && !status().present);
    ls_mixrf_sim_command("mixrf=wait");     /* the probe takes its time */
    assert(lap_mixrf_activity() == LAP_RX_EAGAIN && lap_mixrf_nfc(true) == LAP_RX_EAGAIN);
    ls_mixrf_sim_command("mixrf=none");
    ls_mixrf_start();
    assert(lap_mixrf_activity() == LAP_RX_ENODEV && status().ready && !status().present);
    ls_mixrf_sim_command("mixrf=");         /* put on: found again within two seconds */
    ms += 2000;
    assert(lap_mixrf_activity() == 0 && status().present == LAP_MIXRF_ALL);
    ls_mixrf_sim_command("mixrf=none");     /* pulled off while running */
    assert(!status().mine && !hw().scan_owner);
    end();
    ls_mixrf_sim_reset();
}

int main(void) {
    ls_lap_api_host_clock = clock_ms;
    permission(); limits(); reads(); ownership(); keyboard();
    puts("PASS lap_mixrf: permission, limits, reads, ownership, keyboard");
    return 0;
}
