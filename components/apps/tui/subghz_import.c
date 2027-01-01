#include "subghz_import.h"

#include <ctype.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "miniz.h"                  /* tinfl: the ROM's on the board */
#ifndef O_BINARY
#define O_BINARY 0
#endif

#define BIG  (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
#define INTO 40                     /* the longest name its folder gets */
#define IN   16384
#define DICT 32768

/* This runs on a task with a few KB of stack, and the card's driver needs
   about 1.5 KB of it: a model is 3.3 KB, and one on the stack panicked the
   board. */
#ifdef ESP_PLATFORM
#pragma GCC diagnostic error "-Wframe-larger-than=1152"
#endif

enum { ACT_NEW, ACT_KNOWN, ACT_TWICE, ACT_DONE, ACT_FAILED };
typedef struct { uint32_t at, packed, size; uint8_t method; } packed_t;

static EXT_RAM_BSS_ATTR sgl_model_t I;
static EXT_RAM_BSS_ATTR sgi_status_t S;
static sgi_hooks_t hook;
static uint8_t  *act;
static uint16_t *place;             /* the library's folder for each of ours */
static packed_t *pk;
static uint32_t pk_cap, act_cap, cursor, cd_at, cd_end;
static uint16_t top;                /* what comes in: our folders from here down */
static int zfd = -1;
static uint8_t *inbuf, *dict;
static tinfl_decompressor *inf;
static EXT_RAM_BSS_ATTR char from[SGL_PATH];    /* the card's path of `top`, for a folder */
static volatile bool want_start, want_pause, want_cancel;
static int64_t spent;
static bool replaced;               /* the library's ids moved while it was held */

void sgi_hooks(const sgi_hooks_t *h) { hook = *h; }
const sgl_model_t *sgi_model(void) { return &I; }
void sgi_status(sgi_status_t *out) { *out = S; }
bool sgi_busy(void) { return S.phase >= SGI_LISTING && S.phase <= SGI_RUNNING && S.phase != SGI_READY; }

static void fail(const char *why) { snprintf(S.why, sizeof(S.why), "%s", why); S.phase = SGI_FAILED; }

static void drop(void)
{
    if (zfd >= 0) close(zfd);
    zfd = -1;
    sgl_model_free(&I);
    heap_caps_free(act); heap_caps_free(place); heap_caps_free(pk);
    heap_caps_free(inbuf); heap_caps_free(dict); heap_caps_free(inf);
    act = NULL; place = NULL; pk = NULL; inbuf = dict = NULL; inf = NULL;
    pk_cap = act_cap = 0;
}
void sgi_close(void) { drop(); memset(&S, 0, sizeof(S)); want_start = want_pause = want_cancel = false; }

static bool more(void **at, uint32_t *cap, uint32_t want, size_t each)
{
    if (want <= *cap) return true;
    const uint32_t to = want + want / 2 + 256;
    void *p = heap_caps_malloc((size_t)to * each, BIG);
    if (!p) return false;
    if (*at) memcpy(p, *at, (size_t)*cap * each);
    heap_caps_free(*at);
    *at = p; *cap = to;
    return true;
}

/* ------------------------------------------------------------ names */

bool sgi_clean(const char *in, size_t n, char *out, size_t cap)
{
    size_t o = 0;
    while (n && *in == ' ') { in++; n--; }
    const char *dot = NULL;
    for (size_t i = n; i-- > 1;) if (in[i] == '.') { dot = in + i; break; }
    size_t ext = dot ? n - (size_t)(dot - in) : 0;
    if (ext > 5) ext = 0;
    for (size_t i = 0; i < n && o < cap - 1 - (i < n - ext ? ext : 0); i++) {
        const unsigned char c = (unsigned char)in[i];
        if (c >= 0x80) {                /* one mark for a letter the grid cannot draw */
            if (c < 0xC0) continue;
            out[o++] = '_';
        } else out[o++] = c < 32 || c == 127 || strchr("<>:\"|?*\\/", c) ? '_' : (char)c;
        if (i + 1 < n - ext && o >= cap - 1 - ext) i = n - ext - 1;     /* too long: on to what follows the dot */
    }
    while (o && (out[o - 1] == '.' || out[o - 1] == ' ')) o--;
    out[o] = 0;
    if (!o) return false;
    if (out[0] == '.') out[0] = '_';
    /* Names Windows keeps for its devices: a card with one cannot be tidied there. */
    static const char *const DEV[] = {"CON", "PRN", "AUX", "NUL", "COM", "LPT"};
    const size_t stem = strcspn(out, ".");
    for (int i = 0; i < 6; i++) {
        const bool numbered = i > 3;
        if (stem != (numbered ? 4u : 3u) || strncasecmp(out, DEV[i], 3) || (numbered && !isdigit((unsigned char)out[3]))) continue;
        if (o + 1 >= cap) o = cap - 2;
        memmove(out + 1, out, o);
        out[0] = '_'; out[o + 1] = 0;
        break;
    }
    return true;
}

