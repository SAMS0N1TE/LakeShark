/* The 802.15.4 watcher against frames built byte by byte as a Zigbee home
   network, a Thread one and a damaged one send them. */
#include "ls_test.h"
#include "ls_zb_watch.h"
#include "../tools/zb_make.h"
#include <math.h>
#include <string.h>

static ls_zb_watch_t W;
static zb_bytes_t B;
#define PAN 0x1a62
#define EXT 0x00124b0011223344ULL
static void feed(uint32_t ms, int ch, int dbm) { ls_zb_feed(&W, ms, (uint8_t)ch, dbm, ls_154_fcs_ok(B.p, B.n), B.p, B.n); }
static const ls_zb_dev_t *dev(const ls_zb_net_t *n, uint64_t a) { for (int i = 0; i < n->ndev; i++) if (n->dev[i].addr == a) return &n->dev[i]; return NULL; }
static const char *field(const ls_zb_frame_t *f, const char *name)
{
    static ls_zb_field_t r[24];
    const int n = ls_zb_explain(f, r, 24);
    for (int i = 0; i < n; i++) if (!strcmp(r[i].name, name)) return r[i].value;
    return "";
}

LS_CASE(roles_come_from_what_each_device_does)
{
    ls_zb_reset(&W);
    zb_packet(&B, 1, PAN, 0x4a1c, 0x0000, 0x9f03, 0x0000, 30, 0, 100, 12); feed(1000, 15, -50);   /* hub to a lamp, first hop */
    zb_packet(&B, 2, PAN, 0x9f03, 0x4a1c, 0x9f03, 0x0000, 29, 0, 100, 12); feed(1010, 15, -61);   /* 4a1c passes it on */
    zb_poll(&B, 3, PAN, 0x4a1c, 0xb207); feed(1100, 15, -70);                                      /* a sleeping sensor asks */
    zb_ack(&B, 3); feed(1101, 15, -60);
    LS_CHECK(W.nnet == 1 && W.total == 4 && W.bad == 0);
    const ls_zb_net_t *n = &W.net[0];
    LS_CHECK(n->pan == PAN && n->ch == 15 && n->zigbee && n->sealed && !n->open_seen);
    LS_CHECK(n->ndev == 4 && n->frames == 3 && n->best_dbm == -50);
    LS_CHECK(dev(n, 0)->role == LS_ZB_COORDINATOR);
    LS_CHECK(dev(n, 0x4a1c)->role == LS_ZB_ROUTER);
    LS_CHECK(dev(n, 0xb207)->role == LS_ZB_END);
    LS_CHECK(dev(n, 0x9f03)->role == LS_ZB_UNKNOWN && !dev(n, 0x9f03)->heard);
    LS_CHECK(dev(n, 0)->frames == 1 && dev(n, 0)->dbm == -50 && dev(n, 0x4a1c)->dbm == -61);
    /* the same packet over two hops is one conversation, hub to lamp; the ask is another */
    LS_CHECK(n->nlink == 2);
    LS_CHECK(n->dev[n->link[0].a].addr == 0 && n->dev[n->link[0].b].addr == 0x9f03 && n->link[0].frames == 2);
    LS_CHECK(!strcmp(ls_zb_role_name(LS_ZB_END), "end device"));
}

LS_CASE(a_beacon_names_the_network_and_says_if_it_is_open)
{
    ls_zb_reset(&W);
    zb_beacon(&B, 9, PAN, 0x4a1c, 0, 1, 1, EXT); feed(5, 15, -66);
    const ls_zb_net_t *n = &W.net[0];
    LS_CHECK(W.nnet == 1 && n->beacon && n->joinable && n->zigbee && n->profile == 2 && n->ext_pan == EXT);
    LS_CHECK(dev(n, 0x4a1c)->role == LS_ZB_ROUTER);
    LS_CHECK(!strcmp(field(ls_zb_back(&W, 0), "JOINING"), "open: devices may join"));
    LS_CHECK(!strcmp(field(ls_zb_back(&W, 0), "ZIGBEE"), "PRO, 1 hops from the hub"));
    LS_CHECK(!strcmp(field(ls_zb_back(&W, 0), "LONG NAME"), "00124B0011223344"));
    zb_beacon(&B, 10, PAN, 0x0000, 1, 0, 0, EXT); feed(9, 15, -50);
    LS_CHECK(!n->joinable && dev(n, 0)->role == LS_ZB_COORDINATOR);
}

