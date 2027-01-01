#include "subghz_lib.h"

#include <ctype.h>
#include <dirent.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "ls_tx_unlock.h"
#ifdef ESP_PLATFORM
#include "esp_rom_crc.h"
#include "ff.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "ls_sdcard.h"
#endif
#ifndef O_BINARY
#define O_BINARY 0
#endif

#define BIG (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
#define INDEX_DIR  ".lib"
#define CHUNK      8192

/* This runs on a task with a few KB of stack, and the card's driver needs
   about 1.5 KB of it: a model is 3.3 KB, and one on the stack panicked the
   board. */
#ifdef ESP_PLATFORM
#pragma GCC diagnostic error "-Wframe-larger-than=1152"
#endif

/* ------------------------------------------------------------ small things */

#ifdef ESP_PLATFORM
static SemaphoreHandle_t s_lock;
void sgl_lock(void) { if (s_lock) xSemaphoreTake(s_lock, portMAX_DELAY); }
void sgl_unlock(void) { if (s_lock) xSemaphoreGive(s_lock); }
#else
void sgl_lock(void) {}
void sgl_unlock(void) {}
#endif

uint32_t sgl_crc32(uint32_t crc, const void *data, size_t n)
{
#ifdef ESP_PLATFORM
    return esp_rom_crc32_le(crc, data, n);
#else
    static uint32_t table[256];
    if (!table[1]) for (uint32_t i = 0; i < 256; i++) {
        uint32_t c = i;
        for (int k = 0; k < 8; k++) c = c & 1 ? c >> 1 ^ 0xEDB88320u : c >> 1;
        table[i] = c;
    }
    const uint8_t *p = data;
    crc = ~crc;
    while (n--) crc = table[(crc ^ *p++) & 255] ^ crc >> 8;
    return ~crc;
#endif
}

bool sgl_mkdir(const char *path)
{
#ifdef _WIN32
    return mkdir(path) == 0;
#else
    return mkdir(path, 0775) == 0;
#endif
}

static bool grow(void **at, uint32_t *cap, uint32_t want, size_t each, uint32_t step)
{
    if (want <= *cap) return true;
    uint32_t to = *cap + *cap / 2;
    if (to < want + step) to = want + step;
    void *p = heap_caps_malloc((size_t)to * each, BIG);
    if (!p) return false;
    if (*at) memcpy(p, *at, (size_t)*cap * each);
    heap_caps_free(*at);
    *at = p;
    *cap = to;
    return true;
}

static bool is_sub(const char *name)
{
    const size_t n = strlen(name);
    return name[0] != '.' && n > 4 && !strcasecmp(name + n - 4, ".sub");
}

/* ------------------------------------------------------------ one file */

void sgl_read_begin(sgl_reader_t *r)
{
    memset(r, 0, sizeof(*r));
    subghz_file_begin(&r->f);
    r->bad_line = true;             /* until the first line says what it is */
}

static void number_end(sgl_reader_t *r)
{
    if (!r->digits) { if (r->neg) r->f.invalid = true; r->neg = false; return; }
    const int64_t v = r->neg ? -r->num : r->num;
    if (!v || v > INT32_MAX || v < -INT32_MAX || (r->last && (r->last > 0) == (v > 0))) r->f.invalid = true;
    r->f.edges_total++;
    r->span += (uint64_t)r->num;
    r->last = (int32_t)v;
    r->num = 0; r->digits = 0; r->neg = false;
}

static void line_end(sgl_reader_t *r)
{
    if (r->at >= SUBGHZ_FILE_LINE_BYTES - 1) r->f.invalid = true;      /* the reader that sends takes no longer one */
    if (r->raw) number_end(r);
    else if (r->n) {
        r->line[r->n] = 0;
        if (r->over) r->line[40] = 0;
        subghz_file_line(&r->f, r->line, NULL, 0);
        sgk_line(&r->key, r->line);
    }
    r->raw = false; r->over = false; r->n = 0; r->at = 0;
}

void sgl_read_feed(sgl_reader_t *r, const char *data, size_t n)
{
    r->crc = sgl_crc32(r->crc, data, n);
    r->length += (uint32_t)n;
    for (size_t i = 0; i < n; i++) {
        const char c = data[i];
        if (c == '\n') { line_end(r); continue; }
        r->at++;
        if (r->raw) {
            if (c >= '0' && c <= '9') {
                if (r->digits < 12) { r->num = r->num * 10 + (c - '0'); r->digits++; }
                else r->f.invalid = true;
            } else if (c == '-' && !r->digits && !r->neg) r->neg = true;
            else {
                number_end(r);
                if (c != ' ' && c != '\r' && c != '\t') r->f.invalid = true;
            }
        } else if (r->n < (int)sizeof(r->line) - 1) {
            r->line[r->n++] = c;
            if (r->n == 9 && !memcmp(r->line, "RAW_Data:", 9)) r->raw = true;
        } else r->over = true;      /* a BinRAW block: nothing in it is a fact */
    }
}

static uint8_t modulation(const subghz_file_t *f)
{
    if (!strcmp(f->protocol, "LR2021_IQ")) return SGM_IQ;
    if (f->cc_ook || strstr(f->preset, "Ook")) return SGM_OOK;
    if (f->cc_fsk_valid || strstr(f->preset, "FSK")) return SGM_FSK;
    return f->preset[0] ? SGM_OTHER : SGM_NONE;
}

void sgl_read_end(sgl_reader_t *r, bool whole, sgl_file_t *out, char proto[24])
{
    subghz_file_t *f = &r->f;
    if (whole) line_end(r);
    else r->f.invalid = false;      /* cut off in the middle of a line, which says nothing */
    out->freq_hz = f->freq_hz;
    out->mod = modulation(f);
    out->flags = (uint8_t)((out->flags & (SGF_DEAD | SGF_FAV | SGF_SEEN | SGF_NEW)) | SGF_FACTS | (whole ? SGF_CRC : 0));
    if (whole) out->crc = r->crc;
    memcpy(proto, f->protocol, 24);
    const sgk_class_t cls = sgk_class(f->protocol);
    const bool raw = !strcmp(f->protocol, "RAW");
    uint8_t why = SGW_OK;
    out->edges = f->edges_total > 0xffff ? 0xffff : (uint16_t)f->edges_total;
    if (!f->filetype_ok) why = SGW_BROKEN;
    else if (!f->freq_hz) why = SGW_NO_FREQ;
    else if (raw) {
        f->edges = f->edges_total;
        f->span_us = r->span;
        if (!whole) why = SGW_MANY;
        else if (f->edges < 6) why = SGW_FEW;
        else if (!LS_TX_UNLOCKED && f->edges > 4096) why = SGW_MANY;
        else if (f->invalid) why = SGW_BROKEN;
        else if (!LS_TX_UNLOCKED && f->span_us > 10000000u) why = SGW_LONG;
        else if (!subghz_file_is_ook(f) && !subghz_file_is_fsk(f) && !subghz_file_is_cc_fsk(f)) why = SGW_PRESET;
    } else if (!strcmp(f->protocol, "LR2021_IQ")) {
        if (f->iq_rate != 125000 || !f->iq_samples) why = SGW_BROKEN;
    } else {
        out->flags |= SGF_KEY;
        out->edges = r->key.bits;
        r->key.cls = (uint8_t)cls;
        if (cls == SGK_ROLLING) why = SGW_ROLLING;
        else if (cls == SGK_OTHER) why = SGW_NO_TIMING;
        else if (sgk_refusal(&r->key)) why = SGW_BAD_KEY;
        else if (out->mod != SGM_OOK && out->mod != SGM_FSK) why = SGW_PRESET;
    }
    out->why = why;
}

