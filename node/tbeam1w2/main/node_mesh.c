/* MESH: the LR2021's own LoRa modem as a mesh listener.
 *
 * The radio job configures the chip for LoRa receive (lr2021_iq_configure,
 * chip AGC), then sets the preset's SF / BW / CR, the preamble and the sync
 * word, and stays in continuous receive. GetAndClearIrq (0x0117) is polled;
 * on RX_DONE the length (0x0212), the packet status (0x022A: RSSI, SNR) and
 * the bytes (ReadRxFifo) are read.
 *
 * Meshtastic (sync 0x2B, preamble 16): the 16-byte header gives to, from,
 * packet id, hops and the channel hash. On the preset's default channel
 * (the well-known default key, "AQ==") the payload is AES-128-CTR and is
 * decoded the way every Meshtastic node does: text, node names, positions.
 * MeshCore (sync 0x12, preamble 32 at SF 7..8 as LakeShark sends, else 16):
 * the header byte gives route and payload type; adverts carry the node's name
 * in clear. Receive uses the same preamble as send: set to 8, the LR2021
 * flagged the preambles of 32-symbol frames and never found a header.
 *
 * The chip's other packet modems use the same list: BLE advertising
 * (packet type 3, channels 37/38/39, the device address and its name),
 * IEEE 802.15.4 O-QPSK (type 0x0D, the Zigbee channels: PAN and short
 * address) and the Z-Wave US scan (type 0x0C, the three US channels by
 * the chip's own channel scan: home ID and node).
 *
 * On a Meshtastic or MeshCore preset the job is the P4's second mesh radio
 * (MESHJOB.md): every frame with a good CRC goes out as an MR line and MD
 * lines with its bytes, and `mtx` frames from the P4 are sent between
 * receptions. Sending needs `mesh arm` from the P4 or the USB console; it is
 * never kept, starts at the lowest power and a hot PA latches it off. */
#include "node.h"
#include "node_map.h"
#include "node_sound.h"
#include "node_classify.h"
#include "radio.h"
#include "mesh_tx.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "mbedtls/aes.h"
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <ctype.h>

typedef struct {
    const char *name, *tag;     /* channel name (and default channel), short tag */
    uint32_t hz;                /* US default slot */
    uint16_t bw_khz;
    uint8_t sf, cr;             /* cr: 1 = 4/5 .. 4 = 4/8 */
    uint8_t sync, preamble;
    uint8_t mode, ch;           /* PM_*; BLE or Zigbee channel */
} mesh_preset;
enum { PM_MT, PM_MC, PM_BLE, PM_ZB, PM_ZW };

static const mesh_preset PRESETS[] = {
    {"LongFast", "LF", 906875000u, 250, 11, 1, 0x2B, 16, PM_MT, 0},
    {"MediumFast", "MF", 913125000u, 250, 9, 1, 0x2B, 16, PM_MT, 0},
    {"ShortFast", "SF", 918875000u, 250, 7, 1, 0x2B, 16, PM_MT, 0},
    {"LongSlow", "LS", 905312500u, 125, 12, 4, 0x2B, 16, PM_MT, 0},
    {"MediumSlow", "MS", 914875000u, 250, 10, 1, 0x2B, 16, PM_MT, 0},
    {"ShortSlow", "SS", 920625000u, 250, 8, 1, 0x2B, 16, PM_MT, 0},
    {"LongModerate", "LM", 912812500u, 125, 11, 4, 0x2B, 16, PM_MT, 0},
    {"MeshCore", "MC", 910525000u, 62, 7, 1, 0x12, 32, PM_MC, 0},   /* US recommended: 62.5 kHz */
    {"Z-Wave US", "ZW", 908420000u, 200, 0, 0, 0, 0, PM_ZW, 0},
    {"BLE ch37", "B37", 2402000000u, 2000, 0, 0, 0, 0, PM_BLE, 37},
    {"BLE ch38", "B38", 2426000000u, 2000, 0, 0, 0, 0, PM_BLE, 38},
    {"BLE ch39", "B39", 2480000000u, 2000, 0, 0, 0, 0, PM_BLE, 39},
    {"Zigbee 11", "Z11", 2405000000u, 2000, 0, 0, 0, 0, PM_ZB, 11},
    {"Zigbee 15", "Z15", 2425000000u, 2000, 0, 0, 0, 0, PM_ZB, 15},
    {"Zigbee 20", "Z20", 2450000000u, 2000, 0, 0, 0, 0, PM_ZB, 20},
    {"Zigbee 25", "Z25", 2475000000u, 2000, 0, 0, 0, 0, PM_ZB, 25},
};
#define NPRESETS (int)(sizeof(PRESETS) / sizeof(PRESETS[0]))
int mesh_presets(void) { return NPRESETS; }
const char *mesh_preset_name(int i) { return i >= 0 && i < NPRESETS ? PRESETS[i].name : "?"; }
const char *mesh_preset_tag(int i) { return i >= 0 && i < NPRESETS ? PRESETS[i].tag : "?"; }
uint32_t mesh_preset_hz(int i) { return i >= 0 && i < NPRESETS ? PRESETS[i].hz : 0; }
uint32_t mesh_preset_bw(int i)
{
    if(i < 0 || i >= NPRESETS) return 250000;
    return PRESETS[i].bw_khz == 62 ? 62500u : PRESETS[i].bw_khz * 1000u;
}
bool mesh_preset_lora(int i, ml_lora *o)
{
    if(i < 0 || i >= NPRESETS || PRESETS[i].mode > PM_MC) return false;
    const mesh_preset *p = &PRESETS[i];
    o->sf = p->sf;
    o->bw_hz = (int)mesh_preset_bw(i);
    o->cr = p->cr + 4;
    o->sync = p->sync;
    o->pre = p->mode == PM_MC && p->sf <= 8 ? 32 : 16;   /* what LakeShark's MeshCore and Meshtastic send */
    return true;
}
int mesh_preset_find(const char *s)
{
    for(int i = 0; i < NPRESETS; i++)
        if(!strcasecmp(s, PRESETS[i].name) || !strcasecmp(s, PRESETS[i].tag)) return i;
    return -1;
}

