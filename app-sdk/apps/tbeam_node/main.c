/* NODE: the LakeShark P4 drives a LakeShark Node (T-Beam 1W2, ESP32-S3 +
 * LR2021) over Bluetooth. The P4 is the central, the node a peripheral, and
 * the link is text: one command line written to CMD, event lines notified on
 * EVT (node/tbeam1w2/PROTOCOL.md).
 *
 * Link: scan for the node's service UUID, an LS-NODE- name or its status
 * bytes; connect; discover the service, CMD, EVT and EVT's CCCD; subscribe.
 * The node then says HI by itself. Commands go one at a time through a small
 * queue (the board's client runs one GATT procedure at a time), as write
 * without response (lap_gatt_write_cmd) when the line fits mtu - 3 and the
 * characteristic takes it, else as a write request. A failed write is tried
 * once more after the next LAP_GATT_COMPLETE (or 250 ms, whichever first).
 * A buffer of LAP_GATT_VALUE_MAX bytes for lap_ble_event_next makes the
 * board ask for a bigger MTU (API 2.9), so a notification carries up to
 * mtu - 3 bytes; node_rx joins them into lines.
 *
 * Screens: LINK, WATCH, SURVEY, WARDRIVE, CENSUS, MIRROR, MESH (1-7, TAB, VIEW).
 * Carriers keying up and down (CA) and trackers (DT) go on the board's
 * timeline with lap_emit. A background service keeps the link and the
 * timeline going after the screen closes (OPTIONS > LINK > KEEP LINK).
 *
 * Keys: 1-7/TAB views, v VIEW list, o OPTIONS, f frequencies, w start,
 * x stop, h clear, s shot/rescan, c connect, r reconnect, d unlink,
 * p ping, t status, n note/next, a alert, LEFT/RIGHT survey cursor. */
#include "lakeshark_app.h"
#include "lakeshark_ui.h"
#include "lap_scroll.h"
#include "node.h"
#include "node_mesh.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define A(fg) LAP_ATTR((fg), LAP_BLACK)
#define DEVS 10
#define QMAX 10
#define QW 240
#define PUBQ 8
#define EMQ 16
#define ALERTQ 32
#define STALE_MS 15000u
#define SETUP_MS 10000u        /* a discovery step with no answer */
#define WRITE_MS 3000u         /* a write with no WRITTEN */
#define RETRY_MS 250u

/* Host builds only (lssim): the simulator's GATT peer is a battery service,
   so take its notify characteristic as EVT and CMD to drive the real link
   code with scripted notifications. Never compiled into the .lap. */
#if !defined(__riscv)
#define NODE_SIM_FALLBACK 1
#endif

LAP_ICON_PX("....................",
            "........eeee........",
            ".......e....e.......",
            "......e..ee..e......",
            ".........ee.........",
            ".........66.........",
            "....66666666666.....",
            "...6............6...",
            "...6.2.2.2.2.2..6...",
            "...6.2.2.2.2.2..6...",
            "...6............6...",
            "...6..bbbbbbbb..6...",
            "...6..b......b..6...",
            "...6..bbbbbbbb..6...",
            "....66666666666.....",
            "....................",
            "..3.3.3.3.3.3.3.3...",
            "....................");

enum { V_LINK, V_WATCH, V_SURVEY, V_WARD, V_CENSUS, V_MIRROR, V_MESH,
       V_WA, V_PAGERS, V_METERS, V_SUB, V_COUNT };
static const char *const VIEW_NAME[V_COUNT] = {
    "LINK", "CARRIER WATCH", "SURVEY", "WARDRIVE", "CENSUS", "MIRROR", "MESH",
    "WATCH", "PAGERS", "METERS", "SUB-GHZ" };
static const char *const VIEW_SHORT[] = { "LNK", "WCH", "SRV", "WRD", "CEN", "MIR", "MSH" };
static const char *const VIEW_ABOUT[V_COUNT] = {
    "node, status, events", "channel activity, key-ups", "peak-hold spectrum",
    "Wi-Fi, BLE, trackers", "burst carriers", "the node's OLED", "Meshtastic and MeshCore heard",
    "WARDRIVE category alerts", "POCSAG metadata", "ERT consumption", "captures and replay" };

static const char *const MESH_TAG[] = { "LF", "MF", "SF", "LS", "MS", "SS", "LM", "MC" };
static const char *const MESH_UP[] = { "LONG FAST", "MEDIUM FAST", "SHORT FAST", "LONG SLOW", "MEDIUM SLOW",
                                       "SHORT SLOW", "LONG MODERATE", "MESHCORE" };
#define MESH_PRESETS 8
static const char *const TX_APPS[] = { "meshtastic" };

/* Link states. */
enum { L_SCAN, L_CONNECTING, L_SVC, L_CHR, L_DSC, L_SUB, L_READY };
enum { DLG_NONE, DLG_CHANS, DLG_NOTE };
enum { PAD_NONE, PAD_SV_HI };

typedef struct {
    uint8_t addr[6], type;
    char name[32];
    int8_t rssi;
    uint32_t last;
    bool status;
    uint8_t job, wd, batt;
} found_t;

static struct {
    bool ready;
    node_t *n;
    node_rx_t rx;

    /* finding */
    bool fitted;
    int scan;
    found_t dev[DEVS];
    int ndev, dsel;

    /* the link */
    int link, conn;
    uint8_t peer[6], peer_type;
    char peer_name[32];
    bool have_peer;
    uint16_t svc_start, svc_end, cmd_h, cmd_props, evt_h, evt_end, cccd;
    uint16_t decl[16];
    int ndecl;
#if NODE_SIM_FALLBACK
    uint16_t any_start, any_end, any_notify, any_props;
#endif
    bool issued, busy;
    uint32_t busy_at;
    int mtu;
    int8_t rssi;
    uint32_t info_at, linked_at, hello_at;
    uint32_t lost, reconnect_at;

    /* commands */
    char q[QMAX][QW];
    int qh, qn;
    bool writing, retry_wait, last_cmd;
    int tries, write_op;
    uint32_t retry_at, sent, write_errors;

    /* the timeline */
    lap_decoded_t emq[EMQ];
    int emh, emn;
    uint32_t emitted, emit_lost;
    node_alert_t aq[ALERTQ];
    unsigned alert_head, alert_count;
    uint32_t alert_at, ble_dropped;

    /* position */
    int gps_lease;
    lap_gps_t fix;
    uint32_t fix_at;
    node_pos_t pos;
    char pos_src[8];

    /* settings */
    bool auto_rc, keep_bg, trk_alert, trk_chirp;
    bool mouse_ready;
    uint32_t mouse_request_at;
    int w_thr, w_bw, s_k, c_k, c_thr, oled;
    uint32_t wlist[NODE_WATCH_MAX];
    int wn;
    uint32_t s_lo, s_hi, c_hz;

    /* the screen */
    int view, cursor, live_top, live_max, live_row_height;
    lap_scroll_t live_drag;
    int ky, kh, nkeys;
    lap_btn_t keys[6];
    char kval[6][16];
    lap_chip_t left[5], right[2];
    char chip[6][16];
    char msg[96];
    uint32_t msg_at;
    bool msg_warn;
    int dlg, dlg_kind, pad_next;
    uint32_t shot_at;
    int list_y, list_rows;
    int tabs_y, tabs_x[V_WA + 1];
    uint32_t picker_ids[NODE_CAPTURES];
    char picker_files[NODE_SUB_FILES][33];
    int picker_count;
    bool picker_play;
    lap_service_t svc;

    nm_t m;
    nm_rx_t mrx;
    nm_join_t tj;
    int m_preset, m_dbm;
    bool ipc_on;
    uint32_t m_put, m_refused, pub_sent, pub_lost;
    struct { uint8_t topic, len; uint8_t d[NM_IPC_DATA]; } pq[PUBQ];
    int pqh, pqn;
} s;

static uint8_t evbuf[LAP_GATT_VALUE_MAX];   /* more than 20 bytes: the board asks for a bigger MTU */
static uint8_t adbuf[LAP_BLE_AD_MAX];
static char line_buf[160];

/* ---- small helpers ---------------------------------------------------------- */

static void say(bool warn, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(s.msg, sizeof(s.msg), fmt, ap);
    va_end(ap);
    s.msg_at = lap_millis();
    s.msg_warn = warn;
}

/* One decimal without %f: -87.5 */
static const char *f1(char *out, size_t cap, float v)
{
    const int t = (int)(v < 0 ? v * 10.0f - 0.5f : v * 10.0f + 0.5f);
    const int a = t < 0 ? -t : t;
    snprintf(out, cap, "%s%d.%d", t < 0 ? "-" : "", a / 10, a % 10);
    return out;
}

/* Volts with two decimals: 4.05 */
static const char *volts(char *out, size_t cap, float v)
{
    const int c = v < 0 ? 0 : v > 99.0f ? 9900 : (int)(v * 100.0f + 0.5f);
    snprintf(out, cap, "%d.%02d", c / 100, c % 100);
    return out;
}

static void put_clip(int x, int y, int w, const char *str, uint8_t attr)
{
    if (w <= 0) return;
    char t[200];
    int n = 0;
    while (str[n] && n < w && n < (int)sizeof(t) - 1) { t[n] = str[n]; n++; }
    t[n] = 0;
    lap_put_str(x, y, t, attr);
}

static void fmt_addr(char *out, size_t cap, const uint8_t a[6], bool reversed)
{
    if (reversed)       /* as the radio has it: least significant byte first */
        snprintf(out, cap, "%02x:%02x:%02x:%02x:%02x:%02x", a[5], a[4], a[3], a[2], a[1], a[0]);
    else
        snprintf(out, cap, "%02x:%02x:%02x:%02x:%02x:%02x", a[0], a[1], a[2], a[3], a[4], a[5]);
}

static bool uuid_is(const lap_uuid_t *u, const uint8_t want[16])
{
    return u->length == 16 && !memcmp(u->bytes, want, 16);
}
static uint16_t uuid16(const lap_uuid_t *u) { return u->length == 2 ? (uint16_t)(u->bytes[0] | u->bytes[1] << 8) : 0; }

static bool linked(void) { return s.link == L_READY; }

/* ---- the timeline ------------------------------------------------------------- */

static void emit_text(uint16_t kind, uint32_t address, const char *from, const char *text)
{
    lap_decoded_t *d;
    if (s.emn >= EMQ) { s.emit_lost++; return; }   /* the oldest wait; a burst past 16 is counted */
    d = &s.emq[(s.emh + s.emn) % EMQ];
    memset(d, 0, sizeof(*d));
    d->kind = kind;
    d->address = address;
    if (s.pos.ok) { d->has_pos = true; d->lat = s.pos.lat; d->lon = s.pos.lon; }
    snprintf(d->from, sizeof(d->from), "%s", from);
    snprintf(d->text, sizeof(d->text), "%s", text);
    s.emn++;
}
/* lap_emit takes 4 a second in bursts of 8: hand them over as it allows. */
static void emit_drain(void)
{
    while (s.emn) {
        const int r = lap_emit(&s.emq[s.emh]);
        if (r == LAP_RX_EAGAIN) return;
        if (r == 0) s.emitted++;
        else s.emit_lost++;
        s.emh = (s.emh + 1) % EMQ;
        s.emn--;
    }
}

/* ---- commands ------------------------------------------------------------------ */

static bool send_cmd(const char *fmt, ...)
{
    if (!linked()) { say(true, "not linked to a node"); return false; }
    if (s.qn >= QMAX) { say(true, "command queue full"); return false; }
    char *slot = s.q[(s.qh + s.qn) % QMAX];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(slot, QW, fmt, ap);
    va_end(ap);
    s.qn++;
    return true;
}

static void queue_clear(void)
{
    s.qh = s.qn = 0;
    s.writing = s.retry_wait = false;
    s.tries = 0;
}

/* The head of the queue, one write at a time. */
static void drive_queue(uint32_t now)
{
    if (!linked() || s.writing || !s.qn || s.busy) return;
    if (s.retry_wait && now - s.retry_at < RETRY_MS) return;
    s.retry_wait = false;
    const char *line = s.q[s.qh];
    const size_t len = strlen(line);
    const bool takes_cmd = !s.cmd_props || (s.cmd_props & 0x04);
    /* without response when it fits one packet; a write request otherwise,
       or for the retry of a command the radio had no buffer for */
    const bool use_cmd = takes_cmd && (int)len <= s.mtu - 3 && !(s.tries && !s.last_cmd);
    const int r = use_cmd ? lap_gatt_write_cmd(s.conn, s.cmd_h, line, len) : lap_gatt_write(s.conn, s.cmd_h, line, len);
    if (r == LAP_IO_EBUSY || r == LAP_IO_EAGAIN) return;        /* next frame */
    if (r < 0) {
        s.write_errors++;
        if (!s.tries++) { s.retry_wait = true; s.retry_at = now; s.last_cmd = !use_cmd; return; }
        say(true, "'%s' not sent (%d)", line, r);
        s.qh = (s.qh + 1) % QMAX; s.qn--; s.tries = 0;
        return;
    }
    s.writing = true;
    s.write_op = r;
    s.last_cmd = use_cmd;
    s.busy_at = now;
}

static void write_done(int32_t error, uint32_t now)
{
    s.writing = false;
    if (!s.qn) return;
    if (!error) {
        s.sent++;
        s.qh = (s.qh + 1) % QMAX; s.qn--; s.tries = 0;
        return;
    }
    s.write_errors++;
    if (!s.tries++) {               /* once more, after the next GATT_COMPLETE */
        s.retry_wait = true;
        s.retry_at = now;
        if (error == LAP_IO_ELIMIT) s.last_cmd = true;       /* over the MTU: the retry is a request */
        return;
    }
    say(true, "node did not take '%s' (%ld)", s.q[s.qh], (long)error);
    s.qh = (s.qh + 1) % QMAX; s.qn--; s.tries = 0;
}

/* ---- finding --------------------------------------------------------------------- */

static void scan_start(void)
{
    if (!s.fitted || s.scan > 0) return;
    s.scan = lap_ble_scan_start();
}
static void scan_stop(void)
{
    if (s.scan > 0) lap_ble_scan_stop(s.scan);
    s.scan = -1;
}

static void heard(const lap_ble_advert_t *a, const uint8_t *p, int n)
{
    node_adv_t ad;
    node_advert(p, (size_t)n, &ad);
    int i = 0;
    while (i < s.ndev && (memcmp(s.dev[i].addr, a->addr, 6) || s.dev[i].type != (a->addr_type & 1))) i++;
    if (i == s.ndev) {
        if (!ad.node) return;                           /* only nodes are listed */
        if (s.ndev < DEVS) s.ndev++;
        else {                                          /* full: the longest unheard goes, never the pick */
            i = -1;
            for (int k = 0; k < s.ndev; k++) if (k != s.dsel && (i < 0 || s.dev[k].last < s.dev[i].last)) i = k;
            if (i < 0) return;
        }
        memset(&s.dev[i], 0, sizeof(s.dev[i]));
        memcpy(s.dev[i].addr, a->addr, 6);
        s.dev[i].type = a->addr_type & 1;
    }
    found_t *d = &s.dev[i];
    d->rssi = (int8_t)a->rssi;
    d->last = lap_millis();
    if (ad.name[0]) snprintf(d->name, sizeof(d->name), "%s", ad.name);
    if (ad.has_status) { d->status = true; d->job = ad.job; d->wd = ad.wd; d->batt = ad.batt; }
}

static void scan_pump(void)
{
    if (!s.fitted) return;
    if (s.scan <= 0) {
        if (!(lap_frame() % 25)) s.scan = lap_ble_scan_start();
        return;
    }
    lap_ble_advert_t a;
    int n;
    for (int i = 0; i < 16 && (n = lap_ble_advert_next(s.scan, &a, adbuf, sizeof(adbuf))) >= 0; i++) heard(&a, adbuf, n);
}

/* ---- the link --------------------------------------------------------------------- */

static void link_reset(void)
{
    s.conn = 0;
    s.link = L_SCAN;
    s.issued = s.busy = false;
    s.mouse_ready = false;
    s.mouse_request_at = 0;
    s.svc_start = s.svc_end = s.cmd_h = s.cmd_props = s.evt_h = s.evt_end = s.cccd = 0;
    s.ndecl = 0;
#if NODE_SIM_FALLBACK
    s.any_start = s.any_end = s.any_notify = s.any_props = 0;
#endif
    s.mtu = 23;
    s.rssi = 127;
    queue_clear();
    node_rx_reset(&s.rx);
    s.m.armed = false;
    s.m.asm_on = false;
    s.tj.on = false;
    for (int i = 0; i < NM_SENDS; i++) {
        nm_send_t *d = &s.m.sends[i];
        if (d->state == NM_TX_WAIT || d->state == NM_TX_QUEUED) {
            d->state = NM_TX_FAIL;
            snprintf(d->why, sizeof(d->why), "link");
        }
    }
}

static void connect_to(const uint8_t addr[6], uint8_t type, const char *name)
{
    if (!s.fitted) { say(true, "Bluetooth is not fitted on this board"); return; }
    if (s.conn) lap_ble_disconnect(s.conn);
    if (!s.have_peer || s.peer_type != type || memcmp(s.peer, addr, sizeof(s.peer))) {
        node_init(s.n);
        s.live_top = s.live_max = 0;
        lap_scroll_stop(&s.live_drag);
    }
    s.n->have_hi = s.n->have_st = false;
    s.n->st_has_uptime = false;
    s.n->job_id = NODE_JOB_IDLE;
    s.n->wd_mode = NODE_WD_OFF;
    s.n->wd_on = false;
    s.n->captures_n = s.n->files_n = 0;       /* RAM IDs can be reused after the node reboots */
    memset(&s.n->replay, 0, sizeof(s.n->replay));
    link_reset();
    if (addr != s.peer) memcpy(s.peer, addr, sizeof(s.peer));
    s.peer_type = type;
    if (name != s.peer_name)
        snprintf(s.peer_name, sizeof(s.peer_name), "%s", name && name[0] ? name : "LS-NODE");
    s.have_peer = true;
    scan_stop();                                        /* one radio: no scanning while linking */
    const int h = lap_ble_connect(addr, type);
    if (h < 0) {
        say(true, "connect refused (%d)", h);
        if (lap_screen_open()) scan_start();
        return;
    }
    s.conn = h;
    s.link = L_CONNECTING;
    s.busy_at = lap_millis();
    say(false, "connecting to %s", s.peer_name);
}

static void link_down(const char *why, bool warn)
{
    if (s.conn) lap_ble_disconnect(s.conn);
    const bool was = linked();
    link_reset();
    if (was) s.lost++;
    say(warn, "%s", why);
    if (s.auto_rc && s.have_peer) s.reconnect_at = lap_millis() + 3000u;
    else s.reconnect_at = 0;
    if (lap_screen_open()) scan_start();
}

static void unlink_now(void)
{
    if (!s.conn) return;
    lap_ble_disconnect(s.conn);
    link_reset();
    s.reconnect_at = 0;
    say(false, "unlinked");
    if (lap_service_running()) lap_service_stop();
    scan_start();
}

