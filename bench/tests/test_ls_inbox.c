#include "ls_test.h"
#include "ls_inbox.h"
#include "ls_nodes.h"
#include "ls_xlate.h"
#include "xlate/mt_xlate.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef MT_LANG_DIR
#define MT_LANG_DIR "../app-sdk/apps/meshtastic/lang"
#endif

static uint32_t s_ms;
static uint32_t t_ms(void) { return s_ms; }
static uint32_t t_unix(void) { return 1800000000u; }
static int64_t t_mono(void) { return (int64_t)s_ms * 1000; }

static const uint64_t ANA_MC = 0xF5EFDE661CEF6194ull;
static const uint64_t ANA_MT = 0xC3E7807Eull;
static const uint64_t BEN_MT = 0x11223344ull;

static void reset(void)
{
    s_ms = 1000;
    ls_inbox_clock(t_ms);
    ls_nodes_clock(t_unix, t_mono);
    ls_nodes_clear(LS_NODE_NET_NONE);
    ls_inbox_clear();
    ls_inbox_set_open(NULL);
}

static ls_inbox_msg_t line(uint8_t net, uint32_t id, uint64_t peer, uint8_t chan, const char *name, const char *text)
{
    ls_inbox_msg_t m;
    memset(&m, 0, sizeof(m));
    m.net = net;
    m.id = id;
    m.peer = peer;
    m.chan = chan;
    if (peer) m.flags |= LS_INBOX_DM;
    m.from = peer;
    m.rssi_tenths = -900;
    m.snr_tenths = 55;
    snprintf(m.name, sizeof(m.name), "%s", name);
    snprintf(m.text, sizeof(m.text), "%s", text);
    s_ms += 1000;
    return m;
}

static void node(uint8_t net, uint64_t id, const char *name)
{
    ls_node_t n;
    ls_node_init(&n, net, id);
    snprintf(n.name, sizeof(n.name), "%s", name);
    ls_nodes_heard(&n);
}

static int find(const ls_inbox_thread_t *t, int n, uint8_t kind, uint8_t net, uint64_t peer, uint8_t chan)
{
    for (int i = 0; i < n; i++)
        if (t[i].kind == kind && t[i].net == net && t[i].peer == peer && (kind != LS_INBOX_T_CHAN || t[i].chan == chan))
            return i;
    return -1;
}

LS_CASE(both_networks_land_in_one_list)
{
    reset();
    ls_inbox_msg_t a = line(LS_NODE_NET_MESHCORE, 11, 0, 0, "Ridge", "anyone on 910?");
    ls_inbox_msg_t b = line(LS_NODE_NET_MESHTASTIC, 0xAB01, 0, 0, "Lake Base", "test 123");
    snprintf(b.chan_name, sizeof(b.chan_name), "LongFast");
    ls_inbox_msg_t c = line(LS_NODE_NET_MESHCORE, 12, ANA_MC, 0, "Ana", "hola");
    ls_inbox_msg_t d = line(LS_NODE_NET_MESHTASTIC, 0xAB02, BEN_MT, 0, "Ben", "where are you");
    LS_CHECK(ls_inbox_put(&a));
    LS_CHECK(ls_inbox_put(&b));
    LS_CHECK(ls_inbox_put(&c));
    LS_CHECK(ls_inbox_put(&d));
    ls_inbox_thread_t t[LS_INBOX_THREADS];
    const int n = ls_inbox_threads(t, LS_INBOX_THREADS);
    LS_EQ_INT(5, n);
    LS_EQ_INT(LS_INBOX_T_ALL, t[0].kind);
    LS_EQ_INT(4, t[0].count);
    LS_EQ_INT(4, t[0].unread);
    LS_EQ_STR("MC+MT", ls_inbox_net_tag(t[0].nets));
    LS_EQ_INT(LS_INBOX_T_DM, t[1].kind);
    LS_EQ_INT(LS_NODE_NET_MESHTASTIC, t[1].net);
    LS_EQ_STR("Ben", t[1].name);
    LS_EQ_STR("where are you", t[1].last);
    LS_EQ_STR("MT", ls_inbox_net_tag(t[1].nets));
    LS_EQ_INT(LS_NODE_NET_MESHCORE, t[2].net);
    LS_EQ_STR("MC", ls_inbox_net_tag(t[2].nets));
    const int lf = find(t, n, LS_INBOX_T_CHAN, LS_NODE_NET_MESHTASTIC, 0, 0);
    const int pub = find(t, n, LS_INBOX_T_CHAN, LS_NODE_NET_MESHCORE, 0, 0);
    LS_CHECK(lf > 0 && pub > 0 && lf < pub);
    LS_EQ_STR("LongFast", t[lf].name);
    LS_EQ_STR("PUBLIC", t[pub].name);
    ls_inbox_msg_t rows[8];
    LS_EQ_INT(1, ls_inbox_msgs(&t[pub], rows, 8));
    LS_EQ_STR("anyone on 910?", rows[0].text);
    LS_EQ_INT(4, ls_inbox_msgs(&t[0], rows, 8));
    LS_EQ_STR("anyone on 910?", rows[0].text);
    LS_EQ_STR("where are you", rows[3].text);
    LS_EQ_INT(2, ls_inbox_msgs(&t[0], rows, 2));
    LS_EQ_STR("hola", rows[0].text);
}

