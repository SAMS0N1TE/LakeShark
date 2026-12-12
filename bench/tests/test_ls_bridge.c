#include "ls_test.h"
#include "ls_bridge.h"
#include "ls_bridge_region.h"

#include <stdio.h>
#include <string.h>

static const lsb_link_t US_MT = { .bw_hz = 250000, .sf = 11, .cr = 5, .preamble = 16, .duty_pct = 100,
                                  .max_text = 199, .overhead = 22, .tx_on = true };
static const lsb_link_t US_MC = { .bw_hz = 250000, .sf = 10, .cr = 5, .preamble = 16, .duty_pct = 100,
                                  .max_text = 150, .overhead = 30, .tx_on = true };

static void ready(lsb_t *b)
{
    lsb_init(b);
    lsb_link(b, LSB_MT, &US_MT);
    lsb_link(b, LSB_MC, &US_MC);
    LS_CHECK(lsb_pair(b, 0, 0, true));
    LS_CHECK(lsb_arm(b, true, 0) == NULL);
}

static lsb_verdict_t offer(lsb_t *b, int net, uint8_t chan, const char *from, const char *text, uint32_t now,
                           lsb_out_t *out)
{
    const lsb_in_t in = { .net = (uint8_t)net, .chan = chan, .from = from, .text = text };
    return lsb_offer(b, &in, now, out);
}

LS_CASE(the_bridge_is_off_until_armed_and_never_starts_armed)
{
    lsb_t b;
    lsb_init(&b);
    LS_CHECK(!b.armed);
    lsb_out_t o;
    LS_EQ_INT(LSB_OFF, offer(&b, LSB_MT, 0, "bob", "hi", 0, &o));
    LS_EQ_STR("pair a channel first", lsb_arm(&b, true, 0));
    LS_CHECK(lsb_pair(&b, 2, 1, true));
    LS_EQ_STR("MeshCore TX is off", lsb_arm(&b, true, 0));
    lsb_link(&b, LSB_MC, &US_MC);
    LS_EQ_STR("MESHTASTIC TX is off", lsb_arm(&b, true, 0));
    lsb_link(&b, LSB_MT, &US_MT);
    LS_CHECK(lsb_arm(&b, true, 0) == NULL);
    LS_CHECK(b.armed);
    lsb_link_t off = US_MC;
    off.tx_on = false;
    lsb_link(&b, LSB_MC, &off);
    LS_CHECK(!b.armed);
    LS_EQ_INT(LSB_OFF, offer(&b, LSB_MT, 2, "bob", "hi", 0, &o));
    lsb_link(&b, LSB_MC, &US_MC);
    LS_CHECK(!b.armed);
    LS_CHECK(lsb_arm(&b, true, 0) == NULL);
    LS_CHECK(lsb_pair(&b, 2, 1, false));
    LS_CHECK(!b.armed);
}

