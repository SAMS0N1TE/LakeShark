/* DISSECT projects on the card. See ds_store.h. */
#include "ds_store.h"
#include "ds_core.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CAPS_DIR    ST_ROOT "/caps"
#define PROJ_DIR    ST_ROOT "/projects"
#define EXPORT_DIR  ST_ROOT "/exports"
#define SAVE_AFTER  1200u           /* ms without a change */
#define SAVE_LATEST 6000u           /* ms after the first one */
#define SAVE_AGAIN  10000u          /* after a save that failed */
#define CHUNK       (64u * 1024u)   /* the most one card job takes */
#define LIST_MAX    256

enum { R_NONE = 0, R_OPEN, R_NEW, R_SAVE_AS, R_EDIT, R_DELETE, R_TRANSFER, R_REMOVE, R_EXPORT, R_SAVE, R_SCAN, R_FACTS };

typedef struct {
    int kind, n, group;
    bool move, has_name, has_note;
    char folder[PJ_FOLDER], name[PJ_NAME], note[PJ_NOTE];
    uint32_t id[PJ_ROOM];
} req_t;

static st_hooks_t hook;
static pj_t proj;
static bool unread;             /* the project file could not be read: never write over it */
static bool ready, dirty, save_failed, scan_wanted, facts_wanted;
static uint32_t dirty_at, dirty_since, retry_at;
static char folder[PJ_FOLDER], dir[96];
static st_item_t items[ST_PROJECTS];
static int nitems;
static bool waited;             /* this step only looked at a job that is still running */
static lap_sd_entry_t list[LIST_MAX];
static req_t ask, run;
static char progress[48];

/* ---- steps ----------------------------------------------------------------- */

/* Each request is written top to bottom and left and entered again at every
   card job. A function returns true while it has more to do; `at` is where it
   goes on, so what must last from one job to the next is in `t`, not on the
   stack. */
static struct {
    int at, at_load, at_save, at_copy, at_file, at_make;
    int job, r, i, n, done;
    uint32_t off, size, id, nid;
    bool ok, whole, made, bad;
    char *buf;                      /* CHUNK + 1 */
    pj_t *other;
    char src[112], dst[112], to[PJ_FOLDER], to_dir[96];
    size_t len;
    uint32_t gen;
} t;

#define BEGIN(where)    int *const at_ = &(where); switch (*at_) { case 0:
#define END             } *at_ = 0; return false
#define QUIT            do { *at_ = 0; return false; } while (0)
#define SD(expr) do { *at_ = __LINE__; __attribute__((fallthrough)); case __LINE__: \
        if (!sd_step(t.job >= 0 ? 0 : (expr))) return true; } while (0)
#define CALL(expr) do { *at_ = __LINE__; __attribute__((fallthrough)); case __LINE__: if (expr) return true; } while (0)

/* started: what the job's call gave back (looked at only when none runs).
   True once its result is in t.r. */
static bool sd_step(int started)
{
    if (t.job < 0) {
        if (started == LAP_SD_EBUSY) return false;
        if (started < 0) { t.r = started; return true; }
        t.job = started;
        return false;
    }
    const int r = lap_sd_poll(t.job);
    if (r == LAP_SD_PENDING) { waited = true; return false; }
    t.job = -1;
    t.r = r;
    return true;
}

static void dir_of(const char *f, char *out, size_t cap)
{
    if (f[0]) snprintf(out, cap, PROJ_DIR "/%s", f);
    else snprintf(out, cap, CAPS_DIR);
}

static void say(uint8_t level, const char *text) { hook.say(level, text); }

static bool buffer(void)
{
    if (!t.buf) t.buf = malloc(CHUNK + 1u);
    return t.buf != NULL;
}

static uint32_t now_used(void)
{
    lap_time_t n = { 0 };
    lap_time(&n);
    uint32_t u = n.synced && n.unix > 0 ? (uint32_t)n.unix : 0;
    static uint32_t last;
    if (proj.used > last) last = proj.used;
    for (int i = 0; i < nitems; i++) if (items[i].head.used > last) last = items[i].head.used;
    return last = u > last ? u : last + 1u;         /* without a clock too, the latest is the highest */
}

static const char *list_name(void *ctx, int i) { (void)ctx; return list[i].dir ? "" : list[i].name; }

static bool id_there(uint32_t id)
{
    for (int i = 0; i < t.n; i++) {
        uint32_t k;
        if (!list[i].dir && pj_file(list[i].name, &k) && k == id) return true;
    }
    return false;
}

