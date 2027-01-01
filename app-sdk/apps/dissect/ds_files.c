/* DISSECT projects and files, as a page. See ds_files.h; the work on the card
 * is ds_store.c, the lists are ds_proj.c. */
#include "ds_files.h"
#include "ds_store.h"
#include "ds_ui.h"
#include "ds_pane.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define HUE (LAP_BLUE | LAP_BRIGHT)

static struct {
    bool projects;              /* the projects are shown, else one's files */
    bool marking, paint;        /* SELECT is on; a sliding finger marks (or clears) */
    bool protos, close, one;    /* one: the tray acts on LISTEN's capture */
    uint8_t kind;               /* the picked row: PJR_* and its id */
    uint32_t id;
    int at, top, ptop, painted;
    char pick[PJ_FOLDER];       /* the picked project */
    bool pick_set;
    pj_pick_t marks;
    uint32_t serial;
    ds_drag_t drag, pdrag;
} F;
static pj_row_t rows[PJ_ROWS];
static int nrows, pat;
static ds_box_t r_list;
static ui_strip_t s_act, s_bar;
static uint32_t act_id[PJ_ROOM];        /* what a name box, a question or a list is about */
static int act_n, act_group;
static uint32_t act_proto;
static bool act_move;

static pj_t *P(void) { return st_open_project(); }

/* ---- what is picked -------------------------------------------------------- */

static void refresh(void)
{
    if (F.serial != ds_project_serial()) {      /* another project: nothing of the old one stays picked */
        F.serial = ds_project_serial();
        F.kind = 0; F.id = 0; F.at = F.top = 0;
        F.marks.n = 0;
        F.marking = false;
        ui_list_stop(&F.drag);
    }
    nrows = st_ready() ? pj_rows(P(), rows, PJ_ROWS, ui_prefs()->sort, false, F.protos) : 0;
    pj_pick_sync(&F.marks, P());
    int at = -1;
    for (int i = 0; i < nrows && at < 0; i++) if (rows[i].kind == F.kind && rows[i].id == F.id) at = i;
    if (at < 0 && !F.kind)                      /* to begin with, the first capture */
        for (int i = 0; i < nrows && at < 0; i++) if (rows[i].kind == PJR_CAP) at = i;
    if (at < 0) at = F.at >= nrows ? nrows - 1 : F.at < 0 ? 0 : F.at;
    F.at = at;
    if (at >= 0 && at < nrows) { F.kind = rows[at].kind; F.id = rows[at].id; }
}

static void pick_row(int i)
{
    if (i < 0) i = 0;
    if (i >= nrows) i = nrows - 1;
    if (i < 0) return;
    F.at = i;
    F.kind = rows[i].kind;
    F.id = rows[i].id;
}

static const pj_row_t *picked(void) { return F.at >= 0 && F.at < nrows ? &rows[F.at] : NULL; }

/* What the keys act on: the marked captures, or the picked one, or a picked
   group's. LISTEN's tray: its selected capture. */
static int targets(uint32_t *id)
{
    if (F.one) {
        const ds_cap_t *c = ds_cap(ds_sel());
        if (!c) return 0;
        id[0] = c->id;
        return 1;
    }
    if (F.marking && F.marks.n) { memcpy(id, F.marks.id, (size_t)F.marks.n * sizeof(*id)); return F.marks.n; }
    const pj_row_t *r = picked();
    if (!r) return 0;
    if (r->kind == PJR_CAP) { id[0] = r->id; return 1; }
    int n = 0;
    if (r->kind == PJR_GROUP)
        for (int i = 0; i < P()->ncaps; i++) if (P()->cap[i].group == r->id) id[n++] = P()->cap[i].id;
    return n;
}

static int kept_only(uint32_t *id, int n)
{
    int k = 0;
    for (int i = 0; i < n; i++) {
        const pj_cap_t *c = pj_cap(P(), id[i]);
        if (c && !(c->flags & PJ_RAM)) id[k++] = id[i];
    }
    return k;
}

/* NAME, DELETE and OPEN mean the group itself when nothing is marked. */
static int picked_group(void)
{
    const pj_row_t *r = picked();
    return !F.one && !(F.marking && F.marks.n) && r && r->kind == PJR_GROUP ? (int)r->id : 0;
}
static uint32_t picked_proto(void)
{
    const pj_row_t *r = picked();
    return !F.one && !(F.marking && F.marks.n) && r && r->kind == PJR_PROTO ? r->id : 0;
}

static const st_item_t *picked_item(void)
{
    const int n = st_items();
    int i = F.pick_set ? st_item_of(F.pick) : st_item_of(st_folder());
    if (i < 0) i = pat < n ? pat : n - 1;
    if (i < 0) return NULL;
    pat = i;
    const st_item_t *k = st_item(i);
    snprintf(F.pick, sizeof(F.pick), "%s", k->folder);
    F.pick_set = true;
    return k;
}

/* ---- doing ------------------------------------------------------------------ */

/* A group, a name or a note on a capture is wanted after a restart too: the
   ones only in memory go to the card. false when one could not (ds_core said why). */
static bool keep_targets(void)
{
    bool all = true;
    for (int i = 0; i < act_n; i++) {
        const pj_cap_t *c = pj_cap(P(), act_id[i]);
        if (c && (c->flags & PJ_RAM) && ds_cap_star(ds_cap_by_id(act_id[i]), true)) all = false;
    }
    return all;
}

static void name_cap(uint32_t id, const char *name)
{
    pj_cap_t *c = pj_cap(P(), id);
    const int i = ds_cap_by_id(id);
    char t[PJ_CAPNAME];
    if (!pj_clean(t, sizeof(t), name)) return;
    if (i >= 0) ds_cap_rename(i, t);
    if (c) { memset(c->name, 0, sizeof(c->name)); snprintf(c->name, sizeof(c->name), "%s", t); st_touch(); }
}

