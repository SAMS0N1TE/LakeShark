/* The LAP interfaces here are an offline fixture. Times are P4 arrivals. */
#include "ls_test.h"
#include "bh_window.h"
#include "lakeshark_app.h"
#include "lakeshark_ui.h"
#include <stdio.h>
#include <stdarg.h>
#include <string.h>

static const uint8_t peer[6] = {1,2,3,4,5,6};
static uint32_t wall, ble_drops, ble_accepted;
static int opens, closes, queued;
static unsigned requested_dwell;
static bool replay, denied, lr_status_failed;
static lap_packet_meta_t samples[12];
static char rendered[32][80];
static int columns;
static char status_line[160];
static int status_reads;
static int scan_state, scan_error;

void lap_log(const char *fmt, ...)
{
    va_list args;
    va_start(args, fmt);
    vsnprintf(status_line, sizeof(status_line), fmt, args);
    va_end(args);
}

int lap_radio_list(lap_radio_info_t *out, int max)
{
    if (max < 1) return 0;
    out[0].kind = LAP_RADIO_KIND_LR2021;
    return 1;
}
int lap_scan_start(const lap_scan_config_t *c)
{
    opens++;
    requested_dwell = c->dwell_ms;
    if (denied || c->version != 2 || c->count != 3 || c->frequencies[2] != 2480000000u) return -1;
    return 7;
}
void lap_scan_stop(int h) { if (h == 7) closes++; }
int lap_scan_next(int h, lap_packet_meta_t *out)
{
    if (h != 7 || !queued) return 0;
    *out = samples[0];
    memmove(samples, samples+1, (size_t)--queued * sizeof(*samples));
    return 1;
}
int lap_scan_status(int h, lap_scan_status_t *s) {
    status_reads++;
    s->state = scan_state;
    s->error = scan_error;
    s->dropped = 2;
    return h == 7 && !lr_status_failed ? 0 : -1;
}
int lap_capture_status(int h, lap_capture_status_t *s)
{
    *s = (lap_capture_status_t){.replay = replay, .reason = LAP_CAPTURE_RUNNING, .dropped = ble_drops, .frames = ble_accepted};
    return h == 9 ? 0 : -1;
}
int lap_ble_scan_status(int h, lap_operation_t *s)
{
    s->state = LAP_OPERATION_READY; s->dropped = ble_drops; s->transferred = ble_accepted;
    return h == 8 ? 0 : -1;
}
uint32_t lap_millis(void) { return wall; }
uint32_t lap_frame(void) { return wall/40; }
int lap_cols(void) { return columns; }
int lap_rows(void) { return 64; }
void lap_clear(uint8_t attr) { (void)attr; memset(rendered,0,sizeof(rendered)); }
void lap_put_str(int x,int y,const char *s,uint8_t attr)
{
    (void)x; (void)attr;
    if (y>=0 && y<32) snprintf(rendered[y],sizeof(rendered[y]),"%s",s);
}
int lap_ui_keys_rows(int n) { (void)n; return 2; }
void lap_ui_keys(int x,int y,int w,int h,const lap_btn_t *b,int n,int focus)
{ (void)x; (void)y; (void)w; (void)h; (void)b; (void)n; (void)focus; }
void lap_ui_sparkline(int x,int y,int w,int h,const int *v,int n,int max,int marker)
{ (void)x; (void)y; (void)w; (void)h; (void)v; (void)n; (void)max; (void)marker; }
int lap_ui_key_hit(int x,int y) { return y==63 ? (x < 26 ? 0 : x < 45 ? 1 : 3) : -1; }

static void reset(void)
{
    bh_window_close();
    columns = 52;
    status_line[0] = 0; status_reads = 0;
    scan_state = LAP_IO_RUNNING; scan_error = 0;
    wall = ble_drops = ble_accepted = 0; opens = closes = queued = 0; denied = replay = lr_status_failed = false;
}
static void sample(uint64_t ms, uint32_t hz, int16_t rssi)
{
    samples[queued++] = (lap_packet_meta_t){.timestamp_us=ms*1000, .frequency_hz=hz, .rssi_tenths_dbm=rssi};
}

