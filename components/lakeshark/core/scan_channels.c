#include "ls_mem_plain.h"
#include "scan_channels.h"
#include "esp_log.h"
#include "nvs_flash.h"
#include "nvs.h"
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "ls_nvs_safe.h"
#include "scan_sd_store.h"
#include <stdio.h>
#include <string.h>
#include <strings.h>

static const char  *TAG    = "scanch";
static const char  *NS     = "sdr-tool";
static const char  *BLOBK  = "scanlist";

static EXT_RAM_BSS_ATTR scan_channel_t s_ch[SCAN_MAX_CHANNELS];
LS_PLAIN_STATIC(s_ch);
static int            s_count = 0;
static nvs_handle_t   s_nvs   = 0;
static bool           s_ok    = false;

/* Room for one load or save, 590 KB at the most: held only while it runs. */
static void *scratch(size_t bytes)
{
    void *p = heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!p) ESP_LOGE(TAG, "no memory for the channel list (%u bytes)", (unsigned)bytes);
    return p;
}

void scan_channels_init(void)
{
    s_count = 0;
    memset(s_ch, 0, sizeof(s_ch));

    if (nvs_open(NS, NVS_READWRITE, &s_nvs) != ESP_OK) {
        ESP_LOGW(TAG, "nvs_open failed");
        return;
    }
    s_ok = true;

    int sd_count = scan_sd_read("active", s_ch);
    if (sd_count >= 0) { s_count = sd_count; ESP_LOGI(TAG, "loaded %d channels from SD", s_count); return; }
    size_t sz = 0;
    scan_store_hdr_t hdr;
    uint8_t *blob = nvs_get_blob(s_nvs, BLOBK, NULL, &sz) == ESP_OK && sz >= sizeof(hdr) ? scratch(sz) : NULL;
    bool ok = blob && nvs_get_blob(s_nvs, BLOBK, blob, &sz) == ESP_OK && sz >= sizeof(hdr);
    if (ok) memcpy(&hdr, blob, sizeof(hdr));
    if (ok && hdr.magic == SCANLIST_MAGIC && (hdr.ver == SCANLIST_VER || hdr.ver == 1) &&
        hdr.build == SCANLIST_BUILD) {
        size_t stride = hdr.ver == 1 ? 24 : sizeof(scan_channel_t);
        int navail = (int)((sz - sizeof(hdr)) / stride);
        int n = hdr.count;
        if (n > navail)           n = navail;
        if (n > SCAN_MAX_CHANNELS) n = SCAN_MAX_CHANNELS;
        if (n < 0)                n = 0;
        s_count = n;
        for (int i = 0; i < n; ++i) {
            memcpy(&s_ch[i], blob + sizeof(hdr) + (size_t)i * stride, stride);
            s_ch[i].name[SCAN_NAME_LEN - 1] = 0;
        }
        ESP_LOGI(TAG, "loaded %d channels", s_count);
    } else {
        ESP_LOGI(TAG, "no stored channel list");
    }
    heap_caps_free(blob);
}

int scan_channels_count(void) { return s_count; }

const scan_channel_t *scan_channel_get(int idx)
{
    if (idx < 0 || idx >= s_count) return NULL;
    return &s_ch[idx];
}

/**/
/* Every mutator below ends in scan_channels_save(), which is one nvs_set_blob
   plus one nvs_commit. That is right for hand editing - one edit, one commit,
   nothing lost if the board dies - and wrong for a bulk push, where an N
   channel import costs N erase/write cycles to store a list that only has to
   land once. Batching makes save() defer instead of skip: the writes still
   happen, they just coalesce into a single commit at batch_end. */
static int  s_batch = 0;
static bool s_dirty = false;

static bool save_on_worker(void)
{
    if (scan_sd_available()) return scan_sd_write("active", s_ch, s_count);
    if (!s_ok || s_count > SCAN_FLASH_CHANNELS) return false;
    scan_store_hdr_t hdr = {
        .magic = SCANLIST_MAGIC,
        .ver   = SCANLIST_VER,
        .count = (uint16_t)s_count,
        .build = SCANLIST_BUILD,
    };
    size_t nbytes = (size_t)s_count * sizeof(scan_channel_t);
    uint8_t *blob = scratch(sizeof(hdr) + nbytes);
    if (!blob) return false;
    memcpy(blob, &hdr, sizeof(hdr));
    memcpy(blob + sizeof(hdr), s_ch, nbytes);
    esp_err_t err = nvs_set_blob(s_nvs, BLOBK, blob, sizeof(hdr) + nbytes);
    heap_caps_free(blob);
    if (err != ESP_OK) { ESP_LOGW(TAG, "save blob: %d", err); return false; }
    return nvs_commit(s_nvs) == ESP_OK;
}

