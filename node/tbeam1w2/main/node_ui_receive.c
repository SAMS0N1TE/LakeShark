/* SPDX-License-Identifier: GPL-3.0-only */
#include "node_ui_int.h"
#include "node_receive.h"
#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

static int selection[2], top[2];
static node_page_t open_page;
static lsm_meter_t open_meter;
static unsigned open_slot;
static bool detail_valid;
static unsigned detail_scroll;

static const char *meter_kind(const lsm_meter_t *row)
{
    if(!row->ert.valid) return "Unknown";
    switch(row->ert.type & 15) {
    case 4: case 5: case 7: case 8: return "Electric";
    case 0: case 1: case 2: case 9: return "Gas";
    case 3: case 11: case 13: return "Water";
    case 12: return "Gas/Elec";
    default: return "Unknown";
    }
}

static unsigned meter_divisor(const lsm_meter_t *row)
{
    if(!row->ert.valid) return 0;
    /* CENTRON R300 type 4 single-register SCM and type 23 version 1 IDM.
     * SCM+ and other programmable registers have no scale in the frame. */
    if(row->proto == LR433_P_ERT_SCM && row->ert.type == 4) return 1;
    if(row->proto == LR433_P_ERT_IDM && row->ert.type == 23 && row->ert.version == 1) return 100;
    return 0;
}

static void meter_value(char *out, size_t n, const lsm_meter_t *row)
{
    const unsigned div = meter_divisor(row);
    if(div == 100) snprintf(out, n, "%" PRId64 ".%02" PRId64 " kWh", row->value / 100, row->value % 100);
    else snprintf(out, n, "%" PRId64 " %s", row->value, div ? "kWh" : "raw");
}

static const char *pager_body(const node_page_t *row)
{
    return row->kind == 'T' ? "(tone)" : row->text[0] ? row->text : "(empty)";
}

enum { PAGE_COLS = 20, PAGE_VISIBLE = 4 };
static const char *pager_wrap(const char *p, char line[PAGE_COLS + 1])
{
    unsigned n = 0, split = 0;
    while(n < PAGE_COLS && p[n] && p[n] != '\n' && p[n] != '\r') {
        unsigned char ch = (unsigned char)p[n];
        line[n] = ch >= 32 && ch < 127 ? (char)ch : ' ';
        if(n && line[n] == ' ') split = n;
        n++;
    }
    if(n == PAGE_COLS && p[n] > ' ' && split) n = split;
    line[n] = 0;
    p += n;
    if(*p == '\r') p++;
    if(*p == '\n') p++;
    else while(*p == ' ' || *p == '\t') p++;
    return p;
}

static unsigned pager_lines(void)
{
    unsigned n = 0;
    char line[PAGE_COLS + 1];
    for(const char *p = pager_body(&open_page); *p; n++) p = pager_wrap(p, line);
    return n;
}

static void pager_time(char *buf, size_t len, const node_page_t *row)
{
    const uint32_t s = row->day ? row->seconds : row->ms / 1000;
    if(row->day) snprintf(buf, len, "%02" PRIu32 ":%02" PRIu32 ":%02" PRIu32 " UTC", s / 3600, s / 60 % 60, s % 60);
    else snprintf(buf, len, "UP %" PRIu32 ":%02" PRIu32 ":%02" PRIu32, s / 3600, s / 60 % 60, s % 60);
}

static bool running(bool meter) { return job_current() == (meter ? JOB_METERS : JOB_PAGERS); }

static void odometer(int x, int y, const char *value, bool on)
{
    if(strcspn(value, " ") * 8 + 20 > (size_t)(W - x)) {
        small(x, y + 3, value, on);
        return;
    }
    for(; *value && *value != ' '; value++) {
        const char digit[] = {*value, '\0'};
        hline(x, x + 6, y, on);
        hline(x, x + 6, y + 9, on);
        vline(x, y + 1, y + 8, on);
        if(on) text(x + 1, y + 1, digit, false);
        else text_dark(x + 1, y + 1, digit);
        x += 8;
    }
    if(*value == ' ') small(x + 1, y + 3, value + 1, on);
}

static void ticker(int selected, int n)
{
    node_page_t row;
    if(!receive_page((unsigned)selected, &row)) return;
    char buf[PAGE_COLS + 1], stamp[20];
    pager_time(stamp, sizeof(stamp), &row);
    smallf(3, 19, "%" PRIu32 " F%u %u", row.capcode, row.func, row.rate);
    small(W - 3 - small_w(stamp), 19, stamp, true);
    hline(3, W - 4, 26, true);
    hline(3, W - 4, 46, true);
    vline(2, 27, 45, true);
    vline(W - 3, 27, 45, true);
    const char *body = pager_wrap(pager_body(&row), buf);
    text(5, 29, buf, false);
    if(*body) {
        body = pager_wrap(body, buf);
        if(*body && strlen(buf) > 17) buf[17] = '\0';
        if(*body) strcat(buf, "...");
        text(5, 37, buf, false);
    }
    smallf(4, 49, "%d OF %d", selected + 1, n);
    if(n > 1) small(84, 49, "UP/DOWN", true);
}