LS_CASE(channels_with_the_same_slot_stay_apart_by_network)
{
    reset();
    ls_inbox_msg_t a = line(LS_NODE_NET_MESHCORE, 1, 0, 2, "x", "mc slot 2");
    ls_inbox_msg_t b = line(LS_NODE_NET_MESHTASTIC, 2, 0, 2, "y", "mt slot 2");
    ls_inbox_put(&a);
    ls_inbox_put(&b);
    ls_inbox_thread_t t[LS_INBOX_THREADS];
    LS_EQ_INT(3, ls_inbox_threads(t, LS_INBOX_THREADS));
    LS_EQ_STR("CH 2", t[1].name);
    LS_EQ_INT(1, t[1].count);
    LS_EQ_INT(1, t[2].count);
}

LS_CASE(a_linked_person_is_one_thread_with_both_networks)
{
    reset();
    node(LS_NODE_NET_MESHCORE, ANA_MC, "Ana");
    node(LS_NODE_NET_MESHTASTIC, ANA_MT, "Ana handheld");
    LS_CHECK(ls_nodes_link(LS_NODE_NET_MESHCORE, ANA_MC, LS_NODE_NET_MESHTASTIC, ANA_MT));
    ls_inbox_msg_t a = line(LS_NODE_NET_MESHCORE, 21, ANA_MC, 0, "Ana", "en camino");
    ls_inbox_msg_t b = line(LS_NODE_NET_MESHTASTIC, 0x5001, ANA_MT, 0, "Ana handheld", "llego en diez");
    ls_inbox_put(&a);
    ls_inbox_put(&b);
    ls_inbox_thread_t t[LS_INBOX_THREADS];
    const int n = ls_inbox_threads(t, LS_INBOX_THREADS);
    LS_EQ_INT(2, n);
    LS_EQ_INT(LS_INBOX_T_DM, t[1].kind);
    LS_EQ_INT(LS_NODE_NET_MESHCORE, t[1].net);
    LS_EQ_UINT(ANA_MC, t[1].peer);
    LS_EQ_INT(LS_NODE_NET_MESHTASTIC, t[1].link_net);
    LS_EQ_UINT(ANA_MT, t[1].link_id);
    LS_EQ_STR("MC+MT", ls_inbox_net_tag(t[1].nets));
    LS_EQ_STR("Ana", t[1].name);
    LS_EQ_INT(2, t[1].count);
    LS_EQ_INT(2, t[1].unread);
    LS_EQ_INT(LS_NODE_NET_MESHTASTIC, t[1].reply_net);
    ls_inbox_msg_t rows[4];
    LS_EQ_INT(2, ls_inbox_msgs(&t[1], rows, 4));
    LS_EQ_INT(LS_NODE_NET_MESHCORE, rows[0].net);
    LS_EQ_INT(LS_NODE_NET_MESHTASTIC, rows[1].net);
    ls_inbox_msg_t c = line(LS_NODE_NET_MESHCORE, 22, ANA_MC, 0, "Ana", "ya");
    ls_inbox_put(&c);
    LS_EQ_INT(2, ls_inbox_threads(t, LS_INBOX_THREADS));
    LS_EQ_INT(LS_NODE_NET_MESHCORE, t[1].reply_net);
    LS_EQ_STR("ya", t[1].last);
}

