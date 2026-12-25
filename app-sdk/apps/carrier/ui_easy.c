/* ARCADE on the glass: one key that always means "take me to the next thing", a tap
 * on anything you see that means "take me there", and the lights that show the way.
 * The flying itself is ui_autopilot() in ui_nav.c; what comes next is game_next_goal(). */
#include "internal.h"
#include "art.h"
#include "ui.h"

static char line[80];

bool ui_easy(void) { return ui.arcade; }

void ui_easy_set(bool on) {
    ui.arcade = on;
    game_set_arcade(on);
    ui_apply_aim();
    game_hold_fire(false);
    if (ui.autopilot) ui_cancel_flight();
    ui_save_settings();
}

void ui_easy_answer(bool arcade) {
    ui.ask_fly = false;
    ui_easy_set(arcade);
    lap_sound(LAP_SOUND_ROGER);
}

void ui_easy_more(void) {       /* all the pages and instruments out, or away */
    ui.more = !ui.more;
    if (!ui.more) ui.mode = UI_MODE_FLIGHT;
    lap_sound(LAP_SOUND_KEY);
}

/* An answer to a key, over the view for a moment and in no log. */
void ui_say(const char *words) {
    snprintf(ui.why, sizeof ui.why, "%s", words);
    ui.why_ms = lap_millis();
    ui.why_n++;
}
/* A key that can do nothing at this moment answers in a few words. */
bool ui_why(const char *words) {
    ui_say(words);
    lap_sound(LAP_SOUND_ERROR);
    return false;
}
const char *ui_why_now(void) { return ui.why[0] && lap_millis() - ui.why_ms < 2500 ? ui.why : NULL; }

static void fly_to(int kind, int index) {
    ui.nav_kind = kind;
    ui.nav_index = index;
    ui.throttle_touched = false;
    ui.autopilot = true;
    game_goal g;
    ui.fleeing = kind != UI_NAV_CONTACT && game_next_goal(&g) && g.kind == GOAL_FIGHT;
    game_hold_fire(kind == UI_NAV_JUMP);
}

/* The way to a goal. */
static void go(const game_goal *g) {
    const game_view *v = game_state();
    switch (g->kind) {
    case GOAL_LIGHTS: fly_to(UI_NAV_LIGHTS, 0); break;
    case GOAL_FIGHT: game_pick(g->index); fly_to(UI_NAV_CONTACT, g->index); break;
    case GOAL_CARGO: fly_to(UI_NAV_CAN, g->index); break;
    case GOAL_JUMP: fly_to(UI_NAV_JUMP, v->plotted); break;
    case GOAL_LAND: fly_to(UI_NAV_STATION, 0); break;
    case GOAL_MISSION: {
        game_mission_marker m;
        if (!game_mission_target(g->index, &m)) return;
        if (m.kind == MARK_CONTACT) { game_pick(m.index); fly_to(UI_NAV_CONTACT, m.index); }
        else if (m.kind == MARK_CARGO) fly_to(UI_NAV_CAN, m.index);
        else if (m.kind == MARK_PLANET) fly_to(UI_NAV_PLANET, m.index);
        else if (m.kind == MARK_STAR) fly_to(UI_NAV_STAR, 0);
        break;
    }
    default: break;
    }
}

/* The computer holds an enemy in the cross and waits for the trigger. */
static bool in_the_cross(const game_goal *g) {
    const game_view *v = game_state();
    return g->kind == GOAL_FIGHT && v->selected == g->index && v->aim_assisted && v->contacts[g->index].range < cg->rules.laser_range * .95f;
}
/* The big key, or ENTER. */
bool ui_easy_press(void) {
    game_goal g;
    if (!ui.arcade) return false;
    if (game_state()->jump != JUMP_IDLE) return ui_why("Jumping, hold on.") || true;
    if (!game_next_goal(&g)) return false;
    if (game_state()->panel != PANEL_NONE) game_panel_open(PANEL_NONE);
    if (g.kind == GOAL_FIGHT && game_state()->player.cruising && !game_state()->interdiction.active) game_cruise(false);       /* no guns at that speed */
    if (in_the_cross(&g)) { ui.burst = 1.5f; game_fire(true); if (!ui.autopilot) go(&g); return true; }     /* not hands on: half the bounty */
    if (ui_easy_busy() && g.kind > GOAL_LAUNCH) {
        ui_dest d = {.position = g.position};
        if (!game_state()->player.docking && !ui_nav_target(&d)) d.position = g.position;
        if (g.kind == GOAL_JUMP) ui_say(game_state()->player.mass_locked ? "Leaving port, then it jumps itself." : "Turning to the star, then it jumps.");
        else {
            snprintf(line, sizeof line, "On the way, %.0f m to go.", (double)cg_len(l3_sub(d.position, game_state()->player.position)));
            ui_say(line);
        }
        if (g.kind != GOAL_FIGHT) { lap_sound(LAP_SOUND_KEY); return true; }
    }
    switch (g.kind) {
    case GOAL_AGAIN: ui.fire_latch = ui.fire2_latch = false; game_again(); break;
    case GOAL_TRADE:
        if (!game_trade_go(NULL)) game_action_press(ACT_LAUNCH);
        break;
    case GOAL_LAUNCH:
        game_action_press(ACT_LAUNCH);
        fly_to(UI_NAV_JUMP, game_state()->plotted);
        break;
    default: go(&g); break;
    }
    lap_sound(LAP_SOUND_ROGER);
    return true;
}

