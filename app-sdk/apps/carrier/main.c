/* CARRIER: fly a ship among the aircraft your radio hears, turned into ships.
 * This file wires the screen to the game: each frame read the finger, step the
 * game, draw the view (or a panel) and the dash. */
#include "internal.h"
#include "art.h"
#include "ui.h"
#include "lap_steer.h"
#include "ui_journal.h"

ui_state ui;
static uint32_t last_ms;
static bool tilt;
static bool out_of_memory;
/* Where on the lever, 0 bottom to 1 top, as a throttle: the bottom part is
   reverse, with a small detent at zero so stopping is easy to find. */
static float throttle_at(float frac) {
    float rev = game_reverse_max(), t = cg_clamp(frac, 0, 1) * (1 + rev) - rev;
    return fabsf(t) < .04f ? 0 : t;
}            /* steering by tilting the board; off unless chosen in STATUS */

static void enter(void) {
    memset(&ui, 0, sizeof ui);
    ui.galaxy_pick = -1;
    ui.scoop_t = 10;
    ui.steer = 1;
    ui.voice = true;
    ui.sound = true;
    ui.ui_sounds = ui.music = true;
    ui.volume = 3;
    ui_options_reset();
    ui.mesh_slot = 1;
    ui.encounters = 1;
    ui.zoom = 1;
    ui.autozoom = true;
    ui.route_goal = -1;
    ui.aim = 1;
    ui.arcade = true;           /* somebody new flies the easy way */
    int fd = lap_file_open("ui.cfg", "r");     /* the screen's own settings: steer, voice */
    const bool newcomer = fd < 0;
    uint8_t sources = 7, told = 0;
    if (fd >= 0) {
        char b[18] = {0};
        int n = lap_file_read(fd, b, sizeof b);
        if (n >= 1 && b[0] >= '0' && b[0] <= '2') ui.steer = b[0] - '0';
        if (n >= 2) ui.voice = b[1] != '0';
        if (n >= 3) ui.mesh_on = b[2] == '1';
        if (n >= 4 && b[3] >= '0' && b[3] <= '3') ui.mesh_slot = b[3] - '0';
        if (n >= 5 && b[4] >= '0' && b[4] <= '2') ui.traffic = b[4] - '0';
        if (n >= 6 && b[5] >= '0' && b[5] <= '2') ui.encounters = b[5] - '0';
        if (n >= 7 && b[6] >= '0' && b[6] <= '3') ui.tips = b[6] - '0';
        if (n >= 8) ui.sound = b[7] != '0';
        if (n >= 9 && b[8] >= '0' && b[8] <= '2') ui.aim = b[8] - '0';
        if (n >= 10) ui.autozoom = b[9] != '0';
        if (n >= 11 && b[10] >= '0' && b[10] < '0' + 32) ui.hud_off = (uint8_t)(b[10] - '0');
        if(n>=12) ui.ui_sounds=b[11]!='0';
        if(n>=13) ui.music=b[12]!='0';
        if(n>=14 && b[13]>='0' && b[13]<='5') ui.volume=b[13]-'0';
        ui.ask_fly = n < 15;
        ui.arcade = n >= 15 && b[14] == 'A';     /* whoever flew before keeps his way until he chooses */
        if (n >= 17) { sources = (uint8_t)(b[15] - '0') & 7; told = (uint8_t)(b[16] - '0') & 15; }
        ui.drag_turns = n >= 18 && b[17] == '1';
        lap_file_close(fd);
    }
    ui.msg_rev = -1;
    render_new_system = ui_space_reset;
    render_extra = render_world_extras;
    game_set_start_sources(sources);
    out_of_memory = !game_init();
    if (out_of_memory) return;
    if (newcomer && !cg->arcade.fresh) { ui.arcade = false; ui.ask_fly = true; }    /* a saved commander who never touched SETTINGS: asked too */
    game_set_traffic(ui.traffic);
    game_set_encounters(ui.encounters);
    game_set_sources_told(told);
    game_set_arcade(ui.arcade);
    ui_apply_aim();
    last_ms = lap_millis();
    lap_immersive(true);       /* the whole glass; EXIT lives on the canopy strut */
    lap_keep_awake(true);
    const game_view *v = game_state();
    if (v) ui.was_docked = v->player.docked;
    if (v && newcomer && cg->arcade.fresh) game_first_start();
    ui_voice_reset();
    ui_journal_reset();
    ui_sound_reset();
}

static void leave(void) {
    if (out_of_memory) return;
    ui_journal_flush();
    ui_walk_stop();             /* frees the walk view's own scene */
    l3_destroy(ui.scene);
    ui_holo_free();
    render_walk_forget();
    free(ui.dots);
    lap_canvas_free(&ui.dash_c);
    game_shutdown();
    lap_keep_awake(false);
    lap_hold_rotation(false);
    lap_say_stop();
    lap_tone_stop();
    memset(&ui, 0, sizeof ui);
}

