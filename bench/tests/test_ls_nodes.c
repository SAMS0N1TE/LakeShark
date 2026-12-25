#include "ls_test.h"
#include "ls_nodes.h"
#include "ls_extnodes.h"
#include "../../app-sdk/include/lakeshark_app.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

static uint32_t s_now_unix;
static int64_t s_now_us;

static uint32_t t_unix(void) { return s_now_unix; }
static int64_t t_mono(void) { return s_now_us; }

static const char *PATH = "test_ls_nodes.bin";

static void reset(uint32_t unix_now)
{
    ls_nodes_clock(t_unix, t_mono);
    s_now_unix = unix_now;
    s_now_us = 1000000;
    ls_nodes_clear(LS_NODE_NET_NONE);
    ls_extnodes_clear("MT");
    remove(PATH);
    remove("test_ls_nodes.bin.tmp");
    remove("test_ls_nodes.bin.old");
}

static void step(uint32_t s)
{
    s_now_unix += s_now_unix ? s : 0;
    s_now_us += (int64_t)s * 1000000;
}

static ls_node_t mc(uint64_t id, const char *name, double lat, double lon)
{
    ls_node_t n;
    ls_node_init(&n, LS_NODE_NET_MESHCORE, id);
    snprintf(n.name, sizeof(n.name), "%s", name);
    memcpy(n.key_fp, &id, sizeof(n.key_fp));
    n.flags |= LS_NODE_F_KEY;
    if (lat || lon) {
        n.lat_e7 = (int32_t)(lat * 1e7);
        n.lon_e7 = (int32_t)(lon * 1e7);
        n.flags |= LS_NODE_F_POS;
    }
    n.role = LS_NODE_ROLE_REPEATER;
    n.rssi_tenths = -880;
    n.snr_tenths = 65;
    n.via = 0;
    n.src = LS_NODE_SRC_MESH;
    return n;
}

static ls_node_t mt(uint32_t num, const char *name, const char *shrt, double lat, double lon)
{
    ls_node_t n;
    ls_node_init(&n, LS_NODE_NET_MESHTASTIC, num);
    snprintf(n.name, sizeof(n.name), "%s", name);
    snprintf(n.short_name, sizeof(n.short_name), "%s", shrt);
    if (lat || lon) {
        n.lat_e7 = (int32_t)(lat * 1e7);
        n.lon_e7 = (int32_t)(lon * 1e7);
        n.flags |= LS_NODE_F_POS;
        n.alt_m = 120;
        n.flags |= LS_NODE_F_ALT;
    }
    n.role = ls_node_role_meshtastic(0);
    n.hops = 1;
    n.via = 0;
    n.src = LS_NODE_SRC_APP;
    return n;
}

LS_CASE(both_networks_in_one_table_newest_first)
{
    reset(1765000000u);
    ls_node_t a = mc(0x1122334455667788ull, "tbeam-mc", 40.1300, -73.5094);
    ls_nodes_heard(&a);
    step(5);
    ls_node_t b = mt(0xA1B2C3D4u, "heltec-mt", "HLT", 40.1404, -73.5194);
    ls_nodes_heard(&b);
    step(5);
    ls_node_t c;
    ls_node_init(&c, LS_NODE_NET_LORAWAN, 0x26011BDAu);
    snprintf(c.name, sizeof(c.name), "LoRaWAN 26011BDA");
    c.role = LS_NODE_ROLE_SENSOR;
    c.src = LS_NODE_SRC_WARDRIVE;
    ls_nodes_heard(&c);
    LS_EQ_INT(3, ls_nodes_count());
    ls_node_t out[8];
    const int n = ls_nodes_copy(out, 8, 0);
    LS_EQ_INT(3, n);
    LS_EQ_INT(LS_NODE_NET_LORAWAN, out[0].net);
    LS_EQ_INT(LS_NODE_NET_MESHTASTIC, out[1].net);
    LS_EQ_INT(LS_NODE_NET_MESHCORE, out[2].net);
    LS_EQ_INT(2, ls_nodes_copy(out, 8, LS_NODE_F_POS));
    LS_EQ_STR("heltec-mt", out[0].name);
    LS_EQ_INT(1, out[0].hops);
    LS_EQ_INT(120, out[0].alt_m);
    LS_EQ_STR("tbeam-mc", out[1].name);
    LS_EQ_INT(LS_NODE_ROLE_REPEATER, out[1].role);
    LS_EQ_INT(0, out[1].via);
    LS_EQ_UINT(10u, ls_nodes_age_s(&out[1]));
}

