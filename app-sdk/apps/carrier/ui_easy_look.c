/* ARCADE's picture: the lights to the next thing, the row with the one big key, and
 * the page after being shot down. What the key does is in ui_easy.c. */
#include "internal.h"
#include "art.h"
#include "ui.h"

static char line[80];

/* The goal by name where it is, or the distance under its corners. */
static int mark_x = -1, mark_y;
static float mark_d;

static inline void dot(int x, int y, uint8_t ink) {
    if (x >= 0 && y >= 0 && x < ui.dw && y < ui.dh) ui.dots[y * ui.dw + x] = ink;
}
static void lamp(l3_vec p, float size, uint8_t ink) {
    float x, y, z;
    if (!ui_project(p, &x, &y, &z) || z > 5000) return;
    float r = cg_clamp(size / z * ui.fy, .6f, 5);
    for (int j = (int)-r; j <= (int)r; j++)
        for (int i = (int)-r; i <= (int)r; i++)
            if (i * i + j * j <= r * r + .4f) dot((int)x + i, (int)y + j, ink);
}
/* A gate to fly through, a ring of lamps round one of the lights. */
static void gate(l3_vec c, float r, uint8_t ink) {
    for (int k = 0; k < 16; k++) {
        float a = k * CG_PI / 8;
        lamp(l3_add(c, l3v(cosf(a) * r, sinf(a) * r, 0)), .5f, ink);
    }
}

void ui_easy_paint(void) {
    const game_view *v = game_state();
    game_goal g;
    mark_x = -1;
    if (!ui.arcade || v->jump != JUMP_IDLE || !game_next_goal(&g) || g.kind <= GOAL_LAUNCH) return;
    const uint8_t ink = g.kind == GOAL_FIGHT ? HUD_WARN : HUD_OK;
    const int beat = (int)(ui.t * 6);
    if (g.kind == GOAL_LIGHTS) {
        for (int i = g.index; i < CG_LIGHTS; i++) gate(cg_arcade_light(i), 20, i == g.index ? (beat & 2 ? 15 : ink) : LAP_GREEN);
    } else if (g.kind != GOAL_FIGHT) {
        /* lamps from under the nose to the goal, sixty apart and fixed in space, so
           flying along them shows how fast you go; every fourth one white, running on */
        l3_vec from = v->player.position, to = l3_sub(g.position, from);
        const float far = cg_len(to);
        if (far > 80) {
            const l3_vec d = l3_scale(to, 1 / far);
            const float start = fmodf(far, 60);
            for (int k = 0; k < 16; k++) {
                const float at = start + 30 + k * 60;
                if (at > far - g.radius) break;
                const int n = (int)((far - at) / 60 + .5f);
                l3_vec p = l3_add(from, l3_scale(d, at));
                p.y -= 9;
                lamp(p, 1.1f, (n + beat / 2) % 4 == 0 ? 15 : ink);
            }
        }
    }
    float x, y, z;
    const bool on = ui_project(g.position, &x, &y, &z);
    if (on && x > 4 && y > 4 && x < ui.dw - 4 && y < ui.dh - 4) {
        mark_x = (int)x; mark_y = (int)y; mark_d = cg_len(l3_sub(g.position, v->player.position));
        if (g.kind == GOAL_JUMP) mark_d = 0;
        /* four corners that close in on it and open again */
        const int r = (int)cg_clamp((g.radius + 2) / z * ui.fy, 5, ui.dw * .3f) + 2 + (beat & 3), ry = r * 3 / 4 + 1;
        for (int k = 0; k <= r / 2; k++)
            for (int s = 0; s < 4; s++) {
                const int sx = s & 1 ? 1 : -1, sy = s & 2 ? 1 : -1;
                dot((int)x + sx * (r - k), (int)y + sy * ry, ink);
                if (k <= ry / 2) dot((int)x + sx * r, (int)y + sy * (ry - k), ink);
            }
        mark_y += ry + 4;
        return;
    }
    /* out of sight: a broad arrow at the edge, the way to turn */
    float ax = on ? x - ui.dw * .5f : x, ay = on ? y - ui.dh * .5f : -y, len = hypotf(ax, ay);
    if (len < 1e-3f) { ax = 1; ay = 0; len = 1; }
    ax /= len; ay /= len;
    const float k = fminf((ui.dw * .5f - 14) / fmaxf(fabsf(ax), 1e-3f), (ui.dh * .5f - 16) / fmaxf(fabsf(ay), 1e-3f));
    const float px = ui.dw * .5f + ax * (k + (beat & 3)), py = ui.dh * .5f + ay * (k + (beat & 3));
    for (int i = 0; i < 12; i++)
        for (int w = 0; w < 3; w++) {
            const float b = i - w * 1.0f;
            dot((int)(px - ax * (b + w * 3) - ay * i), (int)(py - ay * (b + w * 3) + ax * i), ink);
            dot((int)(px - ax * (b + w * 3) + ay * i), (int)(py - ay * (b + w * 3) - ax * i), ink);
        }
}

