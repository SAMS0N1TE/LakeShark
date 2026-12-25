#include "lap_lay.h"
#include <stdio.h>
#include <string.h>

/* The two differ in d; a checksum without a start value over d is what theirs differ in. */
static unsigned crc(const uint8_t *a, const uint8_t *b, int n, int width, unsigned poly, int turned) {
    const unsigned top = 1u << (width - 1), all = width == 16 ? 0xFFFFu : 0xFFu;
    unsigned c = 0, rev = 0;
    for (int i = 0; i < width; i++) if (poly >> i & 1) rev |= 1u << (width - 1 - i);
    for (int i = 0; i < n; i++) {
        const unsigned d = a[i] ^ b[i];
        if (turned) { c ^= d; for (int k = 0; k < 8; k++) c = c & 1 ? c >> 1 ^ rev : c >> 1; }
        else { c ^= d << (width - 8); for (int k = 0; k < 8; k++) c = c & top ? c << 1 ^ poly : c << 1; }
    }
    return c & all;
}
enum { SUM, XOR, CRC8, CRC16 };
static int holds(const uint8_t *a, const uint8_t *b, int len, int from, int how, unsigned poly, int turned, int little) {
    if (how == CRC16) {
        const unsigned d = (unsigned)(a[len - 2] ^ b[len - 2]) << 8 | (a[len - 1] ^ b[len - 1]);
        const unsigned c = crc(a + from, b + from, len - 2 - from, 16, poly, turned);
        return d == (little ? (c >> 8 | (c << 8 & 0xFF00u)) : c);
    }
    if (how == CRC8) return crc(a + from, b + from, len - 1 - from, 8, poly, turned) == (unsigned)(a[len - 1] ^ b[len - 1]);
    uint8_t s = 0, x = 0;
    for (int i = from; i < len - 1; i++) { s = (uint8_t)(s + a[i] - b[i]); x ^= (uint8_t)(a[i] ^ b[i]); }
    if (how == XOR) return x == (uint8_t)(a[len - 1] ^ b[len - 1]);
    const uint8_t d = (uint8_t)(a[len - 1] - b[len - 1]);
    return little ? (uint8_t)-s == d : s == d;
}
static void check(lap_lay_t *l, const uint8_t *const *p) {
    static const uint16_t P16[] = {0x1021, 0x8005, 0x3D65, 0x8BB7, 0x5935};
    static const uint8_t P8[] = {0x07, 0x31, 0x1D, 0x9B, 0xD5, 0x2F};
    for (int how = CRC16; how >= SUM; how--) {
        const int polys = how == CRC16 ? 5 : how == CRC8 ? 6 : 1, turns = how >= CRC8 ? 2 : 1, ends = how == CRC16 || how == SUM ? 2 : 1, width = how == CRC16 ? 2 : 1;
        for (int k = 0; k < polys; k++) for (int t = 0; t < turns; t++) for (int e = 0; e < ends; e++) for (int from = 0; from < 4; from++) {
            if (l->len - width - from < 2) continue;
            const unsigned poly = how == CRC16 ? P16[k] : how == CRC8 ? P8[k] : 0;
            int i = 1, moved = 0;
            for (; i < l->n && holds(p[i - 1], p[i], l->len, from, how, poly, t, e); i++) moved += p[i - 1][l->len - 1] != p[i][l->len - 1];
            if (i < l->n || moved < 3) continue;
            l->check_at = l->len - width; l->check_len = width; l->check_from = from;
            if (how == CRC16) snprintf(l->check, sizeof(l->check), "CRC-16 %04X%s", poly, t ? " turned" : "");
            else if (how == CRC8) snprintf(l->check, sizeof(l->check), "CRC-8 %02X%s", poly, t ? " turned" : "");
            else snprintf(l->check, sizeof(l->check), "%s", how == XOR ? "XOR" : e ? "SUM, negative" : "SUM");
            for (int b = l->check_at; b < l->len; b++) l->b[b].kind = LAP_LAY_CHECK;
            return;
        }
    }
}
void lap_lay_look(lap_lay_t *l, const uint8_t *const *in, int n, int len) {
    static const uint8_t *p[LAP_LAY_PACKETS];
    memset(l, 0, sizeof(*l));
    l->lost = -1;
    const int whole = len;
    if (len > LAP_LAY_BYTES) len = LAP_LAY_BYTES;
    if (len < 0) len = 0;
    if (n > LAP_LAY_PACKETS) { in += n - LAP_LAY_PACKETS; n = LAP_LAY_PACKETS; }
    for (int i = 0; i < n; i++) if (!l->n || memcmp(p[l->n - 1], in[i], (size_t)len)) p[l->n++] = in[i];
    l->len = len;
    int counter = -1, best = 0;
    for (int k = 0; k < len; k++) {
        lap_lay_byte_t *b = &l->b[k];
        uint8_t seen[32] = {0};
        int same_d = 0, up = 0, slow = 0, moves = 0;
        int8_t step = 0;
        if (!l->n) { b->kind = LAP_LAY_OPEN; continue; }
        b->min = b->max = p[0][k];
        for (int i = 0; i < l->n; i++) {
            const uint8_t v = p[i][k];
            if (v < b->min) b->min = v;
            if (v > b->max) b->max = v;
            if (!(seen[v / 8] >> v % 8 & 1)) { seen[v / 8] |= (uint8_t)(1u << v % 8); b->values = (uint8_t)(b->values < 255 ? b->values + 1 : 255); }
            if (!i) continue;
            const int d = (int8_t)(v - p[i - 1][k]);
            if (d) moves++;
            slow += d < 0 ? -d : d;
        }
        if (b->values == 1) { b->kind = l->n < 2 ? LAP_LAY_OPEN : LAP_LAY_SAME; continue; }
        if (l->n < 4) { b->kind = LAP_LAY_OPEN; continue; }
        for (int s = 1; s <= 16; s++) for (int sign = 1; sign >= -1; sign -= 2) {
            int c = 0;
            for (int i = 1; i < l->n; i++) c += (int8_t)(p[i][k] - p[i - 1][k]) == s * sign;
            if (c > same_d) { same_d = c; step = (int8_t)(s * sign); }
        }
        up = same_d * 2 >= l->n - 1 && same_d >= 3 && moves * 10 >= (l->n - 1) * 9 && b->values > 3;
        if (up) { b->kind = LAP_LAY_COUNTS; b->step = step; if (same_d > best) { best = same_d; counter = k; } }
        else if (b->values <= 3 && l->n >= 6) b->kind = LAP_LAY_FEW;
        else if (slow <= (l->n - 1) * 12) b->kind = LAP_LAY_SLOW;
        else b->kind = LAP_LAY_JUMPS;
    }
    if (counter >= 0) {
        const int s = l->b[counter].step;
        l->lost = 0;
        for (int i = 1; i < l->n; i++) {
            const uint8_t d = (uint8_t)(s > 0 ? p[i][counter] - p[i - 1][counter] : p[i - 1][counter] - p[i][counter]);
            const int a = s > 0 ? s : -s;
            if (d % a == 0 && d / a > 1 && d / a < 64) l->lost += d / a - 1;       /* further than that it began anew */
        }
    }
    if (l->n >= 4 && whole <= LAP_LAY_BYTES) check(l, p);
}
const char *lap_lay_word(int k) {
    static const char *const W[] = {"always the same", "counts", "moves slowly", "one of a few values", "jumps", "checksum", "too few packets to say"};
    return W[k >= 0 && k <= LAP_LAY_OPEN ? k : LAP_LAY_OPEN];
}