LS_CASE(only_the_paired_channels_cross_and_never_a_dm)
{
    lsb_t b;
    lsb_init(&b);
    lsb_link(&b, LSB_MT, &US_MT);
    lsb_link(&b, LSB_MC, &US_MC);
    LS_CHECK(lsb_pair(&b, 2, 1, true));
    LS_CHECK(lsb_pair(&b, 2, 1, true));
    LS_EQ_INT(1, b.npair);
    LS_CHECK(!lsb_pair(&b, 2, 3, true));
    LS_CHECK(!lsb_pair(&b, 0, 1, true));
    LS_CHECK(lsb_arm(&b, true, 0) == NULL);
    lsb_out_t o;
    memset(&o, 0, sizeof(o));
    LS_EQ_INT(LSB_RELAY, offer(&b, LSB_MT, 2, "bob", "to the other side", 0, &o));
    LS_EQ_INT(LSB_MC, o.net);
    LS_EQ_INT(1, o.chan);
    LS_EQ_INT(LSB_RELAY, offer(&b, LSB_MC, 1, "alice", "and back", 0, &o));
    LS_EQ_INT(LSB_MT, o.net);
    LS_EQ_INT(2, o.chan);
    LS_EQ_INT(LSB_SKIP, offer(&b, LSB_MT, 0, "bob", "primary channel", 0, &o));
    LS_EQ_INT(LSB_SKIP, offer(&b, LSB_MC, 0, "alice", "public channel", 0, &o));
    LS_EQ_INT(LSB_SKIP, offer(&b, LSB_MT, 1, "bob", "channel 1", 0, &o));
    const lsb_in_t dm = { .net = LSB_MT, .dm = true, .chan = 2, .from = "bob", .text = "just you" };
    LS_EQ_INT(LSB_SKIP, lsb_offer(&b, &dm, 0, &o));
    const lsb_in_t mine = { .net = LSB_MC, .mine = true, .chan = 1, .from = "me", .text = "my own line" };
    LS_EQ_INT(LSB_SKIP, lsb_offer(&b, &mine, 0, &o));
    LS_EQ_INT(2, (int)(b.n.relayed[0] + b.n.relayed[1]));
    LS_EQ_INT(0, (int)(b.n.dropped[0] + b.n.dropped[1]));
    for (int i = 0; i < LSB_PAIRS - 1; i++) LS_CHECK(lsb_pair(&b, (uint8_t)(10 + i), (uint8_t)(10 + i), true));
    LS_CHECK(!lsb_pair(&b, 20, 20, true));
    uint8_t to = 99;
    LS_CHECK(lsb_paired(&b, LSB_MT, 11, &to));
    LS_EQ_INT(11, to);
    LS_CHECK(lsb_pair(&b, 11, 11, false));
    LS_CHECK(!lsb_paired(&b, LSB_MT, 11, NULL));
    LS_CHECK(lsb_paired(&b, LSB_MT, 12, NULL));
}

LS_CASE(relayed_text_carries_the_network_and_the_writer)
{
    char out[LSB_TEXT];
    LS_EQ_INT(13, lsb_tag(out, sizeof(out), LSB_MC, "alice", "hi"));
    LS_EQ_STR("[MC alice] hi", out);
    lsb_tag(out, sizeof(out), LSB_MT, "bob", "text");
    LS_EQ_STR("[MT bob] text", out);
    lsb_tag(out, sizeof(out), LSB_MT, "", "who");
    LS_EQ_STR("[MT ?] who", out);
    lsb_tag(out, sizeof(out), LSB_MT, "  [x]  y  ", "z");
    LS_EQ_STR("[MT (x) y] z", out);
    lsb_tag(out, sizeof(out), LSB_MC, "a very long node name here", "t");
    LS_EQ_STR("[MC a very long] t", out);
    lsb_tag(out, 24, LSB_MC, "al", "0123456789abcdef");
    LS_EQ_STR("[MC al] 0123456789ab...", out);
    LS_EQ_INT(23, (int)strlen(out));
    lsb_tag(out, 15, LSB_MT, "b", "\xc3\xa9\xc3\xa9\xc3\xa9\xc3\xa9");
    LS_EQ_STR("[MT b] \xc3\xa9\xc3\xa9...", out);
    lsb_tag(out, 40, LSB_MC, "b\xc3\xa9\xc3\xa9\xc3\xa9\xc3\xa9\xc3\xa9\xc3\xa9", "x");
    LS_EQ_STR("[MC b\xc3\xa9\xc3\xa9\xc3\xa9\xc3\xa9\xc3\xa9] x", out);
    LS_EQ_INT(0, lsb_tag(out, 12, LSB_MC, "a long name", "x"));
    LS_EQ_STR("", out);

    int net = -1;
    char who[32];
    const char *rest = lsb_tagged("[MC alice] hi", &net, who, sizeof(who));
    LS_CHECK(rest && !strcmp(rest, "hi"));
    LS_EQ_INT(LSB_MC, net);
    LS_EQ_STR("alice", who);
    rest = lsb_tagged("  [MT bob] text", &net, who, sizeof(who));
    LS_CHECK(rest && !strcmp(rest, "text"));
    LS_EQ_INT(LSB_MT, net);
    rest = lsb_tagged("brA: [MT bob] text", &net, who, sizeof(who));
    LS_CHECK(rest && !strcmp(rest, "text"));
    LS_CHECK(!lsb_tagged("[MX bob] text", NULL, NULL, 0));
    LS_CHECK(!lsb_tagged("[MCbob] text", NULL, NULL, 0));
    LS_CHECK(!lsb_tagged("[MC bob]text", NULL, NULL, 0));
    LS_CHECK(!lsb_tagged("[MC ] text", NULL, NULL, 0));
    LS_CHECK(!lsb_tagged("hello [MC bob] text", NULL, NULL, 0));
    LS_CHECK(!lsb_tagged("a name that is much longer than thirty-two: [MC bob] x", NULL, NULL, 0));
}

