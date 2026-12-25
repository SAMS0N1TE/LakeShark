#include "ls_freqs_learned.h"
#include "ls_freqs.h"
#include "ls_chandb.h"
#include "ls_location.h"
#include "../../lakeshark/core/ls_mem_plain.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define ROWS 512
#define EVERY_US 20000000LL

static uint32_t s_rev = UINT32_MAX;
static int s_count = -1;
static int64_t s_at;

/* NFM for what is not named here. */
static const uint8_t MODE[LS_CH_COUNT] = {
    [LS_CH_P25] = LS_FM_P25, [LS_CH_P25P2] = LS_FM_P25, [LS_CH_DMR] = LS_FM_DMR, [LS_CH_NXDN] = LS_FM_NXDN,
    [LS_CH_WFM] = LS_FM_WFM, [LS_CH_AM] = LS_FM_AM, [LS_CH_USB] = LS_FM_USB, [LS_CH_LSB] = LS_FM_LSB,
    [LS_CH_POCSAG] = LS_FM_POCSAG, [LS_CH_FLEX] = LS_FM_FSK, [LS_CH_ADSB] = LS_FM_ADSB,
    [LS_CH_MESHCORE] = LS_FM_LORA, [LS_CH_MESHTASTIC] = LS_FM_LORA, [LS_CH_LORA] = LS_FM_LORA,
    [LS_CH_AIS] = LS_FM_AIS, [LS_CH_ACARS] = LS_FM_ACARS, [LS_CH_APRS] = LS_FM_APRS,
};
_Static_assert(LS_FM_NFM == 0, "a mode not listed is NFM");

static void entry(const ls_chan_t *c, ls_freq_t *e)
{
    memset(e, 0, sizeof(*e));
    e->hz = (uint32_t)c->hz;
    e->mode = c->mode < LS_CH_COUNT ? MODE[c->mode] : LS_FM_NFM;
    if (c->label[0]) snprintf(e->name, sizeof(e->name), "%s", c->label);
    else snprintf(e->name, sizeof(e->name), "%s %.4f", ls_chandb_mode_name(c->mode), c->hz/1e6);
    snprintf(e->group, sizeof(e->group), "LEARNED");
    snprintf(e->tags, sizeof(e->tags), "learned %s%s", ls_chandb_mode_name(c->mode), (c->flags & LS_CHF_FAV) ? " fav" : "");
    if (c->flags & LS_CHF_POS) {
        e->lat_e5 = c->lat_e5;
        e->lon_e5 = c->lon_e5;
        e->radius_km = LS_CHANDB_CELL_KM;
    } else {
        e->lat_e5 = e->lon_e5 = LS_FREQ_NOWHERE;
    }
    int n = 0;
    if (c->have & LS_CHO_NAC) n += snprintf(e->notes + n, sizeof(e->notes) - (size_t)n, "NAC %03X ", c->nac);
    if (c->have & LS_CHO_SYSID) n += snprintf(e->notes + n, sizeof(e->notes) - (size_t)n, "SYS %03X ", c->sysid);
    if (c->have & LS_CHO_WACN) n += snprintf(e->notes + n, sizeof(e->notes) - (size_t)n, "WACN %05lX ", (unsigned long)c->wacn);
    if (c->have & LS_CHO_CC) n += snprintf(e->notes + n, sizeof(e->notes) - (size_t)n, "CC %u ", c->cc);
    if (n < (int)sizeof(e->notes) - 1)
        snprintf(e->notes + n, sizeof(e->notes) - (size_t)n, "%lu hits", (unsigned long)c->hits);
}

int ls_freqs_learned_write(bool force)
{
    const int count = ls_chandb_count();
    const uint32_t rev = ls_chandb_rev();
    const int64_t now = esp_timer_get_time();
    if (count <= 0) return 0;
    if (!force && count == s_count && (rev == s_rev || now - s_at < EVERY_US)) return 0;
    ls_chan_t *rows = ls_mem_plain(heap_caps_calloc(ROWS, sizeof(*rows), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!rows) return -1;
    const int n = ls_chandb_near(false, 0, 0, 0, 0, rows, ROWS);
    char path[96], tmp[100];
    snprintf(path, sizeof(path), "%s/learned.csv", ls_freqs_root());
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    FILE *f = fopen(tmp, "w");
    int wrote = -1;
    if (f) {
        bool ok = fprintf(f, "%s\n", LS_FREQ_CSV_HEADER) > 0;
        char line[256];
        for (int i = 0; ok && i < n; i++) {
            ls_freq_t e;
            entry(&rows[i], &e);
            int len = ls_freq_csv_format(&e, line, sizeof(line) - 1);
            if (len <= 0) continue;
            line[len] = '\n';
            ok = fwrite(line, 1, (size_t)len + 1, f) == (size_t)len + 1;
        }
        ok = fclose(f) == 0 && ok;
        if (ok) {
            remove(path);
            ok = rename(tmp, path) == 0;
        } else {
            remove(tmp);
        }
        wrote = ok ? n : -1;
    }
    free(rows);
    if (wrote >= 0) {
        s_rev = rev;
        s_count = count;
        s_at = now;
    }
    return wrote;
}
