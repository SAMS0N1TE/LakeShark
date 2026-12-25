/* The RECEIVER's band view arithmetic and its memories: where a finger lands
   on the band, what it snaps to, and a memory through the settings' words. */
#include <stdio.h>
#include <string.h>
#include "ls_test.h"
#include "apps/fm/fm_hf.h"
#include "apps/fm/fm_memory.h"
#include "fm_band.h"

static uint64_t s_nvs[FM_MEMORIES][2];
static int s_writes;
uint64_t settings_get_fm_memory(int slot, int word) { return s_nvs[slot][word]; }
void settings_set_fm_memory(int slot, int word, uint64_t v) { s_nvs[slot][word] = v; s_writes++; }

LS_CASE(band_and_memories)
{
    /* A column and its frequency agree both ways, at every width in use. */
    static const int W[] = { 46, 54, 72, 121 };
    static const uint32_t SPAN[] = { 8000, 32000, 64000, 256000 };
    for (unsigned w = 0; w < 4; w++)
        for (unsigned s = 0; s < 4; s++)
            for (int c = 0; c < W[w]; c++)
                LS_CHECK(fm_band_col_of(145000000u, SPAN[s], W[w], fm_band_hz_at(145000000u, SPAN[s], W[w], c)) == c);
    /* Off the picture is off it, on either side, and never wraps. */
    LS_CHECK(fm_band_col_of(145000000u, 32000, 54, 100e6) < 0);
    LS_CHECK(fm_band_col_of(145000000u, 32000, 54, 440e6) >= 54);
    LS_CHECK(fm_band_hz_at(1000, 256000, 54, 0) == 0);
    /* A tap lands on the mode's step, the nearest one. */
    LS_CHECK(fm_band_snap(162551900u, 12500) == 162550000u);
    LS_CHECK(fm_band_snap(98460000u, 100000) == 98500000u);
    LS_CHECK(fm_band_snap(144200123u, 1) == 144200123u);
    LS_CHECK(fm_band_snap(1765999000u, 5000) == 1766000000u);

    /* A memory comes back as it went in, for every mode. */
    for (int rx = 0; rx < FM_RX_COUNT; rx++) {
        fm_memory_t m = { .hz = 1765999990u - (uint32_t)rx, .rx = (uint8_t)rx,
                          .filter = (uint8_t)(fm_rx_filter_count(rx) - 1), .cw_lower = rx == FM_RX_CW }, back;
        snprintf(m.name, sizeof(m.name), "STATION%d", rx);
        uint64_t w[2];
        fm_memory_pack(&m, w);
        LS_CHECK(fm_memory_unpack(w, &back));
        LS_CHECK(back.hz == m.hz && back.rx == m.rx && back.filter == m.filter && back.cw_lower == m.cw_lower);
        LS_CHECK(!strcmp(back.name, m.name));
    }
    /* Words nobody here wrote are an empty memory, not a frequency. */
    fm_memory_t none;
    static const uint64_t BAD[][2] = { {0, 0}, {145000000u, 0}, {~0ull, ~0ull}, {1ull << 60, 0} };
    for (unsigned i = 0; i < 4; i++) { LS_CHECK(!fm_memory_unpack(BAD[i], &none)); LS_CHECK(none.hz == 0); }

    /* Kept, found, and gone; both words are written each time. */
    LS_CHECK(fm_memory_count() == 0 && fm_memory_find(145500000u) == -1);
    const fm_memory_t a = { .hz = 145500000u, .rx = FM_RX_NFM, .name = "CALLING" };
    fm_memory_set(3, &a);
    LS_CHECK(fm_memory_find(145500000u) == 3 && fm_memory_count() == 1 && s_writes == 2);
    LS_CHECK(!strcmp(fm_memory_at(3)->name, "CALLING"));
    LS_CHECK(fm_memory_find(0) == 0);
    fm_memory_set(3, NULL);
    LS_CHECK(fm_memory_count() == 0 && s_nvs[3][0] == 0);
    LS_CHECK(fm_memory_at(-1) == NULL && fm_memory_at(FM_MEMORIES) == NULL);
    fm_memory_set(FM_MEMORIES, &a);
    LS_CHECK(fm_memory_count() == 0);
}
