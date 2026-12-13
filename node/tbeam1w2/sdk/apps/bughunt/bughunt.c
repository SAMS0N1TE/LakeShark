/* BUG HUNT, a node app (SDK.md): LakeShark's tracker and bug sweep on the
 * LR2021. Until fw 0.9.0 it was built into the firmware.
 *
 * The detection is LakeShark's own (bh_core, bh_tags, bh_hunt here, byte for
 * byte). This file is the board side LakeShark's app does with its LoRa
 * radio and the C6:
 *
 *   - RF: the LR2021 in GFSK receive with its 512.8 kHz filter, stepped
 *     through the band plan (cell uplinks, ISM 315 / 433.92 / 902-924, the
 *     UHF bug band in ROOM, 2.4 GHz energy) the way LakeShark's LR20xx
 *     scanner does it: standby on the crystal, CalibFE when the tune moved
 *     20 MHz, SetRfFrequency, SetRx, 300 us, GetRssiInst. Real dBm from the
 *     chip's own RSSI, so the core's absolute lines ("strong", "close by")
 *     mean what they mean on LakeShark.
 *   - Bluetooth: the node's own passive BLE observer (napp_ble_adverts) feeds
 *     the tag engine: AirTag / Find My, SmartTag, Tile, Chipolo, Google.
 *   - Wi-Fi: not fed. The node's Wi-Fi belongs to the wardrive and the PAD
 *     route; the core leaves the Wi-Fi verdicts out when it hears no frame.
 *
 * The OLED's I2C bus reads as bursts in sub-GHz, so the sweep
 * never listens while a frame goes out: between passes it asks for one held
 * frame and waits until the OLED says it is on the panel (job_frame).
 *
 *   app do room|car [min] [us|ar|both] [no24]   a sweep (ROOM 2/4/8, CAR 10/15/30 min)
 *   app do hunt <MHz>                             the finder on a frequency
 *   app do hunt ble <aa:bb:cc:dd:ee:ff>           the finder on a Bluetooth device
 *   app do find                                   the verdicts now, as BF lines
 *
 * Lines: BH start|done|hunt, BS (every 10 s), BF (one per verdict), HL (hunt level).
 * Receive only: nothing here transmits. */
#include "napp.h"
#include "bh_view.h"
#include "bh_core.h"
#include "bh_hunt.h"

bh_view_t BV = {.h_now = BH_HNONE, .h_peak = BH_HNONE, .h_floor = BH_HNONE};

enum { OP_SWEEP = 1, OP_HUNT_RF, OP_HUNT_BLE };
static struct {
    uint8_t op, mode, region;
    bool has24;
    uint32_t dur_ms, hz;
    uint8_t addr[6];
} req;

static bh_t *HB;                      /* PSRAM: ~60 kB */
static void *hmux;
static volatile bool ble_feed;       /* adverts go to the core */
static volatile bool ble_hunt;       /* adverts from req.addr go to the meter */
static bool have_sweep;             /* HB holds a sweep's floors (none since boot: HB is all zeros) */
static void *vmux;                   /* the view, against a half-written read */
static int path = -1;                /* the input open now: 0 sub-GHz, 1 2.4 GHz, -1 none */
static bool hf(uint32_t hz) { return hz >= 1500000000u; }

static uint32_t now_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000); }

static const uint8_t ROOM_MIN[] = {2, 4, 8}, CAR_MIN[] = {10, 15, 30};

const char *bh_kind_word(int k)
{
    switch(k) {
    case BH_F_CELL_PERIODIC: return "CELL TRACKER";
    case BH_F_BLE_FOLLOW: return "TAG FOLLOWS";
    case BH_F_WIFI_STREAM: return "WIFI STREAM";
    case BH_F_CARRIER: return "CARRIER";
    case BH_F_STRONG: return "STRONG TX";
    case BH_F_ISM_PERIODIC: return "ISM PERIODIC";
    case BH_F_WIFI_CAM: return "WIFI CAMERA";
    case BH_F_BLE_TAG: return "BLE TAG";
    case BH_F_PHONE: return "PHONE";
    case BH_F_CELL_BURSTS: return "CELL BURSTS";
    case BHV_BLE_SIGNATURE: return "BLE SIGNATURE";
    default: return "?";
    }
}

