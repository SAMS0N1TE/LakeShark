/* SPDX-License-Identifier: GPL-3.0-only */
#include "node_receive.h"
#include "node.h"
#include "node_map.h"
#include "node_sound.h"
#include "node_sd.h"
#include "napp_core.h"
#include "pg_dec.h"
#include "pg_lr.h"
#include "meter_iq.h"
#include "radio.h"
#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static portMUX_TYPE rows_mux = portMUX_INITIALIZER_UNLOCKED;
static node_page_t pages[PAGER_KEEP];
static unsigned page_head, page_count, page_totals[3], meter_totals[3];
static lsm_store_t *meters;
static receive_tune_t pager_tune, meter_tune;
enum { METER_N = 101, METER_DWELL_MS = 70 };
#define METER_FIRST 910000000u
#define METER_STEP 100000u
static uint32_t meter_hits[METER_N], meter_dwells[METER_N];
static uint32_t fixed_dwells, meter_center;

receive_tune_t receive_tune(bool meter)
{
    portENTER_CRITICAL(&rows_mux);
    receive_tune_t t = meter ? meter_tune : pager_tune;
    portEXIT_CRITICAL(&rows_mux);
    return t;
}

static void set_tune(bool meter, receive_tune_t tune)
{
    portENTER_CRITICAL(&rows_mux);
    if(meter) meter_tune = tune;
    else pager_tune = tune;
    portEXIT_CRITICAL(&rows_mux);
}

unsigned receive_pages(void)
{
    portENTER_CRITICAL(&rows_mux);
    unsigned n = page_count;
    portEXIT_CRITICAL(&rows_mux);
    return n;
}

bool receive_page(unsigned newest, node_page_t *out)
{
    portENTER_CRITICAL(&rows_mux);
    const bool have = newest < page_count;
    if(have) *out = pages[(page_head + PAGER_KEEP - 1 - newest) % PAGER_KEEP];
    portEXIT_CRITICAL(&rows_mux);
    return have;
}

int receive_meter_order(uint8_t out[LSM_MAX])
{
    portENTER_CRITICAL(&rows_mux);
    const int n = meters ? lsm_order(meters, out) : 0;
    portEXIT_CRITICAL(&rows_mux);
    return n;
}

bool receive_meter(unsigned slot, lsm_meter_t *out)
{
    portENTER_CRITICAL(&rows_mux);
    const bool have = meters && slot < LSM_MAX && meters->m[slot].used;
    if(have) *out = meters->m[slot];
    portEXIT_CRITICAL(&rows_mux);
    return have;
}

static uint32_t now_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000); }

static void receive_utc(uint32_t *day, uint32_t *seconds)
{
    napp_time_t utc;
    if(napp_utc(&utc)) {
        *day = utc.year * 10000u + utc.mon * 100u + utc.day;
        *seconds = utc.hour * 3600u + utc.min * 60u + utc.sec;
    }
}

typedef struct {
    uint32_t hz;
    unsigned rate_index, pages, with_text;
    bool counts;
} pager_channel_t;

static void page_log(const node_page_t *row)
{
    char stamp[32];
    if(row->day) {
        snprintf(stamp, sizeof(stamp), "%04u-%02u-%02uT%02u:%02u:%02u",
                 (unsigned)(row->day / 10000), (unsigned)(row->day / 100 % 100), (unsigned)(row->day % 100),
                 (unsigned)(row->seconds / 3600), (unsigned)(row->seconds / 60 % 60), (unsigned)(row->seconds % 60));
    } else snprintf(stamp, sizeof(stamp), "+%" PRIu32 ".%03" PRIu32 "s", row->ms / 1000, row->ms % 1000);

    char json[6 * PG_TEXT_MAX + 240];
    size_t n = (size_t)snprintf(json, sizeof(json),
        "{\"time\":\"%s\",\"app_ms\":%" PRIu32 ",\"hz\":%" PRIu32 ",\"protocol\":\"POCSAG\","
        "\"bps\":%u,\"levels\":2,\"capcode\":%" PRIu32 ",\"function\":%u,"
        "\"type\":\"%c\",\"source\":\"lora chip\",\"text\":\"",
        stamp, row->ms, row->hz, row->rate, row->capcode, row->func, row->kind);
    const char *message = row->kind == 'T' ? "(tone)" : row->text;
    for(const unsigned char *s = (const unsigned char *)message; *s; s++) {
        if(*s < 32 || *s == 127) n += snprintf(json + n, 7, "\\u%04x", *s);
        else {
            if(*s == '"' || *s == '\\') json[n++] = '\\';
            json[n++] = *s;
        }
    }
    memcpy(json + n, "\"}\n", 3);
    sd_put_pager(json, n + 3);
}

