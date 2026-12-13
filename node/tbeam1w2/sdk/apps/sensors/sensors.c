/* SPDX-License-Identifier: GPL-3.0-only
 * SENSORS: tyre pressure sensors (315 / 433.92), weather sensors (433.92,
 * 915), Itron ERT meters (912.6) and plain 433.92 remotes (EV1527 / PT2262),
 * with LakeShark's LR433 decoders (rtl_433's, components/apps/tui/
 * experiments/lr433_dec.c, ported as s4_dec.c) fed by the LR2021's OOK and
 * FSK packet engines run as samplers (the P4's sessions from
 * ls_lora_lr20xx.c, on napp_lr_* in s4_lr.c). Receive only.
 *
 * Plans: ALL, TPMS and WX walk their sessions, 10 s each; REMOTES stays on
 * 433.920 OOK, METERS on 912.600 OOK. The P4's two I/Q packet sessions are
 * left out: SD apps have no I/Q stream. Console: sensors start [plan] |
 * use <plan> | stop | stat | sess | plan | offset <kHz>. Screens: s4ui.c. */
#include "napp.h"
#include "s4_lr.h"
#include "s4_view.h"
#include <strings.h>

/* exp_lr433.c PLAN, in its original order, with the packet-I/Q rows omitted. */
typedef struct {
    const char *tag, *what;
    uint32_t hz;
    unsigned plans;
    lr433_in_t kind;
    s4_sampler_t sampler;
} session_t;
#define PICK(plan) (1u << (plan))
static const session_t sessions[S4_SESSIONS] = {
    {"315o", "Schrader, GM, Subaru TPMS", 315000000, PICK(S4_TPMS), LR433_IN_OOK,
     {40000,200000,0,0x000e,4,7,4,252}},
    {"315f", "Ford, Toyota, Hyundai/Kia TPMS", 315000000, PICK(S4_TPMS), LR433_IN_FSK,
     {76800,250000,38000,0x0f0f,16,0x0f0f,16,128}},
    {"315p", "Toyota/Lexus PMV-107J TPMS", 315000000, PICK(S4_TPMS), LR433_IN_FSK,
     {40000,166667,25000,0xfff0,16,0xffffff0,28,72}},
    {"433o", "Acurite, LaCrosse, Ambient F007, EV1527", 433920000, PICK(S4_WX)|PICK(S4_REMOTES), LR433_IN_OOK,
     {16000,250000,0,0x000e,4,7,4,252}},
    {"433f", "Citroen/VDO, Ford, Toyota TPMS", 433920000, PICK(S4_TPMS), LR433_IN_FSK,
     {76800,250000,38000,0x0f0f,16,0x0f0f,16,128}},
    {"915f", "Ambient/Ecowitt WH31, WH24/65", 915000000, PICK(S4_WX), LR433_IN_FSK,
     {68966,250000,35000,0x0f0f,16,0x0f0f,16,112}},
    {"ert", "Itron SCM, SCM+, IDM", 912600000, PICK(S4_METERS), LR433_IN_ERT,
     {32768,2222222,0,0x2999,14,0x2665,14,252}},
};
static const char *const plans[] = {"all","tpms","wx","remotes","meters"};
static const char *const classes[] = {"TPMS","SENSOR","METER","REMOTE"};
enum { DWELL_MS = 10000, OFFSET_MAX = 2000 };

typedef struct { int16_t plan, offset; } prefs_t;
static prefs_t prefs;
static bool save_due, queued, cancel_queued, restart_due;
static void *mutex;
static lr433_work_t work;
static lr433_msg_t messages[8];
s4_view_t S4;

void s4_lock(void) { napp_mutex_take(mutex); }
void s4_unlock(void) { napp_mutex_give(mutex); }

static bool selected(int i, int plan) { return plan == S4_ALL || (sessions[i].plans & PICK(plan)); }
static uint32_t tuned(int i, int offset) { return (int32_t)sessions[i].hz + 1000 * offset; }

static void set_frequencies(int offset)
{
    for (int i = 0; i < S4_SESSIONS; i++) S4.sessions[i].hz = tuned(i, offset);
}

/* A recent entry always refers to the same device, even when several
 * arrivals share a millisecond or the 32-bit clock wraps. */