void rxui_draw(int mode, uint32_t now)
{
    const bool meter = mode == MD_METERS || mode == MD_MSCAN;
    const bool active = running(meter);
    const receive_tune_t tune = active ? receive_tune(meter) : (receive_tune_t){0};
    uint8_t order[LSM_MAX];
    const int n = meter ? receive_meter_order(order) : (int)receive_pages();
    clear();
    header(meter ? "METERS" : "PAGERS", active ? (tune.scan ? "SCAN" : "RUN") : NULL);
    if(tune.hz) {
        if(meter) smallf(3, 11, "%.3f M  %" PRIu32 " HITS", tune.hz / 1e6, tune.hits);
        else smallf(3, 11, "%.4f MHZ", tune.hz / 1e6);
    } else if(mode == MD_MSCAN) small(3, 11, "910-920 MHZ", true);
    else if(mode == MD_PGSCAN) small(3, 11, pager_plan_label(), true);
    hline(2, W - 3, 17, true);
    if(!n) {
        empty_note(meter ? "NO METERS HEARD" : "NO PAGES HEARD", active ? "LISTENING" : NULL);
        hints("BACK", active ? NULL : "START", "CONFIG");
        return;
    }
    int *sel = &selection[meter], *start = &top[meter];
    if(*sel >= n) *sel = n - 1;
    if(!meter) {
        ticker(*sel, n);
        hints("BACK", "OPEN", "CONFIG");
        return;
    }
    if(*start > *sel) *start = *sel;
    enum { ROWS = 2, ROW_PITCH = 18, FILL_HEIGHT = 17 };
    if(*sel >= *start + ROWS) *start = *sel - ROWS + 1;
    for(int i = *start, y = 18; i < n && i < *start + ROWS; i++, y += ROW_PITCH) {
        char value[32], age[16];
        lsm_meter_t row;
        if(!receive_meter(order[i], &row)) continue;
        age_str(age, sizeof(age), now - (uint32_t)row.last_s * 1000u);
        meter_value(value, sizeof(value), &row);
        bool selected = i == *sel;
        if(selected) fill(0, y, W - 1, y + FILL_HEIGHT - 1, true);
        char label[29];
        snprintf(label, sizeof(label), "%s %.15s", meter_kind(&row), row.id);
        size_t max = (size_t)((W - 9 - small_w(age)) / 4);
        if(max < sizeof(label)) label[max] = '\0';
        small(3, y, label, !selected);
        small(W - 3 - small_w(age), y, age, !selected);
        odometer(3, y + 6, value, !selected);
    }
    hints("BACK", "OPEN", "CONFIG");
}

bool rxui_key(int mode, int key, uint32_t now)
{
    const bool meter = mode == MD_METERS || mode == MD_MSCAN;
    uint8_t order[LSM_MAX];
    const int n = meter ? receive_meter_order(order) : (int)receive_pages();
    if(key == UI_RIGHT) { ui_go_cfg(meter ? CP_METERS : CP_PAGERS, now); return true; }
    if(key == UI_OK) {
        if(n) {
            const int sel = selection[meter] < n ? selection[meter] : n - 1;
            ui_go_info(meter ? IK_METER : IK_PAGER, meter ? order[sel] : sel, now);
        } else if(!running(meter)) mode_start(mode, now);
        return true;
    }
    if(n && (key == UI_UP || key == UI_DOWN || key == UI_NEXT)) {
        selection[meter] = (selection[meter] + n + (key == UI_UP ? -1 : 1)) % n;
        return true;
    }
    return false;
}

void rxui_open(bool meter, unsigned slot)
{
    open_slot = slot;
    detail_scroll = 0;
    if(meter) detail_valid = receive_meter(slot, &open_meter);
    else detail_valid = receive_page(slot, &open_page);
}

static void pager_detail(void)
{
    char title[22], stamp[20], meta[26];
    snprintf(title, sizeof(title), "%" PRIu32, open_page.capcode);
    header(title, "POCSAG");
    snprintf(meta, sizeof(meta), "F%u %u  %c", open_page.func, open_page.rate, open_page.kind ? open_page.kind : '?');
    small(3, 11, meta, true);
    pager_time(stamp, sizeof(stamp), &open_page);
    small(W - 3 - small_w(stamp), 11, stamp, true);
    smallf(3, 18, "%.4f MHZ   %" PRIu32 " CH", open_page.hz / 1e6, open_page.len);
    hline(2, W - 3, 23, true);
    char line[PAGE_COLS + 1];
    const char *p = pager_body(&open_page);
    for(unsigned i = 0; i < detail_scroll && *p; i++) p = pager_wrap(p, line);
    for(int y = 24; y < 24 + PAGE_VISIBLE * 8 && *p; y += 8) {
        p = pager_wrap(p, line);
        text(3, y, line, false);
    }
}