void ui_easy_mark_words(void) {
    game_goal g;
    if (mark_x < 0 || mark_d < 1) return;
    if (ui.nav_label[0] && ui.nav_kind == UI_NAV_STATION && game_next_goal(&g) && g.kind == GOAL_LAND) return;      /* the port's own mark says it */
    if (mark_d >= 1000) snprintf(line, sizeof line, "%.1f km", (double)mark_d / 1000);
    else snprintf(line, sizeof line, "%.0f m", (double)mark_d);
    const int c = mark_x / 2 - (int)strlen(line) / 2, w = mark_y / 3;
    if (w >= 0 && w < ui.view.h - 2 && c >= 0 && c + (int)strlen(line) < ui.view.w)
        ui_put(ui.view.x + c, ui.view.y + w, line, LAP_ATTR(HUD_HI, 0));
}

/* Somebody within reach to shoot at. */
bool ui_easy_foe(void) {
    const game_view *v = game_state();
    for (int i = 0; i < GAME_CONTACTS; i++)
        if (v->contacts[i].active && v->contacts[i].range < 1100 && (v->contacts[i].hostile || (i == v->selected && ui.nav_kind == UI_NAV_CONTACT && ui.nav_index == i))) return true;
    return false;
}
/* The instruments put away: a target is shown while it is the business at hand. */
bool ui_easy_target(void) {
    const game_view *v = game_state();
    game_goal g;
    if (!ui_easy_clean()) return true;
    if (v->selected < 0) return false;
    if (v->contacts[v->selected].hostile) return game_next_goal(&g) && g.kind == GOAL_FIGHT;
    return ui.nav_kind == UI_NAV_CONTACT && ui.nav_index == v->selected;
}
bool ui_easy_clean(void) {
    return ui.arcade && !ui.more && ui.mode == UI_MODE_FLIGHT && game_state()->panel == PANEL_NONE;
}
/* Ship, map and (in a port) market; the scanner takes the room of what is put away. */
static void clean_layout(bool docked) {
    const ui_rect d = ui.dash, none = {0, 0, 0, 0};
    const int n = docked ? 3 : 2;
    int at = 0;
    for (int i = 0; i < UI_MODES; i++) ui.mode_keys[i] = none;
    for (int i = 0; i < 4; i++) {
        if (i == 3 || (i == 1 && !docked)) { ui.tab_keys[i] = none; continue; }
        if (ui.wide) ui.tab_keys[i] = (ui_rect){d.x, d.y + d.h * at / n, ui.tab_keys[0].w, d.h * (at + 1) / n - d.h * at / n};
        else ui.tab_keys[i] = (ui_rect){d.x + d.w * at / n, d.y, d.w * (at + 1) / n - d.w * at / n, 3};
        at++;
    }
    /* the placard under EXIT stays for walking in a port; the camera is under MORE */
    ui.viewkey = docked ? (ui_rect){ui.view.x + ui.view.w - 8, ui.view.y + 4, 8, 3} : none;
    if (ui.wide) {
        const int x1 = ui.throttle.x - 3;
        ui.scope.w = x1 - ui.scope.x;
        ui.middle = ui.scope;
        ui.ctl_box = none;
        for (int k = 0; k < ui.nctls; k++) ui.ctls[k] = none;
        const game_view *v = game_state();
        const bool foe = v->selected >= 0 && v->contacts[v->selected].active && v->contacts[v->selected].hostile;
        const bool show[] = {true, true, false, v->player.fuel < 2, v->player.heat > 60, foe, foe};
        int r = 0;
        for (int k = 0; k < ui.nlamps; k++) {
            if (k >= (int)sizeof show || !show[k] || (r + 1) * 4 > ui.left.h) { ui.lamps[k] = none; continue; }
            ui.lamps[k] = (ui_rect){ui.left.x, ui.left.y + r++ * 4, ui.left.w, 3};
        }
    } else {
        const int up = 3;       /* the mode bar's three rows */
        ui.modebar = none;
        ui.left.y -= up; ui.left.h += up;
        ui.scope.y -= up; ui.scope.h += up;
        ui.throttle.y -= up; ui.throttle.h += up;
        ui.throttle_grab.y -= up; ui.throttle_grab.h += up;
        ui.middle.y -= up; ui.middle.h += up;
        ui.inst.y -= up; ui.inst.h += up;
        ui.throttle.x += ui.right.w;            /* no needles beside it: the lever moves out, the scanner grows */
        ui.throttle_grab.x += ui.right.w; ui.throttle_grab.w -= ui.right.w;
        ui.scope.w += ui.right.w;
        ui.right = none;
    }
}
/* MORE brings out every page and instrument, SIMPLE puts them away. */
void ui_easy_more_draw(void) {
    if (ui.more_key.w <= 0 || ui.quit_ask || game_state()->panel != PANEL_NONE) return;
    ui_key_box(&ui.more_key, ui.more ? "SIMPLE" : "MORE", ui.keyed ? "I" : "", HUD_COOL, LAP_BLACK, false);
}

