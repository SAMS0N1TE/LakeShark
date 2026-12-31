/* LEARN at work against a made-up 1W: once per id over restarts, several at
   once, the pages of `learn db`, and what a tap does. The program runs itself
   again for each restart of the board; the card is a folder. */
#include "ln_run.h"
#include "ls_action.h"
#include "ls_app.h"
#include "ls_freqs.h"
#include "ls_node_lines.h"
#include "ls_tune_to.h"

#include <direct.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fails, checks;
#define CHECK(x) do { checks++; if (!(x)) { fails++; printf("FAIL %d: %s\n", __LINE__, #x); } } while (0)

/* ------------------------------------------------ the board around it -- */
static int64_t now_us = 1000000;
static bool card = true, banner_up, p25_busy;
static char opened[16], ran[16], ran_mode[8], said_title[24], said_body[128], saved[64], freq_why[40];
static uint32_t ran_hz, list_hz;
static int posts, lists;
static void (*list_here)(uint32_t);
static bool deaf_board;
void *heap_caps_malloc(size_t n, uint32_t c) { (void)c; return malloc(n); }
void *heap_caps_calloc(size_t n, size_t s, uint32_t c) { (void)c; return calloc(n, s); }
void heap_caps_free(void *p) { free(p); }
int64_t esp_timer_get_time(void) { return now_us; }
bool ls_sdcard_mounted(void) { return card; }
bool ls_notify_showing(void) { return banner_up; }
void ls_notify_post_quiet(const ls_notice_t *n) { posts++; snprintf(said_title, sizeof(said_title), "%s", n->title); snprintf(said_body, sizeof(said_body), "%s", n->body); }
static bool no_app;
static const ls_tui_screen_t ls_scr_learn = { .name = "LEARN" };
int ls_tui_screen_index_of(const ls_tui_screen_t *s) { return s == &ls_scr_learn ? 7 : -1; }
const ls_app_t *ls_app_by_id(const char *id) { static const ls_app_t a = { .screen = &ls_scr_learn }; return no_app && strcmp(id, "learn") ? NULL : &a; }
bool ls_app_open_id(const char *id) { snprintf(opened, sizeof(opened), "%s", id); return true; }
void ls_wifi_sta_ip(char *out, int cap) { snprintf(out, (size_t)cap, "%s", ""); }
const char *ls_freq_mode_name(int m) { return m == LS_FM_POCSAG ? "POCSAG" : m == LS_FM_NFM ? "NFM" : m == LS_FM_OOK ? "OOK" : m == LS_FM_FSK ? "FSK" : "OTHER"; }
int ls_freqs_hears(const ls_freq_t *e, const char **who) { (void)e; *who = freq_why; return freq_why[0] ? 0 : 1; }
ls_act_status_t ls_action_call(const char *name, const ls_args_t *a, ls_val_t *out, ls_cap_t caps)
{
    (void)caps;
    snprintf(saved, sizeof(saved), "%s %s %s %s", name, a->v[0].s, a->v[1].s, a->v[2].s);
    *out = (ls_val_t){ .kind = LS_VAL_TEXT, .s = "Saved in MINE" };
    return LS_ACT_OK;
}
const char *ls_act_status_str(ls_act_status_t s) { (void)s; return ""; }
static void entry(ls_tune_to_t *t, const char *app, const char *label, uint8_t mode, bool busy)
{
    memset(t, 0, sizeof(*t));
    snprintf(t->app, sizeof(t->app), "%s", app);
    snprintf(t->label, sizeof(t->label), "%s", label);
    t->mode = mode;
    t->busy = busy;
    if (busy) snprintf(t->why, sizeof(t->why), "P25 has the radio");
}
int ls_tune_to_list(uint32_t hz, ls_rsel_radio_t heard, const char *last, ls_tune_to_t *out, int max)
{
    (void)heard; (void)last; (void)max;
    if (deaf_board || hz > 1766000000u) return 0;
    entry(&out[0], "fm", "RECEIVER", LS_FM_NFM, p25_busy);
    entry(&out[1], "fm", "PAGERS", LS_FM_POCSAG, p25_busy);
    entry(&out[2], "p25", "P25", LS_FM_P25, false);
    entry(&out[3], "subghz", "SUB-GHZ", LS_FM_OOK, false);
    return 4;
}
bool ls_tune_to_run(const ls_tune_to_t *t, uint32_t hz, ls_rsel_radio_t heard, char *msg, int n)
{
    (void)heard;
    if (t->busy) { snprintf(msg, (size_t)n, "%s", t->why); return false; }
    snprintf(ran, sizeof(ran), "%s", t->app);
    snprintf(ran_mode, sizeof(ran_mode), "%s", ls_freq_mode_name(t->mode));
    ran_hz = hz;
    return true;
}
void ls_tune_to_open(uint32_t hz, ls_rsel_radio_t heard, const char *name, void (*here)(uint32_t), void (*said)(const char *))
{
    (void)heard; (void)name; (void)said;
    lists++;
    list_hz = hz;
    list_here = here;
}

