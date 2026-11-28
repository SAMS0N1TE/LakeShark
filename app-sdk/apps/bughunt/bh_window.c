#include "bh_window.h"
#include "lakeshark_app.h"
#include "lakeshark_ui.h"
#include <stdio.h>
#include <string.h>

enum { WARM_MS = 2500, WINDOW_MS = 10000, DRAIN_MS = 1000, STATUS_MS = 1000, HISTORY = 40 };
enum { BIN_MS = 250, BINS = WINDOW_MS / BIN_MS, BLE_REPORT = 1 << 3 };
enum { DWELL_FAST_MS = 2, DWELL_STANDARD_MS = 20, WINDOW_BUTTONS = 4 };
typedef struct { uint32_t accepted, dropped; } ble_queue_t;
static const uint32_t hz[3] = {2402000000u, 2426000000u, 2480000000u};
static struct {
    bool visible, armed, drained, complete, drops_known, lr_drops_known;
    uint8_t addr[6], type;
    int lr, capture, scan, floor20[3];
    bool seeded[3];
    int history[3][HISTORY], history_count[3];
    uint32_t start, opened, last_status, ble_drops, ble_accepted, lr_drops;
    bool sampled_status;
    bool timing;
    int elapsed_ms, last_report_ms, lr_gap_ms;
    uint8_t seen[BINS], above_floor[BINS];
    ble_queue_t ble_base;
    unsigned hits[3], valid[3], reports, gap_ms, dwell_ms;
    /* The two BLE sources can deliver equal or delayed timestamps. Keep one
       bit per observed millisecond so order has no effect on the longest gap. */
    uint8_t delivered[(WINDOW_MS+7)/8], lr_closes[(WINDOW_MS+7)/8];
    const char *retry_error;
} w;
static struct previous_window {
    bool available, drops_known;
    unsigned reports, gap_ms, dwell_ms, lr_steps;
    int lr_gap_ms;
    uint32_t ble_drops;
} previous;

static bool ble_status(int capture, int scan, ble_queue_t *queue)
{
    if (capture > 0) {
        lap_capture_status_t s;
        if (lap_capture_status(capture, &s) || s.replay || s.reason != LAP_CAPTURE_RUNNING) return false;
        *queue = (ble_queue_t){s.frames, s.dropped};
        return true;
    }
    lap_operation_t s = {.size = sizeof(s), .version = 1};
    if (scan <= 0 || lap_ble_scan_status(scan, &s) || s.error || s.state != LAP_OPERATION_READY) return false;
    *queue = (ble_queue_t){s.transferred, s.dropped};
    return true;
}

static const char *start_window(const uint8_t addr[6], uint8_t type, int capture, int scan, unsigned dwell_ms)
{
    ble_queue_t baseline;
    if (!ble_status(capture, scan, &baseline)) return "RF window needs a live BLE source";
    lap_radio_info_t radios[LAP_RADIOS_MAX];
    int n = lap_radio_list(radios, LAP_RADIOS_MAX), index = -1;
    for (int i = 0; i < n; i++) {
        if (radios[i].kind == LAP_RADIO_KIND_LR2021) { index = i; break; }
    }
    if (index < 0) return "RF window needs an LR2021";

    static lap_scan_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.size = sizeof(cfg); cfg.version = LAP_SCAN_VERSION_PEAKS; cfg.radio = index;
    cfg.count = 3; cfg.dwell_ms = dwell_ms; cfg.squelch_tenths_dbm = INT16_MIN;
    cfg.receiver = (lap_packet_config_t){.size = sizeof(cfg.receiver), .version = 1,
        .frequency_hz = hz[0], .modulation = LAP_MOD_LORA, .bandwidth_hz = 500000,
        .sf = 7, .coding_rate = 5, .preamble = 8, .sync_word = 0x12};
    for (int i = 0; i < 3; i++) cfg.frequencies[i] = hz[i];
    int handle = lap_scan_start(&cfg);
    if (handle <= 0) return "LR2021 scanner unavailable";
    memset(&w, 0, sizeof(w));
    memcpy(w.addr, addr, sizeof(w.addr));
    w.type = type; w.lr = handle; w.visible = true; w.opened = lap_millis();
    w.last_status = w.opened;
    w.dwell_ms = dwell_ms;
    w.elapsed_ms = w.last_report_ms = w.lr_gap_ms = -1;
    w.capture = capture; w.scan = scan; w.ble_base = baseline;
    return NULL;
}

