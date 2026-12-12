#include "ls_test.h"
#include "ls_chandb.h"
#include "ls_freqs.h"
#include "ls_freqs_learned.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <direct.h>
#define make_dir(p) _mkdir(p)
#else
#include <sys/stat.h>
#define make_dir(p) mkdir((p), 0775)
#endif

#define check(ok, what) LS_CHECK_MSG((ok), "%s", (what))

static const ls_freq_t *find(uint32_t hz)
{
    for (int i = 0; i < ls_freqs_count(); i++)
        if (ls_freqs_at(i)->hz == hz) return ls_freqs_at(i);
    return NULL;
}

LS_CASE(learned_bank_round_trip)
{
    char root[256];
    snprintf(root, sizeof(root), "%s/freqs_learned_%d", getenv("TEMP") ? getenv("TEMP") : "/tmp", (int)(rand() & 0xffff));
    make_dir(root);
    char path[300];
    snprintf(path, sizeof(path), "%s/learned.csv", root);
    remove(path);
    ls_freqs_lock_init();
    ls_freqs_set_root(root);
    ls_chandb_init();
    ls_chandb_clear();

    check(ls_freqs_learned_write(true) == 0, "nothing learned writes nothing");

    ls_chan_obs_t p25 = {.hz = 853500000, .have_pos = true, .lat = 26.6, .lon = -81.8, .mode = LS_CH_P25,
                         .source = LS_CHS_DECODER, .unix_s = 1765400000, .have = LS_CHO_NAC | LS_CHO_SYSID,
                         .nac = 0x293, .sysid = 0x1a2};
    ls_chan_obs_t dmr = {.hz = 451012500, .mode = LS_CH_DMR, .source = LS_CHS_DECODER, .unix_s = 1765400010,
                         .have = LS_CHO_CC | LS_CHO_ID, .cc = 7, .id = 3100};
    ls_chan_obs_t page = {.hz = 929612500, .mode = LS_CH_POCSAG, .source = LS_CHS_DECODER, .unix_s = 1765400020,
                          .have = LS_CHO_ID, .id = 1234567, .label = "County pager"};
    check(ls_chandb_observe(&p25) && ls_chandb_observe(&dmr) && ls_chandb_observe(&page), "three observations land");
    check(ls_chandb_set_fav(853500000, LS_CH_P25, true), "a favourite");

    int n = ls_freqs_learned_write(true);
    check(n == 3, "the learned bank holds three rows");
    check(ls_freqs_learned_write(false) == 0, "no change, no rewrite");

    ls_freqs_scan();
    int bank = ls_freqs_bank_find("learned");
    check(bank >= 0, "FREQS lists a learned bank");
    ls_freqs_load(bank);
    for (int i = 0; i < 1000 && ls_freqs_pump(64); i++) {}
    check(ls_freqs_count() == 3, "FREQS reads all three rows back");

    const ls_freq_t *a = find(853500000), *b = find(451012500), *c = find(929612500);
    check(a && !strcmp(ls_freq_mode_name(a->mode), "P25") && strstr(a->notes, "NAC 293") && strstr(a->notes, "SYS 1A2") &&
          strstr(a->tags, "fav") && !strcmp(a->group, "LEARNED") && a->lat_e5 != LS_FREQ_NOWHERE,
          "P25 row keeps NAC, SYSID, favourite and place");
    check(b && !strcmp(ls_freq_mode_name(b->mode), "DMR") && strstr(b->notes, "CC 7") && b->lat_e5 == LS_FREQ_NOWHERE,
          "DMR row keeps its colour code and has no place");
    check(c && !strcmp(ls_freq_mode_name(c->mode), "POCSAG") && !strcmp(c->name, "County pager"), "pager row keeps its label");

    if (a) printf("   %s | %s | %s | %s\n", a->name, a->group, a->tags, a->notes);
    remove(path);
}