static bool is_sub(const char *name, size_t n) { return n > 4 && !strncasecmp(name + n - 4, ".sub", 4); }

/* stem.sub, or stem_2.sub and on where that one is taken. */
static void numbered(const char *name, int n, char *out, size_t cap)
{
    const int stem = (int)strlen(name) - 4;
    if (n < 2) snprintf(out, cap, "%s", name);
    else snprintf(out, cap, "%.*s_%d%s", stem, name, n, name + stem);
}

/* ------------------------------------------------------------ an archive */

static uint32_t le16(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8; }
static uint32_t le32(const uint8_t *p) { return le16(p) | le16(p + 2) << 16; }

static bool zread(uint32_t at, void *to, size_t n)
{
    return lseek(zfd, (off_t)at, SEEK_SET) == (off_t)at && read(zfd, to, (unsigned)n) == (int)n;
}

static bool zip_begin(void)
{
    zfd = open(S.source, O_RDONLY | O_BINARY);
    if (zfd < 0) { fail("The archive does not open"); return false; }
    inbuf = heap_caps_malloc(IN, BIG);
    dict = heap_caps_malloc(DICT, BIG);
    inf = heap_caps_malloc(sizeof(*inf), BIG);
    if (!inbuf || !dict || !inf) { fail("Not enough memory"); return false; }
    /* The end record is the last thing in the file, before a comment of 64 KB
       at the most. */
    const long size = (long)lseek(zfd, 0, SEEK_END);
    long hit = -1;
    for (long end = size; hit < 0 && end > 21 && size - end < 65536 + 22; end -= IN - 22) {
        const long at = end > IN ? end - IN : 0;
        const int n = (int)(end - at);
        if (!zread((uint32_t)at, inbuf, (size_t)n)) break;
        for (int i = n - 22; i >= 0; i--)
            if (!memcmp(inbuf + i, "PK\5\6", 4) && at + i + 22 + (long)le16(inbuf + i + 20) <= size) {
                cd_at = le32(inbuf + i + 16);
                cd_end = cd_at + le32(inbuf + i + 12);
                hit = at + i;
                break;
            }
        if (!at) break;
    }
    if (hit < 0) { fail("Not a .zip, or only a part of one"); return false; }
    if (cd_at == UINT32_MAX) { fail("Archives over 4 GB are not read"); return false; }
    if (cd_end < cd_at || (long)cd_end > hit) { fail("The archive is damaged"); return false; }
    return true;
}

