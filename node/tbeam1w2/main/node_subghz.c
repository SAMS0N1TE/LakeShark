/* SUB-GHZ service. Commands own card access. The radio task owns replay,
 * and census only publishes finished raw clips from its DSP task. */
#include "node.h"
#include "node_map.h"
#include "node_sd.h"
#include "census_dsp.h"
#include "mesh_tx.h"
#include "radio.h"
#include "lr2021_iq_tx.h"
#include "subghz_file.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#define SUB_DIR "/sd/node/subghz"
#define SUB_DBM_MIN (-9)
#define SUB_DBM_MAX 10

typedef struct {
    uint32_t id;
    sub_signal_t signal;
    int32_t edges[SUB_EDGES];
} clip_t;

static SemaphoreHandle_t lock;
static clip_t *clips;
static int32_t *edges;
static void *decoder;
static sub_saved_t files[SUB_FILES];
static unsigned nfiles, file_seq;
static struct { uint32_t id, time; int status; } save_result;
static mtx_state gate = {.dbm = SUB_DBM_MIN};
static uint32_t epoch, next_check;
static sub_tx_view_t view = {.dbm = SUB_DBM_MIN};
static lr2021_iq_tx tx;
static uint32_t tx_epoch, tx_id;
static bool tx_stopped;
static int8_t *iq;
static char *line;
static int32_t *card_edges;

static uint32_t now_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000); }
static void take(void) { xSemaphoreTake(lock, portMAX_DELAY); }
static void give(void) { xSemaphoreGive(lock); }
static const char *protocol(const sub_signal_t *s) { return s->proto[0] ? s->proto : s->dev ? "2-FSK" : "OOK"; }

static void describe(const int32_t *raw, sub_signal_t *s) { sub_describe(raw, s, decoder); }
static void record(unsigned slot, uint32_t id, const sub_signal_t *s, const int32_t *raw, bool announce)
{
    take();
    clip_t *c = &clips[slot];
    c->id = id;
    c->signal = *s;
    memcpy(c->edges, raw, s->n * sizeof(raw[0]));
    give();
    if(s->key && s->proto[0]) map_heard(MAP_SENSOR, s->key, s->proto, now_ms());
    if(announce) node_emit("SG heard %lu %lu %s %lu %lu %u %s %s", (unsigned long)id,
                          (unsigned long)s->hz, s->dev ? "fsk" : "ook", (unsigned long)s->baud,
                          (unsigned long)s->dev, s->n, protocol(s), s->value[0] ? s->value : "-");
}

void sub_census_setup(void)
{
    if(!lock) return;
    if(!edges) edges = heap_caps_malloc(SUB_EDGES * sizeof(*edges), MALLOC_CAP_SPIRAM);
    if(!clips) clips = heap_caps_calloc(SIG_MAX, sizeof(*clips), MALLOC_CAP_SPIRAM);
    if(!decoder) decoder = heap_caps_malloc(sub_workspace_bytes(), MALLOC_CAP_SPIRAM);
    if(!edges || !clips || !decoder) { node_emit("ER sub capture memory"); return; }
    CEN.edges = edges;
    CEN.describe = describe;
    CEN.record = record;
}

static unsigned plot_edges(const int32_t *raw, unsigned n, uint8_t out[SUB_PLOT])
{
    if(n > 48) n = 48;
    unsigned total = 0;
    for(unsigned i = 0; i < n; i++) total += (unsigned)abs(raw[i]);
    unsigned at = 0;
    memset(out, 0, SUB_PLOT);
    for(unsigned i = 0; i < n; i++) {
        const unsigned first = at * SUB_PLOT / total;
        at += (unsigned)abs(raw[i]);
        const unsigned last = (at * SUB_PLOT - 1) / total;
        for(unsigned x = first; x <= last; x++) out[x] |= raw[i] > 0 ? 2 : 1;
    }
    return total;
}

