/* See cell_paper.h. */
#include "cell_paper.h"
#include "cell_core.h"
#include <math.h>
#include <errno.h>
#include <sys/stat.h>
#include <string.h>
#include <time.h>

static const char *radio(uint8_t by) { return by & CELL_BY_C6 ? "C6" : by == CELL_BY_HACKRF ? "HackRF" : by == CELL_BY_LR ? "LR2021" : by == CELL_BY_RTL ? "RTL-SDR" : "?"; }
static const char *utc(uint32_t t, char *out, size_t n)
{
    const time_t at = (time_t)t;
    struct tm tm;
#ifdef _WIN32
    const bool ok = t && !gmtime_s(&tm, &at);
#else
    const bool ok = t && gmtime_r(&at, &tm);
#endif
    if (!ok || !strftime(out, n, "%Y-%m-%d %H:%M UTC", &tm)) snprintf(out, n, "clock not set");
    return out;
}
static bool inside(unsigned a, unsigned b) { return cell_bands[a].low >= cell_bands[b].low && cell_bands[a].high <= cell_bands[b].high; }
static bool overlap(unsigned a, unsigned b) { return cell_bands[a].low < cell_bands[b].high && cell_bands[b].low < cell_bands[a].high; }
uint32_t cell_paper_searched(const cell_paper_t *p, uint8_t by[32])
{
    uint32_t rows = 0;
    memset(by, 0, 32);
    for (int i = 0; p->now && i < p->now->n; i++) {
        const lap_visit_thing_t *t = &p->now->thing[i];
        const unsigned row = t->key & 0xFFFFu;
        if (!CELL_VISIT_IS_BAND(t->key) || row >= cell_band_total) continue;
        rows |= 1u << row;
        by[row] = t->kind;
    }
    for (unsigned a = 0; a < cell_band_total; a++)
        for (unsigned b = 0; b < cell_band_total && !(rows >> a & 1); b++)
            if (a != b && lap_visit_find(p->now, CELL_VISIT_BAND(b)) && inside(a, b)) { rows |= 1u << a; by[a] = by[b]; }
    return rows;
}
/* Heard on this visit, not only at some time. */
static bool listed(const cell_paper_t *p, const cell_entry_t *e)
{
    if (!p->now) return false;
    if (lap_visit_find(p->now, CELL_VISIT_KEY(e->hz, e->tdd, e->pci))) return true;
    return p->now->more && e->heard && e->heard + p->now->stay >= p->uptime_s;     /* the visit's own list was full */
}
unsigned cell_paper_cells(const cell_paper_t *p)
{
    unsigned n = 0;
    for (unsigned i = 0; i < p->n; i++) n += listed(p, &p->cell[i]);
    return n;
}
static unsigned heard_in(const cell_paper_t *p, unsigned row)
{
    unsigned n = 0;
    for (unsigned i = 0; i < p->n; i++) n += !(p->cell[i].sources & CELL_BY_NR) && p->cell[i].hz >= cell_bands[row].low && p->cell[i].hz < cell_bands[row].high && listed(p, &p->cell[i]);
    return n;
}
/* Why nothing can be said about a row nobody searched whole. */
static const char *why_not(const cell_paper_t *p, unsigned row, uint32_t done)
{
    const unsigned reach = cell_row_reach(row), have = p->source == CELL_BY_HACKRF ? CELL_REACH_HACKRF : p->source == CELL_BY_LR ? CELL_REACH_LR : CELL_REACH_RTL;
    if (heard_in(p, row)) return "only single channels";
    for (unsigned b = 0; b < cell_band_total; b++) if (done >> b & 1 && overlap(row, b)) return "only a part of it";
    if (reach & have) return "not looked at";
    return reach & CELL_REACH_LR ? "needs a HackRF or an LR2021" : "needs a HackRF";
}
/* The rows to name as searched: none that a wider searched one holds. */
static bool widest(uint32_t rows, unsigned a)
{
    for (unsigned b = 0; b < cell_band_total; b++)
        if (a != b && rows >> b & 1 && inside(a, b) && (!inside(b, a) || b < a)) return false;
    return true;
}
/* A reader looks a band up by its MHz, not by its place in our table. */
static void by_mhz(uint8_t *row, unsigned n)
{
    for (unsigned i = 1; i < n; i++)
        for (unsigned k = i; k && cell_bands[row[k - 1]].low > cell_bands[row[k]].low; k--) { const uint8_t t = row[k]; row[k] = row[k - 1]; row[k - 1] = t; }
}
static unsigned found(uint32_t done, uint8_t *row)
{
    unsigned n = 0;
    for (unsigned r = 0; r < cell_band_total; r++) if (done >> r & 1 && widest(done, r)) row[n++] = (uint8_t)r;
    by_mhz(row, n);
    return n;
}
/* What the region has, or nothing when all of it was searched. */
static unsigned missing(const cell_paper_t *p, uint32_t done, uint8_t *row)
{
    unsigned n = 0, all = cell_region_walk(p->region, CELL_REACH_RTL | CELL_REACH_LR | CELL_REACH_HACKRF, row);
    for (unsigned i = 0; i < all; i++) if (!(done >> row[i] & 1)) row[n++] = row[i];
    by_mhz(row, n);
    return n;
}
/* A shared book can retain a name read on an earlier visit. */
static bool named_here(const cell_paper_t *p, const cell_entry_t *e)
{
    if (!e->named || e->sources == CELL_BY_LR) return false;
    const lap_visit_thing_t *t = lap_visit_find(p->now, CELL_VISIT_KEY(e->hz, e->tdd, e->pci));
    return (t ? t->kind : p->source) != CELL_BY_LR;
}
static int band_of(const cell_entry_t *e)
{
    if (e->sources & CELL_BY_NR) return -1;
    unsigned b;
    int row = e->band ? cell_band_row(e->band, e->hz) : -1;
    return row >= 0 ? row : cell_bands_at(e->hz, -1, &b, 1) ? (int)b : -1;
}
static const char *surely(const cell_paper_t *p, const cell_entry_t *e, char *out, size_t n)
{
    if (e->sources & CELL_BY_NR) return "NR broadcast";
    if (named_here(p, e)) return "SIB1 read";
    if (e->n_rb) return "broadcast read";
    snprintf(out, n, "heard %u times", e->looks);
    return out;
}
static double wide(unsigned rb) { return rb == 6 ? 1.4 : rb * .2; }
static const char *change(uint8_t how, int16_t db10, char *out, size_t n)
{
    if (how == LAP_VISIT_NEW) return "new";
    if (how == LAP_VISIT_SAME || how == LAP_VISIT_THERE) return "there last time too";
    if (how != LAP_VISIT_UP && how != LAP_VISIT_DOWN) return "";
    snprintf(out, n, "%+d dB", (db10 + (db10 < 0 ? -5 : 5)) / 10);
    return out;
}
static void band_line(FILE *f, unsigned row, const char *tail)
{
    char name[8];
    snprintf(name, sizeof(name), "B%u", cell_bands[row].band);
    fprintf(f, "  %-4s %7.1f to %6.1f MHz   %s", name, cell_bands[row].low / 1e6, cell_bands[row].high / 1e6, tail);
}
bool cell_paper_text(const cell_paper_t *p, FILE *f)
{
    char a[40], b[40];
    uint8_t by[32], left[32], row[32];
    const uint32_t done = cell_paper_searched(p, by);
    const unsigned cells = cell_paper_cells(p), rows = found(done, row), rest = missing(p, done, left);
    fprintf(f, "PHONE CELL SURVEY\n\nMade        %s, %s, CELL WATCH\n", utc(p->unix_s, a, sizeof(a)), p->made_by);
    if (p->now) {
        fprintf(f, "This visit  ");
        if (p->now->at) fprintf(f, "from %s, ", utc(p->now->at, a, sizeof(a)));
        fprintf(f, "%u minutes\n", (unsigned)((p->now->stay + 59) / 60));
    }
    fprintf(f, "Bands for   %s\n", cell_region_where(p->region));
    if (!p->place) fprintf(f, "Place       left out. Cell numbers are in public lists, so whoever has this file can still tell roughly where it was.\n");
    else if (p->fix) fprintf(f, "Place       %.5f, %.5f\n", p->lat, p->lon);
    else fprintf(f, "Place       no GPS position\n");
    fprintf(f, "\nWhat is in here comes from what cells broadcast to everybody. No phone, call or message was listened to.\n"
               "Levels are what the receiver's gain says, not calibrated. A cell that is missing may be too weak or behind a building.\n");

    fprintf(f, "\nBANDS SEARCHED\n");
    if (!rows) fprintf(f, "  none from end to end\n");
    for (unsigned i = 0; i < rows; i++) {
        const unsigned r = row[i], n = heard_in(p, r);
        snprintf(a, sizeof(a), "%-8s %u cell%s", radio(by[r]), n, n == 1 ? "" : "s");
        band_line(f, r, a); fputc('\n', f);
    }
    fprintf(f, "\nBANDS NOT SEARCHED IN FULL\n");
    if (!rest) fprintf(f, "  none of those for %s\n", cell_region_where(p->region));
    for (unsigned i = 0; i < rest; i++) { band_line(f, left[i], why_not(p, left[i], done)); fputc('\n', f); }
    if (p->now && p->now->more) fprintf(f, "  %u more entries found no room in this visit, so both lists can be short\n", p->now->more);

    fprintf(f, "\nCELLS: %u\n", cells);
    if (cells) fprintf(f, "  %-9s %-4s %-6s %-4s %-14s %-6s %-11s %-6s %-6s %-15s\n", "MHz", "band", "EARFCN", "PCI", "operator", "area", "cell", "width", "dBm", "how sure");
    for (unsigned i = 0; i < p->n; i++) {
        const cell_entry_t *e = &p->cell[i];
        if (!listed(p, e)) continue;
        char band[8] = "?", earfcn[12] = "", who[24] = "not read", area[8] = "", cell[16] = "", width[16] = "", level[8] = "";
        const int row = band_of(e);
        unsigned n;
        if (row >= 0) { snprintf(band, sizeof(band), "B%u", cell_bands[row].band); if (cell_hz_to_earfcn((unsigned)row, e->hz, &n)) snprintf(earfcn, sizeof(earfcn), "%u", n); }
        if (named_here(p, e)) {
            cell_entry_name(e, who, sizeof(who));
            snprintf(area, sizeof(area), "%u", e->tac);
            snprintf(cell, sizeof(cell), "%lu-%lu", (unsigned long)(e->eci >> 8), (unsigned long)(e->eci & 255));
        }
        if (e->n_rb) snprintf(width, sizeof(width), "%g", wide(e->n_rb));
        if (e->level10 != CELL_LEVEL_NONE) snprintf(level, sizeof(level), "%d", (e->level10 - 5) / 10);
        fprintf(f, "  %-9.1f %-4s %-6s %-4u %-14.14s %-6s %-11s %-6s %-6s %s\n", e->hz / 1e6, band, earfcn, e->pci, who, area, cell, width, level, surely(p, e, a, sizeof(a)));
        if (named_here(p, e) && e->plmns) {
            fprintf(f, "            PLMN");
            for (unsigned k = 0; k < e->plmns; k++) {
                cell_plmn_text(&e->plmn[k], b, sizeof(b));
                fprintf(f, " %s", b);
            }
            fputc('\n', f);
        }
        if (p->place && e->fix) fprintf(f, "            strongest at %.5f, %.5f\n", e->lat6 / 1e6, e->lon6 / 1e6);
    }

    fprintf(f, "\nCHANGES SINCE THE LAST VISIT");
    if (!p->last || !p->here || !p->here->before) fprintf(f, ": no earlier visit here to compare with\n");
    else {
        const cell_here_t *h = p->here;
        fprintf(f, ", %s\n", utc(p->last->at, a, sizeof(a)));
        fprintf(f, "  %u new, %u not heard any more, %u stronger, %u weaker, %u as before\n", h->news, h->lost, h->up, h->down, h->same);
        unsigned open = 0;
        for (unsigned i = 0; i < p->n; i++) open += listed(p, &p->cell[i]) && !p->how[i];
        if (open) fprintf(f, "  %u not compared: as weak as the weakest then, or in a band not searched then\n", open);
        for (unsigned i = 0; i < p->n; i++) {
            const cell_entry_t *e = &p->cell[i];
            if (!listed(p, e) || (p->how[i] != LAP_VISIT_NEW && p->how[i] != LAP_VISIT_UP && p->how[i] != LAP_VISIT_DOWN)) continue;
            cell_entry_name(e, b, 24);
            fprintf(f, "  %-9.1f PCI %-4u %-16s %s\n", e->hz / 1e6, e->pci, named_here(p, e) ? b : "", change(p->how[i], p->db10[i], a, sizeof(a)));
        }
        for (unsigned i = 0; i < h->lost; i++)
            fprintf(f, "  %-9.1f PCI %-4u %-16s not heard, %d dBm then\n", CELL_VISIT_HZ(h->gone[i].key) / 1e6, (unsigned)CELL_VISIT_PCI(h->gone[i].key), "", h->gone[i].level10 / 10);
        fprintf(f, "  New requires prior coverage. A missing cell requires coverage on this visit with the same receiver.\n");
    }
    unsigned odd = 0;
    for (unsigned i = 0; i < p->n; i++) {
        const cell_entry_t *e = &p->cell[i];
        if (!e->why || !listed(p, e)) continue;
        if (!odd++) fprintf(f, "\nOUT OF THE ORDINARY\n");
        for (unsigned bit = 0; bit < CELL_WHYS; bit++) {
            char line[80];
            if (!(e->why >> bit & 1)) continue;
            cell_why_text(e, 1u << bit, line, sizeof(line));
            fprintf(f, "  %-9.1f PCI %-4u %s\n", e->hz / 1e6, e->pci, line);
        }
    }
    fprintf(f, "%s  Operators rebuild and renumber their networks all the time. Nothing here proves a false cell.\n", odd ? "" : "\n");
    fflush(f);
    return !ferror(f);
}
/* One table for a spreadsheet, the bands in it too: a list of cells alone does
   not say where nobody looked. */