static bool ensure_scene(void) {
    if (!ui.scene) ui.scene = l3_create(ui.view.w, ui.view.h);
    else if (!l3_resize(ui.scene, ui.view.w, ui.view.h)) return false;
    if (!ui.scene) return false;
    int w, h;
    l3_size(ui.scene, &w, &h);
    int cw, ch;
    lap_cell_px(&cw, &ch);
    float aspect = cw > 0 && ch > 0 ? (cw * 1.5f) / ch : 1;
    ui.fy = .5f * h / tanf(ui_fov() * CG_RAD * .5f);
    ui.fx = ui.fy / aspect;
    if (w != ui.dw || h != ui.dh || !ui.dots) {
        free(ui.dots);
        ui.dots = malloc((size_t)w * h);
        ui.dw = w;
        ui.dh = h;
    }
    return ui.dots != NULL;
}

/* Tap on the view: the ship under the finger, or the nearest one to it. */
static void pick_target(int col, int row) {
    const game_view *v = game_state();
    int dx = (col - ui.view.x) * 2 + 1, dy = (row - ui.view.y) * 3 + 1;
    int tag = l3_pick(ui.scene, dx, dy);
    if (tag >= 1 && tag <= GAME_CONTACTS && v->contacts[tag - 1].active) {
        while (v->selected != tag - 1) {
            int before = v->selected;
            game_target_next();
            if (v->selected == before) break;
        }
        lap_sound(LAP_SOUND_KEY);
        return;
    }
    /* nothing under it: the nearest ship drawn within a few cells */
    for (int r = 2; r <= 12; r += 2)
        for (int y = dy - r; y <= dy + r; y += 2)
            for (int x = dx - r; x <= dx + r; x += 2) {
                tag = l3_pick(ui.scene, x, y);
                if (tag >= 1 && tag <= GAME_CONTACTS && v->contacts[tag - 1].active) {
                    for (int n = 0; n < GAME_CONTACTS && v->selected != tag - 1; n++) game_target_next();
                    lap_sound(LAP_SOUND_KEY);
                    return;
                }
            }
}

static bool tap(int col, int row);
static uint32_t tap_ms;     /* the last tap acted on, from either path */
static int tap_col = -1, tap_row = -1;
/* The board may send a press to touch() as well as the poll. touch_early: it came
   while the poll held the finger, so the poll's tap is the one. touch_owed: the poll
   tapped first and that touch() is still coming. Each skips one touch, not a window,
   so a quick second click on the same button counts. */
static bool touch_early, touch_owed;
static void poll_tapped(int col, int row) {
    tap_col = col;
    tap_row = row;
    tap_ms = lap_millis();
    touch_owed = !touch_early;
    touch_early = false;
}

static int key_at(int col, int row) {
    for (int i = 0; i < UI_KEYS; i++)
        if (ui_in(&ui.keys[i], col, row)) return i;
    return -1;
}