LS_CASE(a_line_that_already_carries_the_tag_is_never_relayed)
{
    lsb_t b;
    ready(&b);
    lsb_out_t o;
    LS_EQ_INT(LSB_DROP_TAG, offer(&b, LSB_MT, 0, "brB", "[MC alice] hi", 0, &o));
    LS_EQ_INT(LSB_DROP_TAG, offer(&b, LSB_MC, 0, "brB", "[MT bob] yo", 0, &o));
    LS_EQ_INT(LSB_DROP_TAG, offer(&b, LSB_MC, 0, "carol", "[MC carol] I typed it myself", 0, &o));
    LS_EQ_INT(3, (int)(b.n.dropped[0] + b.n.dropped[1]));
    LS_EQ_INT(0, (int)(b.n.relayed[0] + b.n.relayed[1]));
    LS_EQ_INT(LSB_DROP_SEEN, offer(&b, LSB_MC, 0, "alice", "hi", 1000, &o));
    LS_EQ_INT(LSB_RELAY, offer(&b, LSB_MT, 0, "alice", "hi", 1000, &o));
}

LS_CASE(the_same_line_twice_inside_the_window_goes_once)
{
    lsb_t b;
    ready(&b);
    lsb_out_t o;
    LS_EQ_INT(LSB_RELAY, offer(&b, LSB_MC, 0, "alice", "hi", 0, &o));
    LS_EQ_INT(LSB_DROP_SEEN, offer(&b, LSB_MC, 0, "alice", "hi", 2000, &o));
    LS_EQ_INT(LSB_RELAY, offer(&b, LSB_MC, 0, "dave", "hi", 30000, &o));
    LS_EQ_INT(LSB_RELAY, offer(&b, LSB_MC, 0, "alice", "hi again", 60000, &o));
    LS_EQ_INT(LSB_DROP_SEEN, offer(&b, LSB_MC, 0, "alice", "hi", b.lim.seen_ms - 1, &o));
    LS_EQ_INT(LSB_RELAY, offer(&b, LSB_MC, 0, "alice", "hi", 2 * b.lim.seen_ms + 5000, &o));
    LS_CHECK(lsb_hash(LSB_MC, "ab", "c") != lsb_hash(LSB_MC, "a", "bc"));
    LS_CHECK(lsb_hash(LSB_MC, "a", "b") != lsb_hash(LSB_MT, "a", "b"));
}

typedef struct {
    uint8_t net, chan;
    int by, orig;
    char from[16];
    char text[LSB_TEXT];
} frame_t;

typedef struct {
    lsb_t b;
    char name[8];
    bool hears[2];
} bridge_t;

#define QMAX 4096