static bool list_has(void *ctx, const char *name)
{
    (void)ctx;
    for (int i = 0; i < t.n; i++) if (pj_same(list[i].name, name)) return true;
    return false;
}

/* ---- one project file ------------------------------------------------------- */

static void slot(char *out, size_t cap, const char *d, uint32_t gen) { snprintf(out, cap, "%s/project.%c", d, gen & 1u ? 'a' : 'b'); }

/* d's project into p, whatever of it is there; t.n: the names in the folder,
   t.whole: all of them, t.ok: the folder could be read, t.bad: a project file
   is there and could not be read. */
static bool load(pj_t *p, const char *d, const char *name)
{
    BEGIN(t.at_load)
    memset(p, 0, sizeof(*p));
    t.bad = false;
    t.ok = buffer();
    if (!t.ok) { t.bad = true; QUIT; }
    for (t.i = 0; t.i < 2; t.i++) {
        slot(t.src, sizeof(t.src), d, t.i ? 2u : 1u);
        SD(lap_sd_read(t.src, 0, t.buf, CHUNK));
        if (t.r < 0 && t.r != LAP_SD_ENOENT) t.bad = true;
        if (t.r <= 0) continue;
        const uint32_t g = pj_check(t.buf, (size_t)t.r);
        if (!g || g <= p->gen) continue;
        if (!pj_read(p, t.buf, (size_t)t.r)) continue;
        /* the next save goes to the other copy, wherever this one lay */
        if (((p->gen + 1u) & 1u) == (t.i ? 0u : 1u)) p->gen++;
    }
    SD(lap_sd_list(d, list, LIST_MAX));
    t.ok = t.r >= 0;
    t.n = t.ok ? t.r : 0;
    t.whole = t.ok && t.n < LIST_MAX;
    if (!p->name[0] && !pj_clean(p->name, sizeof(p->name), name)) snprintf(p->name, sizeof(p->name), "Unsorted");
    if (t.ok) {
        for (int i = 0; i < t.n; i++) {
            uint32_t id;
            if (!list[i].dir && pj_file(list[i].name, &id) && id) hook.seen_id(id);
        }
        const int out = pj_reconcile(p, t.n, list_name, NULL, t.whole);
        if (out || !t.whole) lap_log("dissect project %s: %d captures more on the card", p->name, out);
    }
    END;
}

/* p beside the copy that is good; t.ok when it is all there. */
static bool save(pj_t *p, const char *d)
{
    BEGIN(t.at_save)
    t.ok = false;
    if (!buffer()) QUIT;
    t.gen = p->gen + 1u;
    t.len = pj_write(p, t.gen, t.buf, PJ_TEXT);
    if (!t.len) { lap_log("dissect project %s does not fit its file", p->name); QUIT; }
    slot(t.dst, sizeof(t.dst), d, t.gen);
    SD(lap_sd_write(t.dst, 0, t.buf, (uint32_t)t.len));
    t.ok = t.r == (int)t.len;
    if (t.ok) p->gen = t.gen;
    END;
}

static bool empty(const pj_t *p) { return !pj_kept(p) && !p->ngroups && !p->nprotos && !p->note[0]; }

static bool save_open(void)
{
    BEGIN(t.at_make)
    dirty = false;
    hook.fill(&proj);
    /* nobody asked for a project yet: no file either */
    if (!folder[0] && !proj.gen && empty(&proj)) { t.ok = true; QUIT; }
    if (unread) { t.ok = true; QUIT; }
    CALL(save(&proj, dir));
    if (t.ok) save_failed = false;
    else {
        if (!save_failed) say(DS_NOTE_WARN, "could not save the project, trying again");
        save_failed = dirty = true;
        retry_at = lap_millis() + SAVE_AGAIN;
    }
    END;
}

/* ---- files ------------------------------------------------------------------ */

/* t.src from byte `from` on into the new file t.dst. t.ok when every byte
   arrived; else t.dst is taken away again. */
static bool copy_file(uint32_t from)
{
    BEGIN(t.at_file)
    t.ok = false;
    if (!buffer()) QUIT;
    SD(lap_sd_size(t.dst));
    if (t.r != LAP_SD_ENOENT) { lap_log("dissect will not write over %s", t.dst); QUIT; }
    SD(lap_sd_size(t.src));
    if (t.r < 0 || (uint32_t)t.r < from) QUIT;
    t.size = (uint32_t)t.r - from;
    t.off = 0;
    do {
        SD(lap_sd_read(t.src, from + t.off, t.buf, t.size - t.off < CHUNK ? t.size - t.off : CHUNK));
        if (t.r < 0 || (!t.r && t.off < t.size)) break;
        t.len = (size_t)t.r;
        SD(lap_sd_write(t.dst, t.off, t.buf, (uint32_t)t.len));
        if (t.r != (int)t.len) break;
        t.off += (uint32_t)t.len;
    } while (t.off < t.size);
    if (t.off == t.size) {
        SD(lap_sd_size(t.dst));
        t.ok = t.r == (int)t.size;
    }
    if (!t.ok) SD(lap_sd_remove(t.dst));
    END;
}

