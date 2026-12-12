/* SPDX-License-Identifier: GPL-3.0-only */
#include "history.h"
#include "lakeshark_app.h"
#include <stdio.h>
#include <string.h>

enum { RECORDS = 64, CAPS = 256, BATCH = 8192 };
enum log_stage { MKDIR, FIND_END, WRITE };
static const char log_path[] = "/sdcard/pagers/messages.jsonl";
static pager_record_t history[RECORDS];
static pager_cap_t caps[CAPS];
static unsigned total, next, cap_count, cap_over, lost, saved;
static struct {
    int job, error, len, offset, entries;
    enum log_stage stage;
    uint32_t retry, file_offset;
    char data[BATCH];
} logq;

void pager_history_init(void)
{
    total = next = cap_count = cap_over = lost = saved = 0;
    memset(&logq,0,sizeof(logq));
    logq.job = -1;
}

const pager_record_t *pager_history_get(int i)
{
    return i >= 0 && i < RECORDS && (unsigned)i < total ? &history[(total-1-i)%RECORDS] : NULL;
}
const pager_cap_t *pager_cap_get(int i)
{
    return i >= 0 && (unsigned)i < cap_count ? &caps[i] : NULL;
}

void pager_history_add(const pager_page_t *page, uint32_t hz, unsigned flags)
{
    pager_record_t *r = &history[total % RECORDS];
    if (total-next == RECORDS) { ++next; ++lost; }
    ++total;
    r->page = *page;
    r->hz = hz;
    r->ms = lap_millis();
    lap_time_t t;
    lap_time(&t);
    if (t.synced) snprintf(r->time,sizeof(r->time),"%04d-%02d-%02dT%02d:%02d:%02d",
                           t.year,t.month,t.day,t.hour,t.minute,t.second);
    else snprintf(r->time,sizeof(r->time),"+%lu.%03lus",(unsigned long)(r->ms/1000),(unsigned long)(r->ms%1000));
    strcpy(r->source, flags & PAGER_FROM_CHIP ? "lora chip" : flags & LAP_IQ_SYNTHETIC ? "synthetic" : flags & LAP_IQ_REPLAY ? "replay" : "radio");
    unsigned i = 0;
    while (i < cap_count && (caps[i].address != page->address || caps[i].protocol != page->protocol)) ++i;
    if (i == CAPS) { ++cap_over; return; }
    if (i == cap_count) { caps[i] = (pager_cap_t){page->address,0,page->protocol}; ++cap_count; }
    ++caps[i].count;
}

/* Space for 6 bytes per text byte (JSON control escapes), metadata and LF. */
#define ROW_MAX (6*PAGER_TEXT_MAX+240)
static int encode(char *out, const pager_record_t *r)
{
    const pager_page_t *p = &r->page;
    int n = snprintf(out, ROW_MAX, "{\"time\":\"%s\",\"app_ms\":%lu,\"hz\":%lu,"
        "\"protocol\":\"%s\",\"bps\":%u,\"levels\":%u,\"capcode\":%llu,\"function\":%u,"
        "\"type\":\"%c\",\"source\":\"%s\",\"text\":\"", r->time,(unsigned long)r->ms,
        (unsigned long)r->hz,p->protocol == PAGER_FLEX ? "FLEX" : "POCSAG",p->baud,
        p->protocol == PAGER_FLEX ? p->levels : 2,(unsigned long long)p->address,
        p->function,p->type,r->source);
    for (const unsigned char *s = (const unsigned char *)p->text; *s; ++s) {
        if (*s < 32 || *s == 127) n += snprintf(out+n,7,"\\u%04x",*s);
        else {
            if (*s == '"' || *s == '\\') out[n++] = '\\';
            out[n++] = *s;
        }
    }
    memcpy(out+n,"\"}\n",3);
    return n+3;
}

void pager_log_pump(void)
{
    uint32_t now = lap_millis();
    if (logq.job >= 0) {
        int result = lap_sd_poll(logq.job);
        if (result == LAP_SD_PENDING) return;
        logq.job = -1;
        if (logq.stage == FIND_END && result == LAP_SD_ENOENT) result = 0;
        logq.error = result < 0 ? result : 0;
        if (result < 0) {
            logq.retry = now+1500;
            if (result == LAP_SD_ENOENT) logq.stage = MKDIR;
            return;
        }
        if (logq.stage == MKDIR) logq.stage = FIND_END;
        else if (logq.stage == FIND_END) {
            logq.file_offset = (uint32_t)result;
            logq.stage = WRITE;
        }
        else {
            logq.offset += result;
            if (logq.offset >= logq.len) {
                saved += logq.entries;
                logq.file_offset += logq.len;
                logq.len = logq.offset = logq.entries = 0;
            } else if (result == 0) { logq.error = LAP_SD_EIO; logq.retry = now+1500; }
        }
    }
    if ((int32_t)(now-logq.retry) < 0) return;
    if (logq.stage == MKDIR) logq.job = lap_sd_mkdir("/sdcard/pagers");
    else if (logq.stage == FIND_END) logq.job = lap_sd_size(log_path);
    else {
        if (!logq.len) {
            while (next < total && BATCH-logq.len >= ROW_MAX) {
                logq.len += encode(logq.data+logq.len,&history[next++ % RECORDS]);
                ++logq.entries;
            }
        }
        if (!logq.len) return;
        /* Retry a failed/partial FAT write at the same offset. The SDK may
           report EIO after some bytes have already reached the card. */
        logq.job = lap_sd_write(log_path, logq.file_offset+logq.offset,
                                logq.data+logq.offset,logq.len-logq.offset);
    }
    if (logq.job < 0) { logq.error = logq.job; logq.retry = now+500; }
}

void pager_log_status(char *out, int size)
{
    if (logq.error || lost) snprintf(out,size,"SD err %d  saved %u  pending %u  lost %u",
                                     logq.error,saved,total-saved-lost,lost);
    else snprintf(out,size,"Pages %u  SD %u  Capcodes %u%s",total,saved,cap_count,cap_over ? "+" : "");
}