const char *sgl_why(const sgl_file_t *f)
{
    static const char *const WHY[SGW_COUNT] = {
        "", "Rolling code", "Protocol has no pulse timings", "Key does not fit its protocol",
        "More than 4096 edges", "Too few edges", "Longer than 10 s", "File is malformed",
        "Modulation not supported", "No frequency in the file", "Could not be read"};
    return f->why < SGW_COUNT ? WHY[f->why] : "";
}

/* ------------------------------------------------------------ the tree */

void sgl_model_free(sgl_model_t *m)
{
    heap_caps_free(m->file); heap_caps_free(m->folder); heap_caps_free(m->names);
    memset(m, 0, sizeof(*m));
}

static uint32_t name_add(sgl_model_t *m, const char *name)
{
    const uint32_t n = (uint32_t)strlen(name) + 1;
    if (!grow((void **)&m->names, &m->names_cap, m->names_len + n, 1, 4096)) return UINT32_MAX;
    memcpy(m->names + m->names_len, name, n);
    m->names_len += n;
    return m->names_len - n;
}

uint16_t sgl_add_folder(sgl_model_t *m, uint16_t parent, const char *name)
{
    if (m->folders >= SGL_FOLDERS_MAX) { m->full = true; return SGL_NONE; }
    if (!grow((void **)&m->folder, &m->folders_cap, m->folders + 1, sizeof(m->folder[0]), 64)) { m->full = true; return SGL_NONE; }
    const uint32_t at = name_add(m, name);
    if (at == UINT32_MAX) { m->full = true; return SGL_NONE; }
    const uint16_t id = (uint16_t)m->folders++;
    m->folder[id] = (sgl_folder_t){.name = at, .parent = parent, .child = SGL_NONE, .next = SGL_NONE, .first = SGL_NONE};
    if (parent != SGL_NONE) {
        m->folder[id].next = m->folder[parent].child;
        m->folder[parent].child = id;
    }
    return id;
}

uint16_t sgl_add_file(sgl_model_t *m, uint16_t folder, const char *name)
{
    if (m->files >= SGL_FILES_MAX) { m->full = true; return SGL_NONE; }
    if (!grow((void **)&m->file, &m->files_cap, m->files + 1, sizeof(m->file[0]), 256)) { m->full = true; return SGL_NONE; }
    const uint32_t at = name_add(m, name);
    if (at == UINT32_MAX) { m->full = true; return SGL_NONE; }
    const uint16_t id = (uint16_t)m->files++;
    m->file[id] = (sgl_file_t){.name = at, .folder = folder, .next = m->folder[folder].first};
    m->folder[folder].first = id;
    m->folder[folder].files++;
    return id;
}

bool sgl_model_begin(sgl_model_t *m, const char *root, const char *rec)
{
    memset(m, 0, sizeof(*m));
    m->protos = 1;
    snprintf(m->root, sizeof(m->root), "%s", root);
    if (rec && strcmp(rec, root)) snprintf(m->rec, sizeof(m->rec), "%s", rec);
    if (sgl_add_folder(m, SGL_NONE, "") != 0 || sgl_add_folder(m, SGL_NONE, "") != 1) return false;
    if (!m->rec[0]) m->folder[1].flags = SGD_DEAD | SGD_LISTED;
    return true;
}

uint16_t sgl_find_folder(const sgl_model_t *m, uint16_t parent, const char *name)
{
    for (uint16_t i = m->folder[parent].child; i != SGL_NONE; i = m->folder[i].next)
        if (!strcasecmp(m->names + m->folder[i].name, name)) return i;
    return SGL_NONE;
}
uint16_t sgl_find_file(const sgl_model_t *m, uint16_t folder, const char *name)
{
    for (uint16_t i = m->folder[folder].first; i != SGL_NONE; i = m->file[i].next)
        if (!strcasecmp(m->names + m->file[i].name, name)) return i;
    return SGL_NONE;
}

bool sgl_folder_path(const sgl_model_t *m, uint16_t folder, char *out, size_t n)
{
    uint16_t up[24];
    int k = 0;
    while (folder != SGL_NONE && folder > 1 && k < 24) { up[k++] = folder; folder = m->folder[folder].parent; }
    int at = snprintf(out, n, "%s", folder == 1 ? m->rec : m->root);
    while (k && at >= 0 && (size_t)at < n) at += snprintf(out + at, n - (size_t)at, "/%s", m->names + m->folder[up[--k]].name);
    return at >= 0 && (size_t)at < n && !k;
}
bool sgl_file_path(const sgl_model_t *m, uint16_t file, char *out, size_t n)
{
    if (file >= m->files || !sgl_folder_path(m, m->file[file].folder, out, n)) return false;
    const size_t at = strlen(out);
    return (size_t)snprintf(out + at, n - at, "/%s", m->names + m->file[file].name) < n - at;
}

uint8_t sgl_proto(sgl_model_t *m, const char *name)
{
    if (!name[0]) return 0;
    for (int i = 1; i < m->protos; i++) if (!strcmp(m->proto[i], name)) return (uint8_t)i;
    if (m->protos >= SGL_PROTOS) return 0;
    snprintf(m->proto[m->protos], sizeof(m->proto[0]), "%s", name);
    return (uint8_t)m->protos++;
}

void sgl_totals(sgl_model_t *m)
{
    for (uint32_t i = 0; i < m->folders; i++) m->folder[i].total = 0;
    for (uint32_t i = 0; i < m->folders; i++) {
        if (m->folder[i].flags & SGD_DEAD) continue;
        for (uint16_t p = (uint16_t)i, k = 0; p != SGL_NONE && k < 24; p = m->folder[p].parent, k++)
            m->folder[p].total = (uint16_t)(m->folder[p].total + m->folder[i].files);
    }
}

static void file_unlink(sgl_model_t *m, uint16_t id)
{
    uint16_t *at = &m->folder[m->file[id].folder].first;
    while (*at != SGL_NONE && *at != id) at = &m->file[*at].next;
    if (*at == id) { *at = m->file[id].next; m->folder[m->file[id].folder].files--; }
}
static void file_kill(sgl_model_t *m, uint16_t id)
{
    if (m->file[id].flags & SGF_DEAD) return;
    file_unlink(m, id);
    m->file[id].flags |= SGF_DEAD;
    m->dead++;
}
static void folder_unlink(sgl_model_t *m, uint16_t id)
{
    if (m->folder[id].parent == SGL_NONE) return;
    uint16_t *at = &m->folder[m->folder[id].parent].child;
    while (*at != SGL_NONE && *at != id) at = &m->folder[*at].next;
    if (*at == id) *at = m->folder[id].next;
}
static bool inside(const sgl_model_t *m, uint16_t f, uint16_t top)
{
    for (int k = 0; f != SGL_NONE && k < 24; f = m->folder[f].parent, k++) if (f == top) return true;
    return false;
}
static void folder_kill(sgl_model_t *m, uint16_t id)
{
    for (uint32_t i = 0; i < m->folders; i++) {
        if ((m->folder[i].flags & SGD_DEAD) || !inside(m, (uint16_t)i, id)) continue;
        while (m->folder[i].first != SGL_NONE) file_kill(m, m->folder[i].first);
    }
    folder_unlink(m, id);
    for (uint32_t i = 0; i < m->folders; i++)
        if (inside(m, (uint16_t)i, id)) m->folder[i].flags |= SGD_DEAD | SGD_LISTED;
}