const char *bh_window_open(const uint8_t addr[6], uint8_t type, int capture, int scan)
{
    if (w.visible) return "Close the open RF window first";
    previous.available = false;
    return start_window(addr, type, capture, scan, DWELL_STANDARD_MS);
}

static void repeat_at(unsigned dwell_ms)
{
    if (!w.visible || w.lr > 0) return;
    struct previous_window prior = previous;
    if (w.complete) {
        prior = (struct previous_window){.available = true, .drops_known = w.drops_known,
            .reports = w.reports, .gap_ms = w.gap_ms, .dwell_ms = w.dwell_ms,
            .lr_steps = w.valid[0] + w.valid[1] + w.valid[2], .lr_gap_ms = w.lr_gap_ms, .ble_drops = w.ble_drops};
    }
    uint8_t addr[6];
    bool timing = w.timing;
    memcpy(addr, w.addr, sizeof(addr));
    const char *why = start_window(addr, w.type, w.capture, w.scan, dwell_ms);
    if (why) w.retry_error = why;
    else { previous = prior; w.timing = timing; }
}

void bh_window_repeat(void) { repeat_at(w.dwell_ms); }

void bh_window_other_dwell(void)
{
    repeat_at(w.dwell_ms == DWELL_STANDARD_MS ? DWELL_FAST_MS : DWELL_STANDARD_MS);
}

void bh_window_advert(const uint8_t addr[6], uint8_t type, uint64_t timestamp_us)
{
    const uint32_t at = (uint32_t)(timestamp_us / 1000);
    const uint32_t offset = at - w.start;
    if (w.lr > 0 && w.armed && timestamp_us && offset < WINDOW_MS &&
        type == w.type && !memcmp(addr, w.addr, sizeof(w.addr))) {
        w.reports++;
        w.seen[offset / BIN_MS] |= BLE_REPORT;
        if ((int)offset > w.last_report_ms) w.last_report_ms = (int)offset;
        if ((int)offset > w.elapsed_ms) w.elapsed_ms = (int)offset;
        w.delivered[offset / 8] |= (uint8_t)(1u << (offset % 8));
    }
}

bool bh_window_visible(void) { return w.visible; }
void bh_window_toggle_timing(void) { w.timing = !w.timing; }

void bh_window_log_status(void)
{
    if (!w.visible) return;
    const char *phase = "sampling";
    if (w.lr <= 0) phase = w.complete ? "complete" : "incomplete";
    else if (!w.armed) phase = "waiting";
    else if (w.elapsed_ms < 0) phase = "warmup";
    else if (w.elapsed_ms >= WINDOW_MS) phase = "drain";
    char ble[24] = "-", lr[12] = "-";
    if (w.drops_known)
        snprintf(ble, sizeof(ble), "%lu/%lu", (unsigned long)w.ble_accepted, (unsigned long)w.ble_drops);
    if (w.lr_drops_known)
        snprintf(lr, sizeof(lr), "%lu", (unsigned long)w.lr_drops);
    lap_log("rfwin phase=%s ms=%d owner=%u steps=%u,%u,%u q_ms=%ld ble=%s lr=%s",
            phase, w.elapsed_ms, w.reports, w.valid[0], w.valid[1], w.valid[2],
            w.sampled_status ? (long)(w.last_status - w.opened) : -1L, ble, lr);
}

void bh_window_close(void)
{
    if (w.lr > 0) lap_scan_stop(w.lr);
    w.lr = 0; w.visible = false;
    previous.available = false;
}

