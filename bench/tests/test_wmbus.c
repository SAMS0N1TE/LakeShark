/* LS_TEST_SOURCES: ls_wmbus.c, experiments/exp_wmbus.c and app-sdk's
   lap_meter.c: METERS' European store and its receiver on a faked LoRa chip -
   the radio settings of each mode, finding the frame size, grouping by the
   whole address, frames taken for an older size, and the radio let go. */

#include "ls_test.h"

#include "ls_wmbus.h"
#include "ls_experiments.h"
#include "ls_lora.h"
#include "esp_timer.h"

#include <stdio.h>
#include <string.h>

void ls_shim_time_advance(int64_t us);

/* Bytes after sync, one frame a mode (test_meter_rx.c has the same ones):
   maker XQZ, water, encrypted, ID 00000000. */
static const char *const WIRE[] = {
    "55a965655a99695955555555555555555556556aaa66a5996a995555555555555966956a5a66",
    "5b271c2e668e59659659659658d593a59d264e6596596596399b132d90",
    "0e443a62000000000107f5ca7a000000258735",
    "10443a620000000001077a00000025073d",
};
static const unsigned PROBE[] = { 24, 18, 12, 1 };
static const unsigned FULL[] = { 38, 29, 19, 17 };

static unsigned from_hex(uint8_t *out, const char *hex)
{
    unsigned n = 0, v;
    for (; *hex && sscanf(hex, "%2x", &v) == 1; hex += 2) out[n++] = (uint8_t)v;
    return n;
}

/* ------------------------------------------------------- the faked radio -- */

static bool s_open;
static int s_begins, s_ends, s_receives;
static ls_fsk_cfg_t s_cfg;
static uint8_t s_air[256];
static int s_air_n;                 /* a frame waiting, 0 none */
static esp_err_t s_begin_err = ESP_OK, s_rssi_err = ESP_OK;
static uint32_t s_caps = LS_LORA_CAP_FSK;

uint32_t ls_lora_caps(void) { return s_caps; }
uint32_t ls_lora_fsk_bw_snap(uint32_t hz) { return hz + 1; }
esp_err_t ls_lora_fsk_begin(const ls_fsk_cfg_t *cfg)
{
    LS_CHECK(!s_open);
    if (s_begin_err != ESP_OK) return s_begin_err;
    s_begins++;
    s_cfg = *cfg;
    s_open = true;
    return ESP_OK;
}
esp_err_t ls_lora_fsk_end(void) { LS_CHECK(s_open); s_ends++; s_open = false; return ESP_OK; }
esp_err_t ls_lora_fsk_receive(void) { s_receives++; return ESP_OK; }
int ls_lora_fsk_poll(uint8_t *buf, size_t size, float *rssi)
{
    LS_CHECK(s_open);
    if (!s_air_n) return 0;
    const int n = s_cfg.payload_bytes;      /* a fixed length, whatever was sent */
    LS_CHECK((size_t)n <= size);
    memcpy(buf, s_air, (size_t)n);
    s_air_n = 0;
    *rssi = -76.3f;
    return n;
}
esp_err_t ls_lora_rssi_inst(float *dbm) { *dbm = -102.4f; return s_rssi_err; }

static void send(int profile)
{
    memset(s_air, 0, sizeof(s_air));
    s_air_n = (int)from_hex(s_air, WIRE[profile]);
}
static void tick(void) { ls_shim_time_advance(20000); exp_wmbus.poll(); }

/* ----------------------------------------------------------------- store -- */

static lsw_store_t S;

static lsw_event_t frame_from(uint8_t serial)
{
    lsw_event_t ev = { .kind = LSW_FRAME, .meta = { .maker = "XQZ", .type = 7 } };
    ev.address.bytes[2] = serial;
    return ev;
}

LS_CASE(store_groups_and_orders)
{
    lsw_reset(&S, LAP_METER_CA);
    lsw_event_t a = frame_from(1), b = frame_from(2);
    b.address.bytes[5] = 0x55;              /* the shown digits may match; the address does not */
    lsw_file(&S, &a, -700, 10);
    lsw_file(&S, &b, -800, 11);
    lsw_file(&S, &a, -710, 12);
    LS_EQ_INT(S.count, 2);
    LS_EQ_INT(S.good, 3);
    LS_EQ_INT(S.m[0].address.bytes[2], 1);   /* last heard first */
    LS_EQ_INT(S.m[0].frames, 2);
    LS_EQ_INT(S.m[0].last_s, 12);
    LS_EQ_INT(S.m[0].samples, 2);
    LS_EQ_INT(S.m[0].hist[0], -700);
    LS_EQ_INT(S.m[0].hist[1], -710);
    LS_EQ_INT(S.m[1].frames, 1);
    for (int i = 0; i < LSW_HIST; i++) lsw_file(&S, &a, (int16_t)(-600 - i), 13 + i);
    LS_EQ_INT(S.m[0].samples, LSW_HIST);
    LS_EQ_INT(S.m[0].hist[0], -600);
    LS_EQ_INT(S.m[0].hist[LSW_HIST - 1], -600 - (LSW_HIST - 1));
    lsw_file(&S, &a, LSW_NO_RSSI, 40);      /* a frame without a level is still a frame */
    LS_EQ_INT(S.m[0].hist[LSW_HIST - 1], -600 - (LSW_HIST - 1));
    LS_EQ_INT(S.m[0].rssi, LSW_NO_RSSI);
}