bool sub_plot(unsigned slot, uint32_t id, uint8_t out[SUB_PLOT], unsigned *us)
{
    if(!lock || !clips || slot >= SIG_MAX) return false;
    take();
    const clip_t *c = &clips[slot];
    if(!id || c->id != id || !c->signal.n) { give(); return false; }
    *us = plot_edges(c->edges, c->signal.n, out);
    give();
    return true;
}

unsigned sub_saved_count(void)
{
    if(!lock || !sd_mounted()) return 0;
    take(); const unsigned n = nfiles; give();
    return n;
}

bool sub_saved_get(unsigned i, sub_saved_t *out)
{
    if(!lock || !sd_mounted()) return false;
    take();
    const bool ok = i < nfiles;
    if(ok) *out = files[i];
    give();
    return ok;
}

static bool filename(const char *name)
{
    if(!name) return false;
    const size_t n = strlen(name);
    if(n <= 4 || n >= sizeof(files[0].file) || strcasecmp(name + n - 4, ".sub")) return false;
    for(size_t i = 0; i < n - 4; i++)
        if(!isalnum((unsigned char)name[i]) && name[i] != '-' && name[i] != '_') return false;
    return true;
}

static bool card_buffers(void)
{
    if(!card_edges) card_edges = heap_caps_malloc(SUB_EDGES * sizeof(*card_edges), MALLOC_CAP_SPIRAM);
    if(!line) line = heap_caps_malloc(SUBGHZ_FILE_LINE_BYTES, MALLOC_CAP_SPIRAM);
    return card_edges && line;
}

static void cache_file(const char *file, const sub_signal_t *s)
{
    unsigned at = 0;
    take();
    while(at < nfiles && strcasecmp(files[at].file, file) > 0) at++;
    if(at < SUB_FILES) {
        if(at == nfiles || strcasecmp(files[at].file, file)) {
            if(nfiles < SUB_FILES) nfiles++;
            memmove(files + at + 1, files + at, (nfiles - at - 1) * sizeof(*files));
            snprintf(files[at].file, sizeof(files[at].file), "%s", file);
        }
        files[at].signal = *s;
        plot_edges(card_edges, s->n, files[at].plot);
    }
    give();
}

static bool load(const char *file, sub_signal_t *s)
{
    char path[sizeof(SUB_DIR) + sizeof(files[0].file)];
    snprintf(path, sizeof(path), SUB_DIR "/%.32s", file);
    return sub_load(path, s, card_edges, line);
}

static void catalog(void)
{
    take(); nfiles = 0; give();
    if(!sd_mounted() || !card_buffers()) return;
    DIR *d = opendir(SUB_DIR);
    if(!d) return;
    const struct dirent *e;
    while((e = readdir(d))) {
        if(!filename(e->d_name)) continue;
        char *end;
        const unsigned long seq = strtoul(e->d_name, &end, 10);
        if(end > e->d_name && *end == '-' && seq <= 99999999 && seq > file_seq) file_seq = (unsigned)seq;
        sub_signal_t s;
        if(!load(e->d_name, &s)) continue;
        /* 0.13.0 could persist a Schrader label for an invalid preamble. */
        if(!strcmp(s.proto, "Schrader")) {
            s.proto[0] = 0;
            if(!decoder) decoder = heap_caps_malloc(sub_workspace_bytes(), MALLOC_CAP_SPIRAM);
            describe(card_edges, &s);
        }
        cache_file(e->d_name, &s);
    }
    closedir(d);
}

void sub_init(void)
{
    lock = xSemaphoreCreateMutex();
    if(lock) catalog();
}

static bool copy_clip(uint32_t id, sub_signal_t *s)
{
    if(!id || !clips) return false;
    take();
    bool found = false;
    for(unsigned i = 0; i < V.sig_n && i < SIG_MAX; i++) {
        const clip_t *c = &clips[i];
        if(c->id != id || V.sig[i].id != id || !V.sig[i].n || V.sig_clear) continue;
        *s = c->signal;
        memcpy(card_edges, c->edges, s->n * sizeof(*card_edges));
        found = true;
        break;
    }
    give();
    return found;
}