static void finger(float dt) {
    const game_view *v = game_state();
    if (ui.walking) {           /* on foot the finger walks and looks; a tap comes back here */
        int c, r;
        if (ui_walk_finger(dt, &c, &r)) {
            tap(c, r);
            poll_tapped(c, r);
        }
        game_stick(0, 0);
        game_yaw(0);
        return;
    }
    lap_touch_t t;
    int cw, ch;
    lap_cell_px(&cw, &ch);
    bool down = lap_touch(&t) && t.down;
    if (down) {
        int c0 = t.x0 / cw, r0 = t.y0 / ch;
        if (!ui.down) {     /* just went down: decide what it holds */
            ui.down = true;
            ui.keyed = false;
            touch_early = false;
            ui.dragging = false;
            ui.consumed = false;
            ui.down_ms = lap_millis();
            ui.grab = ui.quit_ask || ui.ask_fly ? UI_G_NONE
                    : v->panel != PANEL_NONE && ui_in(&ui.view, c0, r0) ? UI_G_PANEL
                    : ui_in(&ui.view, c0, r0) && !ui_in(&ui.close, c0, r0) && !ui_in(&ui.viewkey, c0, r0) && !(ui.arcade && ui_in(&ui.more_key, c0, r0)) ? UI_G_VIEW
                    : ui_in(&ui.throttle_grab, c0, r0) ? UI_G_THROTTLE
                    : key_at(c0, r0) >= 0 ? UI_G_KEY : UI_G_NONE;
        }
        if (ui.grab == UI_G_PANEL && v->panel == PANEL_GALAXY && ui.dragging) {   /* the chart moves with the finger */
            ui_galaxy_drag((t.x - ui.x) * 2.f / cw, (t.y - ui.y) * 3.f / ch);
            ui.consumed = true;
        }
        const int last_x = ui.x, last_y = ui.y;
        ui.x0 = t.x0; ui.y0 = t.y0; ui.x = t.x; ui.y = t.y;
        float mx = (float)(t.x - t.x0) / cw, my = (float)(t.y - t.y0) / ch;
        if (fabsf(mx) > 1.2f || fabsf(my) > .8f) ui.dragging = true;
        int key = key_at(c0, r0);
        switch (ui.grab) {
        case UI_G_VIEW:
            if (ui.free_cam && ui.view_mode == UI_VIEW_CHASE) {   /* swing the camera round the ship */
                if (ui.dragging && last_x) {
                    render_cam_yaw += (float)(t.x - last_x) / cw * 3;
                    render_cam_pitch = cg_clamp(render_cam_pitch - (float)(t.y - last_y) / ch * 4, -70, 70);
                }
                break;
            }
            ui.hand_s = ui.dragging ? ui.hand_s + dt : 0;
            if (ui.arcade && v->player.docking) break;      /* CANCEL stops that, not a brush of the glass */
            if (ui.dragging) {
                /* ARCADE: his hand steers for as long as it is there, then the ride goes on */
                if (!ui.arcade) ui_cancel_flight();   /* held displacement is a stick deflection, even without new motion */
                /* cells of drag for full deflection, by the STEER setting; a dead zone and a
                   curve, so small moves aim finely and big ones still turn hard */
                static const float span_x[3] = {13, 9, 5}, span_y[3] = {9, 6, 3};
                ui.stick_x = lap_steer_drag(mx, span_x[ui.steer]);
                ui.stick_y = lap_steer_drag(my, span_y[ui.steer]);
            }
            break;
        case UI_G_THROTTLE: {
            float top = (ui.throttle.y + 2) * ch, bottom = (ui.throttle.y + ui.throttle.h) * ch;
            ui_cancel_flight();
            game_throttle(throttle_at((bottom - t.y) / (bottom - top)));
            ui.throttle_touched = true;
            ui.consumed = true;
            break;
        }
        case UI_G_KEY:
            if (key == UI_K_FIRE && t.held_ms > 350) { game_hands_on(); game_fire(true); ui.consumed = true; }
            if (key == UI_K_FIRE2 && t.held_ms > 350) { game_fire2(true); ui.consumed = true; }
            if (key == UI_K_TARGET && t.held_ms > 650 && !ui.consumed) {
                game_target_nearest(true);
                if (v->selected < 0) game_target_nearest(false);
                lap_haptic(LAP_HAPTIC_CLICK);
                ui.consumed = true;
            }
            break;
        default: break;
        }
        if (ui.dragging && ui.grab != UI_G_PANEL) ui.consumed = true;
    } else if (ui.down) {
        ui.down = false;
        if (ui.grab == UI_G_KEY && ui.consumed) { game_fire(ui.fire_latch); game_fire2(ui.fire2_latch); }
        /* a short touch that did not drag is a tap; the board may also send it to
           touch(), so whichever path sees it first acts and the other skips */
        if (!ui.consumed && lap_millis() - ui.down_ms < 700) {
            tap(ui.x0 / cw, ui.y0 / ch);
            poll_tapped(ui.x0 / cw, ui.y0 / ch);
        } else if (ui.consumed) {
            poll_tapped(ui.x0 / cw, ui.y0 / ch);
        } else {
            touch_early = false;    /* a long press: neither path taps */
        }
        ui.consumed = false;
        ui.stick_x = ui.stick_y = 0;
        ui.hand_s = 0;
        ui.dragging = false;
    }
    /* keyboard impulses fade; tilt steering when chosen */
    float decay = fmaxf(0, 1 - dt * 5);
    ui.key_pitch *= decay;
    ui.key_roll *= decay;
    ui.key_yaw *= decay;
    ui.key_tx *= decay;
    ui.key_ty *= decay;
    game_thrust(fabsf(ui.key_tx) < .05f ? 0 : ui.key_tx, fabsf(ui.key_ty) < .05f ? 0 : ui.key_ty);
    float sp = ui.stick_y + ui.key_pitch, sr = ui.stick_x + ui.key_roll;
    if (tilt) {
        lap_motion_t m;
        if (lap_motion(&m) && m.age_ms < 500) {
            float p = (m.pitch - ui.level_pitch) / 25, r = (m.roll - ui.level_roll) / 25;
            if (!ui.down || ui.grab != UI_G_VIEW) {
                if (fabsf(p) > .06f || fabsf(r) > .06f) ui_cancel_flight();
                sp = p; sr = r;
            }
        }
    }
    if (ui.arcade) {            /* drag towards where you want to go: up is up, sideways turns */
        game_stick(cg_clamp(ui.key_pitch - (sp - ui.key_pitch), -1, 1), 0);
        game_yaw(cg_clamp(ui.key_yaw - sr, -1, 1));
        if (ui.down && ui.grab == UI_G_VIEW && !v->player.docked && !ui.autopilot && v->player.throttle < .8f) game_throttle(.8f);     /* a hand on the glass flies */
    } else {
        /* a sideways drag rolls, or turns if SETTINGS says so */
        const float side = ui.drag_turns && ui.down && ui.grab == UI_G_VIEW ? ui.stick_x : 0;
        game_stick(cg_clamp(sp, -1, 1), cg_clamp(sr - side, -1, 1));
        game_yaw(cg_clamp(ui.key_yaw - side, -1, 1));
    }
    if (ui.arcade) {
        ui.fire_latch = (ui.burst -= dt) > 0;
        ui.fire2_latch = (ui.burst2 -= dt) > 0;
        if ((ui.down && ui.grab == UI_G_VIEW && !ui.free_cam) || fabsf(ui.key_pitch) > .05f || fabsf(ui.key_yaw) > .05f || (tilt && !ui.autopilot)) game_hands_on();
    }
    if (!ui.down && v->player.firing != ui.fire_latch) game_fire(ui.fire_latch);
    if (!ui.down && v->player.firing2 != ui.fire2_latch) game_fire2(ui.fire2_latch);
    int s = lap_swipe();
    if (v->panel == PANEL_LOG && s == LAP_SWIPE_UP) ui.log_scroll += 4;
    if (v->panel == PANEL_LOG && s == LAP_SWIPE_DOWN) ui.log_scroll -= 4;
}


