/* The survey report as a file. Every cell, number and place in here is made up. */
#include "ls_test.h"
#include "cell_core.h"
#include "cell_paper.h"
#include <stdlib.h>
#include <time.h>
#include <string.h>

static cell_entry_t cell[4];
static lap_visit_t now, last;
static cell_here_t here;
static uint8_t how[4]; static int16_t db10[4];
static cell_paper_t p;
static char text[16384];

static void band(lap_visit_t *v, unsigned row, uint8_t by) { v->thing[v->n++] = (lap_visit_thing_t){ CELL_VISIT_BAND(row), 0, by, 1 }; }
static void put(lap_visit_t *v, const cell_entry_t *e, int level10, uint8_t by) { v->thing[v->n++] = (lap_visit_thing_t){ CELL_VISIT_KEY(e->hz, e->tdd, e->pci), (int16_t)level10, by, 3 }; }
static void begin(void)
{
    memset(&now, 0, sizeof(now)); memset(&last, 0, sizeof(last)); memset(cell, 0, sizeof(cell));
    cell[0] = (cell_entry_t){ .hz = 1955000000, .pci = 111, .named = true, .plmns = 2, .plmn = { { 1, 1, 2 }, { 1, 2, 3 } }, .tac = 1234, .eci = (5000u << 8) | 3, .band = 2,
        .n_rb = 100, .ports = 4, .level10 = -853, .looks = 7, .first = 1800000000, .last = 1800000600, .fix = true, .lat6 = 10123456, .lon6 = -20654321 };
    cell[1] = (cell_entry_t){ .hz = 881500000, .pci = 222, .n_rb = 50, .ports = 2, .level10 = -1010, .looks = 4 };
    cell[2] = (cell_entry_t){ .hz = 2115000000, .pci = 333, .level10 = CELL_LEVEL_NONE, .looks = 2, .why = CELL_WHY_NEWCOMER, .over_db = 12 };
    cell[3] = (cell_entry_t){ .hz = 739000000, .pci = 444, .level10 = -900, .looks = 9, .first = 1700000000, .last = 1700000000 };     /* saved, not heard here */
    now.at = 1800000000; now.stay = 1500;
    p = (cell_paper_t){ .made_by = "LakeShark 9.9.9", .unix_s = 1800001500, .uptime_s = 2000, .source = CELL_BY_HACKRF, .region = CELL_REGION_US,
        .now = &now, .cell = cell, .n = 4, .how = how, .db10 = db10, .here = &here, .lat = 10.5, .lon = -20.5, .fix = true };
    put(&now, &cell[0], -853, CELL_BY_HACKRF); put(&now, &cell[1], -1010, CELL_BY_HACKRF); put(&now, &cell[2], 0, CELL_BY_HACKRF);
    band(&now, 13, CELL_BY_HACKRF); band(&now, 7, CELL_BY_LR);
    memset(how, 0, sizeof(how)); memset(db10, 0, sizeof(db10)); memset(&here, 0, sizeof(here));
}
static const char *made(bool (*make)(const cell_paper_t *, FILE *))
{
    FILE *f = fopen("cell_paper.tmp", "w+b");
    LS_CHECK(f != NULL);
    if (!f) return "";
    LS_CHECK(make(&p, f));
    rewind(f);
    text[fread(text, 1, sizeof(text) - 1, f)] = 0;
    fclose(f); remove("cell_paper.tmp");
    return text;
}
static const char *part(const char *from, const char *to)
{
    static char out[8192];
    const char *a = strstr(text, from), *b = a ? strstr(a, to) : NULL;
    snprintf(out, sizeof(out), "%.*s", a && b ? (int)(b - a) : 0, a ? a : "");
    return out;
}

