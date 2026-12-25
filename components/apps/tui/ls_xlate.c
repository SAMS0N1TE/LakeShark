#include "ls_xlate.h"
#include "xlate/mt_xlate_api.h"

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdbool.h>
#include <string.h>

#ifdef ESP_PLATFORM
#include "sdkconfig.h"
#endif
#if defined(ESP_PLATFORM) && defined(CONFIG_LS_APP_MODULES) && CONFIG_LS_APP_MODULES && __has_include("ls_mod_config.h")
#include "ls_mod_config.h"
#endif

#if defined(LS_MOD_HAS_XLATE)
#define XL_MODULE 1
#endif

#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
static portMUX_TYPE s_init_mux = portMUX_INITIALIZER_UNLOCKED;
static SemaphoreHandle_t s_mtx;
static void lock(void)
{
    if (!s_mtx) {
        SemaphoreHandle_t m = xSemaphoreCreateMutex();
        portENTER_CRITICAL(&s_init_mux);
        if (!s_mtx) { s_mtx = m; m = NULL; }
        portEXIT_CRITICAL(&s_init_mux);
        if (m) vSemaphoreDelete(m);
    }
    xSemaphoreTake(s_mtx, portMAX_DELAY);
}
static void unlock(void) { xSemaphoreGive(s_mtx); }
#define XL_ALLOC(n) heap_caps_malloc((n), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
#define XL_FREE(p) heap_caps_free(p)
#else
static void lock(void) {}
static void unlock(void) {}
#define XL_ALLOC(n) malloc(n)
#define XL_FREE(p) free(p)
#endif

static const mt_xlate_api_t *volatile s_api;
static void *s_data[MT_LANG_COUNT];
static size_t s_len[MT_LANG_COUNT];
static unsigned char s_bound[MT_LANG_COUNT];

static void bind_locked(const mt_xlate_api_t *a)
{
    for (int l = MT_LANG_FIRST_CARD; l < MT_LANG_COUNT; l++)
        if (s_data[l] && !s_bound[l])
            s_bound[l] = a->lang_attach((mt_lang_t)l, s_data[l], s_len[l]) == 0;
}