static void refresh_gate(void)
{
    view.armed = gate.armed;
    view.hot = gate.latch;
    view.dbm = gate.dbm;
}

static void update_gate(bool sample)
{
    const bool up = link_up();
    const unsigned gen = link_generation();
    const float c = sample ? node_pa_c_fresh(MTX_SEND_AGE_MS) : NAN;
    take();
    const bool lost = mtx_link_lost(&gate, up, gen);
    if(lost) mtx_disarm(&gate);
    const bool hot = mtx_tick(&gate, c, now_ms());
    if(lost || hot) { epoch++; refresh_gate(); }
    give();
    if(lost) node_emit("SG disarm link");
    if(hot) node_emit("SG latch %.1f", (double)c);
    if(lost || hot) V.poke++;
}

void sub_tick(void)
{
    if(!lock) return;
    const uint32_t ms = now_ms();
    take();
    const bool sample = (gate.armed || gate.latch) && (int32_t)(ms - next_check) >= 0;
    if(sample) next_check = ms + MTX_TICK_MS;
    give();
    update_gate(sample);
}

sub_tx_view_t sub_tx_view(void)
{
    if(!lock) return (sub_tx_view_t){0};
    take(); const sub_tx_view_t v = view; give();
    return v;
}

static void arm(int argc, char **argv)
{
    const char *verb = argv[1];
    if(!node_cmd_from_host()) { node_emit("ER sub %s host only", verb); return; }
    const bool by_link = node_cmd_from_link();
    if(!strcmp(verb, "disarm")) {
        take(); mtx_disarm(&gate); epoch++; refresh_gate(); give();
        V.poke++;
        node_emit("OK sub disarm");
        return;
    }
    int dbm;
    if(argc > 3 || mtx_parse_dbm(argc == 3 ? argv[2] : NULL, &dbm) ||
       dbm < SUB_DBM_MIN || dbm > SUB_DBM_MAX) {
        node_emit("ER sub arm power %d..%d dBm", SUB_DBM_MIN, SUB_DBM_MAX);
        return;
    }
    const unsigned gen = link_generation();
    float c = node_pa_c_fresh(0);
    for(int i = 0; i < 3 && isnan(c); i++) { vTaskDelay(pdMS_TO_TICKS(5)); c = node_pa_c_fresh(0); }
    if(by_link && (!link_up() || gen != link_generation())) { node_emit("ER sub arm link"); return; }
    take();
    const mtx_why why = mtx_arm(&gate, dbm, by_link, gen, c, now_ms());
    if(why != MTX_NOPA) epoch++;
    refresh_gate();
    give();
    V.poke++;
    if(why != MTX_GO) node_emit("ER sub arm %s", mtx_why_name(why));
    else node_emit("OK sub arm %d pa=%.1f by=%s", dbm, (double)c, by_link ? "link" : "usb");
}

static unsigned number(const char *s)
{
    if(!s || !isdigit((unsigned char)*s)) return 0;
    char *end;
    errno = 0;
    const unsigned long n = strtoul(s, &end, 10);
    return errno || *end || n > UINT32_MAX ? 0 : (unsigned)n;
}

int sub_save_result(uint32_t id, uint32_t since)
{
    if(!lock) return -1;
    take();
    const int result = save_result.id == id && (int32_t)(save_result.time - since) >= 0 ? save_result.status : 0;
    give();
    return result;
}

static void save_complete(uint32_t id, int status)
{
    take();
    save_result = (typeof(save_result)){.id = id, .time = now_ms(), .status = status};
    give();
    V.poke++;
}

