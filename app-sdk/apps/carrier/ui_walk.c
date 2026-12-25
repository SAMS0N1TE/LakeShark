/* ON FOOT: out of the seat while docked. The whole glass is the view: walk
 * the ship and the hangar round it, look about, and use what is in reach -
 * the seat takes you back to the cockpit, the hold and the station desk open
 * their panels and come back here when closed.
 *
 * Fingers: the left third is a stick where it lands (forward, back, sideways);
 * drag anywhere else to look; a short tap there uses what is in reach. Keys:
 * W/S or up/down walk, A/D step sideways, Q/E or left/right turn, ENTER uses,
 * BACK sits down. */
#include "internal.h"
#include "art.h"
#include "ui.h"
#include <stdlib.h>

static const char *const place_name[2] = {"HANGAR", "ABOARD"};

static void fill_ship(void) {
    const game_ship_stats *st = game_player_ship();
    ui.walk_ship.hull_radius = st ? st->radius : 6;
    ui.walk_ship.cargo_capacity = game_cargo_capacity();
    ui.walk_ship.cargo_used = game_cargo_used();
    int seats = game_passenger_seats();
    ui.walk_ship.seats = seats > 0 ? seats : 0;
    render_hull_shape(&ui.walk_ship.shape, &ui.walk_ship.middle);
    ui.walk_ship.has_engines_room = ui.walk_ship.hull_radius > 4;
    render_walk_bay(&ui.walk_ship);
    int cw, ch;
    lap_cell_px(&cw, &ch);
    if (cw > 0 && ch > 0 && lap_rows() > 0) {
        const float wide = (float)(lap_cols() * cw) / (lap_rows() * ch);
        ui.walk_ship.glass = wide * (wide < 1 ? 1.2f : .7f);
    }
}

void ui_walk_start(void) {
    const game_view *v = game_state();
    if (!v || !v->player.docked) return;
    fill_ship();
    walk_enter(&ui.walk, WALK_SHIP, &ui.walk_ship);
    game_panel_open(PANEL_NONE);
    ui.walking = true;
    ui.walk_resume = false;
    ui.walk_grab = 0;
    lap_sound(LAP_SOUND_KEY);
    if (ui.voice) lap_say("Out of the seat.");
}

void ui_walk_stop(void) {
    ui.walking = false;
    ui.walk_resume = false;
    ui.walk_grab = 0;
    render_walk_forget();
}

/* A panel opened on foot; closing it brings you back where you stood. */
static void open_from_foot(game_panel p, int market_tab) {
    game_panel_open(p);
    if (p == PANEL_MARKET) { ui.market_tab = market_tab; ui.market_pick = 0; }
    ui.walking = false;
    ui.walk_resume = true;
    ui.walk_grab = 0;
    render_walk_forget();
}

static void use(void) {
    walk_place before = ui.walk.place;
    int k = walk_use(&ui.walk, &ui.walk_ship);
    if (k < 0) { lap_sound(LAP_SOUND_ERROR); return; }
    lap_sound(LAP_SOUND_ROGER);
    switch (k) {
    case WS_SEAT: ui_walk_stop(); if (ui.voice) lap_say("Back in the seat."); break;
    case WS_HOLD: case WS_DESK: open_from_foot(PANEL_MARKET, 0); break;
    case WS_ENGINES: open_from_foot(PANEL_MARKET, 1); break;
    case WS_ARMOURY: open_from_foot(PANEL_MARKET, 2); break;
    case WS_CABIN: open_from_foot(PANEL_MARKET, 3); break;
    case WS_YARD: open_from_foot(PANEL_MARKET, 4); break;
    case WS_CONSOLE: open_from_foot(PANEL_STATUS, 0); break;
    default:
        if (ui.walk.place != before && ui.voice)
            lap_say(ui.walk.place == WALK_HANGAR ? "Hangar deck." : "Aboard.");
        break;
    }
}