/* -------------------------------------------------------- the 1W in it -- */
#define N1W 300
static struct { uint32_t id, seq; bool own, ign; } W[N1W];
static int wn, acks, dbs, drop_page, ignores, looks;
static uint32_t wseq, wtab;                     /* tab 0: a 1W from before it told */
static const char *whrs = "";
static bool old_1w;

static void hear(const char *s)
{
    char t[LS_NODE_LINE + 2];
    const int n = snprintf(t, sizeof(t), "%s\n", s);
    for (int i = 0; i < n; i += 20) CHECK(ls_node_lines_take((const uint8_t *)t + i, (size_t)(n - i < 20 ? n - i : 20)) == (size_t)(n - i < 20 ? n - i : 20));
}
static void sig(const char *type, int i)
{
    char t[300];
    snprintf(t, sizeof(t), "{\"v\":1,\"t\":\"%s\",\"seq\":%lu,\"id\":\"%08lx\",\"hz\":%lu,\"mod\":\"2fsk\",\"name\":\"POCSAG\",\"dbm\":-71,\"n\":3,\"ms\":40,\"last\":1798685999%s,\"state\":\"%s\",\"tune\":\"pager\"}",
             type, (unsigned long)W[i].seq, (unsigned long)W[i].id, 433920000ul + (unsigned long)i * 12500, whrs, W[i].own ? "own" : W[i].ign ? "ignored" : "known");
    hear(t);
}
static void node(void)
{
    char t[LS_NODE_SAY + 2];
    const size_t n = ls_node_say_take(t, sizeof(t));
    unsigned long a, b;
    if (!n || old_1w) return;
    t[n < sizeof(t) ? n : sizeof(t) - 1] = 0;
    if (sscanf(t, "learn db %lu %lu", &a, &b) == 2) {
        unsigned long k = 0, top = a;
        dbs++;
        for (int i = 0; i < wn && k < b; i++) if (W[i].seq > a) { top = W[i].seq; if (!(drop_page && k == 3)) sig("sig", i); else hear("{\"v\":1,\"t\":\"sig\",\"id\":\"zz"); k++; }
        if (drop_page) drop_page--;
        snprintf(t, sizeof(t), "{\"v\":1,\"t\":\"end\",\"seq\":%lu,\"more\":%d", top < wseq && k == b ? top : wseq > a || !wtab ? (unsigned long)wseq : a, k == b && top < wseq);
        if (wtab) sprintf(t + strlen(t), ",\"tab\":\"%08lx\"", (unsigned long)wtab);
        strcat(t, "}");
        hear(t);
    } else if (sscanf(t, "learn ack %lx", &a) == 1) acks++;
    else if (sscanf(t, "learn ignore %lx", &a) == 1) {        /* by turns, and a change of its row */
        ignores++;
        for (int i = 0; i < wn; i++) if (W[i].id == a) { W[i].ign = !W[i].ign; W[i].seq = ++wseq; }
    }
    else if (sscanf(t, "learn look %lx", &a) == 1) looks++;
    else CHECK(!"a command nobody knows");
}

static ls_notice_t note;
static int run(int frames)                      /* banners that came up; 20 frames a second */
{
    int n = 0;
    while (frames--) {
        ls_notice_t t;
        node();
        if (ls_learn_poll(&t)) { note = t; n++; }
        now_us += 50000;
    }
    return n;
}
static void link_up(void) { ls_node_lines_reset(); ls_node_lines_take((const uint8_t *)"HI node=tbeam1w2\n", 17); }
static void add(uint32_t id, bool own) { W[wn].id = id; W[wn].own = own; W[wn].ign = false; W[wn].seq = ++wseq; wn++; }