LS_CASE(it_says_when_with_what_and_which_bands_nobody_searched)
{
    begin(); made(cell_paper_text);
    LS_CHECK(strstr(text, "2027-01-15 08:25 UTC, LakeShark 9.9.9"));
    LS_CHECK(strstr(text, "25 minutes"));
    const char *yes = part("BANDS SEARCHED", "BANDS NOT SEARCHED");
    LS_CHECK(strstr(yes, "B25  ") && strstr(yes, "HackRF   1 cell\n"));
    LS_CHECK(strstr(yes, "B26  ") && strstr(yes, "LR2021   1 cell\n"));
    LS_CHECK(!strstr(yes, "B2  ") && !strstr(yes, "B5  "));     /* inside the two above */
    const char *no = part("BANDS NOT SEARCHED", "CELLS:");
    LS_CHECK(!strstr(no, "B2  ") && !strstr(no, "B5  ") && !strstr(no, "B25 ") && !strstr(no, "B26 "));
    LS_CHECK(strstr(no, "B71") && strstr(no, "not looked at"));
    LS_CHECK(strstr(no, "B66") && strstr(no, "only single channels"));  /* a cell was heard there, the band not searched */
    LS_CHECK(strstr(no, "B48"));
    LS_CHECK(!strstr(no, "B40") && !strstr(no, "B20"));                 /* not a band of this region */
    yes = part("BANDS SEARCHED", "CELLS:");
    LS_CHECK(strstr(yes, "B26") < strstr(yes, "B25"));       /* by frequency */
    LS_CHECK(strstr(yes, "B71") < strstr(yes, "B12") && strstr(yes, "B66") < strstr(yes, "B48"));
    p.source = CELL_BY_RTL; made(cell_paper_text);
    no = part("BANDS NOT SEARCHED", "CELLS:");
    LS_CHECK(strstr(no, "needs a HackRF\n") && strstr(no, "needs a HackRF or an LR2021\n"));
}
LS_CASE(a_cell_says_how_sure_it_is_and_one_from_another_place_stays_out)
{
    begin(); made(cell_paper_text);
    LS_EQ_UINT(cell_paper_cells(&p), 3);
    LS_CHECK(strstr(text, "CELLS: 3\n"));
    const char *c = part("CELLS:", "CHANGES");
    LS_CHECK(strstr(c, "1955.0    B2   850    111  001-01         1234   5000-3      20     -85    SIB1 read"));
    LS_CHECK(strstr(c, "881.5     B5   2525   222  not read                          10     -101   broadcast read"));
    LS_CHECK(strstr(c, "heard 2 times"));
    LS_CHECK(!strstr(c, "739.0"));
    LS_CHECK(strstr(text, "New here, 12 dB over") && strstr(text, "Nothing here proves a false cell"));
}
LS_CASE(the_place_is_in_it_only_when_asked_for)
{
    begin();
    for (int k = 0; k < 2; k++) {
        made(k ? cell_paper_csv : cell_paper_text);
        LS_CHECK(!strstr(text, "10.5") && !strstr(text, "10.12345") && !strstr(text, "20.6543"));
    }
    made(cell_paper_text); LS_CHECK(strstr(text, "Place       left out. Cell numbers are in public lists"));
    p.place = true;
    made(cell_paper_text); LS_CHECK(strstr(text, "Place       10.50000, -20.50000") && strstr(text, "strongest at 10.12346, -20.65432"));
    made(cell_paper_csv); LS_CHECK(strstr(text, ",10.12346,-20.65432\n") && !strstr(text, "10.5000"));
    p.fix = false; made(cell_paper_text); LS_CHECK(strstr(text, "Place       no GPS position"));
}
LS_CASE(changes_are_said_only_against_an_earlier_visit)
{
    begin(); made(cell_paper_text);
    LS_CHECK(strstr(text, "CHANGES SINCE THE LAST VISIT: no earlier visit here to compare with"));
    last.at = 1790000000; last.placed = 1; p.last = &last;
    band(&last, 13, CELL_BY_HACKRF);
    put(&last, &cell[0], -953, CELL_BY_HACKRF);
    last.thing[last.n++] = (lap_visit_thing_t){ CELL_VISIT_KEY(1970000000, false, 55), -800, CELL_BY_HACKRF, 2 };
    cell_here(cell, 4, &now, &last, CELL_BY_HACKRF, &here, how, db10);
    made(cell_paper_text);
    LS_CHECK(strstr(text, "CHANGES SINCE THE LAST VISIT, 2026-09-21 14:13 UTC"));
    LS_CHECK(strstr(text, "0 new, 1 not heard any more, 1 stronger, 0 weaker"));
    LS_CHECK(strstr(text, "  2 not compared:"));                         /* their bands were not searched then */
    LS_CHECK(strstr(text, "PCI 111  001-01           +10 dB"));
    LS_CHECK(strstr(text, "PCI 55 ") && strstr(text, "not heard, -80 dBm then"));
    made(cell_paper_csv); LS_CHECK(strstr(text, "cell gone,1970.0,,,,55,") && strstr(text, "+10 dB,HackRF\n"));
}
LS_CASE(every_line_of_the_table_has_the_same_columns)
{
    begin();
    last.at = 1790000000; p.last = &last;
    band(&last, 13, CELL_BY_HACKRF); last.thing[last.n++] = (lap_visit_thing_t){ CELL_VISIT_KEY(1970000000, false, 55), -800, CELL_BY_HACKRF, 2 };
    cell_here(cell, 4, &now, &last, CELL_BY_HACKRF, &here, how, db10);
    for (int place = 0; place < 2; place++) {
        p.place = place; made(cell_paper_csv);
        int want = -1, lines = 0;
        for (char *line = strtok(text, "\n"); line; line = strtok(NULL, "\n"), lines++) {
            int commas = 0;
            for (const char *c = line; *c; c++) commas += *c == ',';
            if (want < 0) want = commas;
            if (commas != want) ls_fail(__FILE__, __LINE__, "%d commas, not %d: %s", commas, want, line);
        }
        LS_CHECK(lines > 8);
    }
}
LS_CASE(a_full_visit_and_no_clock_and_no_visit_are_said)
{
    begin(); now.more = 3; now.at = 0; p.unix_s = 0;
    cell[3].heard = 1900;
    made(cell_paper_text);
    LS_CHECK(strstr(text, "Made        clock not set"));
    LS_CHECK(strstr(text, "3 more entries found no room in this visit") && strstr(text, "CELLS: 4"));
    p.now = NULL; made(cell_paper_text);
    LS_CHECK(strstr(text, "none from end to end") && strstr(text, "CELLS: 0"));
}

