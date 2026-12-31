/* SPDX-License-Identifier: GPL-3.0-only */
#include "history.h"
#include "lakeshark_app.h"
#include <stdio.h>
#include <string.h>

enum { RECORDS = 64, KEEP = 160, CAPS = 256, EVENTS = 2048, BATCH = 8192, REPEAT_MS = 15*60*1000, TOGETHER_MS = 5000 };
enum log_stage { MKDIR, FIND_END, WRITE };
static const char log_path[] = "/sdcard/pagers/messages.jsonl";
static pager_record_t history[RECORDS];     /* on their way to the card, every copy */
static pager_record_t shown[KEEP];          /* one line a message, oldest first */
static int kept;
static pager_event_t event[EVENTS];
static uint32_t events;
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
    kept = 0;
    events = 0;
    memset(&logq,0,sizeof(logq));
    logq.job = -1;
}

const pager_record_t *pager_history_get(int i)
{
    return i >= 0 && i < kept ? &shown[kept-1-i] : NULL;
}
const pager_cap_t *pager_cap_get(int i)
{
    return i >= 0 && (unsigned)i < cap_count ? &caps[i] : NULL;
}

int pager_cap_find(uint64_t address, int protocol)
{
    for (unsigned i = 0; i < cap_count; ++i) if (caps[i].address == address && caps[i].protocol == protocol) return (int)i;
    return -1;
}
const pager_event_t *pager_event_get(int i)
{
    return i >= 0 && i < EVENTS && (uint32_t)i < events ? &event[(events-1-(uint32_t)i)%EVENTS] : NULL;
}

int pager_cap_with(int cap, int *times)
{
    static uint16_t seen[CAPS];
    static uint32_t mark[CAPS];
    memset(seen,0,sizeof(seen));
    memset(mark,0,sizeof(mark));
    const pager_event_t *a, *b;
    for (int i = 0; (a = pager_event_get(i)); ++i) {
        if (a->cap != cap) continue;
        for (int side = -1; side <= 1; side += 2)
            for (int j = i + side; j >= 0 && (b = pager_event_get(j)); j += side) {
                const uint32_t apart = side < 0 ? b->ms - a->ms : a->ms - b->ms;
                if (apart > TOGETHER_MS) break;
                if (b->cap == cap || mark[b->cap] == (uint32_t)i+1) continue;   /* once for each page of its */
                mark[b->cap] = (uint32_t)i+1;
                ++seen[b->cap];
            }
    }
    const pager_cap_t *c = pager_cap_get(cap);
    const uint32_t have = events < EVENTS ? events : EVENTS;
    float all = 1;                                      /* how long these pages took to come */
    if (have) all += (float)(event[(events-1)%EVENTS].ms - event[(events-have)%EVENTS].ms);
    int best = -1;
    float over = 0;
    *times = 0;
    for (unsigned i = 0; c && i < cap_count; ++i) {
        float chance = (float)caps[i].count * 2*TOGETHER_MS / all;
        if (chance > 1) chance = 1;
        chance *= (float)c->count;
        if (seen[i] < 3 || 2u*seen[i] < c->count || (float)seen[i] < 2*chance || (float)seen[i] - chance <= over) continue;
        over = (float)seen[i] - chance;
        *times = seen[i];
        best = (int)i;
    }
    return best;
}

uint32_t pager_cap_every(int cap)
{
    static uint32_t gap[64];
    int n = 0;
    uint32_t last = 0;
    bool have = false;
    const pager_event_t *e;
    for (int i = 0; n < 64 && (e = pager_event_get(i)); ++i) {
        if (e->cap != cap) continue;
        if (have && last - e->ms > 5000) {              /* a repeat straight after is the same page */
            int at = n++;
            while (at > 0 && gap[at-1] > last - e->ms) { gap[at] = gap[at-1]; --at; }
            gap[at] = last - e->ms;
        }
        last = e->ms;
        have = true;
    }
    return n >= 3 ? gap[n/2] : 0;
}

static void show(const pager_record_t *r)
{
    for (int i = kept-1; i >= 0 && r->ms - shown[i].ms < REPEAT_MS; --i) {
        const int filled = lap_pager_same(&shown[i].page,&r->page);
        if (filled < 0) continue;
        pager_record_t old = shown[i];
        memmove(&shown[i],&shown[i+1],(size_t)(kept-1-i)*sizeof(shown[0]));
        old.ms = r->ms;
        old.hz = r->hz;
        old.page.quality = r->page.quality;
        memcpy(old.time,r->time,sizeof(old.time));
        if (old.times < 65535) ++old.times;
        old.filled = (uint16_t)(old.filled + filled);
        shown[kept-1] = old;
        return;
    }
    if (kept == KEEP) { memmove(shown,shown+1,(KEEP-1)*sizeof(shown[0])); --kept; }
    shown[kept++] = *r;
}

void pager_history_add(const lap_pager_page_t *page, uint32_t hz, unsigned flags)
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
    r->times = 1;
    r->filled = 0;
    show(r);
    int i = pager_cap_find(page->address,page->protocol);
    if (i < 0) {
        if (cap_count == CAPS) { ++cap_over; return; }
        i = (int)cap_count++;
        caps[i] = (pager_cap_t){.address=page->address,.protocol=page->protocol,.first_ms=r->ms};
    }
    ++caps[i].count;
    caps[i].last_ms = r->ms;
    caps[i].hz = hz;
    caps[i].baud = page->baud;
    if (page->type == 'A') ++caps[i].words;
    else if (page->type == 'N') ++caps[i].digits;
    else if (page->type == 'T') ++caps[i].tones;
    event[events++ % EVENTS] = (pager_event_t){r->ms,(uint16_t)i};
}

/* Space for 6 bytes per text byte (JSON control escapes), metadata and LF. */
#define ROW_MAX (6*LAP_PAGER_TEXT+320)
static int encode(char *out, const pager_record_t *r)
{
    const lap_pager_page_t *p = &r->page;
    int n = snprintf(out, ROW_MAX, "{\"time\":\"%s\",\"app_ms\":%lu,\"hz\":%lu,"
        "\"protocol\":\"%s\",\"bps\":%u,\"levels\":%u,\"capcode\":%llu,\"function\":%u,"
        "\"type\":\"%c\",\"source\":\"%s\",\"bits_fixed\":%u,\"letters_lost\":%u,\"offset_hz\":%d,\"text\":\"", r->time,(unsigned long)r->ms,
        (unsigned long)r->hz,p->protocol == LAP_PAGER_FLEX ? "FLEX" : "POCSAG",p->baud,
        p->protocol == LAP_PAGER_FLEX ? p->levels : 2,(unsigned long long)p->address,
        p->function,p->type,r->source,p->fixed,p->lost,p->offset_hz);
    for (const unsigned char *s = (const unsigned char *)p->text; *s; ++s) {
        if (*s == LAP_PAGER_LOST) { memcpy(out+n,"\\ufffd",6); n += 6; }   /* did not get through */
        else if (*s < 32) n += snprintf(out+n,7,"\\u%04x",*s);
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
