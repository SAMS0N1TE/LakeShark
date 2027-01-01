/* FREQS, the part that does things: TUNE hands an entry to the app that can
   hear it, freq.save keeps a frequency from any app, and `freq` at the
   console does what the screen does. The model is ls_freqs.c. */
#include "ls_freqs.h"

#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "ls_app.h"
#include "ls_freqs_learned.h"
#include "ls_notify.h"
#include "ls_tui_screen.h"
#include "ls_textpack.h"
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "scan_engine.h"
#include "lakeshark_backend.h"
#include "apps/fm/fm_hf.h"
#include "apps/fm/fm_tone.h"
#include "ls_haptic.h"
#include "ls_radio_select.h"
#include "ls_freq_lora.h"
#ifdef ESP_PLATFORM
#include "esp_console.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/idf_additions.h"
#endif


/* The two hand-offs that open their own app, after their own checks. */
bool ls_scr_labs_tune_marker(uint32_t hz);
bool ls_scr_subghz_listen(uint32_t hz, const char *mode);
bool ls_scr_subghz_listen_on(uint32_t hz, const char *mode, ls_rsel_radio_t radio);

static bool open_app(const char *id)
{
    return ls_app_open_id(id);
}

static const char *app_name(const char *id)
{
    const ls_app_t *a = id ? ls_app_by_id(id) : NULL;
    return a ? a->name : id ? id : "";
}

int ls_freqs_hears(const ls_freq_t *e, const char **who)
{
    static char why[72];
    const ls_freq_route_t r = ls_freq_route(e->mode, e->hz);
    ls_rsel_job_t job = LS_RSEL_FM;
    switch (r.target) {
    case LS_FR_FM:
        job = e->mode == LS_FM_POCSAG ? LS_RSEL_PAGER : e->mode == LS_FM_ACARS ? LS_RSEL_ACARS : LS_RSEL_FM;
        break;
    case LS_FR_HF:
        break;
    case LS_FR_P25:
        job = LS_RSEL_P25;
        break;
    default:
        if (who) *who = NULL;
        return -1;
    }
    const ls_rsel_radio_t got = ls_rsel_hears(job, e->hz, ls_freq_lora_carries(e->mode, e->hz));
    if (got != LS_RSEL_NONE) {
        if (who) *who = ls_rsel_name(got);
        return 1;
    }
    /* Said from the chip in the LoRa socket, which every board has. */
    const char *cant = ls_rsel_absent(LS_RSEL_LORA) ? NULL : ls_rsel_cant(job, LS_RSEL_LORA);
    if (cant) snprintf(why, sizeof(why), "%s: %s; an RTL-SDR hears it", ls_rsel_name(LS_RSEL_LORA), cant);
    else snprintf(why, sizeof(why), "no radio here hears it; plug in an RTL-SDR");
    if (who) *who = why;
    return 0;
}

