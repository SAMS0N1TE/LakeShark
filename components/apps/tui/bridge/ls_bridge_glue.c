#include "ls_bridge.h"
#include "ls_bridge_region.h"
#include "ls_bridge_run.h"
#include "../ls_inbox.h"
#include "ls_lora.h"
#include "ls_mesh.h"
#include "ls_nodes.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef ESP_PLATFORM
#include "esp_attr.h"
#include "esp_console.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
static portMUX_TYPE s_init_mux = portMUX_INITIALIZER_UNLOCKED;
static SemaphoreHandle_t s_mtx;
static void lock(void)
{
    if (!s_mtx) {
        SemaphoreHandle_t m = xSemaphoreCreateMutex();
        taskENTER_CRITICAL(&s_init_mux);
        if (!s_mtx) { s_mtx = m; m = NULL; }
        taskEXIT_CRITICAL(&s_init_mux);
        if (m) vSemaphoreDelete(m);
    }
    xSemaphoreTake(s_mtx, portMAX_DELAY);
}
static void unlock(void) { xSemaphoreGive(s_mtx); }
#define BRIDGE_BSS EXT_RAM_BSS_ATTR
#else
static void lock(void) {}
static void unlock(void) {}
#define BRIDGE_BSS
#endif

#define FRESH_S 120
#define BATCH 8
#define MC_ROOM 163
#define MT_ROOM (LS_INBOX_TEXT - 1)

static BRIDGE_BSS lsb_t s_b;
static BRIDGE_BSS ls_inbox_msg_t s_batch[BATCH];
static bool s_up;
static uint32_t s_mark, s_seen_seq;
static const char *s_why;

static void up(void)
{
    if (s_up) return;
    lsb_init(&s_b);
    s_up = true;
}

void ls_bridge_reset(void)
{
    lock();
    s_up = false;
    s_mark = s_seen_seq = 0;
    s_why = NULL;
    up();
    unlock();
}

static uint32_t newest_stamp(void)
{
    ls_inbox_thread_t all;
    memset(&all, 0, sizeof(all));
    all.kind = LS_INBOX_T_ALL;
    return ls_inbox_msgs(&all, s_batch, 1) == 1 ? s_batch[0].seq : 0;
}

static void links(void)
{
    ls_mesh_stats_t st;
    ls_mesh_get_stats(&st);
    ls_mesh_radio_t r;
    memset(&r, 0, sizeof(r));
    ls_mesh_get_radio(&r);
    const int prefix = (int)strlen(ls_mesh_name()) + 2;
    const lsb_link_t mc = {
        .bw_hz = r.bw_hz, .sf = r.sf, .cr = r.cr, .preamble = 16,
        .duty_pct = lsb_region_duty_at_khz(r.freq_hz / 1000u),
        .max_text = (uint16_t)(MC_ROOM - prefix > 16 ? MC_ROOM - prefix : 16),
        .overhead = (uint16_t)(prefix + 24),
        .tx_on = st.running && st.tx_enabled,
    };
    const ls_lora_cfg_t *c = ls_lora_cfg();
    const lsb_link_t mt = {
        .bw_hz = c && c->bw_hz ? c->bw_hz : 250000, .sf = c && c->sf ? c->sf : 11, .cr = c && c->cr ? c->cr : 5,
        .preamble = (uint8_t)(c && c->preamble ? (c->preamble > 255 ? 255 : c->preamble) : 16),
        .duty_pct = lsb_region_duty_at_khz((c && c->freq_hz ? c->freq_hz : 906875000u) / 1000u),
        .max_text = MT_ROOM, .overhead = 22,
        .tx_on = ls_inbox_tx(LS_NODE_NET_MESHTASTIC),
    };
    const bool was = s_b.armed;
    lsb_link(&s_b, LSB_MC, &mc);
    lsb_link(&s_b, LSB_MT, &mt);
    if (was && !s_b.armed) s_why = !mc.tx_on ? "MeshCore TX went off" : "MESHTASTIC TX went off";
}

static void send(const lsb_out_t *o, uint32_t now)
{
    bool ok;
    if (o->net == LSB_MC) ok = ls_mesh_send_text_on(o->chan, o->text) == ESP_OK;
    else ok = ls_inbox_queue(LS_NODE_NET_MESHTASTIC, LS_INBOX_OUT_TEXT, 0, o->chan, o->text, 0, 0) != 0;
    if (!ok) lsb_unsent(&s_b, o, now);
}

static void scan(uint32_t now)
{
    const uint32_t seq = ls_inbox_seq();
    if (seq == s_seen_seq) return;
    s_seen_seq = seq;
    ls_inbox_thread_t all;
    memset(&all, 0, sizeof(all));
    all.kind = LS_INBOX_T_ALL;
    const int n = ls_inbox_msgs(&all, s_batch, BATCH);
    const uint32_t clock_s = ls_inbox_now();
    for (int i = 0; i < n && s_b.armed; i++) {
        const ls_inbox_msg_t *m = &s_batch[i];
        if (m->seq <= s_mark) continue;
        s_mark = m->seq;
        if (m->state != LS_INBOX_IN) continue;
        if (m->net != LS_NODE_NET_MESHCORE && m->net != LS_NODE_NET_MESHTASTIC) continue;
        const int32_t age = (int32_t)(clock_s - m->unix);
        if (age > FRESH_S || age < -FRESH_S) continue;
        const lsb_in_t in = {
            .net = m->net == LS_NODE_NET_MESHCORE ? LSB_MC : LSB_MT,
            .dm = (m->flags & LS_INBOX_DM) != 0,
            .mine = (m->flags & LS_INBOX_MINE) != 0,
            .chan = m->chan,
            .from = m->name,
            .text = m->text,
        };
        lsb_out_t o;
        if (lsb_offer(&s_b, &in, now, &o) == LSB_RELAY) send(&o, now);
    }
}