static int run_world(bridge_t *br, int nb, frame_t *q, int qn, int dup, int (*per)[64], int *relays)
{
    int head = 0, steps = 0;
    uint32_t now = 1000;
    *relays = 0;
    while (head < qn && steps < 100000) {
        const frame_t f = q[head++];
        for (int r = 0; r < dup; r++)
            for (int i = 0; i < nb; i++) {
                if (f.by < 0 && !br[i].hears[f.net]) continue;
                const lsb_in_t in = { .net = f.net, .chan = f.chan, .mine = f.by == i, .from = f.from, .text = f.text };
                lsb_out_t o;
                steps++;
                if (lsb_offer(&br[i].b, &in, now, &o) != LSB_RELAY) continue;
                (*relays)++;
                per[i][f.orig]++;
                LS_CHECK(qn < QMAX);
                if (qn >= QMAX) return -1;
                frame_t *n = &q[qn++];
                n->net = o.net;
                n->chan = o.chan;
                n->by = i;
                n->orig = f.orig;
                snprintf(n->from, sizeof(n->from), "%s", br[i].name);
                snprintf(n->text, sizeof(n->text), "%s", o.text);
                int tags = 0;
                for (const char *t = o.text; (t = strstr(t, "[M")); t++) tags++;
                LS_EQ_INT(1, tags);
            }
        now += 700;
    }
    return head == qn ? qn : -1;
}

static void open_bridge(bridge_t *br, const char *name, uint8_t mt, uint8_t mc)
{
    lsb_init(&br->b);
    br->b.lim.burst = 255;
    br->b.lim.refill_ms = 0;
    br->b.lim.duty_share_pct = 100;
    lsb_link(&br->b, LSB_MT, &US_MT);
    lsb_link(&br->b, LSB_MC, &US_MC);
    LS_CHECK(lsb_pair(&br->b, mt, mc, true));
    LS_CHECK(lsb_arm(&br->b, true, 0) == NULL);
    snprintf(br->name, sizeof(br->name), "%s", name);
    br->hears[0] = br->hears[1] = true;
}

LS_CASE(two_bridges_in_range_of_each_other_do_not_storm)
{
    static bridge_t br[2];
    static frame_t q[QMAX];
    static int per[2][64];
    memset(per, 0, sizeof(per));
    open_bridge(&br[0], "brA", 0, 0);
    open_bridge(&br[1], "brB", 0, 0);
    q[0] = (frame_t){ .net = LSB_MC, .chan = 0, .by = -1, .orig = 0, .from = "alice", .text = "hello both" };
    q[1] = (frame_t){ .net = LSB_MT, .chan = 0, .by = -1, .orig = 1, .from = "bob", .text = "hello back" };
    int relays = 0;
    const int frames = run_world(br, 2, q, 2, 3, per, &relays);
    LS_CHECK(frames > 0);
    LS_CHECK(relays <= 4);
    for (int i = 0; i < 2; i++)
        for (int m = 0; m < 2; m++) LS_CHECK(per[i][m] <= 1);
    ls_note("2 bridges, 2 lines, 3 copies of each frame: %d relays, %d frames", relays, frames);

    memset(per, 0, sizeof(per));
    open_bridge(&br[0], "brA", 0, 0);
    open_bridge(&br[1], "brB", 0, 0);
    br[1].hears[LSB_MC] = false;
    q[0] = (frame_t){ .net = LSB_MC, .chan = 0, .by = -1, .orig = 0, .from = "alice", .text = "only A hears me" };
    LS_CHECK(run_world(br, 2, q, 1, 1, per, &relays) > 0);
    LS_EQ_INT(1, relays);
    LS_EQ_INT(1, per[0][0]);
    LS_EQ_INT(0, per[1][0]);
    LS_EQ_INT(1, (int)br[1].b.n.dropped[LSB_MT]);
}

LS_CASE(three_bridges_with_crossed_pairs_stay_one_hop)
{
    static bridge_t br[3];
    static frame_t q[QMAX];
    static int per[3][64];
    memset(per, 0, sizeof(per));
    open_bridge(&br[0], "brA", 0, 0);
    open_bridge(&br[1], "brB", 0, 1);
    open_bridge(&br[2], "brC", 1, 0);
    LS_CHECK(lsb_pair(&br[2].b, 2, 1, true));
    ls_rng_t rng;
    ls_rng_seed(&rng, 0xB41D6E);
    const int n = 40;
    for (int m = 0; m < n; m++) {
        frame_t *f = &q[m];
        f->net = (uint8_t)(ls_rng_u32(&rng) & 1);
        f->chan = (uint8_t)(ls_rng_u32(&rng) % 3);
        f->by = -1;
        f->orig = m;
        snprintf(f->from, sizeof(f->from), "p%u", ls_rng_u32(&rng) % 7);
        snprintf(f->text, sizeof(f->text), "line %d", m);
    }
    int relays = 0;
    const int frames = run_world(br, 3, q, n, 3, per, &relays);
    LS_CHECK(frames > 0);
    LS_CHECK(relays <= 3 * n);
    for (int i = 0; i < 3; i++)
        for (int m = 0; m < n; m++) LS_CHECK_MSG(per[i][m] <= 1, "bridge %d relayed line %d %d times", i, m, per[i][m]);
    ls_note("3 bridges, %d lines: %d relays, %d frames on air", n, relays, frames);
}

