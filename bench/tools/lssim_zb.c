/* LSSIM_LR2021=1: a street's worth of 802.15.4 for the ZIGBEE app. A Zigbee home
   on 15 with a hub, routers, sleeping sensors; a smaller one on 20 that lets
   devices join; a sealed Thread network on 25; and a Wi-Fi access point
   sitting on 6, which only shows as energy. */
#include "labs_sim_radio.h"
#include "ls_ieee802154.h"
#include "lw_make.h"
#include "zb_make.h"
#include "esp_timer.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

static unsigned s_ch, s_seq, s_rnd = 7;
static bool s_on;
static int64_t s_next;
static uint32_t s_step;

static unsigned rnd(unsigned n) { s_rnd = s_rnd * 1103515245u + 12345u; return (s_rnd >> 16) % n; }
bool labs_sim_radio(void) { return getenv("LSSIM_LR2021") != NULL; }
static void gap(unsigned ms) { s_next = esp_timer_get_time() + (int64_t)(ms / 2 + rnd(ms)) * 1000; }
int lr20xx_zb_start(unsigned ch) { if (!labs_sim_radio()) return -1; s_on = true; s_ch = ch; gap(60); return 0; }
int lr20xx_zb_hop(unsigned ch) { if (!s_on) return -1; s_ch = ch; gap(60); return 0; }
int lr20xx_zb_stop(void) { s_on = false; return 0; }

#define HOME 0x1a62
#define HOME_X 0x00124b0025a1c3e7ULL
/* the home: who, through whom, and how loud here */
static const struct { uint16_t a, via; int8_t dbm; } DEV[] = {
    { 0x0000, 0, -52 }, { 0x4a1c, 0, -61 }, { 0x9f03, 0, -70 }, { 0xc2d8, 0x4a1c, -66 },
    { 0xb207, 0x4a1c, -74 }, { 0x31ee, 0x9f03, -81 }, { 0x77a0, 0x9f03, -79 }, { 0x0d5b, 0, -58 }, { 0xe614, 0xc2d8, -85 },
};
#define ND ((int)(sizeof(DEV) / sizeof(DEV[0])))
static int level(unsigned a) { for (int i = 0; i < ND; i++) if (DEV[i].a == a) return DEV[i].dbm; return -80; }

bool lr20xx_zb_read(lr20xx_zb_frame_t *f)
{
    if (!s_on || esp_timer_get_time() < s_next) return false;
    zb_bytes_t b = { .n = 0 };
    int dbm = -80;
    static int again;                              /* the answer that follows a frame, or its next hop */
    static unsigned from, to, last;
    s_step++;
    if (s_ch == 15) {
        if (again == 1) { zb_ack(&b, s_seq); dbm = level(last); again = 0; gap(140); }
        else if (again == 2) { zb_packet(&b, ++s_seq & 255, HOME, to, last, to, from, 29, 0, 90000 + s_step, 14); dbm = level(last); again = 0; gap(160); }
        else {
            const int i = 1 + (int)rnd(ND - 1);
            const unsigned via = DEV[i].via;
            switch (rnd(9)) {
            case 0: zb_beacon(&b, ++s_seq & 255, HOME, 0x4a1c, 0, 0, 1, HOME_X); dbm = level(0x4a1c); gap(300); break;
            case 1: case 2: case 3:                /* a sensor wakes and asks */
                if (i < 4) { zb_packet(&b, ++s_seq & 255, HOME, 0xffff, 0, 0xfffc, 0, 30, HOME_X, 90000 + s_step, 6); dbm = level(0); gap(220); break; }
                zb_poll(&b, ++s_seq & 255, HOME, via, DEV[i].a); dbm = level(DEV[i].a); last = via; again = 1; gap(6); break;
            case 4: case 5: case 6:                /* it reports to the hub */
                zb_packet(&b, ++s_seq & 255, HOME, via, DEV[i].a, 0, DEV[i].a, 30, 0, 90000 + s_step, 10 + (int)rnd(20));
                dbm = level(DEV[i].a); from = DEV[i].a; to = 0; last = via; again = via ? 2 : 1; gap(12); break;
            default:                               /* the hub tells it something */
                zb_packet(&b, ++s_seq & 255, HOME, via ? via : DEV[i].a, 0, DEV[i].a, 0, 30, 0, 90000 + s_step, 8 + (int)rnd(30));
                dbm = level(0); from = 0; to = DEV[i].a; last = via ? via : DEV[i].a; again = via ? 2 : 1; gap(12); break;
            }
        }
    } else if (s_ch == 20) {
        if (rnd(3) == 0) { zb_beacon(&b, ++s_seq & 255, 0x4c0b, 0, 1, 1, 0, 0x842e14fffe0a91b2ULL); dbm = -77; }
        else { const unsigned d = 0x2200u + 0x1f1u * rnd(3); zb_packet(&b, ++s_seq & 255, 0x4c0b, 0, d, 0, d, 30, 0, 400 + s_step, 12); dbm = -80 - (int)rnd(8); }
        gap(400);
    } else if (s_ch == 25) {
        const uint64_t x[3] = { 0x5aa1b2c3d4e5f601ULL, 0x5aa1b2c3d4e5f6a7ULL, 0x5aa1b2c3d4e5f6c9ULL };
        const unsigned i = rnd(3);
        zb_sealed_mac(&b, ++s_seq & 255, 0xface, x[(i + 1) % 3], x[i], 20 + (int)rnd(50)); dbm = -83 - (int)i * 3;
        gap(250);
    } else { gap(400); return false; }
    dbm += (int)rnd(5) - 2;
    if (rnd(14) == 0 && b.n > 8) b.p[7] ^= 0x10;   /* one in a while arrives damaged */
    memset(f, 0, sizeof(*f));
    f->timestamp_us = esp_timer_get_time(); f->rssi_half_dbm = (int16_t)(dbm * 2); f->lqi_quarter_db = 60;
    f->channel = (uint8_t)s_ch; f->length = (uint8_t)b.n; memcpy(f->psdu, b.p, b.n);
    f->fcs_ok = ls_154_fcs_ok(b.p, b.n);
    return true;
}
int lr20xx_get_rssi_inst(float *dbm)
{
    if (!s_on) return -1;
    float v = -97 + (float)rnd(50) / 10;
    const int d6 = (int)s_ch - 17;                 /* the access point: 20 MHz wide, bursts */
    if (d6 >= -2 && d6 <= 3 && rnd(3)) v = -62 - 4 * fabsf(d6 - 0.5f) - (float)rnd(60) / 10;
    if (s_ch <= 13 && rnd(4) == 0) v = -84 - (float)rnd(40) / 10;
    if (s_ch == 15 && rnd(12) == 0) v = -58 - (float)rnd(90) / 10;
    if (s_ch == 20 && rnd(20) == 0) v = -79;
    *dbm = v;
    return 0;
}