static void page_event(const node_page_t *row)
{
    static const char b64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    char metadata[80], event[NODE_EVENT_MAX + 1];
    snprintf(metadata, sizeof(metadata), "PG %" PRIu32 " %u %" PRIu32 " %" PRIu32 " %u %" PRIu32 " %08" PRIu32 " %" PRIu32,
             row->capcode, row->rate, row->len, row->hz, row->func, row->ms, row->day, row->seconds);
    size_t n = (size_t)snprintf(event, sizeof(event), "%s %c ", metadata, row->kind);
    const size_t len = strlen(row->text);
    for(size_t i = 0; i < len; i += 3) {
        unsigned a = (unsigned char)row->text[i];
        unsigned b = i + 1 < len ? (unsigned char)row->text[i + 1] : 0;
        unsigned c = i + 2 < len ? (unsigned char)row->text[i + 2] : 0;
        event[n++] = b64[a >> 2];
        event[n++] = b64[(a & 3) << 4 | b >> 4];
        event[n++] = i + 1 < len ? b64[(b & 15) << 2 | c >> 6] : '=';
        event[n++] = i + 2 < len ? b64[c & 63] : '=';
    }
    if(!len) event[n++] = '-';
    event[n] = 0;
    node_emit_pager(metadata, event);
}

static void page_heard(void *arg, const pg_dec_page_t *page)
{
    pager_channel_t *ch = arg;
    if(ch->counts) {
        const bool has_text = page->text && page->text[0];
        ch->pages++;
        ch->with_text += has_text;
        node_emit("PT rate=%u len=%" PRIu32 " text=%u", pager_rates[ch->rate_index], page->len, has_text);
        return;
    }
    node_page_t row = {.capcode = page->capcode, .func = page->func, .hz = ch->hz,
                       .rate = pager_rates[ch->rate_index], .ms = now_ms(), .len = page->len, .kind = page->kind};
    if(page->text) snprintf(row.text, sizeof(row.text), "%s", page->text);
    receive_utc(&row.day, &row.seconds);
    portENTER_CRITICAL(&rows_mux);
    pages[page_head] = row;
    page_head = (page_head + 1) % PAGER_KEEP;
    if(page_count < PAGER_KEEP) page_count++;
    page_totals[ch->rate_index]++;
    portEXIT_CRITICAL(&rows_mux);
    hw_sound_event(SOUND_PAGER);

    char csv[112];
    snprintf(csv, sizeof(csv), "%08" PRIu32 ",%" PRIu32 ",%" PRIu32 ",%" PRIu32 ",%" PRIu32 ",%u,%u,%" PRIu32,
             row.day, row.seconds, row.ms, row.hz, row.capcode, row.func, row.rate, row.len);
    sd_put_daily(SDF_PAGERS, csv);
    page_log(&row);
    page_event(&row);
}

void receive_stats(bool is_meter)
{
    unsigned a, b, c;
    portENTER_CRITICAL(&rows_mux);
    const unsigned *total = is_meter ? meter_totals : page_totals;
    a = total[0]; b = total[1]; c = total[2];
    portEXIT_CRITICAL(&rows_mux);
    if(is_meter) node_emit("OK meters scm=%u scmplus=%u idm=%u", a, b, c);
    else node_emit("OK pagers 512=%u 1200=%u 2400=%u", a, b, c);
}

/* Tenths of dBm. The upper limit still opens a channel on the first
 * pass; later looks can also see signals 6 dB above that channel's floor. */
static int pager_gate(int rssi, int *floor)
{
    if(!*floor || rssi < *floor) *floor = rssi;
    else if(rssi < *floor + 60) *floor += (rssi - *floor) / 8;
    return *floor + 60 < -950 ? *floor + 60 : -950;
}

typedef struct {
    bool energy, preamble, sync;
} pager_look_t;

typedef struct {
    int low, high;
    unsigned samples;
} pager_rssi_t;