/* The finger: held on an arrow it walks or turns for as long as it stays;
   dragged anywhere else it looks about; the USE and SEAT keys take a tap. A
   tap comes back for main.c to hand to tap(), which keeps the board's own
   tap path from acting on it twice. Tapping the view itself does nothing. */
bool ui_walk_finger(float dt, int *tap_col, int *tap_row) {
    bool tapped = false;
    lap_touch_t t;
    int cw, ch;
    lap_cell_px(&cw, &ch);
    if (cw <= 0 || ch <= 0) return false;
    bool down = lap_touch(&t) && t.down;
    float turn = 0, look = 0, held_fwd = 0;
    if (down) {
        int c0 = t.x0 / cw, r0 = t.y0 / ch;
        if (!ui.walk_grab) {
            ui.walk_grab = 2;                   /* looking, unless it landed on a key */
            for (int k = 0; k < 4; k++)
                if (ui_in(&ui.walk_pad[k], c0, r0)) ui.walk_grab = 4 + k;
            if (ui_in(&ui.walk_use_key, c0, r0) || ui_in(&ui.walk_seat_key, c0, r0)) ui.walk_grab = 3;
            ui.walk_lx = t.x0;
            ui.walk_ly = t.y0;
            ui.down_ms = lap_millis();
            ui.dragging = false;
        }
        float mx = (float)(t.x - t.x0) / cw, my = (float)(t.y - t.y0) / ch;
        if (fabsf(mx) > 1.2f || fabsf(my) > .8f) ui.dragging = true;
        if (ui.walk_grab == 2) {           /* look: degrees per cell dragged */
            turn = (float)(t.x - ui.walk_lx) / cw * 2.4f;
            look = -(float)(t.y - ui.walk_ly) / ch * 3.2f;
            ui.walk_lx = t.x;
            ui.walk_ly = t.y;
        } else if (ui.walk_grab >= 4) {    /* an arrow, held */
            const int k = ui.walk_grab - 4;
            if (k == 0) held_fwd = 1;
            else if (k == 1) held_fwd = -1;
            else turn = (k == 2 ? -1 : 1) * 95 * dt;
        }
    } else if (ui.walk_grab) {
        if (ui.walk_grab == 3 && !ui.dragging && lap_millis() - ui.down_ms < 700) {
            *tap_col = t.x0 / cw;
            *tap_row = t.y0 / ch;
            tapped = true;
        }
        ui.walk_grab = 0;
        ui.dragging = false;
    }
    float fwd = cg_clamp(held_fwd + ui.walk_fwd, -1, 1);
    float strafe = cg_clamp(ui.walk_strafe, -1, 1);
    turn += ui.walk_turn * 95 * dt;
    look += ui.walk_look * 70 * dt;
    walk_step(&ui.walk, fwd, strafe, turn, look, dt);
    /* a key press holds for 0.6 s, longer than the keyboard's wait before it
       repeats, so a key held down walks without stopping and starting */
    float fade = dt / .6f;
    float *imp[4] = {&ui.walk_fwd, &ui.walk_strafe, &ui.walk_turn, &ui.walk_look};
    for (int i = 0; i < 4; i++)
        *imp[i] = *imp[i] > 0 ? fmaxf(0, *imp[i] - fade) : fminf(0, *imp[i] + fade);
    return tapped;
}

bool ui_walk_tap(int col, int row) {
    if (ui_in(&ui.walk_seat_key, col, row)) {
        ui_walk_stop();
        lap_sound(LAP_SOUND_KEY);
        return true;
    }
    if (ui_in(&ui.walk_use_key, col, row)) { use(); return true; }
    return true;                        /* the view itself: nothing */
}

