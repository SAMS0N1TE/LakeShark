/* A made-up T-Beam 1W with LEARN on the other end of the link: forty signals
   as they are around a town, sent as lines in pieces of 20 to 244 bytes, and
   answers to what the board asks. LSSIM_LEARN: test (`learn test find`), none (nobody there), empty (a
   1W that found nothing), find, finds (one, nine new ones), off (no link, but
   rows from before); LSSIM_LEARN_KEEP=1 keeps the card's file between runs. */
#include "ls_node_lines.h"
#include "ls_notify.h"

#include <direct.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

typedef struct { double mhz; uint32_t bw; const char *mod; uint32_t bd, dev; const char *name; int conf, dbm, n; uint32_t ms, every; int first_h, last_min; const char *state, *tune; uint32_t span; } made_t;
static const made_t M[] = {
    { 152.0075, 14000, "2fsk", 1200, 4500, "POCSAG", 97, -64, 812, 640, 21000, 190, 1, "known", "pager", 0 },
    { 157.7400, 14000, "2fsk", 512, 4500, "POCSAG", 90, -88, 96, 1100, 140000, 170, 9, "known", "pager", 0 },
    { 154.5700, 11200, "fm", 0, 2500, "MURS", 71, -83, 14, 4200, 0, 80, 65, "learning", "nfm", 0 },
    { 162.5500, 15000, "fm", 0, 5000, "NOAA WX", 99, -51, 1, 0, 0, 200, 0, "steady", "nfm", 0 },
    { 161.9750, 24000, "gfsk", 9600, 2400, "AIS", 88, -92, 230, 27, 9000, 140, 3, "known", "ais", 0 },
    { 315.0000, 60000, "ook", 4000, 0, "KEY FOB", 62, -74, 6, 390, 0, 52, 210, "learning", "ook", 0 },
    { 314.9800, 45000, "2fsk", 9600, 35000, "TPMS", 84, -89, 141, 9, 64000, 120, 12, "known", "fsk", 0 },
    { 319.5080, 40000, "ook", 1200, 0, "DOOR SENSOR", 80, -70, 57, 52, 3600000, 150, 22, "known", "ook", 0 },
    { 345.0000, 48000, "ook", 1400, 0, "", 41, -95, 4, 60, 0, 30, 400, "new", "ook", 0 },
    { 433.9200, 90000, "ook", 2000, 0, "WEATHER", 93, -67, 640, 410, 48000, 180, 0, "known", "ook", 0 },
    { 433.8800, 120000, "2fsk", 19200, 40000, "", 38, -91, 3, 12, 0, 3, 41, "new", "fsk", 0 },
    { 434.4200, 14000, "2fsk", 4800, 5000, "", 55, -80, 22, 40, 15000, 11, 5, "learning", "fsk", 0 },
    { 446.0000, 11000, "fm", 0, 2500, "", 66, -77, 9, 3100, 0, 60, 95, "learning", "nfm", 0 },
    { 442.1000, 14000, "fm", 0, 5000, "REPEATER", 78, -69, 77, 5200, 90000, 160, 18, "known", "nfm", 0 },
    { 443.6250, 8000, "4fsk", 4800, 1944, "DMR", 92, -84, 310, 30, 60, 155, 7, "known", "dmr", 0 },
    { 454.0250, 14000, "2fsk", 1200, 4500, "POCSAG", 95, -72, 402, 900, 33000, 188, 2, "known", "pager", 0 },
    { 462.5625, 11000, "fm", 0, 2500, "FRS 1", 83, -61, 51, 2600, 0, 144, 31, "known", "nfm", 0 },
    { 467.7625, 9000, "2fsk", 0, 0, "", 20, -98, 1, 0, 0, 1, 52, "new", "none", 0 },
    { 851.0125, 9000, "4fsk", 4800, 1800, "P25", 98, -58, 1, 0, 0, 200, 0, "steady", "p25", 0 },
    { 853.4375, 9000, "4fsk", 4800, 1800, "P25", 96, -66, 540, 2800, 12000, 199, 1, "known", "p25", 0 },
    { 868.3000, 125000, "lora", 0, 0, "", 48, -101, 2, 72, 0, 20, 700, "new", "lora", 0 },
    { 902.3000, 26000, "2fsk", 32768, 0, "METERS", 91, -78, 5210, 6, 1400, 200, 0, "known", "fsk", 25000000 },
    { 906.8750, 250000, "lora", 0, 0, "MESHTASTIC", 97, -63, 318, 540, 52000, 176, 1, "known", "lora", 0 },
    { 910.5250, 62500, "lora", 0, 0, "MESHCORE", 95, -86, 77, 610, 240000, 120, 14, "known", "lora", 0 },
    { 911.2000, 125000, "lora", 0, 0, "LORAWAN", 86, -94, 40, 62, 600000, 110, 33, "known", "lora", 1400000 },
    { 915.0000, 500000, "flrc", 260000, 0, "", 35, -90, 5, 4, 0, 2, 77, "new", "none", 0 },
    { 916.8000, 100000, "2fsk", 50000, 25000, "", 52, -87, 60, 18, 30000, 26, 6, "learning", "fsk", 0 },
    { 919.4500, 125000, "lora", 0, 0, "THIS 1W", 100, -20, 900, 540, 0, 200, 0, "own", "lora", 0 },
    { 927.9750, 12000, "2fsk", 9600, 2400, "", 47, -96, 12, 88, 1800000, 70, 49, "learning", "fsk", 0 },
    { 929.6125, 14000, "2fsk", 1600, 4800, "FLEX", 94, -60, 933, 1800, 1920, 195, 0, "known", "pager", 0 },
    { 931.9375, 14000, "4fsk", 3200, 4800, "FLEX", 90, -75, 640, 1700, 3840, 195, 2, "known", "pager", 0 },
    { 931.2125, 13000, "cw", 0, 0, "PAGER IDLE", 70, -82, 1, 0, 0, 160, 0, "steady", "none", 0 },
    { 940.1000, 200000, "wide", 0, 0, "", 25, -79, 1, 0, 0, 100, 4, "ignored", "none", 0 },
    { 2402.0000, 1000000, "gfsk", 1000000, 250000, "BLE", 99, -55, 9100, 1, 100, 200, 0, "known", "ble", 78000000 },
    { 2405.0000, 2000000, "unknown", 0, 0, "ZIGBEE", 77, -81, 260, 3, 5000, 90, 3, "known", "zigbee", 0 },
    { 2437.0000, 20000000, "wide", 0, 0, "WI-FI", 95, -48, 1, 0, 0, 200, 0, "steady", "none", 0 },
    { 2425.6000, 1000000, "flrc", 1300000, 0, "LAKE TV", 88, -68, 40, 11, 33, 44, 300, "known", "none", 0 },
    { 2478.4000, 900000, "gfsk", 1000000, 0, "", 33, -93, 8, 2, 0, 5, 88, "new", "none", 0 },
    /* only in its sweeps so far */
    { 152.6000, 14600, "unknown", 0, 0, "", 0, -60, 17, 0, 0, 9, 2, "new", "none", 0 },
    { 303.8750, 7800, "unknown", 0, 0, "", 0, -97, 3, 30, 0, 4, 71, "new", "none", 0 },
    { 433.4000, 39000, "unknown", 0, 0, "", 0, -58, 40, 40, 1000, 1, 3, "new", "none", 0 },
    { 438.1250, 1900, "unknown", 0, 0, "", 0, -112, 2, 0, 0, 7, 110, "new", "none", 0 },
    { 865.2000, 1900, "unknown", 0, 0, "", 0, -109, 2, 0, 0, 2, 130, "new", "none", 0 },
    { 935.9000, 9800, "unknown", 0, 0, "", 0, -88, 21, 0, 0, 11, 8, "new", "none", 0 },
};
#define N ((int)(sizeof(M) / sizeof(M[0])))
static char s_mode[12];
static bool s_on, s_linked;
static unsigned s_step;
static int s_frame;

