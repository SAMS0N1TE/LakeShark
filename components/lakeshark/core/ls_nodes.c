#include "ls_mem_plain.h"
#include "ls_nodes.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#ifdef ESP_PLATFORM
#include <unistd.h>
#include "esp_timer.h"
#include "esp_attr.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "ls_time.h"
static portMUX_TYPE s_init_mux = portMUX_INITIALIZER_UNLOCKED;
static StaticSemaphore_t s_mtx_buf[2];
static SemaphoreHandle_t s_mtx[2];
static void take(int k)
{
    if (!s_mtx[k]) {
        portENTER_CRITICAL(&s_init_mux);
        if (!s_mtx[k]) s_mtx[k] = xSemaphoreCreateMutexStatic(&s_mtx_buf[k]);
        portEXIT_CRITICAL(&s_init_mux);
    }
    xSemaphoreTake(s_mtx[k], portMAX_DELAY);
}
static void lock(void) { take(0); }
static void unlock(void) { xSemaphoreGive(s_mtx[0]); }
static void lock_io(void) { take(1); }
static void unlock_io(void) { xSemaphoreGive(s_mtx[1]); }
#define MKDIR(p) mkdir((p), 0777)
#else
#ifndef EXT_RAM_BSS_ATTR
#define EXT_RAM_BSS_ATTR
#endif
static void lock(void) {}
static void unlock(void) {}
static void lock_io(void) {}
static void unlock_io(void) {}
#ifdef _WIN32
#include <direct.h>
#define MKDIR(p) _mkdir(p)
#else
#define MKDIR(p) mkdir((p), 0777)
#endif
#endif

_Static_assert(sizeof(ls_node_t) == 104, "ls_node_t is the card format");

#define FILE_MAGIC 0x314E534Cu
#define FILE_VERSION 1u
#define SAVE_DELAY_US (60LL * 1000000LL)
#define LOAD_RETRY_US (5LL * 1000000LL)
#define AGE_EVERY_US (3600LL * 1000000LL)
#define HEARD_NOW_S 60u

static EXT_RAM_BSS_ATTR ls_node_t s_nodes[LS_NODES_MAX];
LS_PLAIN_STATIC(s_nodes);
static EXT_RAM_BSS_ATTR ls_node_t s_stage[LS_NODES_MAX];
LS_PLAIN_STATIC(s_stage);
static EXT_RAM_BSS_ATTR uint16_t s_idx[LS_NODES_MAX];
static int s_n;
static uint32_t s_seq, s_rev;
static volatile bool s_dirty;
static int64_t s_dirty_us;
static bool s_loaded;
static int64_t s_load_try_us, s_aged_us;

static uint32_t def_unix(void)
{
#ifdef ESP_PLATFORM
    return ls_time_is_synced() ? (uint32_t)time(NULL) : 0;
#else
    return (uint32_t)time(NULL);
#endif
}
#ifdef ESP_PLATFORM
static int64_t def_mono(void) { return esp_timer_get_time(); }
#else
static int64_t def_mono(void) { return (int64_t)time(NULL) * 1000000; }
#endif
static uint32_t (*s_unix)(void) = def_unix;
static int64_t (*s_mono)(void) = def_mono;

void ls_nodes_clock(uint32_t (*unix_now)(void), int64_t (*mono_us)(void))
{
    s_unix = unix_now ? unix_now : def_unix;
    s_mono = mono_us ? mono_us : def_mono;
}

void ls_node_init(ls_node_t *n, uint8_t net, uint64_t id)
{
    memset(n, 0, sizeof(*n));
    n->net = net;
    n->id = id;
    n->rssi_tenths = n->snr_tenths = LS_NODE_SIG_UNKNOWN;
    n->hops = LS_NODE_HOPS_UNKNOWN;
    n->via = LS_NODE_VIA_UNKNOWN;
}

