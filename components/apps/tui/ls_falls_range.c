#include "ls_falls_range.h"

#include <stdio.h>
#include <string.h>

#include "esp_attr.h"
#ifdef ESP_PLATFORM
#include "ls_nvs_safe.h"
#include "nvs.h"
#endif

#define VERSION 1
static EXT_RAM_BSS_ATTR ls_fr_store_t s_store, s_saved;
static bool s_read;

bool ls_fr_check(ls_fr_store_t *s, size_t bytes)
{
    bool ok = bytes == sizeof(*s) && s->version == VERSION && s->count <= LS_FR_SAVED;
    for (int i = 0; ok && i < s->count; i++) {
        s->range[i].name[LS_FR_NAME - 1] = 0;
        ok = s->range[i].lo && s->range[i].lo < s->range[i].hi;
    }
    for (int i = 0; ok && i < LS_FR_BANDS; i++) s->app[i][sizeof(s->app[i]) - 1] = 0;
    if (!ok) { memset(s, 0, sizeof(*s)); s->version = VERSION; }
    return ok;
}

#ifdef ESP_PLATFORM
static esp_err_t job(void *write)
{
    nvs_handle_t h;
    esp_err_t e = nvs_open("falls", write ? NVS_READWRITE : NVS_READONLY, &h);
    if (e) return e;
    size_t n = sizeof(s_store);
    if (write) {
        e = nvs_set_blob(h, "v1", &s_saved, n);
        if (!e) e = nvs_commit(h);
    } else {
        e = nvs_get_blob(h, "v1", &s_saved, &n);
        if (!e && n != sizeof(s_store)) e = ESP_ERR_INVALID_SIZE;
    }
    nvs_close(h);
    return e;
}
#endif

ls_fr_store_t *ls_fr_store(void)
{
    if (!s_read) {
        s_read = true;
        size_t got = 0;
#ifdef ESP_PLATFORM
        if (!ls_nvs_run(job, NULL, 0)) got = sizeof(s_store);
#endif
        ls_fr_check(&s_saved, got);
        s_store = s_saved;
    }
    return &s_store;
}

bool ls_fr_save(void)
{
    if (!s_read || !memcmp(&s_store, &s_saved, sizeof(s_store))) return true;
#ifdef ESP_PLATFORM
    const ls_fr_store_t before = s_saved;
    s_saved = s_store;
    if (ls_nvs_run(job, &s_saved, 0)) { s_saved = before; return false; }
#else
    s_saved = s_store;
#endif
    return true;
}

bool ls_fr_add(ls_fr_store_t *s, uint32_t lo, uint32_t hi, const char *name)
{
    if (!ls_fr_order(&lo, &hi)) return false;
    int at = s->count;
    /* The same range again takes the new name; it is not a second line. */
    for (int i = 0; i < s->count; i++) if (s->range[i].lo == lo && s->range[i].hi == hi) at = i;
    if (at >= LS_FR_SAVED) return false;
    ls_fr_range_t *r = &s->range[at];
    memset(r, 0, sizeof(*r));
    r->lo = lo;
    r->hi = hi;
    if (name && name[0]) snprintf(r->name, sizeof(r->name), "%s", name);
    else ls_fr_text(lo, hi, r->name, sizeof(r->name));
    if (at == s->count) s->count++;
    return true;
}

bool ls_fr_delete(ls_fr_store_t *s, int i)
{
    if (i < 0 || i >= s->count) return false;
    memmove(&s->range[i], &s->range[i + 1], sizeof(s->range[0]) * (size_t)(s->count - i - 1));
    s->count--;
    memset(&s->range[s->count], 0, sizeof(s->range[0]));
    return true;
}

bool ls_fr_parse(const char *p, uint32_t *hz)
{
    /* Kilohertz stay in integers: a float puts 851.0125 twelve hertz high. */
    uint64_t v = 0;
    int places = -1;
    bool digit = false;
    for (; *p; p++) {
        if (*p == '.') { if (places >= 0) return false; places = 0; continue; }
        if (*p < '0' || *p > '9') return false;
        digit = true;
        if (places >= 0 && ++places > 6) return false;
        v = v * 10 + (unsigned)(*p - '0');
        if (v > 6000000000ull) return false;
    }
    if (!digit) return false;
    for (int i = places < 0 ? 0 : places; i < 6; i++) v *= 10;
    if (!v || v > UINT32_MAX) return false;
    *hz = (uint32_t)v;
    return true;
}

bool ls_fr_order(uint32_t *a, uint32_t *b)
{
    if (*a > *b) { const uint32_t t = *a; *a = *b; *b = t; }
    return *a != *b;
}

static int trim(char *t, int least)
{
    char *dot = strchr(t, '.');
    int n = (int)strlen(t);
    while (dot && n > 0 && t[n - 1] == '0' && &t[n - 1] - dot > least) t[--n] = 0;
    if (dot && t[n - 1] == '.') t[--n] = 0;
    return n;
}

void ls_fr_text(uint32_t lo, uint32_t hi, char *out, size_t n)
{
    char a[16], b[16];
    snprintf(a, sizeof(a), "%u.%03u", (unsigned)(lo / 1000000), (unsigned)(lo % 1000000 / 1000));
    snprintf(b, sizeof(b), "%u.%03u", (unsigned)(hi / 1000000), (unsigned)(hi % 1000000 / 1000));
    trim(a, 0);
    trim(b, 0);
    snprintf(out, n, "%s-%s", a, b);
}

/* For a key with room for `max` characters: decimals go before digits do. */
void ls_fr_short(uint32_t lo, uint32_t hi, int max, char *out, size_t n)
{
    ls_fr_text(lo, hi, out, n);
    if ((int)strlen(out) <= max) return;
    char a[16], b[16];
    const uint32_t l = (lo + 50000) / 100000, h = (hi + 50000) / 100000;
    snprintf(a, sizeof(a), "%u.%u", (unsigned)(l / 10), (unsigned)(l % 10));
    snprintf(b, sizeof(b), "%u.%u", (unsigned)(h / 10), (unsigned)(h % 10));
    trim(a, 0);
    trim(b, 0);
    snprintf(out, n, "%s-%s", a, b);
    if ((int)strlen(out) > max) snprintf(out, n, "%u-%u", (unsigned)((lo + 500000) / 1000000), (unsigned)((hi + 500000) / 1000000));
}

void ls_fr_mhz(uint32_t hz, char *out, size_t n)
{
    snprintf(out, n, "%u.%04u", (unsigned)(hz / 1000000), (unsigned)(hz % 1000000 / 100));
}

void ls_fr_span(uint32_t hz, char *out, size_t n)
{
    char t[16];
    const bool mhz = hz >= 1000000;
    const uint32_t unit = mhz ? 1000000 : 1000;
    snprintf(t, sizeof(t), "%u.%02u", (unsigned)(hz / unit), (unsigned)(hz % unit / (unit / 100)));
    trim(t, 0);
    snprintf(out, n, "%s %s", t, mhz ? "MHz" : "kHz");
}

int ls_fr_band_of(uint32_t hz)
{
    /* Where what is sent there changes, in MHz. */
    static const uint16_t TOP[LS_FR_BANDS - 1] = { 30, 88, 108, 137, 174, 300, 348, 406, 440, 512, 806, 902, 960, 1300, 2300 };
    int i = 0;
    while (i < LS_FR_BANDS - 1 && hz >= TOP[i] * 1000000u) i++;
    return i;
}