LS_CASE(an_update_only_overwrites_what_it_carries)
{
    reset(1765000000u);
    ls_node_t a = mc(0x42ull, "named", 10.0, 20.0);
    ls_nodes_heard(&a);
    ls_node_t touch;
    ls_node_init(&touch, LS_NODE_NET_MESHCORE, 0x42ull);
    touch.rssi_tenths = -1010;
    touch.src = LS_NODE_SRC_MESH;
    step(3);
    ls_nodes_heard(&touch);
    ls_node_t g;
    LS_CHECK(ls_nodes_get(LS_NODE_NET_MESHCORE, 0x42ull, &g));
    LS_EQ_STR("named", g.name);
    LS_CHECK(g.flags & LS_NODE_F_POS);
    LS_EQ_INT(100000000, g.lat_e7);
    LS_EQ_INT(-1010, g.rssi_tenths);
    LS_EQ_INT(65, g.snr_tenths);
    LS_EQ_INT(LS_NODE_ROLE_REPEATER, g.role);
    LS_EQ_UINT(2u, g.heard_n);
    LS_CHECK(!ls_nodes_get(LS_NODE_NET_MESHTASTIC, 0x42ull, &g));
}

LS_CASE(nodes_age_out_but_favourites_and_clockless_ones_stay)
{
    reset(1765000000u);
    ls_node_t a = mc(1, "old", 0, 0);
    ls_node_t b = mt(2, "fav", "FAV", 0, 0);
    ls_node_t c = mt(3, "fresh", "FR", 0, 0);
    ls_nodes_heard(&a);
    ls_nodes_heard(&b);
    LS_CHECK(ls_nodes_set_fav(LS_NODE_NET_MESHTASTIC, 2, true));
    ls_node_t lost = mt(4, "noclock", "NC", 0, 0);
    lost.heard_unix = 0;
    ls_nodes_restore(&lost);
    step(8u * 24u * 3600u);
    ls_nodes_heard(&c);
    LS_EQ_INT(4, ls_nodes_count());
    LS_EQ_INT(1, ls_nodes_age(LS_NODES_MAX_AGE_S));
    LS_CHECK(!ls_nodes_get(LS_NODE_NET_MESHCORE, 1, NULL));
    LS_CHECK(ls_nodes_get(LS_NODE_NET_MESHTASTIC, 2, NULL));
    LS_CHECK(ls_nodes_get(LS_NODE_NET_MESHTASTIC, 3, NULL));
    LS_CHECK(ls_nodes_get(LS_NODE_NET_MESHTASTIC, 4, NULL));
}

LS_CASE(nodes_heard_without_a_clock_age_by_uptime)
{
    reset(0);
    ls_node_t a = mc(7, "uptime", 0, 0);
    ls_nodes_heard(&a);
    ls_node_t g;
    LS_CHECK(ls_nodes_get(LS_NODE_NET_MESHCORE, 7, &g));
    LS_EQ_UINT(0u, g.heard_unix);
    step(30);
    LS_EQ_UINT(30u, ls_nodes_age_s(&g));
    step(8u * 24u * 3600u);
    LS_EQ_INT(1, ls_nodes_age(LS_NODES_MAX_AGE_S));
}