static uint32_t id_of(int i) { return 0x9f31c0aau * (uint32_t)(i + 1) ^ (uint32_t)i << 13; }
static void send(const char *t)
{
    static const uint8_t PIECE[] = { 20, 244, 67, 131, 23 };
    const size_t n = strlen(t);
    for (size_t at = 0, k; at < n; at += k) {
        k = PIECE[s_step++ % 5];
        if (k > n - at) k = n - at;
        ls_node_lines_take((const uint8_t *)t + at, k);
    }
}
static void line(const char *type, int i)
{
    const made_t *m = &M[i];
    const time_t now = time(NULL);
    char t[520], hr[25];
    int n = snprintf(t, sizeof(t), "{\"v\":1,\"t\":\"%s\",\"seq\":%d,\"id\":\"%08x\",\"hz\":%.0f,\"bw\":%u", type, i + 1, (unsigned)id_of(i), m->mhz * 1e6, (unsigned)m->bw);
    if (m->span) n += snprintf(t + n, sizeof(t) - (size_t)n, ",\"span\":%u", (unsigned)m->span);
    n += snprintf(t + n, sizeof(t) - (size_t)n, ",\"mod\":\"%s\"", m->mod);
    if (m->bd) n += snprintf(t + n, sizeof(t) - (size_t)n, ",\"bd\":%u", (unsigned)m->bd);
    if (m->dev) n += snprintf(t + n, sizeof(t) - (size_t)n, ",\"dev\":%u", (unsigned)m->dev);
    if (m->name[0]) n += snprintf(t + n, sizeof(t) - (size_t)n, ",\"name\":\"%s\"", m->name);
    n += snprintf(t + n, sizeof(t) - (size_t)n, ",\"conf\":%d,\"dbm\":%d,\"max\":%d,\"n\":%d,\"heard\":%d", m->conf, m->dbm, m->dbm + 3 + i % 9, m->n, m->conf ? 1 + i % 9 : 0);
    if (m->ms || !strcmp(m->state, "steady")) n += snprintf(t + n, sizeof(t) - (size_t)n, ",\"ms\":%u", (unsigned)m->ms);
    if (m->every) n += snprintf(t + n, sizeof(t) - (size_t)n, ",\"every\":%u", (unsigned)m->every);
    for (int h = 0; h < 24; h++) {              /* people by day, machines all day */
        const int far = abs(h - (13 + i * 5 % 9));
        hr[h] = (char)('0' + (m->n < 10 ? (h * 7 + i) % 11 == 0 : m->n > 100 && m->every && m->every < 60000 ? 6 + (h * 5 + i) % 4 : far > 9 ? 0 : 9 - far + (h * i) % 2));
        if (hr[h] > '9') hr[h] = '9';
    }
    hr[24] = 0;
    snprintf(t + n, sizeof(t) - (size_t)n, ",\"hrs\":\"%s\",\"first\":%lld,\"last\":%lld,\"state\":\"%s\",\"tune\":\"%s\"}\n",
             hr, (long long)now - m->first_h * 3600ll, (long long)now - m->last_min * 60ll, m->state, m->tune);
    send(t);
}