/* One name of the archive. False only when memory ran out. */
static bool zip_entry(const uint8_t *h, const char *name, size_t n)
{
    const uint32_t flags = le16(h + 8), method = le16(h + 10), crc = le32(h + 16), packed = le32(h + 20), size = le32(h + 24), at = le32(h + 42);
#define SLASH(c) ((c) == '/' || (c) == '\\')
    if (!n || SLASH(name[n - 1])) return true;          /* a folder: made when a file needs it */
    /* Outside first, whatever the file is. */
    bool out = SLASH(name[0]) || (n > 1 && name[1] == ':'), hidden = false;
    size_t last = 0;
    for (size_t i = 0; i <= n; i++) {
        if (i < n && !SLASH(name[i])) continue;
        if (i - last == 2 && name[last] == '.' && name[last + 1] == '.') out = true;
        else if (i > last + 1 && name[last] == '.') hidden = true;
        if (i < n) last = i + 1;
    }
    if (!is_sub(name + last, n - last) || hidden || (n > 9 && !memcmp(name, "__MACOSX", 8))) { S.others++; return true; }
    if (out) { S.unsafe++; return true; }
    if ((flags & 1) || (method != 0 && method != 8) || size == UINT32_MAX || packed == UINT32_MAX || at == UINT32_MAX) { S.locked++; return true; }

    uint16_t d = 0;
    char part[SGL_NAME], path[SGL_PATH];
    for (size_t i = 0, b = 0; i < last; i++) {
        if (!SLASH(name[i])) continue;
        if (i > b && !(i == b + 1 && name[b] == '.')) {
            if (!sgi_clean(name + b, i - b, part, 64)) { S.unsafe++; return true; }
            uint16_t c = sgl_find_folder(&I, d, part);
            if (c == SGL_NONE) c = sgl_add_folder(&I, d, part);
            if (c == SGL_NONE) return !I.full;
            d = c;
        }
        b = i + 1;
    }
    /* Room for its folder's name, and for a number where the name is taken. */
    const size_t used = sgl_folder_path(&I, d, path, sizeof(path)) ? strlen(path) + INTO + 2 + 4 : SGL_PATH;
    if (used + 16 > SGL_PATH) { S.deep++; return true; }
    size_t cap = SGL_PATH - used;
    if (cap > 68) cap = 68;
    if (!sgi_clean(name + last, n - last, part, cap) || !is_sub(part, strlen(part))) { S.unsafe++; return true; }
    /* Two of one name are told apart when they are written. */
    const uint16_t id = sgl_add_file(&I, d, part);
    if (id == SGL_NONE || !more((void **)&pk, &pk_cap, (uint32_t)id + 1, sizeof(pk[0]))) return false;
    I.file[id].size = size; I.file[id].crc = crc;
    I.file[id].flags = SGF_CRC;
    pk[id] = (packed_t){.at = at, .packed = packed, .size = size, .method = (uint8_t)method};
    return true;
}

static void zip_list(void)
{
    const uint32_t left = cd_end - cd_at;
    const size_t n = left < IN ? left : IN;
    if (!zread(cd_at, inbuf, n)) { fail("The archive cannot be read"); return; }
    size_t i = 0;
    while (i + 46 <= n) {
        const uint8_t *h = inbuf + i;
        if (memcmp(h, "PK\1\2", 4)) { fail("The archive is damaged"); return; }
        const size_t nl = le16(h + 28), all = 46 + nl + le16(h + 30) + le16(h + 32);
        if (nl <= 1024) {
            if (i + 46 + nl > n) break;
            if (!zip_entry(h, (const char *)h + 46, nl)) { fail("More files than the library holds"); return; }
        } else S.deep++;
        i += all;
    }
    S.files = I.files;
    if (!i) { fail("The archive is damaged"); return; }
    cd_at += (uint32_t)i;
    if (cd_at >= cd_end) S.phase = SGI_READING;
}

/* One entry through `sink`, up to `most` bytes of it. False: damaged, or the
   sink said stop. */
static bool zip_stream(uint16_t id, uint32_t most, bool (*sink)(const uint8_t *, size_t))
{
    const packed_t *p = &pk[id];
    uint8_t h[30];
    if (!zread(p->at, h, 30) || memcmp(h, "PK\3\4", 4)) return false;
    if (lseek(zfd, (off_t)(p->at + 30 + le16(h + 26) + le16(h + 28)), SEEK_SET) < 0) return false;
    uint32_t left = p->packed, out = 0;
    size_t have = 0, at = 0, ofs = 0;
    if (p->method) tinfl_init(inf);
    else if (p->packed != p->size) return false;
    for (;;) {
        if (at == have) {
            at = 0;
            have = left < IN ? left : IN;
            if (have && read(zfd, inbuf, (unsigned)have) != (int)have) return false;
            left -= (uint32_t)have;
        }
        size_t got;
        bool end = false;
        const uint8_t *from_here;
        if (p->method) {
            size_t in = have - at;
            got = DICT - ofs;
            const tinfl_status r = tinfl_decompress(inf, inbuf + at, &in, dict, dict + ofs, &got, left ? TINFL_FLAG_HAS_MORE_INPUT : 0);
            from_here = dict + ofs;
            at += in;
            ofs = (ofs + got) & (DICT - 1);
            if (r < TINFL_STATUS_DONE || (r == TINFL_STATUS_NEEDS_MORE_INPUT && !left && at == have)) return false;
            end = r == TINFL_STATUS_DONE;
        } else {
            got = have - at;
            from_here = inbuf + at;
            at = have;
            end = !left;
        }
        if (out + got > p->size) return false;          /* more than it said: no end in sight */
        out += (uint32_t)got;
        if (got && !sink(from_here, got)) return false;
        if (end) return out == p->size;
        if (out >= most) return true;
    }
}

