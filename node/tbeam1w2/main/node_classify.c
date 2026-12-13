/* GPL-3.0-or-later. Port of the exact AD checks in P4 ls_sweep.c and the
 * built-in rows in data/wardrive/sigs.txt. The node keeps these in flash. */
#include "node_classify.h"
#include "ls_ble_ad.h"
#include <ctype.h>
#include <string.h>

enum {
    FLOCK_CAM = NC_RID + 1, FLOCK_OUI, FLOCK_PENGUIN, FLOCK_BATTERY, PIGVISION, RAVEN,
    AXON, IPRO, BODYCAM, CRADLEPOINT, DJI, TELLO, PARROT, SKYDIO, SKIMMER_HC, SKIMMER_RN,
    FLIPPER, PINEAPPLE, DEAUTHER, PWNAGOTCHI, OMG, META, HEYCYAN, SPECTACLES, TESLA,
    OBD, RING, VERKADA, AXIS
};

static const struct { const char *label, *token; uint8_t category; } classes[] = {
    [0] = {"", "-", NC_OTHER},
    [NC_FINDMY] = {"APPLE FIND MY", "findmy", NC_TRACKER},
    [NC_TILE] = {"TILE", "tile", NC_TRACKER},
    [NC_SMARTTAG] = {"SAMSUNG SMARTTAG", "smarttag", NC_TRACKER},
    [NC_CHIPOLO] = {"CHIPOLO", "chipolo", NC_TRACKER},
    [NC_FINDHUB] = {"GOOGLE FIND HUB TAG", "fmdn", NC_TRACKER},
    [NC_APPLE] = {"APPLE", "apple", NC_OTHER},
    [NC_MSFT] = {"MICROSOFT", "msft", NC_OTHER},
    [NC_SAMSUNG] = {"SAMSUNG", "samsung", NC_OTHER},
    [NC_GOOGLE] = {"GOOGLE", "google", NC_OTHER},
    [NC_FASTPAIR] = {"FAST PAIR", "fastpair", NC_OTHER},
    [NC_BEACON] = {"IBEACON", "beacon", NC_OTHER},
    [NC_GENERIC_SENSOR] = {"SENSOR", "sensor", NC_SENSOR},
    [NC_HID] = {"HID", "hid", NC_OTHER},
    [NC_AUDIO] = {"APPLE PAIRING", "audio", NC_OTHER},
    [NC_DULT] = {"TRACKER (DULT)", "dult", NC_TRACKER},
    [NC_RID] = {"ASTM REMOTE ID", "remote-id", NC_DRONE},
    [FLOCK_CAM] = {"FLOCK CAMERA", "flock-cam", NC_FLOCK},
    [FLOCK_OUI] = {"FLOCK SAFETY", "flock-oui", NC_FLOCK},
    [FLOCK_PENGUIN] = {"FLOCK PENGUIN BATTERY", "flock-penguin", NC_FLOCK},
    [FLOCK_BATTERY] = {"FLOCK EXT BATTERY", "flock-battery", NC_FLOCK},
    [PIGVISION] = {"PIGVISION (FLOCK)", "flock-pigvision", NC_FLOCK},
    [RAVEN] = {"RAVEN GUNSHOT SENSOR", "raven", NC_SENSOR},
    [AXON] = {"AXON BODY CAM / TASER", "axon", NC_POLICE},
    [IPRO] = {"I-PRO BODY CAM", "ipro-cam", NC_POLICE},
    [BODYCAM] = {"BODYCAM NAME HINT", "bodycam-name", NC_POLICE},
    [CRADLEPOINT] = {"CRADLEPOINT ROUTER", "cradlepoint", NC_POLICE},
    [DJI] = {"DJI", "dji", NC_DRONE},
    [TELLO] = {"DJI TELLO", "tello", NC_DRONE},
    [PARROT] = {"PARROT", "parrot", NC_DRONE},
    [SKYDIO] = {"SKYDIO", "skydio", NC_DRONE},
    [SKIMMER_HC] = {"BT SERIAL (SKIMMER?)", "skimmer-hc", NC_SKIMMER},
    [SKIMMER_RN] = {"RN41/42 (SKIMMER?)", "skimmer-rn", NC_SKIMMER},
    [FLIPPER] = {"FLIPPER ZERO", "flipper", NC_HACKTOOL},
    [PINEAPPLE] = {"WIFI PINEAPPLE", "pineapple", NC_HACKTOOL},
    [DEAUTHER] = {"ESP8266 DEAUTHER", "deauther", NC_HACKTOOL},
    [PWNAGOTCHI] = {"PWNAGOTCHI", "pwnagotchi", NC_HACKTOOL},
    [OMG] = {"O.MG CABLE", "omg-cable", NC_HACKTOOL},
    [META] = {"META / RAY-BAN GLASSES", "meta-glasses", NC_WEARABLE},
    [HEYCYAN] = {"HEYCYAN GLASSES", "heycyan", NC_WEARABLE},
    [SPECTACLES] = {"SNAP SPECTACLES", "spectacles", NC_WEARABLE},
    [TESLA] = {"TESLA", "tesla-key", NC_VEHICLE},
    [OBD] = {"OBD-II DONGLE", "obd-dongle", NC_VEHICLE},
    [RING] = {"RING CAMERA", "ring", NC_CAMERA},
    [VERKADA] = {"VERKADA CAMERA", "verkada", NC_CAMERA},
    [AXIS] = {"AXIS CAMERA", "axis", NC_CAMERA},
};