static void touch_rev(void)
{
    s_rev++;
    if (!s_dirty) { s_dirty = true; s_dirty_us = s_mono(); }
}

static int find_l(uint8_t net, uint64_t id)
{
    for (int i = 0; i < s_n; i++)
        if (s_nodes[i].id == id && s_nodes[i].net == net) return i;
    return -1;
}

static bool newer(const ls_node_t *a, const ls_node_t *b)
{
    if ((a->seq != 0) != (b->seq != 0)) return a->seq != 0;
    if (a->seq) return a->heard_us > b->heard_us;
    return a->heard_unix > b->heard_unix;
}

static void unlink_partner_l(const ls_node_t *r)
{
    if (!r->link_net) return;
    const int p = find_l(r->link_net, r->link_id);
    if (p >= 0 && s_nodes[p].link_net == r->net && s_nodes[p].link_id == r->id) {
        s_nodes[p].link_net = 0;
        s_nodes[p].link_id = 0;
    }
}

static void remove_at_l(int i)
{
    unlink_partner_l(&s_nodes[i]);
    s_nodes[i] = s_nodes[--s_n];
}

static int victim_l(void)
{
    int best = -1;
    for (int pass = 0; pass < 2 && best < 0; pass++)
        for (int i = 0; i < s_n; i++) {
            if (!pass && (s_nodes[i].flags & LS_NODE_F_FAV)) continue;
            if (best < 0 || newer(&s_nodes[best], &s_nodes[i])) best = i;
        }
    return best;
}

static int slot_l(uint8_t net, uint64_t id, bool *fresh)
{
    int i = find_l(net, id);
    *fresh = i < 0;
    if (i >= 0) return i;
    if (s_n < LS_NODES_MAX) i = s_n++;
    else {
        i = victim_l();
        unlink_partner_l(&s_nodes[i]);
    }
    ls_node_init(&s_nodes[i], net, id);
    return i;
}

static void put_text(char *dst, size_t cap, const char *src)
{
    if (!src[0]) return;
    size_t k = 0;
    while (k + 1 < cap && src[k]) { dst[k] = src[k]; k++; }
    dst[k] = 0;
}

static void merge_l(ls_node_t *d, const ls_node_t *s, bool fill_only)
{
    if (!fill_only || !d->name[0]) put_text(d->name, sizeof(d->name), s->name);
    if (!fill_only || !d->short_name[0]) put_text(d->short_name, sizeof(d->short_name), s->short_name);
    if ((s->flags & LS_NODE_F_KEY) && (!fill_only || !(d->flags & LS_NODE_F_KEY))) {
        memcpy(d->key_fp, s->key_fp, sizeof(d->key_fp));
        d->flags |= LS_NODE_F_KEY;
    }
    const bool pos_newer = !(d->flags & LS_NODE_F_POS) || !fill_only || s->fix_unix > d->fix_unix;
    if ((s->flags & LS_NODE_F_POS) && pos_newer) {
        d->lat_e7 = s->lat_e7;
        d->lon_e7 = s->lon_e7;
        d->fix_unix = s->fix_unix ? s->fix_unix : (fill_only ? 0 : s_unix());
        d->flags |= LS_NODE_F_POS;
        if (s->flags & LS_NODE_F_ALT) { d->alt_m = s->alt_m; d->flags |= LS_NODE_F_ALT; }
        else d->flags &= (uint8_t)~LS_NODE_F_ALT;
    }
    if (s->role && (!fill_only || !d->role)) d->role = s->role;
    if (s->hops != LS_NODE_HOPS_UNKNOWN && (!fill_only || d->hops == LS_NODE_HOPS_UNKNOWN)) d->hops = s->hops;
    if (s->rssi_tenths != LS_NODE_SIG_UNKNOWN && (!fill_only || d->rssi_tenths == LS_NODE_SIG_UNKNOWN))
        d->rssi_tenths = s->rssi_tenths;
    if (s->snr_tenths != LS_NODE_SIG_UNKNOWN && (!fill_only || d->snr_tenths == LS_NODE_SIG_UNKNOWN))
        d->snr_tenths = s->snr_tenths;
    if (s->via != LS_NODE_VIA_UNKNOWN && (!fill_only || d->via == LS_NODE_VIA_UNKNOWN)) d->via = s->via;
}

