/* SPDX-License-Identifier: GPL-3.0-only */
#include "napp.h"
#include "pg_dec.h"
#include "pg_lr.h"
#include "pg_view.h"
#include <strings.h>

typedef struct { uint32_t hz; uint16_t baud; uint8_t inv, text; } prefs_t;
static const prefs_t defaults = {152600000u, 1200, 1, 0};
static prefs_t prefs;
static void *mutex;
static pocsag_ctx_t *decoder;
static uint32_t activity_ms;
/* A console stop can arrive after start queued the job but before the SDK
 * has marked it running. Direct starts from a UI key also enter radio(). */
pg_view_t PV;

void pg_lock(void) { napp_mutex_take(mutex); }
void pg_unlock(void) { napp_mutex_give(mutex); }

/* Remember counts for capcodes that fall out of the top 16, so they can
 * overtake the leaders later. Allocate only for capcodes actually heard. */
typedef struct cap_count {
    struct cap_count *next;
    uint32_t capcode, count;
} cap_count_t;
static cap_count_t *caps[256];

static void count_cap(uint32_t cap, uint32_t now)
{
    unsigned bucket = (cap ^ (cap >> 8) ^ (cap >> 16)) & 255;
    cap_count_t *p = caps[bucket];
    while (p && p->capcode != cap) p = p->next;
    if (!p) {
        p = napp_alloc(sizeof(*p));
        if (!p) return;
        p->capcode = cap;
        p->next = caps[bucket];
        caps[bucket] = p;
    }
    uint32_t count = ++p->count;
    unsigned i = 0;
    while (i < PV.top_count && PV.top[i].capcode != cap) i++;
    if (i == PG_TOP) {
        if (count < PV.top[i - 1].count) return;
        i--;
    } else if (i == PV.top_count) PV.top_count++;
    while (i && PV.top[i - 1].count <= count) {
        PV.top[i] = PV.top[i - 1];
        i--;
    }
    PV.top[i] = (pg_cap_t){cap, count, now};
}

/* Called synchronously with the view lock held. This serializes text off,
 * including scrubbing the ring, with the last possible opt-in log line. */
static void page(void *user, const pg_dec_page_t *pg)
{
    (void)user;
    uint32_t now = napp_ms();
    pg_page_t *p = &PV.recent[PV.head];
    *p = (pg_page_t){.napp_ms=now, .capcode=pg->capcode, .func=pg->func,
                     .kind=pg->kind, .len=pg->len, .fixes=pg->fixes, .rssi=PV.rssi_now};
    napp_time_t t;
    if ((p->utc = napp_utc(&t))) { p->h = t.hour; p->m = t.min; p->s = t.sec; }
    char clean[80] = "";
    bool show = PV.text && pg->text;
    if (show) {
        size_t i = 0;
        for (; pg->text[i] && i + 1 < sizeof(clean); i++) {
            char ch = pg->text[i];
            clean[i] = ch >= 32 && ch <= 126 ? ch : '.';
        }
        clean[i] = 0;
        snprintf(p->text, sizeof(p->text), "%.39s", clean);
    }
    PV.head = (PV.head + 1) % PG_RECENT;
    if (PV.count < PG_RECENT) PV.count++;
    PV.pages++;
    PV.change++;
    count_cap(p->capcode, now);
    node_emit("PG capcode=%lu func=%u kind=%c len=%lu fixes=%lu rssi10=%d%s%s",
              (unsigned long)p->capcode, p->func, p->kind, (unsigned long)p->len,
              (unsigned long)p->fixes, p->rssi, show ? " text=" : "", clean);
}

static void activity_tick(uint32_t now)
{
    uint32_t seconds = (now - activity_ms) / 1000;
    if (!seconds) return;
    activity_ms += seconds * 1000;
    if (seconds >= PG_HISTORY) {
        memset(PV.activity, 0, sizeof(PV.activity));
        PV.activity_head = (PV.activity_head + seconds) % PG_HISTORY;
    } else while (seconds--) {
        PV.activity_head = (PV.activity_head + 1) % PG_HISTORY;
        PV.activity[PV.activity_head] = 0;
    }
}

