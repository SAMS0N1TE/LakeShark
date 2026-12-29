/* See cell_who.h. */
#include "cell_who.h"
#include "cell_core.h"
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
/* FirstNet holds the nationwide terrestrial Band 14 licence. AT&T runs
 * the network under contract. See FCC 24-114 paragraphs 13-14 and 47 USC 1421. Limit the hint to the occupied broadband block. */
static const char *holder(const cell_entry_t *e)
{
    if(cell_region()!=CELL_REGION_US || e->tdd || !e->n_rb)return "";
    const uint32_t half=e->n_rb*90000u;
    if(e->hz>=758000000u+half && e->hz<=768000000u-half)return "AT&T";
    return "";
}

cell_who_t cell_who(const cell_entry_t *rows, unsigned n, const cell_entry_t *e)
{
    cell_who_t w = { CELL_WHO_NOBODY, "", NULL };
    if (e->sources == CELL_BY_LR) return w;
    const char *own = read_name(e);
    if (own[0]) return (cell_who_t){ CELL_WHO_READ, own, e };
    if (e->named || (e->sources & (CELL_BY_C6 | CELL_BY_NR))) return w;                             /* it named somebody we do not know */
    if(e->sources & CELL_BY_RTL) {
        const char *name=holder(e);
        return name[0] ? (cell_who_t){ CELL_WHO_CHANNEL, name, NULL } : w;
    }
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
    const char *name=holder(e);
    if (!w.how && !torn && name[0]) w = (cell_who_t){ CELL_WHO_CHANNEL, name, NULL };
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
        const bool by_frequency=w.how==CELL_WHO_CHANNEL;
        unsigned k = 0;
        while (k < c && (strcmp(out[k].name, w.name) || out[k].by_frequency!=by_frequency)) k++;
        if (k == c) {
            if (c == max) continue;
            out[c++] = (cell_carrier_t){ w.name, e, 0, false, by_frequency };
        }
        out[k].cells++;
        out[k].sure |= w.how >= CELL_WHO_EARLIER;
        if (e->level10 > out[k].best->level10) out[k].best = e;
        for (; k && out[k].best->level10 > out[k - 1].best->level10; k--) { const cell_carrier_t t = out[k]; out[k] = out[k - 1]; out[k - 1] = t; }
    }
    return c;
}