/* Arm from the LR clock before the caller drains buffered BLE events. */
void bh_window_poll_radio(void)
{
    if (w.lr <= 0) return;
    lap_packet_meta_t m = {.size = sizeof(m), .version = 1};
    for (int k = 0; k < 32 && lap_scan_next(w.lr, &m) > 0; k++) {
        int i = 0;
        while (i < 3 && m.frequency_hz != hz[i]) i++;
        if (i == 3 || !m.timestamp_us || m.rssi_tenths_dbm == INT16_MIN) continue;
        uint32_t at = (uint32_t)(m.timestamp_us / 1000);
        if (!w.armed) { w.start = at + WARM_MS; w.armed = true; }
        int32_t elapsed = (int32_t)(at - w.start);
        if (elapsed > w.elapsed_ms) w.elapsed_ms = elapsed > WINDOW_MS ? WINDOW_MS : elapsed;
        if (elapsed >= WINDOW_MS + DRAIN_MS) w.drained = true;
        if (elapsed >= WINDOW_MS) continue;
        /* Twentieths of a dB preserve the survey floor's 0.05 dB rise. */
        int sample = 2 * (int)m.rssi_tenths_dbm;
        if (!w.seeded[i] || sample < w.floor20[i]) w.floor20[i] = sample;
        else if (w.floor20[i] < sample) w.floor20[i]++;
        w.seeded[i] = true;
        if (elapsed >= 0) {
            w.valid[i]++;
            w.lr_closes[elapsed / 8] |= 1u << (elapsed % 8);
            int above = sample - w.floor20[i];
            w.seen[elapsed / BIN_MS] |= 1u << i;
            if (above >= 60) {
                w.hits[i]++;
                w.above_floor[elapsed / BIN_MS] |= 1u << i;
            }
            if (w.history_count[i] == HISTORY)
                memmove(w.history[i], w.history[i]+1, (HISTORY-1)*sizeof(int));
            else w.history_count[i]++;
            w.history[i][w.history_count[i]-1] = above;
        }
    }
}

/* Called after BLE polling so the last frame's queued reports are included. */
static void update_visit(void)
{
    uint32_t now = lap_millis();
    bool finishing = w.drained || now - w.opened >= 30000u;
    if (!finishing && now - w.last_status < STATUS_MS) return;
    w.last_status = now;
    w.sampled_status = true;
    lap_scan_status_t r = {.size = sizeof(r), .version = 1};
    ble_queue_t queue;
    bool ble_ok = ble_status(w.capture, w.scan, &queue);
    bool lr_ok = lap_scan_status(w.lr, &r) == 0;
    /* A queued scanner keeps its cumulative counters while waiting for the radio. */
    if (r.state == LAP_IO_QUEUED)
        lr_ok = lr_ok && (r.error == 0 || r.error == LAP_RX_EAGAIN);
    else
        lr_ok = lr_ok && !r.error && (r.state == LAP_IO_RUNNING || r.state == LAP_IO_DONE);
    w.drops_known = ble_ok && queue.dropped >= w.ble_base.dropped && queue.accepted >= w.ble_base.accepted;
    if (w.drops_known) {
        w.ble_drops = queue.dropped - w.ble_base.dropped;
        w.ble_accepted = queue.accepted - w.ble_base.accepted;
    }
    w.lr_drops_known = lr_ok;
    w.lr_drops = r.dropped;
    /* Compare observed closes inside the window. Leading and trailing time
       have only one endpoint. Rebuild on the status tick so late steps can
       split a previous gap, including one that crosses the millisecond wrap. */
    if (w.valid[0] + w.valid[1] + w.valid[2] >= 2) {
        int last = -1;
        w.lr_gap_ms = 0;
        for (unsigned byte = 0; byte < sizeof(w.lr_closes); byte++) {
            if (!w.lr_closes[byte]) continue;
            for (int bit = 0; bit < 8; bit++) {
                if (!(w.lr_closes[byte] & (1u << bit))) continue;
                int ms = (int)byte * 8 + bit;
                if (last >= 0 && ms - last > w.lr_gap_ms) w.lr_gap_ms = ms - last;
                last = ms;
            }
        }
    }
    if (!finishing) return;
    w.complete = w.drained && ble_ok && lr_ok && w.valid[0] && w.valid[1] && w.valid[2];
    if (w.complete) {
        unsigned last = 0;
        for (unsigned ms = 0; ms < WINDOW_MS; ms++) {
            if (!(w.delivered[ms/8] & (1u << (ms%8)))) continue;
            if (ms - last > w.gap_ms) w.gap_ms = ms - last;
            last = ms;
        }
        if (WINDOW_MS - last > w.gap_ms) w.gap_ms = WINDOW_MS - last;
    }
    lap_scan_stop(w.lr); w.lr = 0;
}