static unsigned valid_id(unsigned id) { return id < sizeof(classes) / sizeof(*classes) ? id : 0; }
const char *nc_label(uint8_t id) { return classes[valid_id(id)].label; }
const char *nc_token(uint8_t id) { return classes[valid_id(id)].token; }
unsigned nc_category(uint8_t id) { return classes[valid_id(id)].category; }

enum { WIFI = 1, BLE = 2, BOTH = WIFI | BLE };
/* Stronger signatures before name hints. Wi-Fi local and BLE random
 * addresses skip OUI matching. Cradlepoint and shared OUIs are hints. */
static const struct { uint32_t oui; uint8_t id, radio; bool hint; } ouis[] = {
    {0xb41e52, FLOCK_OUI, BOTH, false}, {0x0025df, AXON, BOTH, false},
    {0xd42dc5, IPRO, BOTH, false}, {0x003044, CRADLEPOINT, WIFI, true}, {0x00e01c, CRADLEPOINT, WIFI, true},
    {0x0c9ae6, DJI, BOTH, false}, {0x8c5823, DJI, BOTH, false}, {0x04a85a, DJI, BOTH, false},
    {0x58b858, DJI, BOTH, false}, {0xe47a2c, DJI, BOTH, false}, {0x60601f, DJI, BOTH, false},
    {0x481cb9, DJI, BOTH, false}, {0x34d262, DJI, BOTH, false},
    {0x00121c, PARROT, WIFI, false}, {0x00267e, PARROT, WIFI, false}, {0x9003b7, PARROT, WIFI, false},
    {0x903ae6, PARROT, WIFI, false}, {0xa0143d, PARROT, WIFI, false}, {0x381d14, SKYDIO, WIFI, false},
    {0x000666, SKIMMER_RN, BLE, true}, {0x80e126, FLIPPER, BLE, false}, {0x80e127, FLIPPER, BLE, false},
    {0x001337, PINEAPPLE, WIFI, false}, {0x7c2a9e, META, BLE, true}, {0xcc660a, META, BLE, true},
    {0xf40343, META, BLE, true}, {0x5ce91e, META, BLE, true}, {0x985949, META, BLE, true},
    {0x80aa1c, META, BLE, true}, {0x384712, META, BLE, true},
    {0x187f88, RING, WIFI, true}, {0x242bd6, RING, WIFI, true}, {0x343ea4, RING, WIFI, true},
    {0x54e019, RING, WIFI, true}, {0x5c475e, RING, WIFI, true}, {0x649a63, RING, WIFI, true},
    {0x90486c, RING, WIFI, true}, {0x9c7613, RING, WIFI, true}, {0xac9fc3, RING, WIFI, true},
    {0xc4dbad, RING, WIFI, true}, {0xcc3bfb, RING, WIFI, true}, {0xe0a700, VERKADA, WIFI, false},
    {0x00408c, AXIS, WIFI, false}, {0xaccc8e, AXIS, WIFI, false},
};