static esp_err_t save_job(void *unused)
{
    (void)unused;
    return save_on_worker() ? ESP_OK : ESP_FAIL;
}
static bool save_now(void) { return ls_nvs_call(save_job, NULL, 0) == ESP_OK; }

/**/
bool scan_channels_save(void)
{
    if (s_batch > 0) { s_dirty = true; return true; }
    return save_now();
}

/**/
void scan_channels_batch_begin(void)
{
    s_batch++;
}

/**/
bool scan_channels_batch_end(void)
{
    if (s_batch > 0) s_batch--;
    if (s_batch > 0) return true;          /* nested - the outermost commits */
    if (!s_dirty)    return true;          /* nothing changed, nothing to write */
    s_dirty = false;
    return save_now();
}

/**/
bool scan_channels_batching(void) { return s_batch > 0; }

typedef struct { const uint8_t *blob; size_t len; } replace_t;
static esp_err_t replace_job(void *arg)
{
    const replace_t *r = arg;
    if (nvs_set_blob(s_nvs, BLOBK, r->blob, r->len) != ESP_OK) return ESP_FAIL;
    return nvs_commit(s_nvs);
}

bool scan_channels_replace(const scan_channel_t *channels, int count)
{
    if (!s_ok || s_batch || !channels || count < 1 || count > SCAN_MAX_CHANNELS) return false;
    for (int i = 0; i < count; ++i) {
        const scan_channel_t *c = &channels[i];
        if (!memchr(c->name, 0, sizeof(c->name)) || !c->name[0] ||
            c->freq_hz < 1000000 || c->freq_hz > 2000000000 ||
            c->mode > SCAN_MODE_WFM || c->zone >= SCAN_MAX_ZONES ||
            c->lat_e7 < -900000000 || c->lat_e7 > 900000000 ||
            c->lon_e7 < -1800000000 || c->lon_e7 > 1800000000 || c->radius_m > 500000)
            return false;
    }
    scan_store_hdr_t hdr = {SCANLIST_MAGIC, SCANLIST_VER, (uint16_t)count, SCANLIST_BUILD};
    if (scan_sd_available()) {
        if (!scan_sd_write("active", channels, count)) return false;
    } else {
        /* The SD app worker calls this with a PSRAM stack: flash goes through ls_nvs_call. */
        size_t len = sizeof(hdr) + (size_t)count * sizeof(*channels);
        uint8_t *blob = count <= SCAN_FLASH_CHANNELS ? scratch(len) : NULL;
        if (!blob) return false;
        memcpy(blob, &hdr, sizeof(hdr));
        memcpy(blob + sizeof(hdr), channels, len - sizeof(hdr));
        replace_t r = { blob, len };
        const bool ok = ls_nvs_call(replace_job, &r, 0) == ESP_OK;
        heap_caps_free(blob);
        if (!ok) return false;
    }
    s_count = 0;
    memcpy(s_ch, channels, (size_t)count * sizeof(*channels));
    s_count = count;
    return true;
}

int scan_channel_add(const char *name, uint32_t freq_hz, scan_mode_t mode, uint8_t zone)
{
    if (s_count >= SCAN_MAX_CHANNELS) return -1;
    if (freq_hz < 1000000UL || freq_hz > 2000000000UL) return -1;
    if (mode > SCAN_MODE_WFM) return -1;
    if (zone >= SCAN_MAX_ZONES) zone = 0;

    scan_channel_t *c = &s_ch[s_count];
    memset(c, 0, sizeof(*c));
    if (name && *name) {
        strncpy(c->name, name, SCAN_NAME_LEN - 1);
        c->name[SCAN_NAME_LEN - 1] = 0;
    } else {
        snprintf(c->name, SCAN_NAME_LEN, "CH%d", s_count + 1);
    }
    c->freq_hz = freq_hz;
    c->mode    = (uint8_t)mode;
    c->zone    = zone;
    c->flags   = SCAN_FLAG_ENABLED;

    int idx = s_count++;
    scan_channels_save();
    return idx;
}

