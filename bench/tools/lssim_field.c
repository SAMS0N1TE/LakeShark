#include "ls_field.h"
#include "ls_rid.h"
#pragma weak ls_rid_advert            /* the smaller test programs link this file without Remote ID */
#include "p25_acquisition.h"
#include "esp_timer.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static ls_field_state_t s;
static bool s_labs_direct, s_falls_direct, s_record_session;
static ls_journal_entry_t entry;
bool ls_field_start(void)
{
    if (s.ready) return true;
    s.ready = true;
    s.config = (ls_lora_cfg_t){.freq_hz=910525000, .sf=7, .bw_hz=125000, .cr=5, .power_dbm=10, .preamble=16, .sync_word=0x12, .crc_on=true};
    s.fsk = (ls_fsk_cfg_t){ .freq_hz = s.config.freq_hz, .bitrate = 1200,
        .deviation_hz = 4500, .bandwidth_hz = 11700, .sync_word = 0x7cd215d8u, .payload_bytes = 64 };
    s.sample = (ls_field_sample_t){.source=LS_FIELD_MESH, .gps_valid=true, .imu_valid=true, .radio_valid=true,
        .lat=28.2955, .lon=-81.3822, .heading=72, .rssi=-88, .frequency=910525000,
        /* Face up, as ls_imu reports it on the board: x and z reversed. */
        .imu={.ax=-.02, .ay=.06, .az=-.99, .gx=.3, .gy=-.2, .gz=.1, .mx=22, .my=31, .mz=-19, .mag_valid=true}};
    /* LSSIM_BARE=1: a board with a motion sensor and nothing else, no
       magnetometer, GPS or LoRa radio. 2: no motion sensor either. */
    const char *bare = getenv("LSSIM_BARE");
    if (bare && bare[0]) {
        s.sample.gps_valid = s.sample.radio_valid = s.sample.signal_valid = false;
        s.sample.lat = s.sample.lon = 0; s.sample.heading = NAN; s.sample.frequency = 0;
        s.sample.imu.mx = s.sample.imu.my = s.sample.imu.mz = 0; s.sample.imu.mag_valid = false;
        if (bare[0] == '2') { s.sample.imu_valid = false; memset(&s.sample.imu, 0, sizeof(s.sample.imu)); }
    }
    snprintf(s.sample.utc, sizeof(s.sample.utc), "2026-09-12T14:20:00Z");
    snprintf(s.status, sizeof(s.status), "Mesh keeps control until DIRECT is enabled");
    snprintf(s.storage, sizeof(s.storage), "Preview fixture | /sdcard/journal");
    entry = (ls_journal_entry_t){.id=1, .sample=s.sample, .saved=true};
    snprintf(entry.title, sizeof(entry.title), "Ridge trail / north overlook");
    snprintf(entry.text, sizeof(entry.text), "Mesh reception returned near the overlook. Clear sky and a steady GPS fix. Repeat this walk with the same antenna and compare the eastern path.\n\nThe radio sample, my position and all nine motion axes are attached to this note.");
    s.journal_count = 1;
    /* LSSIM_JOURNAL=<n> fills the journal with n entries, for a long list. */
    if (getenv("LSSIM_JOURNAL")) {
        const int n = atoi(getenv("LSSIM_JOURNAL"));
        if (n > 1) s.journal_count = n;
    }
    if (getenv("LSSIM_WALK")) s.journal_count = 6;
    if (getenv("LSSIM_LABS_PAGES")) {
        s.page_log_count = LS_FIELD_PAGES; s.pages = LS_FIELD_PAGES;
        for (int i = 0; i < LS_FIELD_PAGES; i++) {
            s.page_log[i].address = 1000 + i; s.page_log[i].baud = 1200;
            static const char *const DAY[4] = { "TABLE 14 READY AT THE FRONT DESK", "FORKLIFT 2 TO LOADING BAY 5", "ORDER 208 READY AT THE PASS", "GATE 3 LEFT OPEN, PLEASE CHECK THE YARD" };
            s.page_log[i].ts_us = esp_timer_get_time() - (40 + 95 * i) * 1000000LL;
            if (atoi(getenv("LSSIM_LABS_PAGES")) == 2) snprintf(s.page_log[i].text, sizeof(s.page_log[i].text), "%s", DAY[i % 4]);
            else snprintf(s.page_log[i].text, sizeof(s.page_log[i].text),
                     "CALL THE OFFICE ON ARRIVAL, AND REPORT THE NORTH GATE STATUS TODAY. TAILVISIBLE");
        }
    }
    for (int i = 0; i < LS_FIELD_BINS; i++) {
        s.trace[i] = -105 + sinf(i * .32f) * 9 + (i > 36 && i < 44 ? 30 : 0);
        s.spectrum[i] = -120 + 65 * expf(-powf((i - 31) / 4.0f, 2)) + 20 * expf(-powf((i - 49) / 6.0f, 2));
    }
    for (int i = 0; i < 36; i++) { s.bearing[i] = -85 + 20 * cosf(i * .17453f); s.bearing_count[i] = 3; }
    return true;
}
/* LSSIM_TURN=<deg/s> turns the board on the spot as the clock advances
   (-A), so FIND's sweep can be seen filling. */