static unsigned device_slot(const lr433_msg_t *m, uint32_t now)
{
    for (unsigned i = 0; i < S4.device_count; i++) {
        s4_device_t *d = &S4.devices[i];
        if (d->proto == m->proto && d->channel == m->channel && !strcmp(m->id, d->id))
            return i;
    }
    unsigned slot = S4.device_count;
    if (slot < S4_DEVICES) S4.device_count++;
    else {
        bool recent[S4_DEVICES] = {0};
        for (unsigned j = 0; j < S4.count; j++) recent[S4.recent[j].device] = true;
        for (unsigned j = 0; j < S4_DEVICES; j++)
            if (!recent[j] && (slot == S4_DEVICES || now - S4.devices[j].last_ms > now - S4.devices[slot].last_ms))
                slot = j;
    }
    S4.devices[slot] = (s4_device_t){.proto=m->proto, .cls=lr433_proto_class(m->proto),
                                     .channel=m->channel, .battery=-1, .first_ms=now};
    strcpy(S4.devices[slot].model, m->model);
    strcpy(S4.devices[slot].id, m->id);
    return slot;
}

static void reading(s4_device_t *d, const char *name, const char *unit, double x, int decimals)
{
    if (isnan(x)) return;
    size_t used = strlen(d->readings);
    snprintf(d->readings + used, sizeof(d->readings) - used, "%s%s=%.*f", used ? " " : "", name, decimals, x);
    if (isnan(d->value)) {
        d->value = x;
        snprintf(d->unit, sizeof(d->unit), "%s", unit);
    }
}

/* The view describes the most recent message from each device. */
static void note(const lr433_msg_t *m, int rssi, int session, uint32_t now)
{
    char output[200], ch[12] = "", level[12] = "?";
    s4_lock();
    unsigned slot = device_slot(m, now);
    s4_device_t *d = &S4.devices[slot];
    d->value = NAN;
    d->unit[0] = d->readings[0] = 0;
    reading(d, "kPa", "kPa", m->kpa, 1);
    reading(d, "C", "C", m->temp_c, 1);
    reading(d, "%", "%", m->humidity, 0);
    reading(d, "mph", "mph", m->wind_ms * 2.2369363f, 1);
    reading(d, "mm", "mm", m->rain_mm, 1);
    if (m->consumption >= 0) reading(d, "consumption", "count", (double)m->consumption, 0);
    if (m->button >= 0) reading(d, "button", "button", m->button, 0);
    if (m->battery_ok >= 0) {
        d->battery = m->battery_ok;
        size_t n = strlen(d->readings);
        snprintf(d->readings + n, sizeof(d->readings)-n, "%sbattery_ok=%d", n ? " " : "", d->battery);
    }
    d->count++;
    d->rssi = rssi;
    d->last_ms = now;
    S4.recent[S4.head].device = slot;
    S4.recent[S4.head].ms = now;
    S4.head = (S4.head + 1) % S4_RECENT;
    if (S4.count < S4_RECENT) S4.count++;
    S4.change++;
    if (m->channel >= 'A') snprintf(ch, sizeof(ch), " ch=%c", m->channel);
    else if (m->channel >= 0) snprintf(ch, sizeof(ch), " ch=%d", m->channel);
    if (rssi != S4_NO_RSSI) snprintf(level, sizeof(level), "%.1f", rssi / 10.0);
    snprintf(output, sizeof(output), "S4 %s %s id=%s%s%s%s rssi=%s sess=%s",
             classes[d->cls], d->model, d->id, ch, d->readings[0] ? " " : "", d->readings, level, sessions[session].tag);
    s4_unlock();
    node_emit("%s", output);
}

static void capture(int i, const uint8_t *buf, int bytes, int rssi, uint32_t now)
{
    const session_t *s = &sessions[i];
    lr433_capture_t c = {s->kind, s->sampler.rate, s->sampler.lead, s->sampler.lead_bits, buf, bytes * 8};
    int n = lr433_decode(&c, &work, messages, sizeof(messages)/sizeof(messages[0]));
    s4_lock();
    s4_session_t *v = &S4.sessions[i];
    v->bursts++;
    v->last_burst_ms = now;
    if (n) v->decoded++;
    else v->undecoded++;
    s4_unlock();
    for (int j = 0; j < n; j++) note(&messages[j], rssi, i, now);
}