static const char *const part[2][2] = { { "iq", "txt" }, { "lsc", NULL } };

/* Capture t.id of folder d into folder e as t.nid, samples first: without its
   sidecar a capture does not count, so half a copy is no capture. */
static bool copy_capture(const char *d, const char *e, bool bundle)
{
    static int k;
    BEGIN(t.at_copy)
    for (k = 0; k < 2 && part[bundle][k]; k++) {
        snprintf(t.src, sizeof(t.src), "%s/%lu.%s", d, (unsigned long)t.id, part[bundle][k]);
        snprintf(t.dst, sizeof(t.dst), "%s/%lu.%s", e, (unsigned long)t.nid, part[bundle][k]);
        CALL(copy_file(0));
        if (!t.ok) break;
    }
    if (!t.ok && k == 1) {
        snprintf(t.dst, sizeof(t.dst), "%s/%lu.%s", e, (unsigned long)t.nid, part[bundle][0]);
        SD(lap_sd_remove(t.dst));
        t.ok = false;
    }
    END;
}

/* The sidecar first: what is left after a power cut is samples nobody lists. */
static bool remove_capture(const char *d, uint32_t id, bool bundle)
{
    static int k;
    BEGIN(t.at_copy)
    t.ok = true;
    for (k = 1; k >= 0; k--) {
        if (!part[bundle][k]) continue;
        snprintf(t.src, sizeof(t.src), "%s/%lu.%s", d, (unsigned long)id, part[bundle][k]);
        SD(lap_sd_remove(t.src));
        if (t.r < 0 && t.r != LAP_SD_ENOENT) { t.ok = false; break; }
    }
    END;
}

/* A new folder for a project called name: t.to and t.to_dir. */
static bool make_folder(const char *name)
{
    BEGIN(t.at_make)
    t.ok = false;
    SD(lap_sd_mkdir(PROJ_DIR));
    SD(lap_sd_list(PROJ_DIR, list, LIST_MAX));
    if (t.r < 0) QUIT;
    t.n = t.r;
    pj_fat(t.to, sizeof(t.to), name);
    if (t.n == LIST_MAX || !pj_free_name(t.to, sizeof(t.to), list_has, NULL)) QUIT;
    dir_of(t.to, t.to_dir, sizeof(t.to_dir));
    SD(lap_sd_mkdir(t.to_dir));
    t.ok = t.r >= 0;
    END;
}

/* ---- the requests ------------------------------------------------------------ */

static void sort_items(void)
{
    for (int i = 1; i < nitems; i++)
        for (int k = i; k && items[k].head.used > items[k - 1].head.used; k--) {
            const st_item_t x = items[k];
            items[k] = items[k - 1];
            items[k - 1] = x;
        }
}

/* The open project is the latest, clock or not. Written only when it was not. */
static void make_latest(void)
{
    const int at = st_item_of(folder);
    bool latest = proj.gen != 0;
    for (int i = 0; i < nitems; i++) if (i != at && items[i].head.used >= proj.used) latest = false;
    if (!latest) { proj.used = now_used(); st_touch(); }
    if (at >= 0) items[at].head.used = proj.used;
    sort_items();
}

static void open_done(void)
{
    ready = true;
    make_latest();
    for (int i = 0; i < proj.ncaps; i++) {
        hook.seen_id(proj.cap[i].id);
        if (proj.cap[i].flags & PJ_BARE) facts_wanted = true;
    }
    hook.opened(&proj);
}

static bool do_open(const char *f)
{
    BEGIN(t.at)
    if (ready && !(ask.kind == R_DELETE && !strcmp(ask.folder, folder))) {     /* one about to be deleted needs no save */
        CALL(save_open());
        if (!t.ok) QUIT;                /* it says why, and stays open */
    }
    ready = false;
    hook.leave();
    snprintf(folder, sizeof(folder), "%s", f);
    dir_of(folder, dir, sizeof(dir));
    CALL(load(&proj, dir, folder));
    if ((!t.ok || t.bad) && folder[0]) {        /* the one that is always there instead */
        say(DS_NOTE_WARN, t.ok ? "could not read that project" : "that project is not on the card");
        folder[0] = 0;
        dir_of(folder, dir, sizeof(dir));
        scan_wanted = true;
        CALL(load(&proj, dir, folder));
    }
    unread = !t.ok || t.bad;
    if (t.bad) say(DS_NOTE_WARN, "could not read the project file, it stays as it is");
    open_done();
    END;
}