LS_CASE(window_counts_exact_identity_and_boundaries_across_clock_wrap)
{
    reset();
    ble_drops = 5; ble_accepted = 349;
    LS_CHECK(bh_window_open(peer,0,9,0)==NULL);
    uint64_t t = (uint64_t)UINT32_MAX - 1500, begin=t+2500;
    uint32_t freq[] = {2402000000u,2426000000u,2480000000u};
    for (int i=0;i<3;i++) sample(t+i,freq[i],-850);
    bh_window_poll_radio();
    bh_window_frame();
    for (int i=0;i<3;i++) {
        sample(begin+i,freq[i],-810);
        sample(begin+5+i,freq[i],-850);
    }
    sample(begin+20,freq[0],INT16_MIN);
    sample(begin+10000,freq[0],-700);
    sample(begin+11000,freq[0],-700);
    bh_window_poll_radio();
    bh_window_advert(peer,0,(begin-1)*1000);
    bh_window_advert(peer,0,begin*1000);
    bh_window_advert(peer,1,(begin+3)*1000);
    uint8_t other[6]={0};
    bh_window_advert(other,0,(begin+4)*1000);
    bh_window_advert(peer,0,(begin+9999)*1000);
    bh_window_advert(peer,0,(begin+10000)*1000);
    ble_drops=8; ble_accepted=390;
    bh_window_frame();
    LS_EQ_STR(rendered[3],"10 s complete");
    LS_EQ_STR(rendered[4],"Selected BLE reports  2");
    for (int i=0;i<3;i++) LS_CHECK(strstr(rendered[7+i],"1 / 2")!=NULL);
    LS_EQ_STR(rendered[10],"Visit BLE queue  41 in / 3 lost");
    LS_EQ_STR(rendered[11],"Visit LR queue   2 lost");
    LS_EQ_INT(closes,1);
    bh_window_touch(2,63);
    LS_CHECK(!bh_window_visible()); LS_EQ_INT(closes,1);
}

LS_CASE(window_rejects_replay_and_preserves_leases_on_failure)
{
    reset(); replay=true;
    LS_CHECK(bh_window_open(peer,0,9,0)!=NULL); LS_EQ_INT(opens,0);
    denied=true; replay=false;
    LS_CHECK(bh_window_open(peer,0,0,8)!=NULL); LS_EQ_INT(closes,0);
    denied=false;
    LS_CHECK(bh_window_open(peer,0,0,8)==NULL);
    bh_window_close(); LS_EQ_INT(closes,1);
    LS_CHECK(bh_window_open(peer,0,0,8)==NULL);
    wall=30001; bh_window_frame();
    LS_EQ_STR(rendered[3],"Incomplete window"); LS_EQ_INT(closes,2);
    bh_window_close(); LS_EQ_INT(closes,2);
}

static void finish_window(uint32_t start, const uint16_t *offsets, size_t n)
{
    const uint32_t channels[] = {2402000000u, 2426000000u, 2480000000u};
    for (int i = 0; i < 3; i++) sample(start-2500+i, channels[i], -850);
    for (int i = 0; i < 3; i++) sample(start+i, channels[i], -810);
    sample(start+11000, channels[0], -850);
    bh_window_poll_radio();
    for (size_t i = 0; i < n; i++)
        bh_window_advert(peer, 0, (uint64_t)(start+offsets[i])*1000);
    wall = start+11000;
    bh_window_frame();
    LS_EQ_STR(rendered[3], "10 s complete");
}