LS_CASE(save_and_reload_keeps_both_networks_links_and_favourites)
{
    reset(1765000000u);
    ls_node_t a = mc(0xAAAAull, "tbeam-mc", 40.1300, -73.5094);
    ls_node_t b = mt(0xBBBBu, "heltec-mt", "HLT", 40.1404, -73.5194);
    ls_nodes_heard(&a);
    step(2);
    ls_nodes_heard(&b);
    LS_CHECK(ls_nodes_link(LS_NODE_NET_MESHCORE, 0xAAAAull, LS_NODE_NET_MESHTASTIC, 0xBBBBull));
    LS_CHECK(ls_nodes_set_fav(LS_NODE_NET_MESHCORE, 0xAAAAull, true));
    LS_CHECK(ls_nodes_dirty());
    LS_CHECK(ls_nodes_save(PATH));
    LS_CHECK(!ls_nodes_dirty());
    ls_nodes_clear(LS_NODE_NET_NONE);
    LS_EQ_INT(0, ls_nodes_count());
    step(3600);
    LS_EQ_INT(2, ls_nodes_load(PATH));
    ls_node_t g;
    LS_CHECK(ls_nodes_get(LS_NODE_NET_MESHCORE, 0xAAAAull, &g));
    LS_EQ_STR("tbeam-mc", g.name);
    LS_CHECK(g.flags & LS_NODE_F_FAV);
    LS_CHECK(g.flags & LS_NODE_F_KEY);
    LS_EQ_INT(LS_NODE_NET_MESHTASTIC, g.link_net);
    LS_CHECK(g.link_id == 0xBBBBull);
    LS_EQ_UINT(0u, g.seq);
    LS_CHECK(g.heard_us == 0);
    LS_EQ_INT(LS_NODE_SRC_LOAD, g.src);
    LS_EQ_UINT(3602u, ls_nodes_age_s(&g));
    LS_CHECK(ls_nodes_get(LS_NODE_NET_MESHTASTIC, 0xBBBBull, &g));
    LS_EQ_STR("HLT", g.short_name);
    LS_EQ_INT(LS_NODE_NET_MESHCORE, g.link_net);
    LS_EQ_INT(401404000, g.lat_e7);
    LS_EQ_INT(120, g.alt_m);
    ls_node_t out[4];
    LS_EQ_INT(2, ls_nodes_copy(out, 4, LS_NODE_F_POS));
    LS_EQ_INT(LS_NODE_NET_MESHTASTIC, out[0].net);
    uint32_t last = 0;
    LS_EQ_INT(0, ls_nodes_since(0, out, 4, &last));
}

LS_CASE(a_live_hearing_wins_over_the_saved_copy)
{
    reset(1765000000u);
    ls_node_t a = mt(0x77u, "saved name", "SV", 1.0, 1.0);
    ls_nodes_heard(&a);
    LS_CHECK(ls_nodes_set_fav(LS_NODE_NET_MESHTASTIC, 0x77u, true));
    LS_CHECK(ls_nodes_save(PATH));
    ls_nodes_clear(LS_NODE_NET_NONE);
    step(60);
    ls_node_t live = mt(0x77u, "live name", "LV", 2.0, 2.0);
    ls_nodes_heard(&live);
    LS_EQ_INT(1, ls_nodes_load(PATH));
    ls_node_t g;
    LS_CHECK(ls_nodes_get(LS_NODE_NET_MESHTASTIC, 0x77u, &g));
    LS_EQ_STR("live name", g.name);
    LS_EQ_INT(20000000, g.lat_e7);
    LS_CHECK(g.flags & LS_NODE_F_FAV);
    LS_CHECK(g.seq != 0);
}

LS_CASE(a_torn_save_falls_back_and_a_new_layout_is_set_aside)
{
    reset(1765000000u);
    ls_node_t a = mc(0x5ull, "five", 0, 0);
    ls_nodes_heard(&a);
    LS_CHECK(ls_nodes_save(PATH));
    LS_CHECK(ls_nodes_save(PATH));
    FILE *f = fopen(PATH, "r+b");
    LS_CHECK(f != NULL);
    fseek(f, 40, SEEK_SET);
    fputc('X', f);
    fclose(f);
    ls_nodes_clear(LS_NODE_NET_NONE);
    LS_EQ_INT(-1, ls_nodes_load(PATH));
    ls_nodes_heard(&a);
    LS_CHECK(ls_nodes_save(PATH));
    rename(PATH, "test_ls_nodes.bin.tmp");
    ls_nodes_clear(LS_NODE_NET_NONE);
    LS_EQ_INT(1, ls_nodes_load(PATH));
    LS_CHECK(ls_nodes_get(LS_NODE_NET_MESHCORE, 0x5ull, NULL));
    f = fopen(PATH, "wb");
    LS_CHECK(f != NULL);
    const unsigned char hdr[16] = { 'L', 'S', 'N', '1', 2, 0, 104, 0 };
    fwrite(hdr, 1, sizeof(hdr), f);
    fclose(f);
    LS_EQ_INT(-1, ls_nodes_load(PATH));
    f = fopen("test_ls_nodes.bin.old", "rb");
    LS_CHECK(f != NULL);
    if (f) fclose(f);
    reset(1765000000u);
}