bool ls_freqs_tune_on(const ls_freq_t *e, ls_rsel_radio_t radio, char *msg, size_t n)
{
    const ls_freq_route_t r = ls_freq_route(e->mode, e->hz);
    char mhz[16];
    ls_freq_mhz_text(e->hz, mhz, sizeof(mhz));
    if (r.target == LS_FR_NONE) {
        snprintf(msg, n, "%s %s: %s", ls_freq_mode_name(e->mode), mhz, r.note);
        return false;
    }
    if (!ls_app_by_id(r.app)) {
        snprintf(msg, n, "%s is not in this build", r.app);
        return false;
    }
    /* Before anything moves: a frequency no radio on this board can hear
       would open the app on silence and look like a dead channel. */
    const char *who = NULL;
    if (radio != LS_RSEL_NONE) who = ls_rsel_name(radio);
    else if (!ls_freqs_hears(e, &who)) {
        snprintf(msg, n, "%s %s: %s", ls_freq_mode_name(e->mode), mhz, who);
        return false;
    }
    bool ok = true, opens = true;
    const char *why = NULL;
    switch (r.target) {
    case LS_FR_FM: {
        /* The way a typed frequency goes in (ls_action_builtin.c tuned_fm):
           the lock lets go, the mode and carrier land, and the carrier is
           what is held - choosing it from a list is as deliberate. */
        ls_args_t a = { .n = 1 };
        a.v[0].kind = LS_VAL_TEXT;
        a.v[0].s = r.arg;
        lakeshark_fm_frequency_lock(false);
        ok = ls_action_call("fm.submode", &a, NULL, LS_CAP_TUNE) == LS_ACT_OK;
        /* The entry's bandwidth picks NFM's channel, 12.5 or 25 kHz. */
        if (ok && e->mode == LS_FM_NFM && e->bw) fm_rx_set_filter_hz(FM_RX_NFM, e->bw * 100u);
        if (ok && e->mode != LS_FM_AIS) {
            a.v[0].kind = LS_VAL_INT;
            a.v[0].i = (long)e->hz;
            ok = ls_action_call("fm.freq_hz", &a, NULL, LS_CAP_TUNE) == LS_ACT_OK;
            if (ok) {
#ifdef ESP_PLATFORM
                if (!strcmp(r.arg, "listen")) lakeshark_fm_receive_tone(e->hz, fm_tone_parse(e->tone));
#endif
                lakeshark_fm_frequency_lock(true);
            }
            else why = "FM tunes 24-1766 MHz";
        }
        break;
    }
    case LS_FR_HF: {
        int demod = FM_HF_AM;
        if (e->hz > 1766000000u) { ok = false; why = "FM tunes up to 1766 MHz"; break; }
        fm_hf_demod_parse(r.arg, e->hz, &demod);
        /* The entry's bandwidth, to the nearest filter the mode has. */
        if (e->bw) fm_rx_set_filter_hz(fm_rx_of_demod(demod), e->bw * 100u);
        fm_hf_tune(e->hz, demod);
        break;
    }
    case LS_FR_P25:
        if (e->hz < 24000000u || e->hz > 1766000000u) { ok = false; why = "P25 tunes 24-1766 MHz"; break; }
        scan_engine_stop();
        lakeshark_p25_set_freq(e->hz);
        break;
    case LS_FR_SUBGHZ:
        opens = false;
        ok = radio == LS_RSEL_NONE ? ls_scr_subghz_listen(e->hz, ls_freq_mode_name(e->mode)) :
             ls_scr_subghz_listen_on(e->hz, ls_freq_mode_name(e->mode), radio);
        break;
    case LS_FR_LABS:
        opens = false;
        ok = ls_scr_labs_tune_marker(e->hz);
        if (!ok) why = "the LoRa radio cannot receive there";
        break;
    default:
        break;
    }
    if (ok && opens) open_app(r.app);
    if (!ok) snprintf(msg, n, "%s refused %s%s%s", app_name(r.app), mhz, why ? ": " : "", why ? why : "");
    else snprintf(msg, n, "%s %s in %s%s%s%s%s", mhz, e->name, app_name(r.app), who ? " on " : "", who ? who : "",
                  r.note ? "; " : "", r.note ? r.note : "");
    return ok;
}

bool ls_freqs_tune(const ls_freq_t *e, char *msg, size_t n)
{
    return ls_freqs_tune_on(e, LS_RSEL_NONE, msg, n);
}

/* ----------------------------------------------------------------- SAVE -- */

/* The banner and the buzz wait for the UI task: a save can come from the
   console, and the notice and the motor are the UI's. */
static EXT_RAM_BSS_ATTR char s_banner[LS_NOTIFY_BODY];
static volatile bool s_banner_due, s_banner_ok;

bool ls_freqs_keep(const ls_freq_t *e, char *msg, size_t n)
{
    const bool ok = ls_freqs_append("mine", e, msg, n);
    /* Said either way: a save that did not happen must not look like one. */
    snprintf(s_banner, sizeof(s_banner), "%s%s", ok ? "" : "NOT SAVED: ", msg);
    s_banner_ok = ok;
    s_banner_due = true;
    return ok;
}