/* Issue the setup step the state asks for, once. */
static void setup_step(uint32_t now)
{
    if (s.issued || s.busy) return;
    int r = 0;
    switch (s.link) {
    case L_SVC: r = lap_gatt_discover(s.conn, 0, 0); break;
    case L_CHR: r = lap_gatt_discover(s.conn, s.svc_start, s.svc_end); break;
    case L_DSC: r = lap_gatt_descriptors(s.conn, s.evt_h, s.evt_end); break;
    case L_SUB: r = lap_gatt_subscribe(s.conn, s.cccd, true); break;
    default: return;
    }
    if (r == LAP_IO_EBUSY || r == LAP_IO_EAGAIN) return;
    if (r < 0) { link_down("the node's table could not be read", true); return; }
    s.issued = s.busy = true;
    s.busy_at = now;
}

static void start_service(void);

static void became_ready(uint32_t now)
{
    s.link = L_READY;
    s.linked_at = now;
    s.hello_at = now;
    s.reconnect_at = 0;
    lap_ble_conn_info_t ci;
    if (!lap_ble_conn_info(s.conn, &ci)) { s.mtu = ci.mtu; s.rssi = ci.rssi; }
    say(false, "linked to %s, MTU %d", s.peer_name, s.mtu);
    send_cmd("stat");
    if (s.view == V_SUB) send_cmd("sub stat");
    if (s.keep_bg) start_service();
}

/* The step in flight ended (COMPLETE, or WRITTEN for the subscribe). */
static void setup_done(int32_t error, uint32_t now)
{
    s.busy = s.issued = false;
    if (error) { link_down(s.link == L_SUB ? "the node refused notifications" : "discovery failed", true); return; }
    switch (s.link) {
    case L_SVC:
#if NODE_SIM_FALLBACK
        if (!s.svc_start && s.any_start) { s.svc_start = s.any_start; s.svc_end = s.any_end; }
#endif
        if (!s.svc_start) { link_down("no node service on that device", true); return; }
        s.link = L_CHR;
        break;
    case L_CHR: {
#if NODE_SIM_FALLBACK
        if (!s.evt_h && s.any_notify) { s.evt_h = s.cmd_h = s.any_notify; s.cmd_props = s.any_props; }
#endif
        if (!s.cmd_h || !s.evt_h) { link_down("node service without CMD/EVT", true); return; }
        uint16_t end = s.svc_end;
        for (int i = 0; i < s.ndecl; i++) if (s.decl[i] > s.evt_h && s.decl[i] - 1 < end) end = (uint16_t)(s.decl[i] - 1);
        s.evt_end = end;
        if (s.evt_end > s.evt_h) s.link = L_DSC;
        else { s.cccd = (uint16_t)(s.evt_h + 1); s.link = L_SUB; }
        break;
    }
    case L_DSC:
        if (!s.cccd) s.cccd = (uint16_t)(s.evt_h + 1);         /* the usual place */
        s.link = L_SUB;
        break;
    case L_SUB:
        became_ready(now);
        break;
    default: break;
    }
}

static void on_line(const char *line, void *ctx);

static void ble_event(const lap_ble_event_t *e, const uint8_t *data, uint32_t now)
{
    switch (e->kind) {
    case LAP_BLE_CONNECTED:
        if (s.link != L_CONNECTING) break;
        if (e->error) { link_down("connect failed", true); break; }
        s.link = L_SVC;
        break;
    case LAP_BLE_DISCONNECTED:
        link_down(linked() ? "link lost: back to the list" : "the node went away", true);
        break;
    case LAP_GATT_SERVICE:
        if (s.link != L_SVC) break;
        if (uuid_is(&e->uuid, NODE_UUID_SERVICE)) { s.svc_start = e->attribute; s.svc_end = e->end_handle; }
#if NODE_SIM_FALLBACK
        else if (!s.any_start) { s.any_start = e->attribute; s.any_end = e->end_handle; }
#endif
        break;
    case LAP_GATT_CHARACTERISTIC: {
        if (s.link != L_CHR) break;
        /* the board reports the declaration handle in end_handle */
        const uint16_t decl = e->end_handle && e->end_handle < e->attribute ? e->end_handle : (uint16_t)(e->attribute - 1);
        if (s.ndecl < 16) s.decl[s.ndecl++] = decl;
        if (uuid_is(&e->uuid, NODE_UUID_CMD)) { s.cmd_h = e->attribute; s.cmd_props = e->properties; }
        else if (uuid_is(&e->uuid, NODE_UUID_EVT)) s.evt_h = e->attribute;
#if NODE_SIM_FALLBACK
        else if (!s.any_notify && (e->properties & 0x10)) { s.any_notify = e->attribute; s.any_props = e->properties; }
#endif
        break;
    }
    case LAP_GATT_DESCRIPTOR:
        if (s.link == L_DSC && uuid16(&e->uuid) == 0x2902 && e->attribute > s.evt_h && !s.cccd) s.cccd = e->attribute;
        break;
    case LAP_GATT_NOTIFY:
        if ((linked() || (s.link == L_SUB && s.issued)) && e->attribute == s.evt_h && !e->error) {
            size_t n = e->payload_size < sizeof(evbuf) ? e->payload_size : sizeof(evbuf);
            node_rx_feed(&s.rx, data, n, on_line, NULL);
        }
        break;
    case LAP_GATT_WRITTEN:
        if (s.link == L_SUB && s.busy) { setup_done(e->error, now); break; }
        if (linked() && s.writing) write_done(e->error, now);
        break;
    case LAP_GATT_COMPLETE:
        if (s.link >= L_SVC && s.link <= L_SUB && s.busy) { setup_done(e->error, now); break; }
        if (linked() && s.writing) { write_done(e->error, now); break; }
        if (s.retry_wait) s.retry_at = now - RETRY_MS;          /* the retry goes now */
        break;
    default: break;
    }
}

static void pub_push(uint8_t topic, const uint8_t *d, int len)
{
    if (len <= 0 || len > NM_IPC_DATA) return;
    if (s.pqn >= PUBQ) { s.pub_lost++; s.pqh = (s.pqh + 1) % PUBQ; s.pqn--; }
    const int at = (s.pqh + s.pqn) % PUBQ;
    s.pq[at].topic = topic;
    s.pq[at].len = (uint8_t)len;
    memcpy(s.pq[at].d, d, (size_t)len);
    s.pqn++;
}

static void pub_drain(void)
{
    while (s.pqn) {
        const int r = lap_ipc_publish(s.pq[s.pqh].topic ? NM_IPC_TXR_TOPIC : NM_IPC_RX_TOPIC,
                                      s.pq[s.pqh].topic ? NM_IPC_TXR_TYPE : NM_IPC_RX_TYPE, s.pq[s.pqh].d, s.pq[s.pqh].len);
        if (r == LAP_SYS_ELIMIT) return;
        if (r >= 0) s.pub_sent++;
        else s.pub_lost++;
        s.pqh = (s.pqh + 1) % PUBQ;
        s.pqn--;
    }
}

static void tx_result(uint8_t state, uint16_t ref, uint16_t seq, int8_t dbm, uint32_t ms, const char *why)
{
    nm_txr_t r;
    memset(&r, 0, sizeof(r));
    r.state = state;
    r.ref = ref;
    r.seq = seq;
    r.dbm = dbm;
    r.ms = ms;
    snprintf(r.why, sizeof(r.why), "%s", why ? why : "");
    uint8_t b[32];
    pub_push(1, b, nm_txr_pack(&r, b));
}

static void mesh_frame(const nm_rx_t *r)
{
    nm_frame_t f;
    if (nm_decode(r->net, r->b, r->len, &f)) {
        nm_heard_add(&s.m, &f, r->rssi_t, r->snr_t, lap_millis());
        if (f.net == NM_NET_MESHTASTIC && f.from != 0xFFFFFFFFu) {
            lap_node_t d;
            memset(&d, 0, sizeof(d));
            d.size = sizeof(d);
            d.version = 1;
            d.net = LAP_NET_MESHTASTIC;
            d.id = f.from;
            d.hops = f.hops;
            d.radio = LAP_NODE_RADIO_BLE_NODE;
            d.rssi_tenths = r->rssi_t;
            d.snr_tenths = r->snr_t;
            if (!lap_node_put(&d)) s.m_put++;
        }
    }
    const int parts = (r->len + NM_IPC_CHUNK - 1) / NM_IPC_CHUNK;
    for (int k = 1; k <= parts; k++) {
        const nm_ipc_head_t h = { r->net, (uint8_t)k, (uint8_t)parts, r->seq, r->len, r->hz, r->rssi_t, r->snr_t };
        uint8_t b[NM_IPC_DATA];
        pub_push(0, b, nm_ipc_pack(&h, r->b, b));
    }
}

static void mesh_send(const uint8_t *b, size_t n, uint8_t net, uint16_t ref)
{
    static char tl[QMAX][QW];
    const char *why = NULL;
    int parts = 0;
    if (!linked()) why = "nolink";
    else if (!s.m.armed) why = s.m.latched ? "hot" : "disarmed";
    else if (s.n->job_id != NODE_JOB_MESH || s.m.net == NM_NET_NONE) why = "nojob";
    else if (net != s.m.net) why = "net";
    else {
        int limit = s.mtu - 4;
        if (limit > QW - 1) limit = QW - 1;
        parts = nm_tx_lines(s.m.tx_seq, b, n, (size_t)(limit > 0 ? limit : 0), tl[0], QW, QMAX - s.qn);
        if (parts <= 0) why = s.qn ? "busy" : "size";
    }
    if (why) {
        s.m_refused++;
        tx_result(NM_TX_FAIL, ref, 0, 0, 0, why);
        return;
    }
    nm_send_begin(&s.m, (uint16_t)n, ref, lap_millis());
    for (int i = 0; i < parts; i++) send_cmd("%s", tl[i]);
}

static bool tx_allowed(const char *app)
{
    for (size_t i = 0; i < sizeof(TX_APPS) / sizeof(TX_APPS[0]); i++)
        if (!strcmp(app, TX_APPS[i])) return true;
    return false;
}

static void mesh_arm(bool on);

static void mesh_pump(void)
{
    if (s.m.armed && !lap_screen_open()) mesh_arm(false);
    lap_ipc_message_t msg;
    for (int i = 0; s.ipc_on && i < 4 && lap_ipc_next(&msg) == 1; i++) {
        if (strcmp(msg.topic, NM_IPC_TX_TOPIC) || msg.type != NM_IPC_TX_TYPE) continue;
        nm_ipc_head_t h;
        const uint8_t *chunk;
        size_t cl;
        if (!nm_ipc_unpack(msg.data, msg.data_len, &h, &chunk, &cl)) { s.m_refused++; tx_result(NM_TX_FAIL, 0, 0, 0, 0, "format"); continue; }
        if (!tx_allowed(msg.sender)) { s.m_refused++; tx_result(NM_TX_FAIL, h.seq, 0, 0, 0, "not allowed"); continue; }
        const int j = nm_join(&s.tj, &h, chunk, cl);
        if (j == NM_J_BAD) { s.m_refused++; tx_result(NM_TX_FAIL, h.seq, 0, 0, 0, "parts"); }
        else if (j == NM_J_DONE) mesh_send(s.tj.b, s.tj.len, s.tj.net, s.tj.seq);
    }
    for (int i = 0; i < NM_SENDS; i++) {
        nm_send_t *d = &s.m.sends[i];
        if (d->state <= NM_TX_WAIT || d->state == d->told) continue;
        d->told = d->state;
        tx_result(d->state, d->ref, d->seq, d->dbm, d->ms, d->why);
        if (d->state == NM_TX_FAIL) say(true, "mesh send %u failed: %s", (unsigned)d->seq, d->why);
    }
    pub_drain();
}

static void mesh_arm(bool on)
{
    if (on) send_cmd("mesh arm %d", s.m_dbm);
    else {
        if (linked()) send_cmd("mesh disarm");
        s.m.armed = false;
    }
}

static void mesh_start(void)
{
    if (send_cmd("mesh %s", MESH_TAG[s.m_preset % MESH_PRESETS])) say(false, "mesh: listening on %s", MESH_UP[s.m_preset % MESH_PRESETS]);
}

/* ---- what the node said ------------------------------------------------------------- */

static void alert_text(const node_alert_t *w, char *out, size_t cap)
{
    char addr[20];
    fmt_addr(addr, sizeof(addr), w->addr, false);
    snprintf(out, cap, "%s%s %s %d dBm", w->hint ? "Unverified: " : "", w->signature, addr, w->best);
}

static void alert_drain(uint32_t now)
{
    if (!s.alert_count || (s.alert_at && (int32_t)(now - s.alert_at) < 0)) return;
    const node_alert_t *w = &s.aq[s.alert_head];
    const char *title = node_alert_name(w->category);
    alert_text(w, line_buf, sizeof(line_buf));
    /* lap_alert returns false during its per-app cooldown. Keep the event
       queued so it can still ring and be listed in the notification history. */
    if (!lap_alert(title, line_buf, LAP_ALERT_WARN)) {
        s.alert_at = now + 250u;
        return;
    }
    lap_log("WATCH alert posted %s %s", title, line_buf);
    s.alert_head = (s.alert_head + 1) % ALERTQ;
    s.alert_count--;
    s.alert_at = now + 5000u;
}

static void on_line(const char *line, void *ctx)
{
    (void)ctx;
    if (line[0] == 'M' && (line[1] == 'R' || line[1] == 'D') && line[2] == ' ') {
        if (nm_line(&s.m, line, &s.mrx) == NM_L_FRAME) mesh_frame(&s.mrx);
        return;
    }
    const int mk = nm_line(&s.m, line, NULL);
    if (mk == NM_L_STAT) say(false, "node %s", line + 3);
    else if (mk == NM_L_GATE && !strncmp(line, "MX disarm", 9)) say(true, "mesh TX off: %s", s.m.why);
    else if (mk == NM_L_GATE && !strncmp(line, "MX latch", 8)) say(true, "mesh TX off: PA hot, latched");
    node_ev_t ev;
    node_t *n = s.n;
    const uint32_t now = lap_millis();
    const int k = node_line(n, line, now, &s.pos, &ev);
    char mhz[16], a[12], b[12];
    switch (k) {
    case NL_WA: {
        const node_alert_t *w = &n->alerts[0];
        if (!ev.fresh) break;
        alert_text(w, line_buf, sizeof(line_buf));
        if (s.alert_count < ALERTQ) {
            s.aq[(s.alert_head + s.alert_count) % ALERTQ] = *w;
            s.alert_count++;
        } else lap_log("WATCH alert queue full: %s", line_buf);
        emit_text(LAP_EV_DETECT, 0, "NODE WATCH", line_buf);
        break;
    }
    case NL_CA_ON:
    case NL_CA_OFF: {
        uint32_t hz = 0;
        float db = 0;
        if (ev.index >= 0) { hz = n->chan[ev.index].hz; db = k == NL_CA_ON ? n->chan[ev.index].db : n->chan[ev.index].peak_db; }
        node_fmt_mhz(mhz, sizeof(mhz), hz);
        if (k == NL_CA_ON)
            snprintf(line_buf, sizeof(line_buf), "carrier up %s MHz +%s dB (%s dBFS)", mhz, f1(a, sizeof(a), db),
                     f1(b, sizeof(b), ev.index >= 0 ? n->chan[ev.index].dbfs : 0));
        else
            snprintf(line_buf, sizeof(line_buf), "carrier down %s MHz after %lu ms, peak +%s dB", mhz,
                     (unsigned long)(ev.index >= 0 ? n->chan[ev.index].last_ms : 0), f1(a, sizeof(a), db));
        emit_text(LAP_EV_TEXT, hz / 1000u, "NODE", line_buf);
        break;
    }
    case NL_DT: {
        const node_tracker_t *t = &n->trk[ev.index];
        char addr[20];
        fmt_addr(addr, sizeof(addr), t->addr, false);
        snprintf(line_buf, sizeof(line_buf), "tracker %s %s with the node %d min, n=%d, %d dBm%s", t->kind, addr,
                 t->seen_min, t->count, t->rssi, t->moved >= 0 ? ", it moved" : "");
        emit_text(LAP_EV_DETECT, 0, "NODE TRACKER", line_buf);
        if (ev.fresh) {
            if (s.trk_alert) {
                snprintf(line_buf, sizeof(line_buf), "%s %s, %d min with the node", t->kind, addr, t->seen_min);
                lap_alert("TRACKER FOLLOWING", line_buf, LAP_ALERT_WARN);
            }
            if (s.trk_chirp) lap_sound(LAP_SOUND_CHIRP);
            say(true, "TRACKER: %s %s", t->kind, addr);
        }
        break;
    }
    case NL_HI:
        if (n->name[0]) snprintf(s.peer_name, sizeof(s.peer_name), "%s", n->name);
        break;
    case NL_ER:
        say(true, "node: %s", n->last_er);
        break;
    case NL_OK:
        if (!strcmp(n->last_ok, "pad p4mouse 1")) s.mouse_ready = true;
        say(false, "node: OK %s", n->last_ok);
        break;
    case NL_FB:
        if (n->fb_rows == 0xFFFF) s.shot_at = now;
        break;
    default: break;
    }
}

/* ---- position ------------------------------------------------------------------------ */

static void where(uint32_t now)
{
    if (now - s.fix_at >= 1000u || !s.fix_at) {
        s.fix_at = now ? now : 1;
        if (!lap_gps(&s.fix)) s.fix.fix = false;
    }
    if (s.fix.fix) {
        s.pos = (node_pos_t){ true, s.fix.lat, s.fix.lon };
        snprintf(s.pos_src, sizeof(s.pos_src), "BOARD");
    } else if (s.n->gp_fix) {
        s.pos = (node_pos_t){ true, s.n->gp_lat, s.n->gp_lon };
        snprintf(s.pos_src, sizeof(s.pos_src), "NODE");
    } else {
        s.pos.ok = false;
        snprintf(s.pos_src, sizeof(s.pos_src), "NONE");
    }
}

/* ---- the pump: everything that moves, from draw and from the service tick ------------ */

static void pump(void)
{
    if (!s.ready) return;
    const uint32_t now = lap_millis();
    if (s.link == L_SCAN && lap_screen_open()) scan_pump();
    lap_ble_event_t e;
    for (int i = 0; i < 24; i++) {
        const int got = lap_ble_event_next(&e, evbuf, sizeof(evbuf));
        if (got != 1) break;
        if (!s.conn || e.connection != s.conn) continue;
        if (s.ble_dropped != e.dropped) {
            s.ble_dropped = e.dropped;
            lap_log("BLE queue drops: %lu", (unsigned long)e.dropped);
        }
        ble_event(&e, evbuf, now);
    }
    if (s.link >= L_SVC && s.link <= L_SUB) setup_step(now);
    if ((s.link == L_CONNECTING || s.busy) && now - s.busy_at > SETUP_MS) link_down("the node did not answer", true);
    mesh_pump();
    if (linked()) {
        if (!s.mouse_ready && (!s.mouse_request_at || now - s.mouse_request_at >= 3000) &&
            s.n->have_hi && strstr(s.n->caps, "mouse1") && send_cmd("pad p4mouse 1"))
            s.mouse_request_at = now ? now : 1;
        if (s.writing && now - s.busy_at > WRITE_MS) write_done(LAP_IO_ETIMEOUT, now);
        drive_queue(now);
        if (now - s.info_at >= 1000u) {
            s.info_at = now;
            lap_ble_conn_info_t ci;
            if (!lap_ble_conn_info(s.conn, &ci)) { s.mtu = ci.mtu; s.rssi = ci.rssi; }
        }
        if (s.hello_at && !s.n->have_hi && now - s.hello_at > 3000u) { s.hello_at = 0; send_cmd("hello"); }
    } else if (s.link == L_SCAN && s.reconnect_at && (int32_t)(now - s.reconnect_at) >= 0 && s.have_peer) {
        s.reconnect_at = now + 10000u;              /* again in 10 s if this one fails */
        connect_to(s.peer, s.peer_type, s.peer_name);
    }
    where(now);
    emit_drain();
    alert_drain(now);
    static lap_event_t seen;                    /* we subscribe so the board keeps the timeline; nothing to read */
    for (int i = 0; i < 8 && lap_event_next(&seen) == 1; i++) {}
}