static void named(const char *text)
{
    char t[PJ_CAPNAME + 8];
    for (int i = 0; i < act_n; i++) {
        if (act_n == 1) { name_cap(act_id[0], text); break; }
        char tail[8];
        const int k = snprintf(tail, sizeof(tail), " %d", i + 1);
        snprintf(t, sizeof(t), "%.*s%s", PJ_CAPNAME - 1 - k, text, tail);
        name_cap(act_id[i], t);
    }
    (void)keep_targets();
}

static void group_named(const char *text)
{
    if (pj_group_name(P(), act_group, text)) st_touch();
    else ds_tell(DS_NOTE_WARN, "another group has that name");
}

static void proto_named(const char *text)
{
    pj_proto_t *k = pj_proto(P(), act_proto);
    const int p = ds_proto_by_id(act_proto);
    char t[sizeof(k->name)];
    if (!pj_clean(t, sizeof(t), text)) return;
    if (p >= 0) ds_proto_rename(p, t);
    if (k) { memset(k->name, 0, sizeof(k->name)); snprintf(k->name, sizeof(k->name), "%s", t); st_touch(); }
}

static void noted(const char *text)
{
    for (int i = 0; i < act_n; i++) {
        pj_cap_t *c = pj_cap(P(), act_id[i]);
        if (c) { memset(c->note, 0, sizeof(c->note)); (void)pj_clean(c->note, sizeof(c->note), text); }
    }
    st_touch();
    (void)keep_targets();
}

static void do_name(void)
{
    const int g = picked_group();
    const uint32_t p = picked_proto();
    if (g) { act_group = g; ui_ask("Name this group", pj_group(P(), g)->name, PJ_NAME - 1, group_named); return; }
    if (p) { act_proto = p; ui_ask("Name this protocol", pj_proto(P(), p)->name, 15, proto_named); return; }
    act_n = targets(act_id);
    if (!act_n) return;
    const pj_cap_t *c = pj_cap(P(), act_id[0]);
    char q[64];
    if (act_n > 1) snprintf(q, sizeof(q), "Name for %d captures, each gets a number", act_n);
    else snprintf(q, sizeof(q), "Name capture #%lu", (unsigned long)act_id[0]);
    char own[12];                               /* "433.92 #6" is the app's name for it: start empty */
    snprintf(own, sizeof(own), " #%lu", (unsigned long)act_id[0]);
    const size_t at = c ? strlen(c->name) : 0, on = strlen(own);
    ui_ask(q, at > on && !strcmp(c->name + at - on, own) ? "" : c ? c->name : "", PJ_CAPNAME - 1, named);
}

static void do_note(void)
{
    act_n = targets(act_id);
    if (!act_n) return;
    const pj_cap_t *c = pj_cap(P(), act_id[0]);
    char q[48];
    if (act_n > 1) snprintf(q, sizeof(q), "Note on %d captures", act_n);
    else snprintf(q, sizeof(q), "Note on #%lu", (unsigned long)act_id[0]);
    ui_ask(q, c ? c->note : "", PJ_CAPNOTE - 1, noted);
}

static bool all_kept(const uint32_t *id, int n)
{
    for (int i = 0; i < n; i++) { const pj_cap_t *c = pj_cap(P(), id[i]); if (!c || (c->flags & PJ_RAM)) return false; }
    return true;
}
static bool all_starred(const uint32_t *id, int n)
{
    for (int i = 0; i < n; i++) { const pj_cap_t *c = pj_cap(P(), id[i]); if (!c || !(c->flags & PJ_STAR)) return false; }
    return n > 0;
}

/* KEEP while one of them is only in memory, else STAR. */
static void do_star(void)
{
    act_n = targets(act_id);
    if (!all_kept(act_id, act_n)) {
        (void)keep_targets();
        return;
    }
    const bool on = !all_starred(act_id, act_n);
    for (int i = 0; i < act_n; i++) {
        pj_cap_t *c = pj_cap(P(), act_id[i]);
        if (c) c->flags = (uint8_t)((c->flags & ~PJ_STAR) | (on ? PJ_STAR : 0));
    }
    st_touch();
}

/* -- MOVE and COPY: a list of the groups, then the projects -- */

enum { D_NONE = 0, D_GROUP, D_NEWGROUP, D_PROJECT, D_NEWPROJECT };
static struct { uint8_t kind, group; char folder[PJ_FOLDER]; } dest[48];
static int ndest;

static void to_group(int g)
{
    if (act_move) {
        for (int i = 0; i < act_n; i++) { pj_cap_t *c = pj_cap(P(), act_id[i]); if (c) c->group = (uint8_t)g; }
        st_touch();
        if (keep_targets()) ds_tell(DS_NOTE_GOOD, "moved");
    } else if ((act_n = kept_only(act_id, act_n)) != 0) (void)st_transfer(act_id, act_n, st_folder(), NULL, g, false);
    else ds_tell(DS_NOTE_WARN, "KEEP it first, it is only in memory");
}

static void to_project(const char *folder, const char *name)
{
    if ((act_n = kept_only(act_id, act_n)) != 0) (void)st_transfer(act_id, act_n, folder, name, 0, act_move);
    else ds_tell(DS_NOTE_WARN, "KEEP it first, it is only in memory");
}

static void new_group_for(const char *text)
{
    const int g = pj_group_add(P(), text);
    if (!g) { ds_tell(DS_NOTE_WARN, P()->ngroups == PJ_GROUPS ? "no more than 16 groups" : "a group needs a name"); return; }
    st_touch();
    if (act_n) to_group(g);
    else { F.kind = PJR_GROUP; F.id = (uint32_t)g; }
}

static void new_project_for(const char *text) { to_project(NULL, text); }