LS_CASE(a_link_without_lines_on_one_side_still_offers_both)
{
    reset();
    node(LS_NODE_NET_MESHCORE, ANA_MC, "Ana");
    node(LS_NODE_NET_MESHTASTIC, ANA_MT, "Ana handheld");
    ls_nodes_link(LS_NODE_NET_MESHTASTIC, ANA_MT, LS_NODE_NET_MESHCORE, ANA_MC);
    ls_inbox_msg_t b = line(LS_NODE_NET_MESHTASTIC, 0x5001, ANA_MT, 0, "Ana handheld", "hi");
    ls_inbox_put(&b);
    ls_inbox_thread_t t[LS_INBOX_THREADS];
    LS_EQ_INT(2, ls_inbox_threads(t, LS_INBOX_THREADS));
    LS_EQ_INT(LS_NODE_NET_MESHCORE, t[1].net);
    LS_EQ_UINT(ANA_MC, t[1].peer);
    LS_EQ_STR("MC+MT", ls_inbox_net_tag(t[1].nets));
    LS_EQ_INT(LS_NODE_NET_MESHTASTIC, t[1].reply_net);
}

LS_CASE(unlinking_splits_the_person_again)
{
    reset();
    node(LS_NODE_NET_MESHCORE, ANA_MC, "Ana");
    node(LS_NODE_NET_MESHTASTIC, ANA_MT, "Ana handheld");
    ls_nodes_link(LS_NODE_NET_MESHCORE, ANA_MC, LS_NODE_NET_MESHTASTIC, ANA_MT);
    ls_inbox_msg_t a = line(LS_NODE_NET_MESHCORE, 21, ANA_MC, 0, "Ana", "a");
    ls_inbox_msg_t b = line(LS_NODE_NET_MESHTASTIC, 0x5001, ANA_MT, 0, "Ana handheld", "b");
    ls_inbox_put(&a);
    ls_inbox_put(&b);
    ls_inbox_thread_t t[LS_INBOX_THREADS];
    LS_EQ_INT(2, ls_inbox_threads(t, LS_INBOX_THREADS));
    LS_CHECK(ls_nodes_unlink(LS_NODE_NET_MESHCORE, ANA_MC));
    const int n = ls_inbox_threads(t, LS_INBOX_THREADS);
    LS_EQ_INT(3, n);
    LS_CHECK(find(t, n, LS_INBOX_T_DM, LS_NODE_NET_MESHCORE, ANA_MC, 0) > 0);
    const int k = find(t, n, LS_INBOX_T_DM, LS_NODE_NET_MESHTASTIC, ANA_MT, 0);
    LS_CHECK(k > 0);
    LS_EQ_STR("Ana handheld", t[k].name);
}