/* one word for a line */
static const char *kind_tag(int k)
{
    static const char *const T[] = {"?", "cell_periodic", "ble_follow", "wifi_stream", "carrier", "strong", "ism_periodic",
                                    "wifi_cam", "ble_tag", "phone", "cell_bursts"};
    return k == BHV_BLE_SIGNATURE ? "ble_signature" : k > 0 && k <= BH_F_CELL_BURSTS ? T[k] : "?";
}

static bool lock(unsigned ms) { return napp_mutex_take_ms(hmux, ms); }
static void unlock(void) { napp_mutex_give(hmux); }

/* ------------------------------------------------------------ the radio */
/* napp_rssi_*: the LR2021 opened in GFSK receive for RSSI, one look a step */

/* ------------------------------------------------------------ the view */
static void view_bands(uint32_t now)
{
    const int slot = bh_slot_now(HB, now);
    napp_mutex_take(vmux);
    BV.nband = HB->nband < BHV_BANDS ? HB->nband : BHV_BANDS;
    BV.nstep = (unsigned)HB->nstep;
    BV.samples = HB->samples;
    BV.adverts = HB->ble_adverts;
    BV.ref = HB->ref;
    BV.slot = slot < 0 ? 0 : slot >= BHV_SLOTS ? BHV_SLOTS - 1 : slot;
    for(int b = 0; b < BV.nband; b++) {
        const bh_band_t *bd = &HB->band[b];
        bhv_band_t *v = &BV.band[b];
        memcpy(v->name, bd->name, sizeof(v->name));
        v->kind = bd->kind; v->failed = bd->failed; v->peak = bd->peak; v->nburst = bd->nburst;
        int16_t fl = BH_NONE;
        for(int s = bd->first; s < bd->first + bd->count; s++)
            if(HB->step[s].floor != BH_NONE && (fl == BH_NONE || HB->step[s].floor < fl)) fl = HB->step[s].floor;
        v->floor = fl;
        for(int k = 0; k < BHV_SLOTS && k < BH_SLOTS; k++) {
            const bool hot = HB->hslot[b][k] >= 0;
            if(hot) v->hot[k >> 3] |= (uint8_t)(1u << (k & 7));
            else v->hot[k >> 3] &= (uint8_t)~(1u << (k & 7));
        }
    }
    BV.gen++;
    napp_mutex_give(vmux);
}

static bh_find_t F[BH_MAX_FIND];
static void signature_findings(int *n, uint32_t now)
{
    for(int i = 0; i < HB->ble.n; i++) {
        const bw_dev_t *d = &HB->ble.dev[i];
        if(d->succ || now - d->last_ms > 60000u) continue;
        bool hint;
        const char *label = napp_ble_signature(d->addr, d->addr_type, d->raw, d->raw_len, &hint);
        if(!label) continue;
        int k = 0;
        for(; k < *n; k++) {
            if(F[k].target == BH_T_BLE && F[k].addr_type == d->addr_type && !memcmp(F[k].addr, d->addr, 6)) break;
        }
        if(k < *n) {
            /* Keep the sweep's verdict and owner evidence, with the shared name. */
            if(strstr(F[k].title, " Apple devices with owners")) continue;
            strlcpy(F[k].title, label, sizeof(F[k].title));
            if(hint) {
                char detail[sizeof(F[k].detail)];
                snprintf(detail, sizeof(detail), "Unverified hint. %.140s", F[k].detail);
                strlcpy(F[k].detail, detail, sizeof(F[k].detail));
            }
            continue;
        }
        if(d->ad.level || *n >= BHV_FIND) continue;   /* the core may have grouped these trackers */
        bh_find_t *f = &F[(*n)++];
        memset(f, 0, sizeof(*f));
        f->kind = BHV_BLE_SIGNATURE;
        f->target = BH_T_BLE;
        memcpy(f->addr, d->addr, 6);
        f->addr_type = d->addr_type;
        f->level = d->rssi * 10;
        strlcpy(f->title, label, sizeof(f->title));
        snprintf(f->detail, sizeof(f->detail), "%s. Last heard at %d dBm.",
                 hint ? "Unverified hint" : "Bluetooth signature", d->rssi);
    }
}