static void svc_tick(void)
{
    pump();
    /* closed and nothing to keep: let the board unload the app */
    if (!lap_screen_open() && s.link == L_SCAN && !s.reconnect_at && !s.alert_count) lap_service_stop();
}

static void teardown(void)
{
    if (s.ipc_on) lap_ipc_unsubscribe(NM_IPC_TX_TOPIC);
    s.ipc_on = false;
    if (s.conn) lap_ble_disconnect(s.conn);
    s.conn = 0;
    scan_stop();
    if (s.gps_lease > 0) lap_gps_release(s.gps_lease);
    s.gps_lease = 0;
    free(s.n);
    s.n = NULL;
    s.ready = false;
}
static void svc_stopped(void) { teardown(); }

static void start_service(void)
{
    if (lap_service_running()) return;
    s.svc = (lap_service_t){ svc_tick, svc_stopped, 50 };  /* drain BLE during concurrent survey traffic */
    if (lap_service_start(&s.svc) != LAP_SVC_OK) say(true, "background not allowed: the link ends when NODE closes");
}

/* ---- jobs ------------------------------------------------------------------------------ */

static const char *const BWS[] = { "6.25", "12.5", "25" };
static const char *const RATES[] = { "125", "250", "500" };
static const int RATE_K[] = { 125, 250, 500 };
static const char *const OLED[] = { "home", "wd", "watch", "survey", "census", "log" };
static const char *const OLED_UP[] = { "HOME", "WD", "WATCH", "SURVEY", "CENSUS", "LOG" };

static void open_channels(void)
{
    if (s.dlg >= 0) return;
    char init[96] = "";
    for (int i = 0; i < s.wn; i++) {
        char m[16];
        node_fmt_mhz(m, sizeof(m), s.wlist[i]);
        snprintf(init + strlen(init), sizeof(init) - strlen(init), "%s%s", i ? "," : "", m);
    }
    s.dlg = lap_text_input("WATCH: up to 6 channels in MHz, comma between", init, 90, 0);
    s.dlg_kind = s.dlg >= 0 ? DLG_CHANS : DLG_NONE;
}

static void start_watch(void)
{
    if (!s.wn) { open_channels(); return; }
    char list[96] = "";
    for (int i = 0; i < s.wn; i++) {
        char m[16];
        node_fmt_mhz(m, sizeof(m), s.wlist[i]);
        snprintf(list + strlen(list), sizeof(list) - strlen(list), "%s%s", i ? "," : "", m);
    }
    if (send_cmd("watch %s thr=%d bw=%s", list, s.w_thr, BWS[s.w_bw])) {
        node_watch_set(s.n, s.wlist, s.wn);
        s.view = V_WATCH;
    }
}

static void start_survey(void)
{
    if (s.s_hi <= s.s_lo) { say(true, "survey: TO must be above FROM"); return; }
    char lo[16], hi[16];
    node_fmt_mhz(lo, sizeof(lo), s.s_lo);
    node_fmt_mhz(hi, sizeof(hi), s.s_hi);
    if (send_cmd("survey %s %s k=%d", lo, hi, RATE_K[s.s_k])) {
        node_survey_clear(s.n, false);
        s.view = V_SURVEY;
    }
}

static void start_census(void)
{
    char f[16];
    node_fmt_mhz(f, sizeof(f), s.c_hz);
    if (send_cmd("census %s ksps=%d thr=%d", f, RATE_K[s.c_k], s.c_thr)) {
        node_census_clear(s.n, s.c_hz);
        s.view = V_CENSUS;
    }
}

static void take_shot(void)
{
    if (send_cmd("shot")) s.n->fb_rows = 0;
}

static void open_note(void)
{
    if (s.dlg >= 0) return;
    s.dlg = lap_text_input("NOTE on the node's OLED", "", 60, 0);
    s.dlg_kind = s.dlg >= 0 ? DLG_NOTE : DLG_NONE;
}

static void dialogs(void)
{
    if (s.dlg < 0) return;
    char text[100];
    int v = 0;
    const int r = lap_dialog_poll(s.dlg, text, sizeof(text), &v);
    if (r == 0) return;
    const int kind = s.dlg_kind;
    s.dlg = -1;
    s.dlg_kind = DLG_NONE;
    if (r != 1) return;
    if (kind == DLG_CHANS) {
        uint32_t hz[NODE_WATCH_MAX];
        const int n = node_freqs(text, hz, NODE_WATCH_MAX);
        if (n <= 0) { say(true, n < 0 ? "a channel was not a number in MHz" : "no channels"); return; }
        memcpy(s.wlist, hz, sizeof(hz));
        s.wn = n;
        start_watch();
    } else if (kind == DLG_NOTE && text[0]) {
        send_cmd("note %s", text);
    }
}

/* ---- keypads and lists -------------------------------------------------------------------- */

static void sv_hi_typed(double mhz)
{
    s.s_hi = (uint32_t)(mhz * 1e6 + 0.5);
    start_survey();
}
static void sv_lo_typed(double mhz)
{
    s.s_lo = (uint32_t)(mhz * 1e6 + 0.5);
    s.pad_next = PAD_SV_HI;                 /* the TO keypad opens on the next frame */
}
static void census_typed(double mhz)
{
    s.c_hz = (uint32_t)(mhz * 1e6 + 0.5);
    start_census();
}
static void open_options(void);

static void set_view(int view)
{
    if (view == s.view) return;
    s.view = view;
    s.live_top = s.live_max = 0;
    lap_scroll_stop(&s.live_drag);
    if (view == V_SUB) send_cmd("sub stat");
}

static void view_picked(int index)
{
    if (index >= 0 && index < V_COUNT) set_view(index);
    else if (index == V_COUNT) open_options();
}
static void choose_view(void)
{
    if (!lap_picker_open("VIEW", view_picked)) return;
    for (int i = 0; i < V_COUNT; i++) lap_picker_add(VIEW_NAME[i], VIEW_ABOUT[i]);
    if (s.view >= V_WA) lap_picker_add("OPTIONS", "link settings and job actions");
    lap_picker_select(s.view);
}

static bool replay_ready(void)
{
    if (s.n->replay.armed && !s.n->replay.sending) return true;
    say(true, s.n->replay.sending ? "replay in progress; use STOP" : "arm replay TX in OPTIONS first");
    return false;
}

static void capture_picked(int index)
{
    if (!linked() || index < 0 || index >= s.picker_count) return;
    if (s.picker_play && !replay_ready()) return;
    send_cmd(s.picker_play ? "sub play %lu" : "sub save %lu", (unsigned long)s.picker_ids[index]);
}

static void choose_capture(bool play)
{
    if (!s.n->captures_n) { say(true, "no captures; start SUB-GHZ and wait for a decode"); return; }
    if (play && !replay_ready()) return;
    lap_options_close();
    if (!lap_picker_open(play ? "PLAY CAPTURE" : "SAVE CAPTURE", capture_picked)) return;
    s.picker_play = play;
    s.picker_count = s.n->captures_n;
    for (int i = 0; i < s.picker_count; i++) {
        const node_capture_t *r = &s.n->captures[i];
        char label[48], mhz[16], detail[36];
        s.picker_ids[i] = r->id;
        node_fmt_mhz(mhz, sizeof(mhz), r->hz);
        snprintf(label, sizeof(label), "#%lu %s", (unsigned long)r->id, r->protocol);
        snprintf(detail, sizeof(detail), "%s MHz", mhz);
        lap_picker_add(label, detail);
    }
}

static void file_picked(int index)
{
    if (linked() && index >= 0 && index < s.picker_count && replay_ready())
        send_cmd("sub replay %s", s.picker_files[index]);
}

static void choose_file(void)
{
    if (!s.n->files_n) { say(true, "no saved files; use LIST SAVED in OPTIONS"); return; }
    if (!replay_ready()) return;
    lap_options_close();
    if (!lap_picker_open("REPLAY FILE", file_picked)) return;
    s.picker_count = s.n->files_n;
    for (int i = 0; i < s.picker_count; i++) {
        const node_sub_file_t *r = &s.n->files[i];
        char mhz[16], detail[44];
        memcpy(s.picker_files[i], r->file, sizeof(r->file));
        node_fmt_mhz(mhz, sizeof(mhz), r->hz);
        snprintf(detail, sizeof(detail), "%s MHz %s", mhz, r->protocol);
        lap_picker_add(r->file, detail);
    }
}
static void pads(void)
{
    if (s.pad_next == PAD_SV_HI && !lap_ui_overlay()) {
        s.pad_next = PAD_NONE;
        lap_numpad_open("SURVEY TO", "MHz", (double)(s.s_hi / 1000u) / 1000.0, sv_hi_typed);
    }
}

/* ---- OPTIONS: one tree ----------------------------------------------------------------------- */

enum {
    O_AUTO_RC, O_KEEP_BG, O_PING, O_STAT, O_OLED, O_OLED_NEXT, O_RECONNECT, O_UNLINK, O_STOP,
    O_W_CHANS, O_W_THR, O_W_BW, O_W_START,
    O_S_LO, O_S_HI, O_S_K, O_S_START, O_S_CLEAR,
    O_D_WD, O_D_ALERT, O_D_CHIRP, O_D_CLEAR,
    O_C_FREQ, O_C_K, O_C_THR, O_C_START, O_C_CLEAR,
    O_M_PRESET, O_M_DBM, O_M_START, O_M_ARM, O_M_STAT, O_M_DIAG, O_M_CLEAR,
    O_SUB_SAVE, O_SUB_LIST, O_SUB_PLAY, O_SUB_REPLAY, O_SUB_ARM, O_SUB_STAT, O_METERS_SCAN
};
static double opt_get(int id)
{
    switch (id) {
    case O_AUTO_RC: return s.auto_rc;
    case O_KEEP_BG: return s.keep_bg;
    case O_OLED: return s.oled;
    case O_W_THR: return s.w_thr;
    case O_W_BW: return s.w_bw;
    case O_S_LO: return (double)(s.s_lo / 1000u) / 1000.0;
    case O_S_HI: return (double)(s.s_hi / 1000u) / 1000.0;
    case O_S_K: return s.s_k;
    case O_D_WD: return s.n && s.n->wd_on;
    case O_D_ALERT: return s.trk_alert;
    case O_D_CHIRP: return s.trk_chirp;
    case O_C_FREQ: return (double)(s.c_hz / 1000u) / 1000.0;
    case O_C_K: return s.c_k;
    case O_C_THR: return s.c_thr;
    case O_M_PRESET: return s.m_preset;
    case O_M_DBM: return s.m_dbm;
    case O_M_ARM: return s.m.armed;
    case O_SUB_ARM: return s.n && s.n->replay.armed;
    default: return 0;
    }
}
static void opt_set(int id, double v)
{
    switch (id) {
    case O_AUTO_RC: s.auto_rc = v > 0.5; break;
    case O_KEEP_BG:
        s.keep_bg = v > 0.5;
        if (!s.keep_bg && lap_service_running()) lap_service_stop();
        else if (s.keep_bg && linked()) start_service();
        break;
    case O_PING: send_cmd("ping"); break;
    case O_STAT: send_cmd("stat"); break;
    case O_OLED: s.oled = (int)v % 6; send_cmd("screen %s", OLED[s.oled]); break;
    case O_OLED_NEXT: send_cmd("screen next"); break;
    case O_RECONNECT: if (s.have_peer) connect_to(s.peer, s.peer_type, s.peer_name); break;
    case O_UNLINK: unlink_now(); break;
    case O_STOP: send_cmd("stop"); break;
    case O_W_CHANS: open_channels(); break;
    case O_W_THR: s.w_thr = (int)v; break;
    case O_W_BW: s.w_bw = (int)v % 3; break;
    case O_W_START: start_watch(); break;
    case O_S_LO: s.s_lo = (uint32_t)(v * 1e6 + 0.5); break;
    case O_S_HI: s.s_hi = (uint32_t)(v * 1e6 + 0.5); break;
    case O_S_K: s.s_k = (int)v % 3; break;
    case O_S_START: start_survey(); break;
    case O_S_CLEAR: if (s.n) node_survey_clear(s.n, true); break;
    case O_D_WD: send_cmd("wd %s", v > 0.5 ? "on" : "off"); break;
    case O_D_ALERT: s.trk_alert = v > 0.5; break;
    case O_D_CHIRP: s.trk_chirp = v > 0.5; break;
    case O_D_CLEAR: if (s.n) node_wardrive_clear(s.n); break;
    case O_C_FREQ: s.c_hz = (uint32_t)(v * 1e6 + 0.5); break;
    case O_C_K: s.c_k = (int)v % 3; break;
    case O_C_THR: s.c_thr = (int)v; break;
    case O_C_START: start_census(); break;
    case O_C_CLEAR: if (s.n) node_census_clear(s.n, s.n->census_hz); break;
    case O_M_PRESET: s.m_preset = (int)v % MESH_PRESETS; break;
    case O_M_DBM:
        s.m_dbm = (int)v < -9 ? -9 : (int)v > 22 ? 22 : (int)v;
        if (s.m.armed) send_cmd("mesh arm %d", s.m_dbm);
        break;
    case O_M_START: mesh_start(); break;
    case O_M_ARM: mesh_arm(v > 0.5); break;
    case O_M_STAT: send_cmd("mesh tx"); break;
    case O_M_DIAG: send_cmd("mesh stat"); break;
    case O_M_CLEAR: nm_clear(&s.m); break;
    case O_SUB_SAVE: if (linked()) choose_capture(false); else say(true, "link a node before saving"); break;
    case O_SUB_LIST: if (send_cmd("sub list")) s.n->files_n = 0; break;
    case O_SUB_PLAY: if (linked()) choose_capture(true); else say(true, "link a node before playing"); break;
    case O_SUB_REPLAY: if (linked()) choose_file(); else say(true, "link a node before replaying"); break;
    case O_SUB_ARM: send_cmd(v > 0.5 ? "sub arm" : "sub disarm"); break;
    case O_SUB_STAT: send_cmd("sub stat"); break;
    case O_METERS_SCAN: if (send_cmd("meters scan")) set_view(V_METERS); break;
    default: break;
    }
}

static const lap_opt_t LINK_ROWS[] = {
    { .label = "AUTO LINK", .kind = LAP_OPT_TOGGLE, .id = O_AUTO_RC },
    { .label = "KEEP LINK", .kind = LAP_OPT_TOGGLE, .id = O_KEEP_BG },
    { .label = "PING", .kind = LAP_OPT_ACTION, .id = O_PING },
    { .label = "ASK STATUS", .kind = LAP_OPT_ACTION, .id = O_STAT },
    { .label = "OLED PAGE", .kind = LAP_OPT_CYCLE, .id = O_OLED, .names = OLED_UP, .n = 6 },
    { .label = "OLED NEXT", .kind = LAP_OPT_ACTION, .id = O_OLED_NEXT },
    { .label = "RECONNECT", .kind = LAP_OPT_ACTION, .id = O_RECONNECT },
    { .label = "UNLINK", .kind = LAP_OPT_ACTION, .id = O_UNLINK, .step = LAP_OPT_ERASES },
};
static const lap_opt_list_t LINK_L = { "LINK", LINK_ROWS, 8, NULL, NULL };
static const lap_opt_t WATCH_ROWS[] = {
    { .label = "CHANNELS", .kind = LAP_OPT_ACTION, .id = O_W_CHANS, .step = LAP_OPT_OPENS },
    { .label = "THRESHOLD", .kind = LAP_OPT_LEVEL, .id = O_W_THR, .lo = 3, .hi = 30, .step = 1, .unit = "dB" },
    { .label = "WIDTH kHz", .kind = LAP_OPT_CYCLE, .id = O_W_BW, .names = BWS, .n = 3 },
    { .label = "START WATCH", .kind = LAP_OPT_ACTION, .id = O_W_START },
    { .label = "STOP JOB", .kind = LAP_OPT_ACTION, .id = O_STOP },
};
static const lap_opt_list_t WATCH_L = { "WATCH", WATCH_ROWS, 5, NULL, NULL };
static const lap_opt_t SURVEY_ROWS[] = {
    { .label = "FROM", .kind = LAP_OPT_NUMBER, .id = O_S_LO, .lo = 30, .hi = 2500, .unit = "MHz" },
    { .label = "TO", .kind = LAP_OPT_NUMBER, .id = O_S_HI, .lo = 30, .hi = 2500, .unit = "MHz" },
    { .label = "RATE kS/s", .kind = LAP_OPT_CYCLE, .id = O_S_K, .names = RATES, .n = 3 },
    { .label = "START SURVEY", .kind = LAP_OPT_ACTION, .id = O_S_START },
    { .label = "CLEAR PEAKS", .kind = LAP_OPT_ACTION, .id = O_S_CLEAR, .step = LAP_OPT_ERASES },
};
static const lap_opt_list_t SURVEY_L = { "SURVEY", SURVEY_ROWS, 5, NULL, NULL };
static const lap_opt_t WARD_ROWS[] = {
    { .label = "WARDRIVE", .kind = LAP_OPT_TOGGLE, .id = O_D_WD },
    { .label = "TAG ALERT", .kind = LAP_OPT_TOGGLE, .id = O_D_ALERT },
    { .label = "TAG CHIRP", .kind = LAP_OPT_TOGGLE, .id = O_D_CHIRP },
    { .label = "CLEAR LISTS", .kind = LAP_OPT_ACTION, .id = O_D_CLEAR, .step = LAP_OPT_ERASES },
};
static const lap_opt_list_t WARD_L = { "WARDRIVE", WARD_ROWS, 4, NULL, NULL };
static const lap_opt_t CENSUS_ROWS[] = {
    { .label = "FREQUENCY", .kind = LAP_OPT_NUMBER, .id = O_C_FREQ, .lo = 30, .hi = 2500, .unit = "MHz" },
    { .label = "RATE kS/s", .kind = LAP_OPT_CYCLE, .id = O_C_K, .names = RATES, .n = 3 },
    { .label = "THRESHOLD", .kind = LAP_OPT_LEVEL, .id = O_C_THR, .lo = 3, .hi = 30, .step = 1, .unit = "dB" },
    { .label = "START CENSUS", .kind = LAP_OPT_ACTION, .id = O_C_START },
    { .label = "CLEAR BURSTS", .kind = LAP_OPT_ACTION, .id = O_C_CLEAR, .step = LAP_OPT_ERASES },
};
static const lap_opt_list_t CENSUS_L = { "CENSUS", CENSUS_ROWS, 5, NULL, NULL };
static const lap_opt_t MESH_ROWS[] = {
    { .label = "PRESET", .kind = LAP_OPT_CYCLE, .id = O_M_PRESET, .names = MESH_UP, .n = MESH_PRESETS },
    { .label = "TX POWER", .kind = LAP_OPT_LEVEL, .id = O_M_DBM, .lo = -9, .hi = 22, .step = 1, .unit = "dBm" },
    { .label = "START MESH", .kind = LAP_OPT_ACTION, .id = O_M_START },
    { .label = "TX ARMED", .kind = LAP_OPT_TOGGLE, .id = O_M_ARM },
    { .label = "TX STATUS", .kind = LAP_OPT_ACTION, .id = O_M_STAT },
    { .label = "RX STATS", .kind = LAP_OPT_ACTION, .id = O_M_DIAG },
    { .label = "CLEAR HEARD", .kind = LAP_OPT_ACTION, .id = O_M_CLEAR, .step = LAP_OPT_ERASES },
    { .label = "STOP JOB", .kind = LAP_OPT_ACTION, .id = O_STOP },
};
static const lap_opt_list_t MESH_L = { "MESH", MESH_ROWS, 8, NULL, NULL };
static const lap_opt_t SUB_ROWS[] = {
    { .label = "CAPTURE FREQ", .kind = LAP_OPT_LEVEL, .id = O_C_FREQ, .lo = 150, .hi = 1100, .step = 0.001, .unit = "MHz" },
    { .label = "SAVE CAPTURE", .kind = LAP_OPT_ACTION, .id = O_SUB_SAVE },
    { .label = "LIST SAVED", .kind = LAP_OPT_ACTION, .id = O_SUB_LIST },
    { .label = "ARM REPLAY", .kind = LAP_OPT_TOGGLE, .id = O_SUB_ARM },
    { .label = "PLAY CAPTURE", .kind = LAP_OPT_ACTION, .id = O_SUB_PLAY },
    { .label = "REPLAY FILE", .kind = LAP_OPT_ACTION, .id = O_SUB_REPLAY },
    { .label = "REPLAY STATUS", .kind = LAP_OPT_ACTION, .id = O_SUB_STAT },
};
static const lap_opt_list_t SUB_L = { "SUB-GHZ", SUB_ROWS, sizeof(SUB_ROWS) / sizeof(*SUB_ROWS), NULL, NULL };
static const lap_opt_t METERS_ROWS[] = {
    { .label = "SCAN METERS", .kind = LAP_OPT_ACTION, .id = O_METERS_SCAN },
    { .label = "STOP JOB", .kind = LAP_OPT_ACTION, .id = O_STOP },
};
static const lap_opt_list_t METERS_L = { "METERS", METERS_ROWS, sizeof(METERS_ROWS) / sizeof(*METERS_ROWS), NULL, NULL };