/* A tap out of the window: the thing nearest the finger, however badly aimed. */
bool ui_easy_tap(int col, int row) {
    const game_view *v = game_state();
    if (v->player.docked || v->player.dead) return false;
    if (v->jump != JUMP_IDLE) return ui_why("Jumping, hold on.") || true;
    if (ui.arcade && row <= ui.view.y + 1 && col < ui.view.x + ui.view.w / 2 && ui_easy_clean()) return ui_easy_press();     /* the goal in words is the goal */
    const float fx = (col - ui.view.x) * 2 + 1, fy = (row - ui.view.y) * 3 + 1;
    float best = 22, x, y, z;
    int kind = UI_NAV_NONE, index = 0;
#define NEAR(p, r, bonus, k, i) do { \
        if (ui_project((p), &x, &y, &z)) { \
            float d_ = fmaxf(0, hypotf(x - fx, y - fy) - (r) / fmaxf(z, 1) * ui.fy) - (bonus); \
            if (d_ < best) { best = d_; kind = (k); index = (i); } \
        } } while (0)
    for (int i = 0; i < v->contents.planet_count; i++)
        NEAR(v->contents.planets[i].position, v->contents.planets[i].radius, -12, UI_NAV_PLANET, i);
    for (int i = 0; i < v->poi_count; i++)
        if (v->pois[i].discovered || game_poi_detectable(v->player.position, v->pois[i].position))
            NEAR(v->pois[i].position, v->pois[i].size * .5f, -6, UI_NAV_POI, i);
    NEAR(v->contents.station, 48, 0, UI_NAV_STATION, 0);
    for (int i = 0; i < CG_CANS; i++)
        if (cg->cans[i].life > 0 && cg_len(l3_sub(cg->cans[i].p, v->player.position)) < 900) NEAR(cg->cans[i].p, 3, 0, UI_NAV_CAN, i);
    for (int i = 0; i < GAME_CONTACTS; i++)
        if (v->contacts[i].active && v->contacts[i].detectable)
            NEAR(v->contacts[i].position, game_ship(v->contacts[i].ship_class)->radius, v->contacts[i].hostile ? 8 : 2, UI_NAV_CONTACT, i);
#undef NEAR
    game_goal g;
    if (ui.arcade && game_next_goal(&g) && ui_project(g.position, &x, &y, &z) && hypotf(x - fx, y - fy) - 6 < best) return ui_easy_press();
    if (kind == UI_NAV_NONE) return ui.arcade ? ui_why("Nothing there. Drag to steer.") || true : false;
    if (kind == UI_NAV_CONTACT) game_pick(index);
    if (ui.arcade) {
        ui_dest d;
        if (v->player.docking) return ui_why("Landing. CANCEL stops it.") || true;
        fly_to(kind, index);
        if (ui_nav_target(&d)) { snprintf(line, sizeof line, "Flying to %s.", d.name); ui_say(line); }
    } else {                          /* PILOT: chosen, and the GO TO key offers the way there */
        if (ui.autopilot) ui_cancel_flight();
        ui.nav_kind = kind;
        ui.nav_index = index;
    }
    lap_sound(LAP_SOUND_KEY);
    return true;
}

