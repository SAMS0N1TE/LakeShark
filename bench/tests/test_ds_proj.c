/* DISSECT projects: the project file, names, lists, the sliding finger
 * (ds_proj.c), and the card work (ds_store.c) against a card in memory whose
 * power can be cut in the middle of any write. */
#include "ds_core.h"
#include "ds_store.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned failures;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%s:%d: %s\n", __func__, __LINE__, #c); ++failures; } } while (0)

/* ---- a card ---------------------------------------------------------------- */

typedef struct { char path[128]; bool dir, used; size_t n; uint8_t *data; } node_t;
static node_t node[700];
static long power = -1;                 /* bytes and changes left before the power goes; -1 stays on */
static bool dead;
static const char *broken;              /* reading this file fails */
static bool no_write;                   /* every write fails */
static uint32_t clock_ms;
static struct { bool used; int op; char path[128]; uint32_t off, len; void *out; uint8_t *data; } job[4];

static node_t *find(const char *p)
{
    for (size_t i = 0; i < sizeof(node) / sizeof(*node); i++) if (node[i].used && pj_same(node[i].path, p)) return &node[i];
    return NULL;
}
static node_t *make(const char *p, bool dir)
{
    for (size_t i = 0; i < sizeof(node) / sizeof(*node); i++) if (!node[i].used) {
        node[i] = (node_t){ .dir = dir, .used = true };
        snprintf(node[i].path, sizeof(node[i].path), "%s", p);
        return &node[i];
    }
    abort();
}
static void drop(node_t *f) { free(f->data); memset(f, 0, sizeof(*f)); }
static bool child(const node_t *f, const char *d)
{
    const size_t n = strlen(d);
    return !strncmp(f->path, d, n) && f->path[n] == '/' && !strchr(f->path + n + 1, '/');
}
static bool parent_there(const char *p)
{
    char d[128];
    snprintf(d, sizeof(d), "%s", p);
    *strrchr(d, '/') = 0;
    const node_t *f = find(d);
    return f && f->dir;
}
static void put(const char *p, const void *data, size_t n)
{
    node_t *f = find(p);
    if (!f) f = make(p, false);
    free(f->data);
    f->data = malloc(n + 1);
    memcpy(f->data, data, n);
    f->n = n;
}
static bool spend(void) { if (dead) return false; if (power < 0) return true; if (!power) { dead = true; return false; } power--; return true; }

enum { J_READ, J_WRITE, J_LIST, J_SIZE, J_MKDIR, J_REMOVE };
static int start(int op, const char *p, uint32_t off, void *out, uint32_t len, const void *data)
{
    CHECK(strlen(p) < 112);
    for (int i = 0; i < 4; i++) if (!job[i].used) {
        job[i].used = true; job[i].op = op; job[i].off = off; job[i].out = out; job[i].len = len; job[i].data = NULL;
        snprintf(job[i].path, sizeof(job[i].path), "%s", p);
        if (data) { job[i].data = malloc(len + 1); memcpy(job[i].data, data, len); }
        return i;
    }
    return LAP_SD_EBUSY;
}
int lap_sd_read(const char *p, uint32_t off, void *buf, uint32_t len) { return start(J_READ, p, off, buf, len, NULL); }
int lap_sd_write(const char *p, uint32_t off, const void *d, uint32_t len) { return start(J_WRITE, p, off, NULL, len, d); }
int lap_sd_list(const char *d, lap_sd_entry_t *out, int max) { return start(J_LIST, d, 0, out, (uint32_t)max, NULL); }
int lap_sd_size(const char *p) { return start(J_SIZE, p, 0, NULL, 0, NULL); }
int lap_sd_mkdir(const char *p) { return start(J_MKDIR, p, 0, NULL, 0, NULL); }
int lap_sd_remove(const char *p) { return start(J_REMOVE, p, 0, NULL, 0, NULL); }
int lap_sd_poll(int i)
{
    if (i < 0 || i > 3 || !job[i].used) return LAP_SD_EINVAL;
    job[i].used = false;
    uint8_t *data = job[i].data;
    job[i].data = NULL;
    const char *p = job[i].path;
    node_t *f = find(p);
    int r = LAP_SD_EIO;
    if (dead) { free(data); return r; }
    switch (job[i].op) {
    case J_READ:
        if (broken && !strcmp(p, broken)) break;
        if (!f || f->dir) { r = LAP_SD_ENOENT; break; }
        r = job[i].off >= f->n ? 0 : (int)(f->n - job[i].off < job[i].len ? f->n - job[i].off : job[i].len);
        memcpy(job[i].out, f->data + job[i].off, (size_t)r);
        break;
    case J_WRITE: {
        if (no_write) { r = LAP_SD_EIO; break; }
        if (!f && (job[i].off || !parent_there(p))) { r = LAP_SD_ENOENT; break; }
        if (!spend()) break;
        if (!f) f = make(p, false);
        if (!job[i].off) f->n = 0;
        const size_t end = job[i].off + job[i].len;
        f->data = realloc(f->data, (end > f->n ? end : f->n) + 1);
        uint32_t k = 0;
        for (; k < job[i].len; k++) {
            if (!(k & 63) && !spend()) break;           /* the card goes dark inside a write */
            f->data[job[i].off + k] = data[k];
            if (job[i].off + k >= f->n) f->n = job[i].off + k + 1;
        }
        r = k == job[i].len ? (int)k : LAP_SD_EIO;
        break;
    }
    case J_LIST: {
        if (!f || !f->dir) { r = LAP_SD_ENOENT; break; }
        lap_sd_entry_t *e = job[i].out;
        r = 0;
        for (size_t k = 0; k < sizeof(node) / sizeof(*node) && r < (int)job[i].len; k++) if (node[k].used && child(&node[k], p)) {
            snprintf(e[r].name, sizeof(e[r].name), "%s", strrchr(node[k].path, '/') + 1);
            e[r].dir = node[k].dir;
            e[r++].size = (uint32_t)node[k].n;
        }
        break;
    }
    case J_SIZE: r = f ? (int)f->n : LAP_SD_ENOENT; break;
    case J_MKDIR:
        if (f) { r = 0; break; }
        if (!parent_there(p)) { r = LAP_SD_ENOENT; break; }
        if (spend()) { make(p, true); r = 0; }
        break;
    case J_REMOVE:
        if (!f) { r = LAP_SD_ENOENT; break; }
        for (size_t k = 0; f->dir && k < sizeof(node) / sizeof(*node); k++) if (node[k].used && child(&node[k], p)) goto out;
        if (spend()) { drop(f); r = 0; }
        break;
    }
out:
    free(data);
    return r;
}
uint32_t lap_millis(void) { return clock_ms; }
void lap_log(const char *fmt, ...) { (void)fmt; }
void lap_time(lap_time_t *t) { memset(t, 0, sizeof(*t)); }

