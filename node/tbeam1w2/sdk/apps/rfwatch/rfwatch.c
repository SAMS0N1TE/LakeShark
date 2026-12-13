/* RF WATCH: drone control links and video, from RF alone, on the LR2021. A
 * node app (SDK.md); until fw 0.8.0 it was DRONES > RF WATCH in the
 * firmware. LakeShark's drone watch evidence (dwatch.c, lr_link_detect.c)
 * fed by one radio job that takes turns of two seconds:
 *
 *   ELRS 900  carrier bursts on the ExpressLRS 900 channel plans (FCC915:
 *             52 x 500 kHz from 902.25 MHz, EU868: 14 from 863.25), 27 ms on
 *             each, RSSI read as fast as the bus goes; burst starts go to
 *             LakeShark's link cadence test (lr_link_detect), which names
 *             ELRS or Crossfire hopping by its packet rate. Five turns on one
 *             plan, then the other.
 *   900 HOP   sequential RSSI rows, 71 bins over 860..930 MHz: narrow bursts
 *             that land on five channels at a steady cadence.
 *   2.4       rows of 84 bins over 2400..2483.5 MHz, to two tests: wide
 *             repeated bursts off the Wi-Fi channels and beacon cadence
 *             (2.4 WIDE, a digital video link maybe), and narrow hops (ELRS
 *             2.4 by RSSI; LakeShark's LoRa preamble listen is not here).
 *   REMOTE ID the node's Remote ID table (DRONES), which the watch keeps the
 *             BLE observer on for.
 *
 * Everything but Remote ID is POSSIBLE or LIKELY, never an identity. The
 * OLED holds its frame during the 900 MHz turns (job_frame) and runs freely
 * during 2.4 GHz turns. Receive only.
 *
 * Console: app do on | off | list | clear | src elrs900|elrs24|hopper900|wide24|rid on|off
 * Lines: DW (list), DA new|closer (a notice), DS (a cycle), DWS (list end). */
#include "napp.h"
#include "dwatch.h"

enum { SLICE_US = 2000000, DWELL_US = 27000, PLAN_TURNS = 5 };
typedef struct { uint32_t first; unsigned n, mhz; } plan_t;
static const plan_t PLAN[2] = {{902250000u, 52, 915}, {863250000u, 14, 868}};

/* what the screen shows of the job; the radio task writes it */
static struct {
    volatile bool on;
    volatile uint8_t turn;
    uint32_t cycles, looks, bursts, rows9, rows24, cycle_ms;
    uint16_t row9_ms, row24_ms;
    int16_t floor9, floor24;
    volatile uint32_t alert_gen;
    char alert[24];
} wv;

static lr_link_detect_t link;
static struct { unsigned plan, turns, slot; int64_t since; } lc;
static dw_entry_t snap[DW_ENTRIES];
static ls_rid_drone_t rid[LS_RID_MAX];
static float row[96];

static const char *conf_word(dw_confidence_t c) { return c == DW_CONFIRMED ? "confirmed" : c == DW_LIKELY ? "likely" : "possible"; }
static const char *trend_word(dw_trend_t t) { return t == DW_APPROACHING ? "closer" : t == DW_RECEDING ? "away" : "steady"; }

/* DW/DA line: <src> <confidence> <MHz|-> <dBm|-> <trend> <dB/10s> <label> [rate= score= ch= hits=] [id=] age= */
static void say(const char *head, const dw_entry_t *e, int64_t now)
{
    char mhz[16] = "-", lvl[12] = "-", label[17], extra[64] = "", id[48] = "";
    if(e->centre_hz) snprintf(mhz, sizeof(mhz), "%.3f", e->centre_hz / 1e6);
    if(e->level) snprintf(lvl, sizeof(lvl), "%.0f", e->rssi_dbm);
    strlcpy(label, e->channel[0] ? e->channel : "-", sizeof(label));
    for(char *p = label; *p; p++) if(*p == ' ') *p = '_';
    if(e->link_rate_hz)
        snprintf(extra, sizeof(extra), " rate=%u score=%u ch=%u hits=%u", e->link_rate_hz, e->link_score, e->link_channels,
                 e->link_hits);
    if(e->identity[0]) {
        snprintf(id, sizeof(id), " id=%s", e->identity);
        for(char *p = id + 4; *p; p++) if(*p == ' ') *p = '_';
    }
    node_emit("%s %s %s %s %s %s %+.1f %s%s%s age=%lu", head, dw_source_name(e->source), conf_word(e->confidence), mhz, lvl,
              trend_word(e->trend), e->db_per_10s, label, extra, id, (unsigned long)((now - e->last_us) / 1000000));
}