static EXT_RAM_BSS_ATTR sgl_reader_t reader;
static bool sink_facts(const uint8_t *d, size_t n) { sgl_read_feed(&reader, (const char *)d, n); return true; }

static void zip_facts(uint16_t id)
{
    sgl_file_t *f = &I.file[id], got = {0};
    char proto[24] = "";
    const bool whole = f->size <= SGL_WHOLE_BYTES;
    sgl_read_begin(&reader);
    if (!zip_stream(id, whole ? UINT32_MAX : 1024, sink_facts)) { f->why = SGW_UNREAD; f->flags |= SGF_FACTS; return; }
    sgl_read_end(&reader, whole, &got, proto);
    f->freq_hz = got.freq_hz; f->mod = got.mod; f->why = got.why; f->edges = got.edges;
    f->proto = sgl_proto(&I, proto);
    f->flags = (uint8_t)(SGF_FACTS | SGF_CRC | (got.flags & SGF_KEY));
}

/* ------------------------------------------------------------ looking */

bool sgi_open(const char *source, const char *into)
{
    const char *root = sgl_model()->root;
    const size_t n = strlen(source), rn = strlen(root);
    /* The library, a folder in it, or one it is in. */
    if (!rn || n >= SGL_PATH - 1 || (!strncasecmp(source, root, rn) && (!source[rn] || source[rn] == '/')) ||
        (!strncasecmp(source, root, n) && (!root[n] || root[n] == '/'))) return false;
    sgi_close();
    snprintf(S.source, sizeof(S.source), "%s", source);
    if (into) snprintf(S.into, INTO + 1, "%s", into);
    S.zip = n > 4 && !strcasecmp(source + n - 4, ".zip");
    top = 0; cursor = 0; spent = 0; cd_at = cd_end = 0;
    S.phase = SGI_LISTING;
    return true;
}
void sgi_into(const char *name) { if (S.phase == SGI_READY && !sgi_clean(name, strlen(name), S.into, INTO + 1)) S.into[0] = 0; }

static void listed(void)
{
    sgl_totals(&I);
    /* Down to where the signals begin: an archive's own top folder, and the
       folders around its Sub-GHz that hold none. */
    for (;;) {
        uint16_t only = SGL_NONE;
        int n = 0;
        for (uint16_t c = I.folder[top].child; c != SGL_NONE; c = I.folder[c].next) if (I.folder[c].total) { only = c; n++; }
        if (I.folder[top].files || n != 1) break;
        top = only;
    }
    if (!S.into[0]) {
        char name[SGL_PATH];
        const char *slash = strrchr(S.source, '/');
        snprintf(name, sizeof(name), "%s", top > 1 ? I.names + I.folder[top].name : slash ? slash + 1 : S.source);
        const size_t n = strlen(name);
        if (S.zip && top <= 1 && n > 4) name[n - 4] = 0;
        if (!sgi_clean(name, strlen(name), S.into, INTO + 1)) snprintf(S.into, sizeof(S.into), "Imported");
    }
    S.files = I.files;
    S.folders = 0;
    for (uint32_t i = 0; i < I.folders; i++) S.folders += I.folder[i].files > 0;
    S.bytes = 0;
    for (uint32_t i = 0; i < I.files; i++) S.bytes += I.file[i].size;
    S.deep += I.deep;
    if (!I.files) fail("No .sub files in there");
    else if (!S.zip && !sgl_folder_path(&I, top, from, sizeof(from))) fail("That path is too long");
}