/* The flying keys for ARCADE: FIRE, the big key, BOOST, rockets, and one that is
   there only when it can do something. The rest is a tap on the thing itself. */
void ui_easy_layout(void) {
    ui.go_key = ui.more_key = (ui_rect){0, 0, 0, 0};
    if (!ui.arcade || ui.panel_full || game_state()->panel != PANEL_NONE) return;
    const ui_rect d = ui.dash;
    const game_view *v = game_state();
    if (ui_easy_clean()) clean_layout(v->player.docked);
    ui.more_key = (ui_rect){ui.view.x + ui.view.w - 8, ui.view.y + (ui.viewkey.w > 0 ? 8 : 4), 8, 3};
    const ui_rect none = {ui.cols + 30, ui.rows + 10, 0, 0};
    const bool more = !v->player.docked && (game_can_scoop() || (v->action == ACT_RESCUE || (v->action == ACT_HAIL && v->action_label[0] == 'R')));
    if (ui.wide) {
        const int x = ui.keys[0].x, w = ui.keys[0].w, h = d.h;
        ui.keys[UI_K_FIRE] = (ui_rect){x, d.y, w, h * 4 / 16};
        ui.go_key = (ui_rect){x, d.y + h * 4 / 16, w, h * 9 / 16 - h * 4 / 16};
        ui.keys[UI_K_CRUISE] = (ui_rect){x, d.y + h * 9 / 16, w, h * 12 / 16 - h * 9 / 16};
        ui.keys[UI_K_FIRE2] = (ui_rect){x, d.y + h * 12 / 16, w, h - h * 12 / 16};
        ui.keys[UI_K_ACTION] = none;
    } else {
        const bool two = d.w < 60 && ui.landscape;
        const int y = d.y + d.h - 5, w = d.w;
        int x = d.x;
        const int go = two ? 0 : w * 22 / 54, fire = (w - go) * 13 / 32, side = (w - go - fire) / (more ? 3 : 2);
        const int h = two ? 2 : 5;
        ui.keys[UI_K_FIRE] = (ui_rect){x, y, fire, h}; x += fire;
        if (!two) { ui.go_key = (ui_rect){x, y, go, h}; x += go; }
        ui.keys[UI_K_CRUISE] = (ui_rect){x, y, side, h}; x += side;
        ui.keys[UI_K_FIRE2] = (ui_rect){x, y, more ? side : d.x + w - x, h}; x += side;
        ui.keys[UI_K_ACTION] = more ? (ui_rect){x, y, d.x + w - x, h} : none;
        if (two) ui.go_key = (ui_rect){d.x, y + 2, w, 3};
    }
    ui.keys[UI_K_SCOOP] = game_can_scoop() ? ui.keys[UI_K_ACTION] : none;
    if (game_can_scoop()) ui.keys[UI_K_ACTION] = none;
    ui.keys[UI_K_TARGET] = ui.keys[UI_K_DOCK] = none;
}