static EXT_RAM_BSS_ATTR char s_said[96];

/* MHz, mode and name of a save or a tune into `e`. */
static bool entry_of(const ls_args_t *in, ls_freq_t *e, ls_val_t *out)
{
    char *end;
    const double mhz = strtod(in->v[0].s, &end);
    const int mode = ls_freq_mode_parse(in->v[1].s);
    out->kind = LS_VAL_TEXT;
    out->s = s_said;
    if (end == in->v[0].s || mhz < 0.009 || mhz > 6000 || mode < 0) {
        snprintf(s_said, sizeof(s_said), "%s", mode < 0 ? "Not a mode FREQS knows" : "Not a frequency FREQS can keep");
        return false;
    }
    memset(e, 0, sizeof(*e));
    e->hz = (uint32_t)(mhz * 1e6 + 0.5);
    e->mode = (uint8_t)mode;
    e->lat_e5 = e->lon_e5 = LS_FREQ_NOWHERE;
    if (in->v[2].s && in->v[2].s[0]) snprintf(e->name, sizeof(e->name), "%s", in->v[2].s);
    return true;
}

/* TUNE from anywhere (HERE's lists): the UI task only, as it opens an app. */
static ls_act_status_t a_tune(const ls_args_t *in, ls_val_t *out)
{
    ls_freq_t e;
    if (!entry_of(in, &e, out)) return LS_ACT_BADARG;
    return ls_freqs_tune(&e, s_said, sizeof(s_said)) ? LS_ACT_OK : LS_ACT_FAILED;
}

static ls_act_status_t a_save(const ls_args_t *in, ls_val_t *out)
{
    ls_freq_t e;
    if (!entry_of(in, &e, out)) return LS_ACT_BADARG;
    snprintf(e.group, sizeof(e.group), "MINE");
    const char *app = in->v[3].s ? in->v[3].s : "";
    char mtext[16];
    ls_freq_mhz_text(e.hz, mtext, sizeof(mtext));
    if (!e.name[0]) snprintf(e.name, sizeof(e.name), "%s%s%s", app, *app ? " " : "", mtext);
    for (char *p = e.name; *p; p++) if (*p >= 'a' && *p <= 'z') *p = (char)(*p - 32);
    if (*app) snprintf(e.tags, sizeof(e.tags), "%s", app);
    for (char *p = e.tags; *p; p++) if (*p >= 'A' && *p <= 'Z') *p = (char)(*p + 32);
    const bool ok = ls_freqs_keep(&e, s_said, sizeof(s_said));
    return ok ? LS_ACT_OK : LS_ACT_FAILED;
}

/* What the scanner learned goes to its bank; shown now, it is read again. */
static void ls_freqs_card_learned(void)
{
    if (ls_freqs_learned_write(false) > 0 && !strcasecmp(ls_freqs_bank(ls_freqs_which()), "learned")) ls_freqs_dirty();
}

/* The card's work for FREQS, one task for as long as there is any. A bank of
   two thousand lines, or a card with many files, must not hold a frame. */
#if defined(ESP_PLATFORM) && defined(CONFIG_SPIRAM_ALLOW_STACK_EXTERNAL_MEMORY) && CONFIG_SPIRAM_ALLOW_STACK_EXTERNAL_MEMORY
static atomic_bool s_card_runs;
static void card_task(void *arg)
{
    (void)arg;
    /* The card only: no NVS and no internal flash, so the stack may be PSRAM. */
    if (ls_freqs_looking()) ls_freqs_card_learned();
    /* A tick off between pieces: a bank picked meanwhile gets the lock. */
    while (ls_freqs_card_step(48)) vTaskDelay(1);
    atomic_store(&s_card_runs, false);      /* more asked for since: the next frame starts one */
    vTaskDeleteWithCaps(NULL);
}
static bool card_start(void)
{
    bool off = false;
    if (!atomic_compare_exchange_strong(&s_card_runs, &off, true)) return true;
    if (xTaskCreateWithCaps(card_task, "freqs_card", 6144, NULL, 1, NULL, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) == pdPASS) return true;
    atomic_store(&s_card_runs, false);
    return false;
}
#define CARD_WORKER card_start
void ls_freqs_card_open(void) { ls_freqs_look(); }
#else
#define CARD_WORKER NULL
void ls_freqs_card_open(void)
{
    ls_freqs_card_learned();
    ls_freqs_look();
}
#endif

