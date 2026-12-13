/* LakeShark Node apps: see node_apps.h. */
#include "node.h"
#include "node_apps.h"
#include "node_napp.h"
#include "node_pad.h"
#include "node_sd.h"
#include <ctype.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define APPS_MAX 16
#define STEPS_MAX 200
#define APP_DIR "/sd/apps"
#define PUT_MAX 8192

typedef struct { char label[16], steps[STEPS_MAX]; } row_t;
typedef struct { char name[APP_NAME_MAX], file[APP_NAME_MAX], info[32]; int n; bool native; row_t row[APP_ROWS_MAX]; } app_t;

static app_t *apps;            /* PSRAM, APPS_MAX of them */
static int napps;
static volatile int req_app = -1, req_row = -1, run_app = -1, run_row = -1;
static volatile bool cancel, in_step;
static volatile uint32_t wait_end;
static char doing[24];
static TaskHandle_t runner;
static char *put_buf;          /* `app put`: the lines so far */
static size_t put_len;
static char put_name[APP_NAME_MAX];
static uint32_t put_t;

static uint32_t now_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000); }
static char *trim(char *s)
{
    while(isspace((unsigned char)*s)) s++;
    char *e = s + strlen(s);
    while(e > s && isspace((unsigned char)e[-1])) *--e = 0;
    return s;
}
static void upper(char *s) { for(; *s; s++) *s = (char)toupper((unsigned char)*s); }
static bool good_name(const char *s)
{
    if(!*s || strlen(s) >= APP_NAME_MAX) return false;
    for(; *s; s++) if(!isalnum((unsigned char)*s) && *s != '_' && *s != '-') return false;
    return true;
}

/* ---------------------------------------------------------------- files */
static const char *const SAMPLES[][2] = {
    {"FOBS", "# Key fobs, garage remotes, door bells: a census on each band.\n"
             "name FOBS\ninfo fobs, remotes, bells\n"
             "row 433.92 = census 433.92\nrow 315.00 = census 315\nrow 345.00 = census 345\n"
             "row HUNT 433+315 = census 433.92; wait 30; census 315; wait 30; loop\n"},
    {"GMRS", "# FRS / GMRS: watch six channels at a time for key-ups.\n"
             "name GMRS\ninfo FRS and GMRS key-ups\n"
             "row CH 1-6 = watch 462.5625,462.5875,462.6125,462.6375,462.6625,462.6875\n"
             "row CH 15-20 = watch 462.5500,462.5750,462.6000,462.6250,462.6500,462.6750\n"
             "row SWEEP = watch 462.5625,462.5875,462.6125,462.6375,462.6625,462.6875; wait 20; "
             "watch 462.5500,462.5750,462.6000,462.6250,462.6500,462.6750; wait 20; loop\n"},
    {"BANDS", "# Survey the ISM bands one after another.\n"
              "name BANDS\ninfo walk the ISM bands\n"
              "row 433 BAND = survey 433.05 434.79\nrow 315 BAND = survey 314 316\n"
              "row WALK = survey 433.05 434.79; wait 20; survey 314 316; wait 20; survey 344 346; wait 20; loop\n"},
    {"TUNE", "# The stick picks the number: ask opens the dial, OK goes on, MENU ends the row.\n"
             "name TUNE\ninfo stick picks the frequency\n"
             "row CENSUS = ask FREQ; census {FREQ} thr={THRESH}\n"
             "row WATCH = ask FREQ; watch {FREQ}; note WATCH {FREQ}\n"
             "row GMRS = dial FREQ 462.5625; ask FREQ; watch {FREQ}\n"
             "row THRESH = ask THRESH; census {FREQ} thr={THRESH}\n"},
};

static void write_samples(void)
{
    char p[64];
    for(unsigned i = 0; i < sizeof(SAMPLES) / sizeof(SAMPLES[0]); i++) {
        snprintf(p, sizeof(p), APP_DIR "/%s.nap", SAMPLES[i][0]);
        FILE *f = fopen(p, "w");
        if(!f) continue;
        fputs(SAMPLES[i][1], f);
        fclose(f);
    }
}

