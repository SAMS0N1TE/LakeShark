/* HOME's layout tree: the shipped text reads, writes back the same, and the
   edits the on-screen editor makes keep the tree whole. */
#include "ls_home_layout.h"
#include "ls_icons.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static ls_hl_t L, M;
static char text[LS_HL_TEXT], text2[LS_HL_TEXT];
static int failures;

#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); failures++; } } while (0)

static int group(const ls_hl_t *l, const char *name)
{
    int16_t g[LS_HL_GROUPS];
    const int n = ls_hl_children(l, -1, g, LS_HL_GROUPS);
    for (int i = 0; i < n; i++) if (!strcmp(l->node[g[i]].name, name)) return g[i];
    return -1;
}

static int child(const ls_hl_t *l, int parent, const char *name)
{
    int16_t k[LS_HL_NODES];
    const int n = ls_hl_children(l, parent, k, LS_HL_NODES);
    for (int i = 0; i < n; i++)
        if (!strcmp(l->node[k[i]].name, name) || !strcmp(l->node[k[i]].ref, name)) return k[i];
    return -1;
}

static void the_default_has_the_eight_groups_in_order(void)
{
    ls_hl_default(&L);
    static const char *const G[] = {"RADIO", "SIGNALS", "SURVEY", "NETWORKS", "FIELD", "COMMS", "SYSTEM", "USER"};
    int16_t g[LS_HL_GROUPS];
    const int n = ls_hl_children(&L, -1, g, LS_HL_GROUPS);
    CHECK(n == 8);
    for (int i = 0; i < 8 && i < n; i++) {
        CHECK(!strcmp(L.node[g[i]].name, G[i]));
        CHECK(L.node[g[i]].icon >= LS_ICON_CAT_RADIO);   /* each group its own picture */
        CHECK(L.node[g[i]].sub[0]);
    }
}

static void the_owner_tree_is_where_it_was_drawn(void)
{
    ls_hl_default(&L);
    const int radio = group(&L, "RADIO"), signals = group(&L, "SIGNALS");
    CHECK(child(&L, radio, "p25") >= 0 && child(&L, radio, "fm") >= 0 && child(&L, radio, "adsb") >= 0);
    CHECK(child(&L, radio, "digi") >= 0 && child(&L, radio, "meters") >= 0 && child(&L, radio, "freqs") >= 0);
    CHECK(child(&L, signals, "falls") >= 0 && child(&L, signals, "tmach") >= 0);
    CHECK(child(&L, signals, "dissect") >= 0 && child(&L, signals, "labs") >= 0);
    /* LS-1244: SUB-GHZ is one app, not a folder of its pages. */
    const int sg = ls_hl_find_app(&L, "subghz");
    CHECK(sg >= 0 && L.node[sg].parent == signals);
    CHECK(child(&L, signals, "SUB-GHZ") < 0);          /* no folder of that name */
    CHECK(child(&L, group(&L, "SURVEY"), "cell") >= 0);
    CHECK(child(&L, group(&L, "SURVEY"), "bughunt") >= 0);
    CHECK(child(&L, group(&L, "NETWORKS"), "wardrive") >= 0);
    CHECK(child(&L, group(&L, "FIELD"), "tiles") >= 0);
    CHECK(child(&L, group(&L, "COMMS"), "party") >= 0);
    CHECK(child(&L, child(&L, group(&L, "SYSTEM"), "ADVANCED"), "terminal") >= 0);
    /* 3.4.0: flat. The only folders are games, the SDK samples and the
       health tools; store apps land in USER itself. */
    const int user = group(&L, "USER");
    CHECK(child(&L, child(&L, user, "GAMES"), "carrier") >= 0);
    CHECK(child(&L, user, "DEV & TEST") >= 0 && child(&L, user, "CUSTOM APPS") < 0);
    int folders = 0;
    for (int i = 0; i < L.n; i++) if (L.node[i].kind == LS_HL_FOLDER) folders++;
    CHECK(folders == 3);
    /* Every app named once. */
    for (int i = 0; i < L.n; i++)
        if (L.node[i].kind == LS_HL_APP) CHECK(ls_hl_find_app(&L, L.node[i].ref) == i);
}