/* NEW: an empty one that listens like this one. */
static bool do_new(void)
{
    BEGIN(t.at)
    CALL(save_open());
    if (!t.ok) QUIT;
    CALL(make_folder(run.name));
    if (!t.ok) { say(DS_NOTE_WARN, "could not make the project"); QUIT; }
    {
        const pj_listen_t keep = proj.listen;
        hook.leave();
        memset(&proj, 0, sizeof(proj));
        proj.listen = keep;
        unread = false;
    }
    snprintf(proj.name, sizeof(proj.name), "%s", run.name);
    snprintf(folder, sizeof(folder), "%s", t.to);
    dir_of(folder, dir, sizeof(dir));
    open_done();
    CALL(save_open());
    scan_wanted = true;
    if (t.ok) say(DS_NOTE_GOOD, "new project, listening as before");
    END;
}

static bool other(void)
{
    if (!t.other) t.other = calloc(1, sizeof(*t.other));
    return t.other != NULL;
}

/* SAVE AS: every capture, then the project that lists them. */
static bool do_save_as(void)
{
    static bool mine;
    static char from[96];
    BEGIN(t.at)
    t.ok = false;
    if (!other()) { say(DS_NOTE_WARN, "no memory to copy with"); QUIT; }
    mine = !strcmp(run.folder, folder);
    dir_of(run.folder, from, sizeof(from));
    if (mine) { CALL(save_open()); }
    CALL(load(t.other, from, run.folder));
    if (!t.ok || t.bad) { say(DS_NOTE_WARN, "that project is not on the card"); QUIT; }
    CALL(make_folder(run.name));
    if (!t.ok) { say(DS_NOTE_WARN, "could not make the project"); QUIT; }
    for (t.done = 0; t.done < t.other->ncaps; t.done++) {
        snprintf(progress, sizeof(progress), "copying %d of %d", t.done + 1, t.other->ncaps);
        t.id = t.nid = t.other->cap[t.done].id;
        CALL(copy_capture(from, t.to_dir, (t.other->cap[t.done].flags & PJ_BUNDLE) != 0));
        if (!t.ok) break;
    }
    if (t.done == t.other->ncaps) {
        snprintf(t.other->name, sizeof(t.other->name), "%s", run.name);
        t.other->gen = 0;
        t.other->used = now_used();
        CALL(save(t.other, t.to_dir));
        if (t.ok) {
            scan_wanted = true;
            say(DS_NOTE_GOOD, "copied, and the copy is open");
            snprintf(ask.folder, sizeof(ask.folder), "%s", t.to);
            ask.kind = R_OPEN;
            QUIT;
        }
        t.done = t.other->ncaps - 1;
    }
    /* no half project stays behind: only what was made here is taken away */
    say(DS_NOTE_WARN, "could not copy it all: is the card full?");
    for (; t.done >= 0; t.done--) CALL(remove_capture(t.to_dir, t.other->cap[t.done].id, (t.other->cap[t.done].flags & PJ_BUNDLE) != 0));
    snprintf(t.src, sizeof(t.src), "%s/project.a", t.to_dir);
    SD(lap_sd_remove(t.src));
    SD(lap_sd_remove(t.to_dir));
    END;
}

static bool do_edit(void)
{
    static char d[96];
    BEGIN(t.at)
    if (!strcmp(run.folder, folder)) {
        if (run.has_name) snprintf(proj.name, sizeof(proj.name), "%s", run.name);
        if (run.has_note) snprintf(proj.note, sizeof(proj.note), "%s", run.note);
        CALL(save_open());
        scan_wanted = true;
        QUIT;
    }
    if (!other()) QUIT;
    dir_of(run.folder, d, sizeof(d));
    CALL(load(t.other, d, run.folder));
    if (!t.ok || t.bad) { say(DS_NOTE_WARN, "that project is not on the card"); scan_wanted = true; QUIT; }
    if (run.has_name) snprintf(t.other->name, sizeof(t.other->name), "%s", run.name);
    if (run.has_note) snprintf(t.other->note, sizeof(t.other->note), "%s", run.note);
    CALL(save(t.other, d));
    if (!t.ok) say(DS_NOTE_WARN, "could not save the project");
    scan_wanted = true;
    END;
}

