/* The LoRa watcher against packets built byte by byte as Meshtastic, LoRaWAN
   and MeshCore radios send them. */
#include "ls_test.h"
#include "ls_lora_watch.h"
#include "../tools/lw_make.h"
#include <math.h>
#include <string.h>

static ls_lw_watch_t W;
static ls_lw_packet_t P;
static void tune(int sf, uint32_t bw) { P.hz = 906875000; P.sf = (uint8_t)sf; P.bw_hz = bw; }
static const ls_lw_node_t *node(uint32_t id) { for (int i = 0; i < W.nnode; i++) if (W.node[i].id == id) return &W.node[i]; return NULL; }
static const char *field(const char *name)
{
    static ls_lw_field_t r[24];
    const int n = ls_lw_explain(&P, r, 24);
    for (int i = 0; i < n; i++) if (!strcmp(r[i].name, name)) return r[i].value;
    return "";
}
static void mt(uint32_t from, uint32_t to, int left, int of, unsigned relay, float rssi, int32_t fei)
{
    static uint32_t id = 1000;
    lw_new(&P, LS_LW_SYNC_MESHTASTIC, (int64_t)++id * 1000000, rssi, 5, fei);
    tune(11, 250000);
    lw_meshtastic(&P, from, to, id, left, of, 8, relay, 30);
    ls_lw_feed(&W, &P);
}

LS_CASE(air_time_as_the_radio_makers_reckon_it)
{
    /* Semtech's calculator: 51 bytes, 125 kHz, 4/5, preamble 8 */
    LS_CHECK_MSG(ls_lw_air_us(7, 125000, 1, 8, 51) == 102656, "%u", ls_lw_air_us(7, 125000, 1, 8, 51));
    LS_CHECK_MSG(ls_lw_air_us(12, 125000, 1, 8, 51) == 2465792, "%u", ls_lw_air_us(12, 125000, 1, 8, 51));
    LS_CHECK(ls_lw_air_us(7, 125000, 1, 8, 13) == 46336 && ls_lw_air_us(4, 125000, 1, 8, 13) == 0 && ls_lw_air_us(7, 0, 1, 8, 13) == 0);
    LS_NEAR(ls_lw_snr_floor(7), -7.5, 0.01);
    LS_NEAR(ls_lw_snr_floor(12), -20, 0.01);
}

LS_CASE(only_a_packet_heard_straight_speaks_for_its_sender)
{
    ls_lw_reset(&W);
    for (int i = 0; i < 6; i++) mt(0xa1b2c3d4, 0xffffffff, 3, 3, 0, -70, 1200 + i * 10);
    /* the same node's packets through a repeater: its level and its crystal */
    for (int i = 0; i < 6; i++) mt(0xa1b2c3d4, 0xffffffff, 2, 3, 0x7f, -110, -4000);
    const ls_lw_node_t *n = node(0xa1b2c3d4);
    LS_CHECK(W.nnode == 1 && n->n == 12 && n->straight == 6 && n->hops == 0);
    LS_CHECK(n->rssi == -70 && !n->flagged && n->odd == 0 && n->nfei == 6);
    LS_NEAR(n->mean, 1225, 0.5);
    mt(0xa1b2c3d4, 0xffffffff, 3, 3, 0, -95, -5200);            /* straight, and another crystal */
    LS_CHECK(n->flagged && n->odd == 1);
    LS_NEAR(n->mean, 1225, 0.5);
    mt(0x55555555, 0xffffffff, 1, 3, 0x7f, -100, 0);            /* never heard straight */
    LS_CHECK(node(0x55555555)->straight == 0 && node(0x55555555)->hops == 2 && node(0x55555555)->best < -190 && node(0x55555555)->nfei == 0);
}