static const uint8_t DEFAULT_KEY[16] = {0xd4, 0xf1, 0xbb, 0x3a, 0x20, 0x29, 0x07, 0x59,
                                        0xf0, 0xbc, 0xff, 0xab, 0xcf, 0x4e, 0x69, 0x01};

static uint8_t chan_hash(const char *name)
{
    uint8_t h = 0;
    for(const char *c = name; *c; c++) h ^= (uint8_t)*c;
    for(int i = 0; i < 16; i++) h ^= DEFAULT_KEY[i];
    return h;
}

static uint32_t le32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static uint32_t now_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000); }

/* the table: one row a node; when it is full the oldest goes, a named node
 * counting as two minutes younger than it is */
static bool named(int i) { const char *n = V.mesh[i].name; return n[0] && n[0] != '!' && n[0] != '#' && n[2] != ':'; }
static int node_row(uint32_t id, uint8_t kind)
{
    int free_i = -1, old = 0;
    for(int i = 0; i < (int)V.mesh_n; i++) {
        if(V.mesh[i].id == id && V.mesh[i].kind == kind) return i;
        if(V.mesh[i].last_ms + (named(i) ? 120000u : 0) < V.mesh[old].last_ms + (named(old) ? 120000u : 0)) old = i;
    }
    if(V.mesh_n < MESH_MAX) free_i = (int)V.mesh_n++;
    else free_i = old;
    memset(&V.mesh[free_i], 0, sizeof(V.mesh[0]));
    V.mesh[free_i].id = id;
    V.mesh[free_i].kind = kind;
    return free_i;
}
static void rssi_hist(int r)
{
    if(V.mesh[r].rh_n < WD_RH) V.mesh[r].rh_n++;
    else memmove(V.mesh[r].rh, V.mesh[r].rh + 1, WD_RH - 1);
    V.mesh[r].rh[V.mesh[r].rh_n - 1] = V.mesh[r].rssi;
}
static void clean_name(char *dst, size_t n, const uint8_t *src, size_t len)
{
    size_t k = 0;
    for(size_t i = 0; i < len && k + 1 < n; i++) {
        const uint8_t c = src[i];
        if(c >= 0x20 && c < 0x7F) dst[k++] = (char)c;
        else if(c >= 0x80 && k && dst[k - 1] != '?') dst[k++] = '?';   /* emoji and the like */
    }
    dst[k] = 0;
}
static void log_line(const char *s, uint32_t id)
{
    const unsigned h = V.mesh_log_head % MESH_LOG;
    snprintf(V.mesh_log[h].s, sizeof(V.mesh_log[h].s), "%.39s", s);
    V.mesh_log[h].ms = now_ms();
    V.mesh_log[h].id = id;
    V.mesh_log_head++;
}

/* protobuf: the first varint field `tag` and the first length field */
static bool pb_varint(const uint8_t **p, const uint8_t *end, uint64_t *v)
{
    *v = 0;
    for(int s = 0; *p < end && s < 64; s += 7) {
        const uint8_t b = *(*p)++;
        *v |= (uint64_t)(b & 0x7F) << s;
        if(!(b & 0x80)) return true;
    }
    return false;
}
/* walk a message; returns field `want`'s bytes (len-delimited) or its varint */
static bool pb_field(const uint8_t *p, const uint8_t *end, unsigned want, const uint8_t **out, size_t *len, uint64_t *v)
{
    while(p < end) {
        uint64_t key;
        if(!pb_varint(&p, end, &key)) return false;
        const unsigned f = (unsigned)(key >> 3), wt = (unsigned)(key & 7);
        uint64_t x = 0;
        if(wt == 0) { if(!pb_varint(&p, end, &x)) return false; if(f == want) { if(v) *v = x; return true; } }
        else if(wt == 2) {
            if(!pb_varint(&p, end, &x) || x > (uint64_t)(end - p)) return false;
            if(f == want) { if(out) *out = p; if(len) *len = (size_t)x; return true; }
            p += x;
        } else if(wt == 5) { if(end - p < 4) return false; if(f == want) { if(v) *v = le32(p); return true; } p += 4; }
        else if(wt == 1) { if(end - p < 8) return false; p += 8; }
        else return false;
    }
    return false;
}