bool lssim_learn_tick(ls_notice_t *out)
{
    (void)out;
    char t[LS_NODE_SAY + 2], e[80];
    if (!s_on) return false;
    s_frame++;
    if (!strcmp(s_mode, "off") && s_linked && s_frame > 40) { ls_node_lines_reset(); s_linked = false; }
    if (!s_linked) return false;
    if (s_frame == 12 && !strcmp(s_mode, "find")) line("find", 11);
    if (s_frame == 12 && !strcmp(s_mode, "test")) send("{\"v\":1,\"t\":\"find\",\"seq\":0,\"id\":\"3c117e57\",\"hz\":433920000,\"bw\":14000,\"mod\":\"ook\",\"name\":\"TEST\",\"conf\":90,\"dbm\":-60,\"max\":-60,\"heard\":2,\"tune\":\"ook\",\"test\":1}\n");
    if (s_frame == 12 && !strcmp(s_mode, "finds")) for (int i = 6; i < 15; i++) line("find", i);
    const size_t n = ls_node_say_take(t, sizeof(t) - 1);
    if (!n) return false;
    t[n] = 0;
    if (getenv("LSSIM_LEARN_LOG")) printf("1W < %s", t);
    unsigned a, b, k = 0;
    if (sscanf(t, "learn db %u %u", &a, &b) != 2) return false;
    if (strcmp(s_mode, "empty")) for (; k < b && a < (unsigned)N; k++, a++) line("sig", (int)a);
    snprintf(e, sizeof(e), "{\"v\":1,\"t\":\"end\",\"seq\":%u,\"more\":%d,\"tab\":\"5f3a01bc\"}\n", a, strcmp(s_mode, "empty") && a < (unsigned)N);
    send(e);
    return false;
}

void lssim_learn_seed(const char *mode)
{
    extern bool ls_test_sd_mounted;
    snprintf(s_mode, sizeof(s_mode), "%s", mode ? mode : "");
    ls_test_sd_mounted = !getenv("LSSIM_LEARN_NOCARD");
    _mkdir("learn_sim");
    if (!getenv("LSSIM_LEARN_KEEP")) { remove("learn_sim/signals.jsonl"); remove("learn_sim/signals.new"); remove("learn_sim/keep.bin"); }
    if (!strcmp(s_mode, "none")) return;
    s_on = s_linked = true;
    ls_node_lines_take((const uint8_t *)"HI node=tbeam1w2\n", 17);
}

void ls_wifi_sta_ip(char *out, int cap) { snprintf(out, (size_t)cap, "%s", getenv("LSSIM_LEARN_IP") ? getenv("LSSIM_LEARN_IP") : ""); }
