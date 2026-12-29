#include "ls_bridge.h"
#include "ls_bridge_run.h"
#include "../ls_app.h"
#include "../ls_notify.h"
#include "../ls_options.h"
#include "ls_mesh.h"
#include <stdio.h>
#include <string.h>

static uint8_t s_mt, s_mc;

static void say(const char *m)
{
    ls_notice_t note = { .title = "BRIDGE", .hue = TUI_MAGENTA, .screen = -1, .accent = TUI_MAGENTA,
                         .quiet = true, .notify_visible = true };
    snprintf(note.body, sizeof(note.body), "%s", m);
    ls_notify_post_quiet(&note);
}

static void o_arm(const ls_opt_t *o)
{
    (void)o;
    ls_bridge_status_t b;
    ls_bridge_status(&b);
    if (b.armed) { ls_bridge_arm(false); say("BRIDGE off"); return; }
    const char *why = ls_bridge_arm(true);
    say(why ? why : "BRIDGE armed until restart");
}

static void o_page(const ls_opt_t *o) { (void)o; ls_app_open_id("bridge"); }
static void o_page_show(const ls_opt_t *o, char *out, size_t n)
{
    (void)o;
    ls_bridge_status_t b;
    ls_bridge_status(&b);
    snprintf(out, n, "%lu ACROSS", (unsigned long)(b.relayed[0] + b.relayed[1]));
}

static void o_arm_show(const ls_opt_t *o, char *out, size_t n)
{
    (void)o;
    ls_bridge_status_t b;
    ls_bridge_status(&b);
    snprintf(out, n, "%s", b.armed ? "ARMED" : "OFF");
}

static double o_num(const ls_opt_t *o) { return o->arg ? s_mc : s_mt; }

static void o_set_num(const ls_opt_t *o, double v)
{
    if (o->arg) s_mc = (uint8_t)v;
    else s_mt = (uint8_t)v;
}

static bool paired(const ls_bridge_status_t *b)
{
    for (int i = 0; i < b->npair; i++)
        if (b->mt_chan[i] == s_mt && b->mc_chan[i] == s_mc) return true;
    return false;
}

static void o_pair(const ls_opt_t *o)
{
    (void)o;
    ls_bridge_status_t b;
    ls_bridge_status(&b);
    const bool was = paired(&b);
    if (!ls_bridge_pair(s_mt, s_mc, !was)) say("each channel crosses once: unpair its other pair first");
    else say(was ? "unpaired" : "paired: now arm BRIDGE");
}

static void o_pair_show(const ls_opt_t *o, char *out, size_t n)
{
    (void)o;
    ls_bridge_status_t b;
    ls_bridge_status(&b);
    snprintf(out, n, "%s", paired(&b) ? "PAIRED" : "not paired");
}

static void o_count_show(const ls_opt_t *o, char *out, size_t n)
{
    ls_bridge_status_t b;
    ls_bridge_status(&b);
    const int kind = o->arg / 2;
    const uint32_t *v = kind == 0 ? b.relayed : kind == 1 ? b.dropped : b.limited;
    snprintf(out, n, "%lu", (unsigned long)v[o->arg % 2]);
}

static void o_count(const ls_opt_t *o)
{
    ls_bridge_status_t b;
    ls_bridge_status(&b);
    const int kind = o->arg / 2;
    say(b.why ? b.why
        : kind == 0 ? "lines sent on to the other mesh"
        : kind == 1 ? "already relayed, or carrying a bridge tag"
                    : "held back by the rate or the region duty cycle");
}

#define COUNT(l, i) { .label = (l), .kind = LS_OPT_ACTION, .arg = (i), .act = o_count, .show = o_count_show }
static const ls_opt_t OPT[] = {
    { .label = "BRIDGE", .kind = LS_OPT_ACTION, .act = o_arm, .show = o_arm_show },
    { .label = "LINES AND AIR TIME", .kind = LS_OPT_ACTION, .act = o_page, .show = o_page_show },
    { .label = "MESHTASTIC CHANNEL", .kind = LS_OPT_LEVEL, .arg = 0, .num = o_num, .set_num = o_set_num,
      .lo = 0, .hi = 7, .step = 1 },
    { .label = "MESHCORE CHANNEL", .kind = LS_OPT_LEVEL, .arg = 1, .num = o_num, .set_num = o_set_num,
      .lo = 0, .hi = LS_MESH_MAX_CHANNELS - 1, .step = 1 },
    { .label = "PAIR", .kind = LS_OPT_ACTION, .act = o_pair, .show = o_pair_show },
    COUNT("REL MC>MT", 0), COUNT("REL MT>MC", 1),
    COUNT("DROP MC>MT", 2), COUNT("DROP MT>MC", 3),
    COUNT("LIM MC>MT", 4), COUNT("LIM MT>MC", 5),
};
#undef COUNT
static const ls_opt_ctx_t CTX = { .name = "BRIDGE", .job = -1, .radio = LS_RSEL_NONE, LS_OPT_ROWS(OPT) };

const void *ls_bridge_options(void) { return &CTX; }
