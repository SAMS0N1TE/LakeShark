/* See c6_inspect.h. */
#include "c6_inspect.h"
#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#define TABLE_AT   0x8000u
#define TABLE_LEN  0xC00u

static uint32_t u32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

uint32_t c6_image_len(const c6_inspect_t *io, uint32_t at, uint32_t room)
{
    uint8_t h[24], s[8];
    if (room < sizeof(h) || !io->read(io->ctx, at, h, sizeof(h)) || h[0] != 0xE9 || !h[1] || h[1] > 16) return 0;
    uint32_t n = sizeof(h);
    for (unsigned i = 0; i < h[1]; i++) {
        if (n + sizeof(s) > room || !io->read(io->ctx, at + n, s, sizeof(s))) return 0;
        const uint32_t len = u32(s + 4);
        if (len > room - n - sizeof(s)) return 0;
        n += (uint32_t)sizeof(s) + len;
    }
    n = (n + 16) & ~15u;                 /* the checksum is the last byte of a 16 */
    if (h[23]) n += 32;
    return n <= room ? n : 0;
}

/* Text of a fixed field, printable or nothing. */
static void text(char *out, const uint8_t *in, unsigned n)
{
    unsigned i = 0;
    for (; i < n && in[i] >= 32 && in[i] < 127; i++) out[i] = (char)in[i];
    out[i] = 0;
}

static bool area(const c6_inspect_t *io, const char *name, uint32_t at, uint32_t n)
{
    char hex[65], l[160];
    if (!io->sha256(io->ctx, at, n, hex)) { snprintf(l, sizeof(l), "%-16s 0x%06" PRIx32 " READ FAILED", name, at); io->line(io->ctx, l); return false; }
    snprintf(l, sizeof(l), "%-16s 0x%06" PRIx32 " %8" PRIu32 " bytes  sha256 %s", name, at, n, hex);
    io->line(io->ctx, l);
    return true;
}
static bool image(const c6_inspect_t *io, const char *name, uint32_t at, uint32_t room)
{
    const uint32_t n = c6_image_len(io, at, room);
    char l[160];
    if (!n) { snprintf(l, sizeof(l), "%-16s 0x%06" PRIx32 " no image", name, at); io->line(io->ctx, l); return area(io, "  whole area", at, room); }
    if (!area(io, name, at, n)) return false;
    /* The description sits right behind the headers of image and segment. */
    uint8_t d[144];
    if (n < 32 + sizeof(d) || !io->read(io->ctx, at + 32, d, sizeof(d)) || u32(d) != 0xABCD5432u) return true;
    char ver[33], proj[33], day[17], idf[33];
    text(ver, d + 16, 32); text(proj, d + 48, 32); text(day, d + 96, 16); text(idf, d + 112, 32);
    snprintf(l, sizeof(l), "  %s %s, built %s, ESP-IDF %s", proj, ver, day, idf);
    io->line(io->ctx, l);
    return true;
}

bool c6_inspect(const c6_inspect_t *io, uint32_t flash_bytes)
{
    bool ok = image(io, "bootloader", 0, TABLE_AT);
    ok = area(io, "partition table", TABLE_AT, TABLE_LEN) && ok;
    /* Only the two OTA slots in our known layout are recoverable here.
       The session must still match the printed hashes against the backup. */
    static const struct { uint32_t off,len; uint8_t type,sub; } layout[] = {
        {0x9000,0x4000,1,2}, {0xd000,0x2000,1,0}, {0xf000,0x1000,1,1},
        {0x10000,0x1e0000,0,0x10}, {0x1f0000,0x1e0000,0,0x11}
    };
    unsigned found = 0;
    bool app = false;
    ok = ok && flash_bytes == 0x400000 && c6_image_len(io, 0, TABLE_AT);
    for (uint32_t at = TABLE_AT; at < TABLE_AT + TABLE_LEN; at += 32) {
        uint8_t e[32];
        if (!io->read(io->ctx, at, e, sizeof(e))) return false;
        if (e[0] != 0xAA || e[1] != 0x50) break;
        const uint32_t off = u32(e + 4), len = u32(e + 8);
        char name[17];
        text(name, e + 12, 16);
        if (!len || off > flash_bytes || len > flash_bytes - off) {
            char l[96];
            snprintf(l, sizeof(l), "%-16s 0x%06" PRIx32 " %8" PRIu32 " bytes  outside the flash", name, off, len);
            io->line(io->ctx, l);
            ok = false;
            continue;
        }
        if (found >= sizeof(layout)/sizeof(layout[0]) ||
            layout[found].off != off || layout[found].len != len ||
            layout[found].type != e[2] || layout[found].sub != e[3] || u32(e+28)) ok = false;
        if (!e[2] && c6_image_len(io, off, len)) app = true;
        ok = (e[2] == 0 ? image(io, name, off, len) : area(io, name, off, len)) && ok;
        found++;
    }
    if (!found) io->line(io->ctx, "no partition table");
    if (!ok || !app || found != sizeof(layout)/sizeof(layout[0])) {
        io->line(io->ctx, "unverified layout or image, stop");
        return false;
    }
    return true;
}