/* ---- the core's part -------------------------------------------------------- */

static uint32_t next_id = 1000, gone_n, added_n;
static char said[64];
static pj_listen_t given;
static void h_fill(pj_t *p) { (void)p; }
static void h_leave(void) { }
static void h_opened(pj_t *p) { given = p->listen; }
static void h_gone(uint32_t id) { (void)id; gone_n++; }
static void h_added(uint32_t id) { (void)id; added_n++; }
static uint32_t h_new(void) { return ++next_id; }
static void h_seen(uint32_t id) { if (id > next_id) next_id = id; }
static void h_say(uint8_t level, const char *text) { (void)level; snprintf(said, sizeof(said), "%s", text); }
static const st_hooks_t hooks = { h_fill, h_leave, h_opened, h_gone, h_added, h_new, h_seen, h_say };

static void settle(void) { int idle = 0; for (int i = 0; i < 20000 && idle < 200; i++) { clock_ms += 20; idle = st_tick(true) ? 0 : idle + 1; } CHECK(!st_running()); }
static void boot(const char *folder) { for (int i = 0; i < 4; i++) { free(job[i].data); memset(&job[i], 0, sizeof(job[i])); } power = -1; dead = false; st_start(&hooks, folder); settle(); }

static const char caps[] = ST_ROOT "/caps";
static void side(char *out, size_t cap, const char *hexname, unsigned long hz)
{
    snprintf(out, cap, "DISSECT1\nname %s\ncapture %lu 250000 200 200 20 250000 -400 -30 0 0\noverride 0 0 -32768 0 0 0\nmark 0\n"
             "protocol 4 1 1200000 %lu -1 0 50524f544f2031\nfield 1 0 0 -1 0 16 0 0 0 -\n", hexname, hz, hz + 900);
}
static void old_capture(unsigned id)
{
    char p[128], text[400];
    uint8_t iq[400];
    side(text, sizeof(text), "676172616765", 433920000);       /* garage */
    for (size_t i = 0; i < sizeof(iq); i++) iq[i] = (uint8_t)(i * id + 7);
    snprintf(p, sizeof(p), "%s/%u.txt", caps, id);
    put(p, text, strlen(text));
    snprintf(p, sizeof(p), "%s/%u.iq", caps, id);
    put(p, iq, sizeof(iq));
}
static void new_card(void)
{
    for (size_t i = 0; i < sizeof(node) / sizeof(*node); i++) if (node[i].used) drop(&node[i]);
    make("/sdcard", true); make("/sdcard/apps_data", true); make("/sdcard/apps_data/dissect", true);
    make(ST_ROOT, true); make(caps, true);
    next_id = 1000;
    broken = NULL;
    said[0] = 0;
}
static bool intact(const char *dir, unsigned id, unsigned made_as)
{
    char p[128];
    snprintf(p, sizeof(p), "%s/%u.iq", dir, id);
    const node_t *f = find(p);
    if (!f || f->n != 400) return false;
    for (size_t i = 0; i < 400; i++) if (f->data[i] != (uint8_t)(i * made_as + 7)) return false;
    snprintf(p, sizeof(p), "%s/%u.txt", dir, id);
    return find(p) != NULL;
}
static int files_in(const char *dir) { int n = 0; for (size_t i = 0; i < sizeof(node) / sizeof(*node); i++) n += node[i].used && child(&node[i], dir); return n; }