static void notice(const dw_entry_t *e, bool approaching, void *ctx)
{
    (void)ctx;
    say(approaching ? "DA closer" : "DA new", e, esp_timer_get_time());
    strlcpy(wv.alert, e->identity[0] ? e->identity : dw_source_label(e->source), sizeof(wv.alert));
    wv.alert_gen++;
}

/* ------------------------------------------------------------ turns */
/* ELRS 900: one turn of carrier-burst dwells on the current channel plan. */
static int turn_link(int64_t end, volatile bool *stop)
{
    const plan_t *p = &PLAN[lc.plan];
    int64_t now = esp_timer_get_time();
    /* coverage carries across turns; hits and cadence older than a minute go */
    if(!lc.turns || now - lc.since > 60000000) { lr_link_init(&link, 0); lc.since = now; lc.slot = 0; }
    job_band(true);
    int e = napp_rssi_open(p->first + p->n / 2 * 500000u);
    if(e) return e;
    job_frame(150);
    const int64_t before = link.last_us;
    int64_t frame_at = esp_timer_get_time();
    while(!*stop && esp_timer_get_time() + DWELL_US < end) {
        /* every other step from the far end, so a hopper a fixed offset
         * ahead of the sweep is not followed */
        const unsigned s = lc.slot, index = s & 1 ? p->n - 1 - s / 2 : s / 2, ch = index * 9 % p->n;
        if((e = napp_rssi_tune(p->first + ch * 500000u))) return e;
        lr_burst_t burst = {0};
        const int64_t dwell_end = esp_timer_get_time() + DWELL_US;
        int64_t t;
        while((t = esp_timer_get_time()) < dwell_end) {
            int tenths;
            if((e = napp_rssi_now(&tenths))) return e;
            link.probes[ch]++;
            wv.looks++;
            int64_t edge;
            if(lr_link_burst(&burst, tenths / 10.0f, esp_timer_get_time(), &edge)) { lr_link_hit(&link, ch, edge); wv.bursts++; }
        }
        lc.slot = (s + 1) % p->n;
        if(t - frame_at >= 1000000) { job_frame(150); frame_at = esp_timer_get_time(); }
        else napp_sleep_ms(1);
    }
    if(link.last_us > before) {
        const lr_link_result_t r = lr_link_result(&link);
        dw_link(&r, p->mhz, p->first + link.last_channel * 500000u, link.hits[link.last_channel], link.last_us);
    }
    if(++lc.turns >= PLAN_TURNS) { lc.turns = 0; lc.plan ^= 1; }
    return 0;
}

/* 900 HOP or 2.4: rows until the turn ends. */
static int turn_rows(bool hf, int64_t end, volatile bool *stop)
{
    const uint32_t lo = hf ? 2400000000u : 860000000u, hi = hf ? 2483500000u : 930000000u;
    const unsigned n = hf ? 84 : 71;
    job_band(!hf);
    int e = napp_rssi_open(lo);
    if(e) return e;
    if(!hf) job_frame(150);
    int64_t frame_at = esp_timer_get_time(), took = 0;
    while(!*stop) {
        const int64_t t0 = esp_timer_get_time();
        if(t0 + took >= end) break;
        int lowest = 0;
        for(unsigned i = 0; i < n; i++) {
            int tenths;
            if((e = napp_rssi_look(lo + (uint32_t)((uint64_t)(hi - lo) * i / (n - 1)), &tenths))) return e;
            row[i] = tenths / 10.0f;
            if(!i || tenths < lowest) lowest = tenths;
        }
        const int64_t us = esp_timer_get_time();
        took = us - t0;
        if(hf) {
            dw_spectrum(DW_WIDE24, row, n, lo, hi, us);
            dw_spectrum(DW_ELRS24, row, n, lo, hi, us);
            wv.rows24++;
            wv.floor24 = (int16_t)lowest;
            wv.row24_ms = (uint16_t)(took / 1000);
        } else {
            dw_spectrum(DW_HOPPER900, row, n, lo, hi, us);
            wv.rows9++;
            wv.floor9 = (int16_t)lowest;
            wv.row9_ms = (uint16_t)(took / 1000);
        }
        if(!hf && us - frame_at >= 1000000) { job_frame(150); frame_at = esp_timer_get_time(); }
        else napp_sleep_ms(1);
    }
    return 0;
}

/* Remote ID aircraft into the watch, and old entries out. */
static void pull_rid(int64_t now)
{
    if(dw_source_enabled(DW_RID)) {
        const size_t n = ls_rid_snapshot(rid, LS_RID_MAX, now);
        for(size_t i = 0; i < n; i++) dw_rid(rid[i].serial, rid[i].rssi, rid[i].uas_id, rid[i].last_us);
    }
    dw_expire(now);
}