LS_CASE(a_full_table_evicts_the_stalest_and_keeps_favourites)
{
    reset(1765000000u);
    for (uint32_t i = 1; i <= LS_NODES_MAX; i++) {
        ls_node_t n = mt(i, "n", "N", 0, 0);
        ls_nodes_heard(&n);
        step(1);
    }
    LS_CHECK(ls_nodes_set_fav(LS_NODE_NET_MESHTASTIC, 1, true));
    ls_node_t x = mc(0x999ull, "new", 0, 0);
    ls_nodes_heard(&x);
    LS_EQ_INT(LS_NODES_MAX, ls_nodes_count());
    LS_CHECK(ls_nodes_get(LS_NODE_NET_MESHTASTIC, 1, NULL));
    LS_CHECK(!ls_nodes_get(LS_NODE_NET_MESHTASTIC, 2, NULL));
    LS_CHECK(ls_nodes_get(LS_NODE_NET_MESHCORE, 0x999ull, NULL));
    ls_node_t saved = mt(5000, "restored", "R", 0, 0);
    saved.heard_unix = 1700000000u;
    ls_nodes_restore(&saved);
    LS_CHECK(!ls_nodes_get(LS_NODE_NET_MESHTASTIC, 5000, NULL));
    LS_CHECK(ls_nodes_get(LS_NODE_NET_MESHTASTIC, 3, NULL));
    ls_node_t y = mc(0x998ull, "newer", 0, 0);
    ls_nodes_heard(&y);
    LS_CHECK(!ls_nodes_get(LS_NODE_NET_MESHTASTIC, 3, NULL));
    LS_CHECK(ls_nodes_get(LS_NODE_NET_MESHTASTIC, 4, NULL));
    LS_EQ_INT(LS_NODES_MAX, ls_nodes_count());
}

LS_CASE(same_person_link_is_manual_both_ways_and_cleaned_up)
{
    reset(1765000000u);
    ls_node_t a = mc(0xA, "alice-mc", 0, 0);
    ls_node_t b = mt(0xB, "alice-mt", "ALI", 0, 0);
    ls_node_t c = mt(0xC, "alice-2", "AL2", 0, 0);
    ls_node_t d = mc(0xD, "other", 0, 0);
    ls_nodes_heard(&a);
    ls_nodes_heard(&b);
    ls_nodes_heard(&c);
    ls_nodes_heard(&d);
    ls_node_t g;
    LS_CHECK(ls_nodes_get(LS_NODE_NET_MESHCORE, 0xA, &g));
    LS_EQ_INT(0, g.link_net);
    LS_CHECK(!ls_nodes_link(LS_NODE_NET_MESHCORE, 0xA, LS_NODE_NET_MESHCORE, 0xD));
    LS_CHECK(!ls_nodes_link(LS_NODE_NET_MESHCORE, 0xA, LS_NODE_NET_MESHTASTIC, 0xEEE));
    LS_CHECK(ls_nodes_link(LS_NODE_NET_MESHCORE, 0xA, LS_NODE_NET_MESHTASTIC, 0xB));
    LS_CHECK(ls_nodes_get(LS_NODE_NET_MESHTASTIC, 0xB, &g));
    LS_EQ_INT(LS_NODE_NET_MESHCORE, g.link_net);
    LS_CHECK(g.link_id == 0xA);
    LS_CHECK(ls_nodes_link(LS_NODE_NET_MESHCORE, 0xA, LS_NODE_NET_MESHTASTIC, 0xC));
    LS_CHECK(ls_nodes_get(LS_NODE_NET_MESHTASTIC, 0xB, &g));
    LS_EQ_INT(0, g.link_net);
    LS_CHECK(ls_nodes_get(LS_NODE_NET_MESHCORE, 0xA, &g));
    LS_CHECK(g.link_id == 0xC);
    LS_CHECK(ls_nodes_forget(LS_NODE_NET_MESHTASTIC, 0xC));
    LS_CHECK(ls_nodes_get(LS_NODE_NET_MESHCORE, 0xA, &g));
    LS_EQ_INT(0, g.link_net);
    LS_CHECK(ls_nodes_link(LS_NODE_NET_MESHCORE, 0xD, LS_NODE_NET_MESHTASTIC, 0xB));
    LS_CHECK(ls_nodes_unlink(LS_NODE_NET_MESHTASTIC, 0xB));
    LS_CHECK(ls_nodes_get(LS_NODE_NET_MESHCORE, 0xD, &g));
    LS_EQ_INT(0, g.link_net);
}