static void draw_timing(int left, int y, uint8_t cyan, uint8_t ink)
{
    /* Merge adjacent bins for narrower displays. Both radios keep one time axis. */
    int stride = lap_cols() - left < BINS + 8 ? 2 : 1;
    char line[72];
    snprintf(line, sizeof(line), "0-10 s   %d ms/cell", stride * BIN_MS);
    lap_put_str(left, y, line, cyan);
    static const char *const labels[] = {"BLE ", "2402", "2426", "2480"};
    for (int row = 0; row < 4; row++) {
        int pos = snprintf(line, sizeof(line), "%s [", labels[row]);
        unsigned mask = row ? 1u << (row-1) : BLE_REPORT;
        for (int b = 0; b < BINS; b += stride) {
            unsigned seen = 0, busy = 0;
            for (int j = 0; j < stride; j++) {
                seen |= w.seen[b+j];
                busy |= w.above_floor[b+j];
            }
            char c = ' ';
            if (b * BIN_MS <= w.elapsed_ms) c = '.';
            if (seen & mask) c = row ? '-' : '#';
            if (busy & mask) c = '*';
            line[pos++] = c;
        }
        line[pos++] = ']';
        line[pos] = 0;
        lap_put_str(left, y+1+row, line, row ? ink : cyan);
    }
    lap_put_str(left, y+5, "# BLE report   - LR step   * LR >= floor +3 dB", ink);
    lap_put_str(left, y+6, ". no reading    blank ahead of receiver time", ink);
    if (w.elapsed_ms >= 0) {
        if (w.last_report_ms >= 0)
            snprintf(line, sizeof(line), "At %d ms   last BLE report %d ms ago", w.elapsed_ms, w.elapsed_ms-w.last_report_ms);
        else
            snprintf(line, sizeof(line), "At %d ms   no selected BLE report", w.elapsed_ms);
        lap_put_str(left, y+7, line, cyan);
    }
    if (w.lr_gap_ms >= 0 && y+8 < lap_rows()-lap_ui_keys_rows(WINDOW_BUTTONS)) {
        snprintf(line, sizeof(line), "Longest LR step-close gap  %d ms", w.lr_gap_ms);
        lap_put_str(left, y+8, line, ink);
    }
}