/* LAKE TV is something you watch come in off the air: SIGNALS, not
   NETWORKS where RTL_TCP sits, and with a picture of its own. */
static void lake_tv_sits_in_signals(void)
{
    ls_hl_default(&L);
    const int signals = group(&L, "SIGNALS");
    CHECK(child(&L, signals, "tv") >= 0);
    const int tv = ls_hl_find_app(&L, "tv");
    CHECK(tv >= 0 && L.node[tv].parent == signals);
    CHECK(child(&L, group(&L, "NETWORKS"), "tv") < 0);
    CHECK(ls_hl_icon_by_name("tv") == LS_ICON_TV);
    CHECK(ls_hl_icon_by_name("tv") != LS_ICON_RTLTCP);
    CHECK(!strcmp(ls_hl_icon_name(LS_ICON_TV), "tv"));
}

/* LS-1244: what an app does is behind its own tile. The shipped tree points
   at no app's pages; a link stays something an owner can write. */
static void links_carry_their_place(void)
{
    ls_hl_default(&L);
    for (int i = 0; i < L.n; i++) CHECK(L.node[i].kind != LS_HL_LINK);
    char err[64];
    CHECK(ls_hl_parse(&M, "= G\n > FREQ ANALYZER|subghz:1|@sweep|#magenta\n", err, sizeof(err)));
    const int fa = child(&M, group(&M, "G"), "FREQ ANALYZER");
    CHECK(fa >= 0 && M.node[fa].kind == LS_HL_LINK && !strcmp(M.node[fa].ref, "subghz:1"));
}

static void drops_point_at_their_folders(void)
{
    ls_hl_default(&L);
    CHECK(!strcmp(L.node[ls_hl_drop(&L, LS_HL_DROP_USER)].name, "USER"));
    CHECK(!strcmp(L.node[ls_hl_drop(&L, LS_HL_DROP_DEV)].name, "DEV & TEST"));
    CHECK(!strcmp(L.node[ls_hl_drop(&L, LS_HL_DROP_BUILTIN)].name, "ADVANCED"));
}

static void text_round_trips(void)
{
    ls_hl_default(&L);
    const size_t n = ls_hl_write(&L, text, sizeof(text));
    CHECK(n > 0 && n < sizeof(text));
    char err[64];
    CHECK(ls_hl_parse(&M, text, err, sizeof(err)));
    const size_t n2 = ls_hl_write(&M, text2, sizeof(text2));
    CHECK(n == n2 && !strcmp(text, text2));
}

static void moving_an_app_to_another_folder(void)
{
    ls_hl_default(&L);
    const int fm = ls_hl_find_app(&L, "fm");
    const int comms = group(&L, "COMMS");
    CHECK(ls_hl_move(&L, fm, comms));
    CHECK(L.node[fm].parent == comms);
    int16_t k[LS_HL_NODES];
    const int n = ls_hl_children(&L, comms, k, LS_HL_NODES);
    CHECK(n > 0 && k[n - 1] == fm);              /* it lands last */
    /* and the move survives the text */
    char err[64];
    ls_hl_write(&L, text, sizeof(text));
    CHECK(ls_hl_parse(&M, text, err, sizeof(err)));
    CHECK(M.node[ls_hl_find_app(&M, "fm")].parent == group(&M, "COMMS"));
}

static void a_group_does_not_move_into_a_folder(void)
{
    ls_hl_default(&L);
    CHECK(!ls_hl_move(&L, group(&L, "RADIO"), child(&L, group(&L, "USER"), "GAMES")));
}

static void a_folder_does_not_move_into_itself(void)
{
    ls_hl_default(&L);
    const int dev = child(&L, group(&L, "USER"), "DEV & TEST");
    const int inner = ls_hl_add_folder(&L, dev, "INNER");
    CHECK(inner >= 0);
    CHECK(!ls_hl_move(&L, dev, inner));
    CHECK(!ls_hl_move(&L, dev, dev));
}

