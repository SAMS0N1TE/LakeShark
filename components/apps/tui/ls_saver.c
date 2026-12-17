/* The screensaver. See ls_saver.h. */

#include "ls_saver.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ls_app.h"
#include "ls_i18n.h"
#include "ls_tui_screen.h"

#ifdef ESP_PLATFORM
#include "esp_console.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "core/settings.h"
#include "core/display_ctl.h"
#include "ls_lap.h"
#endif

#define SAVER_MAX 16

/* The choice is kept as a hash of the app's id: NVS here holds numbers. */
static uint32_t id_hash(const char *id)
{
    uint32_t h = 2166136261u;
    while (id && *id) h = (h ^ (uint8_t)*id++) * 16777619u;
    return h | 1u;
}

static const int AFTER_STEPS[] = { 15, 30, 60, 120, 300, 600, 900, 1800, 3600 };
#define N_AFTER ((int)(sizeof(AFTER_STEPS) / sizeof(AFTER_STEPS[0])))

static bool     s_loaded;
static uint32_t s_hash;          /* 0: none */
static int      s_after = 300;

enum { RUN_NONE, RUN_IDLE, RUN_PREVIEW };
static int      s_run;
static int      s_return;        /* the screen to go back to, -1 HOME */
static char     s_id[32];        /* the app running as the screensaver */
static int64_t  s_until_us;      /* RUN_IDLE: when the screen goes dark, 0 never */
static int64_t  s_open_us;
static int64_t  s_next_us;
static int64_t  s_closed_us;    /* when it last closed: a full wait again before the next */

/* Console requests, taken by the UI task on its next tick. */
static volatile int s_req_now;   /* 1: open the screensaver now */

#ifdef ESP_PLATFORM
static int64_t now_us(void) { return esp_timer_get_time(); }
static void load(void)
{
    s_hash  = settings_get_saver();
    s_after = settings_get_saver_after();
}
static void save_hash(void)  { settings_set_saver(s_hash); }
static void save_after(void) { settings_set_saver_after(s_after); }

/* Installed apps that say they are screensavers, in catalog order. */
static int savers(const char *ids[SAVER_MAX], const char *names[SAVER_MAX])
{
    int n = 0;
    for (int i = 0; n < SAVER_MAX; i++) {
        const ls_lap_info_t *a = ls_lap_at(i);
        if (!a) break;
        if (!a->installed || !a->saver) continue;
        ids[n] = a->manifest.id;
        names[n] = a->manifest.name;
        n++;
    }
    return n;
}
static unsigned idle_s(void) { return display_ctl_idle_s(); }
static bool dark_now(void) { return display_ctl_off(); }
static int dark_after(void) { return display_ctl_dark_after_s(); }
static void go_dark(void) { display_ctl_set_off(true); }
#else
/* The bench: RAM only, and no card apps. */
static int64_t s_host_us;
static int64_t now_us(void) { return s_host_us += 250000; }
static void load(void) {}
static void save_hash(void) {}
static void save_after(void) {}
static int savers(const char *ids[SAVER_MAX], const char *names[SAVER_MAX])
{
    (void)ids; (void)names;
    return 0;
}
static unsigned idle_s(void) { return 0; }
static bool dark_now(void) { return false; }
static int dark_after(void) { return 0; }
static void go_dark(void) {}
#endif

static void ensure(void)
{
    if (s_loaded) return;
    s_loaded = true;
    load();
}

/* The chosen app's place in the list, -1 when none or not installed. */
static int chosen(const char *ids[SAVER_MAX], int n)
{
    if (!s_hash) return -1;
    for (int i = 0; i < n; i++)
        if (id_hash(ids[i]) == s_hash) return i;
    return -1;
}

static const char *chosen_id(void)
{
    const char *ids[SAVER_MAX], *names[SAVER_MAX];
    const int n = savers(ids, names);
    const int c = chosen(ids, n);
    return c >= 0 ? ids[c] : NULL;
}

static bool open_saver(int how)
{
    const char *id = chosen_id();
    if (!id) return false;
#ifdef ESP_PLATFORM
    /* Never open onto a question nobody is there to answer. A preview is
       opened anyway: the owner is at the screen and can answer it. */
    if (!ls_lap_unattended_ok(id)) {
        static uint32_t told;
        if (told != s_hash) {
            told = s_hash;
            printf("saver: %s would ask first; open it once from HOME\n", id);
        }
        if (how == RUN_IDLE) {
            s_closed_us = now_us();     /* a full wait before the next try */
            return false;
        }
    }
#endif
    const int cur = ls_tui_screen_current();
    snprintf(s_id, sizeof(s_id), "%s", id);
    if (!ls_app_open_id(id)) { s_id[0] = 0; return false; }
    s_run = how;
    s_return = cur > 0 ? cur : -1;
    s_open_us = now_us();
    s_until_us = 0;
    if (how == RUN_IDLE) {
        /* The dark it would have reached without the app: the app keeps the
           board awake, so the clock is kept here. */
        const int dark = dark_after();
        const unsigned idle = idle_s();
        if (dark > 0) s_until_us = s_open_us + (int64_t)(dark > (int)idle ? dark - (int)idle : 1) * 1000000;
    }
    printf("saver: %s %s\n", how == RUN_PREVIEW ? "preview" : "open", s_id);
    return true;
}