/* ------------------------------------------------------------ reading the card */

typedef struct { uint32_t name, size, mtime; bool dir; } entry_t;
typedef struct { entry_t *e; uint32_t n, cap; char *names; uint32_t len, names_cap, others; bool full; } listing_t;

static void entry_add(listing_t *l, const char *name, bool dir, uint32_t size, uint32_t mtime)
{
    const uint32_t n = (uint32_t)strlen(name) + 1;
    if (name[0] == '.' || (!dir && !is_sub(name)) || n > SGL_NAME) { l->others += !dir; return; }
    if (!grow((void **)&l->e, &l->cap, l->n + 1, sizeof(l->e[0]), 64) ||
        !grow((void **)&l->names, &l->names_cap, l->len + n, 1, 2048)) { l->full = true; return; }
    memcpy(l->names + l->len, name, n);
    l->e[l->n++] = (entry_t){.name = l->len, .size = size, .mtime = mtime, .dir = dir};
    l->len += n;
}

#ifdef ESP_PLATFORM
/* As scr_subghz.c's SAVED: f_readdir brings size and date with each name,
   where a stat a file would search the folder again each time. */
static uint32_t fat_time(WORD d, WORD t)
{
    struct tm tm = {.tm_mday = d & 31, .tm_mon = ((d >> 5) & 15) - 1, .tm_year = (d >> 9) + 80,
                    .tm_sec = (t & 31) * 2, .tm_min = (t >> 5) & 63, .tm_hour = t >> 11, .tm_isdst = -1};
    const time_t at = mktime(&tm);
    return at > 0 ? (uint32_t)at : 0;
}
static int list_fat(const char *dir, listing_t *l)
{
    char base[SGL_PATH];
    if (!ls_sdcard_ff_path(dir, base, sizeof(base))) return -1;
    FF_DIR d;
    FILINFO *fi = heap_caps_malloc(sizeof(*fi), BIG);
    if (!fi) return 0;
    bool ok = f_opendir(&d, base) == FR_OK;
    if (ok) {
        FRESULT r;
        while ((r = f_readdir(&d, fi)) == FR_OK && fi->fname[0])
            entry_add(l, fi->fname, fi->fattrib & AM_DIR, (uint32_t)fi->fsize, fat_time(fi->fdate, fi->ftime));
        ok = r == FR_OK;
        f_closedir(&d);
    }
    heap_caps_free(fi);
    return ok;
}
#endif

static bool list_dir(const char *dir, listing_t *l)
{
#ifdef ESP_PLATFORM
    const int fat = list_fat(dir, l);
    if (fat >= 0) return fat;
#endif
    DIR *d = opendir(dir);
    if (!d) return false;
    char path[SGL_PATH + SGL_NAME];
    for (struct dirent *e; (e = readdir(d)) != NULL;) {
        struct stat st;
        if (e->d_name[0] == '.' || (size_t)snprintf(path, sizeof(path), "%s/%s", dir, e->d_name) >= sizeof(path) || stat(path, &st) != 0) continue;
        entry_add(l, e->d_name, S_ISDIR(st.st_mode), (uint32_t)st.st_size, (uint32_t)st.st_mtime);
    }
    closedir(d);
    return true;
}

static const sgl_model_t *s_cmp;
static int by_name(const void *a, const void *b)
{
    return strcmp(s_cmp->names + s_cmp->file[*(const uint16_t *)a].name, s_cmp->names + s_cmp->file[*(const uint16_t *)b].name);
}

static bool merge(sgl_model_t *m, uint16_t d, const listing_t *l)
{
    bool changed = false;
    const uint32_t had = m->folder[d].files;
    uint16_t *known = had ? heap_caps_malloc(had * sizeof(uint16_t), BIG) : NULL;
    if (had && !known) return false;
    uint32_t k = 0;
    for (uint16_t i = m->folder[d].first; i != SGL_NONE; i = m->file[i].next) { m->file[i].flags &= (uint8_t)~SGF_SEEN; if (k < had) known[k++] = i; }
    for (uint16_t i = m->folder[d].child; i != SGL_NONE; i = m->folder[i].next) m->folder[i].flags &= (uint8_t)~SGD_SEEN;
    s_cmp = m;
    if (k > 1) qsort(known, k, sizeof(known[0]), by_name);
    char path[SGL_PATH];
    const bool deep = !sgl_folder_path(m, d, path, sizeof(path));
    const size_t dl = deep ? SGL_PATH : strlen(path);
    for (uint32_t j = 0; j < l->n; j++) {
        const entry_t *e = &l->e[j];
        const char *name = l->names + e->name;
        if (dl + 1 + strlen(name) + (e->dir ? 12 : 1) > SGL_PATH) { m->deep++; continue; }
        if (e->dir) {
            uint16_t c = sgl_find_folder(m, d, name);
            if (c == SGL_NONE) { c = sgl_add_folder(m, d, name); changed = true; }
            if (c != SGL_NONE) m->folder[c].flags |= SGD_SEEN;
            continue;
        }
        uint32_t lo = 0, hi = k;
        int c = 1;
        while (lo < hi) {
            const uint32_t mid = (lo + hi) / 2;
            c = strcmp(name, m->names + m->file[known[mid]].name);
            if (!c) { lo = mid; break; }
            if (c > 0) lo = mid + 1; else hi = mid;
        }
        uint16_t id;
        if (!c) {
            id = known[lo];
            sgl_file_t *f = &m->file[id];
            if (f->size != e->size || (f->mtime != e->mtime && !(f->flags & SGF_NEW)) || ((f->flags & SGF_FACTS) && f->why == SGW_UNREAD)) {
                f->flags &= (uint8_t)~(SGF_FACTS | SGF_CRC | SGF_KEY);
                changed = true;
            }
        } else {
            id = sgl_add_file(m, d, name);
            if (id == SGL_NONE) break;
            changed = true;
        }
        sgl_file_t *f = &m->file[id];
        f->size = e->size;
        f->mtime = e->mtime;
        f->flags = (uint8_t)((f->flags | SGF_SEEN) & ~SGF_NEW);
    }
    if (!l->full && !m->full) {
        for (uint32_t i = 0; i < k; i++) if (!(m->file[known[i]].flags & SGF_SEEN)) { file_kill(m, known[i]); changed = true; }
        for (uint16_t i = m->folder[d].child; i != SGL_NONE;) {
            const uint16_t next = m->folder[i].next;
            if (!(m->folder[i].flags & SGD_SEEN)) { folder_kill(m, i); changed = true; }
            i = next;
        }
    }
    heap_caps_free(known);
    return changed;
}

static bool s_changed;              /* by the last listing */
bool sgl_list_folder(sgl_model_t *m, uint16_t folder, bool lock)
{
    char path[SGL_PATH];
    listing_t l = {0};
    if (lock) sgl_lock();
    const bool fits = sgl_folder_path(m, folder, path, sizeof(path));
    if (lock) sgl_unlock();
    const bool ok = fits && list_dir(path, &l);
    if (lock) sgl_lock();
    s_changed = false;
    m->others += l.others;
    if (ok && !(m->folder[folder].flags & SGD_DEAD)) s_changed = merge(m, folder, &l);
    else if (!ok && folder <= 1) {          /* no card, or no folder yet: nothing in it */
        listing_t none = {0};
        s_changed = merge(m, folder, &none);
    }
    m->folder[folder].flags |= SGD_LISTED;
    if (s_changed) sgl_totals(m);
    if (lock) sgl_unlock();
    heap_caps_free(l.e); heap_caps_free(l.names);
    return ok;
}