static void depth_is_capped(void)
{
    ls_hl_default(&L);
    const int dev = child(&L, group(&L, "USER"), "DEV & TEST");
    CHECK(ls_hl_depth(&L, dev) == 1);
    const int deep = ls_hl_add_folder(&L, dev, "DEEP");
    CHECK(deep >= 0 && ls_hl_depth(&L, deep) == 2);
    const int deeper = ls_hl_add_folder(&L, deep, "DEEPER");
    CHECK(deeper >= 0 && ls_hl_depth(&L, deeper) == 3);
    CHECK(ls_hl_add_folder(&L, deeper, "DEEPEST") < 0);
    /* DEV & TEST now holds three levels of folders: it cannot go one down. */
    CHECK(!ls_hl_move(&L, dev, child(&L, group(&L, "USER"), "GAMES")));
}

/* An app EDIT puts in the deepest folder is one level under it; the saved
   text must read back, or the next start loses the whole layout. */
static void an_app_in_the_deepest_folder_reads_back(void)
{
    static char text[LS_HL_TEXT];
    ls_hl_default(&L);
    const int dev = child(&L, group(&L, "USER"), "DEV & TEST");
    const int deep = ls_hl_add_folder(&L, ls_hl_add_folder(&L, dev, "MID"), "DEEP");
    CHECK(deep >= 0);
    CHECK(ls_hl_move(&L, ls_hl_find_app(&L, "fm"), deep));
    CHECK(ls_hl_add_app(&L, deep, "cardlab") >= 0);
    CHECK(ls_hl_depth(&L, ls_hl_find_app(&L, "fm")) == 4);
    CHECK(ls_hl_write(&L, text, sizeof(text)) > 0);
    char err[48];
    CHECK(ls_hl_parse(&M, text, err, sizeof(err)));
    const int d2 = child(&M, child(&M, child(&M, group(&M, "USER"), "DEV & TEST"), "MID"), "DEEP");
    CHECK(child(&M, d2, "fm") >= 0 && child(&M, d2, "cardlab") >= 0);
    /* A folder that deep still does not read: folders stop at three. */
    CHECK(!ls_hl_parse(&M, "= G\n + A\n  + B\n   + C\n    + D\n     x\n", err, sizeof(err)));
}

static void a_byte_order_mark_is_skipped(void)
{
    char err[48];
    CHECK(ls_hl_parse(&M, "\xEF\xBB\xBF# LakeShark HOME 1\n= ONE\n fm\n", err, sizeof(err)));
    CHECK(child(&M, group(&M, "ONE"), "fm") >= 0);
}

static void shifting_swaps_neighbours(void)
{
    ls_hl_default(&L);
    const int rx = group(&L, "RADIO");
    int16_t k[LS_HL_NODES];
    ls_hl_children(&L, rx, k, LS_HL_NODES);
    CHECK(!strcmp(L.node[k[0]].ref, "fm") && !strcmp(L.node[k[1]].ref, "radio"));
    CHECK(ls_hl_shift(&L, k[1], -1));
    int16_t k2[LS_HL_NODES];
    ls_hl_children(&L, rx, k2, LS_HL_NODES);
    CHECK(!strcmp(L.node[k2[0]].ref, "radio") && !strcmp(L.node[k2[1]].ref, "fm"));
    CHECK(!ls_hl_shift(&L, k2[0], -1));          /* already first */
}

static void removing_a_folder_keeps_its_apps(void)
{
    ls_hl_default(&L);
    const int user = group(&L, "USER");
    const int games = child(&L, user, "GAMES");
    const int carrier = ls_hl_find_app(&L, "carrier");
    CHECK(ls_hl_remove(&L, games));
    CHECK(L.node[carrier].parent == user);
    CHECK(child(&L, user, "GAMES") < 0);
    /* the games stand where GAMES stood: after reminder, before DEV & TEST */
    int16_t k[LS_HL_NODES];
    const int n = ls_hl_children(&L, user, k, LS_HL_NODES);
    int at = -1, rem = -1, dev = -1;
    for (int i = 0; i < n; i++) {
        if (k[i] == carrier) at = i;
        if (!strcmp(L.node[k[i]].ref, "reminder")) rem = i;
        if (!strcmp(L.node[k[i]].name, "DEV & TEST")) dev = i;
    }
    CHECK(rem >= 0 && rem < at && at < dev);
}