bool cell_paper_csv(const cell_paper_t *p, FILE *f)
{
    char a[40], b[40];
    uint8_t by[32], left[32], row[32];
    const uint32_t done = cell_paper_searched(p, by);
    const unsigned rows = found(done, row), rest = missing(p, done, left);
    fprintf(f, "record,mhz,mhz_to,band,earfcn,pci,duplex,how_sure,operator,plmn,area,cell_id,width_mhz,ports,level_dbm,looks,first_heard,last_heard,since_last_visit,receiver%s\n", p->place ? ",lat,lon" : "");
    for (unsigned i = 0; i < rows; i++)
        fprintf(f, "band searched,%.1f,%.1f,%u,,,,,,,,,,,,,,,,%s%s\n", cell_bands[row[i]].low / 1e6, cell_bands[row[i]].high / 1e6, cell_bands[row[i]].band, radio(by[row[i]]), p->place ? ",," : "");
    for (unsigned i = 0; i < rest; i++)
        fprintf(f, "band not searched,%.1f,%.1f,%u,,,,%s,,,,,,,,,,,,%s\n", cell_bands[left[i]].low / 1e6, cell_bands[left[i]].high / 1e6, cell_bands[left[i]].band, why_not(p, left[i], done), p->place ? ",," : "");
    for (unsigned i = 0; i < p->n; i++) {
        const cell_entry_t *e = &p->cell[i];
        if (!listed(p, e)) continue;
        const int row = band_of(e);
        unsigned n;
        fprintf(f, "cell,%.1f,,", e->hz / 1e6);
        if (row >= 0) fprintf(f, "%u", cell_bands[row].band);
        fputc(',', f);
        if (row >= 0 && cell_hz_to_earfcn((unsigned)row, e->hz, &n)) fprintf(f, "%u", n);
        fprintf(f, ",%u,%s,%s,", e->pci, (e->sources & CELL_BY_NR) ? "" : e->tdd ? "TDD" : "FDD", surely(p, e, a, sizeof(a)));
        if (named_here(p, e)) {
            fprintf(f, "%s,", cell_operator(&e->plmn[0]));
            for (unsigned k = 0; k < e->plmns; k++) {
                cell_plmn_text(&e->plmn[k], b, sizeof(b));
                fprintf(f, "%s%s", k ? " " : "", b);
            }
            fprintf(f, ",%u,%lu,", e->tac, (unsigned long)e->eci);
        } else fprintf(f, ",,,,");
        if (e->n_rb) fprintf(f, "%g,%u,", wide(e->n_rb), e->ports); else fprintf(f, ",,");
        if (e->level10 != CELL_LEVEL_NONE) fprintf(f, "%.1f", e->level10 / 10.);
        fprintf(f, ",%u,%s,", e->looks, e->first ? utc(e->first, a, sizeof(a)) : "");
        fprintf(f, "%s,%s,", e->last ? utc(e->last, a, sizeof(a)) : "", p->last && p->how ? change(p->how[i], p->db10[i], b, sizeof(b)) : "");
        const lap_visit_thing_t *t = lap_visit_find(p->now, CELL_VISIT_KEY(e->hz, e->tdd, e->pci));
        fprintf(f, "%s", t ? radio(t->kind) : "");
        if (p->place) { if (e->fix) fprintf(f, ",%.5f,%.5f", e->lat6 / 1e6, e->lon6 / 1e6); else fprintf(f, ",,"); }
        fputc('\n', f);
    }
    for (unsigned i = 0; p->here && p->here->before && i < p->here->lost; i++)
        fprintf(f, "cell gone,%.1f,,,,%u,,,,,,,,,%d,,,,not heard,%s\n", CELL_VISIT_HZ(p->here->gone[i].key) / 1e6, (unsigned)CELL_VISIT_PCI(p->here->gone[i].key), p->here->gone[i].level10 / 10, p->place ? ",," : "");
    fflush(f);
    return !ferror(f);
}