static bool list_step(void)
{
    if (!I.folders) {
        /* For the lengths an archive's paths will have, its root is ours. */
        if (!sgl_model_begin(&I, S.zip ? sgl_model()->root : S.source, NULL)) { fail("Not enough memory"); return false; }
        I.others = 0;
        if (S.zip && !zip_begin()) return false;
        if (S.zip && cd_at == cd_end) { fail("The archive is empty"); return false; }
        return true;
    }
    if (S.zip) zip_list();
    else {
        const uint16_t d = sgl_next_unlisted(&I, 0);
        if (d != SGL_NONE) {
            if (!sgl_list_folder(&I, d, false) && !d) fail("That folder does not open");
            S.files = I.files; S.others = I.others;
            return S.phase == SGI_LISTING;
        }
        if (I.full) { fail("More files than the library holds"); return false; }
        S.phase = SGI_READING;
    }
    if (S.phase == SGI_READING) { listed(); cursor = 0; }
    return S.phase == SGI_READING || S.phase == SGI_LISTING;
}

static uint32_t file_crc(const char *path, bool *ok)
{
    uint32_t crc = 0;
    uint8_t *b = heap_caps_malloc(IN, BIG);
    const int fd = b ? open(path, O_RDONLY | O_BINARY) : -1;
    *ok = fd >= 0;
    if (fd >= 0) {
        int n;
        while ((n = (int)read(fd, b, IN)) > 0) crc = sgl_crc32(crc, b, (size_t)n);
        *ok = n == 0;
        close(fd);
    }
    heap_caps_free(b);
    return crc;
}
/* A long file's CRC is not in the index until two of one length meet. */
static bool want_crc(sgl_model_t *m, uint16_t id, bool lock)
{
    char path[SGL_PATH];
    bool ok;
    if (m->file[id].flags & SGF_CRC) return true;
    if (lock) sgl_lock();
    ok = sgl_file_path(m, id, path, sizeof(path));
    if (lock) sgl_unlock();
    if (!ok) return false;
    const uint32_t crc = file_crc(path, &ok);
    if (!ok) return false;
    if (lock) sgl_lock();
    m->file[id].crc = crc;
    m->file[id].flags |= SGF_CRC;
    if (lock) sgl_unlock();
    return true;
}

static int by_bytes(const void *a, const void *b)
{
    const uint16_t x = *(const uint16_t *)a, y = *(const uint16_t *)b;
    const sgl_file_t *f = &I.file[x], *g = &I.file[y];
    if (f->size != g->size) return f->size < g->size ? -1 : 1;
    if (f->crc != g->crc) return f->crc < g->crc ? -1 : 1;
    return (int)x - (int)y;
}