bool scan_channel_remove(int idx)
{
    if (idx < 0 || idx >= s_count) return false;
    for (int i = idx; i < s_count - 1; i++) s_ch[i] = s_ch[i + 1];
    s_count--;
    memset(&s_ch[s_count], 0, sizeof(s_ch[s_count]));
    scan_channels_save();
    return true;
}

static bool set_flag(int idx, uint8_t flag, bool on)
{
    if (idx < 0 || idx >= s_count) return false;
    if (on) s_ch[idx].flags |=  flag;
    else    s_ch[idx].flags &= ~flag;
    scan_channels_save();
    return true;
}

bool scan_channel_set_lockout(int idx, bool on)  { return set_flag(idx, SCAN_FLAG_LOCKOUT,  on); }
bool scan_channel_set_priority(int idx, bool on) { return set_flag(idx, SCAN_FLAG_PRIORITY, on); }
bool scan_channel_set_enabled(int idx, bool on)  { return set_flag(idx, SCAN_FLAG_ENABLED,  on); }

/**/
bool scan_channel_set_name(int idx, const char *name)
{
    if (idx < 0 || idx >= s_count) return false;
    if (!name || !*name) return false;
    strncpy(s_ch[idx].name, name, SCAN_NAME_LEN - 1);
    s_ch[idx].name[SCAN_NAME_LEN - 1] = 0;
    scan_channels_save();
    return true;
}

bool scan_channel_set_tone(int idx, uint16_t selection)
{
    if (idx < 0 || idx >= s_count || selection > 258 || s_ch[idx].mode != SCAN_MODE_NFM)
        return false;
    s_ch[idx].rsv = (uint8_t)selection;
    s_ch[idx].flags = (s_ch[idx].flags & ~SCAN_FLAG_TONE_HIGH) |
                     (selection & 256 ? SCAN_FLAG_TONE_HIGH : 0);
    return scan_channels_save();
}

/**/
int scan_channel_find_freq(uint32_t freq_hz)
{
    for (int i = 0; i < s_count; i++)
        if (s_ch[i].freq_hz == freq_hz) return i;
    return -1;
}

/**/
/* Dedup is PER ZONE, not per frequency. Zones are separate banks - the same
   frequency legitimately appears in two of them (a travel channel carried in
   both the home and the trip zone), and a global match would silently refuse
   the second one. Within one zone a repeat is always a duplicate. */
int scan_channel_find_freq_zone(uint32_t freq_hz, uint8_t zone)
{
    for (int i = 0; i < s_count; i++)
        if (s_ch[i].freq_hz == freq_hz && s_ch[i].zone == zone) return i;
    return -1;
}

void scan_channels_clear(void)
{
    s_count = 0;
    memset(s_ch, 0, sizeof(s_ch));
    scan_channels_save();
}

const char *scan_mode_name(uint8_t mode)
{
    switch (mode) {
        case SCAN_MODE_P25: return "P25";
        case SCAN_MODE_NFM: return "NFM";
        case SCAN_MODE_WFM: return "WFM";
        default:            return "?";
    }
}

int scan_mode_parse(const char *s)
{
    if (!s) return -1;
    if (!strcasecmp(s, "p25")) return SCAN_MODE_P25;
    if (!strcasecmp(s, "nfm") || !strcasecmp(s, "fm")) return SCAN_MODE_NFM;
    if (!strcasecmp(s, "wfm")) return SCAN_MODE_WFM;
    return -1;
}

static esp_err_t save_profile_job(void *name)
{
    return scan_sd_write((const char *)name, s_ch, s_count) ? ESP_OK : ESP_FAIL;
}
bool scan_channels_save_profile(const char *name)
{
    return scan_sd_name(name) && strcasecmp(name, "active") &&
           ls_nvs_call(save_profile_job, (void *)name, 0) == ESP_OK;
}
static esp_err_t load_profile_job(void *name)
{
    scan_channel_t *rows = scratch(sizeof(s_ch));
    if (!rows) return ESP_ERR_NO_MEM;
    int count = scan_sd_read((const char *)name, rows);
    /* Persist before publishing the replacement. */
    const bool ok = count >= 1 && scan_sd_write("active", rows, count);
    if (ok) {
        s_count = 0;
        memcpy(s_ch, rows, (size_t)count * sizeof(*s_ch));
        s_count = count;
    }
    heap_caps_free(rows);
    return ok ? ESP_OK : ESP_FAIL;
}
bool scan_channels_load_profile(const char *name)
{
    return scan_sd_name(name) && ls_nvs_call(load_profile_job, (void *)name, 0) == ESP_OK;
}