void ls_freqs_register(void)
{
    ls_freqs_lock_init();
    ls_freqs_card_worker(CARD_WORKER);
    ls_action_register("freq.save", "ssss", LS_CAP_STORE, a_save,
                       LS_TEXT(t_ls_freqs_run_save_help, "keep a frequency in FREQS mine.csv: MHz, mode, name, app"));
    ls_action_register("freq.tune", "sss", LS_CAP_TUNE, a_tune,
                       LS_TEXT(t_ls_freqs_run_tune_help, "tune a frequency in the app its mode belongs to: MHz, mode, name"));
}

/* -------------------------------------------------------------- console -- */

/* A console tune waits here for the UI task, which is the one that may
   open an app. */
static EXT_RAM_BSS_ATTR ls_freq_t s_req;
static volatile int s_req_state;      /* 0 idle, 1 asked, 2 answered */
static EXT_RAM_BSS_ATTR char s_req_msg[96];

void ls_freqs_tick(void)
{
    if (s_banner_due) {
        s_banner_due = false;
        const uint8_t hue = s_banner_ok ? TUI_YELLOW : TUI_RED;
        ls_notice_t note = { .screen = -1, .hue = hue, .accent = hue, .quiet = true, .steady = true };
        const ls_app_t *a = ls_app_by_id("freqs");
        if (a) note.screen = ls_tui_screen_index_of(a->screen);
        snprintf(note.title, sizeof(note.title), "FREQS");
        snprintf(note.body, sizeof(note.body), "%s", s_banner);
        ls_notify_post_quiet(&note);
        if (ls_haptic_present()) ls_haptic_play(s_banner_ok ? LS_HAPTIC_CONFIRM : LS_HAPTIC_WARN);
    }
    if (s_req_state == 1) {
        ls_freqs_tune(&s_req, s_req_msg, sizeof(s_req_msg));
        s_req_state = 2;
    }
}

/* Every entry on the card in the order FREQS lists ALL BANKS, numbered from
   1, so a number `freq list` prints is one `freq tune` takes. */
typedef struct {
    const char *find;
    int number, want, shown;
    uint32_t hz;
    bool done;
    ls_freq_t hit;
    ls_freq_out_t *out;
} walk_t;

static bool walk_sink(const ls_freq_t *e, void *ctx)
{
    walk_t *w = ctx;
    w->number++;
    if (w->out) { ls_freq_out_put(w->out, e); return true; }
    if (w->want || w->hz) {
        if (w->want ? w->number != w->want : e->hz != w->hz) return true;
        w->hit = *e;
        w->done = true;
        return false;
    }
    ls_freq_filter_t f = { 0 };
    snprintf(f.find, sizeof(f.find), "%s", w->find ? w->find : "");
    if (!ls_freq_matches(e, &f, false, 0, 0)) return true;
    char mhz[16];
    ls_freq_mhz_text(e->hz, mhz, sizeof(mhz));
    printf("%4d %12s %-7s %-24s %-3s %s\n", w->number, mhz, ls_freq_mode_name(e->mode), e->name,
           ls_freq_group_tag(e->group), e->tags);
    w->shown++;
    return true;
}