static void save(uint32_t id, const char *name)
{
    const char *err;
    if(!sd_mounted()) err = "no sd";
    else if(name && !filename(name)) err = "filename";
    else if(!card_buffers()) err = "memory";
    else {
        sub_signal_t s;
        if(!copy_clip(id, &s)) err = "capture gone";
        else if(!job_storage_idle()) err = "stop radio first";
        else {
            char file[sizeof(files[0].file)], path[sizeof(SUB_DIR) + sizeof(file)];
            if(mkdir(SUB_DIR, 0755) && errno != EEXIST) { err = "directory"; goto fail; }
            if(name) snprintf(file, sizeof(file), "%s", name);
            else {
                char tag[sizeof(s.proto)];
                snprintf(tag, sizeof(tag), "%s", protocol(&s));
                for(char *p = tag; *p; p++) if(!isalnum((unsigned char)*p)) *p = '-';
                snprintf(file, sizeof(file), "%08u-%s.sub", ++file_seq, tag);
            }
            snprintf(path, sizeof(path), SUB_DIR "/%.32s", file);
            if(!sub_write(path, &s, card_edges)) { err = "write or exists"; goto fail; }
            cache_file(file, &s);
            save_complete(id, 1);
            node_emit("SG saved %lu %s %lu %s %u", (unsigned long)id, file, (unsigned long)s.hz, protocol(&s), s.n);
            return;
        }
    }
fail:
    save_complete(id, -1);
    node_emit("ER sub save %lu %s", (unsigned long)id, err);
}

static const char *refusal(uint32_t requested_epoch)
{
    if(gate.latch) return "hot";
    if(!gate.armed || requested_epoch != epoch) return "disarmed";
    if(!gate.pa_ok || now_ms() - gate.pa_ms > MTX_STALE_MS) return "nopa";
    return NULL;
}

/* Caller holds lock. Keep progress attached to the request that owns it. */
static void replay_target(const char *file, uint32_t id)
{
    view.id = id;
    snprintf(view.file, sizeof(view.file), "%.32s", file ? file : "");
}

static void replay(const char *file, uint32_t id, unsigned repeats)
{
    if(node_cmd_from_app()) { node_emit("ER sub replay host or OLED only"); return; }
    update_gate(true);
    take();
    const uint32_t requested_epoch = epoch;
    const char *err = view.sending ? "busy" : refusal(requested_epoch);
    give();
    sub_signal_t s;
    if(err) goto fail;
    if(!repeats || repeats > SUB_REPEAT_MAX) { err = "repeats 1..8"; goto fail; }
    if(!card_buffers()) { err = "memory"; goto fail; }
    if(file) {
        if(!sd_mounted()) { err = "no sd"; goto fail; }
        if(!filename(file)) { err = "filename"; goto fail; }
        if(!job_storage_idle()) { err = "stop radio first"; goto fail; }
        if(!load(file, &s)) { err = "invalid raw file"; goto fail; }
    } else if(!copy_clip(id, &s)) { err = "capture gone"; goto fail; }
    if(s.hz < 100000000u || s.hz >= MTX_LF_MAX_HZ) { err = "LF PA tuning"; goto fail; }
    if(!iq) iq = heap_caps_malloc(2 * LR2021_IQ_TX_MAX_SAMPLES, MALLOC_CAP_SPIRAM);
    if(!iq) { err = "memory"; goto fail; }
    uint32_t rate;
    const size_t pairs = sub_iq(&s, card_edges, &rate, iq, LR2021_IQ_TX_MAX_SAMPLES);
    if(!pairs) { err = "capture timing"; goto fail; }
    take();
    err = refusal(requested_epoch);
    if(!err) {
        tx = (lr2021_iq_tx){.samples = iq, .pairs = pairs, .repeats = 1, .rate_hz = rate,
                            .frequency_hz = s.hz, .power_half_db = 2 * gate.dbm, .pa = LR2021_IQ_PA_LF};
        replay_target(file, id);
        view.done = 0;
        view.total = repeats;
        view.sending = true;
        view.result[0] = 0;
        tx_stopped = false;
        tx_epoch = requested_epoch;
        tx_id = id;
    }
    give();
    if(err) goto fail;
    if(job_replay(s.hz)) { sub_replay_abort("radio busy"); return; }
    V.poke++;
    return;
fail:
    if(!file) node_emit("ER sub play %lu %s", (unsigned long)id, err);
    else node_emit("ER sub replay %s", err);
    take();
    if(!view.sending) {
        replay_target(file, id);
        view.done = view.total = 0;
        snprintf(view.result, sizeof(view.result), "%s", err);
    }
    give();
    V.poke++;
}