LS_CASE(a_frame_is_said_in_words)
{
    char t[64];
    ls_zb_reset(&W);
    zb_packet(&B, 2, PAN, 0x9f03, 0x4a1c, 0x9f03, 0x0000, 29, EXT, 70000, 12); feed(1, 15, -61);
    const ls_zb_frame_t *f = ls_zb_back(&W, 0);
    LS_CHECK(!strcmp(field(f, "WHAT"), "data, encrypted") && !strcmp(field(f, "NETWORK"), "1A62"));
    LS_CHECK(!strcmp(field(f, "SENT BY"), "4A1C") && !strcmp(field(f, "TO"), "9F03, wants an answer"));
    LS_CHECK(!strcmp(field(f, "MADE BY"), "0000, passed on") && !strcmp(field(f, "HOPS LEFT"), "29"));
    LS_CHECK_MSG(!strcmp(field(f, "SEAL"), "counter 70000"), "%s", field(f, "SEAL"));
    LS_CHECK(dev(&W.net[0], 0)->ext == EXT);
    ls_zb_line(f, t, sizeof(t));
    LS_CHECK_MSG(!strcmp(t, "0000 > 9F03  data, encrypted"), "%s", t);
    zb_poll(&B, 3, PAN, 0x4a1c, 0xb207); feed(2, 15, -70);
    ls_zb_line(ls_zb_back(&W, 0), t, sizeof(t));
    LS_CHECK_MSG(!strcmp(t, "B207 > 4A1C  asks its parent for data"), "%s", t);
    zb_ack(&B, 3); feed(3, 15, -70);
    LS_CHECK(!strcmp(field(ls_zb_back(&W, 0), "ANSWERS"), "frame number 3"));
}

LS_CASE(thread_is_not_called_zigbee_and_damage_is_not_decoded)
{
    ls_zb_reset(&W);
    zb_sealed_mac(&B, 4, 0xface, 0x1111222233334444ULL, 0x5555666677778888ULL, 30); feed(1, 25, -80);
    LS_CHECK(W.nnet == 1 && !W.net[0].zigbee && W.net[0].sealed && W.net[0].ndev == 2 && W.net[0].nlink == 1);
    B.p[6] ^= 4; feed(2, 25, -90);
    LS_CHECK(W.bad == 1 && W.nnet == 1 && W.net[0].frames == 1 && !ls_zb_back(&W, 0)->parsed);
    LS_CHECK(!strcmp(field(ls_zb_back(&W, 0), "WHAT"), "damaged"));
    LS_CHECK(W.chan[14].frames == 2 && W.chan[14].bad == 1);
    /* cut short anywhere, whatever the checksum claims, nothing reads past the end */
    zb_beacon(&B, 9, PAN, 0x4a1c, 0, 1, 1, EXT);
    for (size_t k = 0; k <= B.n; k++) { ls_zb_feed(&W, 3, 15, -60, true, B.p, k); (void)field(ls_zb_back(&W, 0), "WHAT"); }
    zb_packet(&B, 2, PAN, 0x9f03, 0x4a1c, 0x9f03, 0x0000, 29, EXT, 70000, 12);
    B.p[10] |= 4;                                                    /* claims a source route */
    for (size_t k = 0; k <= B.n; k++) { ls_zb_feed(&W, 3, 15, -60, true, B.p, k); (void)field(ls_zb_back(&W, 0), "WHAT"); }
}