void ls_saver_tick(void)
{
    const int64_t now = now_us();
    if (now < s_next_us && !s_req_now) return;
    s_next_us = now + 250000;
    ensure();

    const int cur = ls_tui_screen_current();
    if (s_run != RUN_NONE) {
        const ls_app_t *a = ls_app_current();
        /* Give the opening a moment before asking whether it is still up. */
        if (now - s_open_us < 1000000) return;
        if (!a || strcmp(a->id, s_id)) {
            /* Closed: a touch or a key in the app, which lands on HOME. */
            const int back = s_return;
            s_run = RUN_NONE;
            s_id[0] = 0;
            s_closed_us = now;
            if (cur == 0 && back > 0) ls_tui_screen_show(back);
            return;
        }
        if (s_run == RUN_IDLE && s_until_us && now >= s_until_us) {
            s_run = RUN_NONE;
            s_id[0] = 0;
            s_closed_us = now;
            ls_tui_screen_show(0);
            go_dark();
            printf("saver: screen off\n");
        }
        return;
    }

    if (s_req_now) {
        s_req_now = 0;
        if (!open_saver(RUN_PREVIEW)) printf("saver: no screensaver chosen\n");
        return;
    }
    if (!s_hash || ls_tui_locked() || dark_now() || cur != 0) return;
    const unsigned idle = idle_s();
    if (idle < (unsigned)s_after) return;
    /* Input that does not reach the idle clock (a remote terminal, the
       console) can close it too: never straight back. */
    if (s_closed_us && now - s_closed_us < (int64_t)s_after * 1000000) return;
    const int dark = dark_after();
    if (dark > 0 && idle >= (unsigned)dark) return;
    (void)open_saver(RUN_IDLE);
}

/* ------------------------------------------------------------ settings rows */

bool ls_saver_none(void)
{
    ensure();
    return !chosen_id();
}
int ls_saver_on(void) { return !ls_saver_none(); }

void ls_saver_show(char *b, size_t n)
{
    ensure();
    const char *ids[SAVER_MAX], *names[SAVER_MAX];
    const int k = savers(ids, names);
    const int c = chosen(ids, k);
    if (c >= 0) snprintf(b, n, "%s", names[c]);
    else if (!k) snprintf(b, n, "%s", ls_tr("none installed"));
    else snprintf(b, n, "%s", ls_tr("Off"));
}

void ls_saver_step(int dir)
{
    ensure();
    const char *ids[SAVER_MAX], *names[SAVER_MAX];
    const int k = savers(ids, names);
    if (!k) return;
    /* Off, then each installed screensaver. */
    int at = chosen(ids, k) + 1;
    at = (at + (dir < 0 ? k : 1)) % (k + 1);
    s_hash = at ? id_hash(ids[at - 1]) : 0;
    save_hash();
}
void ls_saver_next(void) { ls_saver_step(+1); }

void ls_saver_after_show(char *b, size_t n)
{
    ensure();
    const int dark = dark_after();
    char t[16];
    if (s_after < 60) snprintf(t, sizeof(t), "%d s", s_after);
    else snprintf(t, sizeof(t), "%d min", s_after / 60);
    /* A saver due after the screen has gone dark would never show. */
    if (dark > 0 && s_after >= dark) snprintf(b, n, "%s, %s", t, ls_tr("dark first"));
    else snprintf(b, n, "%s", t);
}

void ls_saver_after_step(int dir)
{
    ensure();
    int i = 0;
    while (i < N_AFTER - 1 && AFTER_STEPS[i] < s_after) i++;
    i = (i + (dir < 0 ? N_AFTER - 1 : 1)) % N_AFTER;
    s_after = AFTER_STEPS[i];
    save_after();
}
void ls_saver_after_next(void) { ls_saver_after_step(+1); }

void ls_saver_preview_show(char *b, size_t n) { snprintf(b, n, "%s", ls_tr("open now")); }
void ls_saver_preview(void) { ensure(); (void)open_saver(RUN_PREVIEW); }

/* ------------------------------------------------------------------ console */

#ifdef ESP_PLATFORM
/* 'saver': the choice and the list; 'saver <n>' picks (0 off), 'saver after
   <s>', 'saver now' opens it as a preview. */
static int saver_cmd(int argc, char **argv)
{
    ensure();
    const char *ids[SAVER_MAX], *names[SAVER_MAX];
    const int k = savers(ids, names);
    if (argc == 2 && !strcmp(argv[1], "now")) {
        s_req_now = 1;
        for (int i = 0; i < 20 && s_req_now; i++) vTaskDelay(pdMS_TO_TICKS(25));
    } else if (argc == 3 && !strcmp(argv[1], "after")) {
        const int v = atoi(argv[2]);
        if (v >= 15 && v <= 3600) { s_after = v; save_after(); }
        else printf("saver: after 15..3600 seconds\n");
    } else if (argc == 2) {
        char *end;
        const long v = strtol(argv[1], &end, 10);
        if (*argv[1] && !*end && v >= 0 && v <= k) { s_hash = v ? id_hash(ids[v - 1]) : 0; save_hash(); }
        else printf("saver: [0..%d | now | after <s>]\n", k);
    }
    const int c = chosen(ids, k);
    printf("saver: %s, after %d s, dark after %d s, idle %u s, %s\n",
           c >= 0 ? ids[c] : "off", s_after, dark_after(), idle_s(),
           s_run == RUN_IDLE ? "running" : s_run == RUN_PREVIEW ? "previewing" : "waiting");
    for (int i = 0; i < k; i++) printf("  %d %s (%s)%s\n", i + 1, names[i], ids[i], i == c ? " *" : "");
    if (!k) printf("  no installed app says LAP_SCREENSAVER()\n");
    return 0;
}

void ls_saver_console_register(void)
{
    static const esp_console_cmd_t cmd = {
        .command = "saver",
        .help = "Screensaver: saver [0..n | now | after <s>]",
        .hint = NULL, .func = saver_cmd, .argtable = NULL,
    };
    esp_console_cmd_register(&cmd);
}
#else
void ls_saver_console_register(void) {}
#endif