/* One bank (or all of them, or the built-in set) through `w`. */
static void walk(int which, walk_t *w)
{
    static EXT_RAM_BSS_ATTR char line[256];
    ls_freq_tally_t t;
    if (which == LS_FREQS_BUILTIN || (which == LS_FREQS_ALL && !ls_freqs_banks())) {
        ls_freq_csv_t c;
        ls_freq_csv_begin(&c);
        for (const char *p = ls_freqs_builtin_text(); *p && !w->done; ) {
            const size_t k = strcspn(p, "\n");
            snprintf(line, sizeof(line), "%.*s", (int)(k < sizeof(line) ? k : sizeof(line) - 1), p);
            p += k + (p[k] == '\n');
            ls_freq_t e;
            if (ls_freq_csv_line(&c, line, &e) == 1) walk_sink(&e, w);
        }
        return;
    }
    for (int b = which >= 0 ? which : 0; b < ls_freqs_banks() && (which < 0 || b == which) && !w->done; b++) {
        char path[96];
        snprintf(path, sizeof(path), "%s/%s.csv", ls_freqs_root(), ls_freqs_bank(b));
        FILE *f = fopen(path, "r");
        if (!f) continue;
        ls_freq_read(f, "", walk_sink, w, &t, NULL);
        fclose(f);
    }
}

static int bank_arg(const char *s)
{
    if (!strcasecmp(s, "all")) return LS_FREQS_ALL;
    if (!strcasecmp(s, "builtin") || !strcasecmp(s, "built-in")) return LS_FREQS_BUILTIN;
    return ls_freqs_bank_find(s);
}