static void view_findings(uint32_t now, bool say)
{
    int n = bh_findings(HB, now, F, BH_MAX_FIND);
    signature_findings(&n, now);
    int tags = 0;
    for(int i = 0; i < HB->ble.n; i++) if(HB->ble.dev[i].ad.level) tags++;   /* trackers, possible ones too */
    napp_mutex_take(vmux);
    BV.tags = (unsigned)tags;
    BV.nfind = n < BHV_FIND ? n : BHV_FIND;
    for(int i = 0; i < BV.nfind; i++) {
        bhv_find_t *v = &BV.find[i];
        v->kind = F[i].kind; v->conf = F[i].conf; v->target = F[i].target;
        v->khz = F[i].khz; memcpy(v->addr, F[i].addr, 6); v->addr_type = F[i].addr_type;
        v->level = F[i].level; v->period_ms = F[i].period_ms; v->count = F[i].count;
        strlcpy(v->title, F[i].title, sizeof(v->title));
        strlcpy(v->detail, F[i].detail, sizeof(v->detail));
    }
    BV.gen++;
    napp_mutex_give(vmux);
    if(!say) return;
    for(int i = 0; i < n; i++) {
        char where[24];
        if(F[i].target == BH_T_BLE)
            snprintf(where, sizeof(where), "%02x:%02x:%02x:%02x:%02x:%02x", F[i].addr[5], F[i].addr[4], F[i].addr[3],
                     F[i].addr[2], F[i].addr[1], F[i].addr[0]);
        else snprintf(where, sizeof(where), "%lu", (unsigned long)F[i].khz);
        node_emit("BF %d %s %u %s %d %lu %s", i, kind_tag(F[i].kind), F[i].conf, where, F[i].level,
                  (unsigned long)F[i].period_ms, F[i].title);
    }
}

/* ------------------------------------------------------------ sweep */
static uint32_t plan_lf[BH_MAX_STEPS], plan_hf[BH_MAX_STEPS];
static int n_lf, n_hf;

static void feed(uint32_t hz, int tenths)
{
    const uint32_t t = now_ms();
    if(lock(20)) { bh_rf_sample(HB, hz, tenths, t); unlock(); }
}
static void refuse(uint32_t hz) { if(lock(20)) { bh_rf_refused(HB, hz); unlock(); } }

/* One pass of one input. False: the radio failed (the job ends). */
static uint32_t t_open_us, t_lf_us, t_hf_us;   /* the last input switch, the last LF and HF looks */
static bool pass_path(const uint32_t *plan, int n, volatile bool *stop)
{
    if(!n) return true;
    if(path != (int)hf(plan[0])) {
        const int64_t t = esp_timer_get_time();
        const int e = napp_rssi_open(plan[0]);
        path = e ? -1 : hf(plan[0]);
        t_open_us = (uint32_t)(esp_timer_get_time() - t);
        if(e) {
            node_emit("ER bughunt tune %lu %d: band left out", (unsigned long)plan[0], e);
            for(int i = 0; i < n; i++) refuse(plan[i]);
            return false;
        }
    }
    const int64_t t0 = esp_timer_get_time();
    for(int i = 0; i < n && !*stop; i++) {
        int t = 0;
        if(napp_rssi_look(plan[i], &t)) { path = -1; return false; }
        feed(plan[i], t);
    }
    *(hf(plan[0]) ? &t_hf_us : &t_lf_us) = (uint32_t)(esp_timer_get_time() - t0);
    return true;
}