/* The same for LORA SNIFF: a Meshtastic neighbourhood, one node only heard
   through another and one whose name a second radio borrows; or MeshCore's
   repeaters and companions; or LoRaWAN meters. By the plan's sync word. */
bool labs_sim_packet(const lr20xx_chip_chan_t *ch, int n, uint8_t sync, int only, ls_lw_packet_t *p)
{
    (void)ch;
    static int64_t next;
    static uint32_t id = 0x4c3a1000, count;
    const int64_t now = esp_timer_get_time();
    if (!labs_sim_radio() && !getenv("LSSIM_LORA")) return false;
    if (!n || now < next) return false;
    next = now + (300 + (int64_t)rnd(1900)) * 1000;
    count++;
    id += 1 + rnd(900);
    static const struct { uint32_t a; int dbm, fei; } MT[] = {
        { 0xda5a8c14, -64, 1450 }, { 0x7c2f01b8, -81, -2300 }, { 0x1fa3207f, -92, 3900 }, { 0xb03866e2, -104, -650 },
        { 0x433d9a50, -113, 5200 }, { 0x9ee5712c, -88, 220 }, { 0x25c4f7d1, -119, -4100 },
    };
    static const struct { uint32_t key; int role, dbm, fei; const char *name; double la, lo; } MC[] = {
        { 0x3c51a0e7, 2, -79, 800, "Ridge repeater", 43.4712, -71.6105 }, { 0x9042bb18, 2, -101, -1900, "Mill Hill", 43.4021, -71.5230 },
        { 0x41de7730, 1, -58, 2600, "Kitchen", 0, 0 }, { 0xe20c95fa, 1, -94, -700, "Truck", 0, 0 }, { 0x77130d44, 4, -107, 3100, "Barn temp", 43.4390, -71.6480 },
    };
    const int c = only >= 0 ? only : (int)rnd((unsigned)n) % (n > 4 ? 1 + (int)rnd((unsigned)n) : n);
    float j = (float)rnd(60) / 10 - 3;
    if (sync == LS_LW_SYNC_MESHTASTIC) {
        const unsigned i = rnd(7) < 4 ? rnd(3) : rnd(7);
        const bool talk = rnd(4) == 0;
        const uint32_t to = talk ? MT[(i + 1 + rnd(2)) % 7].a : 0xffffffffu;
        const bool far = i == 6 || rnd(5) == 0;                    /* came through 7c2f01b8 */
        const bool thief = i == 0 && count > 30 && rnd(9) == 0;
        lw_new(p, sync, now, (float)(far ? -81 : thief ? -109 : MT[i].dbm) + j, far ? 6 : (float)(MT[i].dbm + 112) / 5, (far ? -2300 : thief ? 6900 : MT[i].fei) + (int)rnd(90));
        lw_meshtastic(p, MT[i].a, to, id, far ? 2 : 3, 3, 8, far ? 0xb8 : 0, 12 + (int)rnd(70));
    } else if (sync == LS_LW_SYNC_LORAWAN) {
        const uint32_t dev = 0x260b1000u + 0x3a7u * rnd(5) + (rnd(3) ? 0 : 0x52000000u);
        lw_new(p, sync, now, -90 - (float)(dev % 29) + j, 2 - (float)(dev % 9), (int)(dev % 7000) - 3500);
        if (rnd(12) == 0) lw_wan_join(p, 0x70b3d57ed0000001ULL, 0x70b3d57ed0050000ULL + rnd(3), count);
        else lw_wan_up(p, dev, 400 + count, 1 + rnd(9), 6 + (int)rnd(24));
    } else {
        const unsigned i = rnd(5);
        static const uint8_t VIA[2] = { 0x3c, 0x90 };
        const int hops = i == 4 ? 1 + (int)rnd(2) : (int)rnd(3) == 0;
        lw_new(p, sync, now, (float)(hops ? -79 : MC[i].dbm) + j, 5, (hops ? 800 : MC[i].fei) + (int)rnd(80));
        if (rnd(3) == 0) lw_core_advert(p, MC[i].key, VIA, hops, MC[i].role, MC[i].name, MC[i].la, MC[i].lo);
        else if (rnd(3) == 0) { lw_core(p, 5, VIA, hops); lw_8(p, 0x11); lw_noise(p, 34, id); }
        else lw_core_text(p, rnd(3) ? 2 : 0, MC[i].key >> 24, MC[(i + 1 + rnd(3)) % 5].key >> 24, VIA, hops, 16 + (int)rnd(40));
    }
    p->ch = (uint8_t)c;
    if (rnd(16) == 0) p->crc = false;
    return true;
}
