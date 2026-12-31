#include "ln_run.h"
#include "ln_net.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "ls_sdcard.h"
#include "../ls_app.h"
#include "../ls_freqs.h"
#include "../ls_node_lines.h"
#include "../ls_tui_screen.h"
#include "../ls_tune_to.h"
#include "../../../../main/ls_wifi.h"
#ifdef ESP_PLATFORM
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/task.h"
#include "../ls_mod.h"
#include "ls_nvs_safe.h"
#include "ls_task_reap.h"
#include "nvs.h"
#endif
#ifndef LN_DIR
#define LN_DIR "/sdcard/learn"
#endif
#ifdef _WIN32
#include <direct.h>
#define mkdir(p, m) _mkdir(p)
#endif

#define FILE_NAME LN_DIR "/signals.jsonl"
#define FILE_NEW  LN_DIR "/signals.new"
#define SEC 1000000ll


static ln_store_t *S;
static bool s_visible;

/* ------------------------------------------------------- what is kept -- */

typedef struct {
    uint16_t version;
    uint8_t  sort, all;
    uint32_t told_n, told[LN_TOLD];
    char     host[16], key[LN_KEY];
} keep_t;
static EXT_RAM_BSS_ATTR keep_t K;
static bool s_keep_read;

#ifdef ESP_PLATFORM
static esp_err_t keep_job(void *write)
{
    nvs_handle_t h;
    esp_err_t e = nvs_open("learn", write ? NVS_READWRITE : NVS_READONLY, &h);
    if (e) return e;
    size_t n = sizeof(K);
    if (write) { e = nvs_set_blob(h, "v1", &K, n); if (!e) e = nvs_commit(h); }
    else { e = nvs_get_blob(h, "v1", &K, &n); if (!e && n != sizeof(K)) e = ESP_ERR_INVALID_SIZE; }
    nvs_close(h);
    return e;
}
static bool keep_io(bool write) { return ls_nvs_run(keep_job, write ? &K : NULL, 0) == ESP_OK; }
#else
/* The bench keeps it in a file, so that a restart can be tried. */
static bool keep_io(bool write)
{
    FILE *f = fopen(LN_DIR "/keep.bin", write ? "wb" : "rb");
    if (!f) return false;
    const bool ok = (write ? fwrite(&K, sizeof(K), 1, f) : fread(&K, sizeof(K), 1, f)) == 1;
    fclose(f);
    return ok;
}
#endif
static void keep(void)
{
    if (S) { memcpy(K.told, S->told, sizeof(K.told)); K.told_n = S->told_n; }
    K.version = 1;
    keep_io(true);
}
static void keep_read(void)
{
    if (s_keep_read) return;
    s_keep_read = true;
    if (!keep_io(false) || K.version != 1 || K.sort >= LN_SORTS) memset(&K, 0, sizeof(K));
    K.host[sizeof(K.host) - 1] = K.key[sizeof(K.key) - 1] = 0;
}

ln_store_t *ln_store(void)
{
    if (!S) {
        keep_read();
        S = heap_caps_calloc(1, sizeof(*S), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (S) { memcpy(S->told, K.told, sizeof(S->told)); S->told_n = K.told_n; }
    }
    return S;
}

uint8_t ln_sort(void) { keep_read(); return K.sort; }
void ln_set_sort(uint8_t by) { if (by < LN_SORTS && by != K.sort) { K.sort = by; keep(); } }
bool ln_all(void) { return K.all; }
void ln_set_all(bool on) { if (K.all != on) { K.all = on; keep(); } }
const char *ln_host(void) { return K.host; }
const char *ln_key_set(void) { return K.key[0] ? "SET" : "NONE"; }

/* ------------------------------------------------ the card and the net -- */

typedef enum { J_NONE, J_LOAD, J_SAVE, J_PULL } job_t;
static struct {
    atomic_int state;                   /* 0 idle, 1 running, 2 done */
    job_t    kind;
    bool     ok;
    ln_row_t *row;                      /* SAVE: a copy of the rows */
    int      n;
    uint32_t seq, tab, change;
    char    *text;                      /* LOAD, PULL: lines */
    size_t   len, at;
    char     host[16], key[LN_KEY];
    ln_talk_t talk;
    ln_net_t  net;
} J;
static bool s_loaded, s_wifi_mute;
static uint32_t s_on_card;              /* S->change as it is on the card */
static int64_t s_saved_us, s_hurry_us;

static void *room(size_t n) { return heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT); }