/* ---- the project file -------------------------------------------------------- */

static pj_t a, b;
static char text[PJ_TEXT + 1], cut[PJ_TEXT + 1];

static void sample(pj_t *p)
{
    memset(p, 0, sizeof(*p));
    snprintf(p->name, sizeof(p->name), "Garage doors");
    snprintf(p->note, sizeof(p->note), "two fobs, the old one is weak");
    p->used = 77;
    p->listen = (pj_listen_t){ 868300000, 100000, -32768, 45, 12, 20, 800, 300, "LR2021 A" };
    const int g = pj_group_add(p, "left door"), h = pj_group_add(p, "right door");
    pj_group(p, h)->folded = 1;
    for (uint32_t i = 1; i <= 5; i++) {
        pj_cap_t *c = pj_add(p, i * 11);
        c->center_hz = 868300000 + i * 1000; c->offset_hz = -(int)i; c->rate_hz = 250000; c->pairs = 5000 * i; c->bits = 48; c->when = 1798700000u + i;
        c->mod = (uint8_t)(1 + i % 3); c->baud_milli = 1200000;
        snprintf(c->name, sizeof(c->name), "fob %u", (unsigned)(9 - i));
        c->group = (uint8_t)(i == 1 ? g : i == 2 ? h : 0);
    }
    pj_cap(p, 22)->flags = PJ_STAR;
    snprintf(pj_cap(p, 22)->note, PJ_CAPNOTE, "capture 99 is not a line of its own");
    pj_cap(p, 33)->flags = PJ_BUNDLE;
    pj_cap(p, 55)->flags = PJ_RAM;
    pj_proto_t *k = pj_proto_slot(p, 4);
    k->mod = 1; k->baud_milli = 1200000; k->center_hz = 868300000; k->pick = -1; k->guess = 2; k->nfield = 2; k->manual = 2;
    snprintf(k->name, sizeof(k->name), "old fob");
    k->field[0] = (lap_sig_field_t){ 1, 0, 0, -1, 0, 16, 0, 0, 0 };
    k->field[1] = (lap_sig_field_t){ 9, 0, 0, 3, 40, 48, 16, 40, 0 };
    snprintf(k->field_name[1], 12, "check me");
}