static bool match_step(void)
{
    sgl_status_t l;
    sgl_status(&l);
    if (l.phase != SGL_READY) return false;             /* the library has to know its own first */
    if (!act) {
        act = heap_caps_calloc(I.files + 1, 1, BIG);
        place = heap_caps_malloc(I.folders * sizeof(uint16_t), BIG);
        if (!act || !place) { fail("Not enough memory"); return false; }
        memset(place, 0xff, I.folders * sizeof(uint16_t));
        sgl_same_reset();
        cursor = 0;
    }
    for (int n = 0; cursor < I.files && n < 200; n++, cursor++) {
        const uint16_t id = (uint16_t)cursor;
        sgl_file_t *f = &I.file[id];
        if (!(f->flags & SGF_CRC)) {
            const sgl_model_t *lib = sgl_model();
            bool twin = false;
            for (uint32_t i = 0; i < lib->files; i++)
                if (lib->file[i].size == f->size && !(lib->file[i].flags & SGF_DEAD)) { twin = true; if (!want_crc(sgl_model(), (uint16_t)i, true)) break; }
            if (twin) { (void)want_crc(&I, id, false); sgl_same_reset(); n += 50; }
        } else if (S.zip || f->size > SGL_WHOLE_BYTES) {
            /* The same, where only the library's side is not known yet. */
            const sgl_model_t *lib = sgl_model();
            if (f->size > SGL_WHOLE_BYTES)
                for (uint32_t i = 0; i < lib->files; i++)
                    if (lib->file[i].size == f->size && !(lib->file[i].flags & (SGF_DEAD | SGF_CRC))) { (void)want_crc(sgl_model(), (uint16_t)i, true); sgl_same_reset(); n += 50; }
        }
        if ((f->flags & SGF_CRC) && sgl_same_bytes(f->size, f->crc) != SGL_NONE) act[id] = ACT_KNOWN;
    }
    if (cursor < I.files) return true;
    /* An archive's own doubles stay in it. A folder's come along: moving them
       costs nothing and somebody filed them twice. */
    if (S.zip) {
        uint16_t *order = heap_caps_malloc((size_t)I.files * sizeof(uint16_t), BIG);
        if (order) {
            for (uint32_t i = 0; i < I.files; i++) order[i] = (uint16_t)i;
            qsort(order, I.files, sizeof(order[0]), by_bytes);
            for (uint32_t i = 1; i < I.files; i++) {
                const sgl_file_t *a = &I.file[order[i - 1]], *b = &I.file[order[i]];
                if (a->size == b->size && a->crc == b->crc && act[order[i]] == ACT_NEW) act[order[i]] = ACT_TWICE;
            }
            heap_caps_free(order);
        }
    }
    uint32_t cluster = 32768;
    S.room = hook.room ? hook.room(&cluster) : UINT64_MAX;
    S.known = S.twice = S.todo = 0;
    S.todo_bytes = S.need = 0;
    for (uint32_t i = 0; i < I.files; i++) {
        if (act[i] == ACT_KNOWN) S.known++;
        else if (act[i] == ACT_TWICE) S.twice++;
        else {
            S.todo++;
            S.todo_bytes += I.file[i].size;
            if (S.zip) S.need += ((uint64_t)I.file[i].size + cluster - 1) / cluster * cluster;
        }
    }
    if (S.zip && S.todo) S.need += (uint64_t)(S.folders + 1) * cluster + (1u << 20);
    S.renamed = 0;
    S.phase = SGI_READY;
    return true;
}

bool sgi_counts(const sgl_file_t *f) { return !(f->flags & SGF_DEAD); }

/* ------------------------------------------------------------ the journal */

static void lib_file(char *out, const char *name) { snprintf(out, SGL_PATH + 16, "%s/.lib/%s", sgl_model()->root, name); }
static void journal(void)
{
    char path[SGL_PATH + 16];
    snprintf(path, sizeof(path), "%s/.lib", sgl_model()->root);
    (void)sgl_mkdir(sgl_model()->root);
    (void)sgl_mkdir(path);
    lib_file(path, "import");
    FILE *f = fopen(path, "w");
    if (!f) return;
    fprintf(f, "%s\n%s\n%lu %lu\n", S.source, S.into, (unsigned long)S.done, (unsigned long)S.todo);
    fclose(f);
}
void sgi_forget(void)
{
    char path[SGL_PATH + 16];
    lib_file(path, "import"); (void)unlink(path);
    lib_file(path, "part"); (void)unlink(path);
}
bool sgi_left(sgi_left_t *out)
{
    char path[SGL_PATH + 16], num[32] = "";
    lib_file(path, "import");
    FILE *f = fopen(path, "r");
    if (!f) return false;
    memset(out, 0, sizeof(*out));
    const bool ok = fgets(out->source, sizeof(out->source), f) && fgets(out->into, sizeof(out->into), f) && fgets(num, sizeof(num), f);
    fclose(f);
    out->source[strcspn(out->source, "\r\n")] = 0;
    out->into[strcspn(out->into, "\r\n")] = 0;
    char *p = num;
    out->done = (uint32_t)strtoul(p, &p, 10);
    out->total = (uint32_t)strtoul(p, NULL, 10);
    struct stat st;
    return ok && out->source[0] && out->into[0] && stat(out->source, &st) == 0;
}

/* ------------------------------------------------------------ the files */

static bool there(const char *path) { struct stat st; return stat(path, &st) == 0; }