static void open_options(void)
{
    static const lap_opt_t rows[] = {
        { .label = "LINK", .kind = LAP_OPT_MENU, .sub = &LINK_L },
        { .label = "CARRIER WATCH", .kind = LAP_OPT_MENU, .sub = &WATCH_L },
        { .label = "SURVEY", .kind = LAP_OPT_MENU, .sub = &SURVEY_L },
        { .label = "WARDRIVE", .kind = LAP_OPT_MENU, .sub = &WARD_L },
        { .label = "CENSUS", .kind = LAP_OPT_MENU, .sub = &CENSUS_L },
        { .label = "MESH", .kind = LAP_OPT_MENU, .sub = &MESH_L },
        { .label = "METERS", .kind = LAP_OPT_MENU, .sub = &METERS_L },
        { .label = "SUB-GHZ", .kind = LAP_OPT_MENU, .sub = &SUB_L },
    };
    static const lap_opt_list_t root = { "NODE", rows, sizeof(rows) / sizeof(*rows), opt_get, opt_set };
    lap_options_open(&root);
}

static const uint8_t BIT[2][4] = { { 0x01, 0x02, 0x04, 0x40 }, { 0x08, 0x10, 0x20, 0x80 } };   /* braille dots */

/* ---- drawing: shared pieces ------------------------------------------------------------------ */

/* A distinct emblem a screen, 3 rows of 9. */
static const char *const ART[V_COUNT + 1][3] = {
    { "  _|_    ", " [=o=])) ", "  |_|    " },      /* LINK: the node and its link */
    { " ((|))   ", "  /|\\    ", " / | \\   " },     /* WATCH: a mast keying */
    { "    /\\   ", " _/\\/  \\_", "~~~~~~~~~" },     /* SURVEY: a trace */
    { "  ____   ", " /|_||\\_ ", " '-o--o' " },      /* WARDRIVE: the car */
    { " . :. '  ", " ':. .:  ", "  .: '.  " },      /* CENSUS: a scatter */
    { ".------. ", "|[::::]| ", "'------' " },      /* MIRROR: the OLED */
    { " o---o   ", "  \\ / \\  ", "   o---o " },
    { " .-----+ ", " |< ! >| ", " +-----' " },      /* category watch */
    { " .-----. ", " |[  ]*| ", " '-----' " },      /* pager */
    { " .-----. ", " | 0/8 | ", " '-----' " },      /* counter */
    { "    __   ", " __|  |_ ", "         " },     /* capture edges */
    { "  .-.    ", " ( * ))) ", "  '-'    " },      /* finding */
};
static const uint8_t ART_HUE[V_COUNT + 1] = {
    LAP_CYAN | LAP_BRIGHT, LAP_YELLOW | LAP_BRIGHT, LAP_GREEN | LAP_BRIGHT, LAP_MAGENTA | LAP_BRIGHT,
    LAP_BLUE | LAP_BRIGHT, LAP_WHITE | LAP_BRIGHT, LAP_RED | LAP_BRIGHT,
    LAP_YELLOW | LAP_BRIGHT, LAP_CYAN | LAP_BRIGHT, LAP_GREEN | LAP_BRIGHT,
    LAP_MAGENTA | LAP_BRIGHT, LAP_CYAN | LAP_BRIGHT };

static void draw_header(int art)
{
    const int W = lap_cols();
    const bool live = art >= V_WA && art < V_COUNT;
    for (int r = 0; r < 3; r++) {
        const uint8_t color = r == 1 ? ART_HUE[art] : (ART_HUE[art] & 7);
        lap_put_str(0, r, ART[art][r], live ? LAP_ATTR(color, LAP_BLUE) : A(color));
    }
    lap_put_str(10, 0, "NODE", A(LAP_GREEN | LAP_BRIGHT));
    lap_put_str(15, 0, art < V_COUNT ? VIEW_NAME[art] : "FIND", LAP_UI_TEXT);
    if (s.have_peer) {
        const int len = (int)strlen(s.peer_name);
        if (W - len - 1 > 16 + (int)strlen(art < V_COUNT ? VIEW_NAME[art] : "FIND"))
            lap_put_str(W - len - 1, 0, s.peer_name, A(LAP_CYAN));
    }
    /* the rail: what is true now */
    static const char *const LSTATE[] = { "SCAN", "CONNECT", "SERVICES", "CHARS", "CCCD", "SUBSCRIBE", "LINKED" };
    snprintf(s.chip[0], sizeof(s.chip[0]), "%s", LSTATE[s.link]);
    const node_t *n = s.n;
    snprintf(s.chip[1], sizeof(s.chip[1]), "%s", node_job_name(n->job_id));
    for (char *c = s.chip[1]; *c; c++) if (*c >= 'a' && *c <= 'z') *c = (char)(*c - 32);
    if (n->bat_v > 0) {
        char v[16];
        snprintf(s.chip[2], sizeof(s.chip[2]), "%sV", volts(v, sizeof(v), n->bat_v));
    } else snprintf(s.chip[2], sizeof(s.chip[2]), "BAT");
    if (s.rssi != 127 && linked()) snprintf(s.chip[3], sizeof(s.chip[3]), "%d dBm", s.rssi);
    else snprintf(s.chip[3], sizeof(s.chip[3]), "RSSI");
    s.left[0] = (lap_chip_t){ s.chip[0], true, linked() ? LAP_UI_LIVE : s.link ? LAP_UI_WARN : LAP_CYAN };
    s.left[1] = (lap_chip_t){ s.chip[1], linked() && n->job_id != NODE_JOB_IDLE, LAP_UI_VALUE };
    s.left[2] = (lap_chip_t){ n->wd_mode == NODE_WD_WATCH ? "WD WATCH" : "WD", linked() && n->wd_on, LAP_MAGENTA };
    s.left[3] = (lap_chip_t){ "TRK", n->ntrk > 0, LAP_UI_ALARM };
    const bool armed = s.m.armed || n->replay.armed;
    s.left[4] = (lap_chip_t){ armed ? "TX ARMED" : "TX", linked() && armed, LAP_UI_ALARM };
    s.right[0] = (lap_chip_t){ s.chip[2], n->bat_v > 0, LAP_CYAN };
    s.right[1] = (lap_chip_t){ s.chip[3], linked() && s.rssi != 127, LAP_GREEN };
    lap_ui_rail(10, 1, W - 10, s.left, 5, s.right, W >= 60 ? 2 : 1);
    /* Keep the original tabs in their row. The new pages use the large VIEW key. */
    s.tabs_y = live ? -1 : 2;
    int x = 10;
    const bool longn = W - 10 >= 64;
    for (int i = 0; !live && i < V_WA; i++) {
        s.tabs_x[i] = x;
        char t[16];
        snprintf(t, sizeof(t), "%d%s", i + 1, longn && i != V_WATCH ? VIEW_NAME[i] : VIEW_SHORT[i]);
        const bool on = linked() && i == s.view;
        lap_put_str(x, 2, t, on ? LAP_ATTR(LAP_BLACK, LAP_CYAN | LAP_BRIGHT) : linked() ? LAP_UI_DIM : LAP_UI_FAINT);
        x += (int)strlen(t) + 1;
    }
    s.tabs_x[V_WA] = x;
    lap_hline(0, 3, W, '-', LAP_UI_FAINT);
}

static void draw_status(void)
{
    const int y = s.ky - 1, W = lap_cols();
    const uint32_t now = lap_millis();
    if (s.msg[0] && now - s.msg_at < 8000u) {
        lap_put_cell(0, y, s.msg_warn ? '!' : '>', A(s.msg_warn ? LAP_RED | LAP_BRIGHT : LAP_GREEN | LAP_BRIGHT));
        put_clip(2, y, W - 2, s.msg, s.msg_warn ? A(LAP_YELLOW | LAP_BRIGHT) : LAP_UI_TEXT);
        return;
    }
    static const char *const HINT[V_COUNT] = {
        "p ping  t status  n note  d unlink", "f channels  w start  x stop", "f range  w start  < > cursor  h clear",
        "w wardrive on/off  h clear  a alert", "f frequency  w start  x stop  h clear", "s takes a shot of the OLED  n next screen",
        "f preset  w start  a arm TX  x stop  h clear",
        "v view  w start  x stop", "v view  w start  x stop", "v view  w start  x stop",
        "v view  o options  w capture  x stop" };
    put_clip(1, y, W - 1, linked() ? HINT[s.view] : "c connect  s rescan  r reconnect  a auto", LAP_UI_DIM);
}

static void key_set(int i, const char *label, const char *value, char k, bool on, bool dim)
{
    if (value) { snprintf(s.kval[i], sizeof(s.kval[i]), "%s", value); value = s.kval[i]; }
    s.keys[i] = (lap_btn_t){ label, value, k, on, dim, false };
}

static bool live_running(void)
{
    const node_t *n = s.n;
    switch (s.view) {
    case V_WA: return n->wd_mode == NODE_WD_WATCH;
    case V_PAGERS: return n->job_id == NODE_JOB_PAGERS;
    case V_METERS: return n->job_id == NODE_JOB_METERS;
    case V_SUB: return n->job_id == NODE_JOB_CENSUS || n->job_id == NODE_JOB_REPLAY || n->replay.sending;
    default: return false;
    }
}

static void draw_keys(void)
{
    const node_t *n = s.n;
    const bool busy = n->job_id != NODE_JOB_IDLE;
    int k = 0;
    if (!linked()) {
        key_set(k++, "CONNECT", s.ndev ? s.dev[s.dsel].name : "none", 'c', false, !s.ndev || s.link != L_SCAN);
        key_set(k++, "RESCAN", NULL, 's', false, false);
        key_set(k++, "RECONNECT", s.have_peer ? s.peer_name : "none", 'r', false, !s.have_peer || s.link != L_SCAN);
        key_set(k++, "AUTO", s.auto_rc ? "on" : "off", 'a', s.auto_rc, false);
    } else {
        key_set(k++, "VIEW", VIEW_NAME[s.view], 'v', false, false);
        switch (s.view) {
        case V_WA: case V_PAGERS: case V_METERS: case V_SUB: {
            const bool running = live_running();
            key_set(k++, running ? "STOP" : s.view == V_SUB ? "CAPTURE" : "START", NULL,
                    running ? 'x' : 'w', running, false);
            break;
        }
        case V_LINK:
            key_set(k++, "PING", NULL, 'p', false, false);
            key_set(k++, "STATUS", NULL, 't', false, false);
            key_set(k++, "NOTE", NULL, 'n', false, false);
            key_set(k++, "UNLINK", NULL, 'd', false, false);
            break;
        case V_WATCH: {
            char v[12];
            snprintf(v, sizeof(v), "%d ch", s.wn ? s.wn : n->nchan);
            key_set(k++, "CHANNELS", v, 'f', false, false);
            key_set(k++, "START", NULL, 'w', n->job_id == NODE_JOB_WATCH, false);
            key_set(k++, "STOP", NULL, 'x', false, !busy);
            break;
        }
        case V_SURVEY: {
            char v[24], lo[12], hi[12];
            snprintf(lo, sizeof(lo), "%lu", (unsigned long)(s.s_lo / 1000000u));
            snprintf(hi, sizeof(hi), "%lu", (unsigned long)(s.s_hi / 1000000u));
            snprintf(v, sizeof(v), "%s-%s", lo, hi);
            key_set(k++, "RANGE", v, 'f', false, false);
            key_set(k++, "START", NULL, 'w', n->job_id == NODE_JOB_SURVEY, false);
            key_set(k++, "STOP", NULL, 'x', false, !busy);
            key_set(k++, "CLEAR", NULL, 'h', false, false);
            break;
        }
        case V_WARD:
            key_set(k++, "WARDRIVE", n->wd_on ? "on" : "off", 'w', n->wd_on, false);
            key_set(k++, "ALERT", s.trk_alert ? "on" : "off", 'a', s.trk_alert, false);
            key_set(k++, "CLEAR", NULL, 'h', false, false);
            break;
        case V_CENSUS: {
            char v[16];
            node_fmt_mhz(v, sizeof(v), s.c_hz);
            key_set(k++, "FREQ", v, 'f', false, false);
            key_set(k++, "START", NULL, 'w', n->job_id == NODE_JOB_CENSUS, false);
            key_set(k++, "STOP", NULL, 'x', false, !busy);
            key_set(k++, "CLEAR", NULL, 'h', false, false);
            break;
        }
        case V_MESH: {
            char v[12];
            snprintf(v, sizeof(v), "%d dBm", s.m_dbm);
            key_set(k++, "PRESET", MESH_TAG[s.m_preset % MESH_PRESETS], 'f', false, false);
            key_set(k++, "START", NULL, 'w', n->job_id == NODE_JOB_MESH, false);
            key_set(k++, s.m.armed ? "DISARM" : "ARM TX", v, 'a', s.m.armed, false);
            key_set(k++, "STOP", NULL, 'x', false, !busy);
            break;
        }
        default:
            key_set(k++, "SHOT", NULL, 's', false, false);
            key_set(k++, "NEXT", "OLED", 'n', false, false);
            break;
        }
    }
    if (!linked() || s.view < V_WA) key_set(k++, "OPTIONS", NULL, 'o', false, false);
    s.nkeys = k;
    lap_ui_keys(0, s.ky, lap_cols(), s.kh, s.keys, k, linked() && s.view >= V_WA ? LAP_KEYS_FILL : -1);
}

static int put_kv(int x, int y, const char *k, const char *v, uint8_t vattr)
{
    lap_put_str(x, y, k, LAP_UI_DIM);
    x += (int)strlen(k) + 1;
    lap_put_str(x, y, v && v[0] ? v : "-", v && v[0] ? vattr : LAP_UI_FAINT);
    return x + (int)strlen(v && v[0] ? v : "-") + 2;
}

/* ---- FIND: the scan list --------------------------------------------------------------------- */

static void draw_find(int y0, int y1)
{
    const int W = lap_cols();
    const uint32_t now = lap_millis();
    if (s.link != L_SCAN) {
        static const char *const STEP[] = { "", "connecting", "finding the node service", "finding CMD and EVT",
                                            "finding EVT's CCCD", "turning on notifications", "" };
        lap_box(0, y0, W, 5, " LINKING ", A(LAP_YELLOW));
        put_clip(2, y0 + 1, W - 4, s.peer_name, A(LAP_CYAN | LAP_BRIGHT));
        char t[64];
        snprintf(t, sizeof(t), "step %d of 5: %s", s.link, STEP[s.link]);
        put_clip(2, y0 + 2, W - 4, t, LAP_UI_TEXT);
        lap_ui_meter(2, y0 + 3, W - 4, (float)s.link / 6.0f, LAP_YELLOW | LAP_BRIGHT);
        y0 += 6;
    }
    if (!s.fitted) {
        put_clip(2, y0 + 1, W - 2, "This board has no Bluetooth.", A(LAP_RED | LAP_BRIGHT));
        return;
    }
    s.list_y = y0 + 1;
    s.list_rows = 0;
    lap_box(0, y0, W, y1 - y0, " NODES NEAR ", A(LAP_CYAN));
    if (!s.ndev) {
        static const char *const EMPTY[] = {
            "      .-.        ",
            "   ( (   ) )     ",
            "      '-'        ",
            "      /|\\        ",
            "     / | \\       " };
        const int x = (W - 17) / 2, y = y0 + 2;
        for (int i = 0; i < 5 && y + i < y1 - 3; i++) lap_put_str(x, y + i, EMPTY[i], A(i == 1 ? LAP_CYAN | LAP_BRIGHT : LAP_BLUE | LAP_BRIGHT));
        const char *m = s.scan > 0 ? "listening for LS-NODE adverts" : "starting the Bluetooth scan";
        put_clip((W - (int)strlen(m)) / 2 > 1 ? (W - (int)strlen(m)) / 2 : 1, y + 6 < y1 - 1 ? y + 6 : y1 - 2, W - 2, m, LAP_UI_TEXT);
        return;
    }
    if (s.dsel >= s.ndev) s.dsel = s.ndev - 1;
    for (int i = 0; i < s.ndev; i++) {
        const int y = s.list_y + i * 3;
        if (y + 2 > y1 - 1) break;
        s.list_rows = i + 1;
        const found_t *d = &s.dev[i];
        const bool sel = i == s.dsel, stale = now - d->last > STALE_MS;
        lap_put_str(1, y, sel ? ">" : " ", A(LAP_YELLOW | LAP_BRIGHT));
        put_clip(3, y, 20, d->name[0] ? d->name : "(node)", sel ? A(LAP_CYAN | LAP_BRIGHT) : stale ? LAP_UI_DIM : LAP_UI_TEXT);
        char t[64];
        snprintf(t, sizeof(t), "%4d dBm", d->rssi);
        lap_put_str(24, y, t, stale ? LAP_UI_FAINT : A(LAP_GREEN | LAP_BRIGHT));
        if (W - 34 >= 8) lap_ui_meter(33, y, W - 34 > 30 ? 30 : W - 34, ((float)d->rssi + 100.0f) / 60.0f, stale ? LAP_BLUE : LAP_GREEN | LAP_BRIGHT);
        int x = 3;
        if (d->status) {
            x = put_kv(x, y + 1, "job", node_job_name(d->job), A(LAP_UI_VALUE));
            x = put_kv(x, y + 1, "wd", d->wd ? "on" : "off", A(d->wd ? LAP_MAGENTA | LAP_BRIGHT : LAP_WHITE));
            if (d->batt) snprintf(t, sizeof(t), "%d.%02d V", d->batt * 5 / 100, d->batt * 5 % 100);
            else snprintf(t, sizeof(t), "USB");
            x = put_kv(x, y + 1, "batt", t, A(LAP_CYAN | LAP_BRIGHT));
        } else x = put_kv(x, y + 1, "status", "waiting for scan response", LAP_UI_DIM);
        fmt_addr(t, sizeof(t), d->addr, true);
        if (x + 17 < W - 1) lap_put_str(W - 18, y + 1, t, LAP_UI_FAINT);
    }
}