LS_CASE(window_compares_two_saved_printer_intervals)
{
    /* Arrival offsets in ms from consecutive owner bench windows. */
    static const uint16_t first[] = {655,655,1308,2611,3262,3263,4550,5851,5852,6506,9719,9719};
    static const uint16_t second[] = {1003,1003,3587,4876,6827,8111,8112,8752,9406,9406};
    reset();
    LS_CHECK(bh_window_open(peer,0,9,0)==NULL);
    bh_window_repeat();
    LS_EQ_INT(opens,1);
    ble_drops=1;
    finish_window(10000, first, sizeof(first)/sizeof(first[0]));
    LS_EQ_STR(rendered[4],"Selected BLE reports  12");
    LS_EQ_STR(rendered[5],"Longest BLE report gap  3213 ms");
    bh_window_toggle_timing();
    bh_window_frame();
    LS_EQ_STR(rendered[13],"BLE  [..#..#....#..#....#....#..#...........#.]");
    LS_EQ_STR(rendered[19],"At 10000 ms   last BLE report 281 ms ago");
    denied=true;
    bh_window_touch(36,63);
    bh_window_frame();
    LS_EQ_STR(rendered[3],"LR2021 scanner unavailable");
    LS_EQ_STR(rendered[4],"Selected BLE reports  12");
    denied=false;
    bh_window_touch(36,63);
    finish_window(30000, second, sizeof(second)/sizeof(second[0]));
    LS_EQ_STR(rendered[4],"Selected BLE reports  10");
    LS_EQ_STR(rendered[5],"Longest BLE report gap  2584 ms");
    LS_EQ_STR(rendered[12],"Previous: 12 reports / 3213 ms gap");
    LS_EQ_STR(rendered[13],"Previous BLE queue drops  1");
    LS_EQ_STR(rendered[10],"Visit BLE queue  0 in / 0 lost");
    LS_EQ_STR(rendered[15],"BLE  [....#.........#....#.......#....#..#.#..]");
    LS_EQ_STR(rendered[21],"At 10000 ms   last BLE report 594 ms ago");
}

LS_CASE(window_timing_tracks_receiver_time_and_merges_only_matching_bins)
{
    reset();
    LS_CHECK(bh_window_open(peer,0,0,8)==NULL);
    bh_window_toggle_timing();
    uint64_t warm = UINT32_MAX - 1200ULL, start = warm + 2500;
    sample(warm,2402000000u,-850);
    sample(start,2402000000u,-850);
    sample(start+250,2402000000u,-780);
    sample(start+500,2426000000u,-900);
    bh_window_poll_radio();
    bh_window_advert(peer,0,(start+250)*1000);
    bh_window_advert(peer,0,(start+249)*1000);
    bh_window_advert(peer,1,(start+9000)*1000);
    bh_window_advert(peer,0,(start+10000)*1000);
    bh_window_frame();
    LS_EQ_STR(rendered[19],"At 500 ms   last BLE report 250 ms ago");
    LS_CHECK(strncmp(rendered[13],"BLE  [##. ",10)==0);
    LS_CHECK(strncmp(rendered[14],"2402 [-*. ",10)==0);
    LS_CHECK(strncmp(rendered[15],"2426 [..- ",10)==0);
    columns = 40;
    bh_window_frame();
    LS_EQ_STR(rendered[12],"0-10 s   500 ms/cell");
    LS_CHECK(strncmp(rendered[14],"2402 [*. ",9)==0);
    LS_CHECK(strncmp(rendered[15],"2426 [.- ",9)==0);
}

LS_CASE(window_preserves_complete_comparison_after_timeout)
{
    const uint16_t unordered[] = {7000,2000,2000};
    reset();
    LS_CHECK(bh_window_open(peer,0,0,8)==NULL);
    ble_accepted=72;
    finish_window(5000,unordered,3);
    LS_EQ_STR(rendered[10],"Visit BLE queue  72 in / 0 lost");
    LS_EQ_STR(rendered[5],"Longest BLE report gap  5000 ms");
    bh_window_repeat();
    wall+=30001;
    bh_window_frame();
    LS_EQ_STR(rendered[3],"Incomplete window");
    LS_EQ_STR(rendered[5],"");
    bh_window_repeat();
    finish_window(wall+5000,NULL,0);
    LS_EQ_STR(rendered[4],"Selected BLE reports  0");
    LS_EQ_STR(rendered[5],"Longest BLE report gap  10000 ms");
    LS_EQ_STR(rendered[12],"Previous: 3 reports / 5000 ms gap");
    bh_window_close();
    LS_CHECK(bh_window_open(peer,1,0,8)==NULL);
    bh_window_frame();
    LS_CHECK(strstr(rendered[12],"Previous")==NULL);
}