LS_CASE(since_walks_new_hearings_in_order_with_a_small_buffer)
{
    reset(1765000000u);
    for (uint32_t i = 1; i <= 5; i++) {
        ls_node_t n = mt(i, "n", "N", 0, 0);
        ls_nodes_heard(&n);
    }
    ls_node_t out[2];
    uint32_t last = 0, got = 0;
    int k, total = 0;
    while ((k = ls_nodes_since(got, out, 2, &last)) > 0) {
        for (int i = 0; i < k; i++) LS_EQ_UINT((uint32_t)(total + i + 1), (uint32_t)out[i].id);
        total += k;
        got = last;
    }
    LS_EQ_INT(5, total);
    ls_node_t again = mt(2, "n", "N", 0, 0);
    ls_nodes_heard(&again);
    LS_EQ_INT(1, ls_nodes_since(got, out, 2, &last));
    LS_EQ_UINT(2u, (uint32_t)out[0].id);
}

LS_CASE(extnode_put_is_a_shim_and_waypoints_stay_marks)
{
    reset(1765000000u);
    ls_extnode_t n;
    memset(&n, 0, sizeof(n));
    memcpy(n.src, "MT", 3);
    n.id = 0xDEADBEEFu;
    snprintf(n.name, sizeof(n.name), "Heltec V3");
    snprintf(n.short_name, sizeof(n.short_name), "HV3");
    n.lat = 42.5;
    n.lon = -73.3594;
    n.has_pos = true;
    n.rssi_tenths = -950;
    n.snr_tenths = 40;
    n.hops = 2;
    ls_extnode_put(&n);
    ls_extnode_t w;
    memset(&w, 0, sizeof(w));
    memcpy(w.src, "MT", 3);
    w.id = 77;
    snprintf(w.name, sizeof(w.name), "WP camp");
    snprintf(w.short_name, sizeof(w.short_name), "WP");
    w.has_pos = true;
    w.lat = 42.6;
    w.lon = -71.3;
    w.rssi_tenths = w.snr_tenths = INT16_MIN;
    ls_extnode_put(&w);
    LS_EQ_INT(1, ls_nodes_count());
    ls_node_t g;
    LS_CHECK(ls_nodes_get(LS_NODE_NET_MESHTASTIC, 0xDEADBEEFu, &g));
    LS_EQ_STR("Heltec V3", g.name);
    LS_EQ_INT(425000000, g.lat_e7);
    LS_EQ_INT(-733594000, g.lon_e7);
    LS_EQ_INT(2, g.hops);
    LS_EQ_INT(0, g.via);
    LS_EQ_INT(LS_NODE_SRC_APP, g.src);
    ls_extnode_t marks[4];
    LS_EQ_INT(1, ls_extmarks(marks, 4));
    LS_EQ_STR("WP camp", marks[0].name);
    ls_extnode_t all[8];
    LS_EQ_INT(2, ls_extnodes(all, 8));
    LS_EQ_UINT(0xDEADBEEFu, all[1].id);
    LS_EQ_STR("HV3", all[1].short_name);
    LS_CHECK(all[1].has_pos);
}

