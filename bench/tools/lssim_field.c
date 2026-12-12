#include "ls_field.h"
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
        .lat=43.20, .lon=-71.65, .heading=72, .rssi=-88, .frequency=910525000,
        /* Face up, as ls_imu reports it on the board: x and z reversed. */
        .imu={.ax=-.02, .ay=.06, .az=-.99, .gx=.3, .gy=-.2, .gz=.1, .mx=22, .my=31, .mz=-19, .mag_valid=true}};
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
    if (getenv("LSSIM_LABS_PAGES")) {
        s.page_log_count = LS_FIELD_PAGES; s.pages = LS_FIELD_PAGES;
        for (int i = 0; i < LS_FIELD_PAGES; i++) {
            s.page_log[i].address = 1000 + i; s.page_log[i].baud = 1200;
            snprintf(s.page_log[i].text, sizeof(s.page_log[i].text),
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
void ls_field_sample_snapshot(ls_field_sample_t *out)
{
    ls_field_start();
    if (!out) return;
    *out = s.sample; out->time_us = esp_timer_get_time();
    if (getenv("LSSIM_RID_NOFIX")) out->gps_valid = false;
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
void ls_field_snapshot(ls_field_state_t *out) { ls_field_start(); s.sequence = (uint32_t)(esp_timer_get_time() / 100000); if (out) *out = s; }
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