static void dest_done(int i)
{
    if (i < 0 || i >= ndest) return;
    switch (dest[i].kind) {
    case D_GROUP: to_group(dest[i].group); break;
    case D_NEWGROUP: ui_ask("Name the new group", "", PJ_NAME - 1, new_group_for); break;
    case D_PROJECT: to_project(dest[i].folder, NULL); break;
    case D_NEWPROJECT: ui_ask("Name the new project", "", PJ_NAME - 1, new_project_for); break;
    default: break;
    }
}

static void add_dest(uint8_t kind, int group, const char *folder, const char *label)
{
    if (ndest == (int)(sizeof(dest) / sizeof(*dest))) return;
    dest[ndest].kind = kind;
    dest[ndest].group = (uint8_t)group;
    snprintf(dest[ndest].folder, sizeof(dest[ndest].folder), "%s", folder);
    ndest++;
    lap_picker_add(label, "");
}

static void do_transfer(bool move)
{
    act_n = targets(act_id);
    act_move = move;
    if (!act_n || ui_modal()) return;
    static char title[32];
    if (act_n > 1) snprintf(title, sizeof(title), "%s %d TO", move ? "MOVE" : "COPY", act_n);
    else snprintf(title, sizeof(title), "%s #%lu TO", move ? "MOVE" : "COPY", (unsigned long)act_id[0]);
    if (!lap_picker_open(title, dest_done)) return;
    ndest = 0;
    add_dest(D_GROUP, 0, "", "NO GROUP");
    for (int i = 0; i < P()->ngroups; i++) {
        const pj_group_t *g = &P()->group[i];
        add_dest(D_GROUP, g->id, "", g->name);
    }
    add_dest(D_NEWGROUP, 0, "", "NEW GROUP");
    for (int i = 0; i < st_items(); i++) {
        const st_item_t *k = st_item(i);
        char label[PJ_NAME + 4];
        snprintf(label, sizeof(label), "[=] %s", k->head.name);         /* the sign FILES has on its tab */
        if (strcmp(k->folder, st_folder())) add_dest(D_PROJECT, 0, k->folder, label);
    }
    add_dest(D_NEWPROJECT, 0, "", "NEW PROJECT");
    lap_picker_select(0);
}

static void do_export(void)
{
    act_n = targets(act_id);
    act_n = kept_only(act_id, act_n);
    if (act_n) (void)st_export(act_id, act_n);
    else ds_tell(DS_NOTE_WARN, "KEEP it first, it is only in memory");
}

static void drop_group(void) { pj_group_drop(P(), act_group); st_touch(); }
static void drop_proto(void) { pj_proto_drop(P(), act_proto); st_touch(); }
static void drop_caps(void) { (void)st_remove(act_id, act_n); }

/* "Delete NAME<rest>", in one line of the smallest screen: a long name gives way. */
static void delete_ask(const char *name, const char *rest, void (*yes)(void))
{
    char q[48];
    const int room = 44 - 7 - (int)strlen(rest), n = (int)strlen(name);
    if (n > room) snprintf(q, sizeof(q), "Delete %.*s..%s", room - 2, name, rest);
    else snprintf(q, sizeof(q), "Delete %s%s", name, rest);
    ui_confirm(q, yes);
}

static void do_delete(void)
{
    char q[48], rest[32];
    const int g = picked_group();
    const uint32_t p = picked_proto();
    if (g) {
        int n = 0;
        for (int k = 0; k < P()->ncaps; k++) n += P()->cap[k].group == g;
        act_group = g;
        if (n) snprintf(rest, sizeof(rest), ", keep %d capture%s?", n, n == 1 ? "" : "s");
        delete_ask(pj_group(P(), g)->name, n ? rest : ", an empty group?", drop_group);
        return;
    }
    if (p) {
        if (ds_proto_by_id(p) >= 0) { ds_tell(DS_NOTE_WARN, "captures in memory use that protocol"); return; }
        act_proto = p;
        delete_ask(pj_proto(P(), p)->name, " and its fields?", drop_proto);
        return;
    }
    act_n = targets(act_id);
    if (!act_n) return;
    if (act_n == 1) {
        const pj_cap_t *c = pj_cap(P(), act_id[0]);
        snprintf(q, sizeof(q), "#%lu %s", (unsigned long)act_id[0], c ? c->name : "");
        delete_ask(q, "?", drop_caps);
    } else {
        int stars = 0;
        for (int i = 0; i < act_n; i++) { const pj_cap_t *c = pj_cap(P(), act_id[i]); stars += c && (c->flags & PJ_STAR); }
        if (stars) snprintf(q, sizeof(q), "Delete %d captures, %d with a star?", act_n, stars);
        else snprintf(q, sizeof(q), "Delete %d captures?", act_n);
        ui_confirm(q, drop_caps);
    }
}

static void do_open(void)
{
    const pj_row_t *r = picked();
    if (!r) return;
    if (r->kind == PJR_CAP) { if (ds_cap_open(r->id) < 0) ds_tell(DS_NOTE_WARN, "that capture is gone"); return; }
    if (r->kind == PJR_GROUP) { pj_group_t *g = pj_group(P(), (int)r->id); if (g) { g->folded = !g->folded; st_touch(); } return; }
    if (r->kind == PJR_PROTOS) { F.protos = !F.protos; return; }
    const int p = ds_proto_by_id(r->id);            /* a protocol: one of its captures */
    for (int i = ds_caps() - 1; i >= 0 && p >= 0; i--) if (ds_cap(i)->proto == p) { ds_cap_open(ds_cap(i)->id); return; }
    const pj_proto_t *k = pj_proto(P(), r->id);
    const pj_cap_t *best = NULL;
    for (int i = 0; i < P()->ncaps && k; i++) {
        const pj_cap_t *c = &P()->cap[i];
        const int64_t off = (int64_t)(c->center_hz + (uint64_t)(int64_t)c->offset_hz) - (int64_t)k->center_hz;
        const int64_t d = (int64_t)c->baud_milli - k->baud_milli;
        if (c->mod == k->mod && off > -25000 && off < 25000 && d * 30 < k->baud_milli && -d * 30 < k->baud_milli) best = c;
    }
    if (best) ds_cap_open(best->id);
    else ds_tell(DS_NOTE_INFO, "no capture uses it now");
}