float lssim_turn_deg(void)
{
    const char *e = getenv("LSSIM_TURN");
    return e ? (float)fmod(atof(e) * esp_timer_get_time() / 1e6, 360.0) : 0.0f;
}
/* LSSIM_RID_FLY=1: made-up drones that move, a report a second each, round
   28.54, -81.38, where the board then stands too. A comes in from the
   north-east and passes 90 m to the south-east of the board, B hovers, C
   circles, D leaves, E sends neither height nor pilot. */
#define FLY_LAT 28.54
#define FLY_LON (-81.38)
static void put32(uint8_t *p, int32_t v) { memcpy(p, &v, 4); }
static void put16(uint8_t *p, float m) { const uint16_t v = isfinite(m) ? (uint16_t)((m + 1000) * 2) : 0; memcpy(p, &v, 2); }
void lssim_rid_fly(void)
{
    static int64_t last;
    const int64_t now = esp_timer_get_time();
    if (!ls_rid_advert || !getenv("LSSIM_RID_FLY") || (last && now - last < 1000000)) return;
    last = now;
    const float t = (float)(now / 1000000 % 100000) - 120;
    static const float PILOT[5][2] = { { 420, 380 }, { -60, -330 }, { 560, 60 }, { -900, 700 }, { 0, 0 } };
    for (int i = 0; i < 5; i++) {
        float e = 0, n = 0, up = 60, deg = 0, v = 0;
        if (i == 0) { v = 9; deg = 225; const float m = 520 - v * t; e = m * .7071f + 64; n = m * .7071f - 64; up = 70; }
        if (i == 1) { e = -40 + sinf(t) * 1.5f; n = -210 + cosf(t * .7f) * 1.5f; up = 95; }
        if (i == 2) { v = 8; e = 520 + 70 * cosf(t * v / 70); n = 40 + 70 * sinf(t * v / 70); deg = fmodf(360 - t * v / 70 * 57.29578f, 360); if (deg < 0) deg += 360; up = 45; }
        if (i == 3) { v = 13; deg = 320; e = -500 - v * t * .643f; n = 600 + v * t * .766f; up = 115; }
        if (i == 4) { e = -260; n = -120; up = NAN; }
        const uint8_t mac[6] = { 1, 2, 3, 4, 6, (uint8_t)i };
        const int rssi = -45 - (int)(20 * log10f(1 + hypotf(e, n) / 40));
        uint8_t ad[31] = { 30, 0x16, 0xfa, 0xff, 0x0d, 0, 0x02, 0x12 };
        snprintf((char *)ad + 8, 20, "LS-DEMO-%03d", i + 1);
        ls_rid_advert(mac, 0, rssi, ad, sizeof(ad), now);
        memset(ad + 6, 0, 25);
        ad[6] = 0x12; ad[7] = (uint8_t)(0x20 | (deg >= 180 ? 2 : 0)); ad[8] = (uint8_t)fmodf(deg, 180); ad[9] = (uint8_t)(v * 4);
        put32(ad + 11, (int32_t)((FLY_LAT + n / 111195.0) * 1e7));
        put32(ad + 15, (int32_t)((FLY_LON + e / (111195.0 * cos(FLY_LAT * .0174532925))) * 1e7));
        put16(ad + 21, up + 3); put16(ad + 23, up);
        if (i == 4) ad[21] = ad[22] = 0;
        ls_rid_advert(mac, 0, rssi, ad, sizeof(ad), now);
        if (i == 4) continue;
        memset(ad + 6, 0, 25); ad[6] = 0x42;
        put32(ad + 8, (int32_t)((FLY_LAT + PILOT[i][1] / 111195.0) * 1e7));
        put32(ad + 12, (int32_t)((FLY_LON + PILOT[i][0] / (111195.0 * cos(FLY_LAT * .0174532925))) * 1e7));
        ad[16] = 1; put16(ad + 24, 3);
        ls_rid_advert(mac, 0, rssi, ad, sizeof(ad), now);
    }
}
void ls_field_sample_snapshot(ls_field_sample_t *out)
{
    ls_field_start();
    if (!out) return;
    *out = s.sample; out->time_us = esp_timer_get_time();
    if (getenv("LSSIM_RID_FLY")) { out->lat = FLY_LAT; out->lon = FLY_LON; }
    if (getenv("LSSIM_RID_NOFIX")) out->gps_valid = false;
    double la, lo;            /* the same place the GPS app is told to stand on */
    if (getenv("LSSIM_GPS_AT") && sscanf(getenv("LSSIM_GPS_AT"), "%lf,%lf", &la, &lo) == 2) { out->lat = la; out->lon = lo; }
    const char *quality = getenv("LSSIM_COMPASS_QUALITY");
    if (quality) {
        const bool disturbed = !strcmp(quality, "DISTURBED");
        const float ut = disturbed ? 16.5f : 52.6f, dip = (disturbed ? 4 : 66)*0.017453293f;
        out->imu = (ls_imu_sample_t){ .az=-1, .mx=-ut*cosf(dip), .mz=ut*sinf(dip), .mag_valid=true };
        out->time_us = out->time_us / 50000 * 50000;
    }
    const float a = -lssim_turn_deg() * 0.01745329f, c = cosf(a), n = sinf(a);
    const float mx = out->imu.mx, my = out->imu.my;
    out->imu.mx = mx * c - my * n; out->imu.my = mx * n + my * c;
}
/* What the chip's pager engine has counted, for a screen test to set. */
void lssim_field_pager(uint32_t rx, uint32_t pages) { s.rx = rx; s.pages = pages; }
/* LSSIM_LABS_AIR=1: a fresh compass sample, and a packet a second while a
   packet lab has the radio. */
