#define LAP_TARGET_API_24 1
#include "lakeshark_app.h"
#include "lakeshark_ui.h"
#include <stdio.h>
#include <string.h>

#define CHANNELS 13
#define ATTR(fg) LAP_ATTR((fg), LAP_BLACK)

static const uint64_t first_hz = 2412000000ull;
static const uint32_t step_hz = 5000000u;
static int handle, error, selected;
static int plot_width, channel_row;
static unsigned next_channel, sweeps;
static uint32_t dropped, session_drops;
static bool timed, latest_timed, simulated, held, gap;
static lap_packet_meta_t pending[CHANNELS], latest[CHANNELS];

static void close_scan(void)
{
    if (handle > 0) lap_scan_stop(handle);
    handle = 0;
    next_channel = 0;
    gap = true;
}

static void open_scan(void)
{
    lap_radio_info_t radios[LAP_RADIOS_MAX];
    const int count = lap_radio_list(radios, LAP_RADIOS_MAX);
    int radio = -1;
    error = LAP_RX_ENODEV;
    held = false;
    for (int i = 0; i < count; ++i) {
        if (!radios[i].present) continue;
        if (radios[i].kind == LAP_RADIO_KIND_LR2021) { radio = i; break; }
        if (radios[i].kind == LAP_RADIO_KIND_SIM) radio = i;
    }
    if (radio < 0) return;
    simulated = radios[radio].kind == LAP_RADIO_KIND_SIM;
    static lap_scan_config_t scan;
    memset(&scan, 0, sizeof(scan));
    scan.size = sizeof(scan);
    scan.version = LAP_SCAN_VERSION_TIMED_PEAKS;
    scan.radio = radio;
    scan.count = CHANNELS;
    scan.dwell_ms = 2;
    scan.squelch_tenths_dbm = INT16_MIN;
    scan.receiver = (lap_packet_config_t){.size=sizeof(scan.receiver), .version=1,
        .frequency_hz=first_hz, .modulation=LAP_MOD_LORA, .bandwidth_hz=62500,
        .sf=7, .coding_rate=5, .preamble=8, .sync_word=0x12};
    for (unsigned i = 0; i < CHANNELS; ++i) scan.frequencies[i] = first_hz + i * step_hz;
    handle = lap_scan_start(&scan);
    if (handle == LAP_RX_EINVAL) {
        scan.version = LAP_SCAN_VERSION_PEAKS;
        handle = lap_scan_start(&scan);
    }
    error = handle > 0 ? 0 : handle;
    timed = scan.version == LAP_SCAN_VERSION_TIMED_PEAKS;
    session_drops = 0;
}

static void enter(void)
{
    handle = selected = 0;
    next_channel = sweeps = dropped = 0;
    gap = held = simulated = latest_timed = false;
    open_scan();
}

static void collect(void)
{
    lap_scan_status_t status = {0};
    if (handle <= 0) return;
    const int rc = lap_scan_status(handle, &status);
    if (rc < 0 || status.state == LAP_IO_FAILED || status.state == LAP_IO_DONE) {
        error = rc < 0 ? rc : status.error ? status.error : LAP_RX_ENODEV;
        close_scan();
        return;
    }
    lap_packet_meta_t m;
    if (status.dropped != session_drops) {
        dropped += status.dropped - session_drops;
        session_drops = status.dropped;
        next_channel = 0;
        gap = true;
        /* Buffered reports can precede the missing reports. Resume at a fresh sweep. */
        for (int n = 0; n < 16 && lap_scan_next(handle, &m) == 1; ++n) {}
        return;
    }
    for (int n = 0; n < 32 && lap_scan_next(handle, &m) == 1; ++n) {
        if (m.sequence >= CHANNELS || m.frequency_hz != first_hz + m.sequence * step_hz ||
            !m.length || m.rssi_tenths_dbm == INT16_MIN || (m.flags & (LAP_DATA_REPLAY | LAP_DATA_GAP))) {
            next_channel = 0;
            gap = true;
            continue;
        }
        if (m.sequence != next_channel) {
            next_channel = 0;
            gap = true;
            if (m.sequence != 0) continue;
        }
        pending[next_channel++] = m;
        if (next_channel == CHANNELS) {
            float levels[CHANNELS];
            for (unsigned i = 0; i < CHANNELS; ++i) levels[i] = pending[i].rssi_tenths_dbm / 10.0f;
            lap_wf_line_t line = {.center_hz=2442000000ull, .span_hz=65000000u,
                                  .floor_db=-110, .top_db=-60, .gap=gap};
            if (lap_wf_push(levels, CHANNELS, &line)) {
                memcpy(latest, pending, sizeof(latest));
                latest_timed = timed;
                ++sweeps;
                gap = false;
            }
            next_channel = 0;
        }
    }
}