static void interval_plot(const lr433_ert_t *ert, unsigned div)
{
    unsigned peak = 0;
    for(unsigned i = 0; i < ert->num_intervals; i++)
        if(ert->intervals[i] > peak) peak = ert->intervals[i];
    if(div) smallf(3, 36, "5 MIN kWh  MAX %.2f", (double)peak / div);
    else smallf(3, 36, "INTERVAL RAW  MAX %u", peak);
    hline(2, W - 3, 53, true);
    if(!peak) return;
    for(unsigned i = 0; i < ert->num_intervals; i++) {
        const unsigned v = ert->intervals[ert->num_intervals - 1 - i];
        const int x = 3 + (int)(i * 122 / ert->num_intervals);
        const int h = (int)((v * 11 + peak - 1) / peak);
        if(h) fill(x, 53 - h, x + 1, 52, true);
    }
}

static void meter_status(const lsm_meter_t *row)
{
    const lr433_ert_t *ert = &row->ert;
    header("STATUS", receive_meter_proto(row->proto));
    if(!ert->valid) { small(3, 20, "TAMPER DATA UNAVAILABLE", true); return; }
    smallf(3, 12, "ERT %u   %.4f MHZ", ert->type, row->hz / 1e6);
    if(row->proto == LR433_P_ERT_SCM) {
        const bool single_electric = ert->type == 4 || ert->type == 7;
        smallf(3, 23, "%s  %u", single_electric ? "REMOVAL COUNT" : "PHYSICAL TAMPER", ert->physical);
        smallf(3, 33, "%s  %u", single_electric ? "INVERSION COUNT" : "ENCODER TAMPER", ert->encoder);
        if(!ert->physical && !ert->encoder) small(3, 44, "BOTH COUNTERS ZERO", true);
    } else if(row->proto == LR433_P_ERT_SCMPLUS) {
        if(ert->tamper) smallf(3, 25, "TAMPER FLAGS SET  %04X", ert->tamper);
        else small(3, 25, "NO TAMPER FLAGS SET", true);
    } else {
        smallf(3, 20, "INTERVAL #%u  PROGRAM %02X", ert->interval_count, ert->program);
        if(ert->type == 24) {
            smallf(3, 28, "DELIVERED RAW %" PRIu32, ert->delivered);
            smallf(3, 36, "GENERATED RAW %" PRIu32, ert->generated);
        } else {
            unsigned outages = 0;
            for(unsigned i = 0; i < sizeof(ert->outages); i++)
                for(uint8_t b = ert->outages[i]; b; b &= b - 1) outages++;
            const uint8_t *t = ert->tamper_counts;
            smallf(3, 28, "TAMPER %u %u %u %u %u %u", t[0], t[1], t[2], t[3], t[4], t[5]);
            smallf(3, 36, "OUTAGE FLAGS %u  ASYNC %u", outages, ert->async_count);
        }
        smallf(3, 44, "V%u  TX OFFSET %.2f S", ert->version, ert->tx_offset / 16.0);
    }
}

static void meter_detail(uint32_t now)
{
    lsm_meter_t row;
    if(receive_meter(open_slot, &row) && row.proto == open_meter.proto && !strcmp(row.id, open_meter.id))
        open_meter = row;
    if(detail_scroll) { meter_status(&open_meter); return; }
    header(open_meter.id, receive_meter_proto(open_meter.proto));
    char reading[24], age[16];
    meter_value(reading, sizeof(reading), &open_meter);
    odometer(3, 19, reading, true);
    age_str(age, sizeof(age), now - (uint32_t)open_meter.last_s * 1000u);
    small(3, 12, meter_kind(&open_meter), true);
    smallf(W - 3 - small_w(age) - small_w("LAST "), 12, "LAST %s", age);
    const double rate = lsm_rate_per_hour(&open_meter);
    const unsigned div = meter_divisor(&open_meter);
    if(isfinite(rate)) smallf(3, 29, "%.2f %s/H", rate / (div ? div : 1), div ? "kWh" : "raw");
    else small(3, 29, "WAITING FOR RATE", true);
    const lr433_ert_t *ert = &open_meter.ert;
    if(ert->num_intervals) interval_plot(ert, div);
    else if(ert->valid) {
        if(open_meter.proto == LR433_P_ERT_SCM)
            smallf(3, 41, "TAMPER  PHYS %u  ENCODER %u", ert->physical, ert->encoder);
        else small(3, 41, ert->tamper ? "TAMPER FLAGS SET" : "NO TAMPER FLAGS SET", true);
    }
}

bool rxui_detail_key(bool meter, int key)
{
    if(!detail_valid) return false;
    if(meter && (key == UI_RIGHT || key == UI_OK)) { detail_scroll ^= 1; return true; }
    if(meter || (key != UI_UP && key != UI_DOWN)) return false;
    if(key == UI_UP && detail_scroll) detail_scroll--;
    if(key == UI_DOWN && detail_scroll + PAGE_VISIBLE < pager_lines()) detail_scroll++;
    return true;
}

void rxui_detail(bool meter, uint32_t now)
{
    clear();
    if(!detail_valid) header(meter ? "METERS" : "PAGERS", NULL);
    else if(meter) meter_detail(now);
    else pager_detail();
    hints("BACK", !meter && detail_valid && pager_lines() > PAGE_VISIBLE ? "UP / DOWN" : NULL,
          meter && detail_valid ? (detail_scroll ? "READING" : "STATUS") : NULL);
}