uint16_t sgl_next_unlisted(const sgl_model_t *m, uint16_t first)
{
    if (first < m->folders && !(m->folder[first].flags & (SGD_LISTED | SGD_DEAD))) return first;
    for (uint32_t i = 0; i < m->folders; i++) if (!(m->folder[i].flags & (SGD_LISTED | SGD_DEAD))) return (uint16_t)i;
    return SGL_NONE;
}

static char *s_chunk;
static sgl_reader_t *s_reader;
static bool buffers(void)
{
    if (!s_chunk) s_chunk = heap_caps_malloc(CHUNK, BIG);
    if (!s_reader) s_reader = heap_caps_malloc(sizeof(*s_reader), BIG);
    return s_chunk && s_reader;
}

bool sgl_read_file(sgl_model_t *m, uint16_t id, const char *path, bool lock)
{
    if (!buffers()) return false;
    const uint32_t size = m->file[id].size;
    const int fd = open(path, O_RDONLY | O_BINARY);
    sgl_file_t got = {0};
    char proto[24] = "";
    bool ok = fd >= 0;
    if (ok) {
        const bool whole = size <= SGL_WHOLE_BYTES;
        sgl_read_begin(s_reader);
        for (;;) {
            const int n = (int)read(fd, s_chunk, whole ? CHUNK : 1024);
            if (n < 0) { ok = false; break; }
            if (!n) break;
            sgl_read_feed(s_reader, s_chunk, (size_t)n);
            if (!whole) break;
        }
        close(fd);
        if (ok) sgl_read_end(s_reader, whole || s_reader->length == size, &got, proto);
    }
    if (lock) sgl_lock();
    sgl_file_t *f = &m->file[id];
    if (ok) {
        f->freq_hz = got.freq_hz; f->mod = got.mod; f->why = got.why; f->edges = got.edges;
        if (got.flags & SGF_CRC) f->crc = got.crc;
        f->proto = sgl_proto(m, proto);
        f->flags |= got.flags;
    } else {
        f->why = SGW_UNREAD;
        f->flags |= SGF_FACTS;
    }
    if (lock) sgl_unlock();
    return ok;
}

/* ------------------------------------------------------------ the library */

static EXT_RAM_BSS_ATTR sgl_model_t L;
static sgl_phase_t phase;
static uint32_t epoch;
static bool batch;
static uint32_t gen, cursor, unsaved, read_n, pass_opened, last_ms, last_opened;
static int64_t pass_cost;
static uint16_t look;
static bool notes_dirty, notes_read, recheck;
static EXT_RAM_BSS_ATTR char recent[SGL_RECENT][SGL_PATH];
static int recents;
static uint16_t *same;              /* files by their bytes: 65536 places */
static uint32_t edits;              /* changes the screen made, which may come between two writes */
static void same_reset(void) { heap_caps_free(same); same = NULL; }

sgl_model_t *sgl_model(void) { return &L; }
uint32_t sgl_gen(void) { return gen; }
uint32_t sgl_epoch(void) { return epoch; }

void sgl_close(void)
{
    sgl_model_free(&L);
    sgl_same_reset();
    heap_caps_free(s_chunk); heap_caps_free(s_reader);
    s_chunk = NULL; s_reader = NULL;
    phase = SGL_OFF;
    recents = 0;
    gen++; epoch++;
}

void sgl_open(const char *root, const char *rec)
{
#ifdef ESP_PLATFORM
    if (!s_lock) s_lock = xSemaphoreCreateMutex();
#endif
    if (phase != SGL_OFF && !strcmp(L.root, root) && !strcmp(L.rec, rec && strcmp(rec, root) ? rec : "")) return;
    sgl_close();
    if (!sgl_model_begin(&L, root, rec)) { sgl_close(); return; }
    phase = SGL_LOADING;
    look = 0; cursor = 0; unsaved = 0; read_n = 0; notes_read = false; recheck = false;
    pass_cost = 0; pass_opened = 0;
}

void sgl_status(sgl_status_t *out)
{
    memset(out, 0, sizeof(*out));
    out->phase = phase;
    out->ms = last_ms; out->opened = last_opened;
    out->full = L.full; out->deep = L.deep;
    for (uint32_t i = 2; i < L.folders; i++)
        if (!(L.folder[i].flags & SGD_DEAD)) { out->folders++; out->folders_done += !!(L.folder[i].flags & SGD_LISTED); }
    out->files = L.files - L.dead;
    out->files_done = read_n > out->files ? out->files : read_n;
}

static void known_count(void)
{
    read_n = 0;
    for (uint32_t i = 0; i < L.files; i++) read_n += (L.file[i].flags & (SGF_FACTS | SGF_DEAD)) == SGF_FACTS;
}

/* ---- the index file: the arrays as they are, with a CRC over them */
typedef struct {
    char magic[8];
    uint32_t files, folders, names, protos, dead, each;
    char rec[SGL_PATH];
} index_head_t;
#define INDEX_MAGIC "SGLIB01"

static void lib_path(char *out, const char *name) { snprintf(out, SGL_PATH + 16, "%s/" INDEX_DIR "%s%s", L.root, name[0] ? "/" : "", name); }

static bool block(int fd, void *at, size_t n, uint32_t *crc)
{
    for (size_t done = 0; done < n;) {
        const size_t part = n - done > 32768 ? 32768 : n - done;
        if ((int)read(fd, (char *)at + done, part) != (int)part) return false;
        done += part;
    }
    *crc = sgl_crc32(*crc, at, n);
    return true;
}
/* An array out, a piece at a time: the screen may move a file meanwhile, and
   then the array stands somewhere else. */
static bool block_out(int fd, void *const *at, size_t n, uint32_t *crc)
{
    for (size_t done = 0; done < n;) {
        const size_t part = n - done > CHUNK ? CHUNK : n - done;
        sgl_lock();
        memcpy(s_chunk, (const char *)*at + done, part);
        sgl_unlock();
        *crc = sgl_crc32(*crc, s_chunk, part);
        if ((int)write(fd, s_chunk, part) != (int)part) return false;
        done += part;
    }
    return true;
}

