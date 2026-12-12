#include "ls_chandb.h"

#include <ctype.h>
#include <errno.h>
#include <inttypes.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef ESP_PLATFORM
#include <sys/stat.h>
#include <unistd.h>
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "ls_time.h"
#else
#include <stdatomic.h>
#define EXT_RAM_BSS_ATTR
#ifdef _WIN32
#include <windows.h>
#endif
#endif

enum { TABLE_LOCK, FILE_LOCK };

#ifdef ESP_PLATFORM
static portMUX_TYPE init_mux = portMUX_INITIALIZER_UNLOCKED;
static StaticSemaphore_t mutex_store[2];
static SemaphoreHandle_t mutexes[2];

static void take(int k)
{
    portENTER_CRITICAL(&init_mux);
    if (!mutexes[k]) mutexes[k] = xSemaphoreCreateMutexStatic(&mutex_store[k]);
    portEXIT_CRITICAL(&init_mux);
    xSemaphoreTake(mutexes[k], portMAX_DELAY);
}

static void give(int k) { xSemaphoreGive(mutexes[k]); }
#else
static atomic_flag locks[2] = { ATOMIC_FLAG_INIT, ATOMIC_FLAG_INIT };

static void take(int k)
{
    while (atomic_flag_test_and_set_explicit(&locks[k], memory_order_acquire)) {}
}

static void give(int k) { atomic_flag_clear_explicit(&locks[k], memory_order_release); }
#endif