/* What the big key says now. */
void ui_easy_words(const char **label, char *sub, int n, uint8_t *fg) {
    const game_view *v = game_state();
    game_goal g;
    *label = "---";
    *fg = HUD_OK;
    sub[0] = 0;
    if (v->jump == JUMP_CHARGE) { *label = "JUMPING"; snprintf(sub, (size_t)n, "%.0f s", (double)(GAME_JUMP_CHARGE_S - v->jump_progress)); return; }
    if (!game_next_goal(&g)) return;
    const float d = cg_len(l3_sub(g.position, v->player.position));
    switch (g.kind) {
    case GOAL_AGAIN: *label = "BACK IN"; snprintf(sub, (size_t)n, "%u cr", (unsigned)game_again_cost()); break;
    case GOAL_TRADE: {
        const game_deal *o;
        const int k = game_offers(&o);
        *label = v->player.fuel < v->player.fuel_max * .5f ? "FUEL + TRADE" : "TRADE";      /* one press fills the tank as well, and says so */
        if (k) snprintf(sub, (size_t)n, "load for %s", v->systems[o[game_offer_pick(-1)].destination].name);
        else snprintf(sub, (size_t)n, "sell, repair");
        break;
    }
    case GOAL_LAUNCH: *label = "LAUNCH"; snprintf(sub, (size_t)n, "to %s", v->systems[v->plotted].name); break;
    case GOAL_LIGHTS: *label = "FOLLOW"; snprintf(sub, (size_t)n, "the lights"); break;
    case GOAL_FIGHT: *label = in_the_cross(&g) ? "SHOOT" : "FIGHT"; *fg = HUD_WARN; snprintf(sub, (size_t)n, "%.10s %.0f m", v->contacts[g.index].name, (double)d); break;
    case GOAL_CARGO: *label = "GRAB IT"; snprintf(sub, (size_t)n, "cargo %.0f m", (double)d); break;
    case GOAL_MISSION: *label = "CONTRACT"; snprintf(sub, (size_t)n, "%.0f m", (double)d); break;
    case GOAL_JUMP: *label = "JUMP"; snprintf(sub, (size_t)n, "to %s", v->systems[v->plotted].name); break;
    case GOAL_LAND: *label = "LAND"; snprintf(sub, (size_t)n, v->player.docking ? "coming in" : "%.0f m", (double)d); break;
    default: break;
    }
    if (ui_easy_busy() && g.kind > GOAL_FIGHT) {        /* on the way there: the key says what is happening, not what to press */
        *fg = HUD_COOL;
        *label = v->player.docking ? "LANDING" : "ON THE WAY";
        if (g.kind == GOAL_JUMP) snprintf(sub, (size_t)n, "%s", v->player.mass_locked ? "leaving port" : game_drive_refusal() ? "guns cool down" : "turning to it");
        else snprintf(sub, (size_t)n, "%.0f m", (double)d);
    }
}
bool ui_easy_busy(void) {       /* already on the way: the key is quiet */
    const game_view *v = game_state();
    game_goal g;
    if (ui.autopilot && !v->player.dead && v->jump == JUMP_IDLE && game_next_goal(&g) && in_the_cross(&g)) return false;
    return ui.autopilot || v->player.docking || v->jump != JUMP_IDLE;
}

/* Where the next thing is in the view, in dots. */
bool ui_goal_mark(float *x, float *y) {
    game_goal g;
    float z;
    if (!ui.arcade || !game_next_goal(&g) || g.kind <= GOAL_LAUNCH) return false;
    return ui_project(g.position, x, y, &z) && *x > 2 && *y > 2 && *x < ui.dw - 2 && *y < ui.dh - 2;
}

/* What two of the seven keys turn into. CANCEL stands where CRUISE was while something
   else flies the ship; GO TO where nothing was, once a place is chosen. */
bool ui_cancel_shown(void) {
    const game_player *p = &game_state()->player;
    return !p->docked && !p->dead && (p->docking || ui.autopilot);
}
bool ui_goto_shown(void) {
    const game_view *v = game_state();
    ui_dest d;
    return !v->player.docked && !v->player.dead && !v->player.docking && !ui.autopilot && v->jump == JUMP_IDLE &&
           (v->action == ACT_NONE || v->action == ACT_HAIL) && ui_nav_target(&d) &&
           cg_len(l3_sub(d.position, v->player.position)) > d.radius + 160 &&
           (v->action == ACT_NONE || d.kind != UI_NAV_CONTACT);
}

void ui_easy_goal(char *out, int n, uint8_t *ink) {
    const game_view *v = game_state();
    game_goal g;
    out[0] = 0;
    *ink = HUD_OK;
    if (v->jump == JUMP_CHARGE) { snprintf(out, (size_t)n, "Hold on, jumping to %s", v->plotted >= 0 ? v->systems[v->plotted].name : "the next star"); return; }
    if (!game_next_goal(&g)) return;
    switch (g.kind) {
    case GOAL_LIGHTS: snprintf(out, (size_t)n, "Fly through the green lights"); break;
    case GOAL_FIGHT: *ink = HUD_WARN; snprintf(out, (size_t)n, "Shoot down %.18s", v->contacts[g.index].name[0] ? v->contacts[g.index].name : "the pirate"); break;
    case GOAL_CARGO: snprintf(out, (size_t)n, "Pick up the loose cargo"); break;
    case GOAL_MISSION: snprintf(out, (size_t)n, "%.40s", v->missions[g.index].title); break;
    case GOAL_JUMP: snprintf(out, (size_t)n, v->player.mass_locked ? "Leave port, then jump to %s" : "Jump to %s", v->systems[v->plotted].name); break;
    case GOAL_LAND: snprintf(out, (size_t)n, game_cargo_used() ? "Land at %s and sell" : "Land at %s", v->contents.station_name[0] ? v->contents.station_name : "the station"); break;
    default: break;
    }
}