static void test_file(void)
{
    sample(&a);
    const size_t n = pj_write(&a, 9, text, sizeof(text));
    CHECK(n > 0);
    CHECK(pj_check(text, n) == 9);
    memcpy(cut, text, n + 1);
    CHECK(pj_read(&b, cut, n));
    CHECK(b.gen == 9 && b.used == 77 && !strcmp(b.name, a.name) && !strcmp(b.note, a.note));
    CHECK(!memcmp(&b.listen, &a.listen, sizeof(a.listen)));
    CHECK(b.ncaps == 4 && !pj_cap(&b, 55));             /* the one in memory is not written */
    CHECK(!memcmp(pj_cap(&b, 22), pj_cap(&a, 22), sizeof(pj_cap_t)));
    CHECK(pj_cap(&b, 33)->flags == PJ_BUNDLE && pj_cap(&b, 33)->offset_hz == -3);
    CHECK(b.ngroups == 2 && pj_group(&b, 2)->folded && !strcmp(pj_group(&b, 1)->name, "left door"));
    CHECK(b.nprotos == 1 && !memcmp(&b.proto[0], &a.proto[0], sizeof(pj_proto_t)));
    memcpy(cut, text, PJ_HEAD);
    pj_head_t h;
    CHECK(pj_head(&h, cut, n < PJ_HEAD ? n : PJ_HEAD));
    CHECK(h.gen == 9 && h.ncaps == 4 && h.max_id == 44 && h.center_hz == 868300000 && !strcmp(h.name, "Garage doors"));
    /* cut short anywhere, or one letter off: refused */
    for (size_t k = 0; k < n; k++) {
        CHECK(!pj_check(text, k));
        memcpy(cut, text, n + 1);
        cut[k] ^= 1;
        CHECK(!pj_check(cut, n));
    }
    CHECK(!pj_read(&b, cut, n) && !b.ncaps && !b.name[0]);
    CHECK(pj_newest(0, 0) == -1 && pj_newest(3, 2) == 0 && pj_newest(0, 2) == 1 && pj_newest(7, 8) == 1);
    /* the biggest project there can be still fits its file */
    memset(&a, 0, sizeof(a));
    memset(a.note, 'n', PJ_NOTE - 1);
    memset(a.name, 'n', PJ_NAME - 1);
    for (uint32_t i = 0; i < PJ_CAPS; i++) {
        pj_cap_t *c = pj_add(&a, 4294960000u + i);
        c->flags = PJ_STAR; c->group = 16; c->mod = 9; c->baud_milli = c->rate_hz = c->pairs = c->bits = c->when = UINT32_MAX;
        c->center_hz = 6000000000u; c->offset_hz = INT32_MIN;
        memset(c->name, 'x', PJ_CAPNAME - 1);
        memset(c->note, 'y', PJ_CAPNOTE - 1);
    }
    for (uint32_t i = 0; i < PJ_PROTOS; i++) {
        pj_proto_t *k = pj_proto_slot(&a, UINT32_MAX - 20 + i);
        k->mod = 1; k->baud_milli = UINT32_MAX; k->center_hz = 6000000000u; k->nfield = PJ_FIELDS; k->manual = 0xFFFF;
        memset(k->name, 'p', 15);
        for (int f = 0; f < PJ_FIELDS; f++) { k->field[f] = (lap_sig_field_t){ 9, 3, 1, -1, 60000, 60001, 60000, 60001, 0 }; memset(k->field_name[f], 'f', 11); }
    }
    CHECK(pj_write(&a, UINT32_MAX, text, PJ_TEXT) > 0);
}

static void test_names(void)
{
    char n[32];
    pj_fat(n, sizeof(n), "  Bob's: \"door\" / left?. "); CHECK(!strcmp(n, "Bob_s_ _door_ _ left_"));
    pj_fat(n, sizeof(n), "..");      CHECK(!strcmp(n, "unnamed"));
    pj_fat(n, sizeof(n), "***");     CHECK(!strcmp(n, "unnamed"));
    pj_fat(n, sizeof(n), "con");     CHECK(!strcmp(n, "_con"));
    pj_fat(n, sizeof(n), "COM3.x");  CHECK(!strcmp(n, "_COM3.x"));
    pj_fat(n, sizeof(n), "company"); CHECK(!strcmp(n, "company"));
    pj_fat(n, sizeof(n), "\xc3\xa4" "b"); CHECK(!strcmp(n, "__b"));
    pj_fat(n, PJ_FOLDER, "a name that is far too long for a folder"); CHECK(!strcmp(n, "a name that is far"));
    CHECK(pj_clean(n, sizeof(n), " a\nb ") && !strcmp(n, "a b"));
    CHECK(!pj_clean(n, sizeof(n), " \t ") );
    uint32_t id;
    CHECK(pj_file("3268.iq", &id) == PJ_F_IQ && id == 3268);
    CHECK(pj_file("12.LSC", &id) == PJ_F_BUNDLE && pj_file("12.txt", &id) == PJ_F_INFO);
    CHECK(!pj_file("12.txt.bak", &id) && !pj_file("012.txt", &id) && !pj_file("notes.txt", &id) && !pj_file("99999999999.iq", &id));
    CHECK(pj_file("PROJECT.A", &id) == PJ_F_PROJECT);
}