LS_CASE(store_full_drops_the_quietest)
{
    lsw_reset(&S, LAP_METER_T);
    for (int i = 0; i < LSW_MAX; i++) { lsw_event_t e = frame_from((uint8_t)i); lsw_file(&S, &e, -700, i); }
    lsw_event_t again = frame_from(0), extra = frame_from(200);
    lsw_file(&S, &again, -700, 100);        /* the oldest speaks up, so 1 is now the quietest */
    lsw_file(&S, &extra, -700, 101);
    LS_EQ_INT(S.count, LSW_MAX);
    LS_EQ_INT(S.m[0].address.bytes[2], 200);
    LS_EQ_INT(S.m[1].address.bytes[2], 0);
    for (int i = 0; i < S.count; i++) LS_CHECK(S.m[i].address.bytes[2] != 1);
}

LS_CASE(read_refuses_what_does_not_fit)
{
    uint8_t f[64];
    lsw_event_t ev;
    const unsigned n = from_hex(f, WIRE[LAP_METER_CA]);
    lsw_read(LAP_METER_CA, n, f, n, &ev);
    LS_EQ_INT(ev.kind, LSW_FRAME);
    LS_EQ_INT(ev.meta.security, LAP_METER_ENCRYPTED);
    f[n - 1] ^= 0x40;
    lsw_read(LAP_METER_CA, n, f, n, &ev);
    LS_EQ_INT(ev.kind, LSW_REJECTED);
    LS_EQ_INT(ev.meta.maker[0], 0);
    lsw_read(LAP_METER_CA, n, f, n - 1, &ev);
    LS_EQ_INT(ev.kind, LSW_NOTHING);
    f[0] = 0xFF;                            /* format B: a length byte alone, 256 on the air */
    lsw_read(LAP_METER_CB, 0, f, 1, &ev);
    LS_EQ_INT(ev.kind, LSW_TOO_LONG);
}

/* -------------------------------------------------------------- receiver -- */

LS_CASE(each_mode_finds_its_size_then_reads)
{
    static const uint32_t HZ[] = { 868300000u, 868950000u, 868950000u, 868950000u };
    static const uint32_t RATE[] = { 32768, 100000, 100000, 100000 };
    static const uint32_t SYNC[] = { 0x76960000, 0x543d0000, 0x543d54cd, 0x543d543d };
    char why[64] = "";
    for (int p = 0; p < LAP_METER_PROFILES; p++) {
        exp_wmbus_set_profile(p);
        LS_CHECK(exp_wmbus.start(why, sizeof(why)));
        LS_EQ_INT(s_cfg.freq_hz, HZ[p]);
        LS_EQ_INT(s_cfg.bitrate, RATE[p]);
        LS_EQ_INT(s_cfg.sync_word, SYNC[p]);
        LS_EQ_INT(s_cfg.sync_bits, p < LAP_METER_CA ? 16 : 32);
        LS_EQ_INT(s_cfg.deviation_hz, p < LAP_METER_CA ? 50000 : 45000);
        LS_EQ_INT(s_cfg.bandwidth_hz, (p ? 312000u : 187200u) + 1);   /* as the chip rounds it */
        LS_EQ_INT(s_cfg.payload_bytes, PROBE[p]);

        exp_wmbus_live_t v;
        send(p); tick();                    /* its length only: not a reading */
        exp_wmbus_live(&v);
        LS_EQ_INT(v.bytes, FULL[p]);
        LS_EQ_INT(v.good, 0);
        LS_EQ_INT(v.count, 0);
        tick();
        LS_EQ_INT(s_cfg.payload_bytes, FULL[p]);
        send(p); tick();
        exp_wmbus_live(&v);
        LS_EQ_INT(v.good, 1);
        LS_EQ_INT(v.rejected, 0);
        LS_EQ_INT(v.count, 1);
        uint32_t seq = UINT32_MAX;
        LS_CHECK(exp_wmbus_snapshot(&S, &seq));
        LS_CHECK(!exp_wmbus_snapshot(&S, &seq));
        LS_EQ_STR(S.m[0].meta.maker, "XQZ");
        LS_EQ_INT(S.m[0].rssi, -763);
        exp_wmbus.stop();
        LS_CHECK(!s_open);
    }
    LS_EQ_INT(s_begins, s_ends);
}