LS_CASE(net_tags_ids_and_roles)
{
    LS_EQ_STR("MC", ls_node_net_tag(LS_NODE_NET_MESHCORE));
    LS_EQ_STR("MT", ls_node_net_tag(LS_NODE_NET_MESHTASTIC));
    LS_EQ_INT(LS_NODE_NET_LORAWAN, ls_node_net_from_tag("lw"));
    LS_EQ_INT(LS_NODE_NET_PARTY, ls_node_net_from_tag("PT"));
    LS_EQ_INT(0, ls_node_net_from_tag("XX"));
    LS_CHECK(ls_node_id_from_hex("!a1b2c3d4") == 0xA1B2C3D4ull);
    LS_CHECK(ls_node_id_from_hex("1122334455667788") == 0x1122334455667788ull);
    LS_CHECK(ls_node_id_from_hex("zz") == 0);
    LS_CHECK(ls_node_id_from_name("k1abc") == ls_node_id_from_name("K1ABC"));
    LS_EQ_INT(LS_NODE_ROLE_REPEATER, ls_node_role_meshtastic(2));
    LS_EQ_INT(LS_NODE_ROLE_REPEATER, ls_node_role_meshtastic(11));
    LS_EQ_INT(LS_NODE_ROLE_TRACKER, ls_node_role_meshtastic(10));
    LS_EQ_INT(LS_NODE_ROLE_SENSOR, ls_node_role_meshtastic(6));
    LS_EQ_INT(LS_NODE_ROLE_CLIENT, ls_node_role_meshtastic(8));
}

LS_CASE(lap_node_put_keeps_saved_apart_and_forgets)
{
    reset(1800000000u);
    lap_node_t m;
    memset(&m, 0, sizeof(m));
    m.size = sizeof(m);
    m.version = 1;
    m.net = LAP_NET_MESHTASTIC;
    m.id = 0x11223344u;
    snprintf(m.name, sizeof(m.name), "Lake Base");
    m.flags = LAP_NODE_POS | LAP_NODE_SAVED;
    m.lat = 28.5355;
    m.lon = -81.3822;
    m.hops = 0xFF;
    m.rssi_tenths = m.snr_tenths = INT16_MIN;
    m.heard_unix = 1800000000u - 7200u;
    LS_EQ_INT(0, lap_node_put(&m));
    ls_node_t r;
    LS_CHECK(ls_nodes_get(LS_NODE_NET_MESHTASTIC, 0x11223344u, &r));
    LS_EQ_UINT(0, r.seq);
    LS_EQ_UINT(7200, ls_nodes_age_s(&r));
    m.flags = LAP_NODE_POS;
    m.heard_unix = 0;
    m.rssi_tenths = -880;
    m.snr_tenths = 55;
    m.radio = LAP_NODE_RADIO_BLE_NODE + 1;
    LS_EQ_INT(0, lap_node_put(&m));
    LS_CHECK(ls_nodes_get(LS_NODE_NET_MESHTASTIC, 0x11223344u, &r));
    LS_CHECK(r.seq != 0);
    LS_EQ_INT(-880, r.rssi_tenths);
    LS_EQ_INT(LS_NODE_VIA_BLE_NODE + 1, r.via);
    m.net = LAP_NET_MESHCORE;
    LS_EQ_INT(LAP_RX_EINVAL, lap_node_put(&m));
    m.net = LAP_NET_MESHTASTIC;
    m.size = 8;
    LS_EQ_INT(LAP_RX_EINVAL, lap_node_put(&m));
    m.size = sizeof(m);
    step(5);
    ls_node_t c = mc(0x0102030405060708ull, "Ridge", 28.4955, -81.3409);
    ls_nodes_heard(&c);
    struct { lap_node_t n; uint8_t extra[16]; } rows[4];
    memset(rows, 0xAA, sizeof(rows));
    LS_EQ_INT(2, lap_nodes(&rows[0].n, 4, sizeof(rows[0]), LAP_NODES_POS));
    LS_EQ_INT(LAP_NET_MESHCORE, rows[0].n.net);
    LS_EQ_INT(LAP_NET_MESHTASTIC, rows[1].n.net);
    LS_EQ_UINT(0xAA, rows[0].extra[0]);
    LS_CHECK(fabs(rows[1].n.lat - 28.5355) < 1e-6);
    LS_EQ_STR("Lake Base", rows[1].n.name);
    LS_EQ_INT(LAP_RX_EINVAL, lap_nodes(&rows[0].n, 4, sizeof(lap_node_t) - 1, 0));
    m.flags = LAP_NODE_FORGET;
    LS_EQ_INT(0, lap_node_put(&m));
    LS_CHECK(!ls_nodes_get(LS_NODE_NET_MESHTASTIC, 0x11223344u, NULL));
}