static bool do_delete(void)
{
    static char d[96];
    BEGIN(t.at)
    if (!run.folder[0]) QUIT;
    dir_of(run.folder, d, sizeof(d));
    t.done = 0;
    do {                                /* the card names 256 files at a time */
        SD(lap_sd_list(d, list, LIST_MAX));
        t.n = t.r;
        t.made = false;
        for (t.i = 0; t.i < t.n; t.i++) {
            uint32_t id;
            const int kind = list[t.i].dir ? 0 : pj_file(list[t.i].name, &id);
            if (!kind || kind == PJ_F_PROJECT) continue;
            snprintf(t.src, sizeof(t.src), "%.80s/%.24s", d, list[t.i].name);
            SD(lap_sd_remove(t.src));
            if (t.r < 0) { say(DS_NOTE_WARN, "could not remove all of it"); scan_wanted = true; QUIT; }
            t.made = true;
            snprintf(progress, sizeof(progress), "removing %d", ++t.done);
        }
    } while (t.made && t.n == LIST_MAX);
    for (t.i = 0; t.i < 2; t.i++) {
        slot(t.src, sizeof(t.src), d, (uint32_t)t.i);
        SD(lap_sd_remove(t.src));
    }
    SD(lap_sd_remove(d));
    say(t.r < 0 ? DS_NOTE_WARN : DS_NOTE_GOOD, t.r < 0 ? "project gone; its folder holds other files" : "project deleted");
    scan_wanted = true;
    END;
}

static unsigned c_flags(uint32_t id) { const pj_cap_t *c = pj_cap(&proj, id); return c ? c->flags : PJ_RAM; }

static bool do_transfer(void)
{
    static bool here;
    BEGIN(t.at)
    here = !run.has_name && !strcmp(run.folder, folder);
    t.made = false;
    if (!here) {
        if (!other()) { say(DS_NOTE_WARN, "no memory to copy with"); QUIT; }
        if (run.has_name) {
            CALL(make_folder(run.name));
            if (!t.ok) { say(DS_NOTE_WARN, "could not make the project"); QUIT; }
            memset(t.other, 0, sizeof(*t.other));
            snprintf(t.other->name, sizeof(t.other->name), "%s", run.name);
            t.other->listen = proj.listen;
            t.other->used = now_used();
            t.n = 0;                    /* a new folder has no numbers yet */
        } else {
            snprintf(t.to, sizeof(t.to), "%s", run.folder);
            dir_of(t.to, t.to_dir, sizeof(t.to_dir));
            CALL(load(t.other, t.to_dir, t.to));
            if (!t.ok || t.bad) { say(DS_NOTE_WARN, "that project is not on the card"); scan_wanted = true; QUIT; }
        }
    }
    for (t.done = 0; t.done < run.n; t.done++) {
        snprintf(progress, sizeof(progress), "%s %d of %d", run.move ? "moving" : "copying", t.done + 1, run.n);
        t.id = run.id[t.done];
        pj_t *const to = here ? &proj : t.other;
        const pj_cap_t *c = pj_cap(&proj, t.id);
        if (!c || (c->flags & PJ_RAM)) { run.id[t.done] = 0; continue; }
        if (pj_kept(to) >= PJ_CAPS) { say(DS_NOTE_WARN, "that project is full"); break; }
        /* its number stays its own unless the other project has one like it */
        t.nid = here || pj_cap(to, t.id) || id_there(t.id) ? hook.new_id() : t.id;
        CALL(copy_capture(dir, here ? dir : t.to_dir, (c_flags(t.id) & PJ_BUNDLE) != 0));
        if (!t.ok) { say(DS_NOTE_WARN, "could not copy it all: is the card full?"); break; }
        {
            pj_t *const in = here ? &proj : t.other;
            const pj_cap_t *a = pj_cap(&proj, t.id);
            pj_cap_t copy = a ? *a : (pj_cap_t){ 0 };
            pj_cap_t *b = pj_add(in, t.nid);
            if (b) {
                copy.id = t.nid;
                copy.group = here ? (uint8_t)run.group : 0;
                *b = copy;
            }
            if (here) hook.added(t.nid);
            t.made = true;
        }
    }
    run.n = t.done;
    if (here) {
        st_touch();
        if (t.made) { snprintf(progress, sizeof(progress), "%d copied", run.n); say(DS_NOTE_GOOD, progress); }
        QUIT;
    }
    if (!t.made && !run.has_name) QUIT;
    /* the protocol labels travel in the captures' own sidecars */
    CALL(save(t.other, t.to_dir));
    scan_wanted = true;
    if (!t.ok) { say(DS_NOTE_WARN, "could not save the other project"); QUIT; }
    for (t.done = 0; t.done < run.n && run.move; t.done++) {
        t.id = run.id[t.done];
        if (!t.id) continue;
        t.made = (c_flags(t.id) & PJ_BUNDLE) != 0;
        hook.gone(t.id);
        pj_drop(&proj, t.id);
        CALL(remove_capture(dir, t.id, t.made));
    }
    st_touch();
    snprintf(progress, sizeof(progress), "%d %s", run.n, run.move ? "moved" : "copied");
    say(DS_NOTE_GOOD, progress);
    END;
}

