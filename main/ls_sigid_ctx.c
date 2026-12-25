#include "core/ls_mem_plain.h"
#include "sigid_channel.h"
#include "ls_chandb.h"
#include "ls_location.h"
#include "ls_packs.h"
#include "esp_heap_caps.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PS (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
#define NEAR_HZ 3000u
#define LEARNED_KM 50.0f
#define LICENSED_KM 80.0f
#define PER_KIND 4
#define FREQS 64
#define LEARNED 6
#define ULS 3

static float km_between(double a_lat, double a_lon, double b_lat, double b_lon)
{
    const double r = 6371.0, k = M_PI/180.0;
    double dlat = (b_lat-a_lat)*k, dlon = (b_lon-a_lon)*k;
    double h = sin(dlat/2)*sin(dlat/2) + cos(a_lat*k)*cos(b_lat*k)*sin(dlon/2)*sin(dlon/2);
    return (float)(2*r*asin(sqrt(h < 1 ? h : 1)));
}

static void learned_note(const ls_chan_t *c, char *out, size_t cap)
{
    out[0] = 0;
    if (c->have & LS_CHO_NAC) {
        if (c->have & LS_CHO_SYSID) snprintf(out, cap, "NAC %03X SYS %03X", c->nac, c->sysid);
        else snprintf(out, cap, "NAC %03X", c->nac);
    } else if (c->have & LS_CHO_CC) {
        if (c->n_ids) snprintf(out, cap, "CC %u TG %lu", c->cc, (unsigned long)c->ids[0]);
        else snprintf(out, cap, "CC %u", c->cc);
    } else if (c->n_ids) {
        snprintf(out, cap, "%u ids, %lu hits", c->n_ids, (unsigned long)c->hits);
    } else {
        snprintf(out, cap, "%lu hits", (unsigned long)c->hits);
    }
}

static unsigned add_learned(uint64_t hz, bool have, double lat, double lon, sigid_site_t *sites, unsigned n, unsigned cap)
{
    ls_chan_t *rows = ls_mem_plain(heap_caps_calloc(LEARNED, sizeof(*rows), PS));
    if (!rows) return n;
    int got = ls_chandb_at(hz, NEAR_HZ, have, lat, lon, LEARNED_KM, rows, LEARNED);
    for (int i = 0; i < got && n < cap; i++) {
        const ls_chan_t *c = &rows[i];
        if (c->flags & LS_CHF_HIDE) continue;
        sigid_site_t *s = &sites[n++];
        s->hz = c->hz;
        s->learned = 1;
        s->km = have && (c->flags & LS_CHF_POS) ? km_between(lat, lon, c->lat_e5/1e5, c->lon_e5/1e5) : 0;
        snprintf(s->mode, sizeof(s->mode), "%s", ls_chandb_mode_name(c->mode));
        snprintf(s->name, sizeof(s->name), "%s", c->label);
        learned_note(c, s->note, sizeof(s->note));
    }
    free(rows);
    return n;
}

static unsigned add_licensed(uint64_t hz, sigid_site_t *sites, unsigned n, unsigned cap)
{
    ls_pack_sys_t *sys = ls_mem_plain(heap_caps_calloc(PER_KIND, sizeof(*sys), PS));
    ls_pack_freq_t *fr = ls_mem_plain(heap_caps_calloc(FREQS, sizeof(*fr), PS));
    for (unsigned k = 0; sys && fr && k < LS_PK_COUNT && n < cap; k++) {
        int ns = ls_packs_nearest((uint16_t)(1u << k), LICENSED_KM, sys, PER_KIND);
        for (int i = 0; i < ns && n < cap; i++) {
            int nf = ls_packs_freqs(&sys[i], fr, FREQS);
            for (int j = 0; j < nf && n < cap; j++) {
                uint64_t d = fr[j].hz > hz ? fr[j].hz-hz : hz-fr[j].hz;
                if (d > NEAR_HZ) continue;
                sigid_site_t *s = &sites[n++];
                s->hz = fr[j].hz;
                s->km = sys[i].dist_km;
                snprintf(s->mode, sizeof(s->mode), "%s", fr[j].mode);
                char tag[48] = "";
                if (!ls_pack_extra(&sys[i], "ident", tag, sizeof(tag)) && !ls_pack_extra(&sys[i], "lic", tag, sizeof(tag)))
                    snprintf(tag, sizeof(tag), "%s", fr[j].label[0] ? fr[j].label : fr[j].role);
                tag[strcspn(tag, ",")] = 0;
                snprintf(s->name, sizeof(s->name), "%s", sys[i].name);
                snprintf(s->note, sizeof(s->note), "%s", tag);
                break;
            }
        }
    }
    free(fr);
    free(sys);
    return n;
}

static unsigned add_uls(uint64_t hz, sigid_site_t *sites, unsigned n, unsigned cap)
{
    ls_uls_hit_t *h = ls_mem_plain(heap_caps_calloc(ULS, sizeof(*h), PS));
    const int got = h ? ls_packs_licensees(hz, NEAR_HZ, LICENSED_KM, h, ULS) : 0;
    for (int i = 0; i < got && n < cap; i++) {
        sigid_site_t *s = &sites[n++];
        s->hz = h[i].hz;
        s->km = h[i].km;
        snprintf(s->mode, sizeof(s->mode), "%s", ls_uls_mode_name(h[i].mode));
        ls_uls_words(&h[i], s->name, sizeof(s->name), s->note, sizeof(s->note));
    }
    free(h);
    return n;
}

unsigned sigid_board_context(sigid_context_t *ctx, sigid_site_t *sites, unsigned cap)
{
    if (!ctx) return 0;
    ls_location_t loc;
    ls_location_get(&loc);
    if (loc.region[0] && loc.region[1]) {
        ctx->cc[0] = loc.region[0];
        ctx->cc[1] = loc.region[1];
        ctx->cc[2] = 0;
    }
    if (!sites || !cap || !ctx->frequency_hz) return 0;
    double lat = 0, lon = 0;
    bool have = ls_location_here(&lat, &lon) != LS_LOC_SRC_NONE;
    unsigned n = add_learned(ctx->frequency_hz, have, lat, lon, sites, 0, cap);
    if (have) n = add_licensed(ctx->frequency_hz, sites, n, cap);
    if (have) n = add_uls(ctx->frequency_hz, sites, n, cap);
    return n;
}
