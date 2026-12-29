/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef LAP_CELL_CSV_H
#define LAP_CELL_CSV_H
#include "../include/lakeshark_app.h"
#include <stdio.h>

/* A row for an app's own log, without coordinates. Pass NULL for the header.
 * Returns the bytes to give lap_file_write, or zero on failure. Only include
 * SIB1 fields after the cell has been named. A PCI alone is reused. */
static inline size_t lap_cell_csv_row(char *out, size_t cap, const lap_cell_t *cell)
{
    if (!out || !cap) return 0;
    out[0] = 0;
    int n;
    if (!cell) {
        n = snprintf(out, cap, "hz,band,earfcn,pci,duplex,rb,ports,level_tenths,looks,plmn,area,cell_id,first_unix,last_unix\r\n");
    } else {
        if (cell->nets > LAP_CELL_NETS) return 0;
        char net[1 + 8 * LAP_CELL_NETS] = "", identity[20] = ",", level[8] = "", channel[12] = "";
        size_t used = 0;
        if (cell->flags & LAP_CELL_NAMED) {
            for (unsigned i = 0; i < cell->nets; i++) {
                const lap_cell_net_t *p = &cell->net[i];
                int k = snprintf(net + used, sizeof(net) - used, "%s%03u-%0*u",
                                 i ? " " : "", p->mcc, p->mnc_digits == 3 ? 3 : 2, p->mnc);
                if (k < 0 || (size_t)k >= sizeof(net) - used) return 0;
                used += (size_t)k;
            }
            snprintf(identity, sizeof(identity), "%u,%lu", cell->area, (unsigned long)cell->cell_id);
        }
        if (cell->level_tenths != INT16_MIN) snprintf(level, sizeof(level), "%d", cell->level_tenths);
        if (cell->earfcn != UINT32_MAX) snprintf(channel, sizeof(channel), "%lu", (unsigned long)cell->earfcn);
        n = snprintf(out, cap, "%lu,%u,%s,%u,%s,%u,%u,%s,%lu,%s,%s,%lu,%lu\r\n",
                     (unsigned long)cell->hz, cell->band, channel, cell->pci,
                     cell->flags & LAP_CELL_TDD ? "TDD" : "FDD", cell->rb, cell->ports, level,
                     (unsigned long)cell->looks, net, identity,
                     (unsigned long)cell->first_unix, (unsigned long)cell->last_unix);
    }
    if (n < 0 || (size_t)n >= cap) { out[0] = 0; return 0; }
    return (size_t)n;
}
#endif