static const struct { const char *glob; uint8_t id, radio; } names[] = {
    {"Flock-######", FLOCK_CAM, WIFI}, {"Flock", FLOCK_CAM, WIFI},
    {"Flock Camera net.", FLOCK_CAM, WIFI}, {"Penguin-%%%%%%%%%%", FLOCK_PENGUIN, BOTH},
    {"FS Ext Battery", FLOCK_BATTERY, BOTH}, {"Pigvision*", PIGVISION, WIFI},
    {"*bodycam*", BODYCAM, BLE}, {"IBR600-###", CRADLEPOINT, WIFI}, {"MBR1400-###", CRADLEPOINT, WIFI},
    {"TELLO-*", TELLO, WIFI}, {"RMTT-*", TELLO, WIFI},
    {"HC-05", SKIMMER_HC, BLE}, {"HC-06", SKIMMER_HC, BLE}, {"HC-03", SKIMMER_HC, BLE},
    {"RNBT-????", SKIMMER_RN, BLE}, {"*Flipper*", FLIPPER, BLE}, {"Pineapple_####", PINEAPPLE, WIFI},
    {"pwned", DEAUTHER, WIFI}, {"*pwnagotchi*", PWNAGOTCHI, WIFI}, {"O.MG", OMG, WIFI},
    {"*Ray-Ban*", META, BLE}, {"*rayban*", META, BLE}, {"*Wayfarer*", META, BLE}, {"*Oakley Meta*", META, BLE},
    {"*HeyCyan*", HEYCYAN, BLE},
    {"S################C", TESLA, BLE}, {"S################D", TESLA, BLE},
    {"S################P", TESLA, BLE}, {"S################R", TESLA, BLE},
    {"OBDII", OBD, WIFI}, {"OBD2", OBD, WIFI}, {"WIFI_OBDII", OBD, WIFI}, {"*VLINK*", OBD, WIFI},
    {"Ring-######", RING, WIFI}, {"Ring Setup*", RING, WIFI},
};

static bool name_char(unsigned char pattern, unsigned char c)
{
    switch(pattern) {
    case '?': return true;
    case '#': return isxdigit(c) != 0;
    case '%': return isdigit(c) != 0;
    default: return tolower(pattern) == tolower(c);
    }
}

static bool glob(const char *p, const char *s)
{
    const char *star = NULL, *retry = NULL;
    while(*s) {
        const unsigned char c = (unsigned char)*s;
        if(*p == '*') { star = ++p; retry = s; continue; }
        if(name_char((unsigned char)*p, c)) {
            p++; s++; continue;
        }
        if(!star) return false;
        p = star; s = ++retry;
    }
    while(*p == '*') p++;
    return !*p;
}

static nc_match_t match(uint8_t id, bool hint) { return (nc_match_t){id, NC_UNKNOWN, hint}; }

static nc_match_t signature(unsigned radio, const uint8_t *mac, const char *name)
{
    if(mac) {
        const uint32_t prefix = (uint32_t)mac[0] << 16 | mac[1] << 8 | mac[2];
        for(size_t i = 0; i < sizeof(ouis) / sizeof(*ouis); i++)
            if((ouis[i].radio & radio) && ouis[i].oui == prefix) return match(ouis[i].id, ouis[i].hint);
    }
    if(name && *name) for(size_t i = 0; i < sizeof(names) / sizeof(*names); i++)
        if((names[i].radio & radio) && glob(names[i].glob, name)) return match(names[i].id, true);
    return match(0, false);
}

nc_match_t nc_wifi(const uint8_t mac[6], const char *ssid)
{
    static const uint8_t pwn[6] = {0xde, 0xad, 0xbe, 0xef, 0xde, 0xad};
    if(mac && !memcmp(mac, pwn, 6)) return match(PWNAGOTCHI, false);
    return signature(WIFI, mac && !(mac[0] & 2) ? mac : NULL, ssid);
}

static unsigned le16(const uint8_t *p) { return p[0] | p[1] << 8; }

static nc_match_t service(unsigned uuid)
{
    switch(uuid) {
    case 0xfeed: case 0xfeec: case 0xfd84: return match(NC_TILE, false);
    case 0xfe33: return match(NC_CHIPOLO, false);
    case 0xfd5a: return match(NC_SMARTTAG, true);
    case 0xfc81: case 0xfe6b: case 0xfe6c: return match(AXON, false);
    case 0x3100: case 0x3200: case 0x3300: case 0x3400: case 0x3500: return match(RAVEN, false);
    case 0x3081: case 0x3082: case 0x3083: return match(FLIPPER, false);
    case 0xfd5f: return match(META, true);
    case 0xfe2c: return match(NC_FASTPAIR, false);
    case 0x181a: case 0x181b: case 0xfcd2: return match(NC_GENERIC_SENSOR, false);
    case 0x1812: return match(NC_HID, false);
    default: return match(0, false);
    }
}