/* ---- LINK ----------------------------------------------------------------------------------- */

static uint8_t kind_attr(int kind)
{
    switch (kind) {
    case NL_OK: return A(LAP_GREEN | LAP_BRIGHT);
    case NL_ER: case NL_BAD: return A(LAP_RED | LAP_BRIGHT);
    case NL_HI: return A(LAP_CYAN | LAP_BRIGHT);
    case NL_CA_ON: return A(LAP_YELLOW | LAP_BRIGHT);
    case NL_CA_OFF: return A(LAP_YELLOW);
    case NL_DT: return LAP_ATTR(LAP_WHITE | LAP_BRIGHT, LAP_RED);
    case NL_JOB: return A(LAP_MAGENTA | LAP_BRIGHT);
    case NL_GP: return A(LAP_BLUE | LAP_BRIGHT);
    case NL_PONG: return A(LAP_GREEN);
    default: return LAP_UI_DIM;
    }
}

static void draw_link(int y0, int y1)
{
    const int W = lap_cols();
    const node_t *n = s.n;
    char t[64], u[16];
    int y = y0;
    lap_box(0, y, W, 5, " NODE ", A(LAP_CYAN));
    int x = put_kv(2, y + 1, "name", n->name[0] ? n->name : s.peer_name, A(LAP_CYAN | LAP_BRIGHT));
    if (x + 12 < W) x = put_kv(x, y + 1, "fw", n->fw, A(LAP_UI_VALUE));
    x = put_kv(2, y + 2, "radio", n->radio, A(!strcmp(n->radio, "ok") ? LAP_GREEN | LAP_BRIGHT : LAP_RED | LAP_BRIGHT));
    x = put_kv(x, y + 2, "lr", n->lr, LAP_UI_TEXT);
    if (x + 20 < W) put_kv(x, y + 2, "mac", n->mac, LAP_UI_DIM);
    snprintf(t, sizeof(t), "%s/%s kHz", n->spi_khz[0] ? n->spi_khz : "-", n->session_khz[0] ? n->session_khz : "-");
    x = put_kv(2, y + 3, "spi", t, LAP_UI_TEXT);
    if (x + 8 < W) { lap_put_str(x, y + 3, "caps", LAP_UI_DIM); put_clip(x + 5, y + 3, W - x - 7, n->caps[0] ? n->caps : "-", A(LAP_MAGENTA | LAP_BRIGHT)); }
    if (!n->have_hi) put_clip(2, y + 1, W - 4, "waiting for HI from the node", LAP_UI_DIM);
    y += 5;

    lap_box(0, y, W, 6, " STATUS ", A(LAP_BLUE | LAP_BRIGHT));
    const int half = W / 2;
    if (n->bat_v > 0) snprintf(t, sizeof(t), "%s V", volts(u, sizeof(u), n->bat_v));
    else snprintf(t, sizeof(t), "%s", n->bat[0] ? n->bat : "-");
    lap_put_str(2, y + 1, "BAT", LAP_UI_DIM);
    lap_put_str(6, y + 1, t, A(LAP_CYAN | LAP_BRIGHT));
    if (n->bat_v > 0 && half - 16 >= 6) lap_ui_meter(14, y + 1, half - 16 > 30 ? 30 : half - 16, (n->bat_v - 3.3f) / 0.9f, n->bat_v < 3.5f ? LAP_RED | LAP_BRIGHT : LAP_GREEN | LAP_BRIGHT);
    if (n->pa_c > -999) snprintf(t, sizeof(t), "%s C", f1(u, sizeof(u), n->pa_c));
    else snprintf(t, sizeof(t), "%s", n->pa[0] ? n->pa : "-");
    lap_put_str(half, y + 1, "PA", LAP_UI_DIM);
    lap_put_str(half + 3, y + 1, t, A(n->pa_c > 60 ? LAP_RED | LAP_BRIGHT : LAP_YELLOW | LAP_BRIGHT));
    if (n->pa_c > -999 && W - half - 14 >= 6) lap_ui_meter(half + 11, y + 1, W - half - 13 > 30 ? 30 : W - half - 13, (n->pa_c - 20.0f) / 60.0f, n->pa_c > 60 ? LAP_RED | LAP_BRIGHT : LAP_YELLOW | LAP_BRIGHT);
    x = put_kv(2, y + 2, "job", node_job_name(n->job_id), A(LAP_UI_VALUE));
    x = put_kv(x, y + 2, "wd", n->wd_on ? "on" : "off", A(n->wd_on ? LAP_MAGENTA | LAP_BRIGHT : LAP_WHITE));
    x = put_kv(x, y + 2, "gps", n->gps, A(LAP_BLUE | LAP_BRIGHT));
    if (x + 8 < W) put_kv(x, y + 2, "ev", n->ev, LAP_UI_TEXT);
    x = put_kv(2, y + 3, "up", n->up, LAP_UI_TEXT);
    x = put_kv(x, y + 3, "heap", n->heap, LAP_UI_TEXT);
    if (x + 10 < W) put_kv(x, y + 3, "psram", n->psram, LAP_UI_TEXT);
    if (s.rssi != 127) snprintf(t, sizeof(t), "%d dBm", s.rssi); else snprintf(t, sizeof(t), "-");
    x = put_kv(2, y + 4, "link", t, A(LAP_GREEN | LAP_BRIGHT));
    snprintf(t, sizeof(t), "%d", s.mtu);
    x = put_kv(x, y + 4, "mtu", t, LAP_UI_TEXT);
    snprintf(t, sizeof(t), "%lu/%d", (unsigned long)s.sent, s.qn);
    x = put_kv(x, y + 4, "sent/q", t, LAP_UI_TEXT);
    if (n->pong_at && x + 12 < W) { snprintf(t, sizeof(t), "%lu", (unsigned long)n->pong_ms); put_kv(x, y + 4, "pong", t, A(LAP_GREEN)); }
    y += 6;

    const int rows = y1 - y - 2;
    if (rows < 1) return;
    snprintf(t, sizeof(t), " EVENTS %lu ", (unsigned long)n->lines);
    lap_box(0, y, W, rows + 2, t, A(LAP_MAGENTA));
    const int shown = rows < n->log_n ? rows : n->log_n;
    for (int i = 0; i < shown; i++) {        /* oldest at the top, newest at the bottom, as a console */
        const int at = (n->log_head - (shown - 1 - i) + NODE_LOG) % NODE_LOG;
        put_clip(2, y + 1 + i, W - 4, n->log[at].text, i == shown - 1 ? kind_attr(n->log[at].kind) : (uint8_t)(kind_attr(n->log[at].kind) & 0xF7));
    }
    if (!n->log_n) put_clip(2, y + 1, W - 4, "nothing from the node yet", LAP_UI_FAINT);
}

/* ---- WATCH ----------------------------------------------------------------------------------- */

/* A channel's key-ups over time, two rows of braille: a logic trace, high
   while keyed, low while quiet, with an edge where it changed. One slot a WS
   report (10 s), so it moves only when the node reports. */
static void draw_strip(int x, int y, int cells, const uint8_t *hist, bool two_rows)
{
    for (int cx = 0; cx < cells; cx++) {
        uint8_t up = 0, lo = 0;
        bool edge = false, any_on = false;
        for (int k = 0; k < 2; k++) {
            const int j = NODE_HIST - (cells - cx) * 2 + k;
            const bool on = j >= 0 && hist[j], was = j > 0 && hist[j - 1];
            any_on |= on;
            if (j > 0 && on != was) {                       /* the edge: a full column */
                up |= (uint8_t)(BIT[k][0] | BIT[k][1] | BIT[k][2] | BIT[k][3]);
                lo |= (uint8_t)(BIT[k][0] | BIT[k][1] | BIT[k][2] | BIT[k][3]);
                edge = true;
            } else if (on) up |= BIT[k][0];
            else lo |= BIT[k][3];
        }
        if (two_rows) {
            lap_put_cell(x + cx, y, up ? LAP_BRAILLE(up) : ' ', A(LAP_YELLOW | LAP_BRIGHT));
            lap_put_cell(x + cx, y + 1, lo ? LAP_BRAILLE(lo) : ' ', edge ? A(LAP_YELLOW | LAP_BRIGHT) : A(LAP_BLUE | LAP_BRIGHT));
        } else {
            uint8_t d = 0;
            for (int k = 0; k < 2; k++) {
                const int j = NODE_HIST - (cells - cx) * 2 + k;
                d |= j >= 0 && hist[j] ? BIT[k][0] : BIT[k][3];
            }
            lap_put_cell(x + cx, y, LAP_BRAILLE(d), any_on ? A(LAP_YELLOW | LAP_BRIGHT) : A(LAP_BLUE | LAP_BRIGHT));
        }
    }
}

static void draw_watch(int y0, int y1)
{
    const int W = lap_cols();
    const node_t *n = s.n;
    char t[96], m[16], a[12], b[12];
    if (!n->nchan) {
        static const char *const ART_W[] = { "   ((  |  ))   ", "      /|\\      ", "     / | \\     ", "    /  |  \\    " };
        const int x = (W - 15) / 2;
        for (int i = 0; i < 4; i++) lap_put_str(x, y0 + 1 + i, ART_W[i], A(i ? LAP_BLUE | LAP_BRIGHT : LAP_YELLOW | LAP_BRIGHT));
        put_clip(2, y0 + 6, W - 4, "No channels watched. f types up to 6", LAP_UI_TEXT);
        put_clip(2, y0 + 7, W - 4, "MHz values, w starts the watch.", LAP_UI_TEXT);
        return;
    }
    snprintf(t, sizeof(t), "WS %lu  %s ms/pass  %s ms/dwell  thr %d", (unsigned long)n->ws_passes,
             f1(a, sizeof(a), n->ws_ms_pass), f1(b, sizeof(b), n->ws_ms_dwell), s.w_thr);
    put_clip(0, y0, W, t, LAP_UI_DIM);
    const int room = y1 - y0 - 1;
    /* five rows a channel when there is room for a key-up list too, fewer when not */
    const int per = room / n->nchan >= 9 ? 5 : room / n->nchan >= 5 ? 5 : room / n->nchan >= 4 ? 4 : room / n->nchan >= 3 ? 3 : 2;
    const int cells = W - 3 < NODE_HIST / 2 ? W - 3 : NODE_HIST / 2;
    int y = y0 + 1;
    for (int i = 0; i < n->nchan; i++, y += per) {
        const node_chan_t *c = &n->chan[i];
        if (y + per > y1) break;
        node_fmt_mhz(m, sizeof(m), c->hz);
        snprintf(t, sizeof(t), "%d", i + 1);
        lap_put_str(0, y, t, A(LAP_BLUE | LAP_BRIGHT));
        lap_put_str(2, y, m, c->on ? A(LAP_YELLOW | LAP_BRIGHT) : LAP_UI_TEXT);
        int x = lap_ui_chip(13, y, c->on ? "KEYED" : "quiet", c->on, c->on ? LAP_UI_WARN : LAP_BLUE) + 1;
        snprintf(t, sizeof(t), "%s%s dB", c->db >= 0 ? "+" : "", f1(a, sizeof(a), c->db));
        lap_put_str(x, y, t, c->on ? A(LAP_YELLOW | LAP_BRIGHT) : A(LAP_GREEN));
        x += 10;
        snprintf(t, sizeof(t), "x%lu", (unsigned long)c->keyups);
        const int cx_count = W - (int)strlen(t) - 1;
        lap_put_str(cx_count, y, t, c->keyups ? A(LAP_MAGENTA | LAP_BRIGHT) : LAP_UI_FAINT);
        const int mw = cx_count - 1 - x > 40 ? 40 : cx_count - 1 - x;
        if (mw >= 6) lap_ui_meter(x, y, mw, c->db / 40.0f, c->on ? LAP_YELLOW | LAP_BRIGHT : LAP_GREEN);
        if (per >= 4) draw_strip(2, y + 1, cells, c->hist, true);
        else draw_strip(2, y + 1, cells, c->hist, false);
        if (per >= 3) {
            const int dy = per >= 4 ? y + 3 : y + 2;
            if (c->on) snprintf(t, sizeof(t), "keyed at %s dBFS  floor %s dBFS", f1(a, sizeof(a), c->dbfs), f1(b, sizeof(b), c->floor_dbfs));
            else if (c->keyups) snprintf(t, sizeof(t), "last %lu ms, peak +%s  floor %s dBFS", (unsigned long)c->last_ms,
                                         f1(a, sizeof(a), c->peak_db), f1(b, sizeof(b), c->floor_dbfs));
            else if (n->ws_count) snprintf(t, sizeof(t), "floor %s dBFS", f1(a, sizeof(a), c->floor_dbfs));
            else snprintf(t, sizeof(t), "waiting for the node's first level report");
            put_clip(2, dy, W - 3, t, c->on ? A(LAP_YELLOW) : LAP_UI_DIM);
        }
    }
    /* the latest key-ups and drops, newest first: the same as the timeline */
    int rows = y1 - y - 2;
    if (rows > (n->ca_n ? n->ca_n : 1)) rows = n->ca_n ? n->ca_n : 1;
    if (rows < 1 || y + rows + 2 > y1) return;
    lap_box(0, y, W, rows + 2, " KEY-UPS ", A(LAP_YELLOW));
    for (int i = 0; i < rows && i < n->ca_n; i++) {
        const node_ca_t *r = &n->ca_log[(n->ca_head - i + NODE_CA_LOG) % NODE_CA_LOG];
        node_fmt_mhz(m, sizeof(m), r->hz);
        if (r->on) snprintf(t, sizeof(t), "^ %-9s up   +%s dB  %s dBFS", m, f1(a, sizeof(a), r->db), f1(b, sizeof(b), r->dbfs));
        else snprintf(t, sizeof(t), "v %-9s down %lu ms  peak +%s dB", m, (unsigned long)r->ms, f1(a, sizeof(a), r->db));
        put_clip(2, y + 1 + i, W - 4, t, r->on ? A(LAP_YELLOW | LAP_BRIGHT) : (i ? LAP_UI_DIM : LAP_UI_TEXT));
    }
    if (!n->ca_n) put_clip(2, y + 1, W - 4, "no carrier has keyed up yet", LAP_UI_FAINT);
}

/* ---- SURVEY ---------------------------------------------------------------------------------- */

static void draw_survey(int y0, int y1)
{
    const int W = lap_cols();
    const node_t *n = s.n;
    char t[96], a[16], b[16];
    if (!n->sv_lines) {
        static const char *const ART_S[] = { "        /\\         ", "   /\\  /  \\  /\\    ", "__/  \\/    \\/  \\___" };
        const int x = (W - 19) / 2;
        for (int i = 0; i < 3; i++) lap_put_str(x, y0 + 1 + i, ART_S[i], A(LAP_GREEN | (i == 2 ? 0 : LAP_BRIGHT)));
        node_fmt_mhz(a, sizeof(a), s.s_lo);
        node_fmt_mhz(b, sizeof(b), s.s_hi);
        snprintf(t, sizeof(t), "No sweep yet. w sweeps %s - %s MHz, f sets the range.", a, b);
        put_clip(2, y0 + 5, W - 4, t, LAP_UI_TEXT);
        return;
    }
    node_fmt_mhz(a, sizeof(a), n->sv_lo);
    node_fmt_mhz(b, sizeof(b), n->sv_hi);
    snprintf(t, sizeof(t), "%s - %s MHz   pass %lu   ", a, b, (unsigned long)n->sv_passes);
    put_clip(0, y0, W, t, LAP_UI_TEXT);
    /* the scale: the floor of this pass to the highest held peak */
    int lo = 255, hi = 0;
    for (int i = 0; i < NODE_SV_COLS; i++) {
        if (n->sv_cur[i] && n->sv_cur[i] < lo) lo = n->sv_cur[i];
        if (n->sv_peak[i] > hi) hi = n->sv_peak[i];
    }
    if (lo > hi) lo = hi;
    int lo_db = lo - 160 - 3, hi_db = hi - 160 + 4;
    if (hi_db - lo_db < 30) hi_db = lo_db + 30;
    const int sx = 5, sw = W - sx - 1, sy = y0 + 1, sh = y1 - y0 - 5 < 3 ? 3 : y1 - y0 - 5;
    const int dots_h = sh * 4;
    int prev = -1;
    const int cur_cell = (s.cursor * 2 + 1) * sw / (NODE_SV_COLS * 2);
    for (int cx = 0; cx < sw; cx++) {
        int top[2], hold[2], from[2];
        bool have[2];
        for (int k = 0; k < 2; k++) {
            const int i = (cx * 2 + k) * NODE_SV_COLS / (sw * 2);
            have[k] = n->sv_cur[i] != 0;
            const float tc = (float)(n->sv_cur[i] - 160 - lo_db) / (float)(hi_db - lo_db);
            const float tp = (float)(n->sv_peak[i] - 160 - lo_db) / (float)(hi_db - lo_db);
            top[k] = have[k] ? dots_h - 1 - (int)((tc < 0 ? 0 : tc > 1 ? 1 : tc) * (float)(dots_h - 1) + 0.5f) : dots_h;
            hold[k] = n->sv_peak[i] ? dots_h - 1 - (int)((tp < 0 ? 0 : tp > 1 ? 1 : tp) * (float)(dots_h - 1) + 0.5f) : dots_h;
            from[k] = prev < 0 || !have[k] ? top[k] : prev;
            prev = have[k] ? top[k] : -1;
        }
        for (int cy = 0; cy < sh; cy++) {
            uint8_t trace = 0, fill = 0, held = 0;
            for (int k = 0; k < 2; k++)
                for (int r = 0; r < 4; r++) {
                    const int d = cy * 4 + r;
                    const int l = from[k] < top[k] ? from[k] : top[k], h = from[k] > top[k] ? from[k] : top[k];
                    if (have[k] && d >= l && d <= h) trace |= BIT[k][r];
                    else if (have[k] && d > h + 1 && !(d & 3) && ((d / 4 + cx + k) & 1)) fill |= BIT[k][r];
                    if (d == hold[k] && d < l) held |= BIT[k][r];
                }
            const uint8_t dots = trace | fill | held;
            uint8_t col = trace ? LAP_GREEN | LAP_BRIGHT : held ? LAP_YELLOW | LAP_BRIGHT : LAP_BLUE;
            if (cx == cur_cell) col = trace ? LAP_MAGENTA | LAP_BRIGHT : LAP_MAGENTA;
            lap_put_cell(sx + cx, sy + cy, dots ? LAP_BRAILLE(dots) : (cx == cur_cell ? ':' : ' '), A(col));
        }
    }
    for (int q = 0; q <= 4; q++) {
        const int row = sy + (sh - 1) * q / 4;
        snprintf(t, sizeof(t), "%4d", lo_db + (hi_db - lo_db) * (4 - q) / 4);
        lap_put_str(0, row, t, LAP_UI_FAINT);
        lap_put_cell(4, row, '+', A(LAP_BLUE | LAP_BRIGHT));
    }
    const int ay = sy + sh;
    lap_hline(sx, ay, sw, '-', A(LAP_BLUE));
    for (int q = 0; q <= 4; q++) lap_put_cell(sx + (sw - 1) * q / 4, ay, '+', A(LAP_BLUE | LAP_BRIGHT));
    lap_put_cell(sx + cur_cell, ay, '^', A(LAP_MAGENTA | LAP_BRIGHT));
    /* the cursor and the strongest column */
    const uint32_t span = n->sv_hi - n->sv_lo;
    const uint32_t chz = n->sv_lo + (uint32_t)((uint64_t)span * (uint64_t)(2 * s.cursor + 1) / (2 * NODE_SV_COLS));
    node_fmt_mhz(a, sizeof(a), chz);
    snprintf(t, sizeof(t), "CURSOR %s MHz  %d dBFS  peak %d", a, n->sv_cur[s.cursor] ? n->sv_cur[s.cursor] - 160 : -160,
             n->sv_peak[s.cursor] ? n->sv_peak[s.cursor] - 160 : -160);
    put_clip(0, ay + 1, W, t, A(LAP_MAGENTA | LAP_BRIGHT));
    if (n->sp_have) {
        node_fmt_mhz(a, sizeof(a), n->sp_hz);
        snprintf(t, sizeof(t), "PEAK %s MHz %s dBFS  %lu ms %lu st", a, f1(b, sizeof(b), n->sp_dbfs),
                 (unsigned long)(n->sp_ms + 0.5f), (unsigned long)n->sp_steps);
        put_clip(0, ay + 2, W, t, A(LAP_YELLOW | LAP_BRIGHT));
    }
}