static void radio(volatile bool *stop)
{
    s4_lock();
    bool cancelled = cancel_queued;
    cancel_queued = queued = false;
    prefs_t cfg = prefs;
    set_frequencies(cfg.offset);
    S4.running = !cancelled && !*stop;
    s4_unlock();
    if (cancelled || *stop) goto done;

    unsigned enabled = 0;
    for (int i = 0; i < S4_SESSIONS; i++) enabled += selected(i, cfg.plan);
    job_band(true);
    uint32_t frame_ms = napp_ms();
    for (int i = 0; !*stop; i = (i + 1) % S4_SESSIONS) {
        if (!selected(i, cfg.plan)) continue;
        const session_t *s = &sessions[i];
        uint32_t hz = tuned(i, cfg.offset);
        int e = s4_lr_begin(s->kind, hz, &s->sampler);
        if (e && !*stop) e = s4_lr_begin(s->kind, hz, &s->sampler);
        if (e) e = -1000 + e;   /* setup refused (stat shows err < -900) */
        uint32_t since = napp_ms(), sampled = since - 100;
        if (!e) {
            s4_lock();
            S4.current = i;
            S4.since_ms = since;
            S4.sessions[i].rssi_now = S4_NO_RSSI;
            s4_unlock();
        }
        while (!e && !*stop) {
            uint32_t now = napp_ms();
            if (enabled > 1 && now - since >= DWELL_MS) break;
            int rssi;
            if (now - sampled >= 100) {
                e = s4_lr_rssi(&rssi);
                if (e) break;
                s4_lock();
                S4.sessions[i].rssi_now = rssi;
                s4_unlock();
                sampled = now;
            }
            uint8_t buf[S4_FIFO];
            int n = s4_lr_poll(buf, &rssi);
            if (n < 0) { e = -2000 + n; break; }   /* poll error */
            if (n) capture(i, buf, n, rssi, now);
            /* a held frame a second, or every 40 ms while the flaps move */
            if (!*stop && now - frame_ms >= (s4_animating ? 40u : 1000u)) {
                job_frame(20);
                frame_ms = now;
            }
            if (!*stop) napp_sleep_ms(10);
        }
        int close_error = s4_lr_end();
        if (e || close_error) {
            s4_lock();
            S4.sessions[i].err = (int16_t)(e ? e : close_error);
            if (e) S4.sessions[i].rerr = s4_lr_chip_errors();
            S4.sessions[i].errors++;
            s4_unlock();
        }
        s4_lock();
        S4.current = -1;
        s4_unlock();
        if (e || close_error) {
            /* Back off interruptibly before advancing a refused session. */
            for (int wait = 0; wait < 10 && !*stop; wait++) napp_sleep_ms(10);
            if (!*stop && napp_ms() - frame_ms >= 1000) {
                job_frame(20);
                frame_ms = napp_ms();
            }
        }
    }
done:
    s4_lock();
    S4.running = false;
    S4.current = -1;
    s4_unlock();
}

static bool valid(prefs_t p)
{
    return p.plan >= 0 && p.plan < S4_PLANS && p.offset >= -OFFSET_MAX && p.offset <= OFFSET_MAX;
}

/* All settings writers are serialized by the SDK's command/UI lock. */
static void save_now(void)
{
    if (save_due && napp_job() == NAPP_JOB_IDLE && !napp_radio_running()) {
        napp_prefs_save(&prefs, sizeof(prefs));
        save_due = false;
    }
}

static void configure(prefs_t p)
{
    s4_lock();
    if (prefs.plan != p.plan || prefs.offset != p.offset) save_due = true;
    prefs = p;
    S4.plan = p.plan;
    S4.offset_khz = p.offset;
    if (!S4.running) set_frequencies(p.offset);
    s4_unlock();
    save_now();
}

static void stat(void)
{
    uint32_t bursts = 0, decoded = 0, unknown = 0;
    s4_lock();
    for (int i = 0; i < S4_SESSIONS; i++) {
        bursts += S4.sessions[i].bursts;
        decoded += S4.sessions[i].decoded;
        unknown += S4.sessions[i].undecoded;
    }
    int current = S4.current, plan = S4.plan;
    unsigned devices = S4.device_count;
    s4_unlock();
    node_emit("S4 stat plan=%s sess=%s bursts=%lu decoded=%lu undecoded=%lu devices=%u",
              plans[plan], current < 0 ? "-" : sessions[current].tag, (unsigned long)bursts,
              (unsigned long)decoded, (unsigned long)unknown, devices);
}

static void sess_lines(void)
{
    for (int i = 0; i < S4_SESSIONS; i++) {
        s4_lock();
        const s4_session_t v = S4.sessions[i];
        s4_unlock();
        if (v.bursts || v.errors)
            node_emit("S4 sess %s bursts=%lu decoded=%lu undecoded=%lu errors=%lu err=%d radio=%08lx", sessions[i].tag, (unsigned long)v.bursts,
                      (unsigned long)v.decoded, (unsigned long)v.undecoded, (unsigned long)v.errors, v.err, (unsigned long)v.rerr);
    }
}