LS_CASE(the_badge_counts_both_networks)
{
    reset();
    ls_inbox_msg_t a = line(LS_NODE_NET_MESHCORE, 1, 0, 0, "x", "mc 1");
    ls_inbox_msg_t b = line(LS_NODE_NET_MESHCORE, 2, ANA_MC, 0, "Ana", "mc 2");
    ls_inbox_msg_t c = line(LS_NODE_NET_MESHTASTIC, 3, 0, 0, "y", "mt 1");
    ls_inbox_msg_t d = line(LS_NODE_NET_MESHTASTIC, 4, BEN_MT, 0, "Ben", "mt 2");
    ls_inbox_msg_t e = line(LS_NODE_NET_MESHTASTIC, 5, BEN_MT, 0, "Ben", "mt 3");
    ls_inbox_msg_t mine = line(LS_NODE_NET_MESHCORE, 6, 0, 0, "me", "sent by me");
    mine.flags |= LS_INBOX_MINE;
    mine.state = LS_INBOX_SENT;
    ls_inbox_put(&a); ls_inbox_put(&b); ls_inbox_put(&c); ls_inbox_put(&d); ls_inbox_put(&e); ls_inbox_put(&mine);
    LS_EQ_INT(5, ls_inbox_unread());
    LS_EQ_INT(2, ls_inbox_unread_net(LS_NODE_NET_MESHCORE));
    LS_EQ_INT(3, ls_inbox_unread_net(LS_NODE_NET_MESHTASTIC));
    ls_inbox_thread_t t[LS_INBOX_THREADS];
    const int n = ls_inbox_threads(t, LS_INBOX_THREADS);
    const int ben = find(t, n, LS_INBOX_T_DM, LS_NODE_NET_MESHTASTIC, BEN_MT, 0);
    LS_EQ_INT(2, t[ben].unread);
    LS_EQ_INT(2, ls_inbox_read(&t[ben]));
    LS_EQ_INT(3, ls_inbox_unread());
    LS_EQ_INT(1, ls_inbox_unread_net(LS_NODE_NET_MESHTASTIC));
    LS_EQ_INT(1, ls_inbox_seen(LS_NODE_NET_MESHTASTIC, 0, 0));
    LS_EQ_INT(0, ls_inbox_unread_net(LS_NODE_NET_MESHTASTIC));
    LS_EQ_INT(2, ls_inbox_unread());
    ls_inbox_read_all();
    LS_EQ_INT(0, ls_inbox_unread());
}

LS_CASE(a_line_arriving_in_the_open_thread_is_already_read)
{
    reset();
    ls_inbox_msg_t a = line(LS_NODE_NET_MESHTASTIC, 1, BEN_MT, 0, "Ben", "one");
    ls_inbox_put(&a);
    ls_inbox_thread_t t[LS_INBOX_THREADS];
    ls_inbox_threads(t, LS_INBOX_THREADS);
    ls_inbox_set_open(&t[1]);
    ls_inbox_read(&t[1]);
    ls_inbox_msg_t b = line(LS_NODE_NET_MESHTASTIC, 2, BEN_MT, 0, "Ben", "two");
    ls_inbox_msg_t c = line(LS_NODE_NET_MESHCORE, 3, 0, 0, "x", "elsewhere");
    ls_inbox_put(&b);
    ls_inbox_put(&c);
    LS_EQ_INT(1, ls_inbox_unread());
    ls_inbox_threads(t, LS_INBOX_THREADS);
    ls_inbox_set_open(&t[0]);
    ls_inbox_msg_t d = line(LS_NODE_NET_MESHCORE, 4, 0, 0, "x", "all is open");
    ls_inbox_put(&d);
    LS_EQ_INT(1, ls_inbox_unread());
    ls_inbox_set_open(NULL);
}