static const char *problem(void)
{
    switch (error) {
    case LAP_RX_ENODEV: return "LR2021 unavailable";
    case LAP_RX_EBUSY: return "LR2021 in use";
    case LAP_RX_EACCES: return "Radio access denied";
    default: return "Peak scan unavailable";
    }
}

/* What gets it going again: a stuck line always says where the way out is. */
static const char *way_out(void)
{
    switch (error) {
    case LAP_RX_ENODEV: return "Needs the LR2021 (LoRa socket). RETRY looks again.";   /* 50: fits the hand */
    case LAP_RX_EBUSY: return "RADIOS on the top bar frees it, then RETRY.";
    case LAP_RX_EACCES: return "Reinstall WIFI ENERGY and allow RADIO RX.";
    default: return "RETRY tries again.";
    }
}

static const char *scan_state(void)
{
    return error ? "OFF" : held ? "HOLD" : "LIVE";
}

static void report_peak(void)
{
    const char *source = simulated ? "SIM" : "LR2021";
    if (!sweeps) {
        lap_log("wifi_energy src=%s state=%s sweep=0 drops=%lu ch=%d", source, scan_state(),
                (unsigned long)dropped, selected+1);
        return;
    }
    const lap_packet_meta_t *p = &latest[selected];
    const unsigned width = latest_timed && p->peak_read_us != UINT16_MAX ? (unsigned)p->peak_read_us + 1 : 0;
    lap_log("wifi_energy src=%s state=%s sweep=%u drops=%lu ch=%d db10=%d reads=%u t_us=%llu width_us=%u",
            source, scan_state(), sweeps, (unsigned long)dropped, selected+1, p->rssi_tenths_dbm,
            (unsigned)p->length, (unsigned long long)p->timestamp_us, width);
}