/* ---- WARDRIVE --------------------------------------------------------------------------------- */

static void draw_ward(int y0, int y1)
{
    const int W = lap_cols();
    const node_t *n = s.n;
    char t[96], m[20];
    int y = y0;
    lap_put_str(0, y, "WIFI", LAP_UI_DIM);
    int x = 5;
    snprintf(t, sizeof(t), "%u APs/%lu", n->wf_unique, (unsigned long)n->wf_lines);
    lap_put_str(x, y, t, A(LAP_CYAN | LAP_BRIGHT));
    x += (int)strlen(t) + 2;
    lap_put_str(x, y, "BLE", LAP_UI_DIM);
    snprintf(t, sizeof(t), "%u/%lu", n->bl_unique, (unsigned long)n->bl_lines);
    lap_put_str(x + 4, y, t, A(LAP_BLUE | LAP_BRIGHT));
    x += 6 + (int)strlen(t);
    if (x + 10 < W) { lap_put_str(x, y, "POS", LAP_UI_DIM); lap_put_str(x + 4, y, s.pos_src, s.pos.ok ? A(LAP_GREEN | LAP_BRIGHT) : LAP_UI_FAINT); }
    if (!n->wd_on && !n->wf_lines && !n->bl_lines) put_clip(0, y + 1, W, "wardrive is off: w turns the node's Wi-Fi and BLE observer on", LAP_UI_DIM);
    y += 2;

    /* the channels: unique APs on 1..14, bars in braille dots */
    const int ch_w = W >= 46 ? 3 : 2, bar_w = ch_w - 1;
    const int bh = y1 - y0 > 40 ? 4 : 3;
    lap_box(0, y, W, bh + 3, " CHANNELS ", A(LAP_CYAN));
    int mx = 1;
    for (int c = 1; c <= NODE_WF_CH; c++) if (n->wf_per_ch[c] > mx) mx = n->wf_per_ch[c];
    for (int c = 1; c <= NODE_WF_CH; c++) {
        const int cx = 2 + (c - 1) * ch_w;
        if (cx + 1 >= W - 1) break;
        const int dots = n->wf_per_ch[c] ? 1 + (n->wf_per_ch[c] * (bh * 4 - 1)) / mx : 0;
        for (int r = 0; r < bh; r++) {
            uint8_t d = 0;
            for (int k = 0; k < 4; k++) {
                const int from_bottom = (bh - 1 - r) * 4 + (3 - k);
                if (from_bottom < dots) d |= (uint8_t)(BIT[0][k] | BIT[1][k]);
            }
            const uint8_t hue = c == 1 || c == 6 || c == 11 ? LAP_CYAN | LAP_BRIGHT : LAP_BLUE | LAP_BRIGHT;
            for (int w = 0; w < bar_w; w++)
                lap_put_cell(cx + w, y + 1 + r, d ? LAP_BRAILLE(d) : (r == bh - 1 ? '.' : ' '), d ? A(hue) : LAP_UI_FAINT);
        }
        snprintf(t, sizeof(t), "%d", c % 10);
        lap_put_str(cx, y + 1 + bh, t, c == 1 || c == 6 || c == 11 ? A(LAP_CYAN) : LAP_UI_FAINT);
    }
    snprintf(t, sizeof(t), "max %d", mx);
    if (2 + NODE_WF_CH * ch_w + 8 < W) lap_put_str(W - (int)strlen(t) - 2, y + 1, t, LAP_UI_DIM);
    y += bh + 3;

    /* trackers: the panel that matters */
    const int th = (n->ntrk ? n->ntrk * 2 : 1) + 2;
    if (y + th <= y1) {
        lap_box(0, y, W, th, n->ntrk ? " ! TRACKERS WITH THE NODE ! " : " TRACKERS ", n->ntrk ? A(LAP_RED | LAP_BRIGHT) : A(LAP_GREEN));
        if (!n->ntrk) put_clip(2, y + 1, W - 4, "none has stayed with the node 10 minutes", LAP_UI_DIM);
        for (int i = 0; i < n->ntrk; i++) {
            const node_tracker_t *k = &n->trk[i];
            const int ry = y + 1 + i * 2;
            fmt_addr(m, sizeof(m), k->addr, false);
            snprintf(t, sizeof(t), "%s %s", k->kind, m);
            lap_put_cell(1, ry, '!', LAP_ATTR(LAP_WHITE | LAP_BRIGHT, LAP_RED));
            put_clip(3, ry, W - 4, t, A(LAP_RED | LAP_BRIGHT));
            if (k->moved >= 0) {
                snprintf(t, sizeof(t), " moved %d ", k->moved);
                if (5 + (int)strlen(m) + (int)strlen(k->kind) + (int)strlen(t) < W - 1)
                    lap_put_str(W - (int)strlen(t) - 1, ry, t, LAP_ATTR(LAP_BLACK, LAP_YELLOW | LAP_BRIGHT));
            }
            snprintf(t, sizeof(t), "%d min with the node  n=%d  %d dBm%s", k->seen_min, k->count, k->rssi, k->has_pos ? "  @" : "");
            put_clip(5, ry + 1, W - 6, t, LAP_UI_TEXT);
        }
        y += th;
    }

    /* recent Wi-Fi, then BLE */
    const int room = y1 - y;
    if (room < 3) return;
    int wrows = n->wf_n ? n->wf_n : 1;
    const int bwant = (n->bl_n ? n->bl_n : 1) + 2;
    if (wrows > room - 2 - (room >= 8 ? bwant < room / 2 ? bwant : room / 2 : 0)) wrows = room - 2 - (room >= 8 ? bwant < room / 2 ? bwant : room / 2 : 0);
    if (wrows < 1) wrows = 1;
    lap_box(0, y, W, wrows + 2, " RECENT WI-FI ", A(LAP_CYAN));
    for (int i = 0; i < wrows && i < n->wf_n; i++) {
        const node_wf_t *w = &n->wf[(n->wf_head - i + NODE_RECENT) % NODE_RECENT];
        snprintf(t, sizeof(t), "%4d", w->rssi);
        lap_put_str(1, y + 1 + i, t, A(LAP_GREEN | LAP_BRIGHT));
        snprintf(t, sizeof(t), "ch%-2d %-5.5s", w->ch, w->auth);
        lap_put_str(6, y + 1 + i, t, !strcmp(w->auth, "OPEN") ? A(LAP_YELLOW | LAP_BRIGHT) : LAP_UI_DIM);
        put_clip(17, y + 1 + i, W - 19 - (w->has_pos ? 2 : 0), w->ssid[0] ? w->ssid : "(hidden)", w->ssid[0] ? LAP_UI_TEXT : LAP_UI_FAINT);
        if (w->has_pos) lap_put_cell(W - 3, y + 1 + i, '@', A(LAP_GREEN));
    }
    if (!n->wf_n) put_clip(2, y + 1, W - 4, "no access points yet", LAP_UI_FAINT);
    y += wrows + 2;
    int brows = y1 - y - 2;
    if (brows > (n->bl_n ? n->bl_n : 1)) brows = n->bl_n ? n->bl_n : 1;
    if (brows < 1 || y + brows + 2 > y1) return;
    lap_box(0, y, W, brows + 2, " RECENT BLE ", A(LAP_BLUE | LAP_BRIGHT));
    if (!n->bl_n) put_clip(2, y + 1, W - 4, "no Bluetooth devices yet", LAP_UI_FAINT);
    for (int i = 0; i < brows && i < n->bl_n; i++) {
        const node_bl_t *d = &n->bl[(n->bl_head - i + NODE_RECENT) % NODE_RECENT];
        snprintf(t, sizeof(t), "%4d", d->rssi);
        lap_put_str(1, y + 1 + i, t, A(LAP_GREEN | LAP_BRIGHT));
        const bool trk = !strcmp(d->kind, "findmy") || !strcmp(d->kind, "tile") || !strcmp(d->kind, "smarttag") ||
                         !strcmp(d->kind, "chipolo") || !strcmp(d->kind, "fmdn");
        snprintf(t, sizeof(t), "%-9.9s", d->kind);
        lap_put_str(6, y + 1 + i, t, trk ? A(LAP_RED | LAP_BRIGHT) : A(LAP_MAGENTA));
        fmt_addr(m, sizeof(m), d->addr, false);
        put_clip(16, y + 1 + i, W - 18, strcmp(d->name, "-") && d->name[0] ? d->name : m, LAP_UI_TEXT);
    }
}

/* ---- CENSUS ------------------------------------------------------------------------------------ */

#define SC_W 160
#define SC_H 48
static uint8_t sc_dots[SC_H][SC_W];
static float sc_pwr[SC_H][SC_W];

static void draw_census(int y0, int y1)
{
    const int W = lap_cols();
    const node_t *n = s.n;
    char t[96], a[16], b[12], c[12];
    node_fmt_mhz(a, sizeof(a), n->census_hz ? n->census_hz : s.c_hz);
    snprintf(t, sizeof(t), "%s MHz  bursts %lu  ksps %d  thr %d dB", a, (unsigned long)n->xt_total, RATE_K[s.c_k], s.c_thr);
    put_clip(0, y0, W, t, LAP_UI_TEXT);
    if (!n->xt_n) {
        static const char *const ART_C[] = { "  .    :   '  ", " ' . :  . .   ", "   :  '   . : " };
        for (int i = 0; i < 3; i++) lap_put_str((W - 14) / 2, y0 + 2 + i, ART_C[i], A(LAP_BLUE | LAP_BRIGHT));
        put_clip(2, y0 + 6, W - 4, "No bursts yet. f sets the frequency, w starts the census.", LAP_UI_TEXT);
        return;
    }
    /* the scatter: offset (up/down) over time (left to right) */
    const int body = y1 - y0 - 1;
    int sh = body / 2 - 2;
    if (sh > SC_H) sh = SC_H;
    if (sh < 3) sh = 3;
    int sw = W - 8;
    if (sw > SC_W) sw = SC_W;
    const int sx = 7, sy = y0 + 2;
    lap_box(sx - 1, sy - 1, sw + 2, sh + 2, " OFFSET / TIME ", A(LAP_BLUE));
    float t0 = 1e9f, t1 = -1e9f, pmin = 1e9f, pmax = -1e9f;
    for (int i = 0; i < n->xt_n; i++) {
        const node_xt_t *x = &n->xt[(n->xt_head - i + NODE_XT) % NODE_XT];
        if (x->t_s < t0) t0 = x->t_s;
        if (x->t_s > t1) t1 = x->t_s;
        if (x->pwr_db < pmin) pmin = x->pwr_db;
        if (x->pwr_db > pmax) pmax = x->pwr_db;
    }
    if (t1 - t0 < 1.0f) t1 = t0 + 1.0f;
    const float half = (float)RATE_K[s.c_k] * 500.0f;
    for (int r = 0; r < sh; r++) {
        memset(sc_dots[r], 0, (size_t)sw);
        memset(sc_pwr[r], 0, sizeof(float) * (size_t)sw);
    }
    for (int i = 0; i < n->xt_n; i++) {
        const node_xt_t *x = &n->xt[(n->xt_head - i + NODE_XT) % NODE_XT];
        int dx = (int)((x->t_s - t0) / (t1 - t0) * (float)(sw * 2 - 1) + 0.5f);
        float fy = ((float)x->off_hz + half) / (2.0f * half);
        if (fy < 0) fy = 0;
        if (fy > 1) fy = 1;
        int dy = (sh * 4 - 1) - (int)(fy * (float)(sh * 4 - 1) + 0.5f);
        const int cx = dx / 2, cy = dy / 4;
        if (cx < 0 || cx >= sw || cy < 0 || cy >= sh) continue;
        sc_dots[cy][cx] |= BIT[dx & 1][dy & 3];
        const float p = pmax > pmin ? (x->pwr_db - pmin) / (pmax - pmin) : 1.0f;
        if (p + 0.01f > sc_pwr[cy][cx]) sc_pwr[cy][cx] = p + 0.01f;
    }
    for (int r = 0; r < sh; r++)
        for (int cx = 0; cx < sw; cx++) {
            if (sc_dots[r][cx]) {
                const float p = sc_pwr[r][cx];
                lap_put_cell(sx + cx, sy + r, LAP_BRAILLE(sc_dots[r][cx]),
                             A(p > 0.75f ? LAP_RED | LAP_BRIGHT : p > 0.4f ? LAP_YELLOW | LAP_BRIGHT : LAP_CYAN | LAP_BRIGHT));
            } else if (r == sh / 2) lap_put_cell(sx + cx, sy + r, '-', LAP_UI_FAINT);       /* the centre */
        }
    snprintf(t, sizeof(t), "+%dk", RATE_K[s.c_k] / 2);
    lap_put_str(0, sy, t, LAP_UI_FAINT);
    lap_put_str(0, sy + sh / 2, "  0", LAP_UI_FAINT);
    snprintf(t, sizeof(t), "-%dk", RATE_K[s.c_k] / 2);
    lap_put_str(0, sy + sh - 1, t, LAP_UI_FAINT);
    snprintf(t, sizeof(t), " %ss .. %ss ", f1(b, sizeof(b), t0), f1(c, sizeof(c), t1));
    put_clip(sx + sw - (int)strlen(t), sy + sh, (int)strlen(t), t, LAP_UI_DIM);

    /* the latest bursts */
    const int ly = sy + sh + 1, rows = y1 - ly - 1;
    if (rows < 1) return;
    put_clip(0, ly, W, "   t s     offset Hz    dur ms   pwr dB   width", LAP_UI_DIM);
    for (int i = 0; i < rows && i < n->xt_n; i++) {
        const node_xt_t *x = &n->xt[(n->xt_head - i + NODE_XT) % NODE_XT];
        char d[12], p[12], ts[12];
        snprintf(t, sizeof(t), "%8s  %+10ld  %7s  %7s  %6ld", f1(ts, sizeof(ts), x->t_s), (long)x->off_hz, f1(d, sizeof(d), x->dur_ms),
                 f1(p, sizeof(p), x->pwr_db), (long)x->width_hz);
        put_clip(0, ly + 1 + i, W, t, i ? LAP_UI_DIM : A(LAP_YELLOW | LAP_BRIGHT));
    }
}

