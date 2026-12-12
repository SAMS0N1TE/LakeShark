#include "ls_freqs_learned.h"
#include "ls_freqs.h"
#include "ls_chandb.h"
#include "ls_location.h"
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

static int freq_mode(uint8_t mode)
{
    switch (mode) {
    case LS_CH_P25: case LS_CH_P25P2: return ls_freq_mode_parse("P25");
    case LS_CH_DMR: return ls_freq_mode_parse("DMR");
    case LS_CH_NXDN: return ls_freq_mode_parse("NXDN");
    case LS_CH_WFM: return ls_freq_mode_parse("WFM");
    case LS_CH_AM: return ls_freq_mode_parse("AM");
    case LS_CH_USB: return ls_freq_mode_parse("USB");
    case LS_CH_LSB: return ls_freq_mode_parse("LSB");
    case LS_CH_POCSAG: return ls_freq_mode_parse("POCSAG");
    case LS_CH_FLEX: return ls_freq_mode_parse("FSK");
    case LS_CH_ADSB: return ls_freq_mode_parse("ADSB");
    case LS_CH_MESHCORE: case LS_CH_MESHTASTIC: case LS_CH_LORA: return ls_freq_mode_parse("LORA");
    case LS_CH_AIS: return ls_freq_mode_parse("AIS");
    case LS_CH_ACARS: return ls_freq_mode_parse("ACARS");
    case LS_CH_APRS: return ls_freq_mode_parse("APRS");
    default: return ls_freq_mode_parse("NFM");
    }
}

static void entry(const ls_chan_t *c, ls_freq_t *e)
{
    memset(e, 0, sizeof(*e));
    e->hz = (uint32_t)c->hz;
    int m = freq_mode(c->mode);
    e->mode = (uint8_t)(m >= 0 ? m : 0);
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
    ls_chan_t *rows = heap_caps_calloc(ROWS, sizeof(*rows), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!rows) return -1;
    const int n = ls_chandb_near(false, 0, 0, 0, 0, rows, ROWS);
    char path[96], tmp[100];
    snprintf(path, sizeof(path), "%s/learned.csv", ls_freqs_root());
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    FILE *f = fopen(tmp, "w");
    int wrote = -1;
    if (f) {
        bool ok = fputs("freq_mhz,mode,bw_khz,name,group,tags,lat,lon,radius_km,tone,notes\n", f) >= 0;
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