static void draw(void) {
    if (out_of_memory) {
        lap_clear(LAP_ATTR(LAP_WHITE, LAP_BLACK));
        lap_put_str(1, 2, "There is not enough free memory.", LAP_ATTR(HUD_WARN, LAP_BLACK));
        const int width = lap_cols() - 2;
        lap_fill(1, 4, width, 3, ' ', LAP_ATTR(LAP_BLACK, LAP_CYAN));
        lap_put_str(1 + (width - 4) / 2, 5, "EXIT", LAP_ATTR(LAP_BLACK, LAP_CYAN));
        return;
    }
    const game_view *v = game_state();
    if (!v) {
        lap_put_str(1, 2, "SUPREME T.: not enough memory", LAP_ATTR(HUD_WARN, 0));
        return;
    }
    uint32_t ms = lap_millis();
    float dt = (ms - last_ms) * .001f;
    last_ms = ms;
    if (dt > .2f) dt = .2f;
    ui.t += dt;
    ui.dt = dt;
    ui_layout();
    ui_panel_layout();
    if (ui.walk_resume && v->panel == PANEL_NONE) {     /* the panel opened on foot closed: back where you stood */
        ui.walking = v->player.docked;
        ui.walk_resume = false;
    }
    if (!ensure_scene()) {
        lap_put_str(1, 2, "SUPREME T.: not enough memory", LAP_ATTR(HUD_WARN, 0));
        return;
    }
    finger(dt);
    if (tilt != v->player.motion_steer) {      /* switched in STATUS */
        tilt = v->player.motion_steer;
        lap_hold_rotation(tilt);
    }
    ui_autopilot(dt);
    ui_net_update();
    if (!ui.ask_fly) game_update(dt);           /* nobody shoots while the question stands */
    ui_fsd_voice();
    ui_route_update();
    ui_effects_update(dt);
    ui_voice_update();
    ui_sound_update();
    lap_clear(LAP_ATTR(HUD, LAP_BLACK));
    if (ui.walking) {
        ui_walk_draw();
    } else {
        if (v->panel == PANEL_NONE) ui_view_draw();
        else ui_panel_draw();
        ui_dash_draw();
        ui_glitch_cells();
        ui_talk_draw();
        ui_tips_draw(dt);
        ui_dead_draw();
        ui_exit_draw();
        ui_easy_ask_draw();
        ui_keys_draw();
        if (ui.walk_resume && v->panel != PANEL_NONE) {   /* opened on foot: the way back, over the flight keys */
            int x0 = ui.keys[0].x, y0 = ui.keys[0].y, x1 = x0, y1 = y0;   /* all flight keys, in a row or a column */
            for (int i = 0; i < UI_KEYS; i++) {
                x0 = ui.keys[i].x < x0 ? ui.keys[i].x : x0;
                y0 = ui.keys[i].y < y0 ? ui.keys[i].y : y0;
                x1 = ui.keys[i].x + ui.keys[i].w > x1 ? ui.keys[i].x + ui.keys[i].w : x1;
                y1 = ui.keys[i].y + ui.keys[i].h > y1 ? ui.keys[i].y + ui.keys[i].h : y1;
            }
            ui.walk_back_key = (ui_rect){x0, y0, x1 - x0, y1 - y0};
            ui_key_box(&ui.walk_back_key, "BACK TO WALKING", "or press BACK", HUD_OK, LAP_BLACK, true);
        }
    }
    if (lap_frame() % 100 == 0) {
        l3_stats_t s;
        l3_stats(ui.scene, &s);
        lap_log("frame %u us, %u tris, %u dropped", (unsigned)s.us_total, (unsigned)s.triangles, (unsigned)s.dropped);
    }
}

/* The STATUS aim assist setting, handed to the game's guns. */
void ui_apply_aim(void) {
    game_aim_assist(ui.arcade ? 2 : ui.aim);
}