void sub_replay_stop(void)
{
    if(!lock) return;
    take();
    if(view.sending) tx_stopped = true;
    give();
}

void sub_replay_abort(const char *why)
{
    take();
    view.sending = false;
    snprintf(view.result, sizeof(view.result), "%s", why);
    const unsigned done = view.done, total = view.total;
    give();
    node_emit("SG tx %s %u/%u", why, done, total);
    V.poke++;
}

void sub_replay_run(volatile bool *stop)
{
    const unsigned total = sub_tx_view().total;
    node_emit("SG tx start %u id=%lu hz=%lu dbm=%d", total, (unsigned long)tx_id,
              (unsigned long)tx.frequency_hz, tx.power_half_db / 2);
    for(unsigned i = 0; i < total; i++) {
        update_gate(true);
        take();
        const char *why = (*stop || tx_stopped) ? "stopped" : refusal(tx_epoch);
        give();
        if(why) { sub_replay_abort(why); return; }
        lr2021_iq_tx_result r;
        const int e = lr2021_iq_transmit(radio_hal_n(0), radio_board_n(0), &tx, &r);
        if(e) {
            node_emit("SG radio %d flags=%02X irq=%08lX gap=%lu", e, r.tx_flags,
                      (unsigned long)r.irq, (unsigned long)r.max_service_gap_us);
            sub_replay_abort("radio error");
            return;
        }
        take(); view.done = i + 1; give();
        node_emit("SG tx repeat %u/%u us=%lu", i + 1, total, (unsigned long)r.elapsed_us);
        V.poke++;
        vTaskDelay(pdMS_TO_TICKS(25));
    }
    sub_replay_abort("done");
}

void sub_cmd(int argc, char **argv)
{
    if(!lock) { node_emit("ER sub memory"); return; }
    const char *verb = argc > 1 ? argv[1] : "stat";
    if(!strcmp(verb, "arm") || !strcmp(verb, "disarm")) arm(argc, argv);
    else if(!strcmp(verb, "stat")) {
        sub_tick();
        const sub_tx_view_t v = sub_tx_view();
        node_emit("SG stat armed=%d hot=%d dbm=%d sending=%d repeat=%u/%u", v.armed, v.hot,
                  v.dbm, v.sending, v.done, v.total);
    } else if(!strcmp(verb, "save") && (argc == 3 || argc == 4)) save(number(argv[2]), argc == 4 ? argv[3] : NULL);
    else if(!strcmp(verb, "replay") && (argc == 3 || argc == 4))
        replay(argv[2], 0, argc == 4 ? number(argv[3]) : 1);
    else if(!strcmp(verb, "play") && (argc == 3 || argc == 4))
        replay(NULL, number(argv[2]), argc == 4 ? number(argv[3]) : 1);
    else if((!strcmp(verb, "list") || !strcmp(verb, "refresh")) && argc == 2) {
        if(job_current() == JOB_IDLE) catalog();
        const unsigned n = sub_saved_count();
        if(!strcmp(verb, "list")) {
            for(unsigned i = 0; i < n; i++) {
                sub_saved_t f;
                if(sub_saved_get(i, &f)) node_emit("SG file %s %lu %s %u", f.file,
                    (unsigned long)f.signal.hz, protocol(&f.signal), f.signal.n);
            }
            node_emit("OK sub list %u", n);
        }
        V.poke++;
    } else node_emit("ER sub usage: sub stat|arm [dBm]|disarm|save ID [NAME.sub]|list|replay NAME.sub [N]|play ID [N]");
}