static bool stage(const cell_paper_t *p, const char *path, bool (*write_report)(const cell_paper_t *, FILE *))
{
    FILE *f = fopen(path, "wb");
    if (!f) return false;
    bool ok = write_report(p, f);
    if (fclose(f)) ok = false;
    if (!ok) remove(path);
    return ok;
}

/* FAT cannot rename a pair atomically. Keep both private until both have
   closed, and leave earlier surveys alone even when the clock repeats. */
bool cell_paper_files(const cell_paper_t *p, const char *dir, const char *stem, char saved[64])
{
    const char *suffix[] = { ".txt", ".csv", ".txt.new", ".csv.new" };
    char path[4][128];
    for (unsigned attempt = 0; attempt < 1000; attempt++) {
        int n = attempt ? snprintf(saved, 64, "%s_%u", stem, attempt) : snprintf(saved, 64, "%s", stem);
        if (n <= 0 || n >= 64) return false;
        unsigned i = 0;
        for (; i < 4; i++) {
            struct stat st;
            n = snprintf(path[i], sizeof(path[i]), "%s/%s%s", dir, saved, suffix[i]);
            if (n < 0 || n >= (int)sizeof(path[i])) return false;
            if (!stat(path[i], &st)) break;
            if (errno != ENOENT) return false;
        }
        if (i < 4) continue;
        if (!stage(p, path[2], cell_paper_text)) return false;
        if (!stage(p, path[3], cell_paper_csv)) { remove(path[2]); return false; }
        if (rename(path[2], path[0])) { remove(path[2]); remove(path[3]); return false; }
        if (rename(path[3], path[1])) { remove(path[0]); remove(path[3]); return false; }
        return true;
    }
    return false;
}