LS_CASE(a_state_update_moves_one_line)
{
    reset();
    ls_inbox_msg_t m = line(LS_NODE_NET_MESHTASTIC, 0x77, BEN_MT, 0, "me", "on my way");
    m.flags |= LS_INBOX_MINE;
    m.state = LS_INBOX_QUEUED;
    LS_CHECK(ls_inbox_put(&m));
    const uint32_t seq = ls_inbox_seq();
    m.state = LS_INBOX_SENT;
    LS_CHECK(!ls_inbox_put(&m));
    LS_CHECK(ls_inbox_seq() != seq);
    m.state = LS_INBOX_ACKED;
    LS_CHECK(!ls_inbox_put(&m));
    ls_inbox_thread_t t[LS_INBOX_THREADS];
    LS_EQ_INT(2, ls_inbox_threads(t, LS_INBOX_THREADS));
    LS_EQ_INT(1, t[1].count);
    LS_EQ_INT(0, ls_inbox_unread());
    ls_inbox_msg_t rows[2];
    LS_EQ_INT(1, ls_inbox_msgs(&t[1], rows, 2));
    LS_EQ_INT(LS_INBOX_ACKED, rows[0].state);
    ls_inbox_msg_t in = line(LS_NODE_NET_MESHTASTIC, 0x78, BEN_MT, 0, "Ben", "ok");
    ls_inbox_put(&in);
    ls_inbox_read(&t[1]);
    LS_CHECK(!ls_inbox_put(&in));
    LS_EQ_INT(0, ls_inbox_unread());
    LS_CHECK(ls_inbox_drop(LS_NODE_NET_MESHTASTIC, 0x78));
    LS_CHECK(!ls_inbox_drop(LS_NODE_NET_MESHTASTIC, 0x78));
    LS_EQ_INT(1, ls_inbox_threads(t, LS_INBOX_THREADS) - 1);
}

LS_CASE(the_ring_keeps_the_newest_64)
{
    reset();
    for (int i = 0; i < LS_INBOX_MAX + 6; i++) {
        char txt[16];
        snprintf(txt, sizeof(txt), "n%d", i);
        ls_inbox_msg_t m = line(i & 1 ? LS_NODE_NET_MESHTASTIC : LS_NODE_NET_MESHCORE, (uint32_t)(100 + i), 0, 0, "x", txt);
        ls_inbox_put(&m);
    }
    LS_EQ_INT(LS_INBOX_MAX, ls_inbox_unread());
    ls_inbox_thread_t t[LS_INBOX_THREADS];
    LS_EQ_INT(3, ls_inbox_threads(t, LS_INBOX_THREADS));
    LS_EQ_INT(LS_INBOX_MAX, t[0].count);
    ls_inbox_msg_t rows[LS_INBOX_MAX];
    LS_EQ_INT(LS_INBOX_MAX, ls_inbox_msgs(&t[0], rows, LS_INBOX_MAX));
    LS_EQ_STR("n6", rows[0].text);
    LS_EQ_STR("n69", rows[LS_INBOX_MAX - 1].text);
    ls_inbox_msg_t old = line(LS_NODE_NET_MESHCORE, 100, 0, 0, "x", "n0 again");
    LS_CHECK(ls_inbox_put(&old));
}

LS_CASE(a_reply_waits_for_the_app_then_goes)
{
    reset();
    LS_CHECK(!ls_inbox_live(LS_NODE_NET_MESHTASTIC));
    const uint32_t tok = ls_inbox_queue(LS_NODE_NET_MESHTASTIC, LS_INBOX_OUT_TEXT, BEN_MT, 0, "be right there", 0, 0);
    LS_CHECK(tok != 0);
    ls_inbox_thread_t t[LS_INBOX_THREADS];
    LS_EQ_INT(2, ls_inbox_threads(t, LS_INBOX_THREADS));
    LS_EQ_INT(LS_INBOX_T_DM, t[1].kind);
    ls_inbox_msg_t rows[2];
    LS_EQ_INT(1, ls_inbox_msgs(&t[1], rows, 2));
    LS_EQ_INT(LS_INBOX_WAITING, rows[0].state);
    LS_CHECK(rows[0].flags & LS_INBOX_MINE);
    LS_EQ_INT(0, ls_inbox_unread());
    ls_inbox_out_t o;
    LS_CHECK(!ls_inbox_take(LS_NODE_NET_MESHCORE, &o));
    LS_CHECK(ls_inbox_take(LS_NODE_NET_MESHTASTIC, &o));
    LS_EQ_UINT(tok, o.token);
    LS_EQ_UINT(BEN_MT, o.peer);
    LS_EQ_INT(LS_INBOX_OUT_TEXT, o.kind);
    LS_EQ_STR("be right there", o.text);
    LS_CHECK(ls_inbox_live(LS_NODE_NET_MESHTASTIC));
    LS_CHECK(!ls_inbox_take(LS_NODE_NET_MESHTASTIC, &o));
    LS_EQ_INT(0, ls_inbox_threads(t, LS_INBOX_THREADS));
    s_ms += LS_INBOX_LIVE_MS + 1;
    LS_CHECK(!ls_inbox_live(LS_NODE_NET_MESHTASTIC));
}