static void run_sweep(volatile bool *stop)
{
    const uint32_t t0 = now_ms();
    if(!lock(200)) return;
    bh_init(HB, req.mode, req.region, req.has24, req.dur_ms, t0);
    have_sweep = true;
    n_lf = n_hf = 0;
    for(int i = 0; i < HB->nstep; i++) {
        const uint32_t hz = HB->step[i].khz * 1000u;
        if(hf(hz)) plan_hf[n_hf++] = hz;
        else plan_lf[n_lf++] = hz;
    }
    unlock();
    napp_mutex_take(vmux);
    memset(BV.band, 0, sizeof(BV.band));
    BV.nfind = 0; BV.passes = 0; BV.pass_ms = 0; BV.tags = 0;
    BV.mode = req.mode; BV.region = req.region; BV.has24 = req.has24; BV.ble = true;
    BV.t0_ms = t0; BV.dur_ms = req.dur_ms; BV.end_ms = 0;
    BV.state = BHV_SWEEP;
    napp_mutex_give(vmux);
    view_bands(t0);
    node_emit("BH start %s %lus steps=%d lf=%d hf=%d bands=%d", req.mode == BH_CAR ? "car" : "room",
              (unsigned long)(req.dur_ms / 1000), HB->nstep, n_lf, n_hf, HB->nband);
    ble_feed = true;
    napp_ble_listen(true);
    path = -1;
    job_frame(150);
    uint32_t t_tick = t0, t_find = t0, t_frame = t0, t_bs = t0, t_pass = t0;
    bool hf_ok = n_hf > 0, lf_ok = true;
    unsigned fails = 0;
    while(!*stop) {
        const uint32_t now = now_ms();
        if(now - t0 >= req.dur_ms) break;
        if(lf_ok && !pass_path(plan_lf, n_lf, stop)) { if(++fails > 4) lf_ok = false; }
        if(hf_ok && !*stop && !pass_path(plan_hf, n_hf, stop)) hf_ok = false;
        if(!lf_ok && !hf_ok) { node_emit("ER bughunt radio"); break; }
        const uint32_t t = now_ms();
        BV.passes++;
        BV.pass_ms = t - t_pass; t_pass = t;
        if(lock(50)) { HB->sweep_ms = BV.pass_ms; unlock(); }
        if(t - t_tick >= 250) {
            t_tick = t;
            if(lock(50)) {
                double la, lo;
                if(napp_gps(&la, &lo)) bw_position(&HB->ble, true, la, lo);
                bh_tick(HB, t);
                view_bands(t);
                if(t - t_find >= 1000) { t_find = t; view_findings(t, false); }
                unlock();
            }
        }
        if(t - t_bs >= 10000) {
            t_bs = t;
            node_emit("BS %lu %u %u %u %d %lums lf=%lums hf=%lums open=%lums", (unsigned long)((t - t0) / 1000), BV.passes,
                      BV.samples, BV.adverts, BV.nfind, (unsigned long)BV.pass_ms, (unsigned long)(t_lf_us / 1000),
                      (unsigned long)(t_hf_us / 1000), (unsigned long)(t_open_us / 1000));
        }
        if(t - t_frame >= 1000) { t_frame = t; job_frame(150); }
    }
    ble_feed = false;
    napp_ble_listen(false);
    const uint32_t end = now_ms();
    if(lock(200)) {
        bh_tick(HB, end);
        view_bands(end);
        view_findings(end, true);
        unlock();
    }
    BV.end_ms = end;
    BV.state = BHV_DONE;
    BV.gen++;
    node_emit("BH done %d %lus %u passes", BV.nfind, (unsigned long)((end - t0) / 1000), BV.passes);
}

/* ------------------------------------------------------------ hunt */
static bh_lvl_t lv;
static bh_range_t rng;
static bh_bursts_t bursts;
static uint32_t hist_t;

static void hunt_level(int tenths, uint32_t now)
{
    bh_lvl_add(&lv, tenths, now);
    bh_range_feed(&rng, bh_lvl_now(&lv, now), now);
    if(req.op == OP_HUNT_RF) bh_bursts_add(&bursts, tenths, -1, now);
}