static bool parse(const char *path, const char *stem, app_t *a)
{
    FILE *f = fopen(path, "r");
    if(!f) return false;
    memset(a, 0, sizeof(*a));
    snprintf(a->name, sizeof(a->name), "%.15s", stem);
    upper(a->name);
    strlcpy(a->file, stem, sizeof(a->file));
    char l[288];
    while(fgets(l, sizeof(l), f)) {
        char *s = trim(l);
        if(!*s || *s == '#') continue;
        if(!strncmp(s, "name ", 5)) { snprintf(a->name, sizeof(a->name), "%.15s", trim(s + 5)); upper(a->name); }
        else if(!strncmp(s, "info ", 5)) snprintf(a->info, sizeof(a->info), "%.31s", trim(s + 5));
        else if(!strncmp(s, "row ", 4) && a->n < APP_ROWS_MAX) {
            char *eq = strchr(s + 4, '=');
            if(!eq) continue;
            *eq = 0;
            row_t *r = &a->row[a->n];
            snprintf(r->label, sizeof(r->label), "%.15s", trim(s + 4));
            snprintf(r->steps, sizeof(r->steps), "%.199s", trim(eq + 1));
            upper(r->label);
            if(r->label[0] && r->steps[0]) a->n++;
        }
    }
    fclose(f);
    return a->n > 0;
}
static int by_name(const void *x, const void *y) { return strcmp(((const app_t *)x)->name, ((const app_t *)y)->name); }

void apps_load(void)
{
    if(!apps || !sd_mounted() || run_app >= 0) return;   /* a running row keeps the table it started from */
    DIR *d = opendir(APP_DIR);
    if(!d) {                       /* a fresh card: a few to start from */
        mkdir(APP_DIR, 0755);
        write_samples();
        d = opendir(APP_DIR);
        if(!d) return;
    }
    app_t *t = heap_caps_calloc(APPS_MAX, sizeof(app_t), MALLOC_CAP_SPIRAM);
    if(!t) { closedir(d); return; }
    int n = 0;
    struct dirent *e;
    char path[300], stem[APP_NAME_MAX];
    while((e = readdir(d)) && n < APPS_MAX) {
        const char *dot = strrchr(e->d_name, '.');
        if(!dot || (strcasecmp(dot, ".nap") && strcasecmp(dot, ".elf"))) continue;
        snprintf(stem, sizeof(stem), "%.*s", (int)(dot - e->d_name < 15 ? dot - e->d_name : 15), e->d_name);
        if(!strcasecmp(dot, ".elf")) {   /* a native app (SDK.md): one row that opens it */
            app_t *a = &t[n++];
            memset(a, 0, sizeof(*a));
            snprintf(a->name, sizeof(a->name), "%s", stem);
            upper(a->name);
            strlcpy(a->file, stem, sizeof(a->file));
            strlcpy(a->info, "native app", sizeof(a->info));
            a->native = true;
            a->n = 1;
            strlcpy(a->row[0].label, "OPEN", sizeof(a->row[0].label));
            snprintf(a->row[0].steps, sizeof(a->row[0].steps), "app open %s", a->name);
            continue;
        }
        snprintf(path, sizeof(path), APP_DIR "/%.250s", e->d_name);
        if(parse(path, stem, &t[n])) n++;
    }
    closedir(d);
    qsort(t, (size_t)n, sizeof(app_t), by_name);
    memcpy(apps, t, sizeof(app_t) * APPS_MAX);
    napps = n;
    free(t);
    napp_cache_all();   /* every .elf into PSRAM: opening an app then reads nothing from the card */
}