LS_CASE(a_key_mid_frame_does_not_mix_modes)
{
    char why[64];
    exp_wmbus_live_t v;
    exp_wmbus_set_profile(LAP_METER_CA);
    LS_CHECK(exp_wmbus.start(why, sizeof(why)));
    send(LAP_METER_CA); tick(); tick();
    send(LAP_METER_CA); tick();
    exp_wmbus_live(&v);
    LS_EQ_INT(v.count, 1);
    send(LAP_METER_CA);
    exp_wmbus_set_profile(LAP_METER_T);     /* pressed with a C frame waiting */
    tick();
    exp_wmbus_live(&v);
    LS_EQ_INT(v.profile, LAP_METER_T);
    LS_EQ_INT(v.count, 0);
    LS_EQ_INT(v.good, 0);
    LS_EQ_INT(v.bytes, 0);
    LS_EQ_INT(s_cfg.payload_bytes, PROBE[LAP_METER_T]);
    s_air_n = 0;
    exp_wmbus.stop();
}

LS_CASE(find_size_keeps_the_meters)
{
    char why[64];
    exp_wmbus_live_t v;
    exp_wmbus_set_profile(LAP_METER_T);
    LS_CHECK(exp_wmbus.start(why, sizeof(why)));
    send(LAP_METER_T); tick(); tick();
    send(LAP_METER_T); tick();
    exp_wmbus_find_size();
    tick();
    exp_wmbus_live(&v);
    LS_EQ_INT(v.bytes, 0);
    LS_EQ_INT(v.count, 1);
    LS_EQ_INT(s_cfg.payload_bytes, PROBE[LAP_METER_T]);
    exp_wmbus_clear();
    exp_wmbus_live(&v);
    LS_EQ_INT(v.count, 0);
    LS_EQ_INT(v.profile, LAP_METER_T);
    exp_wmbus.stop();
}

LS_CASE(noise_and_time_only_while_open)
{
    char why[64];
    exp_wmbus_live_t v;
    exp_wmbus_set_profile(LAP_METER_T);
    LS_CHECK(exp_wmbus.start(why, sizeof(why)));
    for (int i = 0; i < 100; i++) tick();   /* 2 s */
    exp_wmbus_live(&v);
    LS_CHECK(v.open);
    LS_EQ_INT(v.noise, -1024);
    LS_EQ_INT(v.listened_s, 2);
    s_rssi_err = ESP_ERR_INVALID_STATE;     /* out of receive: asked to listen again */
    const int asked = s_receives;
    for (int i = 0; i < 10; i++) tick();
    exp_wmbus_live(&v);
    LS_EQ_INT(v.noise, LSW_NO_RSSI);
    LS_CHECK(s_receives > asked);
    s_rssi_err = ESP_OK;
    exp_wmbus.stop();
    ls_shim_time_advance(60000000);
    exp_wmbus_live(&v);
    LS_CHECK(!v.open);
    LS_EQ_INT(v.noise, LSW_NO_RSSI);
    LS_EQ_INT(v.listened_s, 2);
}

LS_CASE(refusals)
{
    char why[64] = "";
    s_caps = LS_LORA_CAP_LORA;
    LS_CHECK(!exp_wmbus.start(why, sizeof(why)));
    LS_EQ_STR(why, "No FSK receiver on this chip");
    s_caps = LS_LORA_CAP_FSK;
    s_begin_err = ESP_FAIL;
    LS_CHECK(!exp_wmbus.start(why, sizeof(why)));
    LS_CHECK(strstr(why, "refused") != NULL);
    s_begin_err = ESP_OK;

    /* Refused while running, on the reopen: tried again a second later, not every poll. */
    exp_wmbus_live_t v;
    exp_wmbus_set_profile(LAP_METER_T);
    LS_CHECK(exp_wmbus.start(why, sizeof(why)));
    s_begin_err = ESP_FAIL;
    exp_wmbus_find_size();
    tick();
    exp_wmbus_live(&v);
    LS_CHECK(!v.open);
    s_begin_err = ESP_OK;
    const int begins = s_begins;
    tick();
    LS_EQ_INT(s_begins, begins);
    ls_shim_time_advance(1000000);
    tick();
    LS_EQ_INT(s_begins, begins + 1);
    exp_wmbus_live(&v);
    LS_CHECK(v.open);
    exp_wmbus.stop();
}