static void hunt_view(uint32_t now)
{
    if(req.op == OP_HUNT_RF) bh_bursts_tick(&bursts, now);
    const int l = bh_lvl_now(&lv, now);
    napp_mutex_take(vmux);
    BV.h_now = (int16_t)(l == BH_HNONE ? BH_HNONE : l);
    BV.h_peak = lv.peak;
    BV.h_lo = (int16_t)bh_range_lo(&rng); BV.h_hi = (int16_t)bh_range_hi(&rng);
    BV.h_trend = (int8_t)bh_lvl_trend(&lv, 3);
    BV.h_period_ms = bursts.period_ms; BV.h_bursts = (uint16_t)bursts.total;
    BV.h_last_ms = lv.last_ms;
    if(now - hist_t >= 250) {
        hist_t = now;
        memmove(BV.h_hist, BV.h_hist + 1, BHV_HIST - 1);
        const int o = l == BH_HNONE ? -128 : (l - BV.h_floor) / 10;
        BV.h_hist[BHV_HIST - 1] = (int8_t)(o < -127 ? -127 : o > 127 ? 127 : o);
    }
    BV.gen++;
    napp_mutex_give(vmux);
}

static void hunt_start(int floor)
{
    bh_lvl_init(&lv, req.op == OP_HUNT_BLE ? 2500u : 400u);
    bh_range_init(&rng, floor, req.op == OP_HUNT_RF ? 600 : 700, req.op == OP_HUNT_RF ? 3 : 0);
    bh_bursts_init(&bursts, floor);
    hist_t = 0;
    napp_mutex_take(vmux);
    BV.h_target = req.op == OP_HUNT_RF ? BHV_HT_FREQ : BHV_HT_BLE;
    BV.h_khz = req.hz / 1000; memcpy(BV.h_addr, req.addr, 6);
    BV.h_floor = (int16_t)floor; BV.h_now = BH_HNONE; BV.h_peak = BH_HNONE;
    BV.h_bursts = 0; BV.h_period_ms = 0; BV.h_last_ms = 0;
    memset(BV.h_hist, -128, sizeof(BV.h_hist));
    if(req.op == OP_HUNT_RF) snprintf(BV.h_title, sizeof(BV.h_title), "%.3f MHz", req.hz / 1e6);
    else snprintf(BV.h_title, sizeof(BV.h_title), "%02X:%02X:%02X:%02X:%02X:%02X", req.addr[5], req.addr[4], req.addr[3],
                  req.addr[2], req.addr[1], req.addr[0]);
    BV.state = BHV_HUNT;
    BV.gen++;
    napp_mutex_give(vmux);
}