/* The library's folder for one of ours, made on the card when it is not there. */
static uint16_t place_of(uint16_t d)
{
    const sgl_model_t *lib = sgl_model();
    if (place[d] != SGL_NONE && place[d] < lib->folders && !(lib->folder[place[d]].flags & SGD_DEAD)) return place[d];
    const uint16_t up = d == top ? 0 : place_of(I.folder[d].parent);
    if (up == SGL_NONE) return SGL_NONE;
    char path[SGL_PATH];
    const uint16_t id = sgl_make_folder(up, d == top ? S.into : I.names + I.folder[d].name, path, sizeof(path));
    if (id == SGL_NONE) return SGL_NONE;
    if (!sgl_mkdir(path) && !there(path)) return SGL_NONE;
    return place[d] = id;
}

static bool free_name(uint16_t d, const char *name, char *got, char *path)
{
    for (int k = 1; k < 1000; k++) {
        numbered(name, k, got, SGL_NAME);
        sgl_lock();
        bool ok = sgl_folder_path(sgl_model(), d, path, SGL_PATH);
        const bool taken = sgl_find_file(sgl_model(), d, got) != SGL_NONE;
        sgl_unlock();
        const size_t n = strlen(path);
        ok = ok && (size_t)snprintf(path + n, SGL_PATH - n, "/%s", got) < SGL_PATH - n;
        if (!ok) return false;
        if (taken || there(path)) continue;
        if (k > 1) S.renamed++;
        return true;
    }
    return false;
}

static int out_fd = -1;
static uint32_t out_crc;
static bool out_bad;
static bool sink_file(const uint8_t *d, size_t n)
{
    out_crc = sgl_crc32(out_crc, d, n);
    if (write(out_fd, d, (unsigned)n) == (int)n) return true;
    out_bad = true;
    return false;
}

static void one_done(uint16_t id, uint16_t d, const char *name)
{
    sgl_arrived(d, name, &I.file[id], I.proto[I.file[id].proto]);
    act[id] = ACT_DONE;
    S.done++;
    S.done_bytes += I.file[id].size;
}

static void unpack_one(uint16_t id, uint16_t d)
{
    char part[SGL_PATH + 16], name[SGL_NAME], path[SGL_PATH];
    lib_file(part, "part");
    out_fd = open(part, O_WRONLY | O_CREAT | O_TRUNC | O_BINARY, 0664);
    if (out_fd < 0) { fail("The card does not take files"); return; }
    out_crc = 0; out_bad = false;
    const bool whole = zip_stream(id, UINT32_MAX, sink_file) && out_crc == I.file[id].crc;
    if (close(out_fd) != 0) out_bad = true;
    out_fd = -1;
    if (out_bad) { (void)unlink(part); fail("The card is full or was taken out"); return; }
    if (!whole || !free_name(d, I.names + I.file[id].name, name, path) || rename(part, path) != 0) {
        (void)unlink(part);
        act[id] = ACT_FAILED;
        S.failed++;
        return;
    }
    one_done(id, d, name);
}

static void move_one(uint16_t id, uint16_t d)
{
    char was[SGL_PATH], name[SGL_NAME], path[SGL_PATH], a[SGL_PATH + 8], b[SGL_PATH + 8];
    if (!sgl_file_path(&I, id, was, sizeof(was)) || !free_name(d, I.names + I.file[id].name, name, path) || rename(was, path) != 0) {
        act[id] = ACT_FAILED;
        S.failed++;
        return;
    }
    /* What REC wrote beside a recording goes with it. */
    snprintf(a, sizeof(a), "%.*s.json", (int)strlen(was) - 4, was);
    snprintf(b, sizeof(b), "%.*s.json", (int)strlen(path) - 4, path);
    (void)rename(a, b);
    if (hook.moved) hook.moved(was, path);
    one_done(id, d, name);
}

/* The whole folder under another name: one step for any size. */
static bool adopt(void)
{
    char to[SGL_PATH];
    if (S.zip || S.known || S.done || (size_t)snprintf(to, sizeof(to), "%s/%s", sgl_model()->root, S.into) >= sizeof(to) || there(to)) return false;
    (void)sgl_mkdir(sgl_model()->root);
    if (rename(from, to) != 0) return false;
    if (hook.moved) hook.moved(from, to);
    for (uint32_t i = 0; i < I.files; i++) {
        uint16_t d = place_of(I.file[i].folder);
        if (d == SGL_NONE) continue;
        one_done((uint16_t)i, d, I.names + I.file[i].name);
    }
    return true;
}

