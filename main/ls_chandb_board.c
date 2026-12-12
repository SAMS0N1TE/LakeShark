#include "ls_chandb_board.h"
#include "ls_chandb.h"
#include "ls_decoded.h"
#include "ls_location.h"
#include "ls_time.h"
#include "esp_attr.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include <stdatomic.h>
#include <strings.h>
#include <string.h>
#include <time.h>

typedef struct {
    uint32_t hz, id, wacn;
    uint16_t nac, sysid;
    uint8_t mode, have, rfss, site, cc;
} observation_key_t;

static EXT_RAM_BSS_ATTR struct {
    observation_key_t key;
    int64_t at;
} recent[8];

static portMUX_TYPE guard = portMUX_INITIALIZER_UNLOCKED;
static atomic_uint state;
static atomic_uint last_save_ms;

static unsigned now_ms(void)
{
    return (unsigned)(esp_timer_get_time() / 1000);
}

void ls_chandb_board_start(void)
{
    unsigned idle = 0;
    if (!atomic_compare_exchange_strong(&state, &idle, 1)) return;
    ls_chandb_set_path(LS_CHANDB_PATH);
    ls_chandb_load();
    bool ready = ls_chandb_init();
    atomic_store(&last_save_ms, now_ms());
    atomic_store(&state, ready ? 2 : 0);
}

bool ls_chandb_board_ready(void)
{
    return atomic_load(&state) == 2;
}

bool ls_chandb_board_save(void)
{
    if (!ls_chandb_board_ready()) return false;
    atomic_store(&last_save_ms, now_ms());
    return ls_chandb_save();
}

void ls_chandb_board_tick(void)
{
    if (!ls_chandb_board_ready()) return;
    unsigned now = now_ms(), last = atomic_load(&last_save_ms);
    if (now - last >= 60000 && atomic_compare_exchange_strong(&last_save_ms, &last, now)
        && ls_chandb_dirty()) ls_chandb_save();
}

static bool admit(const ls_chan_obs_t *o)
{
    observation_key_t key = {
        .hz = o->hz, .id = o->id, .mode = o->mode, .have = o->have,
        .nac = o->nac, .wacn = o->wacn, .sysid = o->sysid,
        .rfss = o->rfss, .site = o->site, .cc = o->cc
    };
    int slot = 0;
    portENTER_CRITICAL(&guard);
    int64_t now = esp_timer_get_time();
    for (int i = 0; i < 8; ++i) {
        const observation_key_t *k = &recent[i].key;
        if (!k->hz) { slot = i; break; }
        if (k->hz == key.hz && k->mode == key.mode && k->id == key.id &&
            k->have == key.have && k->wacn == key.wacn && k->nac == key.nac &&
            k->sysid == key.sysid && k->rfss == key.rfss && k->site == key.site && k->cc == key.cc) {
            if (now - recent[i].at < 10000000) {
                portEXIT_CRITICAL(&guard);
                return false;
            }
            slot = i;
            break;
        }
        if (recent[i].at < recent[slot].at) slot = i;
    }
    recent[slot].key = key;
    recent[slot].at = now;
    portEXIT_CRITICAL(&guard);
    return true;
}

static void observe(ls_chan_obs_t *o)
{
    if (!o->hz || !ls_chandb_board_ready() || !admit(o)) return;
    o->source = LS_CHS_DECODER;
    o->rssi10 = INT16_MIN;
    o->have_pos = ls_location_here(&o->lat, &o->lon) != LS_LOC_SRC_NONE;
    if (ls_time_is_synced()) o->unix_s = (uint32_t)time(NULL);
    ls_chandb_observe(o);
}

static bool mentions_meshtastic(const char *s, size_t size)
{
    for (size_t i = 0; i + 10 <= size && s[i]; ++i)
        if (!strncasecmp(s + i, "Meshtastic", 10)) return true;
    return false;
}

void ls_decoded_tap(const ls_decoded_t *d)
{
    if (!strncmp(d->source, "sim", sizeof(d->source))) return;
    ls_chan_obs_t o = { .hz = d->freq_hz };
    switch (d->kind) {
    case LS_DECODED_PAGE:
        if (!strncasecmp(d->from, "POCSAG", sizeof(d->from))) o.mode = LS_CH_POCSAG;
        else if (!strncasecmp(d->from, "FLEX", sizeof(d->from))) o.mode = LS_CH_FLEX;
        else return;
        o.have = LS_CHO_ID;
        break;
    case LS_DECODED_APRS: o.mode = LS_CH_APRS; break;
    case LS_DECODED_AIS: o.mode = LS_CH_AIS; o.have = LS_CHO_ID; break;
    case LS_DECODED_ADSB:
        o.mode = LS_CH_ADSB;
        o.have = LS_CHO_ID;
        if (!o.hz) o.hz = 1090000000;
        break;
    case LS_DECODED_MESH:
        o.mode = mentions_meshtastic(d->source, sizeof(d->source)) ||
                 mentions_meshtastic(d->from, sizeof(d->from)) ? LS_CH_MESHTASTIC : LS_CH_MESHCORE;
        break;
    case LS_DECODED_P25: o.mode = LS_CH_P25; o.have = d->address ? LS_CHO_ID : 0; break;
    case LS_DECODED_ACARS: o.mode = LS_CH_ACARS; break;
    case LS_DECODED_LORA: o.mode = LS_CH_LORA; break;
    default: return;
    }
    if (o.have & LS_CHO_ID) o.id = d->address;
    observe(&o);
}

void ls_chandb_board_p25(uint32_t hz, int nac, int wacn, int sysid, int rfss, int site)
{
    ls_chan_obs_t o = { .hz = hz, .mode = LS_CH_P25 };
    if ((unsigned)nac <= 0xfff) { o.have |= LS_CHO_NAC; o.nac = nac; }
    if ((unsigned)wacn <= 0xfffff) { o.have |= LS_CHO_WACN; o.wacn = wacn; }
    if ((unsigned)sysid <= 0xfff) { o.have |= LS_CHO_SYSID; o.sysid = sysid; }
    if ((unsigned)rfss <= 255 && (unsigned)site <= 255) {
        o.have |= LS_CHO_SITE;
        o.rfss = rfss;
        o.site = site;
    }
    if (o.have) observe(&o);
}

void ls_chandb_board_dmr(uint32_t hz, unsigned cc, uint32_t tg)
{
    if (cc > 15) return;
    ls_chan_obs_t o = { .hz = hz, .mode = LS_CH_DMR, .cc = cc, .have = LS_CHO_CC };
    if (tg) { o.have |= LS_CHO_ID; o.id = tg; }
    observe(&o);
}