void ui_easy_keys(void) {
    const char *label;
    char sub[32];
    uint8_t fg;
    if (ui.go_key.w <= 0) return;
    ui_easy_words(&label, sub, sizeof sub, &fg);
    if ((int)strlen(sub) > ui.go_key.w - 2) sub[ui.go_key.w - 2] = 0;
    const bool busy = ui_easy_busy();
    char both[32];
    if (busy && ui.go_key.h < 4 && sub[0]) {        /* a low key: the bar takes the second row */
        snprintf(both, sizeof both, "%.12s  %.16s", label, sub);
        label = both;
        sub[0] = 0;
    }
    ui_key_box(&ui.go_key, label, sub, fg, LAP_BLACK, !busy && ((int)(ui.t * 2) & 1) == 0);
    if (ui.keyed && ui.go_key.h >= 5)
        lap_put_str(ui.go_key.x + (ui.go_key.w - 5) / 2, ui.go_key.y + 1, "ENTER", !busy && ((int)(ui.t * 2) & 1) == 0 ? LAP_ATTR(LAP_BLACK, fg) : LAP_ATTR(HUD_SUB, LAP_BLACK));
    if (busy) {                         /* on the way: a bar that fills as you close in */
        ui_dest d;
        float frac = 1;
        const game_view *v = game_state();
        if (v->jump == JUMP_CHARGE) frac = v->jump_progress / GAME_JUMP_CHARGE_S;
        else if (ui_nav_target(&d) && d.kind != UI_NAV_JUMP)
            frac = 1 - cg_clamp(cg_len(l3_sub(d.position, v->player.position)) / 2500, 0, 1);
        lap_hline(ui.go_key.x + 1, ui.go_key.y + ui.go_key.h - 1, (int)(frac * (ui.go_key.w - 2)), LAP_BRAILLE(0x36), LAP_ATTR(fg, LAP_BLACK));
    }
}

/* Shot down: by whom, and one wide key back into it. The last save stays beside it. */
void ui_easy_dead(int x, int y, int w) {
    const char *label;
    char sub[32];
    uint8_t fg;
    snprintf(line, sizeof line, "%.*s", w - 2, game_state()->messages[0]);
    lap_put_str(x + (w - (int)strlen(line)) / 2, y + 3, line, LAP_ATTR(HUD_HI, LAP_BLACK));
    ui.dead_key = (ui_rect){x + 2, y + 5, (w - 4) / 3, 4};
    ui.go_key = (ui_rect){x + 2 + (w - 4) / 3, y + 5, w - 4 - (w - 4) / 3, 4};
    ui.rebuy_key = (ui_rect){0, 0, 0, 0};
    ui_easy_words(&label, sub, sizeof sub, &fg);
    ui_key_box(&ui.dead_key, "LAST SAVE", "", HUD, LAP_BLACK, false);
    ui_key_box(&ui.go_key, "BACK IN", sub, HUD_OK, LAP_BLACK, true);
}

/* Asked once of a commander from before there was a choice; SETTINGS changes it later. */
void ui_easy_ask_draw(void) {
    if (!ui.ask_fly || game_state()->panel != PANEL_NONE) return;
    const int w = ui.view.w - 4 < 50 ? ui.view.w - 4 : 50, h = 13;
    const int x = ui.view.x + (ui.view.w - w) / 2, y = ui.view.y + (ui.view.h - h) / 2;
    lap_fill(x, y, w, h, ' ', LAP_ATTR(HUD, LAP_BLACK));
    lap_hline(x, y, w, LAP_BRAILLE(0x09), LAP_ATTR(HUD, LAP_BLACK));
    lap_hline(x, y + h - 1, w, LAP_BRAILLE(0xC0), LAP_ATTR(HUD, LAP_BLACK));
    lap_put_str(x + (w - 23) / 2, y + 1, "HOW DO YOU WANT TO FLY?", LAP_ATTR(HUD_HI, LAP_BLACK));
    ui.ask_keys[0] = (ui_rect){x + 1, y + 3, w - 2, 4};
    ui.ask_keys[1] = (ui_rect){x + 1, y + 8, w - 2, 4};
    ui_key_box(&ui.ask_keys[0], "ARCADE", "levels itself, aims for you", HUD_OK, LAP_BLACK, true);
    ui_key_box(&ui.ask_keys[1], "PILOT", "every control in your hands", HUD, LAP_BLACK, false);
}