LS_CASE(a_reply_nobody_takes_fails)
{
    reset();
    ls_inbox_queue(LS_NODE_NET_MESHTASTIC, LS_INBOX_OUT_TEXT, 0, 1, "anyone?", 0, 0);
    s_ms += LS_INBOX_OUT_TTL_MS + 1;
    ls_inbox_tick();
    ls_inbox_out_t o;
    LS_CHECK(!ls_inbox_take(LS_NODE_NET_MESHTASTIC, &o));
    ls_inbox_thread_t t[LS_INBOX_THREADS];
    LS_EQ_INT(2, ls_inbox_threads(t, LS_INBOX_THREADS));
    ls_inbox_msg_t rows[2];
    LS_EQ_INT(1, ls_inbox_msgs(&t[1], rows, 2));
    LS_EQ_INT(LS_INBOX_FAILED, rows[0].state);
}

LS_CASE(the_outbox_is_bounded_and_positions_leave_no_line)
{
    reset();
    for (int i = 0; i < LS_INBOX_OUT; i++)
        LS_CHECK(ls_inbox_queue(LS_NODE_NET_MESHTASTIC, LS_INBOX_OUT_TEXT, 0, 0, "x", 0, 0) != 0);
    LS_EQ_UINT(0, ls_inbox_queue(LS_NODE_NET_MESHTASTIC, LS_INBOX_OUT_TEXT, 0, 0, "y", 0, 0));
    ls_inbox_out_t o;
    for (int i = 0; i < LS_INBOX_OUT; i++) LS_CHECK(ls_inbox_take(LS_NODE_NET_MESHTASTIC, &o));
    LS_CHECK(ls_inbox_queue(LS_NODE_NET_MESHTASTIC, LS_INBOX_OUT_POS, 0, 0, "", 28.5955, -81.2583) != 0);
    ls_inbox_thread_t t[LS_INBOX_THREADS];
    LS_EQ_INT(0, ls_inbox_threads(t, LS_INBOX_THREADS));
    LS_CHECK(ls_inbox_take(LS_NODE_NET_MESHTASTIC, &o));
    LS_EQ_INT(LS_INBOX_OUT_POS, o.kind);
    LS_NEAR(28.5955, o.lat, 1e-9);
    LS_NEAR(-81.2583, o.lon, 1e-9);
    LS_EQ_UINT(0, ls_inbox_queue(LS_NODE_NET_MESHTASTIC, LS_INBOX_OUT_TEXT, 0, 0, "", 0, 0));
}

LS_CASE(bad_lines_are_refused)
{
    reset();
    ls_inbox_msg_t m = line(0, 1, 0, 0, "x", "no network");
    LS_CHECK(!ls_inbox_put(&m));
    m = line(LS_NODE_NET_MESHTASTIC, 1, 0, 0, "x", "");
    LS_CHECK(!ls_inbox_put(&m));
    LS_CHECK(!ls_inbox_put(NULL));
    LS_EQ_INT(0, ls_inbox_unread());
    LS_EQ_INT(0, ls_inbox_threads(NULL, 4));
}