static int pager_look(pocsag_ctx_t *decoder, unsigned baud, int *floor, pager_rssi_t *signal, bool fixed,
                      unsigned probe_ms, const volatile bool *stop, pager_look_t *look)
{
    const uint32_t start = now_ms();
    uint32_t until = start + probe_ms, last_signal = start, last_sample = start, batch_until = start;
    const unsigned batch_ms = 544000u / baud + 1;
    int gate = -950;
    unsigned hot = 0;
    uint32_t syncs = pocsag_stats(decoder)->syncs;
    while(!*stop) {
        uint8_t buf[PG_READ_MAX];
        bool gap;
        const int n = pg_lr_read(buf, &gap);
        if(n < 0) return n;
        const uint32_t now = now_ms();
        if(n) pocsag_process_bits(decoder, buf, (size_t)n);
        if(!look->preamble && (pg_lr_preamble() || (!fixed && n > 0))) {
            look->preamble = true;
            until = now + 608000u / baud + 80;
            last_signal = now;
        }
        if(pocsag_stats(decoder)->syncs != syncs) {
            syncs = pocsag_stats(decoder)->syncs;
            last_signal = now;
            batch_until = now + batch_ms + 40;
            look->sync = true;
        }
        if(gap) pocsag_seam(decoder);
        if(!fixed && now - last_sample >= 4) {
            int rssi;
            const int e = pg_lr_rssi(&rssi);
            if(e) return e;
            if(rssi < 0) {
                if(!signal->samples || rssi < signal->low) signal->low = rssi;
                if(!signal->samples || rssi > signal->high) signal->high = rssi;
                signal->samples++;
                if(!look->preamble && !look->sync) gate = pager_gate(rssi, floor);
                if(rssi >= gate) {
                    last_signal = now;
                    if(++hot == 2 && !look->energy) {
                        look->energy = true;
                        if(!look->preamble && !look->sync) until = start + 56000u / baud + 18;
                    }
                } else hot = 0;
            }
            last_sample = now;
        }
        if(!fixed) {
            if(look->sync) {
                const bool batch_elapsed = (int32_t)(now - batch_until) >= 0;
                if(now - start >= 15000u || (batch_elapsed &&
                   (now - last_signal >= 95 || !pocsag_stats(decoder)->synced))) break;
            } else if((int32_t)(now - until) >= 0) break;
        }
        vTaskDelay(1);
    }
    if(!*stop) pocsag_end_burst(decoder);
    return 0;
}

static void pager_status(unsigned passes, unsigned probes, unsigned preambles, unsigned syncs,
                         unsigned n, const pager_rssi_t *signal, unsigned energy)
{
    node_emit("PR passes=%u probes=%u preambles=%u syncs=%u", passes, probes, preambles, syncs);
    if(n == 1 && signal->samples)
        node_emit("PR rssi_x10_min=%d rssi_x10_max=%d samples=%u energy=%u", signal->low, signal->high,
                  signal->samples, energy);
}

void receive_pagers(const uint32_t *hz, unsigned n, unsigned rate, unsigned polarity, bool scan, bool counts,
                    const volatile bool *stop)
{
    if(!n) return;
    pager_channel_t channel = {.counts = counts};
    pocsag_ctx_t *decoder = pocsag_create_sink(page_heard, &channel);
    if(!decoder) { node_emit("ER pagers memory"); return; }
    pocsag_text(decoder, true);
    pocsag_polarity(decoder, polarity);
    int floor[PAGER_MAX_CHANNELS] = {0};
    pager_rssi_t signal = {0};
    bool calibrated[241] = {0}; /* 4 MHz cells through 960 MHz */
    const bool fixed = !scan && n == 1 && rate && polarity;
    unsigned slot = 0, errors = 0, passes = 0, probes = 0, preambles = 0, syncs = 0, energy = 0;
    uint32_t refresh = now_ms(), status = refresh;
    node_emit("PR scan=%u channels=%u", scan, n);
    while(!*stop && errors < n + 3) {
        channel.hz = hz[slot];
        set_tune(false, (receive_tune_t){.hz = channel.hz, .scan = scan});
        if(now_ms() - refresh >= 1000u || !probes) {
            job_frame(60);
            refresh = now_ms();
        }
        uint32_t cell = channel.hz / 4000000u;
        int e = 0;
        /* Start with 2400, which has the shortest preamble. RSSI on a quiet
         * channel costs one probe. A busy one gets a detector look at each
         * selected rate, unless the preamble or sync already held it. */
        for(unsigned r = 0; r < (rate ? 1u : 3u) && !*stop; r++) {
            channel.rate_index = rate ? rate - 1 : 2 - r;
            const unsigned baud = pager_rates[channel.rate_index];
            e = fixed ? pg_lr_open(channel.hz, baud, polarity == 2)
                      : pg_lr_scan_tune(channel.hz, baud, !calibrated[cell]);
            if(e) break;
            calibrated[cell] = true;
            pocsag_seam(decoder);
            const unsigned probe = !fixed && scan && !r ? 14u : 56000u / baud + 18;
            pager_look_t look = {0};
            e = pager_look(decoder, baud, &floor[slot], &signal, fixed, probe, stop, &look);
            probes++;
            energy += look.energy;
            preambles += look.preamble;
            syncs += look.sync;
            if(e || look.sync || (scan && !look.energy && !look.preamble)) break;
        }
        if(e) {
            node_emit("ER pagers rx %" PRIu32 " %d", channel.hz, e);
            pg_lr_close();
            memset(calibrated, 0, sizeof(calibrated));
            errors++;
            vTaskDelay(pdMS_TO_TICKS(50));
        } else errors = 0;
        slot = (slot + 1) % n;
        if(!slot) passes++;
        if(now_ms() - status >= 30000u) {
            pager_status(passes, probes, preambles, syncs, n, &signal, energy);
            status = now_ms();
        }
    }
    const int close = pg_lr_close();
    if(close) node_emit("ER pagers close %d", close);
    pager_status(passes, probes, preambles, syncs, n, &signal, energy);
    if(counts) {
        const pg_dec_stats_t *s = pocsag_stats(decoder);
        node_emit("PC pages=%u text=%u syncs=%" PRIu32 " codewords=%" PRIu32 " fixed=%" PRIu32 " bad=%" PRIu32,
                  channel.pages, channel.with_text, s->syncs, s->codewords, s->fixed, s->bad);
    }
    set_tune(false, (receive_tune_t){0});
    pocsag_destroy(decoder);
}

