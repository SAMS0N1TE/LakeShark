/* What changed since the last visit, and where a tower stands. Made-up cells
   of a made-up place. */
#include "ls_test.h"
#include "cell_here.h"
#include "cell_core.h"
#include <math.h>
#include <string.h>

static cell_entry_t row[8]; static unsigned rows;
static lap_visit_t now, last;
static uint8_t how[8]; static int16_t db[8];
static cell_here_t out;
static void add(lap_visit_t *v, uint32_t hz, int pci, int level10, int kind)
{
    v->placed = 1;
    v->thing[v->n++] = (lap_visit_thing_t){ CELL_VISIT_KEY(hz, false, pci), (int16_t)level10, (uint8_t)kind, 1 };
    if (v == &now) row[rows++] = (cell_entry_t){ .hz = hz, .pci = (uint16_t)pci, .level10 = (int16_t)level10 };
}
/* The bands these channels are in were searched whole. */
static void looked(lap_visit_t *v, int kind, int n, const uint32_t *hz)
{
    for (int k = 0; k < n; k++) {
        unsigned b[4];
        const unsigned m = cell_bands_at(hz[k], -1, b, 4);
        for (unsigned i = 0; i < m && i < 4; i++)
            if (!lap_visit_find(v, CELL_VISIT_BAND(b[i]))) v->thing[v->n++] = (lap_visit_thing_t){ CELL_VISIT_BAND(b[i]), 0, (uint8_t)kind, 1 };
    }
}
#define LOOKED(v, kind, ...) looked(v, kind, (int)(sizeof((uint32_t[]){ __VA_ARGS__ }) / 4), (uint32_t[]){ __VA_ARGS__ })
static void fresh(void) { memset(&now, 0, sizeof(now)); memset(&last, 0, sizeof(last)); rows = 0; }

LS_CASE(a_first_visit_claims_nothing)
{
    fresh(); add(&now, 751000000, 140, -900, CELL_BY_LR);
    cell_here(row, rows, &now, NULL, CELL_BY_LR, &out, how, db);
    LS_CHECK(out.visit && !out.before); LS_EQ_INT(out.news + out.lost + out.up + out.down, 0); LS_EQ_INT(how[0], 0);
    cell_here(row, rows, NULL, NULL, CELL_BY_LR, &out, how, db); LS_CHECK(!out.visit);
}
LS_CASE(new_stronger_weaker_and_not_heard)
{
    fresh();
    add(&last, 751000000, 140, -900, CELL_BY_LR); add(&last, 740000000, 235, -950, CELL_BY_LR); add(&last, 886500000, 140, -800, CELL_BY_LR);
    add(&last, 763000000, 266, -880, CELL_BY_LR); add(&last, 763000000, 312, -1150, CELL_BY_LR); add(&last, 632000000, 301, -700, CELL_BY_LR);
    add(&now, 751000000, 140, -910, CELL_BY_LR); add(&now, 740000000, 235, -800, CELL_BY_LR); add(&now, 886500000, 140, -990, CELL_BY_LR); add(&now, 740000000, 95, -1100, CELL_BY_LR);
    LOOKED(&last, CELL_BY_LR, 740000000, 751000000, 763000000, 886500000, 632000000);
    cell_here(row, rows, &now, &last, CELL_BY_LR, &out, how, db); LS_EQ_INT(out.lost, 0);       /* nothing searched whole yet this time */
    LOOKED(&now, CELL_BY_LR, 740000000, 751000000, 763000000, 886500000);
    cell_here(row, rows, &now, &last, CELL_BY_LR, &out, how, db);
    LS_EQ_INT(how[0], LAP_VISIT_SAME); LS_EQ_INT(how[1], LAP_VISIT_UP); LS_EQ_INT(db[1], 150); LS_EQ_INT(how[2], LAP_VISIT_DOWN);
    LS_EQ_INT(how[3], 0);               /* as weak as the weakest of last time: it may just have been missed */
    LS_EQ_INT(out.news, 0); LS_EQ_INT(out.up, 1); LS_EQ_INT(out.down, 1); LS_EQ_INT(out.same, 1);
    /* 266 was strong and its band was searched. 312 was as weak as the weakest now, and nobody listened to 632 MHz. */
    LS_EQ_INT(out.lost, 1); LS_EQ_INT(CELL_VISIT_PCI(out.gone[0].key), 266); LS_EQ_INT((int)CELL_VISIT_HZ(out.gone[0].key), 763000000);
    now.thing[3].level = -900;
    cell_here(row, rows, &now, &last, CELL_BY_LR, &out, how, db); LS_EQ_INT(how[3], LAP_VISIT_NEW); LS_EQ_INT(out.news, 1);
    for (int i = 0; i < last.n; i++) if (CELL_VISIT_IS_BAND(last.thing[i].key)) last.thing[i].kind = CELL_BY_RTL;
    cell_here(row, rows, &now, &last, CELL_BY_LR, &out, how, db); LS_EQ_INT(out.news, 0);       /* nobody listened there with this one */
    LS_CHECK(cell_looked(&now, 751000000)); LS_CHECK(!cell_looked(&now, 632000000));
    /* Another receiver now: its silence says nothing about what the first one heard. */
    cell_here(row, rows, &now, &last, CELL_BY_RTL, &out, how, db); LS_EQ_INT(out.lost, 0);
    for (int i = 0; i < now.n; i++) now.thing[i].kind = CELL_BY_RTL;
    cell_here(row, rows, &now, &last, CELL_BY_RTL, &out, how, db);
    LS_EQ_INT(how[1], LAP_VISIT_THERE); LS_EQ_INT(out.up + out.down + out.lost, 0);
}
LS_CASE(bearings_from_two_places_put_the_tower_down)
{
    /* The tower 1 km north of the first place and 1 km west of the second. */
    const double la = 45, lo = -100, k = 1000 / 111195., kx = k / cos(la * M_PI / 180);
    cell_entry_t e = { .hz = 751000000, .pci = 140, .fix = true, .lat6 = 45000000, .lon6 = -100000000 };
    cell_bearing_t b[4] = { { .lat = la, .lon = lo, .hz = 751000000, .deg = 0, .sigma = 4, .pci = 140 }, { .lat = la + k, .lon = lo + kx, .hz = 886500000, .deg = 270, .sigma = 5, .pci = 139 },
        { .lat = la, .lon = lo, .hz = 740000000, .deg = 90, .sigma = 3, .pci = 235 }, { .lat = la + 1, .lon = lo, .hz = 751000000, .deg = 200, .sigma = 3, .pci = 140 } };
    cell_mast_t m;
    cell_mast(&e, b, 4, true, la, lo, &m);
    LS_EQ_INT(m.lines, 2); LS_CHECK(m.crossed); LS_CHECK(m.best.deg == 0);      /* another tower and one 111 km off are left out */
    LS_CHECK(cell_entry_metres(&(cell_entry_t){ .fix = true, .lat6 = (int32_t)((la + k) * 1e6), .lon6 = -100000000 }, m.at.lat, m.at.lon) < 30);
    cell_mast(&e, b, 4, true, la + k, lo + kx, &m); LS_CHECK(m.best.deg == 270);
    /* Two channels from one spot: one bearing twice, no crossing. */
    b[1] = b[0]; b[1].deg = 8; b[1].sigma = 2;
    cell_mast(&e, b, 2, true, la, lo, &m); LS_EQ_INT(m.lines, 2); LS_CHECK(!m.crossed); LS_CHECK(m.best.sigma == 2);
    cell_mast(&e, b, 0, false, 0, 0, &m); LS_EQ_INT(m.lines, 0);
}