#if defined(XL_MODULE)
#include <stdatomic.h>
#include "ls_mod.h"
#include "ls_task_reap.h"
static atomic_int s_loading;
static uint32_t s_retry_ms;
static uint32_t s_used_ms;
static uint32_t now_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000); }
static void load_task(void *arg)
{
    (void)arg;
    const mt_xlate_api_t *(*f)(void) = (const mt_xlate_api_t *(*)(void))ls_mod_sym("xlate", "mt_xlate_api", true);
    const mt_xlate_api_t *a = f ? f() : NULL;
    if (a) {
        lock();
        bind_locked(a);
        s_api = a;
        unlock();
    } else {
        s_retry_ms = now_ms() + 30000u;
    }
    atomic_store(&s_loading, 0);
#if defined(CONFIG_SPIRAM_ALLOW_STACK_EXTERNAL_MEMORY) && CONFIG_SPIRAM_ALLOW_STACK_EXTERNAL_MEMORY
    ls_task_retire_self();
#else
    vTaskDelete(NULL);
#endif
}
static const mt_xlate_api_t *api(void)
{
    const mt_xlate_api_t *have = s_api;
    s_used_ms = now_ms();
    if (have)
        return have;
    if (s_retry_ms && (int32_t)(now_ms() - s_retry_ms) < 0)
        return NULL;
    int idle = 0;
    if (!atomic_compare_exchange_strong(&s_loading, &idle, 1))
        return NULL;
#if defined(CONFIG_SPIRAM_ALLOW_STACK_EXTERNAL_MEMORY) && CONFIG_SPIRAM_ALLOW_STACK_EXTERNAL_MEMORY
    const BaseType_t ok = xTaskCreateWithCaps(load_task, "xlate_load", 6144, NULL, 1, NULL,
                                              MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
    const BaseType_t ok = xTaskCreate(load_task, "xlate_load", 6144, NULL, 1, NULL);
#endif
    if (ok != pdPASS)
        atomic_store(&s_loading, 0);
    return NULL;
}
#else
static const mt_xlate_api_t *api(void)
{
    if (!s_api) {
        lock();
        bind_locked(mt_xlate_api());
        s_api = mt_xlate_api();
        unlock();
    }
    return s_api;
}
#endif

int lap_xlate_ready(void) { return api() ? 1 : 0; }

static volatile unsigned s_want, s_missing;
static void load_card(void)
{
    static const char *const AT[] = { "/sdcard/meshtastic/lang/%s.bin", "/sdcard/meshtastic/lang-%s.bin" };
    while (s_want) {
        int l = MT_LANG_FIRST_CARD;
        while (l < MT_LANG_COUNT && !(s_want & MT_LANG_BIT(l))) l++;
        if (l == MT_LANG_COUNT) { s_want = 0; break; }
        bool got = false;
        for (unsigned k = 0; k < 2 && !got; k++) {
            char path[64];
            snprintf(path, sizeof(path), AT[k], mt_lang_code((mt_lang_t)l));
            FILE *f = fopen(path, "rb");
            if (!f) continue;
            fseek(f, 0, SEEK_END);
            const long n = ftell(f);
            void *b = n > 127 && n <= 1024 * 1024 ? XL_ALLOC((size_t)n) : NULL;
            rewind(f);
            if (b && fread(b, 1, (size_t)n, f) == (size_t)n) got = lap_xlate_lang_attach(l, b, (size_t)n) == 0;
            if (b) XL_FREE(b);
            fclose(f);
        }
        if (got) s_missing &= ~MT_LANG_BIT(l); else s_missing |= MT_LANG_BIT(l);
        s_want &= ~MT_LANG_BIT(l);
    }
}

#if defined(ESP_PLATFORM) && defined(CONFIG_SPIRAM_ALLOW_STACK_EXTERNAL_MEMORY) && CONFIG_SPIRAM_ALLOW_STACK_EXTERNAL_MEMORY
#include "ls_task_reap.h"
static volatile bool s_reading;
static void card_task(void *arg)
{
    (void)arg;
    load_card();
    s_reading = false;
    ls_task_retire_self();
}
void lap_xlate_load(int lang)
{
    if (lang < MT_LANG_FIRST_CARD || lang >= MT_LANG_COUNT) return;
    s_want |= MT_LANG_BIT(lang);
    if (s_reading) return;
    s_reading = true;
    if (xTaskCreateWithCaps(card_task, "xlate_card", 6144, NULL, 1, NULL, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) s_reading = false;
}
#else
void lap_xlate_load(int lang)
{
    if (lang < MT_LANG_FIRST_CARD || lang >= MT_LANG_COUNT) return;
    s_want |= MT_LANG_BIT(lang);
    load_card();
}
#endif
int lap_xlate_loading(int lang) { return (s_want & MT_LANG_BIT(lang)) != 0; }
int lap_xlate_missing(int lang) { return (s_missing & MT_LANG_BIT(lang)) != 0; }

int lap_xlate_detect(const char *utf8, unsigned langs, int *conf)
{
    const mt_xlate_api_t *a = api();
    int c = 0, l = 0;
    if (a && utf8) {
        lock();
        l = a->detect_in(utf8, langs, &c);
        unlock();
    }
    if (conf)
        *conf = c;
    return l;
}

int lap_xlate_gist(const char *utf8, unsigned langs, char *out, size_t cap, int *lang)
{
    const mt_xlate_api_t *a = api();
    mt_lang_t l = MT_LANG_UNKNOWN;
    int n = 0;
    if (out && cap)
        out[0] = 0;
    if (a && utf8 && out && cap) {
        lock();
        n = a->incoming_in(utf8, langs, out, cap, &l);
        unlock();
    }
    if (lang)
        *lang = l;
    return n;
}

int lap_xlate_to_en(int lang, const char *utf8, char *out, size_t cap)
{
    const mt_xlate_api_t *a = api();
    int n = 0;
    if (out && cap)
        out[0] = 0;
    if (a && utf8 && out && cap && lang > MT_LANG_EN && lang < MT_LANG_COUNT) {
        lock();
        n = a->to_en((mt_lang_t)lang, utf8, out, cap);
        unlock();
    }
    return n;
}

int lap_xlate_lang_attach(int lang, const void *data, size_t len)
{
    if (lang < MT_LANG_FIRST_CARD || lang >= MT_LANG_COUNT || !data || len < 128 || len > 1024u * 1024u)
        return -1;
    void *copy = XL_ALLOC(len);
    if (!copy)
        return -11;
    memcpy(copy, data, len);
    const mt_xlate_api_t *a = api();
    void *old = copy;
    lock();
    const int r = a ? a->lang_attach((mt_lang_t)lang, copy, len) : 0;
    if (r == 0) {
        old = s_data[lang];
        s_data[lang] = copy;
        s_len[lang] = len;
        s_bound[lang] = a != NULL;
    }
    unlock();
    if (old)
        XL_FREE(old);
    return r;
}

void lap_xlate_lang_detach(int lang)
{
    if (lang < MT_LANG_FIRST_CARD || lang >= MT_LANG_COUNT)
        return;
    const mt_xlate_api_t *a = s_api;
    lock();
    if (a && s_bound[lang])
        a->lang_detach((mt_lang_t)lang);
    void *old = s_data[lang];
    s_data[lang] = NULL;
    s_len[lang] = 0;
    s_bound[lang] = 0;
    unlock();
    if (old)
        XL_FREE(old);
}

int lap_xlate_lang_ready(int lang)
{
    const mt_xlate_api_t *a = api();
    if (!a || lang <= MT_LANG_EN || lang >= MT_LANG_COUNT)
        return 0;
    lock();
    const int r = a->lang_ready((mt_lang_t)lang);
    unlock();
    return r;
}

int lap_xlate_screen(const char *utf8, int lang, char *out, size_t cap)
{
    const mt_xlate_api_t *a = api();
    if (!out || !cap)
        return 0;
    if (!utf8) {
        out[0] = 0;
        return 0;
    }
    if (!a) {
        snprintf(out, cap, "%s", utf8);
        return (int)strlen(out);
    }
    lock();
    const int n = a->screen(utf8, (mt_lang_t)lang, out, cap);
    unlock();
    return n;
}

int lap_xlate_needs_screen(const char *utf8)
{
    const mt_xlate_api_t *a = api();
    return a && utf8 ? a->needs_screen(utf8) : 0;
}

int lap_xlate_phrase_count(void)
{
    const mt_xlate_api_t *a = api();
    return a ? a->phrase_count() : 0;
}

const char *lap_xlate_phrase(int i, int lang)
{
    const mt_xlate_api_t *a = api();
    return a ? a->phrase_in(i, (mt_lang_t)lang) : "";
}

const char *lap_xlate_phrase_category(int i)
{
    const mt_xlate_api_t *a = api();
    return a ? a->phrase(i).category : "";
}

int lap_xlate_category_count(void)
{
    const mt_xlate_api_t *a = api();
    return a ? a->category_count() : 0;
}

const char *lap_xlate_category(int c)
{
    const mt_xlate_api_t *a = api();
    return a ? a->category(c) : "";
}

const char *lap_xlate_lang_code(int lang) { return mt_lang_code((mt_lang_t)lang); }
const char *lap_xlate_lang_name(int lang) { return mt_lang_name((mt_lang_t)lang); }
int lap_xlate_lang_from_code(const char *code) { return (int)mt_lang_from_code(code); }

/* The translator is about to leave memory (ls_mod.c, xlate/mt_xlate_api.c).
   False when it was asked for something in the last minute. */
bool ls_xlate_let_go(void)
{
    lock();
#if defined(XL_MODULE)
    const bool idle = now_ms() - s_used_ms > 60000u;
#else
    const bool idle = true;
#endif
    if (idle) {
        s_api = NULL;
        memset(s_bound, 0, sizeof(s_bound));    /* the languages are attached again with the next one */
    }
    unlock();
    return idle;
}