static void update_stats(void)
{
    const pg_dec_stats_t *s = pocsag_stats(decoder);
    PV.change += s->syncs - PV.syncs;
    PV.activity[PV.activity_head] += s->codewords - PV.codewords;
    PV.syncs = s->syncs;
    PV.batches = s->batches;
    PV.codewords = s->codewords;
    PV.bad = s->bad;
    PV.fixed = s->fixed;
    PV.state = s->synced ? PG_SYNCED : PG_LISTENING;
}

static void radio(volatile bool *stop)
{
    pg_lock();
    prefs_t cfg = prefs;
    PV.rssi_now = PV.floor = PG_NO_RSSI;
    pg_unlock();
    if (*stop) return;
    bool sub = cfg.hz < 1000000000u;
    job_band(sub);
    int e = pg_lr_open(cfg.hz, cfg.baud, cfg.inv);
    /* The node and P4 both occasionally see a setup command refused once. */
    if (e && !*stop) e = pg_lr_open(cfg.hz, cfg.baud, cfg.inv);
    uint8_t bytes[PG_READ_MAX];
    uint32_t last_rssi = napp_ms() - 100, last_frame = napp_ms();
    while (!e && !*stop) {
        uint32_t now = napp_ms();
        if (now - last_rssi >= 100) {
            int rssi;
            e = pg_lr_rssi(&rssi);
            if (e) break;
            pg_lock();
            PV.rssi_now = rssi;
            if (PV.floor == PG_NO_RSSI) PV.floor = rssi;
            else if (PV.state != PG_SYNCED) PV.floor = (7 * PV.floor + rssi) / 8;
            pg_unlock();
            last_rssi = now;
        }
        bool gap;
        int n = pg_lr_read(bytes, &gap);
        if (n < 0) { e = n; break; }
        pg_lock();
        activity_tick(now);
        /* Check stop between codewords even after a delayed FIFO service. */
        for (int i = 0; i < n && !*stop; i += 4)
            pocsag_process_bits(decoder, bytes + i, n - i < 4 ? n - i : 4);
        if (gap) pocsag_seam(decoder);
        update_stats();
        pg_unlock();
        if (sub && !*stop && now - last_frame >= (pg_animating ? 40u : 250u)) {
            job_frame(20);
            last_frame = now;
        }
        if (!*stop) napp_sleep_ms(10);
    }
    int close_error = pg_lr_close();
    pg_lock();
    pocsag_seam(decoder);
    PV.state = PG_IDLE;
    pg_unlock();
    if (e || close_error) node_emit("ER pocsag radio %d", e ? e : close_error);
}

static bool valid_prefs(const prefs_t *p)
{
    return p->hz >= 100000000u && p->hz <= 2740000000u &&
           (p->baud == 512 || p->baud == 1200 || p->baud == 2400) &&
           p->inv <= 1 && p->text <= 1;
}

static bool parse_mhz(const char *s, uint32_t *hz)
{
    if (*s < '0' || *s > '9') return false;
    char *end;
    unsigned long mhz = strtoul(s, &end, 10);
    if (mhz > 2740) return false;
    uint32_t value = mhz * 1000000u;
    if (*end == '.') {
        end++;
        unsigned place = 100000;
        while (*end >= '0' && *end <= '9' && place) {
            value += (*end++ - '0') * place;
            place /= 10;
        }
    }
    *hz = value;
    return !*end;
}

/* Called under the view lock, or before registration. */
static void apply_prefs_locked(prefs_t p)
{
    prefs = p;
    PV.hz = p.hz; PV.baud = p.baud; PV.inv = p.inv; PV.text = p.text;
    pocsag_text(decoder, p.text);
    if (!p.text) for (unsigned i = 0; i < PG_RECENT; i++)
        memset(PV.recent[i].text, 0, sizeof(PV.recent[i].text));
}

/* Settings are applied before the job starts (it reads them at its start),
 * and saved only while no radio job runs: an NVS write stalls the flash
 * cache. A change made while it runs is saved when it stops. */
