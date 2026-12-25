/* See cell_who.h. */
#include "cell_who.h"
#include <string.h>

/* A sector number comes round again and a channel changes hands at the edge
   of a licence area: what was read further off says nothing about here. */
#define SECTOR_M  32000
#define CHANNEL_M 40000

/* FirstNet is the public safety network on AT&T's masts: one carrier here. */
static const char *read_name(const cell_entry_t *e)
{
    const char *name = e->named && e->plmns ? cell_operator(&e->plmn[0]) : "";
    return strcmp(name, "FirstNet") ? name : "AT&T";
}

static bool within(const cell_entry_t *a, const cell_entry_t *b, float metres)
{
    return !a->fix || !b->fix || cell_entry_metres(a, b->lat6 / 1e6, b->lon6 / 1e6) < metres;
}
/* In the United States: what the cell was heard at, or the country code of
   anything read. Canada shares band 13, so the strip beside it stays out. */
static bool in_us(const cell_entry_t *rows, unsigned n, const cell_entry_t *e)
{
    if (e->fix) {
        const float lat = e->lat6 / 1e6f, lon = e->lon6 / 1e6f;
        return lat > 24.4f && lon > -125 && lon < -66 && lat < (lon < -95.2f ? 48.9f : 41.6f) && (lat > 32.6f || lon > -106.4f) &&
               !(lat > 48.2f && lon < -123);
    }
    for (unsigned i = 0; i < n; i++)
        if (rows[i].named && rows[i].plmns && rows[i].plmn[0].mcc >= 310 && rows[i].plmn[0].mcc <= 316) return true;
    return false;
}
/* Channels with one holder across the country: Verizon's upper 700 MHz block,
   the public safety block AT&T runs, and AT&T's 2.3 GHz. */
static const char *holder(uint32_t hz)
{
    if (hz > 746000000 && hz < 756000000) return "Verizon";
    if (hz > 758000000 && hz < 768000000) return "AT&T";
    if (hz > 2350000000u && hz < 2360000000u) return "AT&T";
    return "";
}

cell_who_t cell_who(const cell_entry_t *rows, unsigned n, const cell_entry_t *e)
{
    cell_who_t w = { CELL_WHO_NOBODY, "", NULL };
    const char *own = read_name(e);
    if (own[0]) return (cell_who_t){ CELL_WHO_READ, own, e };
    if (e->named) return w;                             /* it named somebody we do not know */
    bool torn = false;
    for (unsigned i = 0; i < n; i++) {
        const cell_entry_t *o = &rows[i];
        const char *name = read_name(o);
        if (!name[0] || o->hz != e->hz || o->tdd != e->tdd) continue;
        const cell_who_how_t how = o->pci == e->pci && within(o, e, SECTOR_M) ? CELL_WHO_EARLIER :
                                   within(o, e, CHANNEL_M) ? CELL_WHO_BESIDE : CELL_WHO_NOBODY;
        if (!how || how < w.how) continue;
        if (how > w.how) torn = false;
        else if (strcmp(name, w.name)) torn = true;     /* two carriers read there: no saying which */
        w = (cell_who_t){ how, name, o };
    }
    if (torn) w = (cell_who_t){ CELL_WHO_NOBODY, "", NULL };
    if (!w.how && !torn && holder(e->hz)[0] && in_us(rows, n, e)) w = (cell_who_t){ CELL_WHO_CHANNEL, holder(e->hz), NULL };
    return w;
}

unsigned cell_carriers(const cell_entry_t *rows, const bool *now, unsigned n, cell_carrier_t *out, unsigned max, unsigned *nameless)
{
    unsigned c = 0;
    *nameless = 0;
    for (unsigned i = 0; i < n; i++) {
        const cell_entry_t *e = &rows[i];
        if (!now[i] || e->level10 == CELL_LEVEL_NONE) continue;
        const cell_who_t w = cell_who(rows, n, e);
        if (!w.how) { (*nameless)++; continue; }
        unsigned k = 0;
        while (k < c && strcmp(out[k].name, w.name)) k++;
        if (k == c) {
            if (c == max) continue;
            out[c++] = (cell_carrier_t){ w.name, e, 0, false };
        }
        out[k].cells++;
        out[k].sure |= w.how >= CELL_WHO_EARLIER;
        if (e->level10 > out[k].best->level10) out[k].best = e;
        for (; k && out[k].best->level10 > out[k - 1].best->level10; k--) { const cell_carrier_t t = out[k]; out[k] = out[k - 1]; out[k - 1] = t; }
    }
    return c;
}