static bool valid(const ls_node_t *n)
{
    return n && n->net > LS_NODE_NET_NONE && n->net < LS_NODE_NETS && n->id;
}

static void restore_l(const ls_node_t *n)
{
    if (s_n >= LS_NODES_MAX && find_l(n->net, n->id) < 0) {
        const int v = victim_l();
        ls_node_t probe = *n;
        probe.seq = 0;
        if (v < 0 || !newer(&probe, &s_nodes[v])) return;
    }
    bool fresh;
    const int i = slot_l(n->net, n->id, &fresh);
    ls_node_t *d = &s_nodes[i];
    merge_l(d, n, !fresh);
    if (n->heard_unix > d->heard_unix) d->heard_unix = n->heard_unix;
    if (n->heard_n > d->heard_n) d->heard_n = n->heard_n;
    if (fresh) d->src = n->src ? n->src : LS_NODE_SRC_LOAD;
    if (n->flags & LS_NODE_F_FAV) d->flags |= LS_NODE_F_FAV;
    if (!d->link_net && n->link_net && n->link_net != d->net && n->link_id) {
        d->link_net = n->link_net;
        d->link_id = n->link_id;
    }
}

void ls_nodes_heard(const ls_node_t *n)
{
    if (!valid(n)) return;
    lock();
    bool fresh;
    const int i = slot_l(n->net, n->id, &fresh);
    ls_node_t *d = &s_nodes[i];
    merge_l(d, n, false);
    d->heard_us = s_mono();
    if (!d->heard_us) d->heard_us = 1;
    const uint32_t now = s_unix();
    if (now) d->heard_unix = now;
    if (d->heard_n < UINT16_MAX) d->heard_n++;
    d->src = n->src;
    d->seq = ++s_seq;
    touch_rev();
    unlock();
}

void ls_nodes_restore(const ls_node_t *n)
{
    if (!valid(n)) return;
    lock();
    restore_l(n);
    touch_rev();
    unlock();
}

bool ls_nodes_get(uint8_t net, uint64_t id, ls_node_t *out)
{
    lock();
    const int i = find_l(net, id);
    if (i >= 0 && out) *out = s_nodes[i];
    unlock();
    return i >= 0;
}

static int cmp_newest(const void *a, const void *b)
{
    const ls_node_t *x = &s_nodes[*(const uint16_t *)a], *y = &s_nodes[*(const uint16_t *)b];
    if (newer(x, y)) return -1;
    if (newer(y, x)) return 1;
    return 0;
}

static int cmp_seq(const void *a, const void *b)
{
    const uint32_t x = s_nodes[*(const uint16_t *)a].seq, y = s_nodes[*(const uint16_t *)b].seq;
    return x < y ? -1 : x > y ? 1 : 0;
}

int ls_nodes_copy(ls_node_t *out, int max, uint8_t need_flags)
{
    if (!out || max <= 0) return 0;
    lock();
    int k = 0;
    for (int i = 0; i < s_n; i++)
        if ((s_nodes[i].flags & need_flags) == need_flags) s_idx[k++] = (uint16_t)i;
    qsort(s_idx, (size_t)k, sizeof(s_idx[0]), cmp_newest);
    if (k > max) k = max;
    for (int i = 0; i < k; i++) out[i] = s_nodes[s_idx[i]];
    unlock();
    return k;
}

