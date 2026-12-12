#include "ls_test.h"
#include "ls_bridge.h"
#include "ls_bridge_run.h"
#include "ls_inbox.h"
#include "ls_lora.h"
#include "ls_mesh.h"
#include "ls_nodes.h"

#include <stdio.h>
#include <string.h>

static ls_mesh_stats_t f_st;
static ls_mesh_radio_t f_radio;
static ls_lora_cfg_t f_lora;
static int f_mc_sent, f_mc_chan;
static char f_mc_text[256];
static esp_err_t f_mc_err;
static uint32_t f_ms = 1000;
static uint32_t f_id = 100;

void ls_mesh_get_stats(ls_mesh_stats_t *o) { *o = f_st; }
void ls_mesh_get_radio(ls_mesh_radio_t *o) { *o = f_radio; }
const char *ls_mesh_name(void) { return "brA"; }
esp_err_t ls_mesh_send_text_on(int chan, const char *t)
{
    if (f_mc_err) return f_mc_err;
    f_mc_sent++;
    f_mc_chan = chan;
    snprintf(f_mc_text, sizeof(f_mc_text), "%s", t);
    return ESP_OK;
}
const ls_lora_cfg_t *ls_lora_cfg(void) { return &f_lora; }
static uint32_t clk(void) { return f_ms; }

static void fresh(void)
{
    ls_inbox_clock(clk);
    f_ms += 100000;
    ls_inbox_clear();
    ls_bridge_reset();
    memset(&f_st, 0, sizeof(f_st));
    f_st.running = true;
    f_st.tx_enabled = true;
    f_radio = (ls_mesh_radio_t){ .freq_hz = 910525000, .sf = 10, .bw_hz = 250000, .cr = 5 };
    f_lora = (ls_lora_cfg_t){ .freq_hz = 906875000, .sf = 11, .bw_hz = 250000, .cr = 5, .preamble = 16 };
    f_mc_sent = 0;
    f_mc_err = ESP_OK;
    f_mc_text[0] = 0;
}

static bool mt_take(bool tx, ls_inbox_out_t *o)
{
    ls_inbox_out_t tmp;
    ls_inbox_tx_note(LS_NODE_NET_MESHTASTIC, tx);
    return ls_inbox_take(LS_NODE_NET_MESHTASTIC, o ? o : &tmp);
}

static void heard(uint8_t net, uint8_t chan, uint8_t flags, const char *name, const char *text, uint32_t unix)
{
    ls_inbox_msg_t m;
    memset(&m, 0, sizeof(m));
    m.net = net;
    m.chan = chan;
    m.flags = flags;
    m.id = ++f_id;
    m.unix = unix;
    snprintf(m.name, sizeof(m.name), "%s", name);
    snprintf(m.text, sizeof(m.text), "%s", text);
    LS_CHECK(ls_inbox_put(&m));
}

static void armed(void)
{
    fresh();
    LS_CHECK(ls_bridge_pair(0, 0, true));
    mt_take(true, NULL);
    LS_CHECK(ls_bridge_arm(true) == NULL);
}

LS_CASE(arming_needs_a_pair_meshcore_tx_and_meshtastic_sending)
{
    fresh();
    LS_EQ_STR("pair a channel first", ls_bridge_arm(true));
    LS_CHECK(ls_bridge_pair(0, 1, true));
    LS_EQ_STR("MESHTASTIC is not running", ls_bridge_arm(true));
    mt_take(false, NULL);
    LS_EQ_STR("MESHTASTIC has no radio with TX on", ls_bridge_arm(true));
    mt_take(true, NULL);
    f_st.tx_enabled = false;
    LS_EQ_STR("MeshCore TX is off", ls_bridge_arm(true));
    f_st.tx_enabled = true;
    f_st.running = false;
    LS_EQ_STR("MeshCore TX is off", ls_bridge_arm(true));
    f_st.running = true;
    LS_CHECK(ls_bridge_arm(true) == NULL);
    ls_bridge_status_t st;
    LS_CHECK(ls_bridge_status(&st));
    LS_CHECK(st.armed);
    LS_EQ_INT(1, st.npair);
    LS_EQ_INT(0, st.mt_chan[0]);
    LS_EQ_INT(1, st.mc_chan[0]);
    LS_CHECK(!ls_bridge_pair(0, LS_MESH_MAX_CHANNELS, true));
    LS_CHECK(ls_bridge_pair(3, 2, true));
    LS_CHECK(ls_bridge_status(&st));
    LS_CHECK(!st.armed);
    LS_EQ_STR("a new pair needs a new arm", st.why);
}

