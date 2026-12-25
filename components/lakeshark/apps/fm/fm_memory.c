#include "fm_memory.h"
#include <stdio.h>
#include <string.h>
#include "esp_attr.h"
#include "fm_hf.h"
#include "settings.h"

/* Bits 0..30 Hz, 31..33 mode, 34..37 filter, 38 CW side, 60..63 the version. */
#define VERSION 1ull

void fm_memory_pack(const fm_memory_t *m, uint64_t w[2])
{
    w[0] = w[1] = 0;
    if (!m || !m->hz) return;
    w[0] = (uint64_t)(m->hz & 0x7FFFFFFFu) | (uint64_t)(m->rx & 7) << 31 |
           (uint64_t)(m->filter & 15) << 34 | (uint64_t)(m->cw_lower & 1) << 38 | VERSION << 60;
    for (int i = 0; i < FM_MEMORY_NAME && m->name[i]; i++)
        w[1] |= (uint64_t)(uint8_t)m->name[i] << (8 * i);
}

bool fm_memory_unpack(const uint64_t w[2], fm_memory_t *m)
{
    memset(m, 0, sizeof(*m));
    if (w[0] >> 60 != VERSION || !(w[0] & 0x7FFFFFFFu)) return false;
    m->hz = (uint32_t)(w[0] & 0x7FFFFFFFu);
    m->rx = (uint8_t)(w[0] >> 31 & 7);
    m->filter = (uint8_t)(w[0] >> 34 & 15);
    m->cw_lower = (uint8_t)(w[0] >> 38 & 1);
    for (int i = 0; i < FM_MEMORY_NAME; i++) {
        const char c = (char)(w[1] >> (8 * i) & 0xFF);
        if (c < ' ' || c > '~') break;
        m->name[i] = c;
    }
    return true;
}

EXT_RAM_BSS_ATTR static fm_memory_t s_mem[FM_MEMORIES];
static bool s_loaded;

static void load(void)
{
    if (s_loaded) return;
    s_loaded = true;
    for (int i = 0; i < FM_MEMORIES; i++) {
        uint64_t w[2] = { settings_get_fm_memory(i, 0), settings_get_fm_memory(i, 1) };
        (void)fm_memory_unpack(w, &s_mem[i]);
    }
}

const fm_memory_t *fm_memory_at(int i)
{
    load();
    return i >= 0 && i < FM_MEMORIES ? &s_mem[i] : NULL;
}

void fm_memory_set(int i, const fm_memory_t *m)
{
    load();
    if (i < 0 || i >= FM_MEMORIES) return;
    uint64_t w[2];
    fm_memory_pack(m, w);
    (void)fm_memory_unpack(w, &s_mem[i]);
    settings_set_fm_memory(i, 0, w[0]);
    settings_set_fm_memory(i, 1, w[1]);
}

int fm_memory_find(uint32_t hz)
{
    load();
    for (int i = 0; i < FM_MEMORIES; i++) if (s_mem[i].hz == hz) return i;
    return -1;
}

int fm_memory_count(void)
{
    load();
    int n = 0;
    for (int i = 0; i < FM_MEMORIES; i++) n += s_mem[i].hz != 0;
    return n;
}