static void run_hunt_rf(volatile bool *stop)
{
    /* the floor: the sweep's for that step when it has one, else the plan's quiet level */
    int floor = -1080;
    if(HB && have_sweep && lock(50)) {
        const int s = bh_step_of(HB, req.hz);
        if(s >= 0 && HB->step[s].floor != BH_NONE) floor = HB->step[s].floor;
        else if(HB->ref != BH_NONE) floor = HB->ref;
        unlock();
    }
    hunt_start(floor);
    if(napp_rssi_open(req.hz)) { node_emit("ER bughunt hunt tune"); BV.state = BHV_IDLE; return; }
    job_frame(150);             /* the screen's I2C burst is over before the reads that set the floor */
    /* The noise here, as this radio hears it: the middle of half a second
     * of reads. One read swings about 16 dB on noise alone (-102 to -86 dBm
     * at 420, 433.92 and 446 MHz in testing), and bursts are measured from
     * this level, so the floor has to be the middle of that spread: from
     * its bottom (the plan's -108 dBm, or the sweep's floor, which follows
     * the lowest reads) the noise counted 25-40 bursts a second on
     * frequencies where nothing sends. */
    {
        static int16_t q[200];
        int n = 0;
        const uint32_t t_end = now_ms() + 500;
        while(n < 200 && now_ms() < t_end && !*stop) {
            int t = 0;
            if(!napp_rssi_now(&t) && t > -1250) q[n++] = (int16_t)t;
            napp_delay_us(2000);
        }
        if(n >= 20) {
            for(int i = 1; i < n; i++) { const int16_t v = q[i]; int j = i; while(j > 0 && q[j - 1] > v) { q[j] = q[j - 1]; j--; } q[j] = v; }
            const int quiet = q[n / 2];
            if(quiet > floor) { floor = quiet; hunt_start(floor); }
        }
    }
    /* and the burst line 15 dB over it: one read of noise is exponential
     * in power, so 10 dB over the middle is crossed once in about a
     * thousand reads (twice a second here, as on 420 MHz with nothing
     * there), 15 dB once in about 50 million */
    bursts.thr = (int16_t)(floor + 150);
    node_emit("BH hunt %lu floor=%d burst=%d", (unsigned long)req.hz, floor, bursts.thr);
    uint32_t t_view = 0, t_frame = now_ms(), t_bl = 0;
    unsigned fails = 0;
    while(!*stop) {
        int t = 0;
        if(napp_rssi_now(&t)) { if(++fails > 50) { node_emit("ER bughunt hunt radio"); break; } napp_sleep_ms(1); continue; }
        fails = 0;
        const uint32_t now = now_ms();
        /* every read, as LakeShark feeds its finder: short bursts at 433.92
         * and 432.5 MHz in testing were real, and averaging hid them */
        if(t > -1250) hunt_level(t, now);
        if(now - t_view >= 50) { t_view = now; hunt_view(now); }
        if(now - t_bl >= 500) {
            t_bl = now;
            node_emit("HL %d %d %d %u %lu", BV.h_now, BV.h_peak, BV.h_trend, BV.h_bursts, (unsigned long)BV.h_period_ms);
        }
        if(now - t_frame >= 250) { t_frame = now; job_frame(100); }
        else napp_delay_us(2000);
    }
    BV.state = BHV_IDLE;
    BV.gen++;
}

static void run_hunt_ble(volatile bool *stop)
{
    hunt_start(-1000);
    node_emit("BH hunt ble %02x:%02x:%02x:%02x:%02x:%02x", req.addr[5], req.addr[4], req.addr[3], req.addr[2], req.addr[1],
              req.addr[0]);
    ble_hunt = true;
    napp_ble_listen(true);
    uint32_t t_bl = 0;
    while(!*stop) {
        napp_sleep_ms(50);
        const uint32_t now = now_ms();
        if(lock(20)) { hunt_view(now); unlock(); }
        if(now - t_bl >= 1000) { t_bl = now; node_emit("HL %d %d %d", BV.h_now, BV.h_peak, BV.h_trend); }
    }
    ble_hunt = false;
    napp_ble_listen(false);
    BV.state = BHV_IDLE;
    BV.gen++;
}

/* BLE host task: every advert the observer hears (napp_ble_adverts). */
static void bh_ble_in(const uint8_t a[6], uint8_t atype, uint8_t pdu, int8_t rssi, const uint8_t *ad, unsigned len)
{
    if(!ble_feed && !ble_hunt) return;
    if(!lock(3)) return;
    const uint32_t now = now_ms();
    if(ble_feed && HB) bh_ble_advert(HB, a, atype, pdu, rssi, ad, len, now);
    if(ble_hunt && !memcmp(a, req.addr, 6)) hunt_level(rssi * 10, now);
    unlock();
}

/* the app's radio job, on the radio task */
static void bh_run(volatile bool *stop)
{
    path = -1;
    if(req.op != OP_HUNT_BLE) {
        /* a clean chip: no IQ session patches left behind (as the mesh job) */
        const int e = napp_radio_reset();
        if(e) { node_emit("ER bughunt reset %d", e); return; }
    }
    if(req.op == OP_SWEEP) run_sweep(stop);
    else if(req.op == OP_HUNT_RF) run_hunt_rf(stop);
    else if(req.op == OP_HUNT_BLE) run_hunt_ble(stop);
}

/* ------------------------------------------------------------ command */
static bool parse_mac(const char *s, uint8_t out[6])
{
    unsigned b[6];
    if(sscanf(s, "%x:%x:%x:%x:%x:%x", &b[0], &b[1], &b[2], &b[3], &b[4], &b[5]) != 6) return false;
    for(int i = 0; i < 6; i++) out[5 - i] = (uint8_t)b[i];   /* written MSB first, kept little endian */
    return true;
}