LS_CASE(a_line_heard_on_one_network_goes_out_tagged_on_the_other)
{
    armed();
    heard(LS_NODE_NET_MESHTASTIC, 0, 0, "bob", "hello from MT", 0);
    ls_bridge_tick();
    LS_EQ_INT(1, f_mc_sent);
    LS_EQ_INT(0, f_mc_chan);
    LS_EQ_STR("[MT bob] hello from MT", f_mc_text);

    heard(LS_NODE_NET_MESHCORE, 0, 0, "alice", "hi from MC", ls_inbox_now());
    ls_bridge_tick();
    ls_inbox_out_t o;
    LS_CHECK(mt_take(true, &o));
    LS_EQ_INT(LS_INBOX_OUT_TEXT, o.kind);
    LS_EQ_INT(0, o.chan);
    LS_CHECK(o.peer == 0);
    LS_EQ_STR("[MC alice] hi from MC", o.text);
    LS_CHECK(!mt_take(true, &o));

    ls_bridge_status_t st;
    ls_bridge_status(&st);
    LS_EQ_INT(1, (int)st.relayed[LSB_MT]);
    LS_EQ_INT(1, (int)st.relayed[LSB_MC]);
    LS_EQ_INT(0, (int)(st.dropped[0] + st.dropped[1] + st.limited[0] + st.limited[1]));
    ls_bridge_tick();
    LS_EQ_INT(1, f_mc_sent);
}

LS_CASE(lines_from_before_the_arm_and_old_lines_never_go)
{
    fresh();
    LS_CHECK(ls_bridge_pair(0, 0, true));
    heard(LS_NODE_NET_MESHTASTIC, 0, 0, "bob", "said before arming", 0);
    heard(LS_NODE_NET_MESHCORE, 0, 0, "alice", "also before", ls_inbox_now());
    mt_take(true, NULL);
    LS_CHECK(ls_bridge_arm(true) == NULL);
    ls_bridge_tick();
    LS_EQ_INT(0, f_mc_sent);
    LS_CHECK(!mt_take(true, NULL));
    heard(LS_NODE_NET_MESHCORE, 0, 0, "alice", "from the history file", ls_inbox_now() - 600);
    ls_bridge_tick();
    LS_CHECK(!mt_take(true, NULL));
    heard(LS_NODE_NET_MESHCORE, 0, 0, "alice", "now", ls_inbox_now());
    ls_bridge_tick();
    LS_CHECK(mt_take(true, NULL));
}

LS_CASE(dms_own_lines_and_unpaired_channels_stay_where_they_are)
{
    armed();
    heard(LS_NODE_NET_MESHTASTIC, 0, LS_INBOX_DM, "bob", "just for you", 0);
    heard(LS_NODE_NET_MESHTASTIC, 0, LS_INBOX_MINE, "me", "my own line", 0);
    heard(LS_NODE_NET_MESHTASTIC, 1, 0, "bob", "channel one", 0);
    heard(LS_NODE_NET_MESHCORE, 2, 0, "alice", "channel two", ls_inbox_now());
    heard(LS_NODE_NET_MESHCORE, 0, LS_INBOX_DM, "alice", "direct", ls_inbox_now());
    ls_bridge_tick();
    LS_EQ_INT(0, f_mc_sent);
    LS_CHECK(!mt_take(true, NULL));
    ls_bridge_status_t st;
    ls_bridge_status(&st);
    LS_EQ_INT(0, (int)(st.relayed[0] + st.relayed[1] + st.dropped[0] + st.dropped[1]));
}

LS_CASE(another_bridges_relay_and_our_own_echo_are_not_sent_again)
{
    armed();
    heard(LS_NODE_NET_MESHTASTIC, 0, 0, "brB", "[MC carol] seen by two bridges", 0);
    heard(LS_NODE_NET_MESHCORE, 0, 0, "brB", "[MT dave] the other way", ls_inbox_now());
    heard(LS_NODE_NET_MESHCORE, 0, LS_INBOX_MINE, "brA", "[MT bob] our own relay", ls_inbox_now());
    ls_bridge_tick();
    LS_EQ_INT(0, f_mc_sent);
    LS_CHECK(!mt_take(true, NULL));
    ls_bridge_status_t st;
    ls_bridge_status(&st);
    LS_EQ_INT(1, (int)st.dropped[LSB_MT]);
    LS_EQ_INT(1, (int)st.dropped[LSB_MC]);
    heard(LS_NODE_NET_MESHCORE, 0, 0, "carol", "seen by two bridges", ls_inbox_now());
    ls_bridge_tick();
    LS_CHECK(!mt_take(true, NULL));
}