bool ui_walk_key(lap_key_t k, char ch) {
    if (k == LAP_KEY_BACK) { ui_walk_stop(); return true; }
    if (k == LAP_KEY_ENTER) { use(); return true; }
    if (k == LAP_KEY_UP) { ui.walk_fwd = 1; return true; }
    if (k == LAP_KEY_DOWN) { ui.walk_fwd = -1; return true; }
    if (k == LAP_KEY_LEFT) { ui.walk_turn = -1; return true; }
    if (k == LAP_KEY_RIGHT) { ui.walk_turn = 1; return true; }
    if (k != LAP_KEY_CHAR) return true;
    switch (ch | 0x20) {
    case 'w': ui.walk_fwd = 1; break;
    case 's': ui.walk_fwd = -1; break;
    case 'a': ui.walk_strafe = -1; break;
    case 'd': ui.walk_strafe = 1; break;
    case 'q': ui.walk_turn = -1; break;
    case 'e': ui.walk_turn = 1; break;
    case 'r': ui.walk_look = 1; break;
    case 'f': ui.walk_look = -1; break;
    case 'c': case ' ': use(); break;
    case 'o': ui_walk_stop(); break;
    default: break;
    }
    return true;
}

/* The words on the cockpit's two panes: where you are and where you are bound,
   and the ship. They hang where the pane hangs, cut to its width. */
__attribute__((noinline)) static void pane_words(const game_view *v, int C, int R) {
    const game_player *p = &v->player;
    char t[2][5][24];
    const uint8_t ink[2][5] = {{15, 11, 11, 11, 14}, {15, 11, 11, 11, 11}};
    memset(t, 0, sizeof t);
    snprintf(t[0][0], 24, "%s", v->contents.station_name[0] ? v->contents.station_name : "STATION");
    snprintf(t[0][1], 24, "%s", v->systems[v->system].name);
    if (v->plotted >= 0 && v->plotted < GAME_SYSTEMS) {
        snprintf(t[0][2], 24, "COURSE");
        snprintf(t[0][3], 24, "%s", v->systems[v->plotted].name);
        snprintf(t[0][4], 24, "%.1f LY", (double)v->plotted_ly);
    } else snprintf(t[0][2], 24, "NO COURSE");
    const game_ship_stats *own = game_player_ship();
    const float hull = own && own->hull > 0 ? 100 * p->hull / own->hull : p->hull;
    snprintf(t[1][0], 24, "%s", game_player_ship() ? game_player_ship()->name : "SHIP");
    snprintf(t[1][1], 24, "HULL %.0f%%", (double)hull);
    snprintf(t[1][2], 24, "FUEL %.0f%%", (double)(p->fuel_max > 0 ? 100 * p->fuel / p->fuel_max : 0));
    snprintf(t[1][3], 24, "HOLD %d/%d", game_cargo_used(), game_cargo_capacity());
    snprintf(t[1][4], 24, "%lu CR", (unsigned long)p->credits);
    int first[2] = {0, 0}, left[2] = {0, 0};
    for (int s = 0; s < 2; s++)
        for (int k = 0; k < 5 && t[s][0][0]; k++) {
            int c0, r0, c1, r1;
            const float up = .86f - k * .17f;
            if (!t[s][k][0] || !render_walk_cell(render_walk_pane(s ? 1 : -1, .06f, up), C, R, &c0, &r0) ||
                !render_walk_cell(render_walk_pane(s ? 1 : -1, .97f, up), C, R, &c1, &r1)) continue;
            if (!k) { first[s] = (r0 + r1) / 2; left[s] = c0; }
            c0 = left[s];
            const int row = first[s] + k, wide = c1 - c0;
            if (wide < 7 || row < 3 || row > R - 7) continue;       /* too far off or edge on: the pane stays a pane */
            t[s][k][wide < 21 ? wide + 2 : 23] = 0;
            for (int i = 0; t[s][k][i]; i++)
                if (c0 + i >= 0 && c0 + i < C) {
                    const char one[2] = {t[s][k][i], 0};
                    lap_put_glass(c0 + i, row, one, LAP_ATTR(ink[s][k], 0));
                }
        }
}