LS_CASE(who_talks_to_whom)
{
    ls_lw_reset(&W);
    mt(0x11111111, 0x22222222, 3, 3, 0, -80, 0);
    mt(0x22222222, 0x11111111, 3, 3, 0, -90, 0);
    mt(0x11111111, 0x22222222, 3, 3, 0, -80, 0);
    mt(0x11111111, 0xffffffff, 3, 3, 0, -80, 0);
    LS_CHECK(W.nnode == 2 && W.nlink == 3 && W.link[0].n == 2 && !W.link[0].to_all && W.link[2].to_all);
    LS_CHECK(!strcmp(field("TO"), "everyone") && !strcmp(field("FROM"), "!11111111") && !strcmp(field("HEARD"), "straight from it, 3 hops left"));
    char t[64];
    mt(0x11111111, 0x22222222, 1, 3, 0x7f, -80, 0);
    ls_lw_line(&P, t, sizeof(t));
    LS_CHECK_MSG(!strcmp(t, "!11111111 > !22222222  passed on 2"), "%s", t);
    LS_CHECK(!strcmp(field("PASSED BY"), "a node ending in 7f"));
}

LS_CASE(a_meshcore_advert_gives_a_name_a_place_and_a_whole_key)
{
    static const uint8_t PATH[2] = { 0x3c, 0x90 };
    char t[64];
    ls_lw_reset(&W);
    lw_new(&P, LS_LW_SYNC_PRIVATE, 1, -85, 4, 300); tune(7, 62500);
    lw_core_text(&P, 2, 0x9e, 0x41, NULL, 0, 20);               /* a message, first bytes of two keys */
    ls_lw_feed(&W, &P);
    LS_CHECK(W.nnode == 2 && W.node[0].short_id && !strcmp(ls_lw_node_name(&W.node[0], t, sizeof(t)), "9E..") && W.nlink == 1);
    ls_lw_line(&P, t, sizeof(t));
    LS_CHECK_MSG(!strcmp(t, "9E > 41  message"), "%s", t);
    lw_new(&P, LS_LW_SYNC_PRIVATE, 2, -101, -3, 900); tune(7, 62500);
    lw_core_advert(&P, 0x9e10aabb, PATH, 2, 2, "Ridge repeater", 28.3036, -81.2893);
    ls_lw_feed(&W, &P);
    const ls_lw_node_t *n = node(0x9e10aabb);
    LS_CHECK(W.nnode == 2 && n && !n->short_id && n->role == 'R' && n->placed && !strcmp(n->name, "Ridge repeater"));
    LS_NEAR(n->lat, 28.3036, 1e-4); LS_NEAR(n->lon, -81.2893, 1e-4);
    LS_CHECK(n->n == 2 && n->straight == 1 && n->rssi == -85 && n->hops == 0);      /* the advert came through two others */
    LS_CHECK(!strcmp(field("PASSED BY"), "2: 3C 90") && !strcmp(field("NAME"), "Ridge repeater") && !strcmp(field("IS A"), "repeater"));
    ls_lw_line(&P, t, sizeof(t));
    LS_CHECK_MSG(!strcmp(t, "Ridge repeater  advert, passed on 2"), "%s", t);
    /* two-byte path hashes: the top bits of the length give their size */
    lw_new(&P, LS_LW_SYNC_PRIVATE, 3, -90, 1, 0); tune(7, 62500);
    lw_8(&P, 2 << 2 | 1); lw_8(&P, 0x42); lw_noise(&P, 4, 5); lw_8(&P, 0x41); lw_8(&P, 0x9e); lw_noise(&P, 12, 9);
    LS_CHECK(ls_lw_passed(&P) == 2 && ls_lw_header(&P) == 8);
    ls_lw_line(&P, t, sizeof(t));
    LS_CHECK_MSG(!strcmp(t, "9E > 41  message, passed on 2"), "%s", t);
}