static bool inside_top(uint16_t d)
{
    for (int k = 0; d != SGL_NONE && k < 24; d = I.folder[d].parent, k++) if (d == top) return true;
    return false;
}

static void finish(sgi_phase_t how)
{
    sgi_forget();
    /* Folders it emptied: one with something left in it stays by itself. */
    if (!S.zip && S.done) for (uint32_t i = I.folders; i-- > 0;) {
        char path[SGL_PATH];
        if (i != 1 && inside_top((uint16_t)i) && sgl_folder_path(&I, (uint16_t)i, path, sizeof(path))) (void)rmdir(path);
    }
    sgl_save();
    S.phase = how;
}

static bool run_step(void)
{
    const int64_t at = esp_timer_get_time();
    if (want_cancel) { want_cancel = false; finish(SGI_CANCELLED); return true; }
    if (want_pause) { journal(); S.phase = SGI_PAUSED; sgl_save(); return false; }
    static uint32_t ids;
    if (replaced || ids != sgl_epoch()) { memset(place, 0xff, I.folders * sizeof(uint16_t)); replaced = false; ids = sgl_epoch(); }
    if (!cursor && adopt()) { finish(SGI_DONE); goto out; }
    while (cursor < I.files && act[cursor] != ACT_NEW) cursor++;
    if (cursor >= I.files) { finish(SGI_DONE); goto out; }
    {
        const uint16_t id = (uint16_t)cursor++;
        const uint16_t d = place_of(I.file[id].folder);
        if (d == SGL_NONE) fail("The card does not take a new folder");
        else if (S.zip) unpack_one(id, d);
        else move_one(id, d);
        const uint32_t n = S.done + S.failed;
        if (n % 250 == 0) journal();
        if (n % 1000 == 0) sgl_save_now();
    }
out:
    spent += esp_timer_get_time() - at;
    S.ms = (uint32_t)(spent / 1000);
    return S.phase == SGI_RUNNING || S.phase == SGI_DONE;
}

bool sgi_step(void)
{
    switch (S.phase) {
    case SGI_LISTING: return list_step();
    case SGI_READING:
        if (want_cancel) break;
        if (cursor < I.files) {
            char path[SGL_PATH];
            if (S.zip) zip_facts((uint16_t)cursor);
            else if (sgl_file_path(&I, (uint16_t)cursor, path, sizeof(path))) sgl_read_file(&I, (uint16_t)cursor, path, false);
            S.read = ++cursor;
        }
        if (cursor >= I.files) { S.phase = SGI_MATCHING; cursor = 0; }
        return true;
    case SGI_MATCHING: return match_step();
    case SGI_READY:
        if (!want_start) return false;
        want_start = false;
        if (S.need > S.room) {
            uint32_t cluster = 0;
            S.room = hook.room ? hook.room(&cluster) : UINT64_MAX;
            if (S.need > S.room) { snprintf(S.why, sizeof(S.why), "Needs %lu MB, %lu MB free", (unsigned long)(S.need >> 20), (unsigned long)(S.room >> 20)); return false; }
        }
        S.why[0] = 0;
        cursor = 0;
        S.phase = SGI_RUNNING;
        journal();
        return true;
    case SGI_RUNNING: return run_step();
    case SGI_PAUSED:
        if (want_cancel) { want_cancel = false; finish(SGI_CANCELLED); return true; }
        if (want_pause) return false;
        replaced = true;
        S.phase = SGI_RUNNING;
        return true;
    default: return false;
    }
    want_cancel = false;
    drop();
    S.phase = SGI_CANCELLED;
    return true;
}

void sgi_start(void) { want_pause = want_cancel = false; if (S.phase == SGI_READY) want_start = true; }
void sgi_pause(bool on) { want_pause = on; }
void sgi_cancel(void) { want_cancel = true; want_pause = false; }