static void a_group_with_apps_stays(void)
{
    ls_hl_default(&L);
    CHECK(!ls_hl_remove(&L, group(&L, "COMMS")));
    const int g = ls_hl_add_group(&L, "SPARE");
    CHECK(g >= 0 && ls_hl_remove(&L, g));
    CHECK(group(&L, "SPARE") < 0);
}

static void nine_groups_at_most(void)
{
    ls_hl_default(&L);
    CHECK(ls_hl_add_group(&L, "NINE") >= 0);
    CHECK(ls_hl_add_group(&L, "TEN") < 0);
}

static void renaming_is_cleaned(void)
{
    ls_hl_default(&L);
    const int rx = child(&L, group(&L, "USER"), "GAMES");
    CHECK(ls_hl_rename(&L, rx, "  my|stuff  "));
    CHECK(!strcmp(L.node[rx].name, "MY STUFF"));
    CHECK(!ls_hl_rename(&L, rx, "   "));
    CHECK(!ls_hl_rename(&L, ls_hl_find_app(&L, "fm"), "X"));   /* an app keeps its own name */
}

static void bad_text_changes_nothing(void)
{
    ls_hl_default(&L);
    const uint32_t before = L.n;
    char err[64];
    CHECK(!ls_hl_parse(&L, "  p25\n", err, sizeof(err)));
    CHECK(strstr(err, "line 1"));
    CHECK(!ls_hl_parse(&L, "= A\n   + TOO DEEP\n", err, sizeof(err)));
    CHECK(!ls_hl_parse(&L, "= A\n > L|nocolon\n", err, sizeof(err)));
    CHECK(!ls_hl_parse(&L, "# nothing\n", err, sizeof(err)));
    CHECK(!ls_hl_parse(&L, "= A\n bad id!\n", err, sizeof(err)));
    CHECK(L.n == (int16_t)before && group(&L, "RADIO") >= 0);
}

static void a_hand_written_layout_reads(void)
{
    char err[64];
    CHECK(ls_hl_parse(&L, "# mine\r\n= Scan|everything|@sweep|#red|!user\r\n p25\r\n + more\r\n  fm\r\n", err, sizeof(err)));
    const int g = group(&L, "SCAN");
    CHECK(g >= 0 && L.node[g].icon == LS_ICON_SWEEP && L.node[g].hue == 1 && L.node[g].drop == LS_HL_DROP_USER);
    CHECK(child(&L, child(&L, g, "MORE"), "fm") >= 0);
    CHECK(ls_hl_drop(&L, LS_HL_DROP_DEV) == g);    /* no dev mark: falls back to the user one */
}

static void freed_slots_are_reused(void)
{
    ls_hl_default(&L);
    const int n0 = L.n;
    const int f = ls_hl_add_folder(&L, group(&L, "FIELD"), "A");
    CHECK(ls_hl_remove(&L, f));
    const int f2 = ls_hl_add_folder(&L, group(&L, "FIELD"), "B");
    CHECK(f2 == f && L.n == n0 + 1);
}

static void a_text_too_small_says_so(void)
{
    ls_hl_default(&L);
    char small[64];
    CHECK(ls_hl_write(&L, small, sizeof(small)) == 0);
}

int main(void)
{
    the_default_has_the_eight_groups_in_order();
    the_owner_tree_is_where_it_was_drawn();
    lake_tv_sits_in_signals();
    links_carry_their_place();
    drops_point_at_their_folders();
    text_round_trips();
    moving_an_app_to_another_folder();
    a_group_does_not_move_into_a_folder();
    a_folder_does_not_move_into_itself();
    depth_is_capped();
    an_app_in_the_deepest_folder_reads_back();
    a_byte_order_mark_is_skipped();
    shifting_swaps_neighbours();
    removing_a_folder_keeps_its_apps();
    a_group_with_apps_stays();
    nine_groups_at_most();
    renaming_is_cleaned();
    bad_text_changes_nothing();
    a_hand_written_layout_reads();
    freed_slots_are_reused();
    a_text_too_small_says_so();
    printf("%s: %d failure(s)\n", failures ? "FAIL" : "PASS", failures);
    return failures ? 1 : 0;
}