LS_CASE(losing_tx_on_either_side_disarms_and_stays_off)
{
    armed();
    f_ms += 4000;
    heard(LS_NODE_NET_MESHCORE, 0, 0, "alice", "nobody takes this", ls_inbox_now());
    ls_bridge_tick();
    ls_bridge_status_t st;
    ls_bridge_status(&st);
    LS_CHECK(!st.armed);
    LS_EQ_STR("MESHTASTIC TX went off", st.why);
    LS_CHECK(!mt_take(true, NULL));
    ls_bridge_tick();
    ls_bridge_status(&st);
    LS_CHECK(!st.armed);

    armed();
    f_st.tx_enabled = false;
    mt_take(true, NULL);
    heard(LS_NODE_NET_MESHTASTIC, 0, 0, "bob", "MeshCore went quiet", 0);
    ls_bridge_tick();
    ls_bridge_status(&st);
    LS_CHECK(!st.armed);
    LS_EQ_STR("MeshCore TX went off", st.why);
    LS_EQ_INT(0, f_mc_sent);
    f_st.tx_enabled = true;
    ls_bridge_tick();
    ls_bridge_status(&st);
    LS_CHECK(!st.armed);
}

LS_CASE(a_meshcore_send_that_fails_counts_as_dropped_not_relayed)
{
    armed();
    f_mc_err = ESP_ERR_INVALID_STATE;
    heard(LS_NODE_NET_MESHTASTIC, 0, 0, "bob", "into a busy radio", 0);
    ls_bridge_tick();
    ls_bridge_status_t st;
    ls_bridge_status(&st);
    LS_EQ_INT(0, (int)st.relayed[LSB_MT]);
    LS_EQ_INT(1, (int)st.dropped[LSB_MT]);
    f_mc_err = ESP_OK;
    heard(LS_NODE_NET_MESHTASTIC, 0, 0, "bob", "and again", 0);
    ls_bridge_tick();
    LS_EQ_INT(1, f_mc_sent);
}

LS_CASE(a_flood_through_the_inbox_holds_at_the_rate_limit)
{
    armed();
    int sent = 0;
    for (int i = 0; i < 200; i++) {
        char who[16], text[32];
        snprintf(who, sizeof(who), "n%d", i);
        snprintf(text, sizeof(text), "flood %d", i);
        heard(LS_NODE_NET_MESHTASTIC, 0, 0, who, text, 0);
        ls_bridge_tick();
        mt_take(true, NULL);
        f_ms += 500;
    }
    sent = f_mc_sent;
    LS_CHECK(sent >= 3 && sent <= 3 + 100 / 20 + 1);
    ls_bridge_status_t st;
    ls_bridge_status(&st);
    LS_EQ_INT(sent, (int)st.relayed[LSB_MT]);
    LS_EQ_INT(200 - sent, (int)st.limited[LSB_MT]);
    ls_note("200 lines in 100 s through the inbox: %d sent, %d limited", sent, (int)st.limited[LSB_MT]);
}

LS_CASE(the_console_reports_pairs_counters_and_the_duty_budget)
{
    fresh();
    char *a1[] = { "bridge", "pair", "2", "1" };
    LS_EQ_INT(0, ls_bridge_console(4, a1));
    char *a2[] = { "bridge", "pair", "3", "1" };
    LS_EQ_INT(1, ls_bridge_console(4, a2));
    char *a3[] = { "bridge", "arm" };
    LS_EQ_INT(1, ls_bridge_console(2, a3));
    mt_take(true, NULL);
    LS_EQ_INT(0, ls_bridge_console(2, a3));
    char *a4[] = { "bridge" };
    LS_EQ_INT(0, ls_bridge_console(1, a4));
    char *a5[] = { "bridge", "off" };
    LS_EQ_INT(0, ls_bridge_console(2, a5));
    ls_bridge_status_t st;
    ls_bridge_status(&st);
    LS_CHECK(!st.armed);
    char *a6[] = { "bridge", "unpair", "2", "1" };
    LS_EQ_INT(0, ls_bridge_console(4, a6));
    ls_bridge_status(&st);
    LS_EQ_INT(0, st.npair);
    char *a7[] = { "bridge", "what" };
    LS_EQ_INT(1, ls_bridge_console(2, a7));
}
