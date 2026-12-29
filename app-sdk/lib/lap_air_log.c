#include "lap_air_log.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static bool length_ok(int band, int n)
{
    return band == LAP_AIR_BAND_1090 ? n == 7 || n == 14 : band == LAP_AIR_BAND_978 && (n == 18 || n == 34);
}

int lap_air_log_line(const lap_air_frame_t *f, char *out, size_t cap)
{
    static const char HEX[] = "0123456789ABCDEF";
    char level[12] = "-";
    if (!f || !out || !length_ok(f->band, f->n)) return 0;
    if (f->level10 != LAP_AIR_LEVEL_NONE && abs(f->level10) > 3009) return 0;
    if (f->level10 != LAP_AIR_LEVEL_NONE)
        snprintf(level, sizeof(level), "%s%d.%d%s", f->level10 < 0 ? "-" : "", abs(f->level10) / 10, abs(f->level10) % 10,
                 f->flags & LAP_AIR_F_DBFS ? "fs" : "");
    int k = snprintf(out, cap, "%s %lu %s ", f->band == LAP_AIR_BAND_978 ? "978" : "1090", (unsigned long)f->ms, level);
    /* A repair flag needs two more characters before the newline. */
    const size_t tail = f->flags & LAP_AIR_F_REPAIRED ? 4u : 2u;
    if (k < 0 || (size_t)k + 2u * f->n + tail > cap) return 0;
    for (int i = 0; i < f->n; i++) { out[k++] = HEX[f->data[i] >> 4]; out[k++] = HEX[f->data[i] & 15]; }
    if (f->flags & LAP_AIR_F_REPAIRED) { out[k++] = ' '; out[k++] = 'r'; }
    out[k++] = '\n';
    out[k] = 0;
    return k;
}

static int nibble(char c)
{
    return c >= '0' && c <= '9' ? c - '0' : c >= 'A' && c <= 'F' ? c - 'A' + 10 : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}

/* A number of digits only, up to `most`, and the blank after it. */
static const char *number(const char *p, uint64_t most, uint64_t *v)
{
    *v = 0;
    if (*p < '0' || *p > '9') return NULL;
    for (; *p >= '0' && *p <= '9'; p++) { *v = *v * 10 + (uint64_t)(*p - '0'); if (*v > most) return NULL; }
    return p;
}

lap_air_line_t lap_air_log_read(const char *p, lap_air_frame_t *f, int64_t *unix_s)
{
    uint64_t v;
    lap_air_frame_t g = { .level10 = LAP_AIR_LEVEL_NONE };
    if (!p || !f) return LAP_AIR_LINE_BAD;
    if (*p == '#' || !*p || *p == '\r') return LAP_AIR_LINE_OTHER;
    if (p[0] == 'T' && p[1] == ' ') {
        if (!(p = number(p + 2, UINT32_MAX, &v)) || *p != ' ') return LAP_AIR_LINE_BAD;
        g.ms = (uint32_t)v;
        if (!(p = number(p + 1, (INT64_MAX - UINT32_MAX) / 1000, &v)) || (*p && (*p != '\r' || p[1]))) return LAP_AIR_LINE_BAD;
        *f = g;
        if (unix_s) *unix_s = (int64_t)v;
        return LAP_AIR_LINE_CLOCK;
    }
    if (!strncmp(p, "1090 ", 5)) { g.band = LAP_AIR_BAND_1090; p += 5; }
    else if (!strncmp(p, "978 ", 4)) { g.band = LAP_AIR_BAND_978; p += 4; }
    else return LAP_AIR_LINE_OTHER;                      /* a later version's line */
    if (!(p = number(p, UINT32_MAX, &v)) || *p != ' ') return LAP_AIR_LINE_BAD;
    g.ms = (uint32_t)v;
    p++;
    if (p[0] == '-' && p[1] == ' ') p += 2;
    else {
        const bool minus = *p == '-';
        uint64_t tenth;
        if (!(p = number(p + minus, 300, &v)) || *p != '.' || p[1] < '0' || p[1] > '9') return LAP_AIR_LINE_BAD;
        tenth = (uint64_t)(p[1] - '0');
        p += 2;
        g.level10 = (int16_t)(v * 10 + tenth);
        if (minus) g.level10 = (int16_t)-g.level10;
        if (p[0] == 'f' && p[1] == 's') { g.flags |= LAP_AIR_F_DBFS; p += 2; }
        if (*p++ != ' ') return LAP_AIR_LINE_BAD;
    }
    int n = 0;
    for (; nibble(p[0]) >= 0; p += 2) {
        if (nibble(p[1]) < 0 || n == LAP_AIR_DATA_MAX) return LAP_AIR_LINE_BAD;
        g.data[n++] = (uint8_t)(nibble(p[0]) << 4 | nibble(p[1]));
    }
    if (p[0] == ' ' && p[1] == 'r') { g.flags |= LAP_AIR_F_REPAIRED; p += 2; }
    if ((*p && (*p != '\r' || p[1])) || !length_ok(g.band, n)) return LAP_AIR_LINE_BAD;
    g.n = (uint8_t)n;
    *f = g;
    return LAP_AIR_LINE_FRAME;
}
