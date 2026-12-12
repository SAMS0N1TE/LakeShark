#include "ls_chandb_board.h"
#include "ls_chandb.h"
#include "ls_location.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "ls_time.h"
#include <errno.h>
#include <inttypes.h>
#include <limits.h>
#include <float.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

#ifndef LS_CHANDB_CARD_ROOT
#define LS_CHANDB_CARD_ROOT "/sdcard"
#endif

typedef struct {
    const ls_chan_t *row;
    float km;
    uint32_t age;
} display_row_t;

static void *buffer(size_t size)
{
    return heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
}

static int error(const char *msg)
{
    printf("chandb: %s\n", msg);
    return 1;
}

static bool number(const char *s, double max, double *value)
{
    char *end;
    errno = 0;
    *value = strtod(s, &end);
    return *s && !*end && !errno && *value > 0 && *value <= max;
}

static int by_age(const void *a, const void *b)
{
    const display_row_t *x = a, *y = b;
    if (x->age != y->age) return x->age < y->age ? -1 : 1;
    if (x->row->last_s != y->row->last_s) return x->row->last_s < y->row->last_s ? 1 : -1;
    return (x->row->seq < y->row->seq) - (x->row->seq > y->row->seq);
}

static int by_distance(const void *a, const void *b)
{
    const display_row_t *x = a, *y = b;
    if (x->km != y->km) return x->km < y->km ? -1 : 1;
    return by_age(a, b);
}

static void print_row(const display_row_t *v, bool near)
{
    const ls_chan_t *r = v->row;
    printf("%.6f MHz %s hits=%" PRIu32, r->hz / 1e6, ls_chandb_mode_name(r->mode), r->hits);
    if (v->age == UINT32_MAX) printf(" age=?");
    else printf(" age=%" PRIu32 "s", v->age);
    if (near) printf(" %.2f km", (double)v->km);
    if (r->have & LS_CHO_NAC) printf(" NAC=%03X", (unsigned)r->nac);
    if (r->have & LS_CHO_SYSID) printf(" SYSID=%03X", (unsigned)r->sysid);
    if (r->have & LS_CHO_WACN) printf(" WACN=%05" PRIX32, r->wacn);
    if (r->have & LS_CHO_SITE) printf(" RFSS=%u SITE=%u", (unsigned)r->rfss, (unsigned)r->site);
    if (r->have & LS_CHO_CC) printf(" CC=%u", (unsigned)r->cc);
    for (unsigned i = 0; i < r->n_ids; ++i)
        printf("%s%" PRIu32, i ? "," : " ids=", r->ids[i]);
    printf(" %s\n", r->label);
}

static int show_rows(const ls_chan_t *rows, int n, bool near, double lat, double lon, int limit)
{
    display_row_t *v = buffer(n * sizeof(*v));
    if (!v) return error("out of memory");
    uint32_t up = (uint32_t)(esp_timer_get_time() / 1000000);
    uint32_t wall = ls_time_is_synced() ? (uint32_t)time(NULL) : 0;
    for (int i = 0; i < n; ++i) {
        const ls_chan_t *r = &rows[i];
        v[i].row = r;
        v[i].km = near ? ls_location_km(lat, lon, r->lat_e5 / 1e5, r->lon_e5 / 1e5) : 0;
        v[i].age = UINT32_MAX;
        if (r->last_s && wall >= r->last_s) v[i].age = wall - r->last_s;
        else if (!r->last_s && r->seq && up >= r->up_s) v[i].age = up - r->up_s;
    }
    qsort(v, n, sizeof(*v), near ? by_distance : by_age);
    for (int i = 0; i < n && i < limit; ++i) print_row(&v[i], near);
    heap_caps_free(v);
    return 0;
}