LS_CASE(window_keeps_available_queue_evidence_on_partial_results)
{
    reset();
    ble_accepted=101;
    LS_CHECK(bh_window_open(peer,0,0,8)==NULL);
    lr_status_failed=true;
    ble_accepted+=53; ble_drops+=4;
    wall+=30001;
    bh_window_frame();
    LS_EQ_STR(rendered[10],"Visit BLE queue  53 in / 4 lost");
    LS_EQ_STR(rendered[11],"Visit LR queue   unavailable");
    bh_window_close();
    lr_status_failed=false;
    LS_CHECK(bh_window_open(peer,0,9,0)==NULL);
    ble_accepted=0;
    wall+=30001;
    bh_window_frame();
    LS_EQ_STR(rendered[10],"Visit BLE queue  unavailable");
    LS_EQ_STR(rendered[11],"Visit LR queue   2 lost");
}

LS_CASE(window_refreshes_running_counters_once_per_second_and_on_finish)
{
    reset();
    wall = UINT32_MAX - 700;
    ble_accepted = 40;
    LS_CHECK(bh_window_open(peer,0,0,8)==NULL);
    wall += 999; ble_accepted += 9; ble_drops++;
    bh_window_frame();
    LS_EQ_STR(rendered[10], "");
    wall++; bh_window_frame();
    LS_EQ_STR(rendered[10], "Visit BLE queue  9 in / 1 lost");
    LS_EQ_STR(rendered[11], "Visit LR queue   2 lost");
    ble_accepted++; lr_status_failed = true;
    wall += 999; bh_window_frame();
    LS_EQ_STR(rendered[10], "Visit BLE queue  9 in / 1 lost");
    wall++; bh_window_frame();
    LS_EQ_STR(rendered[10], "Visit BLE queue  10 in / 1 lost");
    LS_EQ_STR(rendered[11], "Visit LR queue   unavailable");
    LS_EQ_INT(closes, 0);
    lr_status_failed = false;
    sample(1000,2402000000u,-600);
    sample(15000,2402000000u,-600);
    bh_window_poll_radio();
    ble_accepted += 5;
    bh_window_frame();
    LS_EQ_STR(rendered[10], "Visit BLE queue  15 in / 1 lost");
    LS_EQ_STR(rendered[11], "Visit LR queue   2 lost");
    LS_EQ_INT(closes, 1);
}

LS_CASE(window_console_status_uses_only_cached_measurements)
{
    reset();
    bh_window_log_status();
    LS_EQ_STR(status_line, "");
    LS_CHECK(bh_window_open(peer, 0, 0, 8) == NULL);
    bh_window_log_status();
    LS_EQ_STR(status_line, "rfwin phase=waiting ms=-1 owner=0 steps=0,0,0 q_ms=-1 ble=- lr=-");
    sample(5000, 2402000000u, -800);
    bh_window_poll_radio();
    bh_window_log_status();
    LS_CHECK(strstr(status_line, "phase=warmup ms=-1") != NULL);
    wall = 1001; ble_accepted = 20; ble_drops = 3;
    sample(8123, 2402000000u, -800);
    bh_window_poll_radio();
    bh_window_advert(peer, 0, 8123000);
    bh_window_frame();
    ble_accepted++; lr_status_failed = true;
    bh_window_log_status();
    LS_EQ_STR(status_line, "rfwin phase=sampling ms=623 owner=1 steps=1,0,0 q_ms=1001 ble=20/3 lr=2");
    LS_EQ_INT(status_reads, 1);
    wall += 1000;
    bh_window_frame();
    bh_window_log_status();
    LS_EQ_STR(status_line, "rfwin phase=sampling ms=623 owner=1 steps=1,0,0 q_ms=2001 ble=21/3 lr=-");
}

LS_CASE(window_queued_retry_keeps_scan_counters_after_drain)
{
    reset();
    LS_CHECK(bh_window_open(peer, 0, 0, 8) == NULL);
    scan_state = LAP_IO_QUEUED;
    scan_error = LAP_RX_EAGAIN;
    finish_window(5000, NULL, 0);
    LS_EQ_STR(rendered[11], "Visit LR queue   2 lost");
    bh_window_log_status();
    LS_CHECK(strstr(status_line, "phase=complete ms=10000") != NULL);
    LS_CHECK(strstr(status_line, "lr=2") != NULL);
}