static bool index_read(const char *name)
{
    char path[SGL_PATH + 16];
    lib_path(path, name);
    const int fd = open(path, O_RDONLY | O_BINARY);
    if (fd < 0) return false;
    index_head_t h;
    uint32_t crc = 0, want = 0;
    static EXT_RAM_BSS_ATTR sgl_model_t m;      /* one task runs this */
    memset(&m, 0, sizeof(m));
    bool ok = block(fd, &h, sizeof(h), &crc) && !memcmp(h.magic, INDEX_MAGIC, 8) &&
        h.each == (sizeof(sgl_file_t) << 16 | sizeof(sgl_folder_t)) && h.files <= SGL_FILES_MAX &&
        h.folders >= 2 && h.folders <= SGL_FOLDERS_MAX && h.names < 8u << 20 && h.protos >= 1 && h.protos <= SGL_PROTOS &&
        !strncmp(h.rec, L.rec, sizeof(h.rec));
    if (ok) {
        uint32_t c = 0;
        ok = grow((void **)&m.file, &m.files_cap, h.files, sizeof(m.file[0]), 256) &&
            grow((void **)&m.folder, &m.folders_cap, h.folders, sizeof(m.folder[0]), 64) &&
            grow((void **)&m.names, &m.names_cap, h.names, 1, 4096) &&
            block(fd, m.proto, h.protos * sizeof(m.proto[0]), &crc) &&
            block(fd, m.folder, h.folders * sizeof(m.folder[0]), &crc) &&
            block(fd, m.file, h.files * sizeof(m.file[0]), &crc) &&
            block(fd, m.names, h.names, &crc) && block(fd, &want, 4, &c) && want == crc;
    }
    close(fd);
    /* A CRC says it is what was written; the links still have to hold. */
    if (ok && (!h.names || m.names[h.names - 1])) ok = false;
    for (uint32_t i = 0; ok && i < h.folders; i++) {
        const sgl_folder_t *f = &m.folder[i];
        ok = f->name < h.names && (f->parent == SGL_NONE || f->parent < h.folders) && (f->child == SGL_NONE || f->child < h.folders) &&
            (f->next == SGL_NONE || f->next < h.folders) && (f->first == SGL_NONE || f->first < h.files);
    }
    for (uint32_t i = 0; ok && i < h.files; i++) {
        const sgl_file_t *f = &m.file[i];
        ok = f->name < h.names && f->folder < h.folders && (f->next == SGL_NONE || f->next < h.files) && f->proto < h.protos;
    }
    if (!ok) { sgl_model_free(&m); return false; }
    m.files = h.files; m.folders = h.folders; m.names_len = h.names; m.protos = (int)h.protos; m.dead = h.dead;
    memcpy(m.root, L.root, sizeof(m.root)); memcpy(m.rec, L.rec, sizeof(m.rec));
    for (uint32_t i = 0; i < m.folders; i++) if (!(m.folder[i].flags & SGD_DEAD)) m.folder[i].flags &= (uint8_t)~SGD_LISTED;
    for (uint32_t i = 0; i < m.files; i++) m.file[i].flags &= (uint8_t)~SGF_FAV;
    sgl_lock();
    sgl_model_free(&L);
    L = m;
    gen++; epoch++;
    sgl_unlock();
    return true;
}

/* Take out what is gone, so the numbers stay small. Every id changes. */
static void compact(void)
{
    static EXT_RAM_BSS_ATTR sgl_model_t m;      /* one task runs this */
    if (!sgl_model_begin(&m, L.root, L.rec)) { sgl_model_free(&m); return; }
    memcpy(m.proto, L.proto, sizeof(m.proto));
    m.protos = L.protos;
    uint16_t *to = heap_caps_malloc(L.folders * sizeof(uint16_t), BIG);
    bool ok = to != NULL;
    if (ok) {
        memset(to, 0xff, L.folders * sizeof(uint16_t));
        to[0] = 0; to[1] = 1;
        for (int pass = 0, more = 1; more && pass < 24; pass++) {       /* parents first */
            more = 0;
            for (uint32_t i = 2; ok && i < L.folders; i++) {
                if ((L.folder[i].flags & SGD_DEAD) || to[i] != SGL_NONE) continue;
                if (to[L.folder[i].parent] == SGL_NONE) { more = 1; continue; }
                to[i] = sgl_add_folder(&m, to[L.folder[i].parent], L.names + L.folder[i].name);
                ok = to[i] != SGL_NONE;
                if (ok) m.folder[to[i]].flags = L.folder[i].flags;
            }
        }
    }
    for (uint32_t i = 0; ok && i < L.files; i++) {
        const sgl_file_t *f = &L.file[i];
        if (f->flags & SGF_DEAD) continue;
        if (to[f->folder] == SGL_NONE) continue;
        const uint16_t id = sgl_add_file(&m, to[f->folder], L.names + f->name);
        if (id == SGL_NONE) { ok = false; break; }
        sgl_file_t *n = &m.file[id];
        const uint32_t name = n->name;
        const uint16_t folder = n->folder, next = n->next;
        *n = *f;
        n->name = name; n->folder = folder; n->next = next;
    }
    if (ok) {
        m.folder[0].flags = L.folder[0].flags; m.folder[1].flags = L.folder[1].flags;
        sgl_totals(&m);
        look = look < L.folders && to[look] != SGL_NONE ? to[look] : 0;
        sgl_model_free(&L);
        L = m;
        same_reset();
        gen++; epoch++;
    } else sgl_model_free(&m);
    heap_caps_free(to);
}

static bool index_write(void)
{
    char path[SGL_PATH + 16], to[SGL_PATH + 16];
    struct stat st;
    if (stat(L.root, &st) != 0 || !buffers()) return false;
    lib_path(path, "");
    (void)sgl_mkdir(path);
    lib_path(path, "index.new"); lib_path(to, "index");
    const int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_BINARY, 0664);
    if (fd < 0) return false;
    const uint32_t before = edits;
    index_head_t h = {.magic = INDEX_MAGIC, .files = L.files, .folders = L.folders, .names = L.names_len,
                      .protos = (uint32_t)L.protos, .dead = L.dead, .each = sizeof(sgl_file_t) << 16 | sizeof(sgl_folder_t)};
    memcpy(h.rec, L.rec, sizeof(h.rec));
    uint32_t crc = 0, c = 0, sum = 0;
    void *head = &h, *proto = L.proto, *tail = &sum;
    bool ok = block_out(fd, &head, sizeof(h), &crc) && block_out(fd, &proto, h.protos * sizeof(L.proto[0]), &crc) &&
        block_out(fd, (void *const *)&L.folder, h.folders * sizeof(L.folder[0]), &crc) &&
        block_out(fd, (void *const *)&L.file, h.files * sizeof(L.file[0]), &crc) &&
        block_out(fd, (void *const *)&L.names, h.names, &crc);
    sum = crc;
    ok = ok && block_out(fd, &tail, 4, &c);
    ok = close(fd) == 0 && ok && before == edits;       /* changed half way: the next pass writes it */
    if (!ok) { (void)unlink(path); return false; }
    (void)unlink(to);
    return rename(path, to) == 0;
}

/* ---- favourites and what was sent: paths, a line each */
static void notes_load(void)
{
    char path[SGL_PATH + 16], line[SGL_PATH + 4];
    lib_path(path, "marks");
    FILE *in = fopen(path, "r");
    if (!in) {      /* the power went between the two steps of a save */
        lib_path(path, "marks.new");
        in = fopen(path, "r");
        if (!in) return;
    }
    while (fgets(line, sizeof(line), in)) {
        line[strcspn(line, "\r\n")] = 0;
        if (line[0] == 'R') {       /* after what was sent while the library was being read */
            int i = 0;
            sgl_lock();
            while (i < recents && strcmp(recent[i], line + 2)) i++;
            if (i == recents && recents < SGL_RECENT) snprintf(recent[recents++], SGL_PATH, "%s", line + 2);
            sgl_unlock();
        }
        else if (line[0] == 'F') {
            sgl_lock();
            const uint16_t id = sgl_file_at(line + 2);
            if (id != SGL_NONE) L.file[id].flags |= SGF_FAV;
            sgl_unlock();
        }
    }
    fclose(in);
}
static void notes_save(void)
{
    char path[SGL_PATH + 16], to[SGL_PATH + 16], file[SGL_PATH];
    lib_path(path, "");
    (void)sgl_mkdir(path);
    lib_path(path, "marks.new"); lib_path(to, "marks");
    FILE *out = fopen(path, "w");
    if (!out) return;
    for (int i = 0; i < recents; i++) fprintf(out, "R %s\n", recent[i]);
    for (uint32_t i = 0; i < L.files; i++) {
        if ((L.file[i].flags & (SGF_FAV | SGF_DEAD)) != SGF_FAV) continue;
        sgl_lock();
        const bool ok = sgl_file_path(&L, (uint16_t)i, file, sizeof(file));
        sgl_unlock();
        if (ok) fprintf(out, "F %s\n", file);
    }
    if (fclose(out) != 0) { (void)unlink(path); return; }
    (void)unlink(to);
    (void)rename(path, to);
}