static const char *const TURN_NAME[] = {"elrs900", "hopper900", "band24"};
static bool turn_on(int t)
{
    if(t == 0) return dw_source_enabled(DW_ELRS900);
    if(t == 1) return dw_source_enabled(DW_HOPPER900);
    return dw_source_enabled(DW_WIDE24) || dw_source_enabled(DW_ELRS24);
}

static void radio(volatile bool *stop)
{
    dw_alerts(true);
    napp_ble_listen(dw_source_enabled(DW_RID));
    memset(&lc, 0, sizeof(lc));
    const uint32_t keep_gen = wv.alert_gen;
    memset(&wv, 0, sizeof(wv));
    wv.alert_gen = keep_gen;
    wv.on = true;
    wv.turn = 0xFF;
    node_emit("OK rfwatch on");
    int64_t cycle_at = esp_timer_get_time();
    uint32_t looks0 = 0, bursts0 = 0, r90 = 0, r240 = 0;
    int t = -1, fails = 0;
    while(!*stop) {
        int next = t;
        for(int k = 0; k < 3; k++) {
            next = (next + 1) % 3;
            if(turn_on(next)) break;
        }
        if(!turn_on(next)) { pull_rid(esp_timer_get_time()); napp_sleep_ms(200); t = -1; continue; }
        if(next <= t) {
            const int64_t now = esp_timer_get_time();
            wv.cycle_ms = (uint32_t)((now - cycle_at) / 1000);
            wv.cycles++;
            node_emit("DS cycle=%lu ms looks=%lu bursts=%lu rows9=%lu (%u ms) rows24=%lu (%u ms) floor9=%.1f floor24=%.1f live=%u",
                      (unsigned long)wv.cycle_ms, (unsigned long)(wv.looks - looks0), (unsigned long)(wv.bursts - bursts0),
                      (unsigned long)(wv.rows9 - r90), wv.row9_ms, (unsigned long)(wv.rows24 - r240), wv.row24_ms,
                      wv.floor9 / 10.0, wv.floor24 / 10.0, (unsigned)dw_count());
            looks0 = wv.looks; bursts0 = wv.bursts; r90 = wv.rows9; r240 = wv.rows24;
            cycle_at = now;
        }
        t = next;
        wv.turn = (uint8_t)t;
        const int64_t end = esp_timer_get_time() + SLICE_US;
        const int err = t == 0 ? turn_link(end, stop) : turn_rows(t == 2, end, stop);
        pull_rid(esp_timer_get_time());
        /* a setup the radio refuses now and then (GetErrors after it says
         * why): report it, open again next turn, give up after three */
        if(err) {
            node_emit("ER rfwatch %s radio %d errors=%08x", TURN_NAME[t], err, napp_radio_errors());
            if(++fails >= 3) break;
            napp_sleep_ms(50);
        } else fails = 0;
    }
    napp_ble_listen(false);
    wv.on = false;
    wv.turn = 0xFF;
}

/* ------------------------------------------------------------ the screen */
static const char *const TURN[3] = {"ELRS 900", "900 HOP", "2.4 GHZ"};
static dw_entry_t view[DW_ENTRIES];
static int nview, sel, top;
static uint32_t seen_alert;

static bool watching(void) { return napp_radio_running(); }
static void refresh(void) { nview = (int)dw_snapshot(view, DW_ENTRIES); if(sel >= nview) sel = nview ? nview - 1 : 0; }
static const char *conf_tag(const dw_entry_t *e)
{
    return e->confidence == DW_CONFIRMED ? "RID" : e->confidence == DW_LIKELY ? "LIKELY" : "MAYBE";
}

