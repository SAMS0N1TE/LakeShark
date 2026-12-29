/* Names for cells whose message was not read (cell_who.c), on made-up cells round 28.54, -81.38. */
#include "ls_test.h"
#include "cell_who.h"
#include "cell_core.h"
#include <string.h>

static cell_entry_t e[8];
static unsigned n;
static cell_entry_t *add(double mhz, unsigned pci, double miles_north, unsigned mcc, unsigned mnc)
{
    cell_entry_t *c = &e[n++];
    *c = (cell_entry_t){ .hz = (uint32_t)(mhz * 1e6 + .5), .pci = (uint16_t)pci, .level10 = (int16_t)(-1000 + 10 * (int)n), .fix = true,
                         .lat6 = (int32_t)((28.54 + miles_north / 69.0) * 1e6), .lon6 = -81380000 };
    if (mcc) { c->named = true; c->plmns = 1; c->plmn[0] = (lte_plmn_t){ .mcc = (uint16_t)mcc, .mnc = (uint16_t)mnc, .mnc_digits = 3 }; }
    return c;
}
static cell_who_t who(unsigned i) { return cell_who(e, n, &e[i]); }

LS_CASE(what_it_says_itself_comes_first)
{
    n = 0;
    add(751.0, 139, 0, 311, 480); add(740.0, 95, 0, 310, 410); add(763.0, 9, 0, 313, 100);
    LS_CHECK(who(0).how == CELL_WHO_READ && !strcmp(who(0).name, "Verizon"));
    LS_CHECK(!strcmp(who(2).name, "AT&T"));                         /* FirstNet's masts */
    add(622.0, 3, 0, 310, 99);                                      /* reads as nobody we know: no guess on top */
    LS_CHECK(who(3).how == CELL_WHO_NOBODY);
}
LS_CASE(no_operator_inferred_from_a_narrow_radio_look)
{
    n = 0;
    add(751.0, 5, 0, 311, 480);
    add(751.0, 5, 0, 0, 0)->sources = CELL_BY_LR;
    LS_CHECK(who(1).how == CELL_WHO_NOBODY);
}
LS_CASE(the_same_sector_read_earlier)
{
    n = 0;
    add(740.0, 95, 2, 310, 410); add(740.0, 95, 0, 0, 0);
    LS_CHECK(who(1).how == CELL_WHO_EARLIER && who(1).from == &e[0] && !strcmp(who(1).name, "AT&T"));
    e[0].lat6 += 600000;                                            /* 41 miles off: another mast with that number */
    LS_CHECK(who(1).how == CELL_WHO_NOBODY);
    e[1].fix = false;                                               /* heard without a fix: nothing speaks against it */
    LS_CHECK(who(1).how == CELL_WHO_EARLIER);
}
LS_CASE(another_cell_on_the_channel)
{
    n = 0;
    add(886.5, 100, 1, 310, 410); add(886.5, 233, 0, 0, 0); add(875.5, 233, 0, 0, 0);
    LS_CHECK(who(1).how == CELL_WHO_BESIDE && !strcmp(who(1).name, "AT&T"));
    LS_CHECK(who(2).how == CELL_WHO_NOBODY);                        /* the band alone says nothing */
    add(886.5, 17, 1, 311, 480);                                    /* two carriers read there */
    LS_CHECK(who(1).how == CELL_WHO_NOBODY);
    add(886.5, 233, 1, 311, 480);                                   /* but this very sector was read */
    LS_CHECK(who(1).how == CELL_WHO_EARLIER && !strcmp(who(1).name, "Verizon"));
}
LS_CASE(nationwide_licence_requires_us_and_a_covered_lte_channel)
{
    n = 0;
    cell_entry_t *firstnet = add(763.0, 17, 0, 0, 0);
    firstnet->sources = CELL_BY_RTL;
    firstnet->n_rb = 50;
    add(751.0, 13, 0, 0, 0)->n_rb = 50;
    add(2355.0, 14, 0, 0, 0)->n_rb = 50;
    add(642.5, 15, 0, 0, 0)->n_rb = 25;
    add(763.0, 18, 0, 311, 480); /* an adjacent reading can't supply the fallback */
    cell_region_use(CELL_REGION_US);
    LS_CHECK(who(0).how == CELL_WHO_CHANNEL && !strcmp(who(0).name, "AT&T") && !who(0).from);
    LS_CHECK(!firstnet->named && !firstnet->plmns);
    for (unsigned i = 1; i < 4; i++) LS_CHECK(who(i).how == CELL_WHO_NOBODY);
    firstnet->hz = 759000000;
    LS_CHECK(who(0).how == CELL_WHO_NOBODY);
    firstnet->hz = 763000000;
    firstnet->tdd = true;
    LS_CHECK(who(0).how == CELL_WHO_NOBODY);
    firstnet->tdd = false;
    firstnet->n_rb = 0;
    LS_CHECK(who(0).how == CELL_WHO_NOBODY);
    firstnet->n_rb = 50;
    cell_region_use(CELL_REGION_CANADA);
    LS_CHECK(who(0).how == CELL_WHO_NOBODY);
    cell_region_use(CELL_REGION_ALL);
    LS_CHECK(who(0).how == CELL_WHO_NOBODY);
}

LS_CASE(the_best_of_each_carrier)
{
    n = 0;
    cell_region_use(CELL_REGION_US);
    add(763.0, 5, 0, 0, 0)->level10 = -990; add(763.0, 6, 0, 0, 0)->level10 = -880;
    e[0].n_rb = e[1].n_rb = 50;
    e[0].sources = e[1].sources = CELL_BY_RTL;
    add(740.0, 95, 0, 311, 480)->level10 = -800; add(740.0, 45, 0, 0, 0)->level10 = -1100;
    add(622.0, 9, 0, 0, 0)->level10 = -700; add(763.0, 1, 0, 0, 0)->level10 = CELL_LEVEL_NONE;
    bool now[8] = { true, true, true, true, true, true };
    cell_carrier_t c[4];
    unsigned nameless;
    LS_CHECK(cell_carriers(e, now, n, c, 4, &nameless) == 2); LS_CHECK(nameless == 1);
    LS_CHECK(!strcmp(c[0].name, "Verizon") && c[0].best == &e[2] && c[0].cells == 2 && c[0].sure);
    LS_CHECK(!strcmp(c[1].name, "AT&T") && c[1].best == &e[1] && c[1].cells == 2 && !c[1].sure && c[1].by_frequency);
    now[2] = false;                                                 /* heard earlier: still names its channel */
    LS_CHECK(cell_carriers(e, now, n, c, 4, &nameless) == 2);
    LS_CHECK(!strcmp(c[0].name, "AT&T") && c[1].best == &e[3] && !c[1].sure);
}