/* In port: what the last landing brought, then the loads to choose from, each with how
   far, how lawless and what it pays; after the trade, what is aboard. */
void ui_easy_dock(void (*words)(int, int, const char *, uint8_t)) {
    const game_view *v = game_state();
    for (int i = 0; i < GAME_OFFERS; i++) ui.offer_keys[i] = (ui_rect){0, 0, 0, 0};
    if (!ui_easy_clean()) return;
    const game_deal *d = game_last_deal(), *o;
    int y = ui.view.y + 3;
    const int x = ui.view.x + 1;
    snprintf(line, sizeof line, "MONEY   %u cr", (unsigned)v->player.credits);
    words(x, y++, line, LAP_ATTR(HUD, 0));
    if (d) {
        if (d->sold) {
            snprintf(line, sizeof line, "SOLD    %3d t        +%d cr", d->sold, d->takings);
            words(x, y++, line, LAP_ATTR(HUD_OK, 0));
        }
        if (d->fuel) {
            snprintf(line, sizeof line, "FUEL    full         -%d cr", d->fuel);
            words(x, y++, line, LAP_ATTR(HUD, 0));
        }
        if (d->amount) snprintf(line, sizeof line, "ABOARD  %3d t %.14s", d->amount, v->market[d->good].name);
        else snprintf(line, sizeof line, "A contract takes you there");
        words(x, y++, line, LAP_ATTR(HUD_HI, 0));
        snprintf(line, sizeof line, "FOR     %s, %.1f ly   +%d cr", v->systems[d->destination].name, (double)d->ly, d->profit);
        words(x, y, line, LAP_ATTR(HUD_COOL, 0));
        return;
    }
    const int n = game_offers(&o), chosen = game_offer_pick(-1), w = ui.view.w - 10 < 44 ? ui.view.w - 10 : 44;
    y++;
    for (int i = 0; i < n && y + 3 < ui.view.y + ui.view.h; i++, y += 4) {
        const int gov = v->systems[o[i].destination].government;
        const char *law = gov >= 4 ? "calm" : gov >= 2 ? "rough" : "lawless";
        char pay[24];
        ui.offer_keys[i] = (ui_rect){ui.view.x, y, w, 3};
        const bool on = i == chosen;
        const uint8_t a = on ? LAP_ATTR(LAP_BLACK, HUD_OK) : LAP_ATTR(HUD_HI, LAP_BLACK), b = on ? a : LAP_ATTR(gov >= 4 ? HUD_OK : gov >= 2 ? HUD : HUD_WARN, LAP_BLACK);
        lap_fill(ui.view.x, y, w, 3, ' ', a);
        lap_put_str(x, y, v->systems[o[i].destination].name, a);
        snprintf(pay, sizeof pay, "+%d cr", o[i].profit);
        lap_put_str(ui.view.x + w - 1 - (int)strlen(pay), y, pay, a);
        if (o[i].amount) snprintf(line, sizeof line, "%d t %.12s", o[i].amount, v->market[o[i].good].name);
        else snprintf(line, sizeof line, "contract");
        lap_put_str(x, y + 1, line, on ? a : LAP_ATTR(HUD, LAP_BLACK));
        snprintf(line, sizeof line, "%.1f ly  %s", (double)o[i].ly, law);
        lap_put_str(ui.view.x + w - 1 - (int)strlen(line), y + 1, line, b);
        /* how far, as a run of dots along the foot of the key */
        lap_hline(x, y + 2, (int)(cg_clamp(o[i].ly / fmaxf(1, v->player.fuel_max), .05f, 1) * (w - 2)), LAP_BRAILLE(0x12), b);
    }
}