int ls_nodes_since(uint32_t after_seq, ls_node_t *out, int max, uint32_t *last_seq)
{
    if (last_seq) *last_seq = after_seq;
    if (!out || max <= 0) return 0;
    lock();
    int k = 0;
    for (int i = 0; i < s_n; i++)
        if (s_nodes[i].seq > after_seq) s_idx[k++] = (uint16_t)i;
    qsort(s_idx, (size_t)k, sizeof(s_idx[0]), cmp_seq);
    if (k > max) k = max;
    for (int i = 0; i < k; i++) out[i] = s_nodes[s_idx[i]];
    if (k && last_seq) *last_seq = out[k - 1].seq;
    unlock();
    return k;
}

int ls_nodes_count(void) { return s_n; }
uint32_t ls_nodes_seq(void) { return s_seq; }
uint32_t ls_nodes_rev(void) { return s_rev; }

bool ls_nodes_link(uint8_t net_a, uint64_t id_a, uint8_t net_b, uint64_t id_b)
{
    if (net_a == net_b) return false;
    lock();
    const int a = find_l(net_a, id_a), b = find_l(net_b, id_b);
    const bool ok = a >= 0 && b >= 0;
    if (ok) {
        unlink_partner_l(&s_nodes[a]);
        unlink_partner_l(&s_nodes[b]);
        s_nodes[a].link_net = net_b; s_nodes[a].link_id = id_b;
        s_nodes[b].link_net = net_a; s_nodes[b].link_id = id_a;
        touch_rev();
    }
    unlock();
    return ok;
}

bool ls_nodes_unlink(uint8_t net, uint64_t id)
{
    lock();
    const int i = find_l(net, id);
    const bool ok = i >= 0 && s_nodes[i].link_net;
    if (ok) {
        unlink_partner_l(&s_nodes[i]);
        s_nodes[i].link_net = 0;
        s_nodes[i].link_id = 0;
        touch_rev();
    }
    unlock();
    return ok;
}

bool ls_nodes_set_fav(uint8_t net, uint64_t id, bool fav)
{
    lock();
    const int i = find_l(net, id);
    if (i >= 0) {
        if (fav) s_nodes[i].flags |= LS_NODE_F_FAV;
        else s_nodes[i].flags &= (uint8_t)~LS_NODE_F_FAV;
        touch_rev();
    }
    unlock();
    return i >= 0;
}

bool ls_nodes_clear_pos(uint8_t net, uint64_t id)
{
    lock();
    const int i = find_l(net, id);
    const bool had = i >= 0 && (s_nodes[i].flags & LS_NODE_F_POS);
    if (had) {
        s_nodes[i].flags &= (uint8_t)~(LS_NODE_F_POS | LS_NODE_F_ALT);
        touch_rev();
    }
    unlock();
    return had;
}

bool ls_nodes_forget(uint8_t net, uint64_t id)
{
    lock();
    const int i = find_l(net, id);
    if (i >= 0) { remove_at_l(i); touch_rev(); }
    unlock();
    return i >= 0;
}

void ls_nodes_clear(uint8_t net)
{
    lock();
    for (int i = s_n - 1; i >= 0; i--)
        if (!net || s_nodes[i].net == net) remove_at_l(i);
    touch_rev();
    unlock();
}

static uint32_t age_l(const ls_node_t *n, uint32_t now, int64_t mono)
{
    if (n->heard_unix && now) return now > n->heard_unix ? now - n->heard_unix : 0;
    if (n->seq) return mono > n->heard_us ? (uint32_t)((mono - n->heard_us) / 1000000) : 0;
    return UINT32_MAX;
}

uint32_t ls_nodes_age_s(const ls_node_t *n)
{
    return n ? age_l(n, s_unix(), s_mono()) : UINT32_MAX;
}

int ls_nodes_age(uint32_t max_age_s)
{
    const uint32_t now = s_unix();
    const int64_t mono = s_mono();
    int dropped = 0;
    lock();
    for (int i = s_n - 1; i >= 0; i--) {
        const ls_node_t *r = &s_nodes[i];
        if (r->flags & LS_NODE_F_FAV) continue;
        const uint32_t a = age_l(r, now, mono);
        if (a != UINT32_MAX && a > max_age_s) { remove_at_l(i); dropped++; }
    }
    if (dropped) touch_rev();
    unlock();
    return dropped;
}