void ls_bridge_tick(void)
{
    lock();
    up();
    if (s_b.armed) {
        links();
        if (s_b.armed) scan(ls_inbox_ms());
    }
    unlock();
}

const char *ls_bridge_arm(bool on)
{
    lock();
    up();
    const char *why = NULL;
    if (!on) {
        lsb_arm(&s_b, false, 0);
        s_why = NULL;
    } else {
        links();
        if (!s_b.npair) why = "pair a channel first";
        else if (!s_b.link[LSB_MT].tx_on)
            why = ls_inbox_live(LS_NODE_NET_MESHTASTIC) ? "MESHTASTIC has no radio with TX on" : "MESHTASTIC is not running";
        else why = lsb_arm(&s_b, true, ls_inbox_ms());
        if (!why) {
            s_mark = newest_stamp();
            s_seen_seq = ls_inbox_seq();
            s_why = NULL;
        }
    }
    unlock();
    return why;
}

bool ls_bridge_pair(uint8_t mt_chan, uint8_t mc_chan, bool on)
{
    lock();
    up();
    const bool was = s_b.armed;
    const bool ok = mc_chan < LS_MESH_MAX_CHANNELS && lsb_pair(&s_b, mt_chan, mc_chan, on);
    if (ok && on && was) {
        lsb_arm(&s_b, false, 0);
        s_why = "a new pair needs a new arm";
    }
    unlock();
    return ok;
}

bool ls_bridge_status(ls_bridge_status_t *out)
{
    if (!out) return false;
    memset(out, 0, sizeof(*out));
    lock();
    up();
    out->armed = s_b.armed;
    out->npair = s_b.npair;
    for (int i = 0; i < s_b.npair && i < 4; i++) {
        out->mt_chan[i] = s_b.pair[i].mt_chan;
        out->mc_chan[i] = s_b.pair[i].mc_chan;
    }
    for (int d = 0; d < 2; d++) {
        out->relayed[d] = s_b.n.relayed[d];
        out->dropped[d] = s_b.n.dropped[d];
        out->limited[d] = s_b.n.limited[d];
    }
    out->why = s_why;
    unlock();
    return true;
}

static void print_status(void)
{
    ls_bridge_status_t st;
    ls_bridge_status(&st);
    printf("bridge: %s", st.armed ? "ARMED" : "off");
    if (!st.armed && st.why) printf(" (%s)", st.why);
    printf("\n");
    if (!st.npair) printf("  no pairs: bridge pair <MT channel> <MC channel>\n");
    for (int i = 0; i < st.npair; i++) printf("  pair MT %u <> MC %u\n", st.mt_chan[i], st.mc_chan[i]);
    printf("  MC>MT relayed %lu dropped %lu limited %lu\n", (unsigned long)st.relayed[LSB_MC],
           (unsigned long)st.dropped[LSB_MC], (unsigned long)st.limited[LSB_MC]);
    printf("  MT>MC relayed %lu dropped %lu limited %lu\n", (unsigned long)st.relayed[LSB_MT],
           (unsigned long)st.dropped[LSB_MT], (unsigned long)st.limited[LSB_MT]);
    lock();
    for (int d = 0; d < 2; d++)
        printf("  to %s: duty %u%%, %lu of %lu ms this hour, %u of %u tokens\n", d == LSB_MC ? "MC" : "MT",
               s_b.link[d].duty_pct, (unsigned long)lsb_used_ms(&s_b, d, ls_inbox_ms()),
               (unsigned long)lsb_budget_ms(&s_b, d), s_b.rate[d].tokens, s_b.lim.burst);
    unlock();
}

int ls_bridge_console(int argc, char **argv)
{
    const char *a = argc > 1 ? argv[1] : "status";
    if (!strcmp(a, "status")) { print_status(); return 0; }
    if (!strcmp(a, "arm") || !strcmp(a, "on")) {
        const char *why = ls_bridge_arm(true);
        if (why) { printf("bridge: not armed: %s\n", why); return 1; }
        print_status();
        return 0;
    }
    if (!strcmp(a, "off") || !strcmp(a, "disarm")) {
        ls_bridge_arm(false);
        printf("bridge: off\n");
        return 0;
    }
    if ((!strcmp(a, "pair") || !strcmp(a, "unpair")) && argc > 3) {
        const int mt = atoi(argv[2]), mc = atoi(argv[3]);
        const bool on = !strcmp(a, "pair");
        if (mt < 0 || mt > 7 || mc < 0 || !ls_bridge_pair((uint8_t)mt, (uint8_t)mc, on)) {
            printf("bridge: cannot %s MT %d with MC %d\n", a, mt, mc);
            return 1;
        }
        print_status();
        return 0;
    }
    printf("bridge [status] | pair <MT ch> <MC ch> | unpair <MT ch> <MC ch> | arm | off\n");
    return 1;
}

#ifdef ESP_PLATFORM
void ls_bridge_console_register(void)
{
    static const esp_console_cmd_t c = {
        .command = "bridge",
        .help = "BRIDGE: relay one MESHTASTIC channel and one MeshCore channel; off at boot, arm each time",
        .hint = "[status|pair|unpair|arm|off]",
        .func = ls_bridge_console,
        .argtable = NULL,
    };
    esp_console_cmd_register(&c);
}
#endif
