/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "lap_rid.h"
#include <string.h>

/* A counter, then one message or a pack that says its own length. Bytes behind it are padding or other elements'. */
static bool messages(const uint8_t *p, size_t n, lap_rid_t *out)
{
    if (n < 1 + 25 || (p[1] & 15) > 2) return false;
    size_t len = 25;
    if (p[1] >> 4 == 15) {
        if (p[2] != 25 || !p[3] || p[3] > 9) return false;
        len = 3 + 25u * p[3];
    }
    if (n < 1 + len) return false;
    /* Check the message headers too. A vendor element or service by itself
       is insufficient evidence of a usable Remote ID report. */
    const uint8_t *msg = p + (len == 25 ? 1 : 4);
    for (size_t i = 0; i < len / 25; i++, msg += 25) {
        if ((msg[0] >> 4) > 5 || (msg[0] & 15) > 2) return false;
        if (msg[0] < 16 && (!(msg[1] >> 4) || (msg[1] >> 4) > 4)) return false;
    }
    out->counter = p[0];
    out->msg = p + 1;
    out->len = (uint8_t)len;
    return true;
}

static bool beacon(const uint8_t *p, size_t n, lap_rid_t *out)
{
    static const uint8_t ASTM[] = { 0xFA, 0x0B, 0xBC, 0x0D };
    if (n < 12) return false;                   /* timestamp, interval, capabilities */
    for (p += 12, n -= 12; n >= 2 && n - 2 >= p[1]; ) {
        const size_t len = p[1];
        if (p[0] == 0xDD && len > 4 && !memcmp(p + 2, ASTM, 4) && messages(p + 6, len - 4, out)) return true;
        p += 2 + len; n -= 2 + len;
    }
    return false;
}

static bool service(const uint8_t *p, size_t n, lap_rid_t *out)
{
    /* The first six bytes of the SHA-256 of "org.opendroneid.remoteid". */
    static const uint8_t WHO[] = { 0x88, 0x69, 0x19, 0x9D, 0x92, 0x09 };
    if (n < 9 || memcmp(p, WHO, 6) || !(p[8] & 0x10)) return false;             /* bit 4: service information is there */
    const uint8_t has = p[8];
    size_t at = 9 + (has & 0x40 ? 2 : 0);       /* a bitmap of bindings */
    for (int k = 2; k <= 3; k++) if (has & 1 << k) {    /* a matching filter, a response filter */
        if (at >= n) return false;
        at += 1u + p[at];
    }
    return at < n && n - at - 1 >= p[at] && messages(p + at + 1, p[at], out);
}

static bool nan_action(const uint8_t *p, size_t n, lap_rid_t *out)
{
    static const uint8_t SDF[] = { 0x04, 0x09, 0x50, 0x6F, 0x9A, 0x13 };        /* public action, vendor, Wi-Fi Alliance, NAN */
    if (n < 6 || memcmp(p, SDF, 6)) return false;
    for (p += 6, n -= 6; n >= 3; ) {
        const size_t len = p[1] | (size_t)p[2] << 8;
        if (len > n - 3) return false;
        if (p[0] == 0x03 && service(p + 3, len, out)) return true;
        p += 3 + len; n -= 3 + len;
    }
    return false;
}

bool lap_rid_frame(const uint8_t *f, size_t n, lap_rid_t *out)
{
    if (!out) return false;
    memset(out, 0, sizeof(*out));
    if (!f || n < 24 || f[0] & 0x0F || f[1] & 0x43) return false;       /* management, version 0, no DS bits, not protected */
    const size_t head = f[1] & 0x80 ? 28 : 24;                          /* an HT control field */
    const int kind = f[0] >> 4;
    if (n < head) return false;
    lap_rid_t r = {0};
    if (kind == 8 && beacon(f + head, n - head, &r)) r.via = LAP_RID_BEACON;
    else if ((kind == 13 || kind == 14) && nan_action(f + head, n - head, &r)) r.via = LAP_RID_NAN;
    else return false;
    memcpy(r.mac, f + 10, 6);
    *out = r;
    return true;
}

size_t lap_rid_ad(const lap_rid_t *r, uint8_t *out, size_t cap)
{
    if (!r || !r->msg || !out || r->len > LAP_RID_AD - 6 || cap < r->len + 6u) return 0;
    const uint8_t head[6] = { (uint8_t)(r->len + 5), 0x16, 0xFA, 0xFF, 0x0D, r->counter };
    memcpy(out, head, 6);
    memcpy(out + 6, r->msg, r->len);
    return r->len + 6u;
}