static uint32_t crc32_buf(const void *buf, size_t n)
{
    const uint8_t *p = (const uint8_t *)buf;
    uint32_t c = 0xFFFFFFFFu;
    while (n--) {
        c ^= *p++;
        for (int k = 0; k < 8; k++) c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1u)));
    }
    return ~c;
}

typedef struct {
    uint32_t magic;
    uint16_t version, rec_size;
    uint32_t count, crc;
} file_hdr_t;

static void put32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }
static uint32_t get32(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

static bool sync_close(FILE *f)
{
    bool ok = fflush(f) == 0;
#ifdef ESP_PLATFORM
    if (ok) ok = fsync(fileno(f)) == 0;
#endif
    return fclose(f) == 0 && ok;
}

static bool save_io(const char *path)
{
    lock();
    const int n = s_n;
    memcpy(s_stage, s_nodes, sizeof(ls_node_t) * (size_t)n);
    const uint32_t rev = s_rev;
    unlock();
    const uint32_t now = s_unix();
    const int64_t mono = s_mono();
    for (int i = 0; i < n; i++) {
        ls_node_t *r = &s_stage[i];
        if (r->seq && !r->heard_unix && now) r->heard_unix = now - age_l(r, 0, mono);
        r->heard_us = 0;
        r->seq = 0;
    }
    uint8_t h[16];
    put32(h, FILE_MAGIC);
    h[4] = (uint8_t)FILE_VERSION; h[5] = 0;
    h[6] = (uint8_t)sizeof(ls_node_t); h[7] = (uint8_t)(sizeof(ls_node_t) >> 8);
    put32(h + 8, (uint32_t)n);
    put32(h + 12, crc32_buf(s_stage, sizeof(ls_node_t) * (size_t)n));
    char tmp[96];
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    FILE *f = fopen(tmp, "wb");
    if (!f) return false;
    bool ok = fwrite(h, 1, sizeof(h), f) == sizeof(h);
    if (ok && n) ok = fwrite(s_stage, sizeof(ls_node_t), (size_t)n, f) == (size_t)n;
    if (!sync_close(f)) ok = false;
    if (ok) {
        remove(path);
        ok = rename(tmp, path) == 0;
    }
    lock();
    if (ok && rev == s_rev) s_dirty = false;
    unlock();
    return ok;
}

bool ls_nodes_save(const char *path)
{
    if (!path) return false;
    lock_io();
    const bool ok = save_io(path);
    unlock_io();
    return ok;
}

static int read_file(const char *path, int *bad_version)
{
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    uint8_t h[16];
    int n = -1;
    if (fread(h, 1, sizeof(h), f) == sizeof(h) && get32(h) == FILE_MAGIC) {
        const unsigned ver = h[4] | (unsigned)h[5] << 8, size = h[6] | (unsigned)h[7] << 8;
        const uint32_t count = get32(h + 8);
        if (ver != FILE_VERSION || size != sizeof(ls_node_t)) *bad_version = 1;
        else if (count <= LS_NODES_MAX &&
                 fread(s_stage, sizeof(ls_node_t), count, f) == count &&
                 crc32_buf(s_stage, sizeof(ls_node_t) * count) == get32(h + 12))
            n = (int)count;
    }
    fclose(f);
    return n;
}

static int load_io(const char *path)
{
    char alt[96];
    snprintf(alt, sizeof(alt), "%s.tmp", path);
    int bad = 0;
    int n = read_file(path, &bad);
    if (bad) {
        char old[96];
        snprintf(old, sizeof(old), "%s.old", path);
        remove(old);
        rename(path, old);
        return -1;
    }
    if (n < 0) n = read_file(alt, &bad);
    if (n < 0 || bad) return -1;
    int kept = 0;
    lock();
    for (int i = 0; i < n; i++) {
        ls_node_t *r = &s_stage[i];
        r->name[sizeof(r->name) - 1] = 0;
        r->short_name[sizeof(r->short_name) - 1] = 0;
        r->heard_us = 0;
        r->seq = 0;
        r->src = LS_NODE_SRC_LOAD;
        if (r->link_net >= LS_NODE_NETS || r->link_net == r->net) { r->link_net = 0; r->link_id = 0; }
        if (!valid(r)) continue;
        restore_l(r);
        kept++;
    }
    s_rev++;
    unlock();
    return kept;
}

int ls_nodes_load(const char *path)
{
    if (!path) return -1;
    lock_io();
    const int n = load_io(path);
    unlock_io();
    if (n >= 0) ls_nodes_age(LS_NODES_MAX_AGE_S);
    return n;
}

bool ls_nodes_dirty(void) { return s_dirty; }

static bool card_ready(const char *path)
{
    char dir[96];
    snprintf(dir, sizeof(dir), "%s", path);
    char *slash = strrchr(dir, '/');
    if (!slash) return false;
    *slash = 0;
    return MKDIR(dir) == 0 || errno == EEXIST;
}

void ls_nodes_tick(int64_t now_us)
{
    if (!s_loaded) {
        if (s_load_try_us && now_us - s_load_try_us < LOAD_RETRY_US) return;
        s_load_try_us = now_us ? now_us : 1;
        if (!card_ready(LS_NODES_PATH)) return;
        ls_nodes_load(LS_NODES_PATH);
        s_loaded = true;
        s_aged_us = now_us;
        return;
    }
    if (now_us - s_aged_us > AGE_EVERY_US) {
        s_aged_us = now_us;
        ls_nodes_age(LS_NODES_MAX_AGE_S);
    }
    lock();
    const bool due = s_dirty && now_us - s_dirty_us >= SAVE_DELAY_US;
    unlock();
    if (due && !ls_nodes_save(LS_NODES_PATH)) {
        lock();
        s_dirty_us = now_us;
        unlock();
    }
}

static const char *const NET_TAG[LS_NODE_NETS] = { "--", "MC", "MT", "LW", "PT" };

const char *ls_node_net_tag(uint8_t net)
{
    return net < LS_NODE_NETS ? NET_TAG[net] : "??";
}

uint8_t ls_node_net_from_tag(const char *tag)
{
    if (!tag) return 0;
    for (uint8_t i = 1; i < LS_NODE_NETS; i++)
        if (toupper((unsigned char)tag[0]) == NET_TAG[i][0] && toupper((unsigned char)tag[1]) == NET_TAG[i][1])
            return i;
    return 0;
}

uint8_t ls_node_role_meshtastic(uint8_t r)
{
    switch (r) {
    case 2: case 3: case 4: case 11: return LS_NODE_ROLE_REPEATER;
    case 5: case 10: return LS_NODE_ROLE_TRACKER;
    case 6: return LS_NODE_ROLE_SENSOR;
    default: return LS_NODE_ROLE_CLIENT;
    }
}

uint64_t ls_node_id_from_hex(const char *hex)
{
    uint64_t v = 0;
    if (!hex) return 0;
    if (*hex == '!') hex++;
    for (int i = 0; i < 16 && hex[i]; i++) {
        const int c = tolower((unsigned char)hex[i]);
        const int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
        if (d < 0) return 0;
        v = v << 4 | (uint64_t)d;
    }
    return v;
}

uint64_t ls_node_id_from_name(const char *s)
{
    uint64_t h = 1469598103934665603ull;
    for (; s && *s; s++) h = (h ^ (uint8_t)toupper((unsigned char)*s)) * 1099511628211ull;
    return h ? h : 1;
}