static uint16_t next_unread(void)
{
    if (look < L.folders)
        for (uint16_t i = L.folder[look].first; i != SGL_NONE; i = L.file[i].next) if (!(L.file[i].flags & SGF_FACTS)) return i;
    for (; cursor < L.files; cursor++) if (!(L.file[cursor].flags & (SGF_FACTS | SGF_DEAD))) return (uint16_t)cursor;
    for (cursor = 0; cursor < L.files; cursor++) if (!(L.file[cursor].flags & (SGF_FACTS | SGF_DEAD))) return (uint16_t)cursor;
    return SGL_NONE;
}

static bool step(void)
{
    char path[SGL_PATH];
    switch (phase) {
    case SGL_OFF: return false;
    case SGL_LOADING:
        if (!index_read("index")) (void)index_read("index.new");
        known_count();
        phase = SGL_LISTING;
        return true;
    case SGL_LISTING: {
        const uint16_t d = sgl_next_unlisted(&L, look);
        if (d != SGL_NONE) {
            sgl_list_folder(&L, d, true);
            if (s_changed) { unsaved++; gen++; known_count(); sgl_same_reset(); }
            return true;
        }
        if (!notes_read) { notes_load(); notes_read = true; gen++; }
        phase = SGL_READING;
        return true;
    }
    case SGL_READING: {
        if (sgl_next_unlisted(&L, look) != SGL_NONE) { phase = SGL_LISTING; return true; }
        sgl_lock();
        const uint16_t id = next_unread();
        const bool ok = id != SGL_NONE && sgl_file_path(&L, id, path, sizeof(path));
        sgl_unlock();
        if (id != SGL_NONE) {
            if (ok) sgl_read_file(&L, id, path, true);
            else L.file[id].flags |= SGF_FACTS;
            read_n++; unsaved++; pass_opened++;
            /* Once round a page a second is enough for somebody looking on. */
            if (L.file[id].folder == look || !(read_n % 200)) gen++;
            if (unsaved >= 2000) { unsaved = 0; (void)index_write(); }
            return true;
        }
        phase = SGL_SAVING;
        return true;
    }
    case SGL_SAVING:
        sgl_lock();
        if (L.dead > 64 && L.dead > L.files / 4) compact();
        sgl_unlock();
        if (unsaved) { unsaved = 0; (void)index_write(); }
        phase = SGL_READY;
        gen++;
        return true;
    case SGL_READY:
        if (recheck) {
            recheck = false;
            sgl_lock();
            for (uint32_t i = 0; i < L.folders; i++) if (!(L.folder[i].flags & SGD_DEAD)) L.folder[i].flags &= (uint8_t)~SGD_LISTED;
            sgl_unlock();
        }
        if (sgl_next_unlisted(&L, look) != SGL_NONE) { phase = SGL_LISTING; return true; }
        if (notes_dirty) { notes_dirty = false; notes_save(); return true; }
        return false;
    }
    return false;
}

bool sgl_step(void)
{
    const int64_t at = esp_timer_get_time();
    const sgl_phase_t was = phase;
    const bool more = step();
    if (was == SGL_LOADING) { pass_cost = 0; pass_opened = 0; }
    pass_cost += esp_timer_get_time() - at;
    if (phase == SGL_READY && was == SGL_SAVING) { last_ms = (uint32_t)(pass_cost / 1000); last_opened = pass_opened; pass_cost = 0; pass_opened = 0; }
    return more;
}

/* ------------------------------------------------------------ told by the screen */

void sgl_look(uint16_t folder)
{
    sgl_lock();
    if (folder < L.folders && !(L.folder[folder].flags & SGD_DEAD)) {
        look = folder;
        L.folder[folder].flags &= (uint8_t)~SGD_LISTED;
        if (!folder && L.rec[0]) L.folder[1].flags &= (uint8_t)~SGD_LISTED;
    }
    sgl_unlock();
}
void sgl_check_all(void) { recheck = true; }

uint16_t sgl_folder_at(const char *path)
{
    if (!L.folders) return SGL_NONE;
    const size_t rl = strlen(L.root), cl = strlen(L.rec);
    if (cl && !strcmp(path, L.rec)) return 1;
    if (strncmp(path, L.root, rl) || (path[rl] && path[rl] != '/')) return SGL_NONE;
    uint16_t at = 0;
    const char *p = path + rl;
    while (*p == '/' && p[1] && at != SGL_NONE) {
        char name[SGL_NAME];
        const size_t n = strcspn(++p, "/");
        if (n >= sizeof(name)) return SGL_NONE;
        memcpy(name, p, n);
        name[n] = 0;
        at = sgl_find_folder(&L, at, name);
        p += n;
    }
    return at;
}
uint16_t sgl_file_at(const char *path)
{
    char dir[SGL_PATH];
    const char *slash = strrchr(path, '/');
    if (!slash || (size_t)snprintf(dir, sizeof(dir), "%.*s", (int)(slash - path), path) >= sizeof(dir)) return SGL_NONE;
    const uint16_t d = sgl_folder_at(dir);
    return d == SGL_NONE ? SGL_NONE : sgl_find_file(&L, d, slash + 1);
}
void sgl_look_path(const char *path)
{
    char dir[SGL_PATH];
    const char *slash = strrchr(path, '/');
    if (!slash) return;
    snprintf(dir, sizeof(dir), "%.*s", (int)(slash - path), path);
    sgl_lock();
    const uint16_t d = sgl_folder_at(dir);
    if (d != SGL_NONE) L.folder[d].flags &= (uint8_t)~SGD_LISTED;
    sgl_unlock();
}

static void repath(const char *from, const char *to)
{
    const size_t n = strlen(from);
    for (int i = 0; i < recents; i++) {
        if (strncmp(recent[i], from, n) || (recent[i][n] && recent[i][n] != '/')) continue;
        char now[SGL_PATH * 2];
        snprintf(now, sizeof(now), "%s%s", to, recent[i] + n);
        if (strlen(now) < SGL_PATH) strcpy(recent[i], now);
    }
    notes_dirty = true;
}

void sgl_moved(const char *from, const char *to)
{
    char dir[SGL_PATH];
    const char *slash = strrchr(to, '/');
    if (!slash) return;
    snprintf(dir, sizeof(dir), "%.*s", (int)(slash - to), to);
    sgl_lock();
    const uint16_t into = sgl_folder_at(dir), file = sgl_file_at(from), folder = file == SGL_NONE ? sgl_folder_at(from) : SGL_NONE;
    if (into != SGL_NONE && file != SGL_NONE) {
        const uint32_t name = name_add(&L, slash + 1);
        if (name != UINT32_MAX) {
            file_unlink(&L, file);
            sgl_file_t *f = &L.file[file];
            f->name = name; f->folder = into; f->next = L.folder[into].first;
            L.folder[into].first = file;
            L.folder[into].files++;
        }
    } else if (into != SGL_NONE && folder != SGL_NONE && folder > 1 && !inside(&L, into, folder)) {
        const uint32_t name = name_add(&L, slash + 1);
        if (name != UINT32_MAX) {
            folder_unlink(&L, folder);
            L.folder[folder].name = name; L.folder[folder].parent = into;
            L.folder[folder].next = L.folder[into].child;
            L.folder[into].child = folder;
        }
    } else if (file != SGL_NONE) file_kill(&L, file);
    if (into != SGL_NONE) L.folder[into].flags &= (uint8_t)~SGD_LISTED;
    repath(from, to);
    if (L.folders && !batch) sgl_totals(&L);
    edits++; unsaved++; gen++;
    sgl_unlock();
}