static void draw(void)
{
    collect();
    const int w = lap_cols(), h = lap_rows();
    const int buttons = lap_ui_keys_rows(3), key_y = h - buttons;
    const int detail = key_y - 5, graph_y = 3, graph_h = detail - graph_y - 2;
    plot_width = w - 4;
    channel_row = detail - 1;
    lap_clear(ATTR(LAP_WHITE));
    char line[80];
    snprintf(line, sizeof(line), "WIFI ENERGY   %s  %s", simulated ? "SIM" : "LR2021", scan_state());
    lap_put_str(1, 0, line, LAP_UI_TEXT);
    lap_put_str(1, 1, "CH 1-13   62.5 kHz per center", LAP_UI_DIM);
    if (sweeps && graph_h >= 3) {
        lap_wf_draw(1, graph_y, w-2, graph_h, LAP_WF_MINI);
        /* The shared app waterfall uses a dBFS axis. Our feed is register RSSI. */
        lap_put_str(2, graph_y+1, "dBm ", ATTR(LAP_CYAN));
    }
    else if (error) {
        lap_put_str(1, graph_y, problem(), ATTR(LAP_UI_WARN));
        lap_put_str(1, graph_y+1, way_out(), LAP_UI_DIM);
    }
    else lap_put_str(1, graph_y, held ? "Paused: RESUME scans again" : "Waiting for a complete sweep", LAP_UI_DIM);
    if (detail >= 4) {
        lap_hline(1, detail-2, w-2, '-', LAP_UI_FAINT);
        lap_put_str(1, detail-2, " SELECT CHANNEL ", LAP_UI_DIM);
        for (int i = 0; i < CHANNELS; ++i) {
            if (w < 39 && i != selected && i != 0 && i != 5 && i != 10 && i != 12) continue;
            int x = 2 + ((2*i+1)*(w-4))/(2*CHANNELS);
            snprintf(line, sizeof(line), "%d", i+1);
            lap_put_str(x-(i+1 >= 10), detail-1, line, i == selected ? ATTR(LAP_UI_VALUE) : LAP_UI_DIM);
        }
        const lap_packet_meta_t *p = &latest[selected];
        snprintf(line, sizeof(line), "CH %d   %u MHz", selected+1, 2412u + 5u*selected);
        lap_put_str(1, detail, line, ATTR(LAP_UI_VALUE));
        if (sweeps) {
            const int db10 = p->rssi_tenths_dbm, mag = db10 < 0 ? -db10 : db10;
            snprintf(line, sizeof(line), "Peak %s%d.%d dBm   %u reads", db10 < 0 ? "-" : "", mag/10, mag%10, p->length);
            lap_put_str(1, detail+1, line, LAP_UI_TEXT);
            if (latest_timed && p->peak_read_us != UINT16_MAX)
                snprintf(line, sizeof(line), "Read window %u us", (unsigned)p->peak_read_us + 1);
            else snprintf(line, sizeof(line), "Read window unavailable");
            lap_put_str(1, detail+2, line, LAP_UI_DIM);
            uint64_t span = latest[CHANNELS-1].timestamp_us - latest[0].timestamp_us;
            snprintf(line, sizeof(line), "1-13 span %lu ms   Drops %lu", (unsigned long)(span/1000), (unsigned long)dropped);
            lap_put_str(1, detail+3, line, LAP_UI_DIM);
        }
        if (error && sweeps) lap_put_str(1, detail+4, problem(), ATTR(LAP_UI_WARN));
        else if (!error) {
            snprintf(line, sizeof(line), "%c  Sweeps %u", held ? '=' : "|/-\\"[sweeps%4], sweeps);
            lap_put_str(1, detail+4, line, ATTR(held ? LAP_WHITE : LAP_UI_LIVE));
        }
    }
    const lap_btn_t keys[] = {{"PREV CH", NULL, ',', false, false, false},
                              {"NEXT CH", NULL, '.', false, false, false},
                              {error ? "RETRY" : held ? "RESUME" : "HOLD", NULL, 'h', held, false, false}};
    lap_ui_keys(0, key_y, w, buttons, keys, 3, -1);
}

static bool key(lap_key_t k, char ch)
{
    if ((k == LAP_KEY_LEFT || k == LAP_KEY_RIGHT || ch == ',' || ch == '.') && lap_wf_marker_hz())
        lap_wf_key(LAP_KEY_CHAR, 'm');
    if (k == LAP_KEY_LEFT || ch == ',') selected = (selected+CHANNELS-1)%CHANNELS;
    else if (k == LAP_KEY_RIGHT || ch == '.') selected = (selected+1)%CHANNELS;
    else if (k == LAP_KEY_CHAR && ch == 'h') {
        if (handle > 0) { close_scan(); held = true; }
        else open_scan();
    } else if (k == LAP_KEY_CHAR && ch == 'q') {
        report_peak();
    } else return false;
    return true;
}

static bool touch(int col, int row)
{
    const int button = lap_ui_key_hit(col, row);
    if (button >= 0 && button < 3) return key(LAP_KEY_CHAR, ",.h"[button]);
    if (sweeps && row >= 3 && row < channel_row-1 && lap_wf_touch(col, row)) {
        const uint64_t hz = lap_wf_marker_hz();
        if (hz >= first_hz - step_hz/2 && hz < first_hz + (CHANNELS-1)*step_hz + step_hz/2)
            selected = (int)((hz + step_hz/2 - first_hz) / step_hz);
        return true;
    }
    if (plot_width > 0 && col >= 2 && col < 2+plot_width && row == channel_row) {
        if (lap_wf_marker_hz()) lap_wf_key(LAP_KEY_CHAR, 'm');
        selected = (col-2)*CHANNELS/plot_width;
        return true;
    }
    return false;
}

LAP_APP(.id="wifi_energy", .name="WIFI ENERGY", .sub="LR channel-center waterfall", .version="1.1.1",
        .author="LakeShark", .icon=LAP_ICON_WAVE, .color=LAP_CYAN, .flags=LAP_CAP_RADIO_RX,
        .enter=enter, .leave=close_scan, .draw=draw, .key=key, .touch=touch);