LS_CASE(air_time_and_the_share_of_it_used)
{
    ls_zb_reset(&W);
    LS_CHECK(ls_zb_air_us(127) == 4256 && ls_zb_air_us(5) == 352);        /* the standard's 4.256 ms and 352 us */
    LS_CHECK(ls_zb_busy(&W.chan[4]) < 0);
    ls_zb_listened(&W, 15, 1000);
    LS_NEAR(ls_zb_busy(&W.chan[4]), 0, 1e-6);
    zb_packet(&B, 2, PAN, 0x9f03, 0x4a1c, 0x9f03, 0x0000, 29, 0, 7, 12);
    for (int i = 0; i < 50; i++) feed((uint32_t)i * 20, 15, -61);
    LS_NEAR(ls_zb_busy(&W.chan[4]), 50 * ls_zb_air_us(B.n) / 10000.0, 0.01);
    LS_CHECK(ls_zb_wifi_over(15) == 0 && ls_zb_wifi_over(12) == 1 && ls_zb_wifi_over(19) == 6 && ls_zb_wifi_over(24) == 11 && ls_zb_wifi_over(26) == 0);
}

LS_CASE(full_tables_let_the_oldest_go)
{
    ls_zb_reset(&W);
    for (unsigned i = 0; i < LS_ZB_NETS + 4; i++) { zb_mac(&B, 1, i, 0x100 + i, 0, 0x10 + i, 0, 0); zb_8(&B, 0x7e); zb_close(&B); feed(100 + i, 20, -70); }
    LS_CHECK(W.nnet == LS_ZB_NETS && ls_zb_net_find(&W, 0x100, 20) < 0 && ls_zb_net_find(&W, 0x104, 20) >= 0 && ls_zb_net_find(&W, 0x100 + LS_ZB_NETS + 3, 20) >= 0);
    ls_zb_reset(&W);
    for (unsigned i = 0; i < 300; i++) { zb_mac(&B, 1, i, PAN, 0, 0x100 + i, 0, 0); zb_8(&B, 0x7e); zb_close(&B); feed(i, 20, -70); }
    LS_CHECK(W.nnet == 1 && W.net[0].ndev == LS_ZB_DEVS && W.net[0].more_devs > 200 && W.net[0].nlink <= LS_ZB_LINKS);
    LS_CHECK(W.nframe == LS_ZB_FRAMES && ls_zb_back(&W, 0)->ms == 299 && ls_zb_back(&W, LS_ZB_FRAMES - 1)->ms == 300 - LS_ZB_FRAMES && !ls_zb_back(&W, LS_ZB_FRAMES));
    const ls_zb_dev_t *d = dev(&W.net[0], 0x100);
    zb_mac(&B, 1, 1, PAN, 0, 0x100, 0, 0); zb_close(&B);
    for (int i = 0; i < 300; i++) feed(400, 20, -60);
    LS_CHECK(d->frames == 301 && d->nsig >= LS_ZB_SIG && d->nsig < 2 * LS_ZB_SIG);
}

LS_CASE(one_number_on_two_channels_is_two_networks)
{
    ls_zb_reset(&W);
    zb_packet(&B, 1, PAN, 0, 0x4a1c, 0, 0x4a1c, 30, 0, 100, 12); feed(1, 15, -50); feed(2, 20, -80);
    LS_CHECK(W.nnet == 2 && ls_zb_net_find(&W, PAN, 15) == 0 && ls_zb_net_find(&W, PAN, 20) == 1 && ls_zb_net_find(&W, PAN, 11) < 0);
    LS_CHECK(W.net[0].best_dbm == -50 && W.net[1].best_dbm == -80 && W.net[1].ch == 20);
}