static void test_groups_rows(void)
{
    pj_row_t r[PJ_ROWS];
    sample(&a);
    CHECK(pj_group_add(&a, "LEFT DOOR") == 1 && a.ngroups == 2);        /* the same group, not a second one */
    CHECK(!pj_group_name(&a, 2, "left door") && pj_group_name(&a, 2, "Right Door"));
    int n = pj_rows(&a, r, PJ_ROWS, PJ_BY_TIME, false, false);
    /* left door, 11, right door (folded), 55 44 33, PROTOCOLS */
    CHECK(n == 7 && r[0].kind == PJR_GROUP && r[1].id == 11 && r[2].id == 2 && r[2].count == 1 && r[3].id == 55 && r[5].id == 33 && r[6].kind == PJR_PROTOS);
    n = pj_rows(&a, r, PJ_ROWS, PJ_BY_TIME, true, true);
    CHECK(n == 8 && r[3].id == 33 && r[5].id == 55 && r[7].kind == PJR_PROTO);
    n = pj_rows(&a, r, PJ_ROWS, PJ_BY_NAME, false, false);              /* fob 4 is 55, fob 5 is 44 */
    CHECK(r[3].id == 55 && r[4].id == 44 && r[5].id == 33);
    n = pj_rows(&a, r, PJ_ROWS, PJ_BY_FREQ, false, false);
    CHECK(r[3].id == 33 && r[5].id == 55);
    n = pj_rows(&a, r, PJ_ROWS, PJ_BY_MOD, false, false);               /* 33: 1, 44: 2, 55: 3 */
    CHECK(r[3].id == 33 && r[4].id == 44 && r[5].id == 55);
    pj_group_drop(&a, 1);
    CHECK(pj_cap(&a, 11) && !pj_cap(&a, 11)->group);
    pj_pick_t s = { 0 };
    pj_pick(&s, 11, true); pj_pick(&s, 11, true); pj_pick(&s, 33, true); pj_pick(&s, 44, true); pj_pick(&s, 33, false);
    CHECK(s.n == 2 && pj_picked(&s, 44) && !pj_picked(&s, 33));
    pj_drop(&a, 44); pj_pick_sync(&s, &a);
    CHECK(s.n == 1 && s.id[0] == 11);
    /* protocols nobody worked on give way, others do not */
    memset(&b, 0, sizeof(b));
    for (uint32_t i = 1; i <= PJ_PROTOS; i++) { pj_proto_t *k = pj_proto_slot(&b, i); k->pick = -1; snprintf(k->name, 16, i == 3 ? "PROTO 3" : "mine"); }
    CHECK(pj_proto_slot(&b, 90) && !pj_proto(&b, 3) && pj_proto(&b, 1));
    pj_proto(&b, 90)->pick = 2;
    CHECK(!pj_proto_slot(&b, 91));
}

/* ---- the finger --------------------------------------------------------------- */

static ds_slide_t slide;
static int top;
static const ds_rows_t longlist = { 10, 100, 400, 17, 10, 40, false }, shortlist = { 10, 100, 400, 17, 10, 6, false };
static int finger(const ds_rows_t *r, int y0, int x, int y, uint32_t at) { return ds_slide(&slide, &(ds_finger_t){ true, 50, y0, x, y }, r, &top, at); }
static void lift(void) { CHECK(ds_slide(&slide, &(ds_finger_t){ 0 }, &longlist, &top, 0) == -1 && slide.mode == DS_SLIDE_NONE); }
#define ROW(k) (100 + 17 * (k) + 8)

static void test_finger(void)
{
    /* a plain tap is not ours */
    top = 5;
    CHECK(finger(&longlist, ROW(3), 50, ROW(3), 1000) == -1);
    CHECK(finger(&longlist, ROW(3), 51, ROW(3) + 2, 1200) == -1 && slide.mode == DS_SLIDE_WAIT);
    lift();
    /* a long list, moved at once: scrolls as before */
    CHECK(finger(&longlist, ROW(3), 50, ROW(3), 2000) == -1);
    CHECK(finger(&longlist, ROW(3), 50, ROW(5), 2060) == -1 && slide.mode == DS_SLIDE_LET);
    CHECK(finger(&longlist, ROW(3), 50, ROW(5), 2900) == -1 && top == 5);
    lift();
    /* rested, then moved: picks what is under it */
    CHECK(finger(&longlist, ROW(3), 50, ROW(3), 3000) == -1);
    CHECK(finger(&longlist, ROW(3), 50, ROW(3), 3250) == 8 && slide.mode == DS_SLIDE_PICK);
    CHECK(finger(&longlist, ROW(3), 50, ROW(6), 3300) == 11);
    CHECK(finger(&longlist, ROW(3), 300, ROW(2), 3350) == 7 && top == 5);
    /* at the last row the list moves on, a row at a time, and stops at its end */
    CHECK(finger(&longlist, ROW(3), 50, ROW(9), 3400) == 14);
    CHECK(finger(&longlist, ROW(3), 50, ROW(9), 3430) == 14);
    CHECK(finger(&longlist, ROW(3), 50, ROW(9), 3500) == 15 && top == 6);
    for (uint32_t t = 3600; t < 9000; t += 30) (void)finger(&longlist, ROW(3), 50, 700, t);
    CHECK(top == 30 && finger(&longlist, ROW(3), 50, 700, 9000) == 39);
    for (uint32_t t = 9000; t < 14000; t += 30) (void)finger(&longlist, ROW(3), 50, 20, t);
    CHECK(top == 0 && finger(&longlist, ROW(3), 50, 20, 14000) == 0);
    lift();
    /* resting on the last row does not run away with the list */
    top = 0;
    for (uint32_t t = 20000; t < 22000; t += 30) (void)finger(&longlist, ROW(9), 50, ROW(9), t);
    CHECK(top == 0 && finger(&longlist, ROW(9), 50, ROW(9), 22000) == 9);
    lift();
    /* a list that fits: any drag along it picks, at once */
    CHECK(finger(&shortlist, ROW(1), 50, ROW(1), 30000) == -1);
    CHECK(finger(&shortlist, ROW(1), 50, ROW(3), 30040) == 3 && slide.mode == DS_SLIDE_PICK);
    CHECK(finger(&shortlist, ROW(1), 50, ROW(9), 30080) == 5 && top == 0);
    lift();
    /* sideways turns the page, and a finger from elsewhere is not ours */
    CHECK(finger(&shortlist, ROW(1), 50, ROW(1), 31000) == -1);
    CHECK(finger(&shortlist, ROW(1), 120, ROW(1) + 3, 31040) == -1 && slide.mode == DS_SLIDE_LET);
    lift();
    CHECK(finger(&shortlist, 40, 50, ROW(3), 32000) == -1 && slide.mode == DS_SLIDE_LET);
    CHECK(finger(&shortlist, ROW(8), 50, ROW(8), 33000) == -1 && slide.mode == DS_SLIDE_LET);      /* under the last row */
    lift();
    /* a table whose cells are marked sideways: resting picks nothing, up or down does, also in a long list */
    const ds_rows_t cells = { 10, 100, 400, 17, 10, 40, true };
    top = 0;
    CHECK(finger(&cells, ROW(3), 50, ROW(3), 40000) == -1);
    CHECK(finger(&cells, ROW(3), 50, ROW(3), 40600) == -1);
    CHECK(finger(&cells, ROW(3), 50, ROW(5), 40640) == 5 && slide.mode == DS_SLIDE_PICK);
    lift();
    CHECK(finger(&cells, ROW(3), 50, ROW(3), 41000) == -1);
    CHECK(finger(&cells, ROW(3), 120, ROW(3) + 3, 41600) == -1 && slide.mode == DS_SLIDE_LET);
    lift();
}