void sgl_batch(bool on)
{
    sgl_lock();
    batch = on;
    if (!on && L.folders) { sgl_totals(&L); gen++; }
    sgl_unlock();
}

void sgl_gone(const char *path)
{
    sgl_lock();
    const uint16_t file = sgl_file_at(path), folder = file == SGL_NONE ? sgl_folder_at(path) : SGL_NONE;
    if (file != SGL_NONE) file_kill(&L, file);
    else if (folder != SGL_NONE && folder > 1) folder_kill(&L, folder);
    if (L.folders && !batch) sgl_totals(&L);
    same_reset();
    edits++; unsaved++; gen++; notes_dirty = true;
    sgl_unlock();
}

void sgl_favourite(uint16_t file, bool on)
{
    sgl_lock();
    if (file < L.files) {
        L.file[file].flags = (uint8_t)(on ? L.file[file].flags | SGF_FAV : L.file[file].flags & ~SGF_FAV);
        notes_dirty = true;
        gen++;
    }
    sgl_unlock();
}

void sgl_sent(const char *path)
{
    if (strlen(path) >= SGL_PATH) return;
    sgl_lock();
    int i = 0;
    while (i < recents && strcmp(recent[i], path)) i++;
    if (i == recents) { if (recents < SGL_RECENT) recents++; else i--; }
    char keep[SGL_PATH];
    snprintf(keep, sizeof(keep), "%s", path);
    memmove(recent[1], recent[0], (size_t)i * sizeof(recent[0]));
    strcpy(recent[0], keep);
    notes_dirty = true;
    gen++;
    sgl_unlock();
}
int sgl_recent(uint16_t *file, int cap)
{
    int n = 0;
    for (int i = 0; i < recents && n < cap; i++) {
        const uint16_t id = sgl_file_at(recent[i]);
        if (id != SGL_NONE) file[n++] = id;
    }
    return n;
}

/* ------------------------------------------------------------ by content */

static uint32_t slot_of(uint32_t size, uint32_t crc) { return (crc ^ size * 2654435761u) & 0xffff; }
static void same_add(uint16_t id)
{
    uint32_t at = slot_of(L.file[id].size, L.file[id].crc);
    while (same[at] != SGL_NONE) at = (at + 1) & 0xffff;
    same[at] = id;
}
void sgl_same_reset(void) { sgl_lock(); same_reset(); sgl_unlock(); }
static uint16_t same_bytes(uint32_t size, uint32_t crc)
{
    if (!same) {
        same = heap_caps_malloc(65536 * sizeof(uint16_t), BIG);
        if (!same) return SGL_NONE;
        memset(same, 0xff, 65536 * sizeof(uint16_t));
        for (uint32_t i = 0; i < L.files; i++) if ((L.file[i].flags & (SGF_CRC | SGF_DEAD)) == SGF_CRC) same_add((uint16_t)i);
    }
    for (uint32_t at = slot_of(size, crc); same[at] != SGL_NONE; at = (at + 1) & 0xffff) {
        const sgl_file_t *f = &L.file[same[at]];
        if (f->size == size && f->crc == crc && !(f->flags & SGF_DEAD)) return same[at];
    }
    return SGL_NONE;
}
uint16_t sgl_same_bytes(uint32_t size, uint32_t crc)
{
    sgl_lock();
    const uint16_t id = same_bytes(size, crc);
    sgl_unlock();
    return id;
}

uint16_t sgl_make_folder(uint16_t parent, const char *name, char *path, size_t n)
{
    sgl_lock();
    uint16_t id = sgl_find_folder(&L, parent, name);
    if (id == SGL_NONE) {
        id = sgl_add_folder(&L, parent, name);
        if (id != SGL_NONE) { L.folder[id].flags |= SGD_LISTED; unsaved++; gen++; }
    }
    if (id != SGL_NONE && !sgl_folder_path(&L, id, path, n)) id = SGL_NONE;
    sgl_unlock();
    return id;
}
void sgl_save(void) { if (phase == SGL_READY) phase = SGL_SAVING; }
void sgl_save_now(void) { unsaved = 0; (void)index_write(); gen++; }

uint16_t sgl_arrived(uint16_t folder, const char *name, const sgl_file_t *facts, const char *proto)
{
    sgl_lock();
    uint16_t id = sgl_find_file(&L, folder, name);
    if (id == SGL_NONE) id = sgl_add_file(&L, folder, name);
    if (id != SGL_NONE) {
        sgl_file_t *f = &L.file[id];
        f->size = facts->size; f->mtime = facts->mtime; f->freq_hz = facts->freq_hz; f->crc = facts->crc;
        f->edges = facts->edges; f->mod = facts->mod; f->why = facts->why;
        f->flags = (uint8_t)((f->flags & SGF_FAV) | (facts->flags & (SGF_FACTS | SGF_CRC | SGF_KEY)) | SGF_NEW);
        f->proto = sgl_proto(&L, proto);
        for (uint16_t p = folder, k = 0; p != SGL_NONE && k < 24; p = L.folder[p].parent, k++) L.folder[p].total++;
        if (same && (f->flags & SGF_CRC)) same_add(id);
        if (f->flags & SGF_FACTS) read_n++;
        unsaved++;
    }
    sgl_unlock();
    return id;
}

/* ------------------------------------------------------------ a page of it */

int sgl_band(uint32_t hz)
{
    return hz >= 300000000u && hz <= 348000000u ? SGB_315 : hz >= 387000000u && hz <= 464000000u ? SGB_433 :
        hz >= 779000000u && hz <= 928000000u ? SGB_868 : SGB_OTHER;
}
bool sgl_can_send(const sgl_file_t *f, const sgl_range_t *r, int n)
{
    if (!(f->flags & SGF_FACTS) || f->why != SGW_OK) return false;
    for (int i = 0; i < n; i++)
        if (f->freq_hz >= r[i].lo && f->freq_hz <= r[i].hi && (f->mod == SGM_FSK ? r[i].fsk : f->mod == SGM_IQ ? r[i].fsk : r[i].ook)) return true;
    return false;
}

static bool has_word(const char *text, const char *word, size_t n)
{
    for (; *text; text++) if (!strncasecmp(text, word, n)) return true;
    return false;
}
/* Every word of the search in the name, a folder's name or the frequency. */
static bool found(const sgl_file_t *f, const char *text)
{
    for (const char *p = text; *p;) {
        while (*p == ' ') p++;
        const size_t n = strcspn(p, " ");
        if (!n) break;
        bool hit = has_word(L.names + f->name, p, n);
        for (uint16_t d = f->folder, k = 0; !hit && d != SGL_NONE && d > 1 && k < 24; d = L.folder[d].parent, k++)
            hit = has_word(L.names + L.folder[d].name, p, n);
        if (!hit && strspn(p, "0123456789.") >= n && f->freq_hz) {
            char mhz[16];
            snprintf(mhz, sizeof(mhz), "%lu.%06lu", (unsigned long)(f->freq_hz / 1000000u), (unsigned long)(f->freq_hz % 1000000u));
            hit = !strncmp(mhz, p, n);
        }
        if (!hit) return false;
        p += n;
    }
    return true;
}

/* LS-1247: when a LakeShark recording was made, from its name: the
   "_2026-11-24T19-34-04Z" ls_time_render_filename puts there is UTC and
   exact. The card's date is the board's local time at the write, and a
   recording made before the zone was set (the LR board's, made in UTC) read
   five hours late from it - and sorted above newer ones, so SEND on RECORD
   RAW could send the wrong one. False: the name holds no such time. */