/* -- projects -- */

static void made(const char *text) { if (!st_new(text)) F.projects = false; }
static void copied(const char *text) { if (!st_save_as(F.pick, text)) F.projects = false; }
static void renamed(const char *text) { (void)st_edit(F.pick, text, NULL); }
static void wrote(const char *text) { (void)st_edit(F.pick, NULL, text); }
static void drop_project(void) { (void)st_delete(F.pick); F.pick_set = false; }

static void project_do(char k)
{
    const st_item_t *i = picked_item();
    char q[150];
    if (k == 'n') { ui_ask("Name the new project", "", PJ_NAME - 1, made); return; }
    if (!i) return;
    switch (k) {
    case '\r': if (!st_open(i->folder)) F.projects = false; break;
    case 'c':
        snprintf(q, sizeof(q), "%.*s 2", PJ_NAME - 3, i->head.name);
        ui_ask("Save a copy as", q, PJ_NAME - 1, copied);
        break;
    case 'm': ui_ask("Name this project", i->head.name, PJ_NAME - 1, renamed); break;
    case 't': ui_ask("Notes on this project", i->head.note, PJ_NOTE - 1, wrote); break;
    case 'd':
        if (i->head.ncaps) snprintf(q, sizeof(q), " and %d capture%s?", i->head.ncaps, i->head.ncaps == 1 ? "" : "s");
        else snprintf(q, sizeof(q), ", an empty project?");
        delete_ask(i->head.name, q, drop_project);
        break;
    default: break;
    }
}

static int project_faces(ui_face_t *f)
{
    const st_item_t *i = picked_item();
    const bool own = i && i->folder[0];
    int n = 0;
    f[n++] = (ui_face_t){ "SAVE AS", NULL, 'c', false, !i };
    f[n++] = (ui_face_t){ "NAME", NULL, 'm', false, !own };
    f[n++] = (ui_face_t){ "NOTES", NULL, 't', i && i->head.note[0], !i };
    f[n++] = (ui_face_t){ "DELETE", NULL, 'd', false, !own };
    return n;
}

static int cap_faces(ui_face_t *f)
{
    static uint32_t id[PJ_ROOM];
    const int n = targets(id);
    const bool thing = picked_group() || picked_proto(), none = !n, kept = all_kept(id, n);
    const pj_cap_t *c = n == 1 ? pj_cap(P(), id[0]) : NULL;
    int k = 0;
    f[k++] = (ui_face_t){ "NAME", NULL, 'n', false, none && !thing };
    f[k++] = (ui_face_t){ "NOTE", NULL, 't', c && c->note[0], none };
    f[k++] = kept || none ? (ui_face_t){ "STAR", NULL, '*', all_starred(id, n), none } : (ui_face_t){ "KEEP", NULL, '*', false, false };
    f[k++] = (ui_face_t){ "MOVE", NULL, 'm', false, none };
    f[k++] = (ui_face_t){ "COPY", NULL, 'c', false, none };
    f[k++] = (ui_face_t){ "EXPORT", NULL, 'x', false, none };
    f[k++] = (ui_face_t){ "DELETE", NULL, 'd', false, none && !thing };
    return k;
}

static void cap_do(char k)
{
    switch (k) {
    case 'n': do_name(); break;
    case 't': do_note(); break;
    case '*': do_star(); break;
    case 'm': do_transfer(true); break;
    case 'c': do_transfer(false); break;
    case 'x': do_export(); break;
    case 'd': do_delete(); break;
    default: break;
    }
}

/* LISTEN has KEEP beside the list already; in the tray the key is STAR. */
static int one_faces(ui_face_t *f) { F.one = true; const int n = cap_faces(f); F.one = false; return n; }
static void one_do(char k) { F.one = true; cap_do(k); F.one = false; }

void files_capture_tray(void)
{
    const ds_cap_t *c = ds_cap(ds_sel());
    if (!c) { ds_tell(DS_NOTE_WARN, "pick a capture in the list first"); return; }
    char t[40];
    snprintf(t, sizeof(t), "#%lu %s", (unsigned long)c->id, c->name);
    ui_tray_open(t, one_faces, one_do);
}

static void page_tray(void)
{
    char t[40];
    const pj_row_t *r = picked();
    if (F.projects) { const st_item_t *i = picked_item(); snprintf(t, sizeof(t), "%s", i ? i->head.name : "PROJECT"); }
    else if (F.marking && F.marks.n) snprintf(t, sizeof(t), "%d CAPTURES", F.marks.n);
    else if (r && r->kind == PJR_CAP) { const pj_cap_t *c = pj_cap(P(), r->id); snprintf(t, sizeof(t), "#%lu %s", (unsigned long)r->id, c ? c->name : ""); }
    else if (r && r->kind == PJR_GROUP) snprintf(t, sizeof(t), "GROUP %s", pj_group(P(), (int)r->id)->name);
    else if (r && r->kind == PJR_PROTO) snprintf(t, sizeof(t), "%s", pj_proto(P(), r->id)->name);
    else snprintf(t, sizeof(t), "FILES");
    ui_tray_open(t, F.projects ? project_faces : cap_faces, F.projects ? project_do : cap_do);
}

/* ---- the bar ------------------------------------------------------------------ */

static const char *const sort_name[PJ_SORTS] = { "TIME", "NAME", "FREQ", "MOD" };