int bh_cmd(int argc, char **argv)
{
    if(!HB || !hmux || !vmux) { node_emit("ER bughunt memory"); return 0; }
    const char *op = argc > 1 ? argv[1] : "room";
    if(!strcmp(op, "find")) {
        if(lock(200)) { view_findings(now_ms(), true); unlock(); }
        node_emit("OK bughunt find %d", BV.nfind);
        return 0;
    }
    if(!strcmp(op, "hunt")) {
        if(argc < 3) { node_emit("ER bughunt hunt <MHz> | hunt ble <aa:bb:cc:dd:ee:ff>"); return 0; }
        if(!strcmp(argv[2], "ble")) {
            if(argc < 4 || !parse_mac(argv[3], req.addr)) { node_emit("ER bughunt hunt ble <aa:bb:cc:dd:ee:ff>"); return 0; }
            req.op = OP_HUNT_BLE; req.hz = 2440000000u;
        } else {
            const double mhz = atof(argv[2]);
            if(mhz < 150 || mhz > 2500 || (mhz > 1100 && mhz < 1500)) { node_emit("ER bughunt hunt 150..1100 or 1500..2500 MHz"); return 0; }
            req.op = OP_HUNT_RF; req.hz = (uint32_t)(mhz * 1e6 + 0.5);
        }
        const int e = napp_radio_start();
        if(!e) { node_emit("OK bughunt hunt"); oled_screen("napp"); }
        return e;
    }
    const bool car = !strcmp(op, "car");
    if(!car && strcmp(op, "room")) { node_emit("ER bughunt room|car [min] [us|ar|both] [no24] | hunt <MHz>|ble <addr> | find"); return 0; }
    req.op = OP_SWEEP;
    req.mode = car ? BH_CAR : BH_ROOM;
    req.region = BH_REG_US;
    req.has24 = true;
    unsigned min = car ? CAR_MIN[0] : ROOM_MIN[1];
    for(int i = 2; i < argc; i++) {
        if(!strcmp(argv[i], "us")) req.region = BH_REG_US;
        else if(!strcmp(argv[i], "ar")) req.region = BH_REG_AR;
        else if(!strcmp(argv[i], "both")) req.region = BH_REG_BOTH;
        else if(!strcmp(argv[i], "no24")) req.has24 = false;
        else if(atoi(argv[i]) > 0) min = (unsigned)atoi(argv[i]);
    }
    if(min > 60) min = 60;
    req.dur_ms = min * 60000u;
    req.hz = 433920000u;
    const int e = napp_radio_start();
    if(!e) { node_emit("OK bughunt %s %umin", car ? "car" : "room", min); oled_screen("napp"); }
    return e;
}

/* ------------------------------------------------------------ the app */
/* app do ARGS: as the old `bughunt ARGS` */
static int app_cmd(int argc, char **argv)
{
    char *v[12] = {"bughunt"};
    int n = 1;
    for(int i = 0; i < argc && n < 12; i++) v[n++] = argv[i];
    bh_cmd(n, v);
    return 0;
}

static void app_close(void)
{
    bhui_close();
    napp_ble_adverts(NULL);
    free(HB);
    HB = NULL;
    napp_mutex_free(hmux);
    napp_mutex_free(vmux);
    hmux = vmux = NULL;
}

static const napp_t APP = {NAPP_API, "BUG HUNT", bhui_draw, bhui_key, NULL, bh_run, app_cmd, app_close};

int napp_main(int argc, char **argv)
{
    (void)argc; (void)argv;
    hmux = napp_mutex_new();
    vmux = napp_mutex_new();
    HB = napp_alloc(sizeof(bh_t));
    memset(&BV, 0, sizeof(BV));
    BV.h_now = BV.h_peak = BV.h_floor = BH_HNONE;
    bhui_open();
    napp_ble_adverts(bh_ble_in);
    napp_register(&APP);
    return 0;
}
