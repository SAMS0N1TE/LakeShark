#include "ls_air_id.h"

#include <string.h>

/* The block is counted in order: a digit, then what may follow it, which is
   nothing, one or two letters, or the next digit with all of its own. The
   fifth place takes a letter or a digit and ends it. */
static const char ABC[] = "ABCDEFGHJKLMNPQRSTUVWXYZ";       /* no I, no O */
enum { FIRST = 0xA00001, LAST = 0xADF7C7, TAILS = 601, FOURTH = 35 };
static const int STEP[4] = { 101711, 10111, 951, FOURTH };

static int letter(char c)
{
    const char *p = c ? strchr(ABC, c) : NULL;
    return p ? (int)(p - ABC) : -1;
}

uint32_t ls_air_icao_of(const char *reg)
{
    if (!reg || reg[0] != 'N' || reg[1] < '1' || reg[1] > '9') return 0;
    const char *p = reg + 1;
    uint32_t at = FIRST + (uint32_t)(*p++ - '1') * STEP[0];
    for (int i = 1; i < 4 && *p >= '0' && *p <= '9'; i++) at += TAILS + (uint32_t)(*p++ - '0') * STEP[i];
    if (!*p) return at;
    if (p - reg == 5) {
        const int l = letter(*p);
        if (p[1] || (l < 0 && (*p < '0' || *p > '9'))) return 0;
        return at + 1 + (uint32_t)(l >= 0 ? l : 24 + *p - '0');
    }
    const int a = letter(*p++);
    if (a < 0) return 0;
    at += 1 + (uint32_t)a * 25;
    if (!*p) return at;
    const int b = letter(*p++);
    return b < 0 || *p ? 0 : at + 1 + (uint32_t)b;
}

bool ls_air_reg_of(uint32_t icao, char *out, size_t cap)
{
    if (!out || cap < 7) return false;
    out[0] = 0;
    if (icao < FIRST || icao > LAST) return false;
    int left = (int)(icao - FIRST), n = 0;
    out[n++] = 'N';
    out[n++] = (char)('1' + left / STEP[0]);
    left %= STEP[0];
    for (int i = 1; i < 4 && left >= TAILS; i++) {
        left -= TAILS;
        out[n++] = (char)('0' + left / STEP[i]);
        left %= STEP[i];
    }
    if (left && n == 5) { left--; out[n++] = left < 24 ? ABC[left] : (char)('0' + left - 24); }
    else if (left) {
        left--;
        out[n++] = ABC[left / 25];
        if (left % 25) out[n++] = ABC[left % 25 - 1];
    }
    out[n] = 0;
    return true;
}

bool ls_air_same(const ls_air_id_t *a, const ls_air_id_t *b)
{
    if (a->icao && b->icao) return a->icao == b->icao;
    return a->reg[0] && !strcmp(a->reg, b->reg);
}