int files_bar(lap_btn_t *k)
{
    static char v[12];
    int n = 0;
    if (F.projects) {
        k[n++] = (lap_btn_t){ "FILES", NULL, 'p', false, false, false };
        return n;
    }
    snprintf(v, sizeof(v), F.marks.n ? "%d" : "off", F.marks.n);
    if (F.marking && !F.marks.n) snprintf(v, sizeof(v), "tap rows");
    k[n++] = (lap_btn_t){ "PROJECTS", NULL, 'p', false, false, false };
    k[n++] = (lap_btn_t){ "SORT", sort_name[ui_prefs()->sort], 's', false, false, false };
    k[n++] = (lap_btn_t){ "GROUP", "new", 'g', false, !st_ready(), false };
    k[n++] = (lap_btn_t){ "SELECT", v, 'a', F.marking, !P()->ncaps, false };
    k[n++] = (lap_btn_t){ "IMPORT", NULL, 'i', false, !st_ready(), false };
    return n;
}

static bool bar_do(char k)
{
    switch (k) {
    case 'p':
        F.projects = !F.projects;
        F.pick_set = false;
        if (F.projects) st_scan();
        return true;
    case 's': ui_prefs()->sort = (uint8_t)((ui_prefs()->sort + 1) % PJ_SORTS); return true;
    case 'g': act_n = 0; ui_ask("Name the new group", "", PJ_NAME - 1, new_group_for); return true;
    case 'a': F.marking = !F.marking; F.marks.n = 0; return true;
    case 'i': (void)ds_import_keep(); return true;
    case 'q': F.close = true; return true;
    default: return false;
    }
}

bool files_take_close(void) { const bool c = F.close; F.close = false; return c; }

void files_leave(void)
{
    ui_list_stop(&F.drag);
    ui_list_stop(&F.pdrag);
}

/* ---- drawing ------------------------------------------------------------------- */

static const char *when(uint32_t unix_s)
{
    static char s[40];
    lap_time_t n = { 0 };
    lap_time(&n);
    if (!unix_s || n.unix <= 0) return "";
    /* the board's own zone: its clock against its unix time */
    int64_t zone = (int64_t)n.hour * 3600 + n.minute * 60 + n.second - n.unix % 86400;
    if (zone > 50400) zone -= 86400;
    if (zone < -43200) zone += 86400;
    const int64_t t = unix_s + zone, day = t / 86400;
    /* days to a date, Gregorian (H. Hinnant's civil_from_days) */
    const int64_t z = day + 719468, era = z / 146097;
    const int doe = (int)(z - era * 146097), yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const int doy = doe - (365 * yoe + yoe / 4 - yoe / 100), mp = (5 * doy + 2) / 153;
    snprintf(s, sizeof(s), "%02d-%02d %02d:%02d", mp < 10 ? mp + 3 : mp - 9, doy - (153 * mp + 2) / 5 + 1,
             (int)(t % 86400 / 3600), (int)(t % 3600 / 60));
    return s;
}

static uint64_t carrier(const pj_cap_t *c) { return c->center_hz + (uint64_t)(int64_t)c->offset_hz; }

/* Text over several rows, broken at spaces; rows used. */
static int wrapped(int x, int y, int w, int h, uint8_t ink, const char *s)
{
    int r = 0;
    while (*s && r < h && w > 4) {
        int n = (int)strlen(s);
        if (n > w) {
            n = w;
            while (n > w / 2 && s[n] != ' ') n--;
            if (s[n] != ' ') n = w;
        }
        ds_put(x, y + r++, w, ink, "%.*s", n, s);
        s += n;
        while (*s == ' ') s++;
    }
    return r;
}

static void cap_row(const pj_row_t *r, int x, int y, int w, bool sel)
{
    const pj_cap_t *c = pj_cap(P(), r->id);
    if (!c) return;
    const bool ram = (c->flags & PJ_RAM) != 0;
    const uint8_t ink = c->mod ? ds_mod_ink(c->mod) : LAP_WHITE;
    const uint8_t a = sel ? LAP_ATTR(LAP_BLACK, ink) : ram ? DS_DIM : DS_A(ink);
    int cx = x;
    if (F.marking) {
        const bool on = pj_picked(&F.marks, r->id);
        ds_put(cx, y, 3, on ? DS_GOOD : DS_DIM, "%s", on ? "[x]" : "[ ]");
        cx += 4;
    }
    cx += r->depth * 2;
    lap_put_cell(cx, y, c->flags & PJ_STAR ? '*' : c->note[0] ? '"' : ' ', DS_VALUE);
    cx += 2;
    w -= cx - x;
    x = cx;
    if (sel) lap_hline(x, y, w, ' ', a);
    /* the name, then from the right: frequency, rate, kind, number */
    char num[12];
    snprintf(num, sizeof(num), "#%lu", (unsigned long)c->id);
    int right = x + w;
    const char *mhz = ds_mhz(carrier(c));
    if (w >= 34) right -= ds_put_r(right, y, 7, a, "%.*s", (int)strlen(mhz) - 2, mhz) + 1;
    if (w >= 52) right -= ds_put_r(right, y, 12, a, "%11s", when(c->when)) + 1;
    if (w >= 40) { ds_put_r(right, y, 5, a, "%5s", c->mod ? ds_baud((float)c->baud_milli / 1000.0f) : ""); right -= 6; }
    ds_put_r(right, y, 5, a, "%-5s", c->mod ? ds_mod_name(c->mod) : "");
    right -= 6;
    const int nl = (int)strlen(num);
    /* "433.92 #6" says its number itself */
    const char *own = strstr(c->name, num);
    if (!own && right - x - nl - 1 >= 6) { ds_put_r(right, y, nl, a, "%s", num); right -= nl + 1; }
    ds_put(x, y, right - x, a, "%s", c->name[0] ? c->name : num);
}