LS_CASE(a_device_is_one_whichever_address_it_uses)
{
    ls_zb_reset(&W);
    const uint64_t x = 0x00158d0000009f03ULL;
    zb_sealed_mac(&B, 4, PAN, EXT, x, 10); feed(1, 15, -80);                               /* by long addresses */
    zb_packet(&B, 2, PAN, 0x4a1c, 0x9f03, 0x0000, 0x9f03, 30, 0, 50, 12); feed(2, 15, -70); /* the seal says 9f03 is x */
    const ls_zb_net_t *n = &W.net[0];
    LS_CHECK(W.nnet == 1 && n->ndev == 4 && dev(n, 0x9f03) && dev(n, 0x9f03)->ext == x && !dev(n, x));
    LS_CHECK(ls_zb_dev_find(n, x) == ls_zb_dev_find(n, 0x9f03) && dev(n, 0x9f03)->frames == 2 && dev(n, 0x9f03)->best_dbm == -70);
    zb_sealed_mac(&B, 5, PAN, x, EXT, 10); feed(3, 15, -60);
    zb_packet(&B, 3, PAN, 0x9f03, 0, 0x9f03, 0, 30, EXT, 60, 12); feed(4, 15, -60);         /* the hub, known by both already apart */
    LS_CHECK(n->ndev == 3 && dev(n, 0)->ext == EXT && dev(n, 0)->role == LS_ZB_COORDINATOR && dev(n, 0)->frames == 2);
    for (int i = 0; i < n->nlink; i++) LS_CHECK(n->link[i].a < n->ndev && n->link[i].b < n->ndev && n->link[i].a != n->link[i].b);
    LS_CHECK(n->nlink == 2);                                                                /* x to the hub and back, however addressed */
    zb_packet(&B, 4, PAN, 0, 0x5555, 0, 0x5555, 30, x, 70, 12); feed(5, 15, -60);            /* it came back under a new short one */
    LS_CHECK(n->ndev == 3 && dev(n, 0x5555) && !dev(n, 0x9f03) && dev(n, 0x5555)->frames == 3);
}

LS_CASE(what_a_device_said_to_all_survives_the_joining)
{
    ls_zb_reset(&W);
    const uint64_t x = 0x00158d0000009f03ULL;
    const ls_zb_net_t *n = &W.net[0];
    zb_packet(&B, 1, PAN, 0xffff, 0, 0xfffc, 0, 30, 0, 100, 6); feed(1, 15, -50);            /* the hub to everyone */
    zb_poll(&B, 2, PAN, 0, 0x9f03); feed(2, 15, -80);                                       /* one by its short address */
    zb_sealed_mac(&B, 3, PAN, EXT, x, 10); feed(3, 15, LS_ZB_NO_DBM);                       /* and by its long one, no level */
    LS_CHECK(dev(n, 0x9f03) && ls_zb_dev_find(n, x) >= 0 && ls_zb_dev_find(n, x) != ls_zb_dev_find(n, 0x9f03));
    zb_packet(&B, 4, PAN, 0xffff, 0x9f03, 0xfffc, 0x9f03, 30, 0, 50, 6); feed(4, 15, LS_ZB_NO_DBM);
    LS_CHECK(ls_zb_dev_find(n, x) == ls_zb_dev_find(n, 0x9f03));
    int all = 0;
    for (int i = 0; i < n->nlink; i++) all += n->link[i].to_all;
    LS_CHECK_MSG(all == 2, "%d", all);
    LS_CHECK(dev(n, 0x9f03)->dbm == -80 && dev(n, 0x9f03)->nsig == 1);
}

LS_CASE(one_that_asks_to_join_is_in_the_network_it_asks)
{
    ls_zb_reset(&W);
    B.n = 0;
    zb_16(&B, 0xc823); zb_8(&B, 1); zb_16(&B, PAN); zb_16(&B, 0); zb_16(&B, 0xffff); zb_64(&B, EXT); zb_8(&B, 1); zb_8(&B, 0x80); zb_close(&B);
    feed(1, 15, -66);
    LS_CHECK(W.nnet == 1 && W.net[0].pan == PAN && dev(&W.net[0], EXT)->role == LS_ZB_END);
    LS_CHECK(!strcmp(field(ls_zb_back(&W, 0), "WHAT"), "asks to join"));
    B.n = 0;                                                                                /* who is there: to all, no network */
    zb_16(&B, 0x0803); zb_8(&B, 2); zb_16(&B, 0xffff); zb_16(&B, 0xffff); zb_8(&B, 7); zb_close(&B);
    feed(2, 15, -66);
    LS_CHECK(W.nnet == 1 && ls_zb_back(&W, 0)->pan == 0xffff);
}