static void *allocate(size_t count, size_t size)
{
#ifdef ESP_PLATFORM
    return heap_caps_calloc(count, size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
    return calloc(count, size);
#endif
}

static uint32_t uptime_s(void)
{
#ifdef ESP_PLATFORM
    return (uint32_t)(esp_timer_get_time() / 1000000);
#elif defined(_WIN32)
    return (uint32_t)(GetTickCount64() / 1000);
#else
    struct timespec t;
    return clock_gettime(CLOCK_MONOTONIC, &t) == 0 ? (uint32_t)t.tv_sec : 0;
#endif
}

static uint32_t wall_s(void)
{
#ifdef ESP_PLATFORM
    if (!ls_time_is_synced()) return 0;
#endif
    time_t now = time(NULL);
    return now > 0 && (uint64_t)now <= UINT32_MAX ? (uint32_t)now : 0;
}

_Static_assert(sizeof(ls_chan_t) == 120, "channel file record size");

static ls_chan_t *records;
static uint16_t *indices;
static int count;
static uint32_t revision, sequence;
static bool dirty;
static EXT_RAM_BSS_ATTR char selected_path[512];
static const char *file_path = LS_CHANDB_PATH;

const char *ls_chandb_mode_name(uint8_t mode)
{
    static const char *const names[LS_CH_COUNT] = {
        "UNKNOWN", "P25", "P25P2", "DMR", "NXDN", "NFM", "WFM", "AM",
        "USB", "LSB", "POCSAG", "FLEX", "ADSB", "MESHCORE", "MESHTASTIC",
        "LORA", "AIS", "ACARS", "APRS"
    };
    return mode < LS_CH_COUNT ? names[mode] : names[LS_CH_UNKNOWN];
}

static void changed(void)
{
    dirty = true;
    revision++;
}

bool ls_chandb_dirty(void)
{
    take(TABLE_LOCK);
    bool result = dirty;
    give(TABLE_LOCK);
    return result;
}

uint32_t ls_chandb_rev(void)
{
    take(TABLE_LOCK);
    uint32_t result = revision;
    give(TABLE_LOCK);
    return result;
}

int ls_chandb_count(void)
{
    take(TABLE_LOCK);
    int result = count;
    give(TABLE_LOCK);
    return result;
}

void ls_chandb_clear(void)
{
    take(TABLE_LOCK);
    if (count) {
        count = 0;
        changed();
    }
    give(TABLE_LOCK);
}

static uint64_t delta_hz(uint64_t a, uint64_t b) { return a >= b ? a - b : b - a; }

static bool valid_pos(double lat, double lon)
{
    return fabs(lat) <= 90 && fabs(lon) <= 180;
}

static double wrap_lon(double value)
{
    if (value > 180) return value - 360;
    if (value < -180) return value + 360;
    return value;
}

static bool within(const ls_chan_t *r, double lat, double lon, double km)
{
    double y = r->lat_e5 / 1e5;
    double dy = (y - lat) * 111.195;
    if (fabs(dy) > km) return false;
    double dx = 111.195 * wrap_lon(r->lon_e5 / 1e5 - lon) *
                cos((lat + y) * 0.008726646259971648);
    return dx * dx + dy * dy <= km * km;
}

static bool same_system(const ls_chan_t *r, const ls_chan_obs_t *o)
{
    if (o->mode != LS_CH_P25 && o->mode != LS_CH_P25P2) return true;
    unsigned both = r->have & o->have;
    return (!(both & LS_CHO_NAC) || r->nac == o->nac) &&
           (!(both & LS_CHO_SYSID) || r->sysid == o->sysid) &&
           (!(both & LS_CHO_WACN) || r->wacn == o->wacn);
}

static int matching(const ls_chan_obs_t *o)
{
    int best = -1;
    uint64_t distance = LS_CHANDB_MERGE_HZ;
    for (int i = 0; i < count; ++i) {
        ls_chan_t *r = &records[i];
        if (r->mode != o->mode || !!(r->flags & LS_CHF_POS) != o->have_pos) continue;
        uint64_t diff = delta_hz(r->hz, o->hz);
        if (diff > distance || !same_system(r, o)) continue;
        if (o->have_pos && !within(r, o->lat, o->lon, LS_CHANDB_CELL_KM)) continue;
        best = i;
        distance = diff;
        if (!diff) break;
    }
    return best;
}

static uint32_t stamp(const ls_chan_t *r) { return r->last_s ? r->last_s : r->up_s; }

static int victim(void)
{
    int best = -1;
    for (int i = 0; i < count; ++i) {
        const ls_chan_t *r = &records[i];
        if (r->flags & (LS_CHF_USER | LS_CHF_FAV)) continue;
        if (best < 0 || stamp(r) < stamp(&records[best]) ||
            (stamp(r) == stamp(&records[best]) && r->hits < records[best].hits))
            best = i;
    }
    return best;
}

static void remember_id(ls_chan_t *r, uint32_t id)
{
    unsigned i = 0;
    while (i < r->n_ids && r->ids[i] != id) ++i;
    if (i == r->n_ids) {
        if (r->ids_seen < UINT32_MAX) ++r->ids_seen;
        if (r->n_ids < 6) ++r->n_ids;
        else --i;
    }
    memmove(r->ids + 1, r->ids, i * sizeof(id));
    r->ids[0] = id;
}

static void mean_coordinate(int32_t *whole, int16_t *fraction, double degrees,
                            uint32_t hits, bool longitude)
{
    double mean = (*whole + *fraction / 32768.0) / 1e5;
    double delta = degrees - mean;
    if (longitude) delta = wrap_lon(delta);
    mean += delta / hits;
    if (longitude) mean = wrap_lon(mean);
    double scaled = mean * 1e5;
    *whole = (int32_t)lround(scaled);
    *fraction = (int16_t)lround((scaled - *whole) * 32768.0);
}

typedef struct {
    uint32_t hits, first, last, ids[6];
    unsigned n_ids;
} csv_history_t;

static void copy_label(ls_chan_t *r, const char *label)
{
    size_t n = 0;
    while (n + 1 < sizeof(r->label) && label[n]) ++n;
    memcpy(r->label, label, n);
    r->label[n] = 0;
}

static int observe(const ls_chan_obs_t *o, const csv_history_t *history)
{
    if (!o || !o->hz || o->mode >= LS_CH_COUNT || o->source > LS_CHS_USER ||
        (o->have_pos && !valid_pos(o->lat, o->lon))) return -1;
    take(TABLE_LOCK);
    int i = matching(o);
    bool fresh = i < 0;
    if (fresh && records) i = count < LS_CHANDB_MAX ? count++ : victim();
    if (i < 0) {
        give(TABLE_LOCK);
        return -1;
    }
    ls_chan_t *r = &records[i];
    if (fresh) {
        memset(r, 0, sizeof(*r));
        r->hz = o->hz;
        r->mode = o->mode;
        r->best_rssi10 = r->last_rssi10 = INT16_MIN;
    }
    if (history && history->hits) {
        if (r->hits < history->hits) r->hits = history->hits;
    } else if (r->hits < UINT32_MAX) ++r->hits;
    if (o->have_pos) {
        mean_coordinate(&r->lat_e5, &r->lat_fraction, o->lat, fresh ? 1 : r->hits, false);
        mean_coordinate(&r->lon_e5, &r->lon_fraction, o->lon, fresh ? 1 : r->hits, true);
        r->flags |= LS_CHF_POS;
    }
    r->source = o->source;
    if (o->source >= LS_CHS_IMPORT) r->flags |= LS_CHF_USER;
    if (o->label && *o->label) copy_label(r, o->label);
    if (o->rssi10 != INT16_MIN) {
        r->last_rssi10 = o->rssi10;
        if (o->rssi10 > r->best_rssi10) r->best_rssi10 = o->rssi10;
    }
    uint32_t first = history && history->first ? history->first : o->unix_s;
    uint32_t last = history && history->last ? history->last : o->unix_s;
    if (first && (!r->first_s || first < r->first_s)) r->first_s = first;
    if (last > r->last_s) r->last_s = last;
    if (!last) r->up_s = uptime_s();
    if (o->have & LS_CHO_NAC) r->nac = o->nac;
    if (o->have & LS_CHO_SYSID) r->sysid = o->sysid;
    if (o->have & LS_CHO_WACN) r->wacn = o->wacn;
    if (o->have & LS_CHO_SITE) {
        r->rfss = o->rfss;
        r->site = o->site;
    }
    if (o->have & LS_CHO_CC) {
        r->cc = o->cc;
        r->flags |= LS_CHF_CC;
    }
    if (o->have & LS_CHO_LORA) {
        r->sf = o->sf;
        r->bw_hz = o->bw_hz;
    }
    r->have |= (uint8_t)o->have;
    unsigned p25 = LS_CHO_NAC | LS_CHO_WACN | LS_CHO_SYSID;
    if ((r->have & p25) == p25) r->flags |= LS_CHF_P25IDS;
    if (o->have & LS_CHO_ID) remember_id(r, o->id);
    if (history) {
        for (unsigned j = history->n_ids; j > 0; --j) remember_id(r, history->ids[j - 1]);
        if (history->n_ids) r->have |= LS_CHO_ID;
    }
    if (!++sequence) ++sequence;
    r->seq = sequence;
    changed();
    give(TABLE_LOCK);
    return fresh;
}

bool ls_chandb_observe(const ls_chan_obs_t *o) { return observe(o, NULL) > 0; }

bool ls_chandb_forget(uint64_t hz, uint8_t mode)
{
    bool found = false;
    take(TABLE_LOCK);
    for (int i = count - 1; i >= 0; --i) {
        if (records[i].hz == hz && records[i].mode == mode) {
            records[i] = records[--count];
            found = true;
        }
    }
    if (found) changed();
    give(TABLE_LOCK);
    return found;
}

static bool edit(uint64_t hz, uint8_t mode, unsigned flag, bool on, const char *label)
{
    bool found = false;
    take(TABLE_LOCK);
    for (int i = 0; i < count; ++i) {
        ls_chan_t *r = &records[i];
        if (r->hz != hz || r->mode != mode) continue;
        if (label) copy_label(r, label);
        else if (on) r->flags |= flag;
        else r->flags &= (uint16_t)~flag;
        found = true;
    }
    if (found) changed();
    give(TABLE_LOCK);
    return found;
}

bool ls_chandb_set_fav(uint64_t hz, uint8_t mode, bool on)
{
    return edit(hz, mode, LS_CHF_FAV, on, NULL);
}

bool ls_chandb_set_hidden(uint64_t hz, uint8_t mode, bool on)
{
    return edit(hz, mode, LS_CHF_HIDE, on, NULL);
}

bool ls_chandb_set_label(uint64_t hz, uint8_t mode, const char *label)
{
    return edit(hz, mode, 0, false, label ? label : "");
}

static int best_first(const void *a, const void *b)
{
    int i = *(const uint16_t *)a, j = *(const uint16_t *)b;
    const ls_chan_t *x = &records[i], *y = &records[j];
    if ((x->flags ^ y->flags) & LS_CHF_FAV) return x->flags & LS_CHF_FAV ? -1 : 1;
    if (x->hits != y->hits) return x->hits > y->hits ? -1 : 1;
    if (x->seq != y->seq) return x->seq > y->seq ? -1 : 1;
    if (stamp(x) != stamp(y)) return stamp(x) > stamp(y) ? -1 : 1;
    return i - j;
}

static int query(bool tune, uint64_t hz, uint32_t tol, bool have_pos, double lat,
                 double lon, float km, uint32_t mask, ls_chan_t *out, int cap)
{
    if (!out || cap <= 0) return 0;
    take(TABLE_LOCK);
    int n = 0;
    for (int i = 0; i < count; ++i) {
        const ls_chan_t *r = &records[i];
        if (r->flags & LS_CHF_HIDE) continue;
        if (mask && !(mask & (1u << r->mode))) continue;
        if (tune && delta_hz(r->hz, hz) > tol) continue;
        if (have_pos && km > 0) {
            if (r->flags & LS_CHF_POS) {
                if (!within(r, lat, lon, km)) continue;
            } else if (!tune) continue;
        }
        indices[n++] = (uint16_t)i;
    }
    if (n > 1) qsort(indices, (size_t)n, sizeof(indices[0]), best_first);
    if (n > cap) n = cap;
    for (int i = 0; i < n; ++i) out[i] = records[indices[i]];
    give(TABLE_LOCK);
    return n;
}

int ls_chandb_near(bool have_pos, double lat, double lon, float km,
                   uint32_t mode_mask, ls_chan_t *out, int cap)
{
    return query(false, 0, 0, have_pos, lat, lon, km, mode_mask, out, cap);
}

int ls_chandb_at(uint64_t hz, uint32_t tol_hz, bool have_pos, double lat,
                 double lon, float km, ls_chan_t *out, int cap)
{
    return query(true, hz, tol_hz, have_pos, lat, lon, km, 0, out, cap);
}

int ls_chandb_to_scan(const ls_chan_t *rows, int n, scan_channel_t *out, int cap)
{
    int used = 0;
    for (int i = 0; rows && out && i < n && used < cap; ++i) {
        const ls_chan_t *r = &rows[i];
        if (r->hz < 1000000 || r->hz > 2000000000) continue;
        uint8_t mode;
        switch (r->mode) {
        case LS_CH_P25: case LS_CH_P25P2: mode = SCAN_MODE_P25; break;
        case LS_CH_NFM: case LS_CH_DMR: case LS_CH_NXDN: case LS_CH_AM:
            mode = SCAN_MODE_NFM; break;
        case LS_CH_WFM: mode = SCAN_MODE_WFM; break;
        default: continue;
        }
        scan_channel_t ch = { .freq_hz = (uint32_t)r->hz, .mode = mode,
                              .flags = SCAN_FLAG_ENABLED };
        if (r->label[0]) snprintf(ch.name, sizeof(ch.name), "%.*s", (int)sizeof(ch.name) - 1, r->label);
        else snprintf(ch.name, sizeof(ch.name), "%s %.4f", ls_chandb_mode_name(r->mode), r->hz / 1e6);
        if (r->flags & LS_CHF_POS) {
            ch.lat_e7 = r->lat_e5 * 100;
            ch.lon_e7 = r->lon_e5 * 100;
            ch.radius_m = 25000;
        }
        out[used++] = ch;
    }
    return used;
}

typedef struct {
    uint32_t magic;
    uint16_t version, size;
    uint32_t count, crc;
} file_header_t;

_Static_assert(sizeof(file_header_t) == 16, "channel file header size");
enum { FILE_MAGIC = 0x4244434c, FILE_VERSION = 1 };

static uint32_t crc32(const ls_chan_t *rows, size_t n)
{
    uint32_t crc = UINT32_MAX;
    const unsigned char *p = (const unsigned char *)rows;
    for (size_t i = 0; i < n * sizeof(*rows); ++i) {
        crc ^= p[i];
        for (int k = 0; k < 8; ++k)
            crc = (crc >> 1) ^ (0xedb88320u & (0u - (crc & 1u)));
    }
    return ~crc;
}

static bool replace_file(const char *from, const char *to)
{
#ifdef _WIN32
    return MoveFileExA(from, to, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
#elif defined(ESP_PLATFORM)
    if (rename(from, to) == 0) return true;
    if (errno != EEXIST && errno != EACCES) return false;
    static EXT_RAM_BSS_ATTR char backup[sizeof(selected_path) + 12];
    snprintf(backup, sizeof(backup), "%s.bak", to);
    if (remove(backup) && errno != ENOENT) return false;
    if (rename(to, backup)) return false;
    if (rename(from, to)) {
        rename(backup, to);
        return false;
    }
    remove(backup);
    return true;
#else
    return rename(from, to) == 0;
#endif
}

void ls_chandb_set_path(const char *path)
{
    if (!path) path = LS_CHANDB_PATH;
    take(FILE_LOCK);
    if (!strcmp(path, LS_CHANDB_PATH)) file_path = LS_CHANDB_PATH;
    else {
        if (strlen(path) < sizeof(selected_path)) strcpy(selected_path, path);
        else selected_path[0] = 0;
        file_path = selected_path;
    }
    give(FILE_LOCK);
}

static bool write_file(const ls_chan_t *snapshot, unsigned n)
{
    static EXT_RAM_BSS_ATTR char tmp[sizeof(selected_path) + 4];
    snprintf(tmp, sizeof(tmp), "%s.tmp", file_path);
#ifdef ESP_PLATFORM
    if (!strcmp(file_path, LS_CHANDB_PATH) &&
        mkdir("/sdcard/lakeshark", 0777) && errno != EEXIST) return false;
#endif
    FILE *f = fopen(tmp, "wb");
    if (!f) return false;
    file_header_t header = {FILE_MAGIC, FILE_VERSION, sizeof(ls_chan_t), n, crc32(snapshot, n)};
    bool ok = fwrite(&header, sizeof(header), 1, f) == 1 &&
              (!n || fwrite(snapshot, sizeof(*snapshot), n, f) == n);
    if (fflush(f)) ok = false;
#ifdef ESP_PLATFORM
    if (ok && fsync(fileno(f))) ok = false;
#endif
    if (fclose(f)) ok = false;
    if (ok) ok = replace_file(tmp, file_path);
    if (!ok) remove(tmp);
    return ok;
}

bool ls_chandb_save(void)
{
    take(FILE_LOCK);
    take(TABLE_LOCK);
    if (!dirty) {
        give(TABLE_LOCK);
        give(FILE_LOCK);
        return true;
    }
    unsigned n = (unsigned)count;
    uint32_t rev = revision;
    ls_chan_t *snapshot = n ? allocate(n, sizeof(*snapshot)) : NULL;
    if (snapshot) memcpy(snapshot, records, n * sizeof(*records));
    give(TABLE_LOCK);
    bool ok = file_path[0] && (!n || snapshot) && write_file(snapshot, n);
    free(snapshot);
    take(TABLE_LOCK);
    if (ok && revision == rev) dirty = false;
    give(TABLE_LOCK);
    give(FILE_LOCK);
    return ok;
}

enum read_result { READ_OK, READ_BAD, READ_FAILED };

static enum read_result read_file(ls_chan_t *buffer, int *kept, bool *aged)
{
    FILE *f = fopen(file_path, "rb");
#ifdef ESP_PLATFORM
    if (!f && errno == ENOENT) {
        char backup[sizeof(selected_path) + 4];
        snprintf(backup, sizeof(backup), "%s.bak", file_path);
        if (rename(backup, file_path) == 0) f = fopen(file_path, "rb");
    }
#endif
    if (!f) return READ_FAILED;
    file_header_t h;
    bool ok = fread(&h, sizeof(h), 1, f) == 1 && h.magic == FILE_MAGIC &&
              h.version == FILE_VERSION && h.size == sizeof(*buffer) && h.count <= LS_CHANDB_MAX &&
              fread(buffer, sizeof(*buffer), h.count, f) == h.count && fgetc(f) == EOF &&
              crc32(buffer, h.count) == h.crc;
    bool failed = ferror(f) != 0;
    if (fclose(f) || failed) return READ_FAILED;
    uint32_t now = wall_s();
    int n = 0;
    for (unsigned i = 0; ok && i < h.count; ++i) {
        ls_chan_t *r = &buffer[i];
        ok = r->hz && r->mode < LS_CH_COUNT && r->source <= LS_CHS_USER && r->n_ids <= 6 &&
             r->hits && memchr(r->label, 0, sizeof(r->label)) &&
             (!(r->flags & LS_CHF_POS) ||
              (r->lat_e5 >= -9000000 && r->lat_e5 <= 9000000 &&
               r->lon_e5 >= -18000000 && r->lon_e5 <= 18000000));
        if (!ok) break;
        if (!(r->flags & (LS_CHF_FAV | LS_CHF_USER)) && r->last_s &&
            now > r->last_s && now - r->last_s > LS_CHANDB_MAX_AGE_S) continue;
        r->seq = 0;
        if ((unsigned)n != i) buffer[n] = *r;
        ++n;
    }
    if (!ok) {
        char old[sizeof(selected_path) + 4];
        snprintf(old, sizeof(old), "%s.old", file_path);
        return replace_file(file_path, old) ? READ_BAD : READ_FAILED;
    }
    *kept = n;
    *aged = (unsigned)n != h.count;
    return READ_OK;
}

static bool load_locked(void)
{
    uint32_t rev = ls_chandb_rev();
    ls_chan_t *buffer = allocate(LS_CHANDB_MAX, sizeof(*buffer));
    if (!buffer) return false;
    int kept = 0;
    bool aged = false;
    enum read_result result = file_path[0] ? read_file(buffer, &kept, &aged) : READ_FAILED;
    take(TABLE_LOCK);
    if (revision != rev) result = READ_FAILED;
    if (!records || result != READ_FAILED) {
        ls_chan_t *previous = records;
        records = buffer;
        count = kept;
        dirty = aged;
        ++revision;
        buffer = previous;
    }
    give(TABLE_LOCK);
    free(buffer);
    return result == READ_OK;
}

bool ls_chandb_load(void)
{
    take(FILE_LOCK);
    if (!indices) indices = allocate(LS_CHANDB_MAX, sizeof(*indices));
    bool ok = indices && load_locked();
    give(FILE_LOCK);
    return ok;
}

bool ls_chandb_init(void)
{
    take(FILE_LOCK);
    if (!indices) indices = allocate(LS_CHANDB_MAX, sizeof(*indices));
    if (indices && !records) load_locked();
    bool ready = records != NULL;
    give(FILE_LOCK);
    return ready;
}

enum column {
    FREQ, MODE, LABEL, LAT, LON, HITS, FIRST, LAST, NAC, WACN, SYSID, CC, IDS,
    LOCATION, DUPLEX, COLUMNS
};

static const char csv_header[] = "freq_hz,mode,label,lat,lon,hits,first,last,nac,wacn,sysid,cc,ids\n";

static bool equal_name(const char *a, const char *b)
{
    while (*a && toupper((unsigned char)*a) == toupper((unsigned char)*b)) {
        ++a;
        ++b;
    }
    return !*a && !*b;
}

static int column_named(const char *name)
{
    static const char *const names[COLUMNS] = {
        "freq_hz", "mode", "label", "lat", "lon", "hits", "first", "last",
        "nac", "wacn", "sysid", "cc", "ids", "location", "duplex"
    };
    for (int i = 0; i < COLUMNS; ++i)
        if (equal_name(name, names[i])) return i;
    if (equal_name(name, "freq") || equal_name(name, "frequency")) return FREQ;
    if (equal_name(name, "name")) return LABEL;
    return -1;
}

typedef struct {
    char *p;
    size_t line;
    int columns[COLUMNS];
    bool hz, chirp;
} csv_reader_t;

static bool csv_row(csv_reader_t *csv, const char **values, bool header, bool *blank)
{
    char *p = csv->p;
    bool ok = true;
    int col = 0;
    for (;;) {
        while (*p == ' ' || *p == '\t') ++p;
        bool quoted = *p == '"';
        if (quoted) ++p;
        char *value = p, *w = p;
        if (quoted) {
            for (;;) {
                if (!*p) { ok = false; break; }
                if (*p == '"') {
                    ++p;
                    if (*p != '"') break;
                }
                if (*p == '\n' || (*p == '\r' && p[1] != '\n')) ++csv->line;
                *w++ = *p++;
            }
            while (*p == ' ' || *p == '\t') ++p;
        }
        while (*p && *p != ',' && *p != '\r' && *p != '\n') {
            if (quoted || *p == '"') ok = false;
            *w++ = *p++;
        }
        if (!quoted)
            while (w > value && (w[-1] == ' ' || w[-1] == '\t')) --w;
        char delimiter = *p;
        if (delimiter) ++p;
        if (delimiter == '\r' && *p == '\n') ++p;
        *w = 0;
        if (header) {
            int k = column_named(value);
            if (k >= 0) csv->columns[k] = col;
            if (k == FREQ) csv->hz = equal_name(value, "freq_hz");
        } else {
            for (int k = 0; k < COLUMNS; ++k)
                if (csv->columns[k] == col) values[k] = value;
        }
        ++col;
        if (delimiter == ',') continue;
        *blank = col == 1 && !*value && !quoted;
        if (delimiter) ++csv->line;
        csv->p = p;
        return ok;
    }
}

static bool unsigned_number(const char *s, uint64_t max, uint64_t *out)
{
    if (!s || !isdigit((unsigned char)*s)) return false;
    char *end;
    errno = 0;
    unsigned long long value = strtoull(s, &end, 10);
    if (*end || errno || value > max) return false;
    *out = value;
    return true;
}

static bool frequency(const char *s, bool hz, uint64_t *out)
{
    if (!s || !*s) return false;
    if (!strchr(s, '.')) {
        if (!unsigned_number(s, UINT64_MAX, out) || !*out) return false;
        if (!hz && *out < 10000) *out *= 1000000;
        return true;
    }
    const char *dot = strchr(s, '.');
    if (strspn(s, "0123456789.") != strlen(s) || strchr(dot + 1, '.') || (dot == s && !dot[1])) return false;
    const uint64_t scale = hz ? 1 : 1000000;
    uint64_t whole = 0, part = 0, unit = scale;
    for (const char *p = s; p < dot; ++p) {
        if (whole > (UINT64_MAX - 9) / 10) return false;
        whole = whole * 10 + (uint64_t)(*p - '0');
    }
    if (whole > UINT64_MAX / scale) return false;
    whole *= scale;
    bool rounded = false;
    for (const char *p = dot + 1; *p; ++p) {
        const unsigned d = (unsigned)(*p - '0');
        if (unit >= 10) {
            unit /= 10;
            part += d * unit;
        } else if (!rounded) {
            part += d >= 5;
            rounded = true;
        }
    }
    if (part > UINT64_MAX - whole) return false;
    *out = whole + part;
    return *out != 0;
}

static uint8_t parse_mode(const char *name, bool chirp)
{
    if (!name) return LS_CH_UNKNOWN;
    if (equal_name(name, "FM") || equal_name(name, "DN") || equal_name(name, "DV")) return LS_CH_NFM;
    for (uint8_t i = 1; i < LS_CH_COUNT; ++i) {
        if (chirp && (i == LS_CH_P25P2 || i == LS_CH_NXDN || i > LS_CH_LSB)) continue;
        if (equal_name(name, ls_chandb_mode_name(i))) return i;
    }
    return LS_CH_UNKNOWN;
}

static bool coordinate(const char *s, double limit, double *out)
{
    if (!s || !*s) return false;
    char *end;
    *out = strtod(s, &end);
    return end != s && !*end && fabs(*out) <= limit;
}

static bool read_history(const char **v, ls_chan_obs_t *o, csv_history_t *h)
{
    uint32_t numbers[CC + 1] = {0};
    static const uint32_t maxima[] = {
        [HITS] = UINT32_MAX, [FIRST] = UINT32_MAX, [LAST] = UINT32_MAX,
        [NAC] = UINT16_MAX, [WACN] = UINT32_MAX, [SYSID] = UINT16_MAX, [CC] = UINT8_MAX
    };
    for (int k = HITS; k <= CC; ++k) {
        if (!v[k] || !*v[k]) continue;
        uint64_t val;
        if (!unsigned_number(v[k], maxima[k], &val)) return false;
        numbers[k] = (uint32_t)val;
    }
    h->hits = numbers[HITS];
    h->first = numbers[FIRST];
    h->last = numbers[LAST];
    o->nac = (uint16_t)numbers[NAC];
    o->wacn = numbers[WACN];
    o->sysid = (uint16_t)numbers[SYSID];
    o->cc = (uint8_t)numbers[CC];
    if (v[NAC] && *v[NAC]) o->have |= LS_CHO_NAC;
    if (v[WACN] && *v[WACN]) o->have |= LS_CHO_WACN;
    if (v[SYSID] && *v[SYSID]) o->have |= LS_CHO_SYSID;
    if (v[CC] && *v[CC]) o->have |= LS_CHO_CC;
    const char *p = v[IDS];
    while (p && *p) {
        if (h->n_ids == 6 || !isdigit((unsigned char)*p)) return false;
        char *end;
        errno = 0;
        unsigned long long id = strtoull(p, &end, 10);
        if (errno || id > UINT32_MAX || (*end && (*end != '|' || !end[1]))) return false;
        h->ids[h->n_ids++] = (uint32_t)id;
        p = *end ? end + 1 : end;
    }
    return true;
}

static const char *import_row(const csv_reader_t *csv, const char **v, bool have_pos,
                              double lat, double lon)
{
    ls_chan_obs_t o = { .source = LS_CHS_IMPORT, .rssi10 = INT16_MIN, .label = v[LABEL],
                        .have_pos = have_pos, .lat = lat, .lon = lon };
    if (!frequency(v[FREQ], csv->hz, &o.hz)) return "bad frequency";
    o.mode = parse_mode(v[MODE], csv->chirp);
    if ((v[LAT] && *v[LAT]) || (v[LON] && *v[LON])) {
        if (!coordinate(v[LAT], 90, &o.lat) || !coordinate(v[LON], 180, &o.lon))
            return "bad position";
        o.have_pos = true;
    }
    if (o.have_pos && !valid_pos(o.lat, o.lon)) return "bad position";
    csv_history_t history = {0};
    if (!read_history(v, &o, &history)) return "bad channel data";
    return observe(&o, &history) < 0 ? "no channel slot" : NULL;
}

int ls_chandb_import_text(const char *text, size_t n, bool have_pos, double lat,
                          double lon, char *note, size_t note_cap)
{
    if (!note) note_cap = 0;
    if (note_cap) note[0] = 0;
    if (n && text && text[n - 1] == 0) --n;
    if (!text || n > INT_MAX || memchr(text, 0, n)) {
        if (note_cap) snprintf(note, note_cap, "Invalid CSV input");
        return 0;
    }
    char *copy = allocate(n + 1, 1);
    if (!copy) {
        if (note_cap) snprintf(note, note_cap, "Out of memory");
        return 0;
    }
    memcpy(copy, text, n);
    csv_reader_t csv = { .p = copy, .line = 1 };
    if (n >= 3 && !memcmp(copy, "\xef\xbb\xbf", 3)) csv.p += 3;
    for (int i = 0; i < COLUMNS; ++i) csv.columns[i] = -1;
    bool blank;
    if (!csv_row(&csv, NULL, true, &blank) || csv.columns[FREQ] < 0) {
        if (note_cap) snprintf(note, note_cap, "Missing CSV frequency header");
        free(copy);
        return 0;
    }
    csv.chirp = csv.columns[LOCATION] >= 0 && csv.columns[DUPLEX] >= 0;
    int imported = 0, skipped = 0;
    char detail[88] = "";
    while (*csv.p) {
        const char *values[COLUMNS] = {0};
        size_t line = csv.line;
        bool ok = csv_row(&csv, values, false, &blank);
        if (ok && blank) continue;
        const char *error = ok ? import_row(&csv, values, have_pos, lat, lon) : "bad CSV";
        if (error) {
            if (!skipped) snprintf(detail, sizeof(detail), " (line %lu: %s)", (unsigned long)line, error);
            ++skipped;
        } else ++imported;
    }
    if (note_cap) snprintf(note, note_cap, "%d channels from %s, %d skipped%s",
                           imported, csv.chirp ? "CHIRP" : "CSV", skipped, detail);
    free(copy);
    return imported;
}

static int csv_line(const ls_chan_t *r, char *line, size_t cap)
{
    char label[2 * sizeof(r->label) + 3], lat[20] = "", lon[20] = "";
    char *w = label;
    *w++ = '"';
    for (const char *p = r->label; *p; ++p) {
        if (*p == '"') *w++ = '"';
        *w++ = *p;
    }
    *w++ = '"';
    *w = 0;
    if (r->flags & LS_CHF_POS) {
        snprintf(lat, sizeof(lat), "%.5f", r->lat_e5 / 1e5);
        snprintf(lon, sizeof(lon), "%.5f", r->lon_e5 / 1e5);
    }
    char nac[12] = "", sysid[12] = "", wacn[12] = "", cc[4] = "";
    if (r->have & LS_CHO_NAC) snprintf(nac, sizeof(nac), "%u", (unsigned)r->nac);
    if (r->have & LS_CHO_WACN) snprintf(wacn, sizeof(wacn), "%" PRIu32, r->wacn);
    if (r->have & LS_CHO_SYSID) snprintf(sysid, sizeof(sysid), "%u", (unsigned)r->sysid);
    if (r->flags & LS_CHF_CC) snprintf(cc, sizeof(cc), "%u", (unsigned)r->cc);
    char ids[6 * 11] = "";
    size_t length = 0;
    for (unsigned i = 0; i < r->n_ids; ++i)
        length += snprintf(ids + length, sizeof(ids) - length, "%s%" PRIu32, i ? "|" : "", r->ids[i]);
    return snprintf(line, cap, "%" PRIu64 ",%s,%s,%s,%s,%" PRIu32 ",%" PRIu32 ",%" PRIu32 ",%s,%s,%s,%s,%s\n",
                    r->hz, ls_chandb_mode_name(r->mode), label, lat, lon, r->hits,
                    r->first_s, r->last_s, nac, wacn, sysid, cc, ids);
}

int ls_chandb_export_csv(char *out, size_t cap, int first, int *next)
{
    if (next) *next = first;
    if (!out || !cap || first < 0) return -1;
    out[0] = 0;
    size_t used = first ? 0 : sizeof(csv_header) - 1;
    if (used >= cap) return -1;
    if (used) memcpy(out, csv_header, used + 1);
    take(TABLE_LOCK);
    int i = first;
    while (i < count) {
        char line[320];
        int len = csv_line(&records[i], line, sizeof(line));
        if (len < 0 || (size_t)len >= sizeof(line) || (size_t)len >= cap - used) break;
        memcpy(out + used, line, (size_t)len + 1);
        used += (size_t)len;
        ++i;
    }
    bool more = i < count;
    give(TABLE_LOCK);
    if (more && i == first) {
        out[0] = 0;
        return -1;
    }
    if (next) *next = more ? i : -1;
    return (int)used;
}