static void file_row(const pj_row_t *r, int x, int y, int w, bool sel)
{
    w--;                                        /* clear of the frame */
    if (r->kind == PJR_CAP) { cap_row(r, x, y, w, sel); return; }
    const uint8_t ink = r->kind == PJR_GROUP ? LAP_CYAN | LAP_BRIGHT : LAP_MAGENTA | LAP_BRIGHT;
    const uint8_t a = sel ? LAP_ATTR(LAP_BLACK, ink) : DS_A(ink);
    if (sel) lap_hline(x, y, w, ' ', a);
    if (r->kind == PJR_GROUP) {
        const pj_group_t *g = pj_group(P(), (int)r->id);
        ds_put(x, y, w - 5, a, "%s %s", g && g->folded ? "[+]" : "[-]", g ? g->name : "");
        ds_put_r(x + w, y, 5, a, "%d", r->count);
    } else if (r->kind == PJR_PROTOS) {
        ds_put(x, y, w - 5, a, "%s PROTOCOLS", F.protos ? "[-]" : "[+]");
        ds_put_r(x + w, y, 5, a, "%d", r->count);
    } else {
        const pj_proto_t *k = pj_proto(P(), r->id);
        if (!k) return;
        const uint8_t pa = sel ? LAP_ATTR(LAP_BLACK, ds_mod_ink(k->mod)) : DS_A(ds_mod_ink(k->mod));
        if (sel) lap_hline(x, y, w, ' ', pa);
        ds_put(x + 4, y, w - 4, pa, "%-15s %-5s %6s", k->name, ds_mod_name(k->mod), ds_baud((float)k->baud_milli / 1000.0f));
        if (w >= 46) ds_put_r(x + w, y, 9, pa, "%d field%s", k->nfield, k->nfield == 1 ? "" : "s");
    }
}

/* Where the window is in the list, on the box's lower border. */
static void place(int x, int y, int w, int top, int shown, int total)
{
    if (total > shown) ds_put_r(x + w - 2, y, w - 4, DS_A(LAP_CYAN), " %d-%d of %d ", top + 1, top + shown, total);
}

static void list_box(int x, int y, int w, int h)
{
    char t[48];
    snprintf(t, sizeof(t), "%s %d", st_ready() ? P()->name : "OPENING", P()->ncaps);
    lap_box(x, y, w, h, t, DS_FRAME);
    r_list = (ds_box_t){ x + 1, y + 1, w - 2, h - 2 };
    const ds_box_t L = r_list;
    if (L.w < 10 || L.h < 1) return;
    if (!nrows) {
        pane_empty(L.x, L.y, L.w, L.h, st_ready() ? "nothing in this project yet" : "reading the card", st_ready() ? "KEEP a capture, or IMPORT a file" : "");
        return;
    }
    bool moving;
    const bool was = ui_picking();
    const int on = ui_list_finger(&F.drag, &L, nrows, &F.top, false, &moving);
    if (on >= 0) {
        pick_row(on);
        if (F.marking && rows[F.at].kind == PJR_CAP) {
            /* the first row says whether this slide marks or clears */
            if (!was) F.paint = !pj_picked(&F.marks, rows[F.at].id);
            pj_pick(&F.marks, rows[F.at].id, F.paint);
        }
    } else if (ui_list_follow(&F.drag, F.at, moving)) {
        if (F.at < F.top) F.top = F.at;
        if (F.at >= F.top + L.h) F.top = F.at - L.h + 1;
    }
    const int smax = nrows > L.h ? nrows - L.h : 0;
    if (F.top > smax) F.top = smax;
    if (F.top < 0) F.top = 0;
    for (int r = 0; r < L.h && F.top + r < nrows; r++) file_row(&rows[F.top + r], L.x, L.y + r, L.w, F.top + r == F.at);
    place(x, y + h - 1, w, F.top, L.h, nrows);
}

static void projects_box(int x, int y, int w, int h)
{
    const int n = st_items();
    char t[24];
    snprintf(t, sizeof(t), "PROJECTS %d", n);
    lap_box(x, y, w, h, t, DS_FRAME);
    r_list = (ds_box_t){ x + 1, y + 1, w - 2, h - 2 };
    const ds_box_t L = r_list;
    if (L.w < 10 || L.h < 1) return;
    (void)picked_item();
    if (!n) { pane_empty(L.x, L.y, L.w, L.h, "reading the card", ""); return; }
    bool moving;
    const int on = ui_list_finger(&F.pdrag, &L, n, &F.ptop, false, &moving);
    if (on >= 0) { pat = on; snprintf(F.pick, sizeof(F.pick), "%s", st_item(on)->folder); }
    else if (ui_list_follow(&F.pdrag, pat, moving)) {
        if (pat < F.ptop) F.ptop = pat;
        if (pat >= F.ptop + L.h) F.ptop = pat - L.h + 1;
    }
    const int smax = n > L.h ? n - L.h : 0;
    if (F.ptop > smax) F.ptop = smax;
    if (F.ptop < 0) F.ptop = 0;
    for (int r = 0; r < L.h && F.ptop + r < n; r++) {
        const st_item_t *i = st_item(F.ptop + r);
        const bool sel = F.ptop + r == pat, open = !strcmp(i->folder, st_folder());
        const uint8_t ink = open ? LAP_GREEN | LAP_BRIGHT : LAP_WHITE | LAP_BRIGHT, a = sel ? LAP_ATTR(LAP_BLACK, ink) : DS_A(ink);
        const int yy = L.y + r;
        if (sel) lap_hline(L.x + 1, yy, L.w - 2, ' ', a);
        ds_put(L.x + 2, yy, 24, a, "%s", i->head.name);
        int right = L.x + L.w - 2;
        if (i->head.center_hz && L.w >= 44) { const char *m = ds_mhz(i->head.center_hz); ds_put_r(right, yy, 8, a, "%.*s", (int)strlen(m) - 2, m); right -= 9; }
        ds_put_r(right, yy, 5, a, "%d", i->head.ncaps);
        if (open && L.w >= 38) ds_put_r(right - 5, yy, 5, a, "open");
    }
    place(x, y + h - 1, w, F.ptop, L.h, n);
}