static void draw_mesh(int y0, int y1)
{
    const int W = lap_cols();
    const nm_t *m = &s.m;
    const node_t *n = s.n;
    const uint32_t now = lap_millis();
    char t[80], u[16], v[16];
    int y = y0, x;
    lap_box(0, y, W, 5, " MESH JOB ", A(LAP_GREEN | LAP_BRIGHT));
    if (n->job_id == NODE_JOB_MESH && m->preset[0]) {
        x = put_kv(2, y + 1, "preset", m->preset, A(LAP_GREEN | LAP_BRIGHT));
        node_fmt_mhz(u, sizeof(u), m->hz);
        put_kv(x, y + 1, "MHz", u, A(LAP_CYAN | LAP_BRIGHT));
        if (m->sf) snprintf(t, sizeof(t), "sf%u  bw %u kHz  cr 4/%u  sync %02X  pre %u", m->sf, m->bw_khz, m->cr, m->sync, m->pre);
        else snprintf(t, sizeof(t), "not a LoRa mesh preset");
        put_clip(2, y + 2, W - 4, t, LAP_UI_TEXT);
    } else {
        snprintf(t, sizeof(t), "not listening: w starts %s", MESH_UP[s.m_preset % MESH_PRESETS]);
        put_clip(2, y + 1, W - 4, t, LAP_UI_DIM);
    }
    snprintf(u, sizeof(u), "%lu", (unsigned long)m->frames);
    x = put_kv(2, y + 3, "frames", u, A(LAP_UI_VALUE));
    snprintf(u, sizeof(u), "%lu", (unsigned long)m->mt);
    x = put_kv(x, y + 3, "MT", u, A(LAP_GREEN | LAP_BRIGHT));
    snprintf(u, sizeof(u), "%lu", (unsigned long)m->mc);
    x = put_kv(x, y + 3, "MC", u, A(LAP_MAGENTA | LAP_BRIGHT));
    snprintf(u, sizeof(u), "%lu", (unsigned long)m->dropped);
    x = put_kv(x, y + 3, "bad", u, A(m->dropped ? LAP_YELLOW | LAP_BRIGHT : LAP_WHITE));
    snprintf(u, sizeof(u), "%lu", (unsigned long)s.m_put);
    if (x + 12 < W) x = put_kv(x, y + 3, "nodes", u, A(LAP_CYAN));
    snprintf(u, sizeof(u), "%lu/%lu", (unsigned long)s.pub_sent, (unsigned long)s.pub_lost);
    if (x + 14 < W) put_kv(x, y + 3, "apps", u, LAP_UI_TEXT);
    y += 5;

    lap_box(0, y, W, 4, " TX GATE ", A(m->armed ? LAP_RED | LAP_BRIGHT : LAP_GREEN));
    if (m->armed) lap_put_str(2, y + 1, " ARMED ", LAP_ATTR(LAP_WHITE | LAP_BRIGHT, LAP_RED));
    else lap_put_str(2, y + 1, m->latched ? " LATCHED " : " SAFE ", LAP_ATTR(LAP_BLACK, m->latched ? LAP_YELLOW | LAP_BRIGHT : LAP_GREEN | LAP_BRIGHT));
    x = 12;
    snprintf(u, sizeof(u), "%d", m->armed ? m->dbm : s.m_dbm);
    x = put_kv(x, y + 1, "dBm", u, A(LAP_YELLOW | LAP_BRIGHT));
    if (m->pa_dc != NM_SIG_UNKNOWN) snprintf(u, sizeof(u), "%s C", f1(v, sizeof(v), m->pa_dc / 10.0f));
    else snprintf(u, sizeof(u), "-");
    x = put_kv(x, y + 1, "PA", u, A(m->pa_dc > 600 ? LAP_RED | LAP_BRIGHT : LAP_YELLOW));
    if (m->armed && x + 10 < W) put_kv(x, y + 1, "by", m->by, LAP_UI_TEXT);
    snprintf(u, sizeof(u), "%lu", (unsigned long)m->sent);
    x = put_kv(2, y + 2, "sent", u, A(LAP_GREEN | LAP_BRIGHT));
    snprintf(u, sizeof(u), "%lu", (unsigned long)m->failed);
    x = put_kv(x, y + 2, "fail", u, A(m->failed ? LAP_RED | LAP_BRIGHT : LAP_WHITE));
    snprintf(u, sizeof(u), "%lu", (unsigned long)(s.m_refused + m->refused));
    x = put_kv(x, y + 2, "refused", u, LAP_UI_TEXT);
    if (!m->armed && m->why[0] && x + 8 < W) put_kv(x, y + 2, "off", m->why, A(LAP_YELLOW));
    else if (x + 8 < W) put_clip(x, y + 2, W - x - 2, "from MESHTASTIC only", LAP_UI_FAINT);
    y += 4;

    const int rows = y1 - y - 2;
    if (rows < 1) return;
    snprintf(t, sizeof(t), " HEARD %d ", m->nheard);
    lap_box(0, y, W, rows + 2, t, A(LAP_BLUE | LAP_BRIGHT));
    if (!m->nheard) {
        put_clip(2, y + 1, W - 4, n->job_id == NODE_JOB_MESH ? "nothing heard yet" : "start a mesh job to listen", LAP_UI_FAINT);
        return;
    }
    for (int i = 0; i < rows && i < m->nheard; i++) {
        const nm_heard_t *h = &m->heard[i];
        const int yy = y + 1 + i;
        const bool mc = h->net == NM_NET_MESHCORE;
        lap_put_str(2, yy, mc ? "MC" : "MT", A(mc ? LAP_MAGENTA | LAP_BRIGHT : LAP_GREEN | LAP_BRIGHT));
        if (mc) snprintf(u, sizeof(u), "%08lx", (unsigned long)(h->id >> 32));
        else snprintf(u, sizeof(u), "!%08lx", (unsigned long)h->id);
        lap_put_str(5, yy, u, A(LAP_CYAN));
        char a[12], b[12], hop[8];
        if (h->hops != NM_HOPS_UNKNOWN) snprintf(hop, sizeof(hop), "%u", h->hops);
        else snprintf(hop, sizeof(hop), "?");
        const int c = snprintf(t, sizeof(t), "h%s %sdBm %sdB", hop, f1(a, sizeof(a), h->rssi_t / 10.0f), f1(b, sizeof(b), h->snr_t / 10.0f));
        if (W >= 70) snprintf(t + c, sizeof(t) - (size_t)c, " x%lu %lus", (unsigned long)h->count, (unsigned long)((now - h->at) / 1000u));
        else snprintf(t + c, sizeof(t) - (size_t)c, " %lus", (unsigned long)((now - h->at) / 1000u));
        const int tw = (int)strlen(t), sx = W - 2 - tw;
        if (sx > 16) put_clip(15, yy, sx - 16, h->name[0] ? h->name : "-", h->name[0] ? LAP_UI_TEXT : LAP_UI_FAINT);
        put_clip(sx > 15 ? sx : 15, yy, W - 2 - (sx > 15 ? sx : 15), t, LAP_UI_DIM);
    }
}

/* ---- MIRROR ------------------------------------------------------------------------------------- */

static bool px(const node_t *n, int x, int y) { return (n->fb[y >> 3][x] >> (y & 7)) & 1; }

/* The OLED in braille, 2 x 4 pixels a cell. 64 cells wide when the screen
   has them; in portrait the left and right halves stack, still every pixel;
   1:2 only when neither fits. */
static void draw_oled(int x0, int y0, int px0, int cw, int ch, int sc)
{
    const node_t *n = s.n;
    for (int cy = 0; cy < ch; cy++)
        for (int cx = 0; cx < cw; cx++) {
            uint8_t d = 0;
            for (int k = 0; k < 2; k++)
                for (int r = 0; r < 4; r++) {
                    const int bx = px0 + (cx * 2 + k) * sc, by = (cy * 4 + r) * sc;
                    bool on = false;
                    for (int i = 0; i < sc && !on; i++)
                        for (int j = 0; j < sc && !on; j++) on = bx + i < 128 && by + j < 64 && px(n, bx + i, by + j);
                    if (on) d |= BIT[k][r];
                }
            lap_put_cell(x0 + cx, y0 + cy, d ? LAP_BRAILLE(d) : ' ', A(LAP_CYAN | LAP_BRIGHT));
        }
}

static void draw_mirror(int y0, int y1)
{
    const int W = lap_cols();
    const node_t *n = s.n;
    const bool have = n->fb_serial || n->fb_rows;
    char t[64];
    int y = y0, tx = 1;
    if (W >= 66 && y1 - y0 >= 18) {                 /* whole */
        const int x0 = W >= 96 ? 0 : (W - 66) / 2;
        lap_box(x0, y, 66, 18, " OLED 128x64 ", A(LAP_WHITE | LAP_BRIGHT));
        if (have) draw_oled(x0 + 1, y + 1, 0, 64, 16, 1);
        if (W >= 96) tx = 68;                       /* the notes beside it */
        else y += 18;
    } else if (W >= 34 && y1 - y0 >= 38) {          /* two halves, every pixel */
        const int x0 = (W - 34) / 2;
        lap_box(x0, y, 34, 18, " OLED LEFT 0-63 ", A(LAP_WHITE | LAP_BRIGHT));
        if (have) draw_oled(x0 + 1, y + 1, 0, 32, 16, 1);
        lap_box(x0, y + 18, 34, 18, " OLED RIGHT 64-127 ", A(LAP_WHITE | LAP_BRIGHT));
        if (have) draw_oled(x0 + 1, y + 19, 64, 32, 16, 1);
        y += 36;
    } else {                                        /* small: 1:2 */
        const int x0 = (W - 34) / 2 > 0 ? (W - 34) / 2 : 0;
        lap_box(x0, y, 34, 10, " OLED 1:2 ", A(LAP_WHITE | LAP_BRIGHT));
        if (have) draw_oled(x0 + 1, y + 1, 0, 32, 8, 2);
        y += 10;
    }
    if (!have) put_clip(2, y0 + 3, W - 4, "s takes a shot of the node's OLED", LAP_UI_DIM);
    int rows = 0;
    for (int i = 0; i < 16; i++) rows += (n->fb_rows >> i) & 1;
    if (rows == 16) snprintf(t, sizeof(t), "shot %lu, all 16 rows", (unsigned long)n->fb_serial);
    else if (rows) snprintf(t, sizeof(t), "shot arriving: %d of 16 rows", rows);
    else snprintf(t, sizeof(t), "%s", n->fb_serial ? "asked for a new shot" : "no shot yet");
    if (tx > 1) y += 1;
    put_clip(tx, y, W - tx, t, rows == 16 ? A(LAP_GREEN | LAP_BRIGHT) : LAP_UI_DIM);
    put_clip(tx, y + 1, W - tx, "refreshes only when s is pressed", LAP_UI_FAINT);
}

/* ---- the frame ---------------------------------------------------------------------------------- */

static const uint8_t ALERT_HUE[NODE_WA_CLASSES] = {
    LAP_YELLOW | LAP_BRIGHT, LAP_MAGENTA | LAP_BRIGHT, LAP_RED | LAP_BRIGHT, LAP_CYAN | LAP_BRIGHT
};

static void live_art(int y, int h)
{
    static const char *const art[][9] = {
        { "      .        ", "    (   )      ", "  (   |   )    ", "     /|\\       ", "    / | \\      ",
          "   /--+--\\     ", "  /   |   \\    ", " '----+----'   ", "     ===       " },
        { "           /   ", "   .------'-.  ", "   |.------.|  ", "   ||  >_  ||  ", "   |'------'|  ",
          "   | o o  * |  ", "   |::::::::|  ", "   '--------'  ", "     ======    " },
        { "     _____     ", "   .'     '.   ", "  / .-^- .  \\  ", " | / /    \\  | ",
          " |  [0|0|0]  | ", " |  ._____.  | ", "  \\         /  ", "   '.___.'     ", "    || ||      " },
        { "        /|     ", "   /\\  / |     ", "  /  \\/  |     ", "  |  /\\  |     ", "  | /  \\ |     ",
          "  |/    \\|     ", "        /\\     ", "       /  \\    ", "    --'----'-- " },
    };
    const int view = s.view - V_WA;
    const int top = y + (h - 9) / 2;
    const uint8_t hue = ART_HUE[s.view];
    lap_box(1, top - 1, 17, 11, NULL, A(hue));
    for (int i = 0; i < 9; i++) {
        const uint8_t ink = i == 3 || i == 5 ? LAP_WHITE | LAP_BRIGHT : hue;
        lap_hline(2, top + i, 15, '.', LAP_ATTR(LAP_CYAN, LAP_BLUE));
        for (int j = 0; art[view][i][j] && j < 15; j++) {
            const char ch = art[view][i][j];
            if (ch != ' ') lap_put_cell(2 + j, top + i, ch, LAP_ATTR(ink, LAP_BLUE));
        }
    }
}

static void count_bar(int x, int y, int w, const char *label, uint32_t count, uint32_t max, uint8_t hue)
{
    char value[16];
    snprintf(value, sizeof(value), "%lu", (unsigned long)count);
    const int nx = x + w - (int)strlen(value);
    put_clip(x, y, 8, label, A(hue));
    lap_ui_meter(x + 9, y, nx - x - 11, max ? (float)count / (float)max : 0, hue);
    lap_put_str(nx, y, value, LAP_UI_TEXT);
}

/* Shared braille strips draw rates; the line view joins measured bins and
   gives exact readings a point. A zero-only window stays on the baseline. */
static void live_plot(int x, int y, int w, int h, const char *title, const float *v,
                      int count, uint8_t hue, bool braille, bool minutes)
{
    if (w < 16 || h < 4) return;
    float peak = 0;
    for (int i = 0; i < count; i++) if (v[i] > peak) peak = v[i];
    char scale[16];
    snprintf(scale, sizeof(scale), "%lu", peak >= 4294967296.0f ? (unsigned long)UINT32_MAX : (unsigned long)peak);
    const int scale_x = x + w - (int)strlen(scale);
    put_clip(x, y, scale_x - x - 1, title, A(hue));
    lap_put_str(scale_x, y, scale, LAP_UI_TEXT);
    const int top = y + 1, base = y + h - 2;
    const int span = w - 1;
    const int inner_h = base - top;
    if (braille && peak > 0) {
        float samples[256];
        const int dots = w * 2 < 256 ? w * 2 : 256;
        for (int i = 0; i < dots; i++) samples[i] = v[i * count / dots];
        lap_ui_history(x, top, w, base - top, samples, dots, 0, peak, hue);
        for (int bin = 0; bin < count; bin++) {
            if (v[bin] > 0) continue;
            const int tick = x + w * bin / count;
            for (int row = top; row < base; row += 2)
                lap_put_cell(tick, row, '.', A(LAP_BLUE | LAP_BRIGHT));
        }
    } else {
        for (int row = 1; row < 4; row++)
            if (inner_h >= 8) lap_hline(x, top + inner_h * row / 4, w, '.', A(LAP_BLUE));
        for (int i = 0; i < count; i++) {
            const int tick = count > 1 ? x + span * i / (count - 1) : x + span;
            for (int row = top; row < base; row += 2)
                lap_put_cell(tick, row, '.', A(LAP_BLUE | LAP_BRIGHT));
        }
    }
    lap_hline(x, base, w, '-', LAP_UI_FAINT);
    if (!braille && count > 0) {
        int px = x, py = base;
        for (int i = 0; i < count; i++) {
            const int tx = count > 1 ? x + span * i / (count - 1) : x + span;
            const int ty = base - (peak ? (int)(v[i] * (float)inner_h / peak + 0.5f) : 0);
            if (i > 0 && peak > 0) {
                lap_hline(px + 1, py, tx - px - 1, '-', A(hue));
                const int a = py < ty ? py : ty, b = py > ty ? py : ty;
                for (int row = a; row <= b; row++) lap_put_cell(tx, row, '|', A(hue));
            }
            if (peak || !minutes) lap_put_cell(tx, ty, 'o', A(hue));
            px = tx;
            py = ty;
        }
    }
    lap_put_str(x, base + 1, minutes ? "-9 MIN" : "OLDER", LAP_UI_DIM);
    lap_put_str(x + w - (minutes ? 3 : 6), base + 1, minutes ? "NOW" : "LATEST", LAP_UI_DIM);
}

static void live_summary(int y, int h, int cols, uint32_t now)
{
    const node_t *n = s.n;
    const bool stack = h >= 24 && cols >= 43 && cols < 70;
    const int panel = 11;
    int x = 2;
    if (h >= panel && cols >= 43) { live_art(y, stack ? panel : h); x = 20; }
    const int w = cols - x - 2;
    const int graph_x = stack ? 2 : x;
    const int graph_w = cols - graph_x - 2;
    float values[NODE_METER_DELTAS] = {0};
    switch (s.view) {
    case V_WA: {
        static const char *const label[] = { "FLOCK", "POLICE", "TRACKERS", "OTHER" };
        uint32_t high = 0;
        for (int i = 0; i < NODE_WA_CLASSES; i++) if (n->alert_classes[i] > high) high = n->alert_classes[i];
        for (int i = 0; i < NODE_WA_CLASSES && h >= 7; i++)
            count_bar(x, y + (stack ? 2 + 2 * i : i), w, label[i], n->alert_classes[i], high, ALERT_HUE[i]);
        node_history_read(&n->alert_history, now, values);
        const int start = stack ? panel + 1 : 5;
        live_plot(graph_x, y + start, graph_w, h - start, "HEARD / MIN",
                  values, NODE_MINUTES, LAP_YELLOW | LAP_BRIGHT, false, true);
        break;
    }
    case V_PAGERS: {
        const int start = stack ? panel + 1 : 0;
        node_history_read(&n->page_history, now, values);
        live_plot(graph_x, y + start, graph_w, h - start - (stack ? 0 : 3), "PAGES / MIN",
                  values, NODE_MINUTES, LAP_CYAN | LAP_BRIGHT, true, true);
        static const char *const rate[] = { "512", "1200", "2400" };
        const uint8_t color[] = { LAP_GREEN | LAP_BRIGHT, LAP_CYAN | LAP_BRIGHT, LAP_MAGENTA | LAP_BRIGHT };
        char label[24];
        if (stack) lap_put_str(x, y + 1, "RATE (bps) / PAGES", LAP_UI_DIM);
        for (int i = 0; i < 3; i++) {
            snprintf(label, sizeof(label), "%s  %lu", rate[i], (unsigned long)n->page_rates[i]);
            if (stack) put_clip(x, y + 3 + 2 * i, w, label, LAP_ATTR(LAP_BLACK, color[i]));
            else put_clip(x + i * w / 3, y + h - 1, w / 3 - 1, label, LAP_ATTR(LAP_BLACK, color[i]));
        }
        break;
    }
    case V_METERS: {
        const node_meter_t *meter = NULL;
        for (int i = 0; i < n->meters_n && !meter; i++)
            if (n->meters[i].ndelta) meter = &n->meters[i];
        char title[44];
        if (meter) {
            snprintf(title, sizeof(title), "DELTA / %s %s", meter->type, meter->id);
            for (int i = 0; i < meter->ndelta; i++) values[i] = (float)meter->delta[i];
        } else snprintf(title, sizeof(title), "CONSUMPTION DELTA");
        if (stack) {
            char detail[32];
            snprintf(detail, sizeof(detail), "%d METERS HEARD", n->meters_n);
            lap_put_str(x, y + 2, detail, A(LAP_CYAN | LAP_BRIGHT));
            if (meter) {
                snprintf(detail, sizeof(detail), "%u INTERVALS", meter->ndelta);
                lap_put_str(x, y + 4, detail, LAP_UI_TEXT);
                snprintf(detail, sizeof(detail), "LATEST DELTA %lu", (unsigned long)meter->delta[meter->ndelta - 1]);
                lap_put_str(x, y + 6, detail, A(LAP_GREEN | LAP_BRIGHT));
            }
        }
        const int start = stack ? panel + 1 : 0;
        live_plot(graph_x, y + start, graph_w, h - start, title,
                  values, meter ? meter->ndelta : 0, LAP_GREEN | LAP_BRIGHT, false, false);
        if (!meter) put_clip(graph_x, y + (h + start) / 2, graph_w, "Needs two valid readings", LAP_UI_DIM);
        break;
    }
    case V_SUB: {
        const int strip = stack ? panel : h >= 17 ? h / 3 : 5;
        node_history_read(&n->decode_history, now, values);
        live_plot(x, y, w, strip, "DECODER HITS / MIN", values, NODE_MINUTES, LAP_MAGENTA | LAP_BRIGHT, true, true);
        node_history_read(&n->activity_433, now, values);
        live_plot(graph_x, y + strip + 1, graph_w, h - strip - 1, "433.92 MHz / BURSTS PER MIN",
                  values, NODE_MINUTES, LAP_CYAN | LAP_BRIGHT, false, true);
        break;
    }
    }
}