/* ---------------------------------------------------------------- runner */
static bool stopping(void) { return cancel || req_app >= 0; }
static void sleep_ms(uint32_t ms)
{
    wait_end = now_ms() + ms;
    while(!stopping() && (int32_t)(wait_end - now_ms()) > 0) vTaskDelay(pdMS_TO_TICKS(100));
    wait_end = 0;
}
/* {FREQ}, {THRESH}, {LEVEL}...: the stick dial's value, as the step runs */
static void expand(const char *in, char *out, size_t cap)
{
    size_t o = 0;
    while(*in && o + 1 < cap) {
        const char *e = *in == '{' ? strchr(in, '}') : NULL;
        if(e && e - in <= 8) {
            char w[8], v[16];
            snprintf(w, sizeof(w), "%.*s", (int)(e - in - 1), in + 1);
            const int d = pad_dial_by_word(w);
            if(d >= 0) {
                pad_dial_arg(d, v, sizeof(v));
                for(const char *q = v; *q && o + 1 < cap; q++) out[o++] = *q;
                in = e + 1;
                continue;
            }
        }
        out[o++] = *in++;
    }
    out[o] = 0;
}
/* ask NAME: the row waits while the dial is up on the node; false: no answer */
static bool ask(const char *w, int app)
{
    const int d = pad_dial_by_word(w);
    if(d < 0) return true;
    snprintf(doing, sizeof(doing), "ASK %.19s", w);
    upper(doing);
    node_emit("AP ask %s %s", apps[app].name, doing + 4);
    pad_ask(d, apps[app].name);
    while(!stopping() && pad_ask_state() == 1) vTaskDelay(pdMS_TO_TICKS(50));
    const bool got = pad_ask_state() == 2;
    pad_ask_end();
    if(got) {
        char v[16];
        pad_dial_arg(d, v, sizeof(v));
        node_emit("AP got %s %s %s", apps[app].name, w, v);
    }
    return got;
}
static void run(char *script, int app)
{
    char *step[24];
    int n = 0;
    char *save = NULL;
    for(char *s = strtok_r(script, ";", &save); s && n < 24; s = strtok_r(NULL, ";", &save)) step[n++] = trim(s);
    uint32_t lap = now_ms();
    for(int i = 0; i < n && !stopping(); i++) {
        const char *s = step[i];
        if(!*s) continue;
        if(!strncmp(s, "wait ", 5)) {
            float sec = strtof(s + 5, NULL);
            if(sec < 0.1f) sec = 0.1f;
            if(sec > 86400.0f) sec = 86400.0f;
            sleep_ms((uint32_t)(sec * 1000.0f));
        } else if(!strcmp(s, "loop")) {
            if(now_ms() - lap < 1000) sleep_ms(1000);   /* a row with no wait must not spin */
            lap = now_ms();
            i = -1;
        } else if(!strcmp(s, "end")) {
            break;
        } else if(!strncmp(s, "ask ", 4)) {
            if(!ask(trim((char *)s + 4), app)) { cancel = true; break; }   /* MENU on the dial: the row ends */
        } else if(!strncmp(s, "dial ", 5)) {     /* dial FREQ 462.5625: a starting value */
            char w[8];
            double v = 0;
            if(sscanf(s + 5, "%7s %lf", w, &v) == 2) pad_dial_put(pad_dial_by_word(w), v);
        } else {
            char x[STEPS_MAX + 40];
            expand(s, x, sizeof(x));
            snprintf(doing, sizeof(doing), "%.23s", x);
            upper(doing);
            char c[STEPS_MAX + 52];
            snprintf(c, sizeof(c), "app step %s", x);
            node_submit(c);
            vTaskDelay(pdMS_TO_TICKS(50));
        }
    }
}
static void runner_task(void *arg)
{
    (void)arg;
    static char script[STEPS_MAX];
    for(;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        while(req_app >= 0) {
            const int a = req_app, r = req_row;
            req_app = -1;
            cancel = false;
            if(a >= napps || r >= apps[a].n) continue;
            strlcpy(script, apps[a].row[r].steps, sizeof(script));
            run_row = r;
            run_app = a;
            doing[0] = 0;
            node_emit("AP run %s %s", apps[a].name, apps[a].row[r].label);
            run(script, a);
            run_app = run_row = -1;
            node_emit("AP %s %s", cancel || req_app >= 0 ? "stopped" : "done", apps[a].name);
        }
    }
}

/* ---------------------------------------------------------------- api */
int apps_count(void) { return napps; }
const char *apps_name(int i) { return i >= 0 && i < napps ? apps[i].name : ""; }
const char *apps_info(int i) { return i >= 0 && i < napps ? apps[i].info : ""; }
bool apps_native(int i) { return i >= 0 && i < napps && apps[i].native; }
int apps_find_native(const char *file)
{
    for(int i = 0; i < napps; i++) if(apps[i].native && !strcasecmp(apps[i].file, file)) return i;
    return -1;
}
int apps_rows(int i) { return i >= 0 && i < napps ? apps[i].n : 0; }
const char *apps_row(int i, int r) { return i >= 0 && i < napps && r >= 0 && r < apps[i].n ? apps[i].row[r].label : ""; }
int apps_running(void) { return run_app; }
int apps_running_row(void) { return run_row; }
const char *apps_doing(void)
{
    static char b[24];
    const uint32_t end = wait_end;
    if(run_app >= 0 && end) {
        const int32_t left = (int32_t)(end - now_ms());
        snprintf(b, sizeof(b), "WAIT %ld", (long)(left > 0 ? (left + 999) / 1000 : 0));
        return b;
    }
    return doing;
}

void apps_user_cmd(const char *cmd)
{
    if(in_step || run_app < 0) return;
    if(!strcmp(cmd, "watch") || !strcmp(cmd, "survey") || !strcmp(cmd, "census") || !strcmp(cmd, "stop")) cancel = true;
}

static int find(const char *name)
{
    for(int i = 0; i < napps; i++) if(!strcasecmp(apps[i].name, name)) return i;
    return -1;
}
static bool card_free(const char *what)
{
    if(!sd_mounted()) { node_emit("ER app %s: no SD card", what); return false; }
    if(job_current() != JOB_IDLE) { node_emit("ER app %s: stop the radio job first", what); return false; }
    return true;
}