static void project_detail(int x, int y, int w, int h)
{
    const st_item_t *i = picked_item();
    lap_box(x, y, w, h, i ? i->head.name : "PROJECT", DS_FRAME);
    if (!i || h < 4) return;
    x += 2; w -= 4; h -= 2; y++;
    int r = ds_put(x, y, w, DS_VALUE, "%d", i->head.ncaps);
    r += ds_put(x + r, y, w - r, DS_DIM, " capture%s  ", i->head.ncaps == 1 ? "" : "s");
    if (i->head.center_hz) { r += ds_put(x + r, y, w - r, DS_VALUE, "%s", ds_mhz(i->head.center_hz)); ds_put(x + r, y, w - r, DS_DIM, " MHz"); }
    if (h > 1) {
        r = ds_put(x, y + 1, w, DS_DIM, "folder ");
        ds_put(x + r, y + 1, w - r, DS_TEXT, i->folder[0] ? "projects/%s" : "caps", i->folder);
    }
    if (h > 3) (void)wrapped(x, y + 3, w, h - 3, DS_A(LAP_YELLOW), i->head.note[0] ? i->head.note : "");
}

static void cap_detail(const pj_cap_t *c, int x, int y, int w, int h)
{
    int r = ds_put(x, y, w, DS_VALUE, "%s", ds_mhz(carrier(c)));
    r += ds_put(x + r, y, w - r, DS_DIM, " MHz  ");
    if (c->mod) {
        r += ds_put(x + r, y, w - r, DS_A(ds_mod_ink(c->mod)), "%s %s", ds_mod_name(c->mod), ds_baud((float)c->baud_milli / 1000.0f));
        r += ds_put(x + r, y, w - r, DS_DIM, " Bd  ");
    }
    if (c->bits && r + 10 <= w) { r += ds_put(x + r, y, w - r, DS_VALUE, "%lu", (unsigned long)c->bits); ds_put(x + r, y, w - r, DS_DIM, " bits"); }
    if (h < 2) return;
    r = ds_put(x, y + 1, w, DS_TEXT, "#%lu  %s  ", (unsigned long)c->id, ds_dur(c->pairs, c->rate_hz));
    r += ds_put(x + r, y + 1, w - r, DS_DIM, "%s", when(c->when));
    const pj_group_t *g = pj_group(P(), c->group);
    if (c->flags & PJ_RAM) ds_put_r(x + w, y + 1, w - r, DS_WARN, "  only in memory");
    else if (g) ds_put_r(x + w, y + 1, w - r, DS_A(LAP_CYAN | LAP_BRIGHT), "  %s", g->name);
    int at = 2;
    if (c->note[0] && h > 2) at += wrapped(x, y + 2, w, h - 2 > 3 ? 3 : h - 2, DS_A(LAP_YELLOW), c->note);
    const int i = ds_cap_by_id(c->id), room = h - at - 1;
    if (room >= 5 && i >= 0 && !ds_shape(x, y + at + 1, w, room > 14 ? 14 : room, i, 0, UINT32_MAX))
        ds_put(x, y + at + 1, w, DS_FAINT, "samples not in memory");
}

static void file_detail(int x, int y, int w, int h)
{
    const pj_row_t *r = picked();
    char t[48] = "FILES";
    const pj_cap_t *c = r && r->kind == PJR_CAP ? pj_cap(P(), r->id) : NULL;
    const pj_proto_t *k = r && r->kind == PJR_PROTO ? pj_proto(P(), r->id) : NULL;
    const pj_group_t *g = r && r->kind == PJR_GROUP ? pj_group(P(), (int)r->id) : NULL;
    if (F.marking && F.marks.n) snprintf(t, sizeof(t), "%d SELECTED", F.marks.n);
    else if (c) snprintf(t, sizeof(t), "%s", c->name[0] ? c->name : "CAPTURE");
    else if (k) snprintf(t, sizeof(t), "%s", k->name);
    else if (g) snprintf(t, sizeof(t), "%s", g->name);
    else snprintf(t, sizeof(t), "%s", P()->name);
    lap_box(x, y, w, h, t, DS_FRAME);
    x += 2; w -= 4; y++; h -= 2;
    if (h < 1) return;
    if (c) { cap_detail(c, x, y, w, h); return; }
    if (k) {
        int n = ds_put(x, y, w, DS_VALUE, "%s", ds_mhz(k->center_hz));
        n += ds_put(x + n, y, w - n, DS_DIM, " MHz  ");
        ds_put(x + n, y, w - n, DS_A(ds_mod_ink(k->mod)), "%s %s Bd", ds_mod_name(k->mod), ds_baud((float)k->baud_milli / 1000.0f));
        for (int f = 0; f < k->nfield && f + 1 < h; f++) {
            n = ds_put(x, y + 1 + f, 12, DS_A(ds_field_ink(k->field[f].type)), "%s", k->field_name[f][0] ? k->field_name[f] : ds_field_type_name(k->field[f].type));
            ds_put(x + 13, y + 1 + f, w - 13, DS_DIM, "bits %u to %u", k->field[f].start, k->field[f].end - 1u);
        }
        return;
    }
    if (g) { ds_put(x, y, w, DS_DIM, "%d capture%s", r->count, r->count == 1 ? "" : "s"); return; }
    if (P()->note[0]) (void)wrapped(x, y, w, h, DS_A(LAP_YELLOW), P()->note);
    else ds_put(x, y, w, DS_DIM, "%d group%s, %d protocol%s", P()->ngroups, P()->ngroups == 1 ? "" : "s", P()->nprotos, P()->nprotos == 1 ? "" : "s");
}