void ui_save_settings(void) {
    int fd = lap_file_open("ui.cfg", "w");
    if (fd >= 0) {
        char b[18] = {(char)('0' + ui.steer), ui.voice ? '1' : '0', ui.mesh_on ? '1' : '0',
                      (char)('0' + ui.mesh_slot), (char)('0' + ui.traffic), (char)('0' + ui.encounters),
                      (char)('0' + (ui.tips > 3 ? 3 : ui.tips)), ui.sound ? '1' : '0',
                      (char)('0' + ui.aim), ui.autozoom ? '1' : '0', (char)('0' + (ui.hud_off & 31)),
                      ui.ui_sounds?'1':'0',ui.music?'1':'0',(char)('0'+ui.volume), ui.arcade ? 'A' : 'P',
                      (char)('0' + game_sources()), (char)('0' + game_sources_told()), ui.drag_turns ? '1' : '0'};
        lap_file_write(fd, b, sizeof b);
        lap_file_close(fd);
    }
}

static void open_panel(game_panel p) {
    const game_view *v = game_state();
    game_panel_open(v->panel == p ? PANEL_NONE : p);
    if (p == PANEL_GALAXY) ui_galaxy_open();
    ui.market_pick = 0;
    ui.galaxy_pick = -1;
    lap_sound(LAP_SOUND_KEY);
}

static void press(int k) {
    const game_view *v = game_state();
    switch (k) {
    case UI_K_FIRE:
        if (ui.arcade && v->jump != JUMP_IDLE) { ui_why("Jumping, hold on."); break; }
        if (ui.arcade && !v->player.docked && !ui_easy_foe()) { ui_why("Nobody to shoot at."); break; }     /* and the drives stay cool */
        if (ui.arcade && v->player.cruising && !v->interdiction.active) game_cruise(false);        /* no guns at that speed */
        if (ui.arcade) { ui.burst = 1.5f; game_hands_on(); game_fire(true); break; }     /* a latch forgotten kept the drives off for good */
        ui.fire_latch = !ui.fire_latch; game_fire(ui.fire_latch); break;
    case UI_K_MISSILE: game_hands_on(); if (!game_missile()) ui_why(!v->player.missiles ? "No missiles left." : "No target."); break;
    case UI_K_FIRE2:
        if (ui.arcade && !ui_easy_foe()) { ui_why("Nobody to shoot at."); break; }
        if (ui.arcade) { ui.burst2 = 1.5f; game_hands_on(); game_fire2(true); break; }
        ui.fire2_latch = !ui.fire2_latch; game_fire2(ui.fire2_latch); break;
    case UI_K_ECM: if (!game_ecm()) ui_why(v->player.equipment & (1u << EQ_ECM) ? "ECM needs energy." : "No ECM fitted."); break;
    case UI_K_CRUISE:
        if (ui_cancel_shown()) { ui_cancel_flight(); lap_sound(LAP_SOUND_KEY); break; }
        if (ui_boost_context()) {
            if (game_boost()) ui_sound_boost(); else ui_why(v->player.boost_cooldown > 0 ? "Boost is charging." : "No boost now.");
            break;
        }
        if (!game_cruise(!v->player.cruising)) {
            ui_why(v->player.cruise_reason && v->player.cruise_reason[0] ? v->player.cruise_reason : "No cruise here.");
            if (ui.voice && v->player.cruise_reason) lap_say(v->player.cruise_reason);
        }
        break;
    case UI_K_TARGET: game_target_next(); if (v->selected < 0) ui_why("Nobody near."); lap_sound(LAP_SOUND_KEY); break;
    case UI_K_DOCK:
        if (game_dock()) ui.autopilot = false;
        else lap_sound(LAP_SOUND_ERROR);
        break;
    case UI_K_SCOOP:
        if (!game_scoop()) lap_sound(LAP_SOUND_ERROR);
        break;
    case UI_K_ACTION:
        if (ui_goto_shown()) { ui.throttle_touched = false; ui.autopilot = true; lap_sound(LAP_SOUND_ROGER); break; }
        if (ui.shown_action == ACT_NONE) { lap_sound(LAP_SOUND_ERROR); break; }
        if (v->action == ACT_LAUNCH) game_panel_open(PANEL_NONE);
        game_action_press(ui.shown_action);
        lap_sound(LAP_SOUND_ROGER);
        break;
    }
}

static bool touch(int col, int row) {
    if (out_of_memory) {
        if (col >= 1 && col < lap_cols() - 1 && row >= 4 && row < 7) {
            lap_exit();
            return true;
        }
        return false;
    }
    lap_touch_t t;
    if (ui.down || (lap_touch(&t) && t.down)) {   /* the poll holds the finger: it taps on release */
        touch_early = true;
        return true;
    }
    const bool owed = touch_owed;
    touch_owed = false;
    if (owed && lap_millis() - tap_ms < 400 && col == tap_col && row == tap_row) return true;
    tap_ms = lap_millis();
    tap_col = col;
    tap_row = row;
    return tap(col, row);
}