static void meshtastic(const uint8_t *b, unsigned n, float rssi, float snr, const mesh_preset *ps)
{
    if(n < 16) { V.mesh_bad++; return; }
    const uint32_t to = le32(b), from = le32(b + 4), id = le32(b + 8);
    const uint8_t flags = b[12], ch = b[13];
    const unsigned hop_limit = flags & 7, hop_start = flags >> 5;
    const int r = node_row(from, 'T');
    V.mesh[r].rssi = (int8_t)lroundf(rssi);
    V.mesh[r].snr = (int8_t)lroundf(snr);
    V.mesh[r].hops = (uint8_t)(hop_start >= hop_limit ? hop_start - hop_limit : 0);
    V.mesh[r].count++;
    V.mesh[r].last_ms = now_ms();
    rssi_hist(r);
    if(!V.mesh[r].name[0]) snprintf(V.mesh[r].name, sizeof(V.mesh[r].name), "!%08lx", (unsigned long)from);
    char line[64];
    const char *what = "ENC";
    char extra[40] = "";
    if(ch == chan_hash(ps->name) && n > 16) {
        uint8_t plain[256], nonce[16] = {0}, stream[16];
        size_t off = 0;
        memcpy(nonce, b + 8, 4);          /* packet id, as a 64-bit LE number */
        memcpy(nonce + 8, b + 4, 4);      /* from */
        mbedtls_aes_context aes;
        mbedtls_aes_init(&aes);
        mbedtls_aes_setkey_enc(&aes, DEFAULT_KEY, 128);
        mbedtls_aes_crypt_ctr(&aes, n - 16, &off, nonce, stream, b + 16, plain);
        mbedtls_aes_free(&aes);
        const uint8_t *pe = plain + (n - 16), *pay = NULL;
        size_t plen = 0;
        uint64_t port = 0;
        if(pb_field(plain, pe, 1, NULL, NULL, &port) && pb_field(plain, pe, 2, &pay, &plen, NULL)) {
            if(port == 1) {
                what = "TXT";
                clean_name(extra, sizeof(extra), pay, plen);
                hw_sound_event(SOUND_MESH);
            } else if(port == 4) {
                what = "NODE";
                const uint8_t *s = NULL;
                size_t sl = 0;
                if(pb_field(pay, pay + plen, 2, &s, &sl, NULL)) clean_name(V.mesh[r].name, sizeof(V.mesh[r].name), s, sl);
                snprintf(extra, sizeof(extra), "%s", V.mesh[r].name);
            } else if(port == 3) {
                what = "POS";
                uint64_t la = 0, lo = 0;
                if(pb_field(pay, pay + plen, 1, NULL, NULL, &la) && pb_field(pay, pay + plen, 2, NULL, NULL, &lo)) {
                    V.mesh[r].lat = (int32_t)(uint32_t)la; V.mesh[r].lon = (int32_t)(uint32_t)lo;
                    V.mesh[r].has_pos = true;
                    snprintf(extra, sizeof(extra), "%.4f %.4f", (int32_t)(uint32_t)la / 1e7, (int32_t)(uint32_t)lo / 1e7);
                }
            } else if(port == 67) what = "TELEM";
            else if(port == 5) what = "ROUTE";
            else if(port == 70) what = "TRACE";
            else if(port == 71) what = "NBR";
            else what = "DATA";
        } else what = "ENC";
    }
    snprintf(V.mesh[r].last, sizeof(V.mesh[r].last), "%s", what);
    map_heard(MAP_MESH, from, V.mesh[r].name, V.mesh[r].last_ms);
    node_emit("MS T %08lx>%08lx id=%08lx %s rssi=%.0f snr=%.1f hop=%u ch=%02x %s", (unsigned long)from, (unsigned long)to,
              (unsigned long)id, what, rssi, snr, V.mesh[r].hops, ch, extra);
    snprintf(line, sizeof(line), "%.10s %s %s", V.mesh[r].name, what, extra);
    log_line(line, V.mesh[r].id);
}

static const char *const MC_TYPES[16] = {"REQ", "RESP", "TXT", "ACK", "ADVERT", "GRPTXT", "GRPDAT", "ANON",
                                         "PATH", "TRACE", "MULTI", "T11", "T12", "T13", "T14", "RAW"};
static void meshcore(const uint8_t *b, unsigned n, float rssi, float snr)
{
    if(n < 2) { V.mesh_bad++; return; }
    const uint8_t h = b[0], route = h & 3, type = (h >> 2) & 15;
    unsigned i = 1;
    if(route == 0 || route == 3) i += 4;                 /* transport codes */
    if(i >= n) { V.mesh_bad++; return; }
    const unsigned path = b[i++];
    if(i + path > n) { V.mesh_bad++; return; }
    const uint8_t *p = b + i + path;
    const unsigned pl = n - i - path;
    uint32_t id = path ? b[i + path - 1] : 0;            /* the last hop, if any */
    char name[16] = "", line[64];
    if(type == 4 && pl >= 101) {                         /* ADVERT: key, time, signature, app data */
        id = le32(p);
        const uint8_t fl = p[100];
        unsigned k = 101;
        if(fl & 0x10) k += 8;
        if(fl & 0x20) k += 2;
        if(fl & 0x40) k += 2;
        if((fl & 0x80) && k < pl) clean_name(name, sizeof(name), p + k, pl - k);
    }
    const int r = node_row(id, 'C');
    V.mesh[r].rssi = (int8_t)lroundf(rssi);
    V.mesh[r].snr = (int8_t)lroundf(snr);
    V.mesh[r].hops = (uint8_t)path;
    V.mesh[r].count++;
    V.mesh[r].last_ms = now_ms();
    rssi_hist(r);
    if(name[0]) snprintf(V.mesh[r].name, sizeof(V.mesh[r].name), "%s", name);
    else if(!V.mesh[r].name[0]) snprintf(V.mesh[r].name, sizeof(V.mesh[r].name), "#%02lx", (unsigned long)(id & 0xFF));
    snprintf(V.mesh[r].last, sizeof(V.mesh[r].last), "%s", MC_TYPES[type]);
    if(id) map_heard(MAP_MESH, UINT64_C(1) << 32 | id, V.mesh[r].name, V.mesh[r].last_ms);
    if(type == 2 || type == 5) hw_sound_event(SOUND_MESH);
    node_emit("MS C %08lx %s rssi=%.0f snr=%.1f path=%u len=%u %s", (unsigned long)id, MC_TYPES[type], rssi, snr, path, n, name);
    snprintf(line, sizeof(line), "%.10s %s", V.mesh[r].name, MC_TYPES[type]);
    log_line(line, V.mesh[r].id);
}