static void work(void)
{
    if (J.kind == J_LOAD) {
        FILE *f = fopen(FILE_NAME, "rb");
        if (!f) f = fopen(FILE_NEW, "rb");      /* the power went between the two steps of a save */
        J.ok = true;
        if (f) {
            fseek(f, 0, SEEK_END);
            const long n = ftell(f);
            rewind(f);
            if (n > 0 && n <= (LN_ROWS + 1) * LN_LINE && (J.text = room((size_t)n + 1)) != NULL) {
                J.len = fread(J.text, 1, (size_t)n, f);
                J.text[J.len] = 0;
            }
            fclose(f);
        }
    } else if (J.kind == J_SAVE) {
        char line[LN_LINE];
        mkdir(LN_DIR, 0777);
        FILE *f = fopen(FILE_NEW, "wb");
        J.ok = f && fprintf(f, "{\"v\":1,\"t\":\"end\",\"seq\":%lu,\"more\":0,\"tab\":\"%08lx\"}\n", (unsigned long)J.seq, (unsigned long)J.tab) > 0;
        for (int i = 0; J.ok && i < J.n; i++) {
            const int n = ln_format(&J.row[i], line, sizeof(line) - 1);
            line[n] = '\n';
            J.ok = !n || fwrite(line, 1, (size_t)n + 1, f) == (size_t)n + 1;
        }
        if (f && fclose(f)) J.ok = false;
        if (J.ok) { remove(FILE_NAME); J.ok = !rename(FILE_NEW, FILE_NAME); }
    } else if (J.kind == J_PULL) {
        const size_t cap = 96u * 1024u;
        J.text = room(cap + 1);
        J.net = J.text ? ln_net_pull(J.host, LN_PORT, &J.talk, J.text, cap, &J.len) : LN_NET_AWAY;
    }
    atomic_store(&J.state, 2);
}

#ifdef ESP_PLATFORM
static void task(void *arg)
{
    (void)arg;
    work();
#if LS_MODULE_BUILD
    ls_mod_task_exit("learn", true);
#else
    ls_task_retire_self();
#endif
}
#endif