void bh_window_frame(void)
{
    if (w.lr > 0) update_visit();
    lap_clear(LAP_ATTR(LAP_WHITE, LAP_BLACK));
    const uint8_t cyan = LAP_ATTR(LAP_CYAN | LAP_BRIGHT, LAP_BLACK);
    const uint8_t ink = LAP_ATTR(LAP_WHITE, LAP_BLACK);
    char line[72];
    int left = lap_cols() > 68 ? (lap_cols() - 64) / 2 : 1;
    lap_put_str(left, 0, "BUGHUNT / MINE RF WINDOW", cyan);
    snprintf(line, sizeof(line), "%02X:%02X:%02X:%02X:%02X:%02X  %s   LR dwell %u ms",
             w.addr[5], w.addr[4], w.addr[3], w.addr[2], w.addr[1], w.addr[0], w.type ? "random" : "public", w.dwell_ms);
    lap_put_str(left, 1, line, ink);
    if (previous.available) {
        snprintf(line, sizeof(line), "Prior %u ms LR: %u steps, max gap %d ms",
                 previous.dwell_ms, previous.lr_steps, previous.lr_gap_ms);
        lap_put_str(left, 2, line, ink);
    }
    if (w.lr > 0) snprintf(line, sizeof(line), "%c  %s", "|/-\\"[(lap_frame()/3)%4],
                           w.armed ? "Sampling 10 s window" : "Waiting for first LR step");
    else if (w.retry_error) snprintf(line, sizeof(line), "%s", w.retry_error);
    else snprintf(line, sizeof(line), "%s", w.complete ? "10 s complete" : "Incomplete window");
    lap_put_str(left, 3, line, cyan);
    snprintf(line, sizeof(line), "Selected BLE reports  %u", w.reports);
    lap_put_str(left, 4, line, ink);
    if (w.complete) {
        snprintf(line, sizeof(line), "Longest BLE report gap  %u ms", w.gap_ms);
        lap_put_str(left, 5, line, ink);
    }
    lap_put_str(left, 6, "Ambient LR steps >= floor +3 dB", cyan);
    for (int i = 0; i < 3; i++) {
        snprintf(line, sizeof(line), "%u MHz    %u / %u", (unsigned)(hz[i]/1000000), w.hits[i], w.valid[i]);
        lap_put_str(left, 7+i, line, ink);
    }
    if (w.sampled_status) {
        if (w.drops_known) snprintf(line, sizeof(line), "Visit BLE queue  %lu in / %lu lost",
                                    (unsigned long)w.ble_accepted, (unsigned long)w.ble_drops);
        else snprintf(line, sizeof(line), "Visit BLE queue  unavailable");
        lap_put_str(left, 10, line, ink);
        if (w.lr_drops_known) snprintf(line, sizeof(line), "Visit LR queue   %lu lost", (unsigned long)w.lr_drops);
        else snprintf(line, sizeof(line), "Visit LR queue   unavailable");
        lap_put_str(left, 11, line, ink);
    }
    int title_y = 12;
    if (previous.available) {
        snprintf(line, sizeof(line), "Previous: %u reports / %u ms gap", previous.reports, previous.gap_ms);
        lap_put_str(left, 12, line, cyan);
        if (previous.drops_known)
            snprintf(line, sizeof(line), "Previous BLE queue drops  %lu", (unsigned long)previous.ble_drops);
        else snprintf(line, sizeof(line), "Previous BLE queue drops unknown");
        lap_put_str(left, 13, line, ink);
        title_y = 14;
    }
    lap_btn_t buttons[] = {{"BACK", NULL, 'b', false, false, false},
                           {"REPEAT", NULL, 'r', false, w.lr > 0, false},
                           {w.timing ? "TRACES" : "TIMING", NULL, 't', false, false, false},
                           {w.dwell_ms == DWELL_STANDARD_MS ? "TRY 2 MS" : "TRY 20 MS", NULL, 'd', false, w.lr > 0, false}};
    int rows = lap_ui_keys_rows(WINDOW_BUTTONS);
    /* Only the first two traces need a blank separator after them. */
    int plot_h = (lap_rows() - rows - title_y - 1) / 3 - 1;
    if (plot_h > 5) plot_h = 5;
    if (w.timing) {
        draw_timing(left, title_y, cyan, ink);
    } else if (plot_h >= 2) {
        int width = lap_cols() - 2 * left;
        lap_put_str(left, title_y, "Recent steps above floor / 0-18 dB", cyan);
        for (int i = 0; i < 3; i++) {
            int y = title_y + 2 + i * (plot_h+1);
            snprintf(line, sizeof(line), "%u", (unsigned)(hz[i]/1000000));
            lap_put_str(left, y, line, ink);
            if (w.history_count[i])
                lap_ui_sparkline(left+5, y, width-5, plot_h, w.history[i], w.history_count[i], 360, -1);
        }
    }
    lap_ui_keys(0, lap_rows()-rows, lap_cols(), rows, buttons, WINDOW_BUTTONS, -1);
}

bool bh_window_touch(int col, int row)
{
    int key = lap_ui_key_hit(col, row);
    if (key == 0) bh_window_close();
    if (key == 1) bh_window_repeat();
    if (key == 2) bh_window_toggle_timing();
    if (key == 3) bh_window_other_dwell();
    return true;
}