/* BLE advertising PDU: header, length, the advertiser's address (LE), AD structures */
static const char *const BLE_T[8] = {"ADV", "DIRECT", "NCONN", "SREQ", "SRSP", "CONN", "SCAN", "EXT"};
static void ble(const uint8_t *b, unsigned n, float rssi, unsigned ch)
{
    if(n < 8) { V.mesh_bad++; return; }
    const unsigned type = b[0] & 15, len = b[1] & 63;
    if(type != 0 && type != 2 && type != 4 && type != 6) return;   /* only PDUs with AdvA + AD */
    if(len < 6 || len > 37 || n < len + 2) { V.mesh_bad++; return; }
    const uint8_t *a = b + 2, mac[6] = {a[5], a[4], a[3], a[2], a[1], a[0]};
    const uint32_t id = le32(a) ^ ((uint32_t)a[4] << 24 | (uint32_t)a[5] << 16);
    char name[16];
    const nc_match_t m = nc_ble(mac, (b[0] & 0x40) != 0, b + 8, len - 6, name, sizeof(name));
    const int r = node_row(id, 'B');
    V.mesh[r].rssi = (int8_t)lroundf(rssi);
    V.mesh[r].count++;
    V.mesh[r].last_ms = now_ms();
    rssi_hist(r);
    if(name[0]) snprintf(V.mesh[r].name, sizeof(V.mesh[r].name), "%s", name);
    else if(!V.mesh[r].name[0] || V.mesh[r].name[2] == ':') {
        snprintf(V.mesh[r].name, sizeof(V.mesh[r].name), "%02X:%02X:%02X", a[2], a[1], a[0]);
    }
    if(nc_upgrade(V.mesh[r].classified, V.mesh[r].hint, m)) {
        V.mesh[r].classified = m.id;
        V.mesh[r].hint = m.hint;
    }
    snprintf(V.mesh[r].last, sizeof(V.mesh[r].last), "%s", BLE_T[type]);
    node_emit("MS B ch%u %02X:%02X:%02X:%02X:%02X:%02X%s %s rssi=%.0f len=%u %s", ch, a[5], a[4], a[3], a[2], a[1], a[0],
              b[0] & 0x40 ? "r" : "p", BLE_T[type], rssi, len, V.mesh[r].name);
    char line[64];
    snprintf(line, sizeof(line), "%.12s %s", V.mesh[r].name, BLE_T[type]);
    log_line(line, V.mesh[r].id);
}

/* IEEE 802.15.4 MAC frame (Zigbee): frame control, sequence, addresses, FCS */
static void zigbee(const uint8_t *b, unsigned n, float rssi, float lqi)
{
    if(n < 5) { V.mesh_bad++; return; }
    uint16_t crc = 0;                                    /* FCS: CRC-16 (ITU-T, reflected, init 0), sent low byte first */
    for(unsigned i = 0; i < n - 2; i++) {
        crc ^= b[i];
        for(int k = 0; k < 8; k++) crc = crc & 1 ? (crc >> 1) ^ 0x8408 : crc >> 1;
    }
    if(crc != (uint16_t)(b[n - 2] | b[n - 1] << 8)) { V.mesh_bad++; return; }
    const unsigned fcf = b[0] | b[1] << 8, type = fcf & 7, dm = (fcf >> 10) & 3, sm = (fcf >> 14) & 3, comp = (fcf >> 6) & 1;
    static const char *const T[8] = {"BCN", "DATA", "ACK", "CMD", "T4", "MP", "FRAG", "EXT"};
    unsigned o = 3, dpan = 0xFFFF, span = 0xFFFF;
    uint32_t src = 0;
    if(dm) { if(o + 2 > n) goto bad; dpan = b[o] | b[o + 1] << 8; o += 2; o += dm == 3 ? 8 : 2; }
    if(sm) {
        if(!comp) { if(o + 2 > n) goto bad; span = b[o] | b[o + 1] << 8; o += 2; } else span = dpan;
        if(o + (sm == 3 ? 8 : 2) > n) goto bad;
        src = sm == 3 ? le32(b + o) : (uint32_t)(b[o] | b[o + 1] << 8);
    }
    char line[64];
    if(!sm) {                                            /* acks and the like: no sender */
        node_emit("MS Z %s seq=%u rssi=%.0f len=%u", T[type], b[2], rssi, n);
        snprintf(line, sizeof(line), "%s seq %u", T[type], b[2]);
        log_line(line, 0);
        return;
    }
    const int r = node_row(src ^ (uint32_t)span << 16, 'Z');
    V.mesh[r].rssi = (int8_t)lroundf(rssi);
    V.mesh[r].snr = (int8_t)lroundf(lqi);
    V.mesh[r].count++;
    V.mesh[r].last_ms = now_ms();
    rssi_hist(r);
    if(sm == 3) snprintf(V.mesh[r].name, sizeof(V.mesh[r].name), "%04X:%06lX", span & 0xFFFF, (unsigned long)(src & 0xFFFFFF));
    else if(!src) snprintf(V.mesh[r].name, sizeof(V.mesh[r].name), "PAN %04X", span & 0xFFFF);   /* the network's coordinator */
    else snprintf(V.mesh[r].name, sizeof(V.mesh[r].name), "%04X:%04lX", span & 0xFFFF, (unsigned long)src);
    snprintf(V.mesh[r].last, sizeof(V.mesh[r].last), "%s", T[type]);
    node_emit("MS Z %s pan=%04X src=%lX rssi=%.0f lqi=%.1f len=%u hdr=%02X%02X %02X %02X%02X%02X%02X%02X%02X%02X%02X", T[type], span & 0xFFFF,
              (unsigned long)src, rssi, lqi, n, b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7], b[8], b[9], b[10]);
    snprintf(line, sizeof(line), "%.12s %s", V.mesh[r].name, T[type]);
    log_line(line, V.mesh[r].id);
    return;
bad:
    V.mesh_bad++;
}