int ls_freqs_command(int argc, char **argv)
{
    /* The console's stack is 4 KB: everything bigger than a line lives here. */
    static EXT_RAM_BSS_ATTR walk_t w;
    static EXT_RAM_BSS_ATTR ls_freq_out_t out;
    static EXT_RAM_BSS_ATTR char msg[128], name[LS_FREQ_NAME];
    const char *verb = argc > 1 ? argv[1] : "banks";
    ls_freqs_scan();
    memset(&w, 0, sizeof(w));
    if (!strcmp(verb, "banks")) {
        printf("%s: %d bank%s\n", ls_freqs_root(), ls_freqs_banks(), ls_freqs_banks() == 1 ? "" : "s");
        for (int i = 0; i < ls_freqs_banks(); i++) printf("  %s\n", ls_freqs_bank(i));
        if (!ls_freqs_banks()) puts("  none: FREQS uses the built-in set");
        return 0;
    }
    if (!strcmp(verb, "list")) {
        w.find = argc > 2 ? argv[2] : NULL;
        walk(LS_FREQS_ALL, &w);
        printf("%d of %d\n", w.shown, w.number);
        return 0;
    }
    if (!strcmp(verb, "save") && argc >= 4) {
        name[0] = 0;
        for (int i = 4; i < argc; i++) {
            const size_t k = strlen(name);
            snprintf(name + k, sizeof(name) - k, "%s%s", k ? " " : "", argv[i]);
        }
        ls_args_t a = { .n = 4 };
        const char *v[4] = { argv[2], argv[3], name, "console" };
        for (int i = 0; i < 4; i++) { a.v[i].kind = LS_VAL_TEXT; a.v[i].s = v[i]; }
        ls_val_t r;
        const ls_act_status_t st = a_save(&a, &r);
        puts(st == LS_ACT_BADARG ? "freq save <MHz> <mode> <name...>" : r.s);
        return st == LS_ACT_OK ? 0 : 1;
    }
    if (!strcmp(verb, "import") && argc == 3) {
        const bool ok = ls_freqs_import(argv[2], msg, sizeof(msg));
        puts(msg);
        return ok ? 0 : 1;
    }
    if (!strcmp(verb, "export") && argc == 4) {
        const int b = bank_arg(argv[2]);
        const size_t len = strlen(argv[3]);
        if (b == -1 && strcasecmp(argv[2], "all")) { printf("No bank %s\n", argv[2]); return 1; }
        if (!ls_freq_out_open(&out, argv[3], len > 6 && !strcasecmp(argv[3] + len - 6, ".lscan"))) {
            if (out.f) fclose(out.f);
            printf("Cannot write %s\n", argv[3]);
            return 1;
        }
        w.out = &out;
        walk(b, &w);
        const bool ok = ls_freq_out_close(&out, argv[3], msg, sizeof(msg));
        puts(msg);
        return ok ? 0 : 1;
    }
    if (!strcmp(verb, "tune") && (argc == 3 || argc == 4)) {
        char *end;
        const long number = strtol(argv[2], &end, 10);
        /* `tune <MHz> <mode>`: that frequency in that mode, library or not
           (FT8 at 915 MHz on the RTL in USB, say). Nothing goes into the
           library, but like any tune the radio app keeps the mode and boots
           into it: `mode <old>` puts the boot mode back. */
        const int want_mode = argc == 4 ? ls_freq_mode_parse(argv[3]) : -1;
        if (argc == 4 && want_mode < 0) { printf("freq tune: unknown mode %s\n", argv[3]); return 1; }
        if (argc == 4 && !strchr(argv[2], '.') && !*end) { puts("freq tune <MHz> <mode> takes a frequency, not an entry number"); return 1; }
        if (argc == 4) {
            const double mhz = strtod(argv[2], &end);
            if (end == argv[2] || mhz < 0.5 || mhz > 6000) { puts("freq tune <MHz> <mode>"); return 1; }
            memset(&s_req, 0, sizeof(s_req));
            s_req.hz = (uint32_t)(mhz * 1e6 + 0.5);
            s_req.mode = (uint8_t)want_mode;
            s_req.lat_e5 = s_req.lon_e5 = LS_FREQ_NOWHERE;
            ls_freq_mhz_text(s_req.hz, s_req.name, sizeof(s_req.name));
        } else if (!strchr(argv[2], '.') && !*end && number > 0) {
            w.want = (int)number;
            walk(LS_FREQS_ALL, &w);
            if (!w.done) { printf("No entry %ld; freq list numbers them\n", number); return 1; }
            s_req = w.hit;
        } else {
            /* A frequency: the first entry on it, or plain NFM. */
            const double mhz = strtod(argv[2], &end);
            if (end == argv[2] || mhz < 0.5 || mhz > 6000) { puts("freq tune <number|MHz>"); return 1; }
            w.hz = (uint32_t)(mhz * 1e6 + 0.5);
            walk(LS_FREQS_ALL, &w);
            if (w.done) s_req = w.hit;
            else {
                memset(&s_req, 0, sizeof(s_req));
                s_req.hz = w.hz;
                s_req.mode = LS_FM_NFM;
                s_req.lat_e5 = s_req.lon_e5 = LS_FREQ_NOWHERE;
                ls_freq_mhz_text(w.hz, s_req.name, sizeof(s_req.name));
            }
        }
        s_req_state = 1;
#ifdef ESP_PLATFORM
        for (int i = 0; i < 40 && s_req_state == 1; i++) vTaskDelay(pdMS_TO_TICKS(25));
#endif
        puts(s_req_state == 2 ? s_req_msg : "Asked; the screen takes it on its next frame");
        s_req_state = s_req_state == 2 ? 0 : s_req_state;
        return 0;
    }
    LS_PUTS(t_ls_freqs_run_usage, "freq banks | list [text] | save <MHz> <mode> <name...> | import <path> |\n"
            "     export <bank|all|builtin> <path.csv|path.lscan> | tune <number|MHz> | tune <MHz> <mode>");
    return 1;
}

void ls_freqs_console_register(void)
{
#ifdef ESP_PLATFORM
    static const esp_console_cmd_t cmd = {
        .command = "freq",
        .help = LS_TXT(con_ls_freqs_freq_help, "FREQS, the frequency library: banks, list, save, import, export, tune"),
        .hint = LS_TXT(con_ls_freqs_freq_hint, "banks | list [text] | save <MHz> <mode> <name> | import <path> | export <bank> <path> | tune <n|MHz>"),
        .func = &ls_freqs_command,
    };
    esp_console_cmd_register(&cmd);
#endif
}