static bool save_due;
static void save_now(void) { if (save_due && !napp_radio_running()) { napp_prefs_save(&prefs, sizeof(prefs)); save_due = false; } }

int pg_cmd(int argc, char **argv)
{
    prefs_t p = prefs;
    if (!argc || (argc == 1 && !strcmp(argv[0], "stat"))) {
        pg_lock();
        node_emit("PG state=%s hz=%lu baud=%u inv=%u text=%u rssi10=%d floor10=%d syncs=%lu batches=%lu codewords=%lu fixed=%lu bad=%lu pages=%lu",
                  PV.state == PG_IDLE ? "idle" : PV.state == PG_SYNCED ? "synced" : "listening",
                  (unsigned long)p.hz, p.baud, p.inv, p.text, PV.rssi_now, PV.floor,
                  (unsigned long)PV.syncs, (unsigned long)PV.batches, (unsigned long)PV.codewords,
                  (unsigned long)PV.fixed, (unsigned long)PV.bad, (unsigned long)PV.pages);
        pg_unlock();
        return 0;
    }
    if (argc == 1 && !strcmp(argv[0], "stop")) {
        napp_radio_stop();
        save_now();
        node_emit("OK pocsag stop");
        return 0;
    }
    bool start = false;
    if (!strcmp(argv[0], "start") && argc <= 4) {
        if (argc > 1 && !parse_mhz(argv[1], &p.hz)) goto usage;
        if (argc > 2) {
            if (!strcmp(argv[2], "512")) p.baud = 512;
            else if (!strcmp(argv[2], "1200")) p.baud = 1200;
            else if (!strcmp(argv[2], "2400")) p.baud = 2400;
            else goto usage;
        }
        if (argc > 3) {
            if (!strcasecmp(argv[3], "I")) p.inv = 1;
            else if (!strcasecmp(argv[3], "N")) p.inv = 0;
            else goto usage;
        }
        if (!valid_prefs(&p)) goto usage;
        start = true;
        if (napp_radio_running()) napp_radio_stop();
    } else if (argc == 2 && !strcmp(argv[0], "text")) {
        if (!strcmp(argv[1], "on")) p.text = 1;
        else if (!strcmp(argv[1], "off")) p.text = 0;
        else goto usage;
    } else goto usage;
    pg_lock();
    if (memcmp(&prefs, &p, sizeof(p))) { apply_prefs_locked(p); save_due = true; }
    pg_unlock();
    save_now();
    if (start) {
        const int e = napp_radio_start();
        if (e) { node_emit("ER pocsag start %d", e); return e; }
        node_emit("OK pocsag %lu %u%c", (unsigned long)p.hz, p.baud, p.inv ? 'I' : 'N');
    } else node_emit("OK pocsag text %s", p.text ? "on" : "off");
    return 0;
usage:
    node_emit("ER pocsag start [MHz] [512|1200|2400] [I|N] | stop | stat | text on|off");
    return -1;
}

static void close_app(void)
{
    save_now();
    pgui_close();
    for (unsigned i = 0; i < 256; i++) while (caps[i]) {
        cap_count_t *p = caps[i]; caps[i] = p->next; free(p);
    }
    pocsag_destroy(decoder);
    napp_mutex_free(mutex);
}

static const napp_t app = {.api=NAPP_API, .name="POCSAG", .draw=pgui_draw, .key=pgui_key,
                           .radio=radio, .cmd=pg_cmd, .close=close_app};

int napp_main(int argc, char **argv)
{
    (void)argc; (void)argv;
    mutex = napp_mutex_new();
    if (!mutex) return -1;
    decoder = pocsag_create_sink(page, NULL);
    if (!decoder) { napp_mutex_free(mutex); return -1; }
    prefs_t p;
    if (!napp_prefs_load(&p, sizeof(p)) || !valid_prefs(&p)) p = defaults;
    apply_prefs_locked(p);
    activity_ms = napp_ms();
    PV.rssi_now = PV.floor = PG_NO_RSSI;
    pgui_open();
    napp_register(&app);
    return 0;
}