LS_CASE(a_flood_holds_at_the_burst_and_the_refill)
{
    lsb_t b;
    ready(&b);
    lsb_out_t o;
    int relayed = 0, limited = 0;
    for (int m = 0; m < 1000; m++) {
        char who[16], text[32];
        snprintf(who, sizeof(who), "n%d", m);
        snprintf(text, sizeof(text), "flood %d", m);
        const uint32_t now = (uint32_t)m * 600u;
        const lsb_verdict_t v = offer(&b, LSB_MT, 0, who, text, now, &o);
        if (v == LSB_RELAY) relayed++;
        else if (v == LSB_LIMIT_RATE) limited++;
        LS_CHECK(v == LSB_RELAY || v == LSB_LIMIT_RATE);
        LS_CHECK_MSG(relayed <= b.lim.burst + (int)(now / b.lim.refill_ms), "%d relays by %u ms", relayed, now);
        if (m == 500) LS_EQ_INT(LSB_RELAY, offer(&b, LSB_MC, 0, "alice", "the other way still goes", now, &o));
    }
    const int cap = b.lim.burst + (int)(999u * 600u / b.lim.refill_ms);
    LS_CHECK(relayed >= cap - 1 && relayed <= cap);
    LS_EQ_INT(relayed, (int)b.n.relayed[LSB_MT]);
    LS_EQ_INT(limited, (int)b.n.limited[LSB_MT]);
    LS_EQ_INT(1000, relayed + limited);
    LS_EQ_INT(1, (int)b.n.relayed[LSB_MC]);
    LS_EQ_INT(0, (int)b.n.limited[LSB_MC]);
    ls_note("1000 lines in 10 minutes: %d relayed, %d limited", relayed, limited);
}

LS_CASE(the_region_duty_cycle_caps_the_airtime_in_any_hour)
{
    LS_EQ_INT(10, lsb_region_duty_at_khz(869525));
    LS_EQ_INT(1, lsb_region_duty_at_khz(868300));
    LS_EQ_INT(100, lsb_region_duty_at_khz(906875));
    LS_EQ_INT(10, lsb_region_duty_at_khz(921000));
    LS_EQ_INT(100, lsb_region_duty_at_khz(144000));

    lsb_t b;
    lsb_init(&b);
    b.lim.burst = 255;
    b.lim.refill_ms = 0;
    lsb_link_t eu = { .bw_hz = 125000, .sf = 12, .cr = 8, .preamble = 16, .duty_pct = lsb_region_duty_at_khz(869525),
                      .max_text = 150, .overhead = 30, .tx_on = true };
    lsb_link(&b, LSB_MC, &eu);
    lsb_link(&b, LSB_MT, &US_MT);
    LS_CHECK(lsb_pair(&b, 0, 0, true));
    LS_CHECK(lsb_arm(&b, true, 0) == NULL);
    const uint32_t budget = lsb_budget_ms(&b, LSB_MC);
    LS_EQ_UINT(180000u, budget);
    static uint32_t at[4096], air[4096];
    int n = 0, duty = 0, after = 0;
    for (int m = 0; m < 3600; m++) {
        const uint32_t now = (uint32_t)m * 3000u;
        char who[16], text[64];
        snprintf(who, sizeof(who), "n%d", m);
        snprintf(text, sizeof(text), "a line of forty characters or so #%d", m);
        lsb_out_t o;
        const lsb_verdict_t v = offer(&b, LSB_MT, 0, who, text, now, &o);
        if (v == LSB_LIMIT_DUTY) duty++;
        if (v != LSB_RELAY) continue;
        LS_CHECK(o.airtime_ms > 1000);
        at[n] = now;
        air[n] = o.airtime_ms;
        n++;
        if (now > 3600000u) after++;
        uint32_t sum = 0;
        for (int k = 0; k < n; k++)
            if (now - at[k] < 3600000u) sum += air[k];
        LS_CHECK_MSG(sum <= budget, "%u ms in the hour to %u ms", sum, now);
        LS_CHECK(lsb_used_ms(&b, LSB_MC, now) <= budget);
    }
    LS_CHECK(duty > 0);
    LS_CHECK(after > 0);
    ls_note("EU_868 at SF12: %d relays in 3 hours, %d held for duty", n, duty);

    lsb_init(&b);
    b.lim.burst = 255;
    b.lim.refill_ms = 0;
    eu.duty_pct = lsb_region_duty_at_khz(868300);
    lsb_link(&b, LSB_MC, &eu);
    lsb_link(&b, LSB_MT, &US_MT);
    LS_CHECK(lsb_pair(&b, 0, 0, true));
    LS_CHECK(lsb_arm(&b, true, 0) == NULL);
    LS_EQ_UINT(18000u, lsb_budget_ms(&b, LSB_MC));
}

