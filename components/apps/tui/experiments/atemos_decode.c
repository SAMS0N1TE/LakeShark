#include "atemos_decode.h"
#include <math.h>

const uint32_t atemos_channels[ATEMOS_NCH] = { 169412500u, 169425000u, 169437500u, 169450000u, 169462500u };

uint16_t atemos_checksum(const uint8_t *b)
{
    unsigned s = 0x5FA;
    for (int i = 0; i < 8; i++) {
        s ^= i < 7 ? b[i] : (unsigned)(b[7] >> 2);
        for (int k = 0; k < 8; k++) s = (s >> 1) ^ (s & 1 ? 0x712u : 0u);
    }
    return (uint16_t)(s & 0x3FF);
}

static unsigned crc8(const uint8_t *d, int n, unsigned c, bool refl)
{
    for (int i = 0; i < n; i++) {
        c ^= d[i];
        for (int k = 0; k < 8; k++)
            c = refl ? (c >> 1) ^ (c & 1 ? 0x8Cu : 0u) : ((c << 1) & 0xFFu) ^ (c & 0x80 ? 0x97u : 0u);
    }
    return c;
}

bool atemos_extended(const uint8_t *b)
{
    return crc8(b, 7, 0xAF, false) == b[7] && crc8(b, 8, 0xD5, true) == b[8];
}

bool atemos_position(const uint8_t *b)
{
    return !(b[7] & 0x1C) && atemos_checksum(b) == (((unsigned)(b[7] & 3) << 8) | b[8]) && !atemos_extended(b);
}

static double nearest(double base, double step, double ref)
{
    return base + floor((ref - base) / step + 0.5) * step;
}

bool atemos_decode(const uint8_t *b, bool have_ref, double ref_lat, double ref_lon, atemos_fix_t *f)
{
    if (!atemos_position(b)) return false;
    const double q = 360.0 / 16777216.0, ls = 131072.0 * q;
    f->addr = b[0];
    f->lat_raw = (uint32_t)b[1] << 9 | (uint32_t)b[2] << 1 | (uint32_t)(b[3] >> 7);
    f->lon_raw = (uint32_t)(b[3] & 127) << 12 | (uint32_t)b[4] << 4 | (uint32_t)(b[5] >> 4);
    f->quality = (b[5] >> 2) & 3;
    f->behavior = b[5] & 3;
    f->battery = (uint8_t)((b[6] >> 3) / 6);
    f->rate = (uint8_t)((b[6] >> 3) % 6);
    f->placed = have_ref;
    f->lat = f->lon = 0;
    f->km = 0;
    if (!have_ref) return true;
    double lat = nearest(f->lat_raw * q, ls, ref_lat);
    if (lat > 90) lat -= ls;
    if (lat < -90) lat += ls;
    double lon = nearest(f->lon_raw * q, 524288.0 * q, ref_lon);
    lon -= 360.0 * floor((lon + 180.0) / 360.0);
    double dl = lon - ref_lon;
    dl -= 360.0 * floor((dl + 180.0) / 360.0);
    const double dx = dl * cos((lat + ref_lat) * (M_PI / 360.0)), dy = lat - ref_lat;
    f->lat = lat;
    f->lon = lon;
    f->km = (float)(111.195 * sqrt(dx * dx + dy * dy));
    return true;
}