static bool do_remove(void)
{
    BEGIN(t.at)
    for (t.done = 0; t.done < run.n; t.done++) {
        t.id = run.id[t.done];
        if (!pj_cap(&proj, t.id)) continue;
        snprintf(progress, sizeof(progress), "deleting %d of %d", t.done + 1, run.n);
        t.made = (c_flags(t.id) & PJ_BUNDLE) != 0;
        t.ok = true;
        if (!(c_flags(t.id) & PJ_RAM)) CALL(remove_capture(dir, t.id, t.made));
        if (!t.ok) { say(DS_NOTE_WARN, "could not delete it from the card"); break; }
        hook.gone(t.id);
        pj_drop(&proj, t.id);
    }
    st_touch();
    END;
}

/* URH and most SDR tools read .complex16s: signed 8 bit I, then Q. */
static bool do_export(void)
{
    BEGIN(t.at)
    SD(lap_sd_mkdir(EXPORT_DIR));
    for (t.done = 0; t.done < run.n; t.done++) {
        const pj_cap_t *c = pj_cap(&proj, run.id[t.done]);
        if (!c || (c->flags & PJ_RAM)) continue;
        snprintf(progress, sizeof(progress), "writing %d of %d", t.done + 1, run.n);
        SD(lap_sd_list(EXPORT_DIR, list, LIST_MAX));
        t.n = t.r > 0 ? t.r : 0;
        {
            const pj_cap_t *k = pj_cap(&proj, run.id[t.done]);
            char want[56], name[56];
            const unsigned long khz = (unsigned long)((k->center_hz + 500u) / 1000u);
            snprintf(want, sizeof(want), "%.19s", k->name[0] ? k->name : "capture");
            pj_fat(name, sizeof(name) - 32, want);
            const size_t n = strlen(name);
            snprintf(name + n, sizeof(name) - n, "-%lukHz-%luk.complex16s", khz, (unsigned long)((k->rate_hz + 500u) / 1000u));
            if (!pj_free_name(name, sizeof(name), list_has, NULL)) break;
            snprintf(t.dst, sizeof(t.dst), EXPORT_DIR "/%s", name);
            t.id = (k->flags & PJ_BUNDLE) ? 4096u : 0u;
            snprintf(t.src, sizeof(t.src), "%s/%lu.%s", dir, (unsigned long)k->id, t.id ? "lsc" : "iq");
        }
        CALL(copy_file(t.id));
        if (!t.ok) break;
    }
    if (t.done == run.n) {
        snprintf(progress, sizeof(progress), "%d written to files/exports", run.n);
        say(DS_NOTE_GOOD, progress);
    } else say(DS_NOTE_WARN, "could not write the export: is the card full?");
    END;
}

static void put_item(const char *f)
{
    if (nitems == ST_PROJECTS) return;
    st_item_t *k = &items[nitems++];
    memset(k, 0, sizeof(*k));
    memcpy(k->folder, f, strlen(f) + 1u);
}

/* The heads of every project file. Made in place of the old list at the end,
   so the page never shows half of one. */