static void labs_air(void)
{
    static int64_t last;
    static const char *const SAY[4] = { "relay 3 battery 87%", "gate open 14:02", "temp 61.4F hum 40", "ack 118" };
    const int64_t now = esp_timer_get_time();
    s.sample.time_us = now;
    if (!s.direct || (s.mode != LS_LAB_PACKETS && s.mode != LS_LAB_GFSK) || now - last < 1000000) return;
    last = now;
    const char *t = SAY[s.rx % 4];
    s.packet[0] = 0x15; s.packet[1] = (uint8_t)(0xA0 + s.rx % 3); s.packet[2] = (uint8_t)s.rx;
    snprintf((char *)s.packet + 3, sizeof(s.packet) - 3, "%s", t);
    s.packet_len = 3 + (int)strlen(t);
    s.detection_count = 1;
    s.detections[0] = (ls_field_detection_t){ .observed_us = now, .frequency = s.config.freq_hz, .rssi = -72.0f - (float)(s.rx * 17 % 40), .snr = s.mode == LS_LAB_GFSK ? NAN : 8.5f - (float)(s.rx % 7) };
    s.rx++;
}
void ls_field_snapshot(ls_field_state_t *out) { ls_field_start(); if (getenv("LSSIM_LABS_AIR")) labs_air(); s.sequence = (uint32_t)(esp_timer_get_time() / 100000); if (out) *out = s; }
bool ls_field_direct(bool on) { s_labs_direct = on; if (!on) s_falls_direct = false; s.requested = s.direct = s_labs_direct || s_falls_direct; snprintf(s.status, sizeof(s.status), "%s", s.direct ? "Direct control; mesh paused" : "Mesh control restored"); return true; }
bool ls_field_direct_falls(bool on) { s_falls_direct = on; s.requested = s.direct = s_labs_direct || s_falls_direct; return true; }
bool ls_field_owned(void) { return s.direct; }
bool ls_field_configure(const ls_lora_cfg_t *cfg) { s.config = *cfg; return true; }
/* The FSK demodulator's own parameters, for GFSK and POCSAG. */
bool ls_field_configure_fsk(const ls_fsk_cfg_t *cfg) { s.fsk = *cfg; return true; }
bool ls_field_mode(ls_lab_mode_t mode) { s.mode = mode; return true; }
bool ls_field_spectrum_span(uint32_t lo_hz, uint32_t hi_hz) { s.span_lo_hz = lo_hz; s.span_hi_hz = lo_hz ? hi_hz : 0; return true; }
void lssim_field_calibration(int step, int hold, bool failed)
{
    s.calibration_step = (uint8_t)step; s.calibration_hold = (uint8_t)hold;
    s.calibration_aligned = hold > 0; s.calibration_failed = failed;
    s.calibrating = step < 6 || failed;
    if (step == 6 && !failed) s.calibrated = s.calibration_saved = true;
}
bool ls_field_calibrate(int action)
{
    if (action == 0) {
        const char *fixture = getenv("LSSIM_CAL_STEP");
        int step=fixture?atoi(fixture):0;
        if(step<0 || step>6)step=0;
        lssim_field_calibration(step,fixture?11:0,false);
    } else if(action == 2) s.calibrating=false;
    return true;
}
bool ls_field_calibrating(void) { return s.calibrating; }
bool ls_field_clear_plot(void) { memset(s.bearing_count, 0, sizeof(s.bearing_count)); for (int i = 0; i < LS_FIELD_BINS; i++) s.trace[i] = s.spectrum[i] = -140; return true; }
bool ls_field_transmit(const char *text) { (void)text; s.tx++; return s.direct; }
bool ls_field_source(ls_field_source_t source) { if(s.recording && source != s.sample.source) return false; s.sample.source = source; s.sample.radio_valid = source > LS_FIELD_NONE && source < LS_FIELD_CC1101; return true; }
const char *ls_field_source_name(ls_field_source_t source) { static const char *const names[] = {"NOTES ONLY","MESH","LORA LABS","RTL","CC1101","NRF24","NFC","WI-FI","BLUETOOTH","HACKRF"}; return source >= 0 && source < LS_FIELD_SOURCES ? names[source] : "UNKNOWN"; }
bool ls_field_recording(void) { return s.recording; }
bool ls_field_record_source(ls_field_source_t source, bool on) { if (s.recording && (!s_record_session || source != s.sample.source)) return false; s.sample.source = source; s.recording = s_record_session = on; return true; }
bool ls_field_record(bool on) { if (s.recording && s_record_session) return false; s_record_session = false; s.recording = on; return true; }
void ls_field_watch(bool on) { (void)on; }
bool ls_field_mark_lora(void) { return true; }
bool ls_field_mark_radio(const char *title,const char *text,ls_field_source_t source,uint32_t frequency,uint32_t count)
{ (void)source;(void)frequency;(void)count;return ls_field_note(0,title,text); }
bool ls_field_note(uint32_t id, const char *title, const char *text) { (void)id; snprintf(entry.title, sizeof(entry.title), "%s", title); snprintf(entry.text, sizeof(entry.text), "%s", text); return true; }
bool ls_field_entry(int index, ls_journal_entry_t *out)
{
    if (index < 0 || index >= s.journal_count) return false;
    *out = entry;
    if (getenv("LSSIM_WALK")) {                 /* a journal worth drawing: days, places, radios */
        static const struct { const char *t, *x, *utc; double lat, lon; int src; uint32_t f; float rssi; } W[] = {
            { "Ridge trail / north overlook", NULL, "2026-09-12T18:20:00Z", 28.3085, -81.3930, LS_FIELD_MESH, 910525000, -88 },
            { "Culvert under Route 9", "Dead spot. Nothing heard for two hundred steps, then the ridge node again.", "2026-09-12T17:42:00Z", 28.3023, -81.3889, LS_FIELD_MESH, 910525000, -117 },
            { "Parked at the trailhead", "Good fix, three nodes in view.", "2026-09-12T16:58:00Z", 28.2965, -81.3832, LS_FIELD_MESH, 910525000, -71 },
            { "Weather station by the barn", "Burst every 48 s, the same one as last week.", "2026-09-09T22:05:00Z", 28.2906, -81.3778, LS_FIELD_CC1101, 433920000, -62 },
            { "Tower on Pine Hill", "Control channel steady at the gate, gone behind the hill.", "2026-09-09T20:31:00Z", 28.2857, -81.3989, LS_FIELD_RTL, 855462500, -79 },
            { "Pager carrier, fire house", NULL, "2026-09-03T13:12:00Z", 28.3034, -81.3744, LS_FIELD_RTL, 152007500, -55 },
        };
        const int k = index % 6;
        s.journal_count = 6;
        if (index >= 6) return false;
        out->id = 6u - (unsigned)k;
        snprintf(out->title, sizeof(out->title), "%s", W[k].t);
        if (W[k].x) snprintf(out->text, sizeof(out->text), "%s", W[k].x);
        snprintf(out->sample.utc, sizeof(out->sample.utc), "%s", W[k].utc);
        out->sample.lat = W[k].lat; out->sample.lon = W[k].lon; out->sample.source = (ls_field_source_t)W[k].src;
        out->sample.frequency = W[k].f; out->sample.rssi = W[k].rssi; out->sample.signal_valid = true;
        out->sample.heading = 40 + k * 55;
        return true;
    }
    if (index) { out->id = (uint32_t)index + 1; snprintf(out->title, sizeof(out->title), "Entry %02d", s.journal_count - index); }
    return true;
}
bool ls_field_provider(ls_field_source_t source, ls_field_provider_t provider) { (void)source; (void)provider; return true; }