static nc_match_t company(unsigned id, const uint8_t *p, size_t n)
{
    switch(id) {
    case 0x004c:
        return match(n > 2 && p[2] == 2 ? NC_BEACON : n > 2 && p[2] == 7 ? NC_AUDIO : NC_APPLE, false);
    case 0x0006: return match(NC_MSFT, false);
    case 0x0075: return match(NC_SAMSUNG, false);
    case 0x00e0: return match(NC_GOOGLE, false);
    case 0x09c8: return match(FLOCK_PENGUIN, false);
    case 0x034d: return match(AXON, false);
    case 0x067c: return match(NC_TILE, false);
    case 0x08aa: return match(DJI, false);
    case 0x01ab: case 0x058e: case 0x0d53: return match(META, true);
    case 0x03c2: return match(SPECTACLES, false);
    default: return match(0, false);
    }
}

static unsigned rank(nc_match_t m)
{
    if(!m.id) return 0;
    if(m.owner || m.id == NC_RID) return 5;
    if(m.id > NC_DULT) return m.hint ? 3 : 4;
    if(nc_category(m.id) == NC_TRACKER) return m.hint ? 3 : 4;
    return 1;
}

bool nc_upgrade(uint8_t previous, bool previous_hint, nc_match_t next)
{
    const nc_match_t current = match(previous, previous_hint);
    return rank(next) > rank(current);
}

static void prefer(nc_match_t *out, nc_match_t m)
{
    if(rank(m) > rank(*out)) *out = m;
}

nc_match_t nc_ble(const uint8_t mac[6], bool random, const uint8_t *ad, size_t len,
                  char *name, size_t cap)
{
    char local[64] = "";
    bool complete = false, samsung = false;
    size_t off = 0;
    ls_ble_ad_field_t f;
    nc_match_t out = {0}, dult = {0};
    int rc;
    if(cap) *name = 0;
    while((rc = ls_ble_ad_next(ad, len, &off, &f)) > 0) {
        const uint8_t *p = f.data;
        const size_t n = f.len;
        if((f.type == 2 || f.type == 3) && n % 2) return match(0, false);
        if((f.type == 4 || f.type == 5) && n % 4) return match(0, false);
        if((f.type == 6 || f.type == 7) && n % 16) return match(0, false);
        if(f.type == 9 || (f.type == 8 && !complete)) {
            const size_t k = n < sizeof(local) - 1 ? n : sizeof(local) - 1;
            for(size_t i = 0; i < k; i++) local[i] = p[i] >= 32 && p[i] < 127 ? (char)p[i] : '_';
            local[k] = 0;
            complete = f.type == 9;
        }
        if(n < 2) continue;
        const unsigned id = le16(p);
        if(f.type == 0xff) {
            samsung |= id == 0x0075;
            if(id == 0x004c && (n == 29 || n == 6) && p[2] == 0x12 && p[3] == n - 4)
                prefer(&out, (nc_match_t){NC_FINDMY, n == 6 || (p[4] & 4) ? NC_NEAR : NC_SEPARATED, false});
            else prefer(&out, company(id, p, n));
        }
        if(f.type == 2 || f.type == 3)
            for(size_t i = 0; i + 1 < n; i += 2) prefer(&out, service(le16(p + i)));
        if(f.type != 0x16) continue;
        if(id == 0xfcb2 && n >= 4)
            dult = (nc_match_t){NC_DULT, (p[3] & 1) ? NC_NEAR : NC_SEPARATED, false};
        else if(id == 0xfeaa && (n == 23 || n == 24 || n == 35 || n == 36) && (p[2] == 0x40 || p[2] == 0x41))
            prefer(&out, (nc_match_t){NC_FINDHUB, p[2] == 0x41 ? NC_SEPARATED : NC_NEAR, false});
        else if(id == 0xfffa && n >= 5 && p[2] == 0x0d)
            prefer(&out, match(NC_RID, true));
        else prefer(&out, service(id));
    }
    if(rc < 0) return match(0, false);
    if(cap) {
        const size_t k = strlen(local) < cap - 1 ? strlen(local) : cap - 1;
        memcpy(name, local, k);
        name[k] = 0;
    }
    if(samsung && glob("*SmartTag*", local)) prefer(&out, match(NC_SMARTTAG, false));
    if(dult.id) {
        if(nc_category(out.id) != NC_TRACKER) out = dult;
        else out.owner = dult.owner;
    }
    prefer(&out, signature(BLE, random ? NULL : mac, local));
    return out;
}