LS_CASE(window_rejects_failed_cancelled_and_inconsistent_scan_status)
{
    const int states[] = {LAP_IO_QUEUED, LAP_IO_FAILED, LAP_IO_CANCELLED, LAP_IO_RUNNING, LAP_IO_QUEUED};
    const int errors[] = {LAP_RX_EBUSY, LAP_RX_EAGAIN, 0, LAP_RX_EAGAIN, LAP_RX_EAGAIN};
    for (unsigned i=0; i<sizeof(states)/sizeof(states[0]); i++) {
        reset();
        LS_CHECK(bh_window_open(peer, 0, 0, 8) == NULL);
        scan_state = states[i]; scan_error = errors[i]; lr_status_failed = i == 4;
        wall = 1001;
        bh_window_frame();
        LS_EQ_STR(rendered[11], "Visit LR queue   unavailable");
    }
}

LS_CASE(window_queued_scanner_without_in_window_steps_stays_incomplete)
{
    reset();
    LS_CHECK(bh_window_open(peer, 0, 0, 8) == NULL);
    sample(5000, 2402000000u, -800);
    bh_window_poll_radio();
    bh_window_advert(peer, 0, 8000000);
    scan_state = LAP_IO_QUEUED; scan_error = LAP_RX_EAGAIN;
    wall = 30001;
    bh_window_frame();
    LS_EQ_STR(rendered[3], "Incomplete window");
    LS_EQ_STR(rendered[4], "Selected BLE reports  1");
    LS_EQ_STR(rendered[11], "Visit LR queue   2 lost");
}

LS_CASE(window_reports_observed_lr_gaps_with_delayed_steps_and_wrap)
{
    reset();
    LS_CHECK(bh_window_open(peer,0,0,8)==NULL);
    bh_window_toggle_timing();
    uint64_t t = (uint64_t)UINT32_MAX - 2600, start = t + 2500;
    sample(t,2402000000u,-820);
    sample(start,2402000000u,-820);
    bh_window_poll_radio();
    wall=1000; bh_window_frame();
    LS_EQ_STR(rendered[20],"");
    sample(start+300,2480000000u,-810);
    bh_window_poll_radio();
    wall=2000; bh_window_frame();
    LS_EQ_STR(rendered[20],"Longest LR step-close gap  300 ms");
    sample(start+120,2426000000u,-825);
    sample(start+120,2426000000u,-825);
    sample(start+11000,2402000000u,-820);
    bh_window_poll_radio();
    bh_window_frame();
    LS_EQ_STR(rendered[20],"Longest LR step-close gap  180 ms");
    bh_window_repeat();
    bh_window_frame();
    LS_EQ_STR(rendered[22],"");
    bh_window_close();
}

LS_CASE(window_switches_dwell_only_between_visits_and_repeats_it)
{
    reset();
    LS_CHECK(bh_window_open(peer,0,0,8)==NULL);
    LS_EQ_INT(requested_dwell,20);
    bh_window_touch(48,63);
    LS_EQ_INT(opens,1);
    finish_window(5000,NULL,0);

    denied=true;
    bh_window_other_dwell();
    bh_window_frame();
    LS_CHECK(strstr(rendered[1],"LR dwell 20 ms"));
    LS_EQ_STR(rendered[3],"LR2021 scanner unavailable");
    denied=false;
    bh_window_touch(48,63);
    LS_EQ_INT(requested_dwell,2);
    bh_window_frame();
    LS_CHECK(strstr(rendered[1],"LR dwell 2 ms"));
    LS_EQ_STR(rendered[2],"Prior 20 ms LR: 3 steps, max gap 1 ms");
    finish_window(25000,NULL,0);
    bh_window_repeat();
    LS_EQ_INT(requested_dwell,2);
    bh_window_frame();
    LS_EQ_STR(rendered[2],"Prior 2 ms LR: 3 steps, max gap 1 ms");
    finish_window(45000,NULL,0);
    bh_window_other_dwell();
    LS_EQ_INT(requested_dwell,20);
    bh_window_close();
    LS_CHECK(bh_window_open(peer,0,0,8)==NULL);
    bh_window_frame();
    LS_EQ_INT(requested_dwell,20);
    LS_EQ_STR(rendered[2],"");
    bh_window_close();
}