/* Z-Wave (ITU G.9959): home ID, source node, frame control, length, ... */
static void zwave(const uint8_t *b, unsigned n, float rssi, unsigned rate)
{
    if(n < 10 || b[7] != n) { V.mesh_bad++; return; }
    const uint32_t home = (uint32_t)b[0] << 24 | (uint32_t)b[1] << 16 | (uint32_t)b[2] << 8 | b[3];
    const unsigned srcn = b[4], type = b[5] & 15;
    const char *t = type == 1 ? "1CAST" : type == 2 ? "MCAST" : type == 3 ? "ACK" : type == 8 ? "ROUTE" : "OTHER";
    const int r = node_row(home ^ srcn << 24, 'W');
    V.mesh[r].rssi = (int8_t)lroundf(rssi);
    V.mesh[r].count++;
    V.mesh[r].last_ms = now_ms();
    rssi_hist(r);
    snprintf(V.mesh[r].name, sizeof(V.mesh[r].name), "%08lX n%u", (unsigned long)home, srcn & 0xFF);
    snprintf(V.mesh[r].last, sizeof(V.mesh[r].last), "%s", t);
    node_emit("MS W home=%08lX src=%u %s rate=R%u rssi=%.0f len=%u", (unsigned long)home, srcn, t, rate, rssi, n);
    char line[64];
    snprintf(line, sizeof(line), "%.12s %s", V.mesh[r].name, t);
    log_line(line, V.mesh[r].id);
}

static int put(const lr2021_iq_hal *h, uint16_t op, const uint8_t *a, size_t n) { return h->write(h->context, op, a, n); }

/* ---- the P4's second mesh radio: forwarded frames, sends, the TX gate ----
 * The decisions are in mesh_tx.c (host-tested); here: locking, PA reads, lines. */
#define IRQ_PREAMBLE MTX_IRQ_PREAMBLE
#define IRQ_HDR_ERR MTX_IRQ_HDR_ERR
#define IRQ_RX_DONE MTX_IRQ_RX_DONE
#define IRQ_CRC_ERR MTX_IRQ_CRC_ERR
static mtx_state TX = {.dbm = MTX_DBM_MIN, .pa = NAN};
static portMUX_TYPE txmux = portMUX_INITIALIZER_UNLOCKED;
static ml_asm tx_asm;
static unsigned fwd_seq;

static void tx_view(void)
{
    taskENTER_CRITICAL(&txmux);
    V.mtx_armed = TX.armed;
    V.mtx_latch = TX.latch;
    V.mtx_link = TX.armed && TX.by_link;
    V.mtx_dbm = (int8_t)TX.dbm;
    V.mtx_q = TX.n;
    if(TX.pa_ok) V.mtx_pa = TX.pa;
    taskEXIT_CRITICAL(&txmux);
    V.poke++;
}
static float pa_now(uint32_t age_ms)
{
    float c = node_pa_c_fresh(age_ms);
    for(int i = 0; i < 3 && c != c && !age_ms; i++) { vTaskDelay(pdMS_TO_TICKS(5)); c = node_pa_c_fresh(0); }
    return c;
}
static void flush_q(const char *why)
{
    mtx_frame f;
    for(;;) {
        taskENTER_CRITICAL(&txmux);
        const bool got = mtx_pop(&TX, &f);
        taskEXIT_CRITICAL(&txmux);
        if(!got) break;
        V.mtx_fail++;
        node_emit("MT %u fail %s", f.seq, why);
    }
    tx_view();
}
static void disarm(const char *why, bool say)
{
    taskENTER_CRITICAL(&txmux);
    const bool was = mtx_disarm(&TX);
    taskEXIT_CRITICAL(&txmux);
    flush_q(why);
    if(was && say) node_emit("MX disarm %s", why);
}
static void tripped(float c)
{
    flush_q("hot");
    node_emit("MX latch %.1f", c);
}
static void check_link(void)
{
    const bool up = link_up();
    const unsigned g = link_generation();
    taskENTER_CRITICAL(&txmux);
    const bool lost = mtx_link_lost(&TX, up, g);
    taskEXIT_CRITICAL(&txmux);
    if(lost) disarm("link", true);
}
static mtx_why gate_now(uint32_t age_ms)
{
    check_link();
    taskENTER_CRITICAL(&txmux);
    mtx_why w = mtx_ready(&TX);
    taskEXIT_CRITICAL(&txmux);
    if(w != MTX_GO) return w;
    const float c = pa_now(age_ms);
    bool tr = false;
    taskENTER_CRITICAL(&txmux);
    w = mtx_gate(&TX, c, now_ms(), &tr);
    taskEXIT_CRITICAL(&txmux);
    if(tr) tripped(c);
    tx_view();
    return w;
}

static uint32_t irq_seen, irq_polls, irq_pre;
static float rssi_pre_max = -200.0f;