bool apps_capture(const char *line)
{
    if(!put_buf) return false;
    if(now_ms() - put_t > 15000) {   /* the sender went away */
        free(put_buf);
        put_buf = NULL;
        node_emit("ER app put %s timed out", put_name);
        return false;
    }
    put_t = now_ms();
    if(strcmp(line, ".")) {
        const size_t n = strlen(line);
        if(put_len + n + 1 < PUT_MAX) { memcpy(put_buf + put_len, line, n); put_len += n; put_buf[put_len++] = '\n'; }
        return true;
    }
    char p[64];
    snprintf(p, sizeof(p), APP_DIR "/%s.nap", put_name);
    FILE *f = card_free("put") ? fopen(p, "w") : NULL;
    if(f) {
        fwrite(put_buf, 1, put_len, f);
        fclose(f);
        apps_load();
        node_emit("OK app put %s %u bytes, %d apps", put_name, (unsigned)put_len, napps);
    } else if(sd_mounted()) node_emit("ER app put %s", put_name);
    free(put_buf);
    put_buf = NULL;
    return true;
}

void apps_cmd(int argc, char **argv, const char *line)
{
    const char *a = argc > 1 ? argv[1] : "ls";
    if(!strcmp(a, "step")) {   /* a running row's command: runs like any other, but does not end the row */
        const char *s = strstr(line, "step") + 4;
        while(*s == ' ') s++;
        in_step = true;
        node_exec(s);
        in_step = false;
        return;
    }
    if(!strcmp(a, "ls")) {
        for(int i = 0; i < napps; i++) node_emit("AP %d %s %d %s", i, apps[i].name, apps[i].n, apps[i].info);
        node_emit("OK app ls %d%s", napps, sd_mounted() ? "" : " (no SD card)");
    } else if(!strcmp(a, "rows") && argc > 2) {
        const int i = find(argv[2]);
        if(i < 0) { node_emit("ER app %s not found", argv[2]); return; }
        for(int r = 0; r < apps[i].n; r++) node_emit("AR %d %s = %s", r, apps[i].row[r].label, apps[i].row[r].steps);
        node_emit("OK app rows %s %d", apps[i].name, apps[i].n);
    } else if(!strcmp(a, "run") && argc > 2) {
        const int i = find(argv[2]);
        int r = argc > 3 ? atoi(argv[3]) : 0;
        if(argc > 3 && !isdigit((unsigned char)argv[3][0]))
            for(r = apps_rows(i) - 1; r >= 0 && strcasecmp(apps[i].row[r].label, argv[3]); r--) {}
        if(i < 0 || r < 0 || r >= apps[i].n) { node_emit("ER app run %s", argv[2]); return; }
        req_row = r;
        req_app = i;
        xTaskNotifyGive(runner);
        node_emit("OK app run %s %s", apps[i].name, apps[i].row[r].label);
    } else if(!strcmp(a, "stop")) {
        const bool was = run_app >= 0 || job_current() == JOB_APP;
        cancel = true;
        job_stop();
        node_emit("OK app stop%s", was ? "" : " (none running)");
    } else if(!strcmp(a, "reload")) {
        if(!card_free("reload")) return;
        if(run_app >= 0) { node_emit("ER app reload: a row is running"); return; }
        apps_load();
        node_emit("OK app reload %d", napps);
    } else if(!strcmp(a, "put") && argc > 2) {
        char n[APP_NAME_MAX + 8];
        snprintf(n, sizeof(n), "%.20s", argv[2]);
        upper(n);
        if(!good_name(n)) { node_emit("ER app put: a name of 1-15 letters, digits, _ or -"); return; }
        if(!card_free("put")) return;
        free(put_buf);
        put_buf = malloc(PUT_MAX);
        if(!put_buf) { node_emit("ER app put: no memory"); return; }
        put_len = 0;
        put_t = now_ms();
        strlcpy(put_name, n, sizeof(put_name));
        node_emit("OK app put %s: send the lines, then a single .", put_name);
    } else if(!strcmp(a, "rm") && argc > 2) {
        char n[APP_NAME_MAX + 8], p[64];
        snprintf(n, sizeof(n), "%.20s", argv[2]);
        upper(n);
        if(!good_name(n) || !card_free("rm")) return;
        if(run_app >= 0) { node_emit("ER app rm: a row is running"); return; }
        const int i = find(n);   /* the name on the list, or else the file's */
        snprintf(p, sizeof(p), APP_DIR "/%s.nap", i >= 0 ? apps[i].file : n);
        if(remove(p)) { node_emit("ER app rm %s", n); return; }
        apps_load();
        node_emit("OK app rm %s", n);
    } else {
        node_emit("ER app ls|rows NAME|run NAME [ROW]|stop|reload|put NAME|rm NAME");
    }
}

void apps_init(void)
{
    apps = heap_caps_calloc(APPS_MAX, sizeof(app_t), MALLOC_CAP_SPIRAM);
    /* core 0: the radio task spins on core 1 through a census and starved a
     * runner there, so a row never got past its first wait */
    xTaskCreatePinnedToCore(runner_task, "node_app", 4096, NULL, 4, &runner, 0);
    apps_load();
}