static void act_strip(int x, int y, int w, int kh, bool all)
{
    static ui_face_t f[UI_STRIP_MAX];
    int n = 0;
    f[n++] = (ui_face_t){ "OPEN", NULL, '\r', false, F.projects ? !picked_item() : !picked() };
    if (F.projects) f[n++] = (ui_face_t){ "NEW", NULL, 'n', false, !st_ready() };
    if (all) n += F.projects ? project_faces(f + n) : cap_faces(f + n);
    else f[n++] = (ui_face_t){ "MORE", NULL, 'z', false, F.projects ? !picked_item() : !picked() };
    ui_strip(&s_act, x, y, w, kh, !all ? n : n > 6 ? 4 : 3, HUE, f, n);
}

void files_draw(int x, int y, int w, int h, bool bar)
{
    refresh();
    s_act.n = s_bar.n = 0;
    if (bar) {
        static lap_btn_t b[8];
        static ui_face_t f[UI_STRIP_MAX];
        int n = files_bar(b);
        for (int i = 0; i < n; i++) f[i] = (ui_face_t){ b[i].label, b[i].value, b[i].key, b[i].on, b[i].dim };
        f[n++] = (ui_face_t){ "CLOSE", NULL, 'q', false, false };
        const int bh = h >= 26 ? 4 : 3;
        h -= bh;
        ui_strip(&s_bar, x, y + h, w, bh, n, LAP_CYAN, f, n);
    }
    const bool wide = w >= 80;
    if (!wide && h < 30) {                      /* a small screen: the list, OPEN and the tray */
        if (F.projects) projects_box(x, y, w, h - 4); else list_box(x, y, w, h - 4);
        act_strip(x, y + h - 4, w, 4, false);
        return;
    }
    const int kh = h >= (wide ? 18 : 44) ? 4 : 3, keys = kh * 2;
    if (wide) {
        const int lw = w * 52 / 100, rx = x + lw + 1, rw = w - lw - 1;
        if (F.projects) { projects_box(x, y, lw, h); project_detail(rx, y, rw, h - keys); }
        else { list_box(x, y, lw, h); file_detail(rx, y, rw, h - keys); }
        act_strip(rx, y + h - keys, rw, kh, true);
        return;
    }
    const int dh = (h - keys) * 2 / 5, lh = h - keys - dh;
    if (F.projects) { projects_box(x, y, w, lh); project_detail(x, y + lh, w, dh); }
    else { list_box(x, y, w, lh); file_detail(x, y + lh, w, dh); }
    act_strip(x, y + h - keys, w, kh, true);
}

/* ---- keys and taps -------------------------------------------------------------- */

static bool act_key(char k)
{
    if (k == ' ' || !k) return true;
    if (k == 'z') { page_tray(); return true; }
    if (F.projects) project_do(k);
    else if (k == '\r') do_open();
    else cap_do(k);
    return true;
}

static void step_row(int d)
{
    if (F.projects) {
        const int n = st_items();
        int i = pat + d;
        if (i >= n) i = n - 1;
        if (i < 0) i = 0;
        if (i < n) { pat = i; snprintf(F.pick, sizeof(F.pick), "%s", st_item(i)->folder); F.pick_set = true; }
    } else pick_row(F.at + d);
}

static void mark_row(int i)
{
    const pj_row_t *r = &rows[i];
    if (r->kind == PJR_CAP) { pj_pick(&F.marks, r->id, !pj_picked(&F.marks, r->id)); return; }
    if (r->kind != PJR_GROUP) return;
    bool all = true;                            /* a group: all of it, or none */
    for (int k = 0; k < P()->ncaps; k++) if (P()->cap[k].group == r->id && !pj_picked(&F.marks, P()->cap[k].id)) all = false;
    for (int k = 0; k < P()->ncaps; k++) if (P()->cap[k].group == r->id) pj_pick(&F.marks, P()->cap[k].id, !all);
}

bool files_key(lap_key_t key, char ch)
{
    const int page = r_list.h > 1 ? r_list.h - 1 : 1;
    switch (key) {
    case LAP_KEY_UP: case LAP_KEY_WHEEL_UP: step_row(-1); return true;
    case LAP_KEY_DOWN: case LAP_KEY_WHEEL_DOWN: step_row(+1); return true;
    case LAP_KEY_PGUP: step_row(-page); return true;
    case LAP_KEY_PGDN: step_row(+page); return true;
    case LAP_KEY_HOME: step_row(-PJ_ROWS); return true;
    case LAP_KEY_ENTER: return act_key('\r');
    case LAP_KEY_DELETE: return act_key('d');
    case LAP_KEY_BACK:
        if (F.projects) { F.projects = false; return true; }
        if (F.marking) { F.marking = false; F.marks.n = 0; return true; }
        return false;
    case LAP_KEY_CHAR:
        if (ch == ' ' && F.marking && !F.projects && picked()) { mark_row(F.at); return true; }
        if (F.projects && ch == 'p') return bar_do('p');
        if (!F.projects && bar_do(ch)) return true;
        if (strchr("ntm*cxd", ch) && ch) return act_key(ch);
        return false;
    default: return false;
    }
}

bool files_touch(int col, int row)
{
    if (ui_picking()) return true;
    char k = ui_strip_hit(&s_bar, col, row);
    if (k) { if (k != ' ') (void)bar_do(k); return true; }
    k = ui_strip_hit(&s_act, col, row);
    if (k) return act_key(k);
    if (!ds_in(&r_list, col, row)) return false;
    const int i = (F.projects ? F.ptop : F.top) + row - r_list.y;
    if (F.projects) {
        if (i >= st_items()) return true;
        if (i == pat) { project_do('\r'); return true; }
        step_row(i - pat);
        return true;
    }
    if (i >= nrows) return true;
    if (F.marking && (rows[i].kind == PJR_CAP || rows[i].kind == PJR_GROUP)) { pick_row(i); mark_row(i); return true; }
    if (i == F.at) do_open();
    else pick_row(i);
    return true;
}