static bool start(job_t kind)
{
    J.kind = kind;
    J.at = J.len = 0;
    atomic_store(&J.state, 1);
#ifdef ESP_PLATFORM
#if LS_MODULE_BUILD
    if (!ls_mod_hold("learn")) { atomic_store(&J.state, 0); return false; }
#endif
    /* The card and sockets only: no flash, so the stack may be in PSRAM. */
    if (xTaskCreateWithCaps(task, "learn", 7168, NULL, 1, NULL, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
#if LS_MODULE_BUILD
        ls_mod_drop("learn");
#endif
        atomic_store(&J.state, 0);
        return false;
    }
#else
    work();
#endif
    return true;
}
static bool idle(void) { return atomic_load(&J.state) == 0; }

/* ------------------------------------------------------------ the lines -- */

static uint32_t s_ack[LN_ACKS], s_find[LN_ACKS], s_more, s_look;
static int s_acks, s_finds;
static int64_t s_find_us, s_find0_us;   /* the last and the first one waiting to be told */
static int s_born;                      /* rows that were not here before and are not told yet */
static bool s_tab_ok;                   /* the 1W on the link has said which table it has */

static ln_row_t *put(const ln_msg_t *m)
{
    const bool was = ln_find(S, m->row.id);
    ln_row_t *r = ln_put(S, m);
    if (r && !was && ln_tellable(r)) s_born++;
    return r;
}

static void new_table(uint32_t tab)
{
    bool wait[LN_ACKS];
    for (int i = 0; i < s_finds; i++) wait[i] = !ln_was_told(S, s_find[i]);
    ln_new_table(S, tab);
    for (int i = 0; i < s_finds; i++) {         /* these are still to be told */
        ln_row_t *r = ln_find(S, s_find[i]);
        if (r && wait[i]) r->flags &= (uint8_t)~LN_F_TOLD;
    }
    s_born = s_finds;
}

static void ack(uint32_t id)
{
    for (int i = 0; i < s_acks; i++) if (s_ack[i] == id) return;
    if (s_acks < LN_ACKS) s_ack[s_acks++] = id;
}

/* `learn test find` at the 1W: the banner and TUNE as with any other, and it
   goes into no table. */
static EXT_RAM_BSS_ATTR ln_row_t s_test;
static bool s_test_due;
static const ln_row_t *row_of(uint32_t id)
{
    const ln_row_t *r = S && id ? ln_find(S, id) : NULL;
    return r ? r : id && id == s_test.id ? &s_test : NULL;
}

static void found(const ln_msg_t *m, int64_t now)
{
    if (m->test) { s_test = m->row; s_test_due = true; return; }
    const uint32_t id = m->row.id;
    const ln_row_t *r = put(m);
    if (ln_was_told(S, id) || !r || !ln_tellable(r)) { ack(id); return; }
    for (int i = 0; i < s_finds; i++) if (s_find[i] == id) return;
    if (!s_finds && !s_more) s_find0_us = now;
    if (s_finds < LN_ACKS) s_find[s_finds++] = id;
    s_find_us = now;
}

/* Rows by Bluetooth, sixteen a time: as many as the line buffer holds. */
#define PAGE 16
static bool s_want, s_ask;
static uint32_t s_from, s_top, s_lost0, s_bad;
static int s_tries, s_redo;
static int64_t s_ask_us, s_mute_us, s_synced_us;
static bool s_linked, s_deaf;           /* deaf: linked, but this 1W has no LEARN */

/* Which table a page is from comes in its last line. Merged before that, the
   rows of a new one would undo what is kept here, an IGNORE for instance. So
   the page waits for its end, and finds for the first answer on this link. */
static EXT_RAM_BSS_ATTR ln_msg_t s_page[PAGE + 8], s_held[LN_ACKS];
static int s_pages, s_helds;

static void take_page(void)
{
    for (int i = 0; i < s_pages; i++) {
        const ln_msg_t *m = &s_page[i];
        if (m->into || !m->row.hz) ln_gone(S, m->row.id, m->into);
        else put(m);
    }
    s_pages = 0;
}
static void let_go(int64_t now)
{
    for (int i = 0; i < s_helds; i++) found(&s_held[i], now);
    s_helds = 0;
}

static void ended(const ln_msg_t *m, int64_t now)
{
    if (!s_ask) return;
    s_ask = false;
    s_tries = 0;
    s_deaf = false;
    s_tab_ok = true;
    if (ln_other_table(S, m->tab, m->seq, s_from)) {
        new_table(m->tab);
        let_go(now);
        s_redo = 0;
        s_want = true;
        return;
    }
    if (m->tab) S->tab = m->tab;
    take_page();
    let_go(now);
    if ((s_bad || ls_node_lines_lost() != s_lost0) && s_redo++ < 2) return;     /* that page again */
    s_redo = 0;
    if (m->more && s_top > s_from) { S->seq = s_top; return; }
    s_want = false;
    if (!m->more) S->seq = m->seq;
    s_synced_us = now;
}

static void heard(const char *line, int64_t now)
{
    static EXT_RAM_BSS_ATTR ln_msg_t m;
    const ln_kind_t k = ln_parse(line, &m);
    switch (k) {
    case LN_SIG:
    case LN_GONE:
        if (k == LN_GONE) m.row.hz = 0;
        if (!s_ask) break;                      /* nobody asked: the next page has it */
        if (s_pages == (int)(sizeof(s_page) / sizeof(s_page[0]))) { s_bad++; break; }
        s_page[s_pages++] = m;
        if (m.seq > s_top) s_top = m.seq;
        break;
    case LN_FIND:
        if (s_tab_ok || s_deaf || m.test) found(&m, now);
        else if (s_helds < LN_ACKS) s_held[s_helds++] = m;      /* the 1W keeps what was not answered */
        break;
    case LN_FINDS:
        if (!s_finds && !s_more) s_find0_us = now;
        s_more += m.n < 1000 ? m.n : 1000;
        s_find_us = now;
        s_want = true;
        break;
    case LN_END: ended(&m, now); break;
    case LN_BAD: s_bad++; break;
    default: break;
    }
}

/* Before the lines are read: the first of a link belong to the new one. */
static void link_edge(int64_t now)
{
    const bool up = ls_node_linked();
    if (up == s_linked) return;
    if (!up) let_go(now);
    s_linked = s_want = up;
    s_ask = s_deaf = s_tab_ok = false;
    s_tries = s_pages = 0;
    s_mute_us = 0;
}

static void say_to_node(int64_t now)
{
    char t[LS_NODE_SAY];
    if (!s_linked) return;
    if (s_ask && now - s_ask_us > 6 * SEC) {
        s_ask = false;
        if (++s_tries >= 3) { s_tries = 0; s_deaf = true; s_want = false; let_go(now); s_mute_us = now + 60 * SEC; }
    }
    if (s_acks) {
        snprintf(t, sizeof(t), "learn ack %08lx", (unsigned long)s_ack[0]);
        if (ls_node_say(t)) memmove(s_ack, s_ack + 1, sizeof(s_ack[0]) * (size_t)--s_acks);
        return;
    }
    if (s_look) {
        snprintf(t, sizeof(t), "learn look %08lx", (unsigned long)s_look);
        if (ls_node_say(t)) s_look = 0;
        return;
    }
    for (int i = 0; s_tab_ok && i < S->n; i++) {
        if (!(S->row[i].flags & LN_F_IGNORE) || !S->row[i].seq) continue;      /* 0: a new table that may not have it */
        snprintf(t, sizeof(t), "learn ignore %08lx", (unsigned long)S->row[i].id);
        if (ls_node_say(t)) { S->row[i].flags &= (uint8_t)~LN_F_IGNORE; S->change++; }
        return;
    }
    if (s_ask || !s_want || now < s_mute_us) return;
    snprintf(t, sizeof(t), "learn db %lu %d", (unsigned long)S->seq, PAGE);
    if (!ls_node_say(t)) return;
    s_ask = true;
    s_ask_us = now;
    s_from = s_top = S->seq;
    s_pages = 0;
    s_bad = 0;
    s_lost0 = ls_node_lines_lost();
}

/* ------------------------------------------------------------- the jobs -- */

static ln_net_t s_net;
static bool s_wifi_ok;                  /* the last pull went through */
static int64_t s_net_us;

/* Some lines of what a job brought; a thousand would hold the frame. */
static bool feed(int64_t now)
{
    static EXT_RAM_BSS_ATTR ln_msg_t m;
    for (int k = 0; k < 40 && J.at < J.len; k++) {
        char *p = J.text + J.at;
        const size_t n = strcspn(p, "\n");
        p[n] = 0;
        J.at += n + 1;
        const ln_kind_t what = ln_parse(p, &m);
        if (J.kind == J_PULL) {
            if (what == LN_SIG) put(&m);
            if (what == LN_GONE) ln_gone(S, m.row.id, m.into);
            if (what == LN_FIND) found(&m, now);
            continue;
        }
        if (what == LN_END) {
            J.tab = m.tab;
            if (!S->seq && (!S->tab || S->tab == m.tab)) { S->seq = m.seq; S->tab = m.tab; }
        }
        if (what != LN_SIG) continue;
        /* A card put in later can hold rows of a table the 1W no longer has. */
        const bool old = S->tab && J.tab && S->tab != J.tab;
        if (old) {
            m.row.seq = 0;
            m.row.n0 = m.row.n;
            m.row.flags |= LN_F_TOLD;
            if (m.row.state == LN_IGNORED) m.row.flags |= LN_F_IGNORE;
        }
        ln_row_t *r = ln_find(S, m.row.id);
        if (r) {                        /* the 1W was quicker than the card */
            r->flags |= m.row.flags & (LN_F_TOLD | LN_F_SAVED);
            if (old && (m.row.state == LN_IGNORED) != (r->state == LN_IGNORED)) { r->state = m.row.state; r->flags ^= LN_F_IGNORE; }
        } else ln_put(S, &m);
    }
    return J.at < J.len;
}

static void jobs(int64_t now)
{
    if (atomic_load(&J.state) == 2) {
        /* Rows of a pull only once a page's end said that the table is the same. */
        const bool sure = J.kind != J_PULL || J.net == LN_NET_OK || J.net == LN_NET_MORE;
        if (J.text && sure && feed(now)) return;
        if (J.kind == J_LOAD) { s_loaded = true; if (!s_on_card) s_on_card = S->change; }
        if (J.kind == J_SAVE) { s_saved_us = now; if (J.ok) s_on_card = J.change; }
        if (J.kind == J_PULL) {
            s_net = J.net;
            s_net_us = now;
            s_wifi_ok = s_net == LN_NET_OK || s_net == LN_NET_MORE || s_net == LN_NET_RESTART;
            if (s_net == LN_NET_KEY) s_wifi_mute = true;        /* three wrong ones and it closes for five minutes */
            if (J.talk.spoke) s_acks = 0;
            if (s_net == LN_NET_RESTART) new_table(J.talk.tab);
            else if (s_wifi_ok) { S->seq = J.talk.top; S->tab = J.talk.tab; }
            s_want = s_net == LN_NET_MORE || s_net == LN_NET_RESTART;
            if (s_net == LN_NET_OK) s_synced_us = now;
        }
        heap_caps_free(J.text);
        heap_caps_free(J.row);
        J.text = NULL;
        J.row = NULL;
        atomic_store(&J.state, 0);
    }
    if (!idle()) return;
    const bool card = ls_sdcard_mounted();
    if (!s_loaded) {
        if (card) start(J_LOAD);
        return;
    }
    if (card && S->change != s_on_card && ((s_hurry_us && now >= s_hurry_us) || now - s_saved_us > 60 * SEC)) {
        s_hurry_us = 0;
        s_saved_us = now;
        J.row = room(sizeof(ln_row_t) * (size_t)(S->n + 1));
        if (!J.row) return;
        memcpy(J.row, S->row, sizeof(ln_row_t) * (size_t)S->n);
        J.n = S->n;
        J.seq = S->seq;
        J.tab = S->tab;
        J.change = S->change;
        if (!start(J_SAVE)) { heap_caps_free(J.row); J.row = NULL; }
        return;
    }
    if (s_want && !ls_node_linked() && K.host[0] && K.key[0] && !s_wifi_mute && s_visible) {
        char ip[16] = "";
        ls_wifi_sta_ip(ip, sizeof(ip));
        if (!ip[0]) return;
        s_want = false;
        snprintf(J.host, sizeof(J.host), "%s", K.host);
        snprintf(J.key, sizeof(J.key), "%s", K.key);
        J.talk = (ln_talk_t){ .key = J.key, .from = S->seq, .tab = S->tab, .acks = s_acks };
        memcpy(J.talk.ack, s_ack, sizeof(s_ack));
        start(J_PULL);
    }
}

/* ----------------------------------------------------------- the banner -- */

static uint32_t s_wanted;
static char s_msg[96];
static bool s_said;

static void open_page(void) { ls_app_open_id("learn"); }
/* By the app: in a module the screen's own symbol is not the one the router
   has. */
static int page_index(void)
{
    const ls_app_t *a = ls_app_by_id("learn");
    return a && a->screen ? ls_tui_screen_index_of(a->screen) : -1;
}

static void activated(uint32_t id, int action)
{
    if (!id) { ln_set_sort(LN_BY_NEW); open_page(); }
    else if (action == 1) ln_open_in(id);
    else ln_tune(id);
}

static void one_signal(ls_notice_t *out, const ln_row_t *r, const char *title)
{
    char mhz[16], dbm[16] = "";
    ln_mhz(r->hz, mhz, sizeof(mhz));
    if (r->flags & LN_F_DBM) snprintf(dbm, sizeof(dbm), "  %d dBm", r->dbm);
    snprintf(out->title, sizeof(out->title), "%s", title);
    snprintf(out->body, sizeof(out->body), "%s MHz  %s%s", mhz, ln_title(r), dbm);
    snprintf(out->actions[0], sizeof(out->actions[0]), "TUNE");
    snprintf(out->actions[1], sizeof(out->actions[1]), "OPEN IN");
    out->item = r->id;
}

static void blank(ls_notice_t *out)
{
    memset(out, 0, sizeof(*out));
    out->screen = page_index();
    out->hue = out->accent = TUI_CYAN;
    out->steady = true;
    out->activate = activated;
}

static bool banner(ls_notice_t *out, int64_t now)
{
    if (s_test_due && !ls_notify_showing()) {
        s_test_due = false;
        blank(out);
        one_signal(out, &s_test, "TEST SIGNAL");
        return true;
    }
    if (!s_finds && !s_more) return false;
    /* Several at once are told together: wait for a moment without one. */
    if (now - s_find_us < 1200000 && now - s_find0_us < 6 * SEC) return false;
    if (ls_notify_showing()) return false;
    /* A 1W with a new table finds everything anew. Which table it is comes with
       its first answer, and which of a bare number of finds are new with the rows. */
    const bool sync = s_want || s_ask;
    if (s_linked && !s_deaf && (!s_tab_ok || (s_more && sync))) return false;
    int k = 0;
    for (int i = 0; i < s_finds; i++) {
        if (ln_was_told(S, s_find[i])) ack(s_find[i]);
        else s_find[k++] = s_find[i];
    }
    s_finds = k;
    if (s_linked && !s_deaf) {
        const int most = s_born > s_finds ? s_born - s_finds : 0;
        if (s_more > (uint32_t)most) s_more = (uint32_t)most;
    }
    if (!s_finds && !s_more) return false;
    blank(out);
    const int n = s_finds + (int)s_more;
    const ln_row_t *r = n == 1 && s_finds ? ln_find(S, s_find[0]) : NULL;
    if (r) one_signal(out, r, "NEW SIGNAL");
    else {
        snprintf(out->title, sizeof(out->title), "LEARN");
        snprintf(out->body, sizeof(out->body), "%d new signal%s", n, n == 1 ? "" : "s");
        snprintf(out->actions[0], sizeof(out->actions[0]), "SHOW");
    }
    for (int i = 0; i < s_finds; i++) { ln_tell(S, s_find[i]); ack(s_find[i]); }
    s_born = s_born > n ? s_born - n : 0;
    s_finds = 0;
    s_more = 0;
    if (ls_sdcard_mounted()) s_hurry_us = now + 2 * SEC;
    else keep();                        /* no card: the board itself remembers the last ones */
    return true;
}

bool ls_learn_poll(ls_notice_t *out)
{
    static int64_t again_us;
    const int64_t now = esp_timer_get_time();
    if (!ln_store()) return false;
    jobs(now);
    /* What came before a restart is on the card: read that first, or an old
       signal would be told as new. */
    if (!s_loaded && ls_sdcard_mounted()) return false;
    link_edge(now);
    for (int i = 0; i < PAGE; i++) {
        static EXT_RAM_BSS_ATTR char line[LN_LINE];
        if (!ls_node_lines_waiting()) break;
        if (ls_node_lines_next(line, sizeof(line))) heard(line, now);
    }
    if (s_visible && !s_deaf && !s_want && !s_ask && now - again_us > 30 * SEC) { again_us = now; s_want = true; }
    say_to_node(now);
    return banner(out, now);
}

bool ls_learn_release(void)
{
    if (s_visible || !idle() || s_finds || s_helds || s_more || s_acks || s_ask) return false;
    if (S && S->n) {
        if (!ls_sdcard_mounted()) return false;
        if (S->change != s_on_card) { s_hurry_us = 1; return false; }
    }
    heap_caps_free(S);
    S = NULL;
    s_loaded = false;
    s_on_card = 0;
    return true;
}

/* --------------------------------------------------------- for the page -- */

void ln_page(bool open)
{
    s_visible = open;
    if (open) s_want = !s_deaf || !s_linked;
    else if (S && S->change != s_on_card) s_hurry_us = 1;
}
void ln_sync(void) { s_want = true; s_mute_us = 0; s_wifi_mute = false; s_deaf = false; }

void ln_view(ln_state_view_t *v)
{
    char ip[16] = "";
    const bool bt = ls_node_linked();
    *v = (ln_state_view_t){ .synced_us = s_synced_us, .card = ls_sdcard_mounted() };
    v->busy = !idle() ? J.kind == J_PULL || J.kind == J_LOAD : bt && s_ask;
    if (bt) {
        v->via = LN_VIA_BT;
        if (s_deaf) v->trouble = "this 1W has no LEARN, update it";
        return;
    }
    if (K.host[0] && K.key[0]) {
        ls_wifi_sta_ip(ip, sizeof(ip));
        if (s_wifi_ok) v->via = LN_VIA_WIFI;
        v->trouble = !ip[0] ? "Wi-Fi is not joined" : !s_net_us ? NULL :
                     s_net == LN_NET_KEY ? "the 1W did not take the key" : s_net == LN_NET_AWAY ? "no 1W at that address" :
                     s_net == LN_NET_CUT ? "the 1W hung up" : NULL;
        return;
    }
    v->trouble = K.host[0] ? "the 1W's key is missing" : "no link to the 1W";
}

bool ln_set_host(const char *ip)
{
    if (ip[0] && !ln_private(ip)) return false;
    snprintf(K.host, sizeof(K.host), "%s", ip);
    s_net_us = 0;
    s_wifi_ok = false;
    keep();
    ln_sync();
    return true;
}
bool ln_set_key(const char *key)
{
    char k[LN_KEY] = "";
    if (key[0] && !ln_key_clean(key, k)) return false;
    memcpy(K.key, k, sizeof(K.key));
    s_net_us = 0;
    s_wifi_ok = false;
    keep();
    ln_sync();
    return true;
}

uint32_t ln_wanted(void) { const uint32_t id = s_wanted; s_wanted = 0; return id; }
bool ln_said(char *out, size_t n)
{
    if (!s_said) return false;
    s_said = false;
    snprintf(out, n, "%s", s_msg);
    return true;
}

static void said(const char *text)
{
    snprintf(s_msg, sizeof(s_msg), "%s", text);
    s_said = s_visible;
    if (s_visible) return;
    ls_notice_t note = { .screen = page_index(), .hue = TUI_RED, .accent = TUI_RED, .quiet = true, .steady = true };
    snprintf(note.title, sizeof(note.title), "NOT TUNED");
    snprintf(note.body, sizeof(note.body), "%s", text);
    ls_notify_post_quiet(&note);
}

/* `learn ignore` turns it on and off by turns at the 1W, so it is sent once
   for each change, and not at all when both were made before it was sent. */
bool ln_ignore(uint32_t id, char *msg, size_t n)
{
    ln_row_t *r = S ? ln_find(S, id) : NULL;
    if (!r) return false;
    const bool back = r->state == LN_IGNORED;
    r->state = back ? LN_LEARNING : LN_IGNORED;
    r->flags ^= LN_F_IGNORE;
    snprintf(msg, n, "%s%s", back ? "Listened to again" : "Ignored", ls_node_linked() ? "" : ". The 1W hears of it at the next link");
    S->change++;
    s_hurry_us = esp_timer_get_time() + 2 * SEC;
    return true;
}

bool ln_look(uint32_t id, char *msg, size_t n)
{
    if (!ls_node_linked()) return false;
    s_look = id;
    snprintf(msg, n, "The 1W goes there next");
    return true;
}

void ln_reread(void)
{
    if (S) ln_restart(S);
    ln_sync();
}

/* ------------------------------------------------- where a signal goes -- */

static const struct { uint8_t mode; const char *app, *say; } GOES[LN_TUNES] = {
    [LN_T_NFM] = { LS_FM_NFM, "fm", "RECEIVER NFM" }, [LN_T_WFM] = { LS_FM_WFM, "fm", "RECEIVER WFM" },
    [LN_T_AM] = { LS_FM_AM, "fm", "RECEIVER AM" }, [LN_T_PAGER] = { LS_FM_POCSAG, "fm", "PAGERS" },
    [LN_T_P25] = { LS_FM_P25, "p25", "P25" }, [LN_T_DMR] = { LS_FM_DMR, "p25", "P25 DMR" },
    [LN_T_AIS] = { LS_FM_AIS, "fm", "AIS" }, [LN_T_LORA] = { LS_FM_LORA, "labs", "LORA LABS" },
    [LN_T_OOK] = { LS_FM_OOK, "subghz", "SUB-GHZ" }, [LN_T_FSK] = { LS_FM_FSK, "subghz", "SUB-GHZ" },
    [LN_T_ZIGBEE] = { 0xff, "zigbee", "ZIGBEE" },
};

/* The entry of ls_tune_to's list that does what the 1W suggests, else its
   first one that is free. False: nothing on this board receives it now. */
static bool best(const ln_row_t *r, ls_tune_to_t *out, int *offers)
{
    ls_tune_to_t *l = calloc(LS_TUNE_TO_MAX, sizeof(*l));
    const uint8_t t = r->tune < LN_TUNES ? r->tune : LN_T_NONE;
    int at = -1;
    if (!l) return false;
    const int n = ls_tune_to_list(r->hz, LS_RSEL_NONE, "", l, LS_TUNE_TO_MAX);
    *offers = n;
    if (GOES[t].app) {
        for (int i = 0; i < n && at < 0; i++)
            if (!strcmp(l[i].app, GOES[t].app) && (GOES[t].mode == 0xff || l[i].mode == GOES[t].mode)) at = i;
        /* The app is there with another mode (pagers outside their usual
           bands, 2-FSK): the same radio, so its state holds. */
        for (int i = 0; i < n && at < 0; i++)
            if (GOES[t].mode != 0xff && !strcmp(l[i].app, GOES[t].app)) { at = i; l[i].mode = GOES[t].mode; }
    }
    for (int i = 0; i < n && at < 0; i++) if (!GOES[t].app && !l[i].busy) at = i;
    if (at < 0 && n && !GOES[t].app) at = 0;
    if (at >= 0) *out = l[at];
    free(l);
    return at >= 0;
}

void ln_tune_name(const ln_row_t *r, char *out, size_t n)
{
    ls_tune_to_t t;
    int offers;
    out[0] = 0;
    if (!best(r, &t, &offers)) return;
    if (GOES[r->tune].app) snprintf(out, n, "%s", GOES[r->tune].say);
    else if (!strcmp(t.label, "RECEIVER")) snprintf(out, n, "RECEIVER %s", ls_freq_mode_name(t.mode));
    else snprintf(out, n, "%s", t.label);
}

static uint32_t s_list_id;
static void here(uint32_t hz)
{
    (void)hz;
    s_wanted = s_list_id;
    if (!s_visible) open_page();
}

/* Nothing to offer: a list with HERE alone would be no choice, so its page
   says why instead. */
static void nothing(const ln_row_t *r)
{
    char mhz[16];
    const char *who = NULL, *app = GOES[r->tune].app;
    const ls_freq_t e = { .hz = r->hz, .mode = app && GOES[r->tune].mode != 0xff ? GOES[r->tune].mode : LS_FM_NFM };
    ln_mhz(r->hz, mhz, sizeof(mhz));
    if (app && !ls_app_by_id(app)) snprintf(s_msg, sizeof(s_msg), "%s MHz: the %s app is not here", mhz, GOES[r->tune].say);
    else if (r->hz <= 1766000000u && !ls_freqs_hears(&e, &who) && who) snprintf(s_msg, sizeof(s_msg), "%s MHz: %s", mhz, who);
    else snprintf(s_msg, sizeof(s_msg), "%s MHz: no radio here reaches it", mhz);
    s_said = true;
    s_wanted = r->id;
    if (!s_visible) open_page();
}

void ln_open_in(uint32_t id)
{
    const ln_row_t *r = row_of(id);
    ls_tune_to_t t;
    int offers = 0;
    if (!r) return;
    if (!best(r, &t, &offers) && !offers) { nothing(r); return; }
    s_list_id = id;
    ls_tune_to_open(r->hz, LS_RSEL_NONE, "its page", here, said);
}

void ln_tune(uint32_t id)
{
    ls_tune_to_t t;
    char msg[96] = "", mhz[16];
    int offers = 0;
    const ln_row_t *r = row_of(id);
    if (!r) return;
    ln_mhz(r->hz, mhz, sizeof(mhz));
    if (!best(r, &t, &offers)) {
        if (!offers) { nothing(r); return; }
        if (!ls_app_by_id(GOES[r->tune].app)) snprintf(msg, sizeof(msg), "The %s app is not here", GOES[r->tune].say);
        else snprintf(msg, sizeof(msg), "%s cannot take %s MHz now", GOES[r->tune].say, mhz);
    } else if (ls_tune_to_run(&t, r->hz, LS_RSEL_NONE, msg, sizeof(msg))) return;
    said(msg[0] ? msg : "It did not open");
    ln_open_in(id);
}

bool ln_save(uint32_t id, char *msg, size_t n)
{
    ln_row_t *r = S ? ln_find(S, id) : NULL;
    if (!r) return false;
    const char *mode = GOES[r->tune].app && GOES[r->tune].mode != 0xff ? ls_freq_mode_name(GOES[r->tune].mode) :
        r->mod == LN_OOK ? "OOK" : r->mod == LN_LORA ? "LORA" : r->mod == LN_AM ? "AM" : r->mod == LN_CW ? "CW" :
        r->mod == LN_2FSK || r->mod == LN_GFSK || r->mod == LN_4FSK ? "FSK" : "NFM";
    if (!ls_freqs_offer(r->hz, mode, r->name, "learn", msg, n)) return false;
    r->flags |= LN_F_SAVED;
    S->change++;
    return true;
}