/* The IQ probe the P25 SIGNAL panel reads. Every screen target that compiles
   scr_p25.c needs one; ls_sim_set_clipping() lets a test drive it. */
static uint32_t s_acq_pairs, s_acq_clipped;

void ls_sim_set_clipping(int percent)
{
    /* 5000 pairs is 10000 components, so a whole percent is a whole number
       of samples and the panel's integer division gives back what was set. */
    s_acq_pairs   = 5000;
    s_acq_clipped = (uint32_t)(100u * (unsigned)percent);
}

void p25_get_acquisition_status(p25_acquisition_status_t *out)
{
    if (!out) return;
    memset(out, 0, sizeof(*out));
    out->iq.sampled_pairs      = s_acq_pairs;
    out->iq.clipped_components = s_acq_clipped;
}
bool ls_field_compass_cal(ls_compass_cal_t *out)
{
    const char *quality = getenv("LSSIM_COMPASS_QUALITY");
    if (!quality || !strcmp(quality, "UNCALIBRATED")) return false;
    if (out) *out = (ls_compass_cal_t){ .radius=52.6f };
    return true;
}
bool ls_field_compass_learnt(float corr[3], float *sigma_deg)
{
    if (corr) corr[0] = corr[1] = corr[2] = 0;
    if (sigma_deg) *sigma_deg = NAN;
    return false;
}
void ls_field_compass_learn(int action) { (void)action; }
void ls_field_compass_learn_report(void) {}

void ls_field_compass_snapshot(ls_field_sample_t *out, ls_imu_sample_t *raw)
{
    ls_field_sample_snapshot(out); if (raw) *raw = out->imu;
}
void ls_field_compass_reference(float ut, float dip) { (void)ut; (void)dip; }
static ls_field_packet_fn s_packet_sink;
void ls_field_packet_sink(ls_field_packet_fn fn) { s_packet_sink = fn; }
bool lssim_field_packet(const uint8_t *data, int len, float rssi, float snr)
{
    if (!s_packet_sink) return false;
    s_packet_sink(data, len, rssi, snr);
    return true;
}