LS_CASE(spanish_lines_translate_on_both_networks)
{
    reset();
    LS_EQ_INT(1, lap_xlate_ready());
    ls_inbox_msg_t m = line(LS_NODE_NET_MESHCORE, 1, ANA_MC, 0, "ANA", "estoy en la plaza");
    LS_CHECK(ls_inbox_put(&m));
    m = line(LS_NODE_NET_MESHTASTIC, 2, BEN_MT, 0, "BEN", "estoy en la plaza");
    LS_CHECK(ls_inbox_put(&m));
    m = line(LS_NODE_NET_MESHTASTIC, 3, BEN_MT, 0, "BEN", "I'm at the plaza");
    LS_CHECK(ls_inbox_put(&m));
    ls_inbox_thread_t t[LS_INBOX_THREADS];
    LS_CHECK(ls_inbox_threads(t, LS_INBOX_THREADS) > 0);
    LS_EQ_INT(LS_INBOX_T_ALL, t[0].kind);
    ls_inbox_msg_t got[8];
    const int n = ls_inbox_msgs(&t[0], got, 8);
    LS_EQ_INT(3, n);
    int done = 0;
    for (int i = 0; i < n; i++) {
        char out[160];
        int lang = -1;
        const int k = lap_xlate_gist(got[i].text, MT_LANG_BIT(MT_LANG_ES), out, sizeof(out), &lang);
        if (got[i].id == 3) {
            LS_EQ_INT(0, k);
            LS_EQ_STR(out, "");
            continue;
        }
        LS_CHECK(k > 0);
        LS_EQ_INT(MT_LANG_ES, lang);
        LS_EQ_STR(out, "I am in the square");
        done |= 1 << (got[i].net - 1);
    }
    LS_EQ_INT(3, done);
}

static void *read_lang(const char *code, size_t *len)
{
    char path[512];
    snprintf(path, sizeof(path), "%s/%s.bin", MT_LANG_DIR, code);
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    const long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    void *b = n > 0 ? malloc((size_t)n) : NULL;
    if (b && fread(b, 1, (size_t)n, f) != (size_t)n) { free(b); b = NULL; }
    fclose(f);
    *len = b ? (size_t)n : 0;
    return b;
}

LS_CASE(attached_language_data_is_copied_and_the_caller_may_free_it)
{
    reset();
    size_t len = 0;
    void *b = read_lang("pt", &len);
    LS_CHECK_MSG(b != NULL, "pt.bin missing in %s", MT_LANG_DIR);
    if (!b) return;
    LS_EQ_INT(0, lap_xlate_lang_attach(MT_LANG_PT, b, len));
    memset(b, 0xA5, len);
    free(b);
    LS_EQ_INT(1, lap_xlate_lang_ready(MT_LANG_PT));
    ls_inbox_msg_t m = line(LS_NODE_NET_MESHCORE, 9, 0, 0, "ANA", "Oi, tudo bem?");
    LS_CHECK(ls_inbox_put(&m));
    char out[160];
    int lang = 0;
    LS_CHECK(lap_xlate_gist(m.text, MT_LANG_BIT(MT_LANG_ES) | MT_LANG_BIT(MT_LANG_PT), out, sizeof(out), &lang) > 0);
    LS_EQ_INT(MT_LANG_PT, lang);
    LS_EQ_STR(out, "Hi, how are you?");
    lap_xlate_lang_detach(MT_LANG_PT);
    LS_EQ_INT(0, lap_xlate_lang_ready(MT_LANG_PT));
    LS_EQ_INT(0, lap_xlate_gist(m.text, MT_LANG_BIT(MT_LANG_PT), out, sizeof(out), &lang));
    LS_CHECK(lap_xlate_lang_attach(MT_LANG_PT, "not a language file", 20) < 0);
    LS_EQ_STR(lap_xlate_lang_code(MT_LANG_PT), "pt");
    LS_EQ_STR(lap_xlate_lang_name(MT_LANG_ES), "SPANISH");
    LS_EQ_INT(MT_LANG_UK, lap_xlate_lang_from_code("uk"));
    LS_CHECK(lap_xlate_phrase_count() > 40);
    LS_CHECK(lap_xlate_phrase(0, MT_LANG_EN)[0] != 0);
    LS_CHECK(lap_xlate_phrase_category(0)[0] != 0);
}