typedef struct {
    uint8_t *iq;
    size_t pairs, skip;
    unsigned index;
    uint32_t hz, center, refresh;
    int32_t ppb;
    const volatile bool *stop;
} meter_scan_t;

static void meter_heard(void *arg, const lr433_msg_t *msg)
{
    const meter_scan_t *scan = arg;
    const uint32_t hz = scan->hz;
    const char *proto = receive_meter_proto(msg->proto);
    if(!*proto || msg->consumption < 0) return;
    uint32_t day = 0, seconds = 0;
    receive_utc(&day, &seconds);
    const int64_t us = esp_timer_get_time();
    const uint32_t ms = (uint32_t)(us / 1000);
    portENTER_CRITICAL(&rows_mux);
    int slot = lsm_receive(meters, msg, hz, NAN, 0, us / 1000000);
    double use = slot >= 0 ? lsm_rate_per_hour(&meters->m[slot]) : NAN;
    const bool first = slot >= 0 && meters->m[slot].heard == 1;
    meter_totals[msg->proto - LR433_P_ERT_SCM]++;
    meter_tune.hits++;
    if(!scan->center) meter_hits[scan->index]++;
    portEXIT_CRITICAL(&rows_mux);
    if(first) hw_sound_event(SOUND_METER);
    map_heard(MAP_METER, map_id(msg->id) ^ (uint64_t)msg->proto << 56, msg->id, ms);
    char per_hour[28] = "-";
    if(isfinite(use)) snprintf(per_hour, sizeof(per_hour), "%.2f", use);
    char csv[128];
    snprintf(csv, sizeof(csv), "%08" PRIu32 ",%" PRIu32 ",%" PRIu32 ",%" PRIu32 ",%s,%s,%" PRId64 ",%s",
             day, seconds, ms, hz, proto, msg->id, msg->consumption, per_hour);
    sd_put_daily(SDF_METERS, csv);
    node_emit("EM %s %s %" PRId64 " %" PRIu32 " %s %" PRIu32, proto, msg->id, msg->consumption, ms, per_hour, hz);
}

void receive_meter_channels(void)
{
    uint32_t hits[METER_N], dwells[METER_N], center, fixed, fixed_hits;
    portENTER_CRITICAL(&rows_mux);
    memcpy(hits, meter_hits, sizeof(hits));
    memcpy(dwells, meter_dwells, sizeof(dwells));
    center = meter_center;
    fixed = fixed_dwells;
    fixed_hits = meter_tune.hits;
    portEXIT_CRITICAL(&rows_mux);
    if(center) node_emit("MC %" PRIu32 " %" PRIu32 " %" PRIu32, center, fixed_hits, fixed);
    else for(unsigned i = 0; i < METER_N; i++)
        node_emit("MC %" PRIu32 " %" PRIu32 " %" PRIu32, (uint32_t)(METER_FIRST + i * METER_STEP), hits[i], dwells[i]);
    node_emit("OK meters channels");
}