LS_CASE(a_send_that_never_left_gives_its_token_and_airtime_back)
{
    lsb_t b;
    ready(&b);
    lsb_out_t o[3];
    for (int i = 0; i < 3; i++) {
        char t[8];
        snprintf(t, sizeof(t), "t%d", i);
        LS_EQ_INT(LSB_RELAY, offer(&b, LSB_MT, 0, "bob", t, 0, &o[i]));
    }
    lsb_out_t x;
    LS_EQ_INT(LSB_LIMIT_RATE, offer(&b, LSB_MT, 0, "bob", "t3", 0, &x));
    const uint32_t used = lsb_used_ms(&b, LSB_MC, 0);
    LS_CHECK(used >= 3 * o[0].airtime_ms - 3);
    lsb_unsent(&b, &o[2], 0);
    LS_EQ_UINT(used - o[2].airtime_ms, lsb_used_ms(&b, LSB_MC, 0));
    LS_EQ_INT(2, (int)b.n.relayed[LSB_MT]);
    LS_EQ_INT(1, (int)b.n.dropped[LSB_MT]);
    LS_EQ_INT(LSB_RELAY, offer(&b, LSB_MT, 0, "bob", "t4", 0, &x));
}

LS_CASE(arming_again_clears_the_counters_and_fills_the_buckets)
{
    lsb_t b;
    ready(&b);
    lsb_out_t o;
    for (int i = 0; i < 5; i++) {
        char t[8];
        snprintf(t, sizeof(t), "x%d", i);
        offer(&b, LSB_MC, 0, "alice", t, 0, &o);
    }
    LS_EQ_INT(3, (int)b.n.relayed[LSB_MC]);
    LS_EQ_INT(2, (int)b.n.limited[LSB_MC]);
    LS_CHECK(lsb_arm(&b, true, 0) == NULL);
    LS_EQ_INT(3, (int)b.n.relayed[LSB_MC]);
    lsb_arm(&b, false, 0);
    LS_CHECK(lsb_arm(&b, true, 1000) == NULL);
    LS_EQ_INT(0, (int)b.n.relayed[LSB_MC]);
    LS_EQ_INT(0, (int)b.n.limited[LSB_MC]);
    LS_EQ_INT(LSB_RELAY, offer(&b, LSB_MC, 0, "alice", "y", 1000, &o));
    LS_EQ_STR("relayed", lsb_verdict_name(LSB_RELAY));
    LS_EQ_STR("limited: duty", lsb_verdict_name(LSB_LIMIT_DUTY));
}