LS_CASE(receiver_and_identity_belong_to_this_visit)
{
    begin();
    now.thing[0].kind = CELL_BY_LR;
    now.thing[2].kind = cell[2].sources = CELL_BY_C6 | CELL_BY_NR;
    made(cell_paper_text);
    LS_CHECK(!strstr(text, "001-01") && !strstr(text, "SIB1 read"));
    made(cell_paper_csv);
    LS_CHECK(!strstr(text, "001-01") && strstr(text, ",LR2021\n"));
    LS_CHECK(strstr(text, "2115.0,,,,333,,NR broadcast,") && strstr(text, ",C6\n"));
}

LS_CASE(saving_twice_preserves_the_first_pair_and_all_networks)
{
    begin();
    char first[64], second[64], stem[48], path[96];
    snprintf(stem, sizeof(stem), "test_survey_%lu", (unsigned long)time(NULL));
    LS_CHECK(cell_paper_files(&p, ".", stem, first));
    p.place = true;
    LS_CHECK(cell_paper_files(&p, ".", stem, second));
    LS_CHECK(strcmp(first, second));
    for (int i = 0; i < 4; i++) {
        snprintf(path, sizeof(path), "%s.%s", i < 2 ? first : second, i % 2 ? "csv" : "txt");
        FILE *f = fopen(path, "rb");
        LS_CHECK(f);
        if (!f) continue;
        text[fread(text, 1, sizeof(text)-1, f)] = 0;
        fclose(f);
        remove(path);
        LS_CHECK(strstr(text, "001-01 001-002"));
        LS_CHECK((strstr(text, "10.12346") != NULL) == (i >= 2));
    }
    LS_CHECK(!cell_paper_files(&p, "./missing_test_dir/no_card", stem, first));
}