LS_CASE(lorawan_reports_and_joins)
{
    char t[64];
    ls_lw_reset(&W);
    lw_new(&P, LS_LW_SYNC_LORAWAN, 1, -112, -9, -700); tune(10, 125000);
    lw_wan_up(&P, 0x260b1f3c, 4711, 2, 12);
    ls_lw_feed(&W, &P);
    LS_CHECK(W.nnode == 1 && node(0x260b1f3c)->straight == 1 && W.kind[LS_LW_LORAWAN] == 1);
    LS_CHECK(!strcmp(field("DEVICE"), "260B1F3C, The Things Network") && !strcmp(field("NUMBER"), "4711") && !strcmp(field("PORT"), "2, 12 bytes encrypted"));
    ls_lw_line(&P, t, sizeof(t));
    LS_CHECK_MSG(!strcmp(t, "260B1F3C  report, no 4711"), "%s", t);
    lw_new(&P, LS_LW_SYNC_LORAWAN, 2, -112, -9, -700); tune(10, 125000);
    lw_wan_join(&P, 0x70b3d57ed0000001ULL, 0x70b3d57ed0051122ULL, 7);
    LS_CHECK(P.len == 23 && !strcmp(field("DEVICE"), "70B3D57ED0051122") && !strcmp(field("TRY"), "7"));
}

LS_CASE(cut_short_or_damaged_never_reads_past_the_end)
{
    static const uint8_t PATH[2] = { 1, 2 };
    ls_lw_packet_t full[4];
    lw_new(&full[0], LS_LW_SYNC_MESHTASTIC, 1, -80, 1, 0); lw_meshtastic(&full[0], 1, 2, 3, 3, 3, 8, 0, 20);
    lw_new(&full[1], LS_LW_SYNC_LORAWAN, 1, -80, 1, 0); lw_wan_up(&full[1], 1, 2, 3, 20); full[1].data[5] |= 15;
    lw_new(&full[2], LS_LW_SYNC_PRIVATE, 1, -80, 1, 0); lw_core_advert(&full[2], 1, PATH, 2, 1, "x", 1, 1);
    lw_new(&full[3], LS_LW_SYNC_PRIVATE, 1, -80, 1, 0); full[3].data[0] = 1; full[3].data[1] = 0xff; full[3].len = 200;
    char t[96];
    ls_lw_reset(&W);
    for (int k = 0; k < 4; k++) for (int n = 0; n <= full[k].len; n++) {
        P = full[k]; P.len = (uint8_t)n; tune(9, 125000);
        ls_lw_feed(&W, &P); ls_lw_line(&P, t, sizeof(t)); (void)field("WHAT");
        LS_CHECK(ls_lw_header(&P) <= n);
    }
    LS_CHECK(ls_lw_kind(&full[3]) == LS_LW_OTHER);
    full[0].crc = false;
    LS_CHECK(ls_lw_kind(&full[0]) == LS_LW_BAD);
    /* no checksum in the header: shown and marked, never read as Meshtastic; a
       LoRaWAN gateway sends that way by design and is still read */
    full[0].no_crc = true;
    LS_CHECK(ls_lw_kind(&full[0]) == LS_LW_OTHER);
    ls_lw_line(&full[0], t, sizeof(t));
    LS_CHECK(strstr(t, "no checksum") != NULL);
    P = full[0];
    LS_CHECK(field("CHECKSUM") != NULL);
    full[1].no_crc = true; full[1].crc = false;
    LS_CHECK(ls_lw_kind(&full[1]) == LS_LW_LORAWAN);
    /* more nodes than there is room for: the newest are kept, links stay inside */
    ls_lw_reset(&W);
    for (uint32_t i = 0; i < 200; i++) mt(0x1000 + i, 0x9000 + i, 3, 3, 0, -80, 0);
    LS_CHECK(W.nnode == LS_LW_NODES && node(0x1000 + 199) && node(0x9000 + 199) && !node(0x1000));
    for (int i = 0; i < W.nlink; i++) LS_CHECK(W.link[i].a < W.nnode && W.link[i].b < W.nnode);
}