static void draw_live(int y0, int y1)
{
    const node_t *n = s.n;
    const int width = lap_cols();
    const bool running = live_running();
    const char *caption = "";
    const char *empty = "";
    int count = 0;
    char status[80];
    switch (s.view) {
    case V_WA:
        caption = "WARDRIVE / CATEGORY ALERTS";
        count = n->alerts_n;
        empty = running ? "Waiting for a qualifying alert." : "Use START to enable category watch.";
        snprintf(status, sizeof(status), "%s", running ? "WATCH ON / RADIO JOB INDEPENDENT" :
                 n->wd_on ? "SCANNER ON / WATCH MODE UNREPORTED" : "WATCH OFF");
        break;
    case V_PAGERS:
        caption = "POCSAG / US PRIORITY CHANNELS";
        count = n->pages_n;
        empty = running ? "Waiting for a pager decode." : "Use START to listen for pages.";
        snprintf(status, sizeof(status), "%s", running ? "LISTENING" : "IDLE");
        break;
    case V_METERS:
        caption = "ERT / SCM, SCM+, IDM";
        count = n->meters_n;
        empty = running ? "Waiting for a meter read." : "Use START for 912.600 MHz.";
        snprintf(status, sizeof(status), "%s / NATIVE UNITS", running ? "LISTENING" : "IDLE");
        break;
    case V_SUB: {
        caption = "SUB-GHZ / DECODED CAPTURES";
        count = n->captures_n;
        empty = running ? "Waiting for a keyed burst." : "Use CAPTURE to start the node census.";
        char mhz[16];
        node_fmt_mhz(mhz, sizeof(mhz), n->census_hz ? n->census_hz : s.c_hz);
        if (n->replay.sending || n->replay.result[0])
            snprintf(status, sizeof(status), "REPLAY %s %lu/%lu / %s", n->replay.result,
                     (unsigned long)n->replay.done, (unsigned long)n->replay.total, n->replay.armed ? "ARMED" : "TX OFF");
        else
            snprintf(status, sizeof(status), "%s MHz / %s / %d SAVED", mhz,
                     n->replay.hot ? "PA HOT" : n->replay.armed ? "TX ARMED" : n->replay.known ? "TX OFF" : "TX ?", n->files_n);
        break;
    }
    default: return;
    }

    put_clip(1, y0, width - 2, caption, LAP_ATTR(LAP_BLACK, ART_HUE[s.view]));
    put_clip(1, y0 + 1, width - 2, status, A(running ? LAP_GREEN | LAP_BRIGHT : LAP_UI_VALUE));
    const int available = y1 - y0 + 1;
    const bool wide = width >= 82;
    const int list_x = wide ? width / 2 + 1 : 1;
    const int list_w = width - list_x - 1;
    int row_height = 4;
    if (s.view == V_PAGERS && list_w > 1) {
        int longest = 0;
        for (int i = 0; i < count; i++) {
            const int len = (int)strlen(n->pages[i].text);
            if (len > longest) longest = len;
        }
        const int lines = (longest + list_w - 2) / (list_w - 1);
        if (lines > 1) row_height += lines - 1;
    }
    s.live_row_height = row_height;
    int list_slots = (available - 16) / row_height;
    if (list_slots > count) list_slots = count;
    if (list_slots < 1) list_slots = 1;
    const int first = wide ? y0 + 3 : y1 + 1 - list_slots * row_height;
    const uint32_t now = lap_millis();
    if (wide) {
        live_summary(y0 + 3, available - 4, list_x - 1, now);
        for (int y = first; y <= y1; y++) lap_put_cell(list_x - 1, y, '|', LAP_UI_FAINT);
    } else if (first - y0 >= 12) live_summary(y0 + 3, first - y0 - 5, width, now);
    lap_hline(list_x, first - 1, list_w, '-', LAP_UI_FAINT);
    const int visible = (y1 - first + 1) / row_height;
    s.list_rows = visible;
    s.live_max = count > visible && visible > 0 ? (count - visible) * row_height : 0;
    lap_scroll_follow(&s.live_drag, &s.live_top, s.live_max, first, y1);
    if (s.live_top > s.live_max) s.live_top = s.live_max;
    const int offset = s.live_top / row_height;
    if (!count) {
        put_clip(list_x, first, list_w, empty, LAP_UI_TEXT);
        return;
    }
    if (s.live_max && width > 30) {
        char range[36];
        snprintf(range, sizeof(range), "%d-%d/%d", offset + 1, offset + visible, count);
        lap_put_str(width - (int)strlen(range) - 1, first - 1, range, LAP_ATTR(LAP_BLACK, LAP_CYAN));
    }
    lap_time_t clock = {0};
    lap_time(&clock);
    const int local_s = clock.synced ? clock.hour * 3600 + clock.minute * 60 + clock.second : -1;
    for (int i = offset, y = first; i < count && y + 2 < y1; i++, y += row_height) {
        char title[64], detail[112], tail[128];
        uint8_t color = ART_HUE[s.view];
        switch (s.view) {
        case V_WA: {
            const node_alert_t *r = &n->alerts[i];
            char addr[20];
            fmt_addr(addr, sizeof(addr), r->addr, false);
            color = ALERT_HUE[r->category];
            snprintf(title, sizeof(title), "%s  %d dBm  x%lu%s", node_alert_name(r->category), r->best,
                     (unsigned long)r->count, r->hint ? "  UNVERIFIED" : "");
            snprintf(detail, sizeof(detail), "%s %s  %s", r->wifi ? "Wi-Fi" : "BLE", addr, r->signature);
            char first_time[20], last_time[20];
            node_fmt_heard(first_time, sizeof(first_time), local_s, now, r->first_at);
            node_fmt_heard(last_time, sizeof(last_time), local_s, now, r->last_at);
            snprintf(tail, sizeof(tail), "FIRST %s  LAST %s", first_time, last_time);
            break;
        }
        case V_PAGERS: {
            const node_page_t *r = &n->pages[i];
            snprintf(title, sizeof(title), "Capcode %lu  /  %u bps", (unsigned long)r->capcode, r->rate);
            if (r->has_meta) {
                char freq[16];
                node_fmt_mhz(freq, sizeof(freq), r->hz);
                snprintf(detail, sizeof(detail), "F%u / %s MHz / %lu ch", r->function, freq, (unsigned long)r->len);
            } else snprintf(detail, sizeof(detail), "Func --  /  %lu characters", (unsigned long)r->len);
            char at[20];
            if (r->utc_date) {
                const unsigned sec = (unsigned)r->utc_s;
                snprintf(at, sizeof(at), "%02u:%02u:%02u UTC", sec / 3600, sec / 60 % 60, sec % 60);
            } else node_fmt_heard(at, sizeof(at), local_s, now, r->at_ms);
            const char *kind = r->kind == 'A' ? "ALPHA" : r->kind == 'N' ? "NUMERIC" :
                               r->kind == 'T' ? "TONE" : r->kind == '?' ? "UNCERTAIN" : "";
            snprintf(tail, sizeof(tail), "RECEIVED %s  %s", at, kind);
            put_clip(list_x, y, list_w, title, LAP_ATTR(LAP_BLACK, color));
            put_clip(list_x + 1, y + 1, list_w - 1, detail, LAP_UI_DIM);
            put_clip(list_x + 1, y + 2, list_w - 1, tail, A(LAP_CYAN | LAP_BRIGHT));
            const char *msg = r->kind == 'T' ? "(tone)" : r->text;
            if (!*msg) msg = r->kind ? "(empty)" : "Text unavailable";
            for (int line = y + 3; *msg && line <= y1; line++) {
                for (int x = list_x + 1; x < list_x + list_w && *msg; x++, msg++) {
                    const unsigned char ch = (unsigned char)*msg;
                    lap_put_cell(x, line, ch >= 32 && ch < 127 ? ch : ' ', LAP_UI_TEXT);
                }
            }
            continue;
        }
        case V_METERS: {
            const node_meter_t *r = &n->meters[i];
            snprintf(title, sizeof(title), "%s  /  ID %s", r->type, r->id);
            snprintf(detail, sizeof(detail), "Consumption %s", r->consumption);
            char at[20];
            node_fmt_heard(at, sizeof(at), local_s, now, r->at_ms);
            snprintf(tail, sizeof(tail), "Use/h %s  /  %s", r->per_hour, at);
            if (r->ndelta && list_w >= 39) {
                float values[NODE_METER_DELTAS], peak = 4;
                for (int j = 0; j < r->ndelta; j++) {
                    values[j] = 1.0f + (float)r->delta[j];
                    if (values[j] > peak) peak = values[j];
                }
                lap_put_str(width - 20, y + 1, "DELTA", LAP_UI_DIM);
                lap_ui_history(width - 8, y + 1, 6, 1, values, r->ndelta, 0, peak, color);
            }
            break;
        }
        default: {
            const node_capture_t *r = &n->captures[i];
            char mhz[16];
            node_fmt_mhz(mhz, sizeof(mhz), r->hz);
            snprintf(title, sizeof(title), "%s  /  #%lu  /  %s MHz", r->protocol, (unsigned long)r->id, mhz);
            snprintf(detail, sizeof(detail), "%s  %lu Bd  dev %lu Hz  %lu edges", r->mod,
                     (unsigned long)r->baud, (unsigned long)r->deviation, (unsigned long)r->edges);
            snprintf(tail, sizeof(tail), "%s", r->value);
            break;
        }
        }
        put_clip(list_x, y, list_w, title, LAP_ATTR(LAP_BLACK, color));
        put_clip(list_x + 1, y + 1, list_w - 1, detail, LAP_UI_TEXT);
        put_clip(list_x + 1, y + 2, list_w - 1, tail, A(LAP_CYAN | LAP_BRIGHT));
    }
}

static void draw(void)
{
    lap_clear(LAP_UI_DIM);
    if (!s.ready || !s.n) return;
    pump();
    dialogs();
    pads();
    if (!s.ready || !s.n) return;
    const int H = lap_rows();
    s.kh = lap_ui_keys_rows(linked() ? s.view >= V_WA ? 2 : 6 : 5);
    s.ky = H - s.kh;
    const int y0 = 4, y1 = s.ky - 1;
    draw_header(linked() ? s.view : V_COUNT);
    if (!linked()) draw_find(y0, y1);
    else switch (s.view) {
        case V_LINK: draw_link(y0, y1); break;
        case V_WATCH: draw_watch(y0, y1); break;
        case V_SURVEY: draw_survey(y0, y1); break;
        case V_WARD: draw_ward(y0, y1); break;
        case V_CENSUS: draw_census(y0, y1); break;
        case V_MESH: draw_mesh(y0, y1); break;
        case V_WA: case V_PAGERS: case V_METERS: case V_SUB: draw_live(y0, y1); break;
        default: draw_mirror(y0, y1); break;
        }
    draw_status();
    draw_keys();
}

static bool key(lap_key_t k, char ch)
{
    if (!s.ready) return false;
    if (k == LAP_KEY_CHAR && ch == 'o') { open_options(); return true; }
    if (!linked()) {
        if (k == LAP_KEY_UP) { if (s.dsel > 0) s.dsel--; return true; }
        if (k == LAP_KEY_DOWN) { if (s.dsel + 1 < s.ndev) s.dsel++; return true; }
        if (k == LAP_KEY_ENTER || (k == LAP_KEY_CHAR && ch == 'c')) {
            if (s.ndev && s.link == L_SCAN) connect_to(s.dev[s.dsel].addr, s.dev[s.dsel].type, s.dev[s.dsel].name);
            return true;
        }
        if (k != LAP_KEY_CHAR) return false;
        switch (ch) {
        case 's': scan_stop(); s.ndev = s.dsel = 0; scan_start(); say(false, "scanning again"); return true;
        case 'r': if (s.have_peer && s.link == L_SCAN) connect_to(s.peer, s.peer_type, s.peer_name); return true;
        case 'a': s.auto_rc = !s.auto_rc; if (!s.auto_rc) s.reconnect_at = 0; return true;
        default: return false;
        }
    }
    if (k == LAP_KEY_TAB) { set_view((s.view + 1) % V_COUNT); return true; }
    if (s.view == V_SURVEY && (k == LAP_KEY_LEFT || (k == LAP_KEY_CHAR && ch == ','))) { if (s.cursor > 0) s.cursor--; return true; }
    if (s.view == V_SURVEY && (k == LAP_KEY_RIGHT || (k == LAP_KEY_CHAR && ch == '.'))) { if (s.cursor < NODE_SV_COLS - 1) s.cursor++; return true; }
    if (k == LAP_KEY_LEFT) { set_view((s.view + V_COUNT - 1) % V_COUNT); return true; }
    if (k == LAP_KEY_RIGHT) { set_view((s.view + 1) % V_COUNT); return true; }
    if (s.view >= V_WA && (k == LAP_KEY_UP || k == LAP_KEY_DOWN || k == LAP_KEY_PGUP || k == LAP_KEY_PGDN)) {
        const int row = s.live_row_height > 0 ? s.live_row_height : 4;
        const int delta = k == LAP_KEY_PGUP || k == LAP_KEY_PGDN ? s.list_rows * row : row;
        s.live_top += k == LAP_KEY_UP || k == LAP_KEY_PGUP ? -delta : delta;
        if (s.live_top < 0) s.live_top = 0;
        if (s.live_top > s.live_max) s.live_top = s.live_max;
        return true;
    }
    if (k != LAP_KEY_CHAR) return false;
    if (ch >= '1' && ch <= '9') { set_view(ch - '1'); return true; }
    if (ch == '0') { set_view(V_METERS); return true; }
    if (ch == 'g') { set_view(V_SUB); return true; }
    switch (ch) {
    case 'v': choose_view(); return true;
    case 'x': send_cmd(s.view == V_WA ? "wd off" : "stop"); return true;
    case 'd': unlink_now(); return true;
    case 'p': send_cmd("ping"); return true;
    case 't': send_cmd("stat"); return true;
    default: break;
    }
    switch (s.view) {
    case V_WA:
        if (ch == 'w') { send_cmd("wd watch"); return true; }
        break;
    case V_PAGERS:
        if (ch == 'w') { send_cmd("pagers"); return true; }
        break;
    case V_METERS:
        if (ch == 'w') { send_cmd("meters"); return true; }
        break;
    case V_SUB:
        if (ch == 'w') {
            char mhz[16];
            node_fmt_mhz(mhz, sizeof(mhz), s.c_hz);
            if (send_cmd("census %s ksps=%d thr=%d", mhz, RATE_K[s.c_k], s.c_thr))
                node_census_clear(s.n, s.c_hz);
            return true;
        }
        break;
    case V_LINK:
        if (ch == 'n') { open_note(); return true; }
        break;
    case V_WATCH:
        if (ch == 'f') { open_channels(); return true; }
        if (ch == 'w') { start_watch(); return true; }
        break;
    case V_SURVEY:
        if (ch == 'f') { lap_numpad_open("SURVEY FROM", "MHz", (double)(s.s_lo / 1000u) / 1000.0, sv_lo_typed); return true; }
        if (ch == 'w') { start_survey(); return true; }
        if (ch == 'h') { node_survey_clear(s.n, true); return true; }
        break;
    case V_WARD:
        if (ch == 'w') { send_cmd("wd %s", s.n->wd_on ? "off" : "on"); return true; }
        if (ch == 'a') { s.trk_alert = !s.trk_alert; return true; }
        if (ch == 'h') { node_wardrive_clear(s.n); return true; }
        break;
    case V_CENSUS:
        if (ch == 'f') { lap_numpad_open("CENSUS", "MHz", (double)(s.c_hz / 1000u) / 1000.0, census_typed); return true; }
        if (ch == 'w') { start_census(); return true; }
        if (ch == 'h') { node_census_clear(s.n, s.n->census_hz); return true; }
        break;
    case V_MESH:
        if (ch == 'f') { s.m_preset = (s.m_preset + 1) % MESH_PRESETS; return true; }
        if (ch == 'w') { mesh_start(); return true; }
        if (ch == 'a') { mesh_arm(!s.m.armed); return true; }
        if (ch == 'h') { nm_clear(&s.m); return true; }
        break;
    default:
        if (ch == 's') { take_shot(); return true; }
        if (ch == 'n') { send_cmd("screen next"); return true; }
        break;
    }
    return false;
}

static bool touch(int col, int row)
{
    if (!s.ready) return false;
    const int k = lap_ui_key_hit(col, row);
    if (k >= 0) {
        const char c = s.keys[k].key;
        if (!linked() && c == 'c') return key(LAP_KEY_ENTER, 0);
        return key(LAP_KEY_CHAR, c);
    }
    if (row >= s.ky) return true;
    if (linked() && row == s.tabs_y) {
        for (int i = 0; i < V_WA; i++)
            if (col >= s.tabs_x[i] && col < s.tabs_x[i + 1]) { set_view(i); return true; }
    }
    if (!linked() && s.list_rows && row >= s.list_y && row < s.list_y + s.list_rows * 3) {
        const int i = (row - s.list_y) / 3;
        if (i == s.dsel) return key(LAP_KEY_ENTER, 0);             /* a second tap connects */
        s.dsel = i;
        return true;
    }
    if (linked() && s.view == V_SURVEY && row >= 5 && col >= 5) {
        const int sw = lap_cols() - 6;
        int c = ((col - 5) * 2 + 1) * NODE_SV_COLS / (2 * sw);
        s.cursor = c < 0 ? 0 : c >= NODE_SV_COLS ? NODE_SV_COLS - 1 : c;
        return true;
    }
    return false;
}

static void enter(void)
{
    if (s.ready) {                     /* back from the background: everything is still here */
        if (s.link == L_SCAN) scan_start();
        return;
    }
    memset(&s, 0, sizeof(s));
    s.n = malloc(sizeof(node_t));
    if (!s.n) return;
    node_init(s.n);
    s.ready = true;
    s.dlg = -1;
    s.scan = -1;
    s.auto_rc = true;
    s.keep_bg = true;
    s.trk_alert = true;
    s.trk_chirp = false;
    s.w_thr = 8;
    s.w_bw = 1;
    s.s_lo = 450000000u;
    s.s_hi = 470000000u;
    s.s_k = 2;
    s.c_hz = 433920000u;
    s.c_k = 2;
    s.c_thr = 10;
    s.cursor = NODE_SV_COLS / 2;
    nm_init(&s.m);
    s.m_dbm = -9;
    s.ipc_on = lap_ipc_subscribe(NM_IPC_TX_TOPIC) == 0;
    link_reset();
    lap_caps_t caps;
    memset(&caps, 0, sizeof(caps));
    lap_caps(&caps, sizeof(caps));
    s.fitted = (caps.hardware & LAP_HW_BLE) != 0;
    if (caps.hardware & LAP_HW_GPS) s.gps_lease = lap_gps_acquire(0);
    lap_event_subscribe(LAP_EV_TEXT | LAP_EV_DETECT);   /* so the board keeps the timeline for readers */
    scan_start();
    say(false, s.fitted ? "looking for LS-NODE adverts" : "Bluetooth not fitted");
}

static void leave(void)
{
    if (s.dlg >= 0) lap_dialog_cancel(s.dlg);
    s.dlg = -1;
    if (s.m.armed) mesh_arm(false);
    if (s.n && s.n->replay.armed) send_cmd("sub disarm");
    if (lap_service_running()) { scan_stop(); return; }    /* the link stays; the list waits */
    teardown();
}

LAP_APP(.id = "tbeam_node", .name = "NODE", .sub = "T-Beam LR2021 node", .version = "1.3",
        .author = "LakeShark", .icon = LAP_ICON_TOWER, .color = LAP_CYAN,
        .flags = LAP_CAP_RADIO_RX | LAP_CAP_SERVICE,
        .icon_art = { "   .--.   ", "  ( () )) ", "  _|__|_  ", " |.::::.| ", " |______| ", "  NODE    " },
        .enter = enter, .leave = leave, .draw = draw, .key = key, .touch = touch);