int mesh_arm_cmd(int argc, char **argv)
{
    const char *w = argv[1];
    if(!strcmp(w, "stat")) {
        node_emit("MX stat job=%s frames=%u bad=%u irq=%08lx preambles=%lu polls=%lu rssi_pre=%.1f floor=%.1f", V.mesh_lora ? mesh_preset_tag(V.mesh_preset) : "-",
                  V.mesh_pkts, V.mesh_bad, (unsigned long)irq_seen, (unsigned long)irq_pre, (unsigned long)irq_polls, rssi_pre_max, V.mesh_floor);
        return 0;
    }
    if(!strcmp(w, "tx")) {
        check_link();
        taskENTER_CRITICAL(&txmux);
        const bool a = TX.armed, bl = TX.by_link, la = TX.latch, lv = TX.live, pok = TX.pa_ok;
        const int d = TX.dbm;
        const unsigned qn = TX.n;
        const float pa = TX.pa;
        taskEXIT_CRITICAL(&txmux);
        char pas[12] = "-";
        if(pok) snprintf(pas, sizeof(pas), "%.1f", pa);
        node_emit("MX armed=%d dbm=%d sent=%u fail=%u queued=%u latch=%d pa=%s trip=%.0f clear=%.0f by=%s job=%s",
                  a, d, V.mtx_sent, V.mtx_fail, qn, la, pas, MTX_TRIP, MTX_CLEAR,
                  !a ? "-" : bl ? "link" : "usb", lv ? mesh_preset_tag(V.mesh_preset) : "-");
        return 0;
    }
    if(!node_cmd_from_host()) { node_emit("ER mesh %s host only", w); return 0; }
    if(!strcmp(w, "disarm")) { disarm("disarm", false); node_emit("OK mesh disarm"); return 0; }
    int dbm;
    if(mtx_parse_dbm(argc > 2 ? argv[2] : NULL, &dbm)) { node_emit("ER mesh arm dBm -9..22"); return 0; }
    const float c = pa_now(0);
    const bool by_link = node_cmd_from_link();
    const unsigned g = link_generation();
    taskENTER_CRITICAL(&txmux);
    const mtx_why r = mtx_arm(&TX, dbm, by_link, g, c, now_ms());
    taskEXIT_CRITICAL(&txmux);
    tx_view();
    if(r == MTX_NOPA) { node_emit("ER mesh arm nopa"); return 0; }
    if(r == MTX_HOT) { flush_q("hot"); node_emit("ER mesh arm hot %.1f", c); return 0; }
    node_emit("OK mesh arm %d pa=%.1f by=%s", dbm, c, by_link ? "link" : "usb");
    return 0;
}

int mesh_tx_cmd(int argc, char **argv)
{
    const char *seq = argc > 1 ? argv[1] : "-";
    if(!node_cmd_from_host()) { node_emit("ER mtx %s host only", seq); return 0; }
    const ml_res r = ml_tx_part(&tx_asm, argc, argv);
    if(r == ML_MORE) return 0;
    if(r != ML_DONE) { node_emit("ER mtx %s %s", seq, ml_res_name(r)); return 0; }
    mtx_why w = gate_now(MTX_SEND_AGE_MS);
    if(w == MTX_GO) {
        taskENTER_CRITICAL(&txmux);
        w = mtx_push(&TX, &tx_asm);
        taskEXIT_CRITICAL(&txmux);
        tx_view();
    }
    if(w != MTX_GO) { node_emit("ER mtx %u %s", tx_asm.seq, mtx_why_name(w)); return 0; }
    node_emit("OK mtx %u %u", tx_asm.seq, tx_asm.len);
    return 0;
}

static void forward(const mesh_preset *ps, uint32_t hz, const uint8_t *b, unsigned n, float rssi, float snr)
{
    char l[ML_LINE];
    const unsigned seq = fwd_seq++ & 0xFFFF;
    ml_rx_head(l, sizeof(l), seq, ps->tag, hz, rssi, snr, b, n, now_ms());
    node_emit_raw(l, true);
    for(unsigned k = 1; k <= ml_parts(n); k++)
        if(ml_rx_part(l, sizeof(l), seq, k, b, n) > 0) node_emit_raw(l, false);
    V.mfwd++;
    V.mfwd_ms = now_ms();
    V.mfwd_rssi = (int8_t)lroundf(rssi);
    V.mfwd_snr = (int8_t)lroundf(snr);
    V.mfwd_len = (uint8_t)n;
}