static bool tap(int col, int row) {
    const game_view *v = game_state();
    if (!v) return false;
    if (ui.walking) return ui_walk_tap(col, row);
    if (ui.walk_resume && v->panel != PANEL_NONE && ui_in(&ui.walk_back_key, col, row)) {
        game_panel_open(PANEL_NONE);    /* draw() puts you back on foot */
        lap_sound(LAP_SOUND_KEY);
        return true;
    }
    if (ui_tips_shown() && ui.tip_t > .6f && ui_in(&ui.view, col, row)) {   /* a tip goes on a tap */
        ui.tips++;
        ui.tip_t = 0;
        ui_save_settings();
        return true;
    }
    if (ui.keys_help) { ui.keys_help = false; return true; }
    if (ui.ask_fly) {
        for (int i = 0; i < 2; i++) if (ui_in(&ui.ask_keys[i], col, row)) ui_easy_answer(i == 0);
        return true;
    }
    if (ui.quit_ask) {          /* the question takes every tap until answered */
        if (ui_in(&ui.quit_leave, col, row)) { game_save(); lap_exit(); }
        else if (ui_in(&ui.quit_stay, col, row)) ui.quit_ask = false;
        return true;
    }
    if (v->player.dead && ui_in(&ui.rebuy_key, col, row)) {
        if (game_rebuy()) { game_panel_open(PANEL_NONE); lap_sound(LAP_SOUND_ROGER); }
        else lap_sound(LAP_SOUND_ERROR);
        return true;
    }
    if (v->player.dead && ui.arcade && ui_in(&ui.go_key, col, row)) { ui_easy_press(); return true; }
    if (v->player.dead && ui_in(&ui.dead_key, col, row)) {
        game_load();
        game_panel_open(PANEL_NONE);
        lap_sound(LAP_SOUND_ROGER);
        return true;
    }
    if (ui_in(&ui.close, col, row) && v->panel == PANEL_NONE) { ui.quit_ask = true; lap_sound(LAP_SOUND_KEY); return true; }
    if (ui.arcade && ui_in(&ui.more_key, col, row) && v->panel == PANEL_NONE && !ui.quit_ask) {
        ui_easy_more();
        return true;
    }
    if (ui_in(&ui.viewkey, col, row) && v->panel == PANEL_NONE && !ui.quit_ask) {
        if (v->player.docked) ui_walk_start();          /* docked, the placard says ON FOOT */
        else ui.view_mode = (ui.view_mode + 1) % 3;
        lap_sound(LAP_SOUND_KEY);
        return true;
    }
    for (int i = 0; i < ui.talk_n; i++)
        if (ui_in(&ui.talk_keys[i], col, row)) {
            if (v->talk.choice_count) game_talk_choose(i); else game_talk_close();
            lap_sound(LAP_SOUND_ROGER);
            return true;
        }
    if (!v) return false;
    for (int i = 0; i < 4; i++)
        if (ui_in(&ui.tab_keys[i], col, row)) { open_panel((game_panel)(PANEL_STATUS + i)); return true; }
    for (int i = 0; i < UI_MODES; i++)
        if (ui_in(&ui.mode_keys[i], col, row)) { ui.mode = ui.mode == i ? UI_MODE_FLIGHT : i; lap_sound(LAP_SOUND_KEY); return true; }
    if (ui_in(&ui.throttle_grab, col, row)) {
        float top = (float)ui.throttle.y + 2, bottom = (float)(ui.throttle.y + ui.throttle.h);
        ui_cancel_flight();
        game_throttle(throttle_at((bottom - (row + .5f)) / (bottom - top)));
        ui.throttle_touched = true;
        return true;
    }
    if (ui.mode == UI_MODE_NAV && ui_in(&ui.middle, col, row)) return ui_nav_tap(col, row) || true;
    if (ui.mode == UI_MODE_COMMS && ui_in(&ui.middle, col, row)) return ui_comms_tap(col, row) || true;
    if (ui.mode == UI_MODE_SYS && ui_in(&ui.middle, col, row)) return ui_sys_tap(col, row) || true;
    if (ui.arcade && ui_in(&ui.go_key, col, row)) { ui_easy_press(); return true; }
    if (ui_easy_clean() && v->player.docked)
        for (int i = 0; i < GAME_OFFERS; i++) if (ui_in(&ui.offer_keys[i], col, row)) { game_offer_pick(i); lap_sound(LAP_SOUND_KEY); return true; }
    if (ui_console_tap(col, row)) return true;
    int k = key_at(col, row);
    if (k >= 0) {
        if (v->player.docked && k != UI_K_ACTION) return true;      /* not drawn, so not there */
        if ((k == UI_K_DOCK && !ui.shown_dock) || (k == UI_K_SCOOP && !ui.shown_scoop)) return true;
        press(k); return true;
    }
    if (v->panel != PANEL_NONE && ui_panel_tap(col, row)) return true;
    if (ui_in(&ui.view, col, row)) {
        if (ui.view_mode == UI_VIEW_TACTICAL) ui_tactical_tap(col, row);
        else if (!ui_easy_tap(col, row)) pick_target(col, row);
        return true;
    }
    return ui_in(&ui.dash, col, row);
}