bool sgl_stamp(const char *name, uint32_t *out)
{
    for (const char *p = strchr(name, '_'); p; p = strchr(p + 1, '_')) {
        int y, mo, d, h, mi, sec;
        char z = 0;
        if (p[1] != '2' || sscanf(p + 1, "%4d-%2d-%2dT%2d-%2d-%2d%c", &y, &mo, &d, &h, &mi, &sec, &z) != 7 || z != 'Z') continue;
        if (y < 2020 || mo < 1 || mo > 12 || d < 1 || d > 31 || h > 23 || mi > 59 || sec > 60) continue;
        /* Days since 1970 (Howard Hinnant's days_from_civil, as ls_tz.c). */
        const int yy = y - (mo <= 2);
        const long era = yy / 400, yoe = yy - era * 400;
        const long doy = (153 * (mo + (mo > 2 ? -3 : 9)) + 2) / 5 + d - 1;
        const long days = era * 146097 + yoe * 365 + yoe / 4 - yoe / 100 + doy - 719468;
        *out = (uint32_t)days * 86400u + (uint32_t)(h * 3600 + mi * 60 + sec);
        return true;
    }
    return false;
}
uint32_t sgl_when(const sgl_file_t *f)
{
    uint32_t t;
    return sgl_stamp(L.names + f->name, &t) ? t : f->mtime;
}

typedef struct { uint64_t key; uint16_t id; } sort_t;
static uint64_t name_key(const char *s)
{
    uint64_t k = 0;
    for (int i = 0; i < 8; i++) { k = k << 8 | (uint8_t)tolower((unsigned char)*s); if (*s) s++; }
    return k;
}
static bool s_folders;
static const char *name_of(uint16_t id) { return L.names + (s_folders ? L.folder[id].name : L.file[id].name); }
static int by_key(const void *a, const void *b)
{
    const sort_t *x = a, *y = b;
    if (x->key != y->key) return x->key < y->key ? -1 : 1;
    const int c = strcasecmp(name_of(x->id), name_of(y->id));
    return c ? c : (int)x->id - (int)y->id;
}

void sgl_view_free(sgl_view_t *v) { heap_caps_free(v->id); memset(v, 0, sizeof(*v)); }
static bool view_add(sgl_view_t *v, uint16_t id)
{
    uint32_t cap = (uint32_t)v->cap;
    if (!grow((void **)&v->id, &cap, (uint32_t)v->n + 1, sizeof(uint16_t), 256)) return false;
    v->cap = (int)cap;
    v->id[v->n++] = id;
    return true;
}

static bool wanted(const sgl_file_t *f, const sgl_query_t *q)
{
    return !(f->flags & SGF_DEAD) && (!q->band || (f->freq_hz && sgl_band(f->freq_hz) == q->band)) &&
        (!q->kind || (f->flags & SGF_FACTS && (q->kind == SGK_ONLY_KEY) == !!(f->flags & SGF_KEY))) &&
        (!q->proto || f->proto == q->proto) && (!q->sendable || sgl_can_send(f, q->range, q->ranges)) &&
        (!q->text[0] || found(f, q->text));
}

/* A folder is found by its own name, not by the ones it is in. */
static bool folder_found(const sgl_folder_t *d, const char *text)
{
    for (const char *p = text; *(p += strspn(p, " "));) {
        const size_t n = strcspn(p, " ");
        if (!has_word(L.names + d->name, p, n)) return false;
        p += n;
    }
    return true;
}

static void sort_part(sgl_view_t *v, int from, int sort, bool folders)
{
    const int n = v->n - from;
    sort_t *s = n > 1 ? heap_caps_malloc((size_t)n * sizeof(*s), BIG) : NULL;
    if (!s) return;
    s_folders = folders;
    for (int i = 0; i < n; i++) {
        const uint16_t id = v->id[from + i];
        uint64_t key;
        if (folders) key = name_key(L.names + L.folder[id].name);
        else {
            const sgl_file_t *f = &L.file[id];
            /* After the sorted-by number, names in order (seven letters of them). */
            switch (sort) {
            case SGS_NEW:   key = (uint64_t)(UINT32_MAX - sgl_when(f)) << 32 | name_key(L.names + f->name) >> 32; break;
            case SGS_OLD:   key = (uint64_t)sgl_when(f) << 32 | name_key(L.names + f->name) >> 32; break;
            case SGS_FREQ:  key = (uint64_t)(f->freq_hz ? f->freq_hz : UINT32_MAX) << 32 | name_key(L.names + f->name) >> 32; break;
            case SGS_PROTO: key = name_key(L.proto[f->proto]) >> 32 << 32 | name_key(L.names + f->name) >> 32; break;
            case SGS_SIZE:  key = (uint64_t)(UINT32_MAX - f->size) << 32 | name_key(L.names + f->name) >> 32; break;
            default:        key = name_key(L.names + f->name); break;
            }
        }
        s[i] = (sort_t){key, id};
    }
    qsort(s, (size_t)n, sizeof(*s), by_key);
    for (int i = 0; i < n; i++) v->id[from + i] = s[i].id;
    heap_caps_free(s);
}

bool sgl_view(sgl_view_t *v, const sgl_query_t *q)
{
    v->n = v->folders = 0;
    if (!L.folders) return false;
    const bool plain = !q->text[0] && !q->band && !q->kind && !q->proto && !q->sendable;
    if (q->what == SGV_RECENT) {
        uint16_t id[SGL_RECENT];
        const int n = sgl_recent(id, SGL_RECENT);
        for (int i = 0; i < n; i++) if (wanted(&L.file[id[i]], q)) view_add(v, id[i]);
        return true;
    }
    if (q->what == SGV_FOLDER && plain) {
        const uint16_t d = q->folder < L.folders && !(L.folder[q->folder].flags & SGD_DEAD) ? q->folder : 0;
        for (uint16_t i = L.folder[d].child; i != SGL_NONE; i = L.folder[i].next) view_add(v, i);
        v->folders = v->n;
        sort_part(v, 0, SGS_NAME, true);
        for (uint16_t i = L.folder[d].first; i != SGL_NONE; i = L.file[i].next) view_add(v, i);
        if (!d && L.rec[0]) for (uint16_t i = L.folder[1].first; i != SGL_NONE; i = L.file[i].next) view_add(v, i);
    } else {
        if (q->what == SGV_FOLDER && q->text[0] && !q->band && !q->kind && !q->proto && !q->sendable)
            for (uint32_t i = 2; i < L.folders; i++)
                if (!(L.folder[i].flags & SGD_DEAD) && i != q->folder && L.folder[i].total &&
                    inside(&L, (uint16_t)i, q->folder) && folder_found(&L.folder[i], q->text)) view_add(v, (uint16_t)i);
        v->folders = v->n;
        sort_part(v, 0, SGS_NAME, true);
    }
    if (q->what != SGV_FOLDER || !plain) for (uint32_t i = 0; i < L.files; i++) {
        /* A search or a filter goes through everything below the folder. */
        const sgl_file_t *f = &L.file[i];
        if (q->what == SGV_FAVOURITE && !(f->flags & SGF_FAV)) continue;
        if (q->what == SGV_FOLDER && q->folder && !inside(&L, f->folder, q->folder)) continue;
        if (wanted(f, q) && !view_add(v, (uint16_t)i)) return false;
    }
    sort_part(v, v->folders, q->sort, false);
    return true;
}