/* runs on the radio task until *stop; the caller restores the IQ setup */
void mesh_run(int pi, uint32_t hz, const ml_lora *lo_in, volatile bool *stop)
{
    if(pi < 0 || pi >= NPRESETS) pi = 0;
    const mesh_preset *ps = &PRESETS[pi];
    if(!hz) hz = ps->hz;
    ml_lora lo = {0};
    const bool is_lora = mesh_preset_lora(pi, &lo);
    if(is_lora && lo_in) lo = *lo_in;
    const unsigned rx_pre = is_lora ? (unsigned)lo.pre : ps->preamble;
    V.mesh_cfg = lo;
    V.mesh_hz = hz; V.mesh_preset = (uint8_t)pi; V.mesh_pkts = 0; V.mesh_bad = 0; irq_seen = irq_polls = irq_pre = 0; rssi_pre_max = -200.0f;
    V.mesh_n = 0; V.mesh_log_head = 0;
    memset(V.mesh, 0, sizeof(V.mesh));
    const lr2021_iq_hal *h = radio_hal_n(0);
    h->lock(h->context);                 /* a clean chip: no IQ session patches left behind */
    int e = h->reset(h->context);
    h->unlock(h->context);
    if(e) { node_emit("ER mesh reset %d", e); return; }
    lr2021_iq_rx rx = radio_dev_n(0)->rx;
    rx.frequency_hz = hz; rx.route = 0; rx.bandwidth_hz = 125000; rx.gain_step = 0; rx.boost = 4;
    rx.path = LR2021_IQ_PATH_AUTO;
    uint16_t errs = 0;
    e = radio_apply_n(0, &rx, &errs);
    const lr2021_iq_dev *dv = radio_dev_n(0);
    const uint32_t thz = (uint32_t)llround(hz / (1.0 + dv->board.freq_ppb * 1e-9));
    const uint8_t freq[4] = {(uint8_t)(thz >> 24), (uint8_t)(thz >> 16), (uint8_t)(thz >> 8), (uint8_t)thz};
    const uint8_t rxpath[2] = {dv->profile.rx_path, dv->profile.rx_boost};
    const uint32_t bw_hz = is_lora ? (uint32_t)lo.bw_hz : 125000u;
    const uint8_t bw = bw_hz == 62500u ? 0x03 : bw_hz == 125000u ? 0x04 : bw_hz == 250000u ? 0x05 : 0x06;
    const bool ldro = ((uint64_t)1 << lo.sf) * 1000000ull >= 16000ull * bw_hz;
    const uint8_t sync = (uint8_t)lo.sync;
    const uint8_t mod[2] = {(uint8_t)(lo.sf << 4 | bw), (uint8_t)((lo.cr - 4) << 4 | (ldro ? 1 : 0))};
    const uint8_t pkt[4] = {(uint8_t)(rx_pre >> 8), (uint8_t)rx_pre, 255, 2};    /* explicit header, CRC on, IQ normal */
    const uint8_t all[4] = {0xFF, 0xFF, 0xFF, 0xFF}, cont[3] = {0xFF, 0xFF, 0xFF};
    if(!e) {
        h->lock(h->context);
        e = h->standby(h->context);
        if(ps->mode <= PM_MC) {
            if(!e) e = put(h, 0x0220, mod, 2);
            if(!e) e = put(h, 0x0200, freq, 4);     /* the frequency again after the modulation, as LakeShark and RadioLib do */
            if(!e) e = put(h, 0x0221, pkt, 4);
            if(!e) e = put(h, 0x0223, &sync, 1);
            uint32_t tol = 0;                   /* frequency error up to a third of the bandwidth (datasheet 9.7) */
            if(!e) e = h->read32(h->context, 0xF30A2C, &tol);
            if(!e) e = h->write32(h->context, 0xF30A2C, (tol & ~0x00030000u) | 0x00010000u);
        } else {
            const uint8_t type = ps->mode == PM_BLE ? 0x03 : ps->mode == PM_ZB ? 0x0D : 0x0C;
            if(!e) e = put(h, 0x0207, &type, 1);
            if(!e) e = put(h, 0x0200, freq, 4);
            if(!e) e = put(h, 0x0201, rxpath, 2);
            if(ps->mode == PM_BLE) {
                unsigned seed = 0x40u | ps->ch, whit = 0;  /* whitening seeds with the channel, bit reversed */
                for(unsigned i = 0; i < 7; i++) whit |= ((seed >> i) & 1u) << (6 - i);
                const uint8_t bm[2] = {0, 0xFF};
                const uint8_t bc[9] = {0x00, (uint8_t)whit, 0x55, 0x55, 0x55, 0x8E, 0x89, 0xBE, 0xD6};
                if(!e) e = put(h, 0x0260, bm, 2);
                if(!e) e = put(h, 0x0261, bc, 9);
            } else if(ps->mode == PM_ZB) {
                const uint8_t zp[6] = {0, 0xFF, 127, 0, 32, 1};   /* PN32, auto width, any length, FCS kept */
                if(!e) e = put(h, 0x029F, zp, 6);
            } else {
                /* rate R1, 222 kHz filter, any length, FCS kept; the US scan: R1 908.42, R2 908.40, R3 916.00 */
                const uint8_t zp[8] = {1, 225, 0, 255, 0, 0, 32, 1};
                uint8_t sc[19] = {0x30, 1 | 2 << 2 | 3 << 4, 0, 1};
                static const uint32_t ZH[3] = {908420000u, 908400000u, 916000000u};
                static const uint8_t ZD[3] = {19, 34, 8};
                for(int i = 0; i < 3; i++) {
                    const uint32_t z = (uint32_t)llround(ZH[i] / (1.0 + dv->board.freq_ppb * 1e-9));
                    sc[4 + 5 * i] = (uint8_t)(z >> 24); sc[5 + 5 * i] = (uint8_t)(z >> 16);
                    sc[6 + 5 * i] = (uint8_t)(z >> 8); sc[7 + 5 * i] = (uint8_t)z; sc[8 + 5 * i] = ZD[i];
                }
                if(!e) e = put(h, 0x0297, zp, 8);
                if(!e) e = put(h, 0x029C, sc, 19);
            }
            if(!e) e = put(h, 0x0200, freq, 4);     /* the frequency again after the modem setup */
        }
        if(!e) e = put(h, 0x0116, all, 4);
        if(!e) e = h->clear_fifo(h->context);
        if(!e) e = ps->mode == PM_ZW ? put(h, 0x029D, NULL, 0) : put(h, 0x020C, cont, 3);
        h->unlock(h->context);
    }
    if(e) { node_emit("ER mesh radio %d", e); return; }
    if(is_lora) node_emit("OK mesh %s %.4f sf%u bw%u cr%u sync=%02X pre=%u", ps->name, hz / 1e6, lo.sf,
                          (unsigned)(bw_hz / 1000), lo.cr, sync, lo.pre);
    else node_emit("OK mesh %s %.4f", ps->name, hz / 1e6);
    V.poke++;
    uint8_t buf[256];
    float fsum = 0;
    unsigned fn = 0, tick = 0;
    V.mesh_floor = NAN;
    taskENTER_CRITICAL(&txmux);
    mtx_job(&TX, is_lora, hz);
    taskEXIT_CRITICAL(&txmux);
    V.mesh_lora = is_lora;
    mtx_lbt lbt = {0};
    uint32_t pa_ms = now_ms();
    const uint32_t hdr_ms = is_lora ? ml_airtime_ms(&lo, 24) : 0;
    static mtx_frame f;
    bool have = false;
    while(!*stop) {
        if(is_lora) {
            const uint32_t t = now_ms();
            if(tick % 100 == 0) check_link();
            taskENTER_CRITICAL(&txmux);
            const bool watch = TX.armed || TX.latch;
            taskEXIT_CRITICAL(&txmux);
            if(watch && t - pa_ms > MTX_TICK_MS) {
                pa_ms = t;
                const float c = pa_now(MTX_TICK_MS);
                taskENTER_CRITICAL(&txmux);
                const bool tr = mtx_tick(&TX, c, now_ms());
                taskEXIT_CRITICAL(&txmux);
                if(tr) tripped(c);
                tx_view();
            }
            if(!have) {
                taskENTER_CRITICAL(&txmux);
                have = mtx_pop(&TX, &f);
                taskEXIT_CRITICAL(&txmux);
                if(have) { mtx_lbt_start(&lbt, t); tx_view(); }
            }
            if(have) {
                taskENTER_CRITICAL(&txmux);
                const mtx_why w = mtx_ready(&TX);
                const int d = TX.dbm;
                taskEXIT_CRITICAL(&txmux);
                if(w != MTX_GO) { V.mtx_fail++; node_emit("MT %u fail %s", f.seq, mtx_why_name(w)); have = false; V.poke++; }
                else if(mtx_lbt_go(&lbt, t)) {
                    uint32_t took = 0;
                    const int te = mtx_send(h, &f, &lo, d, rx_pre, &took);
                    have = false;
                    lbt.busy = false;
                    V.mtx_ms = now_ms();
                    V.mtx_len = (uint8_t)f.len;
                    if(te) { V.mtx_fail++; node_emit("MT %u fail radio %d", f.seq, te); }
                    else { V.mtx_sent++; node_emit("MT %u sent %u %lu %d", f.seq, f.len, (unsigned long)took, d); }
                    V.poke++;
                    continue;
                }
            }
        }
        vTaskDelay(pdMS_TO_TICKS(10));
        uint8_t irq[4] = {0}, rs[2] = {0};
        const bool floor_now = ++tick % 25 == 0;   /* the band's floor, 4 reads a second, averaged over 8 */
        h->lock(h->context);
        e = h->read(h->context, 0x0117, irq, 4);
        if(!e && floor_now) e = h->read(h->context, 0x020B, rs, 2);
        h->unlock(h->context);
        if(e) continue;
        if(floor_now) {
            fsum += -(float)(((unsigned)rs[0] << 1) | (rs[1] & 1u)) / 2.0f;
            if(++fn == 8) { V.mesh_floor = fsum / 8; fsum = 0; fn = 0; }
        }
        const uint32_t q = (uint32_t)irq[0] << 24 | (uint32_t)irq[1] << 16 | (uint32_t)irq[2] << 8 | irq[3];
        irq_polls++; irq_seen |= q;
        if(q & IRQ_PREAMBLE) {
            irq_pre++;
            uint8_t ri[2] = {0};
            h->lock(h->context);
            const int re = h->read(h->context, 0x020B, ri, 2);
            h->unlock(h->context);
            const float r = -(float)(((unsigned)ri[0] << 1) | (ri[1] & 1u)) / 2.0f;
            if(!re && r > rssi_pre_max) rssi_pre_max = r;
        }
        if(is_lora) mtx_lbt_irq(&lbt, q, now_ms(), hdr_ms);
        if(q & ((1u << 22) | (1u << 9))) { V.mesh_bad++; V.poke++; }   /* CRC or header error: something, not readable */
        if(!(q & (1u << 18)) || (q & (1u << 22))) {
            if(q & ((1u << 22) | (1u << 9))) { h->lock(h->context); h->clear_fifo(h->context); h->unlock(h->context); }
            continue;
        }
        uint8_t ln[2] = {0}, st[9] = {0};
        unsigned n = 0;
        float rssi = 0, snr = 0;
        h->lock(h->context);
        if(ps->mode <= PM_MC) {
            e = h->read(h->context, 0x0212, ln, 2);
            if(!e) e = h->read(h->context, 0x022A, st, 9);
            n = (unsigned)ln[0] << 8 | ln[1];
            snr = (float)(int8_t)st[2] / 4.0f;
            rssi = -(float)(((unsigned)st[3] << 1) | ((st[5] >> 1) & 1u)) / 2.0f;
        } else if(ps->mode == PM_BLE) {
            e = h->read(h->context, 0x0265, st, 6);
            n = (unsigned)st[0] << 8 | st[1];
            rssi = -(float)(((unsigned)st[2] << 1) | ((st[4] >> 2) & 1u)) / 2.0f;
            snr = st[5] / 4.0f;
        } else if(ps->mode == PM_ZB) {
            e = h->read(h->context, 0x02A1, st, 7);
            n = (unsigned)st[1] << 8 | st[2];
            rssi = -((int)st[3] * 2 + ((st[5] >> 2) & 1)) * 0.5f;
            snr = st[6] / 4.0f;
        } else {
            e = h->read(h->context, 0x029A, st, 7);
            n = (unsigned)st[0] << 8 | st[1];
            rssi = -(float)st[2] - ((st[5] >> 2) & 1) * 0.5f;
            snr = st[4];                         /* the rate the frame came at */
        }
        if(n > sizeof(buf)) n = sizeof(buf);
        if(!e && n) e = h->read_fifo(h->context, buf, n);
        h->clear_fifo(h->context);
        h->unlock(h->context);
        if(e || !n) { V.mesh_bad++; continue; }
        V.mesh_pkts++;
        if(is_lora) forward(ps, hz, buf, n, rssi, snr);
        if(ps->mode == PM_MC) meshcore(buf, n, rssi, snr);
        else if(ps->mode == PM_MT) meshtastic(buf, n, rssi, snr, ps);
        else if(ps->mode == PM_BLE) ble(buf, n, rssi, ps->ch);
        else if(ps->mode == PM_ZB) zigbee(buf, n, rssi, snr);
        else zwave(buf, n, rssi, (unsigned)snr);
        V.poke++;
    }
    taskENTER_CRITICAL(&txmux);
    mtx_job(&TX, false, 0);
    taskEXIT_CRITICAL(&txmux);
    V.mesh_lora = 0;
    if(have) { V.mtx_fail++; node_emit("MT %u fail nojob", f.seq); }
    flush_q("nojob");
}