#define DWELL_PAIRS (METER_IQ_RATE * METER_DWELL_MS / 1000u)
static bool meter_sink(void *arg, const uint8_t *src, size_t bytes, uint64_t first)
{
    (void)first;
    meter_scan_t *scan = arg;
    size_t pairs = bytes / 4;
    if(scan->skip) {
        const size_t skip = pairs < scan->skip ? pairs : scan->skip;
        scan->skip -= skip;
        pairs -= skip;
        src += skip * 4;
    }
    if(pairs > DWELL_PAIRS - scan->pairs) pairs = DWELL_PAIRS - scan->pairs;
    memcpy(scan->iq + scan->pairs * 4, src, pairs * 4);
    scan->pairs += pairs;
    return !*scan->stop && scan->pairs < DWELL_PAIRS;
}

static uint32_t meter_hop(void *arg)
{
    meter_scan_t *scan = arg;
    if(*scan->stop) return 0;
    meter_iq_decode(scan->iq, scan->pairs, meter_heard, scan);
    portENTER_CRITICAL(&rows_mux);
    if(scan->center) fixed_dwells++;
    else meter_dwells[scan->index]++;
    portEXIT_CRITICAL(&rows_mux);
    if(!scan->center) {
        /* Coprime stride samples across the band on short runs. */
        scan->index = (scan->index + 37) % METER_N;
        scan->hz = METER_FIRST + scan->index * METER_STEP;
        portENTER_CRITICAL(&rows_mux);
        meter_tune.hz = scan->hz;
        meter_tune.hits = meter_hits[scan->index];
        portEXIT_CRITICAL(&rows_mux);
    }
    if(now_ms() - scan->refresh >= 1400u) {
        job_frame(60);
        scan->refresh = now_ms();
    }
    scan->pairs = 0;
    scan->skip = METER_IQ_RATE / 1000;
    return *scan->stop ? 0 : lr2021_iq_correct_hz(scan->hz, scan->ppb);
}

void receive_meters(uint32_t center, const volatile bool *stop)
{
    if(!meters) {
        lsm_store_t *store = heap_caps_calloc(1, sizeof(*store), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if(!store) { node_emit("ER meters memory"); return; }
        lsm_init(store);
        portENTER_CRITICAL(&rows_mux);
        meters = store;
        portEXIT_CRITICAL(&rows_mux);
    }
    meter_scan_t scan = {.hz = center ? center : METER_FIRST, .center = center, .stop = stop,
                         .ppb = radio_dev_n(0)->board.freq_ppb};
    scan.iq = heap_caps_malloc(DWELL_PAIRS * 4, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    uint8_t *stage = heap_caps_malloc(4096, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if(!scan.iq || !stage) {
        node_emit("ER meters IQ memory");
        free(scan.iq);
        free(stage);
        return;
    }
    portENTER_CRITICAL(&rows_mux);
    memset(meter_hits, 0, sizeof(meter_hits));
    memset(meter_dwells, 0, sizeof(meter_dwells));
    meter_center = center;
    fixed_dwells = 0;
    meter_tune = (receive_tune_t){.hz = scan.hz, .scan = !center};
    portEXIT_CRITICAL(&rows_mux);
    lr2021_iq_session session = {.fifo_capacity = 1024, .max_read = 1020, .check_bytes = 2040,
                               .buffer = stage, .buffer_size = 4096, .hop = meter_hop, .hop_context = &scan};
    node_emit("MR channels=%u dwell_ms=%u", center ? 1u : METER_N, METER_DWELL_MS);
    job_frame(60);
    for(unsigned failures = 0; !*stop && failures < 8; failures++) {
        lr2021_iq_rx rx = radio_dev_n(0)->rx;
        rx.frequency_hz = scan.hz;
        rx.bandwidth_hz = 125000;
        rx.route = 0;
        rx.gain_step = 12;
        rx.boost = 4;
        scan.pairs = 0;
        scan.skip = METER_IQ_RATE / 1000;
        int e = radio_apply_n(0, &rx, NULL);
        lr2021_iq_result result = {0};
        if(!e) e = lr2021_iq_stream_session(radio_hal_n(0), &session, meter_sink, &scan, &result);
        if(e && !*stop) {
            node_emit("ER meters IQ %d hops=%u flags=%02X", e, result.hops, result.fifo_flags);
            if(result.hops >= METER_N) failures = 0;
            vTaskDelay(pdMS_TO_TICKS(50));
        }
    }
    free(stage);
    free(scan.iq);
}