LS_CASE(green_power_and_thread_are_named)
{
    char t[64];
    ls_zb_reset(&W);
    B.n = 0;
    zb_16(&B, 0x0801); zb_8(&B, 7); zb_16(&B, 0xffff); zb_16(&B, 0xffff); zb_8(&B, 0x8c); zb_8(&B, 0x30); zb_16(&B, 0x3344); zb_16(&B, 0x1122);
    for (int i = 0; i < 9; i++) zb_8(&B, 0x20);
    zb_close(&B);
    feed(1, 15, -66); feed(2, 15, -60);
    LS_CHECK(!W.nnet && W.ngp == 1 && W.gp[0].id == 0x11223344 && W.gp[0].frames == 2 && W.gp[0].best_dbm == -60 && W.gp[0].ch == 15);
    ls_zb_line(ls_zb_back(&W, 0), t, sizeof(t));
    LS_CHECK_MSG(!strcmp(t, "11223344 > all  Green Power"), "%s", t);

    B.n = 0;                                                                                /* a Thread beacon */
    zb_16(&B, 0xc000); zb_8(&B, 1); zb_16(&B, 0xface); zb_64(&B, EXT); zb_16(&B, 0x0fff); zb_8(&B, 0); zb_8(&B, 0);
    zb_8(&B, 3); zb_8(&B, 0x91);
    for (int i = 0; i < 16; i++) zb_8(&B, i < 4 ? (unsigned)"HOME"[i] : 0);
    for (int i = 0; i < 8; i++) zb_8(&B, 0x11u * (unsigned)i);
    zb_close(&B);
    feed(3, 25, -70);
    const ls_zb_net_t *n = &W.net[0];
    LS_CHECK(W.nnet == 1 && !n->zigbee && !strcmp(ls_zb_stack_name(n), "Thread") && !strcmp(n->name, "HOME") && n->ext_pan == 0x0011223344556677ULL);
    LS_CHECK(!strcmp(field(ls_zb_back(&W, 0), "THREAD"), "HOME") && n->joinable);
}

LS_CASE(a_level_not_measured_is_not_a_level)
{
    ls_zb_reset(&W);
    zb_packet(&B, 1, PAN, 0, 0x4a1c, 0, 0x4a1c, 30, 0, 100, 12);
    feed(1, 15, LS_ZB_NO_DBM);
    const ls_zb_net_t *n = &W.net[0];
    LS_CHECK(n->best_dbm == -128 && W.chan[4].best_dbm == LS_ZB_NO_DBM && dev(n, 0x4a1c)->heard && !dev(n, 0x4a1c)->nsig);
    feed(2, 15, -70); feed(3, 15, LS_ZB_NO_DBM);
    LS_CHECK(n->best_dbm == -70 && W.chan[4].best_dbm == -70 && dev(n, 0x4a1c)->dbm == -70 && dev(n, 0x4a1c)->nsig == 1 && dev(n, 0x4a1c)->frames == 3);
}

LS_CASE(its_counter_tells_what_was_not_heard)
{
    ls_zb_reset(&W);
    const ls_zb_net_t *n = &W.net[0];
    for (unsigned i = 0; i <= 40; i++) if (i % 2 == 0) { zb_packet(&B, i, PAN, 0, 0x4a1c, 0, 0x4a1c, 30, 0, 1000 + i, 12); feed(1000 + i * 1000, 15, -60); }
    LS_CHECK_MSG(ls_zb_per_min(dev(n, 0x4a1c)) == 60 && ls_zb_heard(dev(n, 0x4a1c)) == 51, "%d %d", ls_zb_per_min(dev(n, 0x4a1c)), ls_zb_heard(dev(n, 0x4a1c)));
    ls_zb_paused(&W);
    LS_CHECK(ls_zb_heard(dev(n, 0x4a1c)) < 0 && ls_zb_per_min(dev(n, 0x4a1c)) == 60);
    zb_packet(&B, 1, PAN, 0, 0x4a1c, 0, 0x4a1c, 30, 0, 3, 12); feed(50000, 15, -60);         /* it restarted */
    LS_CHECK(ls_zb_per_min(dev(n, 0x4a1c)) < 0 && ls_zb_heard(dev(n, 0x4a1c)) < 0);
}