/* ---- the card ------------------------------------------------------------------ */

static void test_migration(void)
{
    new_card();
    for (unsigned i = 1; i <= 40; i++) old_capture(i * 3);
    put(ST_ROOT "/caps/holiday.jpg", "mine", 4);
    put(ST_ROOT "/caps/500.iq", "half a save", 11);
    put(ST_ROOT "/protocol-1-2.txt", "table", 5);
    const int before = files_in(caps);
    boot("");
    pj_t *p = st_open_project();
    CHECK(st_ready() && !st_folder()[0] && !strcmp(p->name, "Unsorted"));
    CHECK(pj_kept(p) == 40 && next_id == 1000);
    for (unsigned i = 1; i <= 40; i++) {
        const pj_cap_t *c = pj_cap(p, i * 3);
        CHECK(c && !strcmp(c->name, "garage") && c->center_hz == 433920000 && c->mod == 1 && c->baud_milli == 1200000 && c->offset_hz == 900 && !(c->flags & PJ_BARE));
        CHECK(intact(caps, i * 3, i * 3));
    }
    CHECK(files_in(caps) >= before + 1 && find(ST_ROOT "/caps/holiday.jpg") && find(ST_ROOT "/caps/500.iq") && find(ST_ROOT "/protocol-1-2.txt"));
    CHECK(st_items() == 1 && st_item(0)->head.ncaps == 40);
    /* a user who never kept anything gets no project file */
    new_card();
    boot("");
    st_touch();
    settle();
    CHECK(files_in(caps) == 0);
    /* more than a project takes: the rest stays where it is */
    new_card();
    for (unsigned i = 1; i <= 126; i++) old_capture(i);
    boot("");
    CHECK(pj_kept(st_open_project()) == PJ_CAPS);
    for (unsigned i = 1; i <= 126; i++) CHECK(intact(caps, i, i));
}

