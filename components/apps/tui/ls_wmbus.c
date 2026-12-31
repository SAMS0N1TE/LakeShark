/* See ls_wmbus.h. */

#include "ls_wmbus.h"

#include <string.h>

static const char *const NAMES[LAP_METER_PROFILES] = { "S", "T", "C A", "C B" };

static int known(int profile) { return profile >= 0 && profile < LAP_METER_PROFILES ? profile : LAP_METER_T; }

const char *lsw_profile_name(int profile) { return NAMES[known(profile)]; }

uint32_t lsw_profile_hz(int profile)
{
    lap_packet_config_t c;
    return lap_meter_config((lap_meter_profile_t)known(profile), 0, &c) ? (uint32_t)c.frequency_hz : 0;
}

void lsw_find_size(lsw_store_t *s)
{
    s->bytes = 0;
    s->too_long = false;
    s->seq++;
    s->session++;
}

void lsw_reset(lsw_store_t *s, int profile)
{
    s->profile = (uint8_t)known(profile);
    s->good = s->rejected = 0;
    s->count = 0;
    memset(s->m, 0, sizeof(s->m));
    lsw_find_size(s);
}

void lsw_read(int profile, unsigned bytes, const uint8_t *data, size_t n, lsw_event_t *out)
{
    memset(out, 0, sizeof(*out));
    lap_packet_config_t c;
    if (!data || !lap_meter_config((lap_meter_profile_t)profile, bytes, &c) || n != c.payload_bytes) return;
    if (!bytes) {
        const unsigned size = lap_meter_probe((lap_meter_profile_t)profile, data, n);
        if (size > LAP_PACKET_MAX) out->kind = LSW_TOO_LONG;
        else if (size) { out->kind = LSW_SIZE; out->bytes = (uint8_t)size; }
        return;
    }
    out->kind = lap_meter_decode_link((lap_meter_profile_t)profile, data, n, &out->meta, &out->address)
                    ? LSW_FRAME : LSW_REJECTED;
}

static void remember(lsw_store_t *s, const lsw_event_t *ev, int16_t rssi, int64_t now_s)
{
    int i = 0;
    while (i < s->count && memcmp(&s->m[i].address, &ev->address, sizeof(ev->address))) i++;
    lsw_meter_t m = { .address = ev->address };
    if (i < s->count) m = s->m[i];
    else if (s->count < LSW_MAX) s->count++;
    else i--;
    memmove(s->m + 1, s->m, (size_t)i * sizeof(s->m[0]));
    m.meta = ev->meta;
    m.last_s = now_s;
    m.rssi = rssi;
    if (m.frames != UINT32_MAX) m.frames++;
    if (rssi != LSW_NO_RSSI) {
        if (m.samples == LSW_HIST) {
            memmove(m.hist, m.hist + 1, (LSW_HIST - 1) * sizeof(m.hist[0]));
            m.samples--;
        }
        m.hist[m.samples++] = rssi;
    }
    s->m[0] = m;
}

void lsw_file(lsw_store_t *s, const lsw_event_t *ev, int16_t rssi, int64_t now_s)
{
    switch (ev->kind) {
    case LSW_NOTHING: return;
    case LSW_SIZE: s->bytes = ev->bytes; s->too_long = false; s->session++; break;
    case LSW_TOO_LONG: s->too_long = true; break;
    case LSW_FRAME: if (s->good != UINT32_MAX) s->good++; remember(s, ev, rssi, now_s); break;
    case LSW_REJECTED: if (s->rejected != UINT32_MAX) s->rejected++; break;
    }
    s->seq++;
}