static st_item_t fresh[ST_PROJECTS];
static bool do_scan(void)
{
    static pj_head_t h;
    static char d[96], head[PJ_HEAD + 1];
    BEGIN(t.at)
    memset(fresh, 0, sizeof(fresh));
    SD(lap_sd_list(PROJ_DIR, list, LIST_MAX));
    t.n = 1;                            /* 0 is Unsorted */
    for (int i = 0; i < t.r && t.n < ST_PROJECTS; i++)
        if (list[i].dir && strlen(list[i].name) < PJ_FOLDER) memcpy(fresh[t.n++].folder, list[i].name, strlen(list[i].name) + 1u);
    if (t.n == ST_PROJECTS) lap_log("dissect lists %d projects at most", ST_PROJECTS);
    t.len = (size_t)t.n;
    for (t.done = 0; t.done < (int)t.len; t.done++) {
        dir_of(fresh[t.done].folder, d, sizeof(d));
        for (t.i = 0; t.i < 2; t.i++) {
            slot(t.src, sizeof(t.src), d, t.i ? 2u : 1u);
            SD(lap_sd_read(t.src, 0, head, PJ_HEAD));
            if (t.r > 0 && pj_head(&h, head, (size_t)t.r) && h.gen > fresh[t.done].head.gen) fresh[t.done].head = h;
        }
        if (fresh[t.done].head.gen) { hook.seen_id(fresh[t.done].head.max_id); continue; }
        /* no project file: still a project when captures lie there */
        SD(lap_sd_list(d, list, LIST_MAX));
        for (int i = 0; i < t.r; i++) {
            uint32_t id;
            const int kind = list[i].dir ? 0 : pj_file(list[i].name, &id);
            if (kind == PJ_F_INFO || kind == PJ_F_BUNDLE) fresh[t.done].head.ncaps++;
        }
        snprintf(fresh[t.done].head.name, PJ_NAME, "%s", t.done ? fresh[t.done].folder : "Unsorted");
    }
    nitems = 0;
    for (int i = 0; i < (int)t.len; i++) {
        if (i && !fresh[i].head.gen && !fresh[i].head.ncaps) continue;
        put_item(fresh[i].folder);
        items[nitems - 1].head = fresh[i].head;
    }
    if (ready) make_latest();
    else sort_items();
    END;
}

/* What captures nobody has loaded are, from their sidecars. */
static bool do_facts(void)
{
    BEGIN(t.at)
    if (!buffer()) QUIT;
    for (t.done = 0; t.done < proj.ncaps; t.done++) {
        {
            const pj_cap_t *c = &proj.cap[t.done];
            if (!(c->flags & PJ_BARE)) continue;
            t.id = c->id;
            snprintf(t.src, sizeof(t.src), "%s/%lu.%s", dir, (unsigned long)c->id, (c->flags & PJ_BUNDLE) ? "lsc" : "txt");
        }
        SD(lap_sd_read(t.src, 0, t.buf, 4095));
        pj_cap_t *c = pj_cap(&proj, t.id);
        if (c && t.r > 0) {
            t.buf[t.r] = 0;
            (void)pj_facts(c, t.buf, (size_t)t.r);
        }
        if (c) c->flags &= (uint8_t)~PJ_BARE;       /* asked once, whatever it said */
        st_touch();
    }
    END;
}

static bool step(void)
{
    switch (run.kind) {
    case R_OPEN: return do_open(run.folder);
    case R_NEW: return do_new();
    case R_SAVE_AS: return do_save_as();
    case R_EDIT: return do_edit();
    case R_DELETE: return do_delete();
    case R_TRANSFER: return do_transfer();
    case R_REMOVE: return do_remove();
    case R_EXPORT: return do_export();
    case R_SAVE: return save_open();
    case R_SCAN: return do_scan();
    case R_FACTS: return do_facts();
    default: return false;
    }
}

static void finish(void)
{
    free(t.buf);
    free(t.other);
    memset(&t, 0, sizeof(t));
    t.job = -1;
    run.kind = R_NONE;
    progress[0] = 0;
}

bool st_tick(bool may_start)
{
    if (!run.kind) {
        if (!may_start) return false;
        const uint32_t now = lap_millis();
        if (ask.kind) {
            run = ask;
            ask.kind = R_NONE;
            /* the open one is left before it is deleted */
            if (run.kind == R_DELETE && ready && !strcmp(run.folder, folder)) {
                ask = run;
                run.kind = R_OPEN;
                run.folder[0] = 0;
            }
        } else if (ready && dirty && (save_failed ? (int32_t)(now - retry_at) >= 0
                                      : now - dirty_at >= SAVE_AFTER || now - dirty_since >= SAVE_LATEST)) run.kind = R_SAVE;
        else if (ready && facts_wanted) { facts_wanted = false; run.kind = R_FACTS; }
        else if (ready && scan_wanted) { scan_wanted = false; run.kind = R_SCAN; }
        else return false;
    }
    waited = false;
    if (!step()) finish();
    return !waited;
}

/* ---- from outside ------------------------------------------------------------ */