/* ---------------------------------------------------------- the starts -- */
static void first(void)
{
    add(0x9f31c0aa, false);
    add(0x9f31c0ab, true);
    link_up();
    CHECK(run(40) == 0 && ln_store()->n == 2);           /* a table is no news, only a find is */
    sig("find", 0);
    CHECK(run(100) == 1 && !strcmp(note.title, "NEW SIGNAL") && !strcmp(note.body, "433.920 MHz  POCSAG  -71 dBm"));
    CHECK(!strcmp(note.actions[0], "TUNE") && !strcmp(note.actions[1], "OPEN IN") && note.screen == 7 && acks == 1);
    sig("find", 0);                                     /* the 1W did not hear the answer */
    CHECK(run(100) == 0 && acks == 2);
    sig("find", 1);                                     /* the board's own */
    CHECK(run(100) == 0 && acks == 3);

    /* `learn test find`: any number of times, no row, no answer to the 1W */
    {
        const ls_notice_t real = note;
        const int rows = ln_store()->n;
        for (int i = 0; i < 2; i++) {
            hear("{\"v\":1,\"t\":\"find\",\"seq\":0,\"id\":\"00007e57\",\"hz\":433920000,\"mod\":\"ook\",\"name\":\"TEST\",\"dbm\":-60,\"heard\":2,\"state\":\"learning\",\"tune\":\"ook\",\"test\":1}");
            CHECK(run(100) == 1 && !strcmp(note.title, "TEST SIGNAL") && !strcmp(note.body, "433.920 MHz  TEST  -60 dBm") && acks == 3 && ln_store()->n == rows);
            ran[0] = 0;
            note.activate(note.item, -1);
            CHECK(!strcmp(ran, "subghz") && !strcmp(ran_mode, "OOK") && ran_hz == 433920000);
        }
        CHECK(run(200) == 0);
        note = real;
    }

    /* the tap */
    note.activate(note.item, -1);
    CHECK(!strcmp(ran, "fm") && !strcmp(ran_mode, "POCSAG") && ran_hz == 433920000 && !lists);
    note.activate(note.item, 1);
    CHECK(lists == 1 && list_hz == 433920000);
    list_here(433920000);
    CHECK(!strcmp(opened, "learn") && ln_wanted() == 0x9f31c0aa && !ln_wanted());
    p25_busy = true;
    ran[0] = 0;
    note.activate(note.item, 0);
    CHECK(!ran[0] && lists == 2 && posts == 1 && !strcmp(said_title, "NOT TUNED") && !strcmp(said_body, "P25 has the radio"));
    p25_busy = false;
    deaf_board = true;
    snprintf(freq_why, sizeof(freq_why), "no RTL-SDR on USB");
    char t[96];
    for (int action = 0; action < 2; action++) {        /* nothing to choose from: its page says why */
        opened[0] = 0;
        note.activate(note.item, action);
        CHECK(lists == 2 && posts == 1 && !strcmp(opened, "learn") && ln_wanted() == 0x9f31c0aa);
        CHECK(ln_said(t, sizeof(t)) && !strcmp(t, "433.920 MHz: no RTL-SDR on USB") && !ln_said(t, sizeof(t)));
    }
    no_app = true;
    ln_page(true);
    opened[0] = 0;
    ln_tune(0x9f31c0aa);                                /* the page is open already */
    CHECK(!opened[0] && ln_said(t, sizeof(t)) && !strcmp(t, "433.920 MHz: the PAGERS app is not here"));
    CHECK(ln_wanted() == 0x9f31c0aa);
    no_app = false;
    ln_page(false);
    deaf_board = false;
    note.activate(0x12345678, 0);                       /* its row is gone by now */
    CHECK(lists == 2);

    /* many at once */
    for (uint32_t i = 0; i < 9; i++) { add(0x100 + i, false); sig("find", wn - 1); }
    banner_up = true;
    CHECK(run(60) == 0);                                /* another banner is up */
    banner_up = false;
    CHECK(run(60) == 1 && !strcmp(note.body, "9 new signals") && !note.item);
    opened[0] = 0;
    ln_set_sort(LN_BY_STRONG);
    note.activate(note.item, -1);
    CHECK(!strcmp(opened, "learn") && ln_sort() == LN_BY_NEW);
    for (uint32_t i = 0; i < 5; i++) add(0x180 + i, false);
    hear("{\"v\":1,\"t\":\"finds\",\"n\":5}");
    CHECK(run(100) == 1 && !strcmp(note.body, "5 new signals"));

    /* save, ignore, look again */
    CHECK(ln_save(0x100, t, sizeof(t)) && !strcmp(t, "Saved in MINE") && !strcmp(saved, "freq.save 433.945000 POCSAG POCSAG"));
    CHECK(ln_ignore(0x101, t, sizeof(t)) && ln_find(ln_store(), 0x101)->state == LN_IGNORED);
    run(20);
    CHECK(ignores == 1 && ln_find(ln_store(), 0x101)->state == LN_IGNORED);
    CHECK(ln_ignore(0x101, t, sizeof(t)) && ln_find(ln_store(), 0x101)->state == LN_LEARNING);
    run(20);
    CHECK(ignores == 2 && ln_look(0x101, t, sizeof(t)));
    run(5);
    CHECK(looks == 1);
    ls_node_lines_reset();                              /* the link goes */
    run(5);
    CHECK(!ln_look(0x101, t, sizeof(t)) && ln_ignore(0x102, t, sizeof(t)));
    CHECK(ln_ignore(0x103, t, sizeof(t)) && ln_ignore(0x103, t, sizeof(t)));    /* on and off: nothing to tell */
    CHECK(!strcmp(ln_host(), "") && !ln_set_host("8.8.8.8") && !ln_set_host("192.168.1.300") && ln_set_host("192.168.1.20"));
    CHECK(!ln_set_key("0123456789abcdef") && !ln_set_key("0123456789abcdef0123456789abcdeg") && !strcmp(ln_key_set(), "NONE"));
    CHECK(ln_set_key("01234567 89ABCDEF 01234567 89abcdef"));
    CHECK(!strcmp(ln_key_set(), "SET"));
    run(1400);                                          /* past the minute between saves */
    CHECK(ls_learn_release());
}