static bool key(lap_key_t k, char ch) {
    if (out_of_memory) {
        if (k == LAP_KEY_BACK || k == LAP_KEY_ENTER ||
            (k == LAP_KEY_CHAR && (ch == 'x' || ch == 'X'))) {
            lap_exit();
            return true;
        }
        return false;
    }
    const game_view *v = game_state();
    if (!v) return false;
    ui.keyed = true;
    if (ui_options_key(k,ch)) return true;
    if (ui.walking) return ui_walk_key(k, ch);
    bool back = k == LAP_KEY_BACK || k == LAP_KEY_BACKSPACE;
    bool flight = k == LAP_KEY_WHEEL_UP || k == LAP_KEY_WHEEL_DOWN || k == LAP_KEY_TAB ||
        (k == LAP_KEY_CHAR && strchr("wsxadqerfWSXADQERF", ch) && ch);
    bool cancelled = (back || (flight && !(ui.arcade && k == LAP_KEY_CHAR && strchr("adAD", ch)))) && ui_cancel_flight();
    if (back && cancelled) return true;
    if (ui.ask_fly && (k != LAP_KEY_BACK)) {
        if (k == LAP_KEY_ENTER || (k == LAP_KEY_CHAR && (ch == 'a' || ch == 'A'))) ui_easy_answer(true);
        else if (k == LAP_KEY_CHAR && (ch == 'p' || ch == 'P')) ui_easy_answer(false);
        return true;
    }
    if (ui.keys_help) { ui.keys_help = false; return true; }
    if ((k == LAP_KEY_CHAR && ch == '?') || k == LAP_KEY_F10) { ui.keys_help = true; return true; }
    if (k == LAP_KEY_BACK) {
        if (ui.quit_ask) { ui.quit_ask = false; return true; }
        if (v->panel != PANEL_NONE) { game_panel_open(PANEL_NONE); return true; }
        return false;
    }
    if ((v->panel == PANEL_GALAXY || v->panel == PANEL_LOG) && ui_galaxy_key(k, ch)) return true;
    if (v->panel == PANEL_STATUS && ui_status_key(k, ch)) return true;
    /* The usual keyboard and mouse layout of a space flight game: the mouse pitches
       and rolls (drag in the view), A D yaw, W S throttle, X zero, Q E and R F the side
       and up thrusters, TAB boost, J frame shift, arrows nose and turn, 8 9 0 the power pips, 1-4 panels.
       Everything else has a spare key, shown on its console button. */
    if (k == LAP_KEY_WHEEL_UP || k == LAP_KEY_WHEEL_DOWN) {   /* the mouse wheel is the throttle, a notch at a time */
        game_throttle(v->player.throttle + (k == LAP_KEY_WHEEL_UP ? .05f : -.05f));
        ui.throttle_touched = true;
        return true;
    }
    if (!v->player.docked && v->panel == PANEL_NONE) {      /* the arrows fly; power is on 8 9 0 and the SYS page */
        if (k == LAP_KEY_UP || k == LAP_KEY_DOWN || k == LAP_KEY_LEFT || k == LAP_KEY_RIGHT) {
            if (!ui.arcade) ui_cancel_flight();
            if (k == LAP_KEY_UP) ui.key_pitch = 1;
            if (k == LAP_KEY_DOWN) ui.key_pitch = -1;
            if (k == LAP_KEY_LEFT) ui.key_yaw = 1;
            if (k == LAP_KEY_RIGHT) ui.key_yaw = -1;
            if (ui.arcade && v->player.throttle < .8f) game_throttle(.8f);
            return true;
        }
    }
    if (ui_easy_clean() && v->player.docked && !game_traded() && (k == LAP_KEY_UP || k == LAP_KEY_DOWN)) {   /* the loads on offer */
        const int n = game_offers(NULL);
        if (n) game_offer_pick((game_offer_pick(-1) + (k == LAP_KEY_DOWN ? 1 : n - 1)) % n);
        lap_sound(LAP_SOUND_KEY);
        return true;
    }
    if (ui.arcade && k == LAP_KEY_ENTER) return ui_easy_press();
    if (ui.arcade && k == LAP_KEY_CHAR && (ch == 'i' || ch == 'I')) { ui_easy_more(); return true; }
    if (k == LAP_KEY_CHAR && (ch == '8' || ch == '9' || ch == '0')) { game_pip(ch == '8' ? 0 : ch == '9' ? 1 : 2); return true; }
    if (k == LAP_KEY_CHAR && ch == '`') { game_pips_preset(0); return true; }
    if (k == LAP_KEY_TAB && v->player.docked) { render_bay_burn(true); ui_sound_boost(); return true; }   /* on the pad: for show */
    if (k == LAP_KEY_TAB) { if (game_boost()) ui_sound_boost(); else ui_why(v->player.boost_cooldown > 0 ? "Boost is charging." : "No boost now."); return true; }
    if (k == LAP_KEY_BACKSPACE) {
        if (v->panel != PANEL_NONE) { game_panel_open(PANEL_NONE); return true; }
        return false;
    }
    if (k != LAP_KEY_CHAR) return false;
    /* the chase camera, swung round the ship: [ ] round, - = up and down, \ free cam
       on (drag to look) and off (back behind) */
    if (ch == '[' || ch == ']' || ch == '-' || ch == '=' || ch == '\\') {
        if (ch == '\\') {
            ui.free_cam = !ui.free_cam;
            if (ui.free_cam) ui.view_mode = UI_VIEW_CHASE;
            else render_cam_yaw = render_cam_pitch = 0;
        } else {
            ui.view_mode = UI_VIEW_CHASE;
            if (ch == '[') render_cam_yaw -= 12;
            if (ch == ']') render_cam_yaw += 12;
            if (ch == '-') render_cam_pitch = cg_clamp(render_cam_pitch - 8, -70, 70);
            if (ch == '=') render_cam_pitch = cg_clamp(render_cam_pitch + 8, -70, 70);
        }
        return true;
    }
    switch (ch | 0x20) {
    case 'w': case 's': {   /* throttle at a steady rate however fast the key repeats */
        if (v->player.docked) {         /* on the pad W runs the drive up for show; the throttle stays put */
            if ((ch | 0x20) == 'w') render_bay_burn(false);
            return true;
        }
        static uint32_t last_ms, zero_ms;
        const uint32_t now = lap_millis(), gap = now - last_ms;
        last_ms = now;
        float step = gap > 300 ? .05f : fminf(.05f, gap * .00035f), th = v->player.throttle;
        if ((ch | 0x20) == 'w') th += step;
        else if (th > 0 && th - step <= 0) { th = 0; zero_ms = now; }      /* a held S rests at zero before reverse */
        else if (th > 0 || now - zero_ms > 600) th -= step;
        game_throttle(th);
        ui.throttle_touched = true;
        return true;
    }
    case 'x': game_throttle(0); ui.throttle_touched = true; return true;
    /* Positive rotation about local +Y turns the -Z nose left. */
    case 'a': ui.key_yaw = 1; return true;
    case 'd': ui.key_yaw = -1; return true;
    case 'q': ui.key_tx = -1; return true;
    case 'e': ui.key_tx = 1; return true;
    case 'r': ui.key_ty = 1; return true;
    case 'f': ui.key_ty = -1; return true;
    case 'j':               /* frame shift: the jump with a route plotted, else supercruise */
        if (v->plotted >= 0) ui_fsd_engage();
        else press(UI_K_CRUISE);
        return true;
    case 't': game_target_ahead(); lap_sound(LAP_SOUND_KEY); return true;
    case 'g': press(UI_K_TARGET); return true;
    case 'h':
        game_target_nearest(true);
        if (v->selected < 0) game_target_nearest(false);
        lap_sound(LAP_SOUND_KEY);
        return true;
    case 'y': game_subtarget_next(); return true;
    case 'v': if (game_heat_sink()) ui_sound_kit(2); else ui_why("No heat sinks left."); return true;
    case 'l': press(UI_K_DOCK); return true;
    case 'k': press(UI_K_SCOOP); return true;
    case 'u': ui.shown_action = v->action; press(UI_K_ACTION); return true;
    case 'c': ui.mode = (ui.mode + 1) % UI_MODES; return true;   /* the dash's next page */
    case 'b': press(UI_K_FIRE2); return true;
    case 'm': press(UI_K_MISSILE); return true;
    case '5': if (game_chaff()) ui_sound_kit(1); else ui_why(!v->player.chaff ? "No chaff left." : "Chaff is out already."); return true;
    case '6': if (game_shield_cell()) ui_sound_kit(0); else ui_why(!v->player.shield_cells ? "No shield cells left." : "Shields need none."); return true;
    case '7': press(UI_K_ECM); return true;
    case 'o':           /* VIEW: cockpit, chase, tactical; docked, out of the seat */
        if (v->player.docked) ui_walk_start();
        else ui.view_mode = (ui.view_mode + 1) % 3;
        return true;
    case 'p': ui_autopilot_key(); return true;     /* autopilot to the NAV choice */
    default: break;
    }
    if (ch == ' ') { press(UI_K_FIRE); return true; }
    if (ch >= '1' && ch <= '4') { open_panel((game_panel)(PANEL_STATUS + ch - '1')); return true; }
    return false;
}

LAP_ICON_PX("..f.................",
            ".........ff.......f.",
            "........f77f........",
            "........7ee7........",
            ".......87ee78.......",
            ".......877778.......",
            "......87777778......",
            ".....8777777778.....",
            "....877777777778....",
            "...87777777777778...",
            "..8777777777777778..",
            ".877777777777777778.",
            "87777777777777777778",
            "88888888888888888888",
            ".....bb......bb.....",
            ".....33......33.....",
            "...f................",
            "................f...");
LAP_APP(.id = "carrier", .name = "SUPREME T.", .sub = "Supreme Treacherous", .version = "0.9.5",
        .author = "LakeShark", .flags = LAP_CAP_RADIO_TX, .icon = LAP_ICON_PLANE, .color = LAP_YELLOW, .radio = LAP_RADIO_ADSB,
        .icon_art = { "    /\\    ", " .-/  \\-. ", "<==[()]==>", " '-\\__/-' ", "  *    *  ", "SUPREME T." },
        .enter = enter, .leave = leave, .draw = draw, .touch = touch, .key = key);