static void test_cut_save(void)
{
    /* whatever byte the power goes at, one whole project is left, old or new */
    for (long k = 0;; k++) {
        new_card();
        for (unsigned i = 1; i <= 6; i++) old_capture(i);
        boot("");
        pj_t *p = st_open_project();
        snprintf(p->note, sizeof(p->note), "old");
        st_touch(); settle();
        CHECK(p->gen >= 2);
        snprintf(p->note, sizeof(p->note), "new");
        snprintf(pj_cap(p, 3)->note, PJ_CAPNOTE, "my note");
        st_touch();
        power = k;
        settle();
        const bool done = !dead;
        boot("");
        CHECK(!strcmp(p->note, done ? "new" : "old") || (!done && !strcmp(p->note, "new")));
        CHECK(!strcmp(pj_cap(p, 3)->note, !strcmp(p->note, "new") ? "my note" : ""));
        CHECK(pj_kept(p) == 6);
        if (done) break;
        CHECK(k < 2000);
    }
    /* a project file the card cannot read is not written over */
    new_card();
    old_capture(1);
    boot("");
    snprintf(st_open_project()->note, 8, "keep");
    st_touch(); settle();
    const uint32_t gen = st_open_project()->gen;
    broken = gen & 1 ? ST_ROOT "/caps/project.a" : ST_ROOT "/caps/project.b";
    boot("");
    snprintf(st_open_project()->note, 8, "other");
    st_touch(); settle();
    broken = NULL;
    boot("");
    CHECK(!strcmp(st_open_project()->note, "keep"));
}

static void test_projects(void)
{
    new_card();
    for (unsigned i = 1; i <= 4; i++) old_capture(i);
    boot("");
    pj_t *p = st_open_project();
    p->listen.center_hz = 433920000;
    CHECK(!st_new("Gate: left?")); CHECK(st_new("again") < 0); settle();
    CHECK(!strcmp(st_folder(), "Gate_ left_") && !strcmp(p->name, "Gate: left?") && !p->ncaps && p->listen.center_hz == 433920000);
    p->listen.center_hz = 868300000; st_touch();
    CHECK(!st_new("gate: LEFT?")); settle();                            /* the same name to FAT */
    CHECK(!strcmp(st_folder(), "gate_ LEFT_ 2") && st_items() == 3);
    CHECK(!strcmp(st_item(0)->folder, "gate_ LEFT_ 2"));                /* the latest on top */
    CHECK(!st_open("Gate_ left_")); settle();
    CHECK(given.center_hz == 868300000 && !strcmp(st_item(0)->folder, "Gate_ left_"));
    CHECK(!st_edit("Gate_ left_", "Front gate", "by the road")); settle();
    CHECK(!strcmp(p->name, "Front gate") && !strcmp(st_folder(), "Gate_ left_"));
    CHECK(!st_edit("gate_ LEFT_ 2", "Back gate", NULL)); settle();
    CHECK(!strcmp(st_item(st_item_of("gate_ LEFT_ 2"))->head.name, "Back gate"));
    CHECK(!st_edit("", "Other", "loose ends")); settle();
    CHECK(!strcmp(st_item(st_item_of(""))->head.name, "Unsorted") && !strcmp(st_item(st_item_of(""))->head.note, "loose ends"));
    boot("Gate_ left_");
    CHECK(!strcmp(p->name, "Front gate") && !strcmp(p->note, "by the road"));
    boot("no such");
    CHECK(!st_folder()[0] && pj_kept(p) == 4);
}