static void second(void)
{
    CHECK(ln_sort() == LN_BY_NEW && !strcmp(ln_host(), "192.168.1.20") && !strcmp(ln_key_set(), "SET"));
    for (int i = 0; i < 11; i++) add(i < 1 ? 0x9f31c0aa : i < 2 ? 0x9f31c0ab : 0x100u + (uint32_t)i - 2, i == 1);
    wseq = 30;                                          /* the same table */
    link_up();
    for (int i = 0; i < 11; i++) sig("find", i);        /* all of it again, before the card was read */
    CHECK(run(200) == 0 && ln_store()->n == 16 && acks == 11);
    CHECK(ignores == 1 && ln_find(ln_store(), 0x102)->state == LN_IGNORED && ln_find(ln_store(), 0x100)->flags & LN_F_SAVED);
    add(0x200, false);
    sig("find", wn - 1);
    CHECK(run(100) == 1 && note.item == 0x200);
    run(80);                                            /* told things are on the card within seconds */
}

static void third(void)                                 /* the power went 4 s after the banner */
{
    wseq = 50;
    for (int i = 0; i < 11; i++) add(0x300u + (uint32_t)i, false);
    W[0].id = 0x200;
    link_up();
    sig("find", 0);
    CHECK(run(100) == 0 && acks == 1);
    /* 270 rows: pages of sixteen, one of them hurt on the way */
    while (wn < 270) add(0x1000u + (uint32_t)wn, false);
    dbs = 0;
    drop_page = 1;
    ln_page(true);
    run(400);
    ln_state_view_t v;
    ln_view(&v);
    CHECK(v.via == LN_VIA_BT && !v.trouble && !v.busy && v.synced_us && ln_store()->n == 270 + 16 && ln_store()->seq == wseq);
    CHECK(dbs >= 18 && dbs <= 20);
    /* the 1W starts its table again */
    wn = 3; wseq = 3;
    for (int i = 0; i < 3; i++) W[i] = (typeof(W[0])){ .id = 0x5000u + (uint32_t)i, .seq = 1u + (uint32_t)i };
    ln_sync();
    run(40);
    CHECK(ln_find(ln_store(), 0x5002) && ln_store()->seq == 3 && ln_store()->n == 270 + 16 + 3);
    add(0x1050, false);                                 /* and finds an old one again */
    acks = 0;
    sig("find", 3);
    CHECK(run(100) == 0 && acks == 1);
    /* a 1W that does not know the command */
    old_1w = true;
    ln_sync();
    run(500);
    ln_view(&v);
    CHECK(v.trouble && strstr(v.trouble, "no LEARN"));
    CHECK(!ls_learn_release());                         /* the page is open */
    ln_page(false);
    run(1400);
    CHECK(ls_learn_release());
}