void ui_walk_draw(void) {
    const game_view *v = game_state();
    if (!v->player.docked) { ui_walk_stop(); return; }
    const int C = ui.cols, R = ui.rows;
    /* hold an arrow to walk: forward, back, turn left, turn right */
    const int pw = 7, ph = 3, px = 1, py = R - 2 * ph - 1;
    ui.walk_pad[0] = (ui_rect){px + pw, py, pw, ph};
    ui.walk_pad[1] = (ui_rect){px + pw, py + ph, pw, ph};
    ui.walk_pad[2] = (ui_rect){px, py + ph, pw, ph};
    ui.walk_pad[3] = (ui_rect){px + 2 * pw, py + ph, pw, ph};
    ui.walk_seat_key = (ui_rect){C - 9, 0, 9, 3};       /* back to the seat from anywhere */
    const walk_spot *sp;
    const int ns = walk_spots(&sp);
    const bool use = ui.walk.spot >= 0 && ui.walk.spot < ns;
    ui.walk_use_key = use ? (ui_rect){C - 19, R - 5, 18, 4} : (ui_rect){0, 0, 0, 0};
    const ui_rect keys[6] = {ui.walk_pad[0], ui.walk_pad[1], ui.walk_pad[2], ui.walk_pad[3], ui.walk_seat_key, ui.walk_use_key};
    render_walk_keys(use ? 6 : 5, keys, ui.walk_grab >= 4 ? ui.walk_grab - 4 : -1);
    if (!render_walk_fine(&ui.walk, ui.t, C, R)) {
        ui_walk_stop();
        lap_say("Not enough memory to walk.");
        return;
    }
    /* where you are */
    char line[48];
    snprintf(line, sizeof line, "%s  %s", place_name[ui.walk.place == WALK_SHIP],
             ui.walk.place == WALK_SHIP ? (game_player_ship() ? game_player_ship()->name : "")
             : v->contents.station_name[0] ? v->contents.station_name : "STATION");
    lap_put_glass(1, 1, line, LAP_ATTR(HUD_HI, 0));
    /* a small cross where you look */
    lap_put_glass(C / 2, R / 2, "+", LAP_ATTR(ui.walk.spot >= 0 ? 15 : HUD, 0));
    if (ui.walk.place == WALK_SHIP && render_walk_in_cockpit()) pane_words(v, C, R);
    /* what is in reach, and the key to use it */
    if (use) {
        const char *label = sp[ui.walk.spot].label;
        lap_put_str(C - 10 - (int)strlen(label) / 2, R - 4, label, LAP_ATTR(15, 0));
        lap_put_str(C - 11, R - 3, "USE", LAP_ATTR(HUD_HI, 0));
    }
    lap_put_str(C - 7, 1, "SEAT", LAP_ATTR(15, 0));
    /* every place to use near you, named where it stands */
    int at[8][2], named = 0;
    for (int o = -1; o < ns; o++) {
        const int i = o < 0 ? ui.walk.spot : o;
        if (i < 0 || (o >= 0 && i == ui.walk.spot)) continue;
        if (render_walk_in_cockpit() && (sp[i].kind == WS_SEAT || sp[i].kind == WS_CONSOLE)) continue;       /* you are at them: the key says it */
        l3_vec d = l3_sub(sp[i].p, ui.walk.feet);
        const float reach = ui.walk.place == WALK_HANGAR ? 32 : 12;     /* the bay is wide: its names carry across it */
        if (l3_dot(d, d) > reach * reach) continue;
        int col, row;
        if (!render_walk_cell(l3_add(sp[i].p, l3v(0, .45f, 0)), C, R, &col, &row)) continue;
        col -= (int)strlen(sp[i].label) / 2;
        if (row < 2 || row >= R - 5 || col < 0 || col + (int)strlen(sp[i].label) >= C) continue;
        /* never two names in one place: the one in reach goes first */
        bool taken = false;
        for (int k = 0; k < named; k++) taken |= abs(at[k][1] - row) < 2 && col < at[k][0] + 16 && at[k][0] < col + 16;
        if (taken || named > 7) continue;
        at[named][0] = col; at[named++][1] = row;
        lap_put_glass(col, row, sp[i].label, LAP_ATTR(i == ui.walk.spot ? 15 : HUD_HI, 0));
    }
}