static void test_copies(void)
{
    new_card();
    for (unsigned i = 1; i <= 5; i++) old_capture(i);
    boot("");
    pj_t *p = st_open_project();
    const int g = pj_group_add(p, "best");
    pj_cap(p, 2)->group = (uint8_t)g; pj_cap(p, 2)->flags |= PJ_STAR;
    snprintf(pj_cap(p, 2)->name, PJ_CAPNAME, "real name");
    st_touch(); settle();
    /* a copy in the same project: a number of its own, the original untouched */
    added_n = 0;
    CHECK(!st_transfer((uint32_t[]){ 2, 3 }, 2, "", NULL, g, false)); settle();
    CHECK(pj_kept(p) == 7 && pj_cap(p, 1001) && pj_cap(p, 1002)->group == g && added_n == 2);
    CHECK(intact(caps, 1001, 2) && intact(caps, 2, 2) && !strcmp(pj_cap(p, 1001)->name, "real name"));
    /* to a project that does not exist yet */
    gone_n = 0;
    CHECK(!st_transfer((uint32_t[]){ 2, 4 }, 2, NULL, "Cars", 0, true)); settle();
    CHECK(!pj_cap(p, 2) && !pj_cap(p, 4) && gone_n == 2 && !strcmp(said, "2 moved"));
    CHECK(intact(ST_ROOT "/projects/Cars", 2, 2) && intact(ST_ROOT "/projects/Cars", 4, 4));
    CHECK(!find(ST_ROOT "/caps/2.iq") && !find(ST_ROOT "/caps/2.txt") && find(ST_ROOT "/caps/1.iq"));
    /* again, with a number that project has: it gets a new one, nothing is written over */
    old_capture(4);
    boot("");
    CHECK(pj_cap(p, 4));
    CHECK(!st_transfer((uint32_t[]){ 4, 5 }, 2, "Cars", NULL, 0, false)); settle();
    CHECK(intact(ST_ROOT "/projects/Cars", 4, 4) && intact(ST_ROOT "/projects/Cars", 1003, 4) && intact(ST_ROOT "/projects/Cars", 5, 5) && intact(caps, 5, 5));
    CHECK(!st_open("Cars")); settle();
    CHECK(pj_kept(p) == 4 && !strcmp(pj_cap(p, 2)->name, "real name") && (pj_cap(p, 2)->flags & PJ_STAR));
    /* SAVE AS: all of it, under a new name, and the first one still there */
    CHECK(!st_save_as("Cars", "Cars")); settle();
    CHECK(!strcmp(st_folder(), "Cars 2") && pj_kept(p) == 4 && intact(ST_ROOT "/projects/Cars 2", 1003, 4) && intact(ST_ROOT "/projects/Cars", 1003, 4));
    /* delete captures, then a project; its neighbour and the user's own file stay */
    CHECK(!st_remove((uint32_t[]){ 2, 1003 }, 2)); settle();
    CHECK(pj_kept(p) == 2 && !find(ST_ROOT "/projects/Cars 2/2.iq") && find(ST_ROOT "/projects/Cars/2.iq"));
    CHECK(!st_export((uint32_t[]){ 4, 5 }, 2)); settle();
    CHECK(find(ST_ROOT "/exports/garage-433920kHz-250k.complex16s") && find(ST_ROOT "/exports/garage-433920kHz-250k 2.complex16s"));
    no_write = true;                    /* the open one goes even when it can no longer be saved */
    st_touch();
    CHECK(!st_delete("Cars 2")); settle();
    no_write = false;
    CHECK(!st_busy());
    CHECK(!find(ST_ROOT "/projects/Cars 2") && !st_folder()[0] && st_ready() && st_item_of("Cars 2") < 0);
    put(ST_ROOT "/projects/Cars/notes.doc", "mine", 4);
    CHECK(!st_delete("Cars")); settle();
    CHECK(find(ST_ROOT "/projects/Cars/notes.doc") && files_in(ST_ROOT "/projects/Cars") == 1 && st_item_of("Cars") < 0);
    CHECK(st_delete("") < 0);
}

/* A move, a copy of a project and a delete, cut at every step: every capture
   is still whole somewhere a project lists it, and no project is half. */
static void test_cut_moves(void)
{
    for (int what = 0; what < 3; what++) for (long k = 0;; k++) {
        new_card();
        for (unsigned i = 1; i <= 3; i++) old_capture(i);
        boot("");
        CHECK(!st_transfer((uint32_t[]){ 3 }, 1, NULL, "Cars", 0, false)); settle();
        if (what) { CHECK(!st_open("Cars")); settle(); }
        power = k;
        if (what == 0) CHECK(!st_transfer((uint32_t[]){ 1, 2 }, 2, "Cars", NULL, 0, true));
        if (what == 1) CHECK(!st_save_as("Cars", "Copy"));
        if (what == 2) CHECK(!st_remove((uint32_t[]){ 3 }, 1));
        settle();
        const bool done = !dead;
        boot("");
        pj_t *p = st_open_project();
        bool here[4] = { 0 }, there[4] = { 0 };
        for (unsigned i = 1; i <= 3; i++) here[i] = pj_cap(p, i) && intact(caps, i, i);
        CHECK(!st_open("Cars")); settle();
        CHECK(!strcmp(st_folder(), "Cars"));
        for (unsigned i = 1; i <= 3; i++) there[i] = pj_cap(p, i) && intact(ST_ROOT "/projects/Cars", i, i);
        CHECK(here[3] && (what == 2 || there[3]));
        if (what == 0) CHECK((here[1] || there[1]) && (here[2] || there[2]));
        else CHECK(here[1] && here[2]);
        if (done) {
            if (what == 0) CHECK(!here[1] && !here[2] && there[1] && there[2]);
            if (what == 1) CHECK(intact(ST_ROOT "/projects/Copy", 3, 3));
            if (what == 2) CHECK(!there[3]);
            break;
        }
        CHECK(k < 3000);
    }
}

/* the SDK header points the app's heap calls at these */
#undef malloc
#undef calloc
#undef free
void *ls_lap_malloc(size_t n) { return malloc(n); }
void *ls_lap_calloc(size_t n, size_t size) { return calloc(n, size); }
void ls_lap_free(void *p) { free(p); }

int main(void)
{
    test_file();
    test_names();
    test_groups_rows();
    test_finger();
    test_migration();
    test_cut_save();
    test_projects();
    test_copies();
    test_cut_moves();
    if (failures) { fprintf(stderr, "%u failures\n", failures); return 1; }
    puts("ds_proj: file, names, rows, finger, migration, cut saves, projects, copies, cut moves");
    return 0;
}