static int query(const char *verb, const char *arg)
{
    bool list = !strcmp(verb, "list"), scan = !strcmp(verb, "scan");
    double km = 30, lat = 0, lon = 0, limit = list ? 20 : LS_CHANDB_MAX;
    if (arg && list) {
        if (!number(arg, INT_MAX, &limit) || floor(limit) != limit) return error("invalid row count");
    } else if (arg && !number(arg, FLT_MAX, &km)) return error("invalid radius");
    bool fix = !list && ls_location_here(&lat, &lon) == LS_LOC_SRC_LIVE;
    if (!list && !scan && !fix) return error("no location");
    int cap = ls_chandb_count(), n = 0, rc = 0;
    ls_chan_t *rows = NULL;
    if (cap) {
        rows = buffer(cap * sizeof(*rows));
        if (!rows) return error("out of memory");
        n = ls_chandb_near(fix, lat, lon, (float)km, 0, rows, cap);
    }
    if (scan && n) {
        scan_channel_t *channels = buffer(n * sizeof(*channels));
        if (channels) {
            n = ls_chandb_to_scan(rows, n, channels, n);
            if (n && !scan_channels_replace(channels, n)) rc = error("scan list replacement failed");
            heap_caps_free(channels);
        } else rc = error("out of memory");
    }
    if (scan && !rc) printf("chandb: %d scan channels%s\n", n, n ? "" : ", active list unchanged");
    else if (!scan && n) rc = show_rows(rows, n, !list, lat, lon, (int)limit);
    else if (!scan) puts("chandb: 0 rows");
    heap_caps_free(rows);
    return rc;
}

static int import_file(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) return error(strerror(errno));
    long size = -1;
    if (!fseek(f, 0, SEEK_END)) size = ftell(f);
    if (size < 0 || size > INT_MAX || fseek(f, 0, SEEK_SET)) {
        fclose(f);
        return error("cannot read file size");
    }
    char *data = buffer((size_t)size + 1);
    if (!data) { fclose(f); return error("out of memory"); }
    bool ok = fread(data, 1, size, f) == (size_t)size && !ferror(f);
    if (fclose(f)) ok = false;
    int rc = 1;
    if (ok) {
        double lat = 0, lon = 0;
        bool pos = ls_location_here(&lat, &lon) != LS_LOC_SRC_NONE;
        char note[160];
        rc = ls_chandb_import_text(data, size, pos, lat, lon, note, sizeof(note)) ? 0 : 1;
        printf("chandb: %s\n", note);
    } else error("file read failed");
    heap_caps_free(data);
    return rc;
}

static int csv_file(const char *name)
{
    char path[512];
    if (!strncmp(name, "/sdcard/", 8)) name += 8;
    if (!*name || *name == '/' || strchr(name, '\\') || strchr(name, ':'))
        return error("expected a path on the SD card");
    for (const char *p = name; *p; ) {
        size_t n = strcspn(p, "/");
        if (!n || p[n - 1] == '.' || p[n - 1] == ' ') return error("invalid path component");
        p += n;
        if (*p) ++p;
    }
    if (snprintf(path, sizeof(path), LS_CHANDB_CARD_ROOT "/%s", name) >= (int)sizeof(path))
        return error("path too long");
    return import_file(path);
}

int ls_chandb_command(int argc, char **argv)
{
    if (argc == 1) {
        printf("chandb: count=%d path=%s rev=%" PRIu32 " dirty=%d\n", ls_chandb_count(),
               LS_CHANDB_PATH, ls_chandb_rev(), ls_chandb_dirty());
        return 0;
    }
    if (!ls_chandb_board_ready()) return error("SD database unavailable");
    const char *verb = argv[1];
    if (argc <= 3 && (!strcmp(verb, "list") || !strcmp(verb, "near") || !strcmp(verb, "scan")))
        return query(verb, argc == 3 ? argv[2] : NULL);
    if (argc == 2 && !strcmp(verb, "save")) {
        if (!ls_chandb_board_save()) return error("save failed");
        puts("chandb: ok");
        return 0;
    }
    if (argc == 3 && !strcmp(verb, "import")) return csv_file(argv[2]);
    if (argc == 3 && !strcmp(verb, "clear") && !strcmp(argv[2], "yes")) {
        ls_chandb_clear();
        puts("chandb: cleared");
        return 0;
    }
    return error("list [n] | near [km] | save | import <path> | scan [km] | clear yes");
}