static void draw(uint32_t now)
{
    (void)now;
    refresh();
    char b[24];
    const bool on = watching();
    const unsigned turn = wv.turn;
    if(!nview) {
        clear();
        header("RF WATCH", on && turn < 3 ? TURN[turn] : NULL);
        if(!on) { empty_note("not watching", "OK: WATCH"); return; }
        empty_note("nothing hopping", "ELRS, HOPPERS, WIDE 2.4");
        if(wv.cycles) {
            snprintf(b, sizeof(b), "FLOOR %.0f / %.0f", wv.floor9 / 10.0, wv.floor24 / 10.0);
            strip(b, NULL);
        }
        return;
    }
    const int64_t t = esp_timer_get_time();
    row_t r[DW_ENTRIES];
    memset(r, 0, sizeof(r));
    for(int k = 0; k < nview; k++) {
        const dw_entry_t *e = &view[k];
        if(e->identity[0]) snprintf(r[k].label, sizeof(r[k].label), "%.15s", upper(e->identity));
        else snprintf(r[k].label, sizeof(r[k].label), "%s", dw_source_label(e->source));
        snprintf(r[k].state, sizeof(r[k].state), "%s", conf_tag(e));
        char g[8], f[12] = "", lvl[16] = "";
        age_str(g, sizeof(g), (uint32_t)((t - e->last_us) / 1000));
        if(e->centre_hz) snprintf(f, sizeof(f), "%.1f", e->centre_hz / 1e6);
        if(e->link_rate_hz) snprintf(lvl, sizeof(lvl), "%uHZ", e->link_rate_hz % 10000u);
        else if(e->level) snprintf(lvl, sizeof(lvl), "%.0fDB", e->rssi_dbm);
        const char *tr = e->trend == DW_APPROACHING ? "CLOSER" : e->trend == DW_RECEDING ? "AWAY" : NULL;
        snprintf(r[k].info, sizeof(r[k].info), "%.9s %.6s %s%s%.5s", f, lvl, tr ? tr : "", tr ? " " : "", g);
        r[k].ic = e->trend == DW_APPROACHING ? &IC_STAR : NULL;
    }
    snprintf(b, sizeof(b), "%d", nview);
    list_draw(on ? "RF WATCH" : "RF (OFF)", b, r, nview, &sel, &top);
}

static void start(uint32_t now)
{
    const int e = napp_radio_start();
    if(e < 0) toast("RADIO BUSY", now);
}

static bool key(int k, uint32_t now)
{
    if(k == UI_OK) {
        if(!watching()) start(now);
        return true;
    }
    if(!nview) return k == UI_UP || k == UI_DOWN || k == UI_RIGHT;
    if(k == UI_UP) { sel = (sel + nview - 1) % nview; return true; }
    if(k == UI_DOWN) { sel = (sel + 1) % nview; return true; }
    return k == UI_RIGHT;
}

/* a new or closer link: a toast wherever the screen is */
static void tick(uint32_t now)
{
    if(!napp_alert_on()) { seen_alert = wv.alert_gen; return; }
    if(wv.alert_gen != seen_alert) {
        seen_alert = wv.alert_gen;
        char t[32];
        snprintf(t, sizeof(t), "RF %.20s", upper(wv.alert));
        toast(t, now);
    }
}

/* ------------------------------------------------------------ console */
static int cmd(int argc, char **argv)
{
    const char *a = argc ? argv[0] : "list";
    if(!strcmp(a, "on")) {
        const int e = watching() ? 0 : napp_radio_start();
        if(e) node_emit("ER rfwatch on %d", e);
        return 0;
    }
    if(!strcmp(a, "off")) {
        napp_radio_stop();
        node_emit("OK rfwatch off");
        return 0;
    }
    if(!strcmp(a, "src") && argc > 2) {
        for(int s = 0; s < DW_SOURCES; s++)
            if(!strcmp(argv[1], dw_source_name((dw_source_t)s))) {
                dw_source_enable((dw_source_t)s, !strcmp(argv[2], "on"));
                node_emit("OK rfwatch src %s %s", argv[1], dw_source_enabled((dw_source_t)s) ? "on" : "off");
                return 0;
            }
    }
    if(!strcmp(a, "clear")) { dw_clear(); node_emit("OK rfwatch clear"); return 0; }
    if(strcmp(a, "list")) {
        node_emit("ER app do on|off|list|clear|src elrs900|elrs24|hopper900|wide24|rid on|off");
        return 0;
    }
    const int64_t now = esp_timer_get_time();
    const size_t n = dw_snapshot(snap, DW_ENTRIES);
    for(size_t i = 0; i < n; i++) {
        char head[16];
        snprintf(head, sizeof(head), "DW %u", (unsigned)i + 1);
        say(head, &snap[i], now);
    }
    char src[64] = "";
    for(int s = 0; s < DW_SOURCES; s++)
        if(!dw_source_enabled((dw_source_t)s)) { strlcat(src, " -", sizeof(src)); strlcat(src, dw_source_name((dw_source_t)s), sizeof(src)); }
    node_emit("DWS %u %s cycle=%lu%s", (unsigned)n, wv.on ? "on" : "off", (unsigned long)wv.cycle_ms, src);
    return 0;
}

static void close_app(void) { dw_notice_hook(NULL, NULL); dw_lock_close(); }

static const napp_t APP = {NAPP_API, "RF WATCH", draw, key, tick, radio, cmd, close_app};

int napp_main(int argc, char **argv)
{
    (void)argc; (void)argv;
    dw_lock_open();
    dw_reset();
    dw_notice_hook(notice, NULL);
    wv.turn = 0xFF;
    napp_register(&APP);
    return 0;
}