/* The 1W's card was changed: a new table, and all of it is a find again. The
   board starts too, so what it knows is what its own card has. */
static void newtab1(void)
{
    char t[96];
    wtab = 0x5f3a01bc;
    whrs = ",\"hrs\":\"000000000000090000000000\"";
    for (uint32_t i = 0; i < 40; i++) add(0x7000 + i, false);
    link_up();
    CHECK(run(200) == 0 && ln_store()->n == 40 && ln_store()->tab == wtab && ln_store()->seq == 40);
    CHECK(ln_find(ln_store(), 0x7000)->hour[13] == 9 && !ln_find(ln_store(), 0x7000)->hour[12]);
    CHECK(ln_ignore(0x7005, t, sizeof(t)));
    run(1400);
    CHECK(ignores == 1 && ls_learn_release());
}
static void newtab2(void)
{
    wtab = 0x11112222;
    whrs = "";
    wseq = 60;                                          /* its count has passed ours already */
    for (uint32_t i = 0; i < 12; i++) add(0x7000 + i, false);
    add(0x7777, false);
    link_up();
    for (int i = 0; i < 6; i++) sig("find", i);         /* before it said which table this is */
    hear("{\"v\":1,\"t\":\"finds\",\"n\":6}");
    CHECK(run(300) == 1 && note.item == 0 && !strcmp(note.body, "1 new signal"));    /* only 7777 is */
    CHECK(acks == 6 && ln_store()->n == 41 && ln_store()->tab == wtab && ln_store()->seq == wseq);
    CHECK(ignores == 1 && ln_find(ln_store(), 0x7005)->state == LN_IGNORED);         /* and told to the new table once */
    CHECK(ln_find(ln_store(), 0x7000)->hour[13] >= 5 && ln_find(ln_store(), 0x7000)->n == 6);  /* a line without hours leaves them */
    /* once more, now while linked, with a low count and a signal that is really new */
    wtab = 0x33334444;
    wn = 0; wseq = 0;
    add(0x7001, false);
    add(0x8888, false);
    sig("find", 0);
    sig("find", 1);
    ln_sync();
    CHECK(run(300) == 1 && note.item == 0x8888 && ln_store()->n == 42 && ln_store()->seq == 2);
    /* a 1W that went back to an older program: no table number, all as before */
    wtab = 0;
    add(0x9999, false);
    sig("find", 2);
    ln_sync();
    CHECK(run(200) == 1 && note.item == 0x9999 && ln_store()->n == 43 && ln_store()->seq == 3);
}

static void nocard(void)
{
    card = false;
    add(0x9001, false);
    link_up();
    sig("find", 0);
    CHECK(run(100) == 1 && !ls_learn_release());        /* its row is nowhere else */
}
static void nocard2(void)
{
    card = false;
    add(0x9001, false);
    link_up();
    sig("find", 0);
    CHECK(run(100) == 0 && acks == 1);
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        static const char *const P[] = { "first", "second", "third", "nocard", "nocard2", "newtab1", "newtab2" };
        char cmd[600];
        int bad = 0;
        _mkdir(LN_DIR);
        remove(LN_DIR "/signals.jsonl"); remove(LN_DIR "/signals.new"); remove(LN_DIR "/keep.bin");
        for (int i = 0; i < 7; i++) {
            if (i == 5) { remove(LN_DIR "/signals.jsonl"); remove(LN_DIR "/keep.bin"); }
            snprintf(cmd, sizeof(cmd), "\"\"%s\" %s\"", argv[0], P[i]);
            bad |= system(cmd);
        }
        return bad != 0;
    }
    if (!strcmp(argv[1], "first")) first();
    if (!strcmp(argv[1], "second")) second();
    if (!strcmp(argv[1], "third")) third();
    if (!strcmp(argv[1], "nocard")) nocard();
    if (!strcmp(argv[1], "newtab1")) newtab1();
    if (!strcmp(argv[1], "newtab2")) newtab2();
    if (!strcmp(argv[1], "nocard2")) nocard2();
    printf("%s: %d checks, %d failed\n", argv[1], checks, fails);
    return fails != 0;
}