void st_start(const st_hooks_t *h, const char *f)
{
    hook = *h;
    memset(&proj, 0, sizeof(proj));
    memset(&ask, 0, sizeof(ask));
    run.kind = R_NONE;
    finish();
    ready = dirty = save_failed = facts_wanted = unread = false;
    scan_wanted = true;
    nitems = 0;
    folder[0] = 0;
    dir_of("", dir, sizeof(dir));
    ask.kind = R_OPEN;
    snprintf(ask.folder, sizeof(ask.folder), "%s", f ? f : "");
}

void st_stop(void)
{
    /* A save under way is finished by the card's own task; this one goes to
       the other copy after it. */
    const uint32_t gen = proj.gen + (run.kind && t.at_save ? 2u : 1u);
    if (ready && !unread && (dirty || (run.kind && t.at_save)) && (folder[0] || proj.gen || !empty(&proj)) && buffer()) {
        hook.fill(&proj);
        const size_t n = pj_write(&proj, gen, t.buf, PJ_TEXT);
        char path[112];
        slot(path, sizeof(path), dir, gen);
        if (n) (void)lap_sd_write(path, 0, t.buf, (uint32_t)n);
    }
    ready = false;
    finish();
}

bool st_ready(void) { return ready; }
bool st_busy(void) { return ask.kind || (run.kind && run.kind < R_SAVE); }
bool st_running(void) { return run.kind != R_NONE; }
const char *st_progress(void) { return progress[0] ? progress : NULL; }
pj_t *st_open_project(void) { return &proj; }
const char *st_folder(void) { return folder; }
const char *st_dir(void) { return dir; }

void st_touch(void)
{
    const uint32_t now = lap_millis();
    if (!dirty) dirty_since = now;
    dirty = true;
    dirty_at = now;
}

int st_items(void) { return nitems; }
const st_item_t *st_item(int i)
{
    if (i < 0 || i >= nitems) return NULL;
    st_item_t *k = &items[i];
    if (ready && !strcmp(k->folder, folder)) {          /* the open one is newer than its file */
        snprintf(k->head.name, sizeof(k->head.name), "%s", proj.name);
        snprintf(k->head.note, sizeof(k->head.note), "%s", proj.note);
        k->head.ncaps = pj_kept(&proj);
        k->head.center_hz = proj.listen.center_hz;
    }
    return k;
}
int st_item_of(const char *f)
{
    for (int i = 0; i < nitems; i++) if (!strcmp(items[i].folder, f)) return i;
    return -1;
}
void st_scan(void) { scan_wanted = true; }

static int request(int kind, const char *f, const char *name)
{
    if (st_busy()) { say(DS_NOTE_WARN, "still busy with the card"); return DS_EBUSY; }
    ask.n = ask.group = 0;
    ask.move = ask.has_note = false;
    ask.note[0] = 0;
    ask.has_name = name != NULL;
    if (name && !pj_clean(ask.name, sizeof(ask.name), name)) return DS_EINVAL;
    snprintf(ask.folder, sizeof(ask.folder), "%s", f ? f : "");
    ask.kind = kind;
    return 0;
}

static int with_ids(int r, const uint32_t *id, int n)
{
    if (r < 0) return r;
    if (n <= 0 || n > PJ_ROOM) { ask.kind = R_NONE; return DS_EINVAL; }
    memcpy(ask.id, id, (size_t)n * sizeof(*id));
    ask.n = n;
    return 0;
}

int st_open(const char *f) { return ready && !strcmp(f, folder) && !st_busy() ? 0 : request(R_OPEN, f, NULL); }
int st_new(const char *name) { return request(R_NEW, NULL, name ? name : ""); }
int st_save_as(const char *f, const char *name) { return request(R_SAVE_AS, f, name ? name : ""); }
int st_delete(const char *f) { return f[0] ? request(R_DELETE, f, NULL) : DS_EINVAL; }

int st_edit(const char *f, const char *name, const char *note)
{
    if (!f[0]) name = NULL;             /* Unsorted keeps its name */
    const int r = request(R_EDIT, f, name);
    if (r < 0) return r;
    ask.has_note = note != NULL;
    if (note) (void)pj_clean(ask.note, sizeof(ask.note), note);
    return 0;
}

int st_transfer(const uint32_t *id, int n, const char *f, const char *new_project, int group, bool move)
{
    const int r = with_ids(request(R_TRANSFER, f, new_project), id, n);
    if (r < 0) return r;
    ask.group = group;
    ask.move = move;
    return 0;
}

int st_remove(const uint32_t *id, int n) { return with_ids(request(R_REMOVE, folder, NULL), id, n); }
int st_export(const uint32_t *id, int n) { return with_ids(request(R_EXPORT, folder, NULL), id, n); }