static int launch(void)
{
    s4_lock();
    bool already = queued;
    queued = true;
    cancel_queued = false;
    s4_unlock();
    /* A job which has only been queued picks up the new prefs on entry. */
    int e = already ? 0 : napp_radio_start();
    if (e) {
        s4_lock(); queued = false; s4_unlock();
        node_emit("ER sensors start %d", e);
        return e;
    }
    node_emit("OK sensors %s", plans[prefs.plan]);
    return 0;
}

int s4_cmd(int argc, char **argv)
{
    prefs_t p = prefs;
    if (!argc || (argc == 1 && !strcmp(argv[0], "stat"))) {
        stat();
    } else if (argc == 1 && !strcmp(argv[0], "sess")) {
        sess_lines();
    } else if (argc == 1 && !strcmp(argv[0], "plan")) {
        for (int i = 0; i < S4_SESSIONS; i++) if (selected(i, p.plan))
            node_emit("S4 plan %s %.3f %s %s", sessions[i].tag, tuned(i, p.offset) / 1e6,
                      sessions[i].kind == LR433_IN_FSK ? "fsk" : "ook", sessions[i].what);
    } else if (argc == 1 && !strcmp(argv[0], "stop")) {
        restart_due = false;
        s4_lock();
        cancel_queued = queued;
        s4_unlock();
        napp_radio_stop();
        save_now();
        node_emit("OK sensors stop");
    } else if (argc == 2 && !strcmp(argv[0], "offset")) {
        char *end;
        long offset = strtol(argv[1], &end, 10);
        if (end == argv[1] || *end || offset < -OFFSET_MAX || offset > OFFSET_MAX) goto usage;
        p.offset = offset;
        configure(p);
        node_emit("OK sensors offset %ld", offset);
    } else if (argc == 2 && !strcmp(argv[0], "use")) {
        /* the plan for the next start, without starting */
        int i = 0;
        while (i < S4_PLANS && strcasecmp(argv[1], plans[i])) i++;
        if (i == S4_PLANS) goto usage;
        p.plan = i;
        configure(p);
        node_emit("OK sensors use %s", plans[i]);
    } else if (argc <= 2 && !strcmp(argv[0], "start")) {
        if (argc == 2) {
            int i = 0;
            while (i < S4_PLANS && strcasecmp(argv[1], plans[i])) i++;
            if (i == S4_PLANS) goto usage;
            p.plan = i;
        }
        if (napp_radio_running()) {
            s4_lock();
            bool entered = S4.running;
            cancel_queued = queued;
            s4_unlock();
            napp_radio_stop();
            /* The loader takes its command/UI mutex to enter radio(). If
             * the SDK has claimed the slot but hasn't entered yet, release
             * that mutex by returning; tick waits for the stopped slot. */
            if (!entered && napp_radio_running()) {
                configure(p);
                restart_due = true;
                return 0;
            }
            uint32_t since = napp_ms();
            while (napp_radio_running() && napp_ms() - since < 3000) napp_sleep_ms(10);
            if (napp_radio_running()) { node_emit("ER sensors stop timeout"); return -1; }
            s4_lock(); queued = false; s4_unlock();
        }
        restart_due = false;
        configure(p);
        return launch();
    } else goto usage;
    return 0;
usage:
    node_emit("ER sensors start [all|tpms|wx|remotes|meters] | use <plan> | stop | stat | sess | plan | offset <kHz>");
    return -1;
}

static void tick(uint32_t now)
{
    save_now();
    if (restart_due && !napp_radio_running()) {
        restart_due = false;
        s4_lock(); queued = false; s4_unlock();
        launch();
    }
    s4ui_tick(now);
}
static void close_app(void) { save_now(); s4ui_close(); napp_mutex_free(mutex); }
static const napp_t app = {.api=NAPP_API, .name="SENSORS", .draw=s4ui_draw, .key=s4ui_key,
                           .tick=tick, .radio=radio, .cmd=s4_cmd, .close=close_app};

int napp_main(int argc, char **argv)
{
    (void)argc; (void)argv;
    mutex = napp_mutex_new();
    if (!mutex) return -1;
    if (!napp_prefs_load(&prefs, sizeof(prefs)) || !valid(prefs)) prefs = (prefs_t){S4_ALL,0};
    S4.current = -1;
    S4.plan = prefs.plan;
    S4.offset_khz = prefs.offset;
    for (int i = 0; i < S4_SESSIONS; i++) {
        S4.sessions[i].tag = sessions[i].tag;
        S4.sessions[i].hz = tuned(i, prefs.offset);
        S4.sessions[i].rssi_now = S4_NO_RSSI;
    }
    s4ui_open();
    napp_register(&app);
    return 0;
}
