/* Somebody who has never seen SUPREME T. sits down with it for ten minutes.
 *
 * The whole app is linked, screen and all, against a made-up board. The player
 * here has no line into the rules: he reads the words on the glass, taps the ones
 * that sound like what he wants, drags towards what he sees and fires when it is
 * in the cross. He is slow (0.5 to 1 s behind), taps off centre, forgets, and
 * after a tap that changed nothing tries something else.
 *
 *   carrier_newcomer [seeds] [seconds] [keys] [trace]
 *
 * One line of CSV a seed, then the medians. "keys" gives him the keyboard only. */
#include "../apps/carrier/internal.h"
#include "../apps/carrier/ui.h"
#include <assert.h>
#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include "../apps/carrier/together.h"
#undef lap_sound

static bool fail_write;
static int sockets;
int lap_udp_open(const lap_socket_address_t *local) { return ++sockets; }
void lap_udp_close(int h) { assert(h > 0); sockets--; }
int lap_udp_send(int h, const lap_socket_address_t *a, const void *b, size_t n) { return (int)n; }
int lap_udp_recv(int h, lap_socket_address_t *a, void *b, size_t n) { return -1; }
int lap_udp_status(int h, lap_operation_t *status) { return 0; }
void lap_box(int x, int y, int w, int h, const char *title, uint8_t attr) { lap_put_str(x, y, title ? title : "", attr); }

/* ---- the board ------------------------------------------------------------ */
enum { COLS = 54, ROWS = 70, CW = 10, CH = 17 };
static char glass[ROWS][COLS];
static uint8_t ink[ROWS][COLS];
static uint32_t now_ms, frames, rng;
static lap_touch_t hand;
static bool touched;
int lap_cols(void) { return COLS; }
int lap_rows(void) { return ROWS; }
void lap_cell_px(int *w, int *h) { if (w) *w = CW; if (h) *h = CH; }
void lap_put_cell(int x, int y, int16_t c, uint8_t a) {
    if (x < 0 || y < 0 || x >= COLS || y >= ROWS) return;
    glass[y][x] = c >= 32 && c < 127 ? (char)c : ' ';
    ink[y][x] = a;
}
void lap_put_str(int x, int y, const char *s, uint8_t a) { for (; *s; s++) lap_put_cell(x++, y, (uint8_t)*s, a); }
void lap_put_glass(int x, int y, const char *s, uint8_t a) { lap_put_str(x, y, s, a); }
void lap_ui_face(int x, int y, int w, int h, int count, int index, const char *name, const char *value, uint8_t hue, bool active)
{
    const int left = x + index*w/count, width = (index+1)*w/count - index*w/count;
    const uint8_t a = LAP_ATTR(hue | (active ? LAP_BRIGHT : 0), LAP_BLACK);
    const int top = y + (h-1-(value && *value))/2;
    if (name) lap_put_str(left + (width-(int)strlen(name))/2, top, name, a);
    if (value && *value) lap_put_str(left + (width-(int)strlen(value))/2, top+1, value, a);
}
void lap_fill(int x, int y, int w, int h, int16_t c, uint8_t a) { for (int j = 0; j < h; j++) for (int i = 0; i < w; i++) lap_put_cell(x + i, y + j, c, a); }
void lap_hline(int x, int y, int n, int16_t c, uint8_t a) { lap_fill(x, y, n, 1, c, a); }
void lap_vline(int x, int y, int n, int16_t c, uint8_t a) { lap_fill(x, y, 1, n, c, a); }
void lap_clear(uint8_t a) { lap_fill(0, 0, COLS, ROWS, ' ', a); }
void lap_dots(int x, int y, int w, int h, const uint8_t *d) { (void)d; lap_fill(x, y, w, h, ' ', 0); }
void lap_image(int x, int y, int w, int h, const uint16_t *p, int pw, int ph, uint32_t s) { (void)x; (void)y; (void)w; (void)h; (void)p; (void)pw; (void)ph; (void)s; }
uint16_t lap_palette(int c) { return (uint16_t)(c * 4369); }
bool lap_touch(lap_touch_t *t) { *t = hand; return touched; }
int lap_swipe(void) { return 0; }
uint32_t lap_millis(void) { return now_ms; }
uint32_t lap_frame(void) { return frames; }
uint32_t lap_random(void) { return cg_rand(&rng); }
void lap_log(const char *f, ...) { (void)f; }
bool lap_say(const char *t) { (void)t; return true; }
void lap_say_stop(void) {}
void lap_sound(int w) { (void)w; }
bool lap_tone(int a, int b, int c, int d) { (void)a; (void)b; (void)c; (void)d; return true; }
bool lap_tone_busy(void) { return false; }
void lap_tone_stop(void) {}
bool lap_haptic(int e) { (void)e; return false; }
bool lap_vibrate(int a, int b) { (void)a; (void)b; return false; }
bool lap_motion(lap_motion_t *m) { memset(m, 0, sizeof *m); return false; }
void lap_keep_awake(bool o) { (void)o; }
void lap_hold_rotation(bool o) { (void)o; }
void lap_immersive(bool o) { (void)o; }
static bool left_the_game;
void lap_exit(void) { left_the_game = true; }
void lap_time(lap_time_t *t) { memset(t, 0, sizeof *t); t->hour = 12; }
bool lap_gps(lap_gps_t *g) { memset(g, 0, sizeof *g); return false; }
int lap_aircraft(lap_aircraft_t *o, int m) { (void)o; (void)m; return 0; }
void lap_ble_scan(bool o) { (void)o; }
int lap_ble_devices(lap_ble_dev_t *o, int m) { (void)o; (void)m; return 0; }
bool lap_wifi_scan(void) { return false; }
int lap_wifi_aps(lap_wifi_ap_t *o, int m) { (void)o; (void)m; return 0; }
int lap_mesh_nodes(lap_mesh_node_t *o, int m) { (void)o; (void)m; return 0; }
int lap_mesh_messages(lap_mesh_msg_t *o, int m) { (void)o; (void)m; return 0; }
uint32_t lap_mesh_seq(void) { return 0; }
bool lap_mesh_send(int c, const char *t) { (void)c; (void)t; return false; }
int lap_mesh_send_state(void) { return 0; }
bool lap_mesh_self(lap_mesh_self_t *o) { (void)o; return false; }

/* a card in memory, wiped for every player */
static struct { char name[40]; uint8_t *d; int n, cap; } card[24];
static struct { int f, at; bool w; } fds[8];
static int find(const char *n, bool make) {
    for (int i = 0; i < 24; i++) if (!strcmp(card[i].name, n)) return i;
    if (make) for (int i = 0; i < 24; i++) if (!card[i].name[0]) { snprintf(card[i].name, sizeof card[i].name, "%s", n); return i; }
    return -1;
}
int lap_file_open(const char *n, const char *m) {
    int f = find(n, m[0] != 'r');
    if (f < 0) return -1;
    if (m[0] == 'w') card[f].n = 0;
    for (int i = 0; i < 8; i++) if (!fds[i].f) { fds[i].f = f + 1; fds[i].at = m[0] == 'a' ? card[f].n : 0; return i; }
    return -1;
}
int lap_file_read(int d, void *b, size_t n) {
    int f = fds[d].f - 1, have = card[f].n - fds[d].at;
    if ((int)n > have) n = (size_t)have;
    memcpy(b, card[f].d + fds[d].at, n);
    fds[d].at += (int)n;
    return (int)n;
}
int lap_file_write(int d, const void *b, size_t n) {
    if (fail_write) return -1;
    int f = fds[d].f - 1, end = fds[d].at + (int)n;
    if (end > card[f].cap) { card[f].cap = end * 2; card[f].d = realloc(card[f].d, (size_t)card[f].cap); }
    memcpy(card[f].d + fds[d].at, b, n);
    fds[d].at = end;
    if (end > card[f].n) card[f].n = end;
    return (int)n;
}
void lap_file_close(int d) { if (d >= 0) fds[d].f = 0; }
long lap_file_size(const char *n) { int f = find(n, false); return f < 0 ? -1 : card[f].n; }

const lap_app_t *lap_main(void);

/* ---- the player ------------------------------------------------------------ */
static uint32_t mind;                       /* his own dice */
static float u(void) { return cg_unit(&mind); }
static float gauss(void) { float s = 0; for (int i = 0; i < 6; i++) s += u(); return (s - 3) * 1.41f; }

typedef struct { char w[24]; int x, y, n; bool bright, solid; float weight; } word;
static word words[400];
static int nword;
/* what he has tried: a word that did nothing is left alone for a while */
static struct { char w[24]; float bored; } tried[160];
static int ntried;
static float *bored_of(const char *w) {
    for (int i = 0; i < ntried; i++) if (!strcmp(tried[i].w, w)) return &tried[i].bored;
    if (ntried == 160) ntried = 0;
    snprintf(tried[ntried].w, sizeof tried[0].w, "%s", w);
    tried[ntried].bored = 0;
    return &tried[ntried++].bored;
}

static void read_glass(void) {
    nword = 0;
    for (int y = 0; y < ROWS; y++)
        for (int x = 0; x < COLS;) {
            if (glass[y][x] == ' ') { x++; continue; }
            int e = x;                      /* a run of words up to two blanks */
            while (e < COLS && !(glass[y][e] == ' ' && (e + 1 >= COLS || glass[y][e + 1] == ' '))) e++;
            word *w = &words[nword];
            int n = e - x < 23 ? e - x : 23;
            for (int i = 0; i < n; i++) w->w[i] = (char)toupper((unsigned char)glass[y][x + i]);
            w->w[n] = 0;
            w->x = x; w->y = y; w->n = e - x;
            w->bright = ink[y][x] & 8;
            w->solid = ink[y][x] >> 4;
            if (nword < 399) nword++;
            x = e;
        }
}

typedef struct { const char *w; float at_home, home_again, calm, fight, dead; } wish;
/* what the words promise to somebody who knows no space games: docked for the first
   time, docked after a trip, flying in peace, under fire, shot down */
static const wish wishes[] = {
    {"LAUNCH", 10, 6, 0, 0, 0},   {"PLAY", 10, 6, 3, 0, 3},     {"START", 10, 6, 3, 0, 3},
    {"FLY", 8, 6, 5, 1, 3},       {"GO", 8, 6, 6, 1, 3},        {"LEAVE", 3, 1, 0, 0, 0},
    {"NEXT", 5, 5, 4, 0, 2},      {"CONTINUE", 5, 5, 4, 1, 8},  {"OK", 4, 4, 4, 1, 6},
    {"DOCK", 0, 0, 5, 1, 0},      {"LAND", 0, 0, 5, 1, 0},      {"STATION", 0, 0, 3, 1, 0},
    {"AUTOPILOT", 0, 0, 3, 0, 0}, {"AUTO", 1, 1, 2, 1, 0},      {"CRUISE", 0, 0, 2, 0, 0},
    {"BOOST", 0, 0, 2, 2, 0},     {"NAV", 0, 0, 2, 0, 0},       {"GALAXY", 1, 1, 2, 0, 0},
    {"MARKET", 2, 4, 0, 0, 0},    {"TRADE", 2, 7, 1, 0, 0},     {"SELL", 0, 7, 0, 0, 0},
    {"SELL ALL", 0, 9, 0, 0, 0},  {"BUY", 1, 2, 0, 0, 0},       {"REPAIR", 0, 3, 0, 0, 0},
    {"REFUEL", 0, 3, 0, 0, 0},    {"MISSION", 1, 2, 1, 0, 0},   {"ACCEPT", 2, 3, 2, 0, 0},
    {"FIRE", 0, 0, 2, 9, 0},      {"SHOOT", 0, 0, 2, 9, 0},     {"FIGHT", 0, 0, 1, 6, 0},      {"MISSILE", 0, 0, 1, 4, 0},   {"TARGET", 0, 0, 2, 3, 0},
    {"FOE", 0, 0, 1, 3, 0},       {"SCOOP", 0, 0, 3, 0, 0},     {"PLOT", 0, 0, 3, 0, 0},
    {"JUMP", 0, 0, 3, 0, 0},      {"REBUY", 0, 0, 0, 0, 6},     {"LAST SAVE", 0, 0, 0, 0, 4},
    {"AGAIN", 0, 0, 0, 0, 8},     {"BACK", 1, 1, 1, 2, 4},      {"CLOSE", 1, 1, 2, 3, 0},
    {"FLIGHT", 1, 1, 2, 1, 0},    {"ARCADE", 5, 3, 1, 0, 0},    {"TAKE", 0, 1, 3, 0, 2},
};

static bool keys_only, trace, aims;
static long after[4];
static float T;                             /* seconds since he opened it */
static float eyes_x, eyes_y;                /* where the finger steers from */
static struct { float at; int x, y; char w[24]; } plan;   /* the tap he has decided on */
static float watching, next_look, steer_until, sit_down, up_at;
static uint32_t before_tap;
static char last_word[24];
static float judge_at;
static int taps, wasted, told, why_before;

static uint32_t picture(void) {             /* did anything change? words only, not the numbers that tick */
    uint32_t h = 0;
    for (int y = 0; y < ROWS; y++) for (int x = 0; x < COLS; x++) if (isalpha((unsigned char)glass[y][x])) h = cg_hash(h ^ (uint32_t)(glass[y][x] + x * 131 + y * 7919 + (ink[y][x] << 20)));
    const game_player *p = &game_state()->player;       /* shots are dots, no words, but he sees them */
    return cg_hash(h ^ (p->firing | p->firing2 << 1 | p->missiles << 2));
}

static bool in_view(l3_vec p, float *x, float *y) {
    float z;
    return ui_project(p, x, y, &z) && *x > 1 && *y > 1 && *x < ui.dw - 1 && *y < ui.dh - 1;
}

/* the thing on the glass he steers for, dots from the middle; false: nothing to see */
static bool look_at(bool fight, float *dx, float *dy, l3_vec *where) {
    const game_view *v = game_state();
    float x, y, best = 1e9f;
    bool got = false;
#ifdef CG_GOAL_LIGHTS
    if (!fight && ui_goal_mark(&x, &y)) {   /* the blinking lights are what one flies at */
        game_goal g;
        game_next_goal(&g);
        *dx = x - ui.dw * .5f; *dy = y - ui.dh * .5f; *where = g.position;
        return true;
    }
#endif
    for (int i = 0; i < GAME_CONTACTS; i++) {
        const game_contact *c = &v->contacts[i];
        if (!c->active || !c->detectable || (fight && !c->hostile) || !in_view(c->position, &x, &y)) continue;
        if (!fight && c->range > 500) continue;
        float d = hypotf(x - ui.dw * .5f, y - ui.dh * .5f) + (fight ? 0 : 200);
        if (d < best) { best = d; *dx = x - ui.dw * .5f; *dy = y - ui.dh * .5f; *where = c->position; got = true; }
    }
    if (!fight && in_view(v->contents.station, &x, &y)) {
        *dx = x - ui.dw * .5f; *dy = y - ui.dh * .5f; *where = v->contents.station; got = true;
    }
    return got;
}

static const lap_app_t *app;
static bool pilot;                          /* "pilot": the same player in PILOT; old and new must then agree */
static void lift(void) { hand.down = false; }
static void do_tap(int cx, int cy) {        /* a poke: the poll sees it down and up again */
    int px = cx * CW + CW / 2, py = cy * CH + CH / 2;
    hand = (lap_touch_t){.down = true, .x = (int16_t)px, .y = (int16_t)py, .x0 = (int16_t)px, .y0 = (int16_t)py};
    touched = true;
    up_at = T + .12f;
}
static int key_for(int i) {                 /* keyboard only: he presses the letter the key shows */
    static const char k[] = {' ', 'b', 'j', 'g', 'u', 'k', 'l'};
    return k[i];
}

#ifdef CG_GOAL_LIGHTS
/* "one": a player with one finger on the big key and nothing else, whenever it is not
   busy. The whole round has to work with that alone: load, launch, jump, land, sell. */
static bool one_key, chooses, steers;       /* "rich" takes the load that pays most, "able" flies his own fights too */
static void one_finger(void) {
    static const char *const what[] = {"none", "BACK IN", "TRADE", "LAUNCH", "LIGHTS", "FIGHT", "CARGO", "MISSION", "JUMP", "LAND"};
    static float next, since;
    static int was = -1;
    const game_view *v = game_state();
    const game_player *p = &v->player;
    game_goal g = {0};
    if (T < .06f) { next = 2; since = 0; was = -1; }
    int now = v->jump != JUMP_IDLE ? 20 + v->jump : game_next_goal(&g) ? (int)g.kind : 0;
    if (trace && now != was) {
        l3_vec s = l3_sub(p->position, v->contents.station);
        printf("  %6.1f %-8s after %5.1f  at %.0f %.0f %.0f  speed %.0f  hull %.0f  %u cr  kills %u%s%s | %s\n", (double)T, now >= 20 ? "(jump)" : what[now],
               (double)(T - since), (double)s.x, (double)s.y, (double)s.z, (double)p->speed, (double)p->hull, (unsigned)p->credits, (unsigned)p->kills,
               p->mass_locked ? "  locked" : "", p->cruising ? "  cruise" : "", v->messages[0]);
        since = T;
    }
    was = now;
    float x, y, z;
    if (steers && (g.kind == GOAL_FIGHT || g.kind == GOAL_LAND) && !p->docking && !p->docked && v->jump == JUMP_IDLE) {      /* his finger leads the nose onto the enemy */
        const bool on = ui_project(g.kind == GOAL_FIGHT && v->selected == g.index && v->aim_valid ? v->aim_point : g.position, &x, &y, &z);
        float dx = on ? x - ui.dw * .5f : x > 0 ? 60 : -60, dy = on ? y - ui.dh * .5f : y > 0 ? -60 : 60;      /* off the glass: the arrow at the edge */
        const int16_t cx = (int16_t)(COLS / 2 * CW), cy = (int16_t)(ROWS / 4 * CH);
        hand = (lap_touch_t){.down = true, .x0 = cx, .y0 = cy, .x = (int16_t)(cx + cg_clamp(dx * .25f, -9, 9) * CW), .y = (int16_t)(cy + cg_clamp(dy * .16f, -6, 6) * CH)};
        touched = true;
        static float told;
        if (T < told) told = 0;
        if (trace && T > told + 3) { told = T; l3_vec s = l3_sub(p->position, v->contents.station); printf("         %.0f %.0f %.0f  speed %.0f  aim %.0f %.0f %s\n", (double)s.x, (double)s.y, (double)s.z, (double)p->speed, (double)dx, (double)dy, on ? "" : "off the glass"); }
        return;
    } else if (steers && hand.down) hand.down = false;
    if (T < next || ui.launch_t > 0 || ui.dock_t > 0) return;
    next = T + 1;
    if (chooses && g.kind == GOAL_TRADE) {
        const game_deal *o;
        int n = game_offers(&o), best = 0;
        for (int i = 1; i < n; i++) if (o[i].profit > o[best].profit) best = i;
        game_offer_pick(best);
        if (trace) for (int i = 0; i < n; i++) printf("         %s %-10s %.1f ly  law %d  +%d (danger %d)\n", i == best ? ">" : " ", v->systems[o[i].destination].name, (double)o[i].ly, v->systems[o[i].destination].government, o[i].profit, o[i].danger);
    }
    if (!ui_easy_busy()) { taps++; ui_easy_press(); }
}
#endif

static float held_x, held_y;                /* the drag, in cells */
static float sign_x = 1, sign_y = 1;        /* which way he believes the glass answers */
static float was_off, off_at;

static void think(float dt) {
    const game_view *v = game_state();
    const game_player *p = &v->player;
    if (up_at > 0 && T >= up_at) { lift(); up_at = 0; }
    if (T < sit_down) return;               /* reading */
    bool fight = false;
    float dx = 0, dy = 0;
    l3_vec where = {0};
    if (!p->docked && !p->dead)
        for (int i = 0; i < GAME_CONTACTS; i++)
            fight |= v->contacts[i].active && v->contacts[i].hostile && v->contacts[i].detectable && v->contacts[i].range < 700;
    /* did the last tap do anything? */
    if (judge_at > 0 && T > judge_at) {
        judge_at = 0;
        float *b = bored_of(last_word);
#ifdef CG_GOAL_LIGHTS
        if (ui.why_n != why_before) { told++; *b += 3; if (trace) printf("         told why: %s: %s\n", last_word, ui.why); }     /* it did nothing and said so */
        else
#endif
        if (picture() == before_tap) { wasted++; *b += 3; if (trace) printf("         nothing: %s  [jump %d dock %d panel %d auto %d fire %d said '%s']\n", last_word, v->jump, p->docking, v->panel, ui.autopilot, p->firing, v->messages[0]); }
        else {
            *b += .8f;
            if (!fight && !p->docked) watching = next_look = T + 3 + 5 * u();   /* something is happening: he watches it */
        }
    }
    for (int i = 0; i < ntried; i++) tried[i].bored *= expf(-dt / 40);
    if (plan.at > 0 && T >= plan.at) {      /* the finger arrives */
        before_tap = picture();
#ifdef CG_GOAL_LIGHTS
        why_before = ui.why_n;
#endif
        judge_at = T + 1.2f;
        snprintf(last_word, sizeof last_word, "%s", plan.w);
        if (trace) printf("  %6.1f tap %-22s\n", (double)T, plan.w);
        taps++;
        plan.at = 0;
        if (keys_only) {
            int k = -1;
            for (int i = 0; i < UI_KEYS; i++) if (ui_in(&ui.keys[i], plan.x, plan.y)) k = i;
            for (int i = 0; i < 4; i++) if (ui_in(&ui.tab_keys[i], plan.x, plan.y)) app->key(LAP_KEY_CHAR, (char)('1' + i));
            if (k >= 0) app->key(LAP_KEY_CHAR, (char)key_for(k));
#ifdef CG_GOAL_LIGHTS
            else if (ui_in(&ui.go_key, plan.x, plan.y)) app->key(LAP_KEY_ENTER, 0);
#endif
            else if (p->dead || v->panel != PANEL_NONE) do_tap(plan.x, plan.y);   /* pages: arrows and ENTER, counted as one */
        } else {
            do_tap(plan.x, plan.y);
            return;
        }
    }
    /* hands: steering, a drag held and corrected four times a second */
    if (hand.down && up_at > 0) return;
    bool flying = !p->docked && !p->dead && v->panel == PANEL_NONE && ui.launch_t <= 0 && v->jump == JUMP_IDLE;
    bool see = flying && look_at(fight, &dx, &dy, &where);
    if (!fight && T < watching) { if (hand.down) lift(); if (T < next_look) return; }   /* it flies by itself: he lets it */
    if (flying && plan.at <= 0 && (see || fight) && T > steer_until + 2) steer_until = T + (fight ? 8 : 2 + 3 * u());
    if (flying && T < steer_until && plan.at <= 0) {
        float off = hypotf(dx, dy);
        if (T > off_at) {                   /* it runs away from the finger: he turns his idea round */
            if (see && off > was_off + 6 && off > 12) { if (u() < .5f) sign_y = -sign_y; else sign_x = -sign_x; }
            was_off = off;
            off_at = T + 1.2f;
        }
        if (!see) { dx = 30; dy = 0; }      /* nothing there: round he goes, looking */
        float k = .12f + .03f * gauss();
        held_x += (cg_clamp(dx * k * sign_x, -9, 9) - held_x) * fminf(1, dt * 3);
        held_y += (cg_clamp(dy * k * sign_y * .66f, -6, 6) - held_y) * fminf(1, dt * 3);
        if (keys_only) {
            if (((int)(T * 20)) % 3 == 0 && fabsf(held_x) > .5f) app->key(LAP_KEY_CHAR, held_x > 0 ? 'd' : 'a');
        } else {
            if (!hand.down) {
                eyes_x = (COLS / 2 + 3 * gauss()) * CW; eyes_y = (ROWS / 3 + 3 * gauss()) * CH;
                hand = (lap_touch_t){.down = true, .x0 = (int16_t)eyes_x, .y0 = (int16_t)eyes_y, .x = (int16_t)eyes_x, .y = (int16_t)eyes_y};
                touched = true;
                held_x = held_y = 0;
            }
            hand.x = (int16_t)(eyes_x + held_x * CW);
            hand.y = (int16_t)(eyes_y + held_y * CH);
        }
    } else if (hand.down && !up_at) lift();
    if (T < next_look || plan.at > 0) return;
    if (flying && fight && T < steer_until && u() > .02f) return;   /* busy aiming */
    next_look = T + 1.4f + 1.6f * u();
    /* what to press: the words that promise what he wants */
    read_glass();
    static bool flown;
    if (T < 1) flown = false;
    flown |= flying;
    float total = 0;
    int pick = -1;
    /* he has only just got out: going home comes to mind bit by bit */
    static float out_since;
    if (!flying && p->docked) out_since = T;
    const float homesick = .15f + .85f * cg_clamp((T - out_since - 10) / 60, 0, 1);
    for (int i = 0; i < nword; i++) {
        word *w = &words[i];
        float s = 0;
        if (w->n > 22 || w->w[strlen(w->w) - 1] == '.') continue;    /* a sentence, no button */
        for (size_t k = 0; k < sizeof wishes / sizeof *wishes; k++) {
            const wish *q = &wishes[k];
            const char *at = strstr(w->w, q->w);
            size_t n = strlen(q->w);
            if (!at || (at > w->w && isalpha((unsigned char)at[-1])) || isalpha((unsigned char)at[n])) continue;
            float a = p->dead ? q->dead : p->docked ? (flown ? q->home_again : q->at_home) : fight ? q->fight : q->calm;
            if (!p->docked && (!strcmp(q->w, "DOCK") || !strcmp(q->w, "LAND"))) a *= homesick;
            if (a > s) s = a;
        }
        if (s <= 0) s = w->n >= 3 && isalpha((unsigned char)w->w[0]) ? .05f : 0;     /* curiosity */
        if (w->bright) s *= 1.5f;
        if (w->solid) s *= 1.5f;
        for (int k = 0; k < nword; k++)     /* a sentence on the glass names it */
            if (words[k].n > 14 && w->n >= 4 && strstr(words[k].w, w->w)) { s *= 1.6f; break; }
        s *= expf(-*bored_of(w->w));
        s = s * s;
        w->weight = s;
        total += s;
        if (u() * total < s) pick = i;
    }
    /* or what he sees out of the window, with a finger */
    float vx = dx, vy = dy;
    bool window = see && !keys_only && !fight;
    if (window) {
        float s = 2.5f * homesick * expf(-*bored_of("(the thing itself)"));
#ifdef CG_GOAL_LIGHTS
        float gx, gy;                       /* it blinks at him */
        if (ui_goal_mark(&gx, &gy)) { s = 6 * expf(-*bored_of("(the thing itself)")); vx = gx - ui.dw * .5f; vy = gy - ui.dh * .5f; }
#endif
        s = s * s;
        total += s;
        if (u() * total < s) pick = -2;
    }
    if (pick == -1 || total < .02f) {
        if (flying) steer_until = T + 2;
        return;
    }
    plan.at = T + .5f + .5f * u();
    if (pick == -2) {
        plan.x = ui.view.x + (int)((vx + ui.dw * .5f) / 2 + 1.0f * gauss());
        plan.y = ui.view.y + (int)((vy + ui.dh * .5f) / 3 + .8f * gauss());
        snprintf(plan.w, sizeof plan.w, "(the thing itself)");
    } else {
        plan.x = words[pick].x + words[pick].n / 2 + (int)lroundf(.9f * gauss());
        plan.y = words[pick].y + (int)lroundf(.6f * gauss());
        snprintf(plan.w, sizeof plan.w, "%s", words[pick].w);
    }
    plan.x = plan.x < 0 ? 0 : plan.x >= COLS ? COLS - 1 : plan.x;
    plan.y = plan.y < 0 ? 0 : plan.y >= ROWS ? ROWS - 1 : plan.y;
}

/* ---- ten minutes of it ------------------------------------------------------- */
enum { M_FLY, M_LAND, M_SALE, M_MONEY, M_KILL, M_DEATHS, M_TAPS, M_WASTED, M_TOLD, M_CREDITS, M_TRIPS, M_WINS, M_N };
static const char *const mname[M_N] = {"flying_s", "first_landing_s", "first_sale_s", "first_money_s", "first_win_s", "deaths",
                                       "taps", "taps_for_nothing", "taps_told_why", "credits_at_end", "landings", "wins"};
static int cmp(const void *a, const void *b) { float x = *(const float *)a, y = *(const float *)b; return (x > y) - (x < y); }

static bool fail_game_allocation;

void *carrier_test_calloc(size_t count, size_t size) {
    if (fail_game_allocation && count == 1 && size == sizeof(cg_state)) {
        fail_game_allocation = false;
        return NULL;
    }
    return calloc(count, size);
}

static void check_low_memory(void) {
    const lap_app_t *app = lap_main();
    const char notice[] = "There is not enough free memory.";
    fail_game_allocation = true;
    app->enter();
    assert(!fail_game_allocation && !game_state() && !ui.scene);
    app->draw();
    assert(!memcmp(&glass[2][1], notice, sizeof notice - 1));
    assert(!memcmp(&glass[5][1 + (COLS - 6) / 2], "EXIT", 4));
    assert(!app->touch(1, 3));
    assert(!app->key(LAP_KEY_CHAR, 'w') && !left_the_game);
    assert(app->touch(1, 4) && left_the_game);
    app->leave();
    assert(!game_state() && !ui.scene);

    fail_game_allocation = true;
    left_the_game = false;
    app->enter();
    assert(app->key(LAP_KEY_ENTER, 0) && left_the_game);
    app->leave();

    app->enter();
    assert(game_state());
    app->leave();
    app->enter();
    cg->v.player.credits = 43210;
    const bool old_mode = game_arcade();
    assert(tg_meet(NULL));
    fail_write = true;
    tg_update(.04f);
    fail_write = false;
    assert(!tg_state()->in && tg_state()->trouble && !cg->visiting && cg->v.player.credits == 43210);
    assert(tg_meet(NULL));
    tg_update(.04f);
    assert(tg_state()->in && cg->visiting);
    cg->v.player.credits = 1;
    game_set_arcade(!old_mode);
    tg_leave();
    tg_update(.04f);
    assert(!tg_state()->in && !cg->visiting && cg->v.player.credits == 43210 && game_arcade() == old_mode);
    app->leave();
    assert(!sockets);
    printf("PASS failed save and restored visit (%zu bytes)\n", sizeof(cg_state));
    puts("PASS low memory, touch EXIT, keyboard EXIT and successful re-entry");
}

int main(int argc, char **argv) {
    if (argc == 2 && !strcmp(argv[1], "low-memory")) {
        check_low_memory();
        return 0;
    }
    int seeds = argc > 1 ? atoi(argv[1]) : 20, first = 1;
    float look = 0;
    float secs = argc > 2 ? (float)atof(argv[2]) : 600;
    for (int i = 3; i < argc; i++) {
        keys_only |= !strcmp(argv[i], "keys");
        trace |= !strcmp(argv[i], "trace");
        aims |= !strcmp(argv[i], "aims");
        pilot |= !strcmp(argv[i], "pilot");
#ifdef CG_GOAL_LIGHTS
        steers |= !strcmp(argv[i], "able");
        chooses |= steers || !strcmp(argv[i], "rich");
        one_key |= chooses || !strcmp(argv[i], "one");
#endif
        if (!strncmp(argv[i], "look=", 5)) look = (float)atof(argv[i] + 5);     /* the words on the glass at that second */
        if (!strncmp(argv[i], "from=", 5)) first = atoi(argv[i] + 5);
    }
    static float all[M_N][400];
    app = lap_main();
    printf("seed"); for (int m = 0; m < M_N; m++) printf(",%s", mname[m]);
    puts(",last_word_from_the_game_before_each_death");
    for (int s = 0; s < seeds; s++) {
        for (int i = 0; i < 24; i++) card[i].name[0] = 0, card[i].n = 0;
        rng = (uint32_t)(s + first) * 7717u;
        mind = (uint32_t)(s + first) * 104729u;
        T = 0; now_ms = 1000; frames = 0; ntried = 0; touched = false; left_the_game = false;
        memset(&hand, 0, sizeof hand); memset(&plan, 0, sizeof plan);
        watching = next_look = steer_until = up_at = judge_at = was_off = off_at = 0; taps = wasted = told = 0;
        sit_down = 2 + 3 * u();             /* the first look at the first page */
        sign_x = 1; sign_y = u() < .5f ? 1 : -1;
        if (pilot) {                        /* somebody who flew before and stayed with PILOT */
            int d = lap_file_open("ui.cfg", "w");
            lap_file_write(d, "10000101110113P", 15);
            lap_file_close(d);
        }
        app->enter();
        const game_view *v = game_state();
        if (!v) { puts("no game"); return 1; }
        float m[M_N];
        for (int i = 0; i < M_N; i++) m[i] = -1;
        m[M_DEATHS] = m[M_TRIPS] = 0;
        uint32_t credits = v->player.credits, kills = v->player.kills;
        bool docked = v->player.docked, dead = false;
        int hold[GAME_GOODS];               /* a sale: something aboard is gone while in port */
        for (int i = 0; i < GAME_GOODS; i++) hold[i] = v->player.cargo[i];
        char why[400] = "";
        const float dt = .05f;
        while (T < secs) {
            T += dt; now_ms += 50;
            app->draw();
            frames++;
#ifdef CG_GOAL_LIGHTS
            if (one_key) one_finger(); else
#endif
            think(dt);
            if (look > 0 && T >= look && T < look + dt) for (int y = 0; y < ROWS; y++) printf("|%.*s|\n", COLS, glass[y]);
            if (left_the_game) {            /* he left by accident and opens it again */
                app->leave(); app->enter(); v = game_state(); left_the_game = false;
                docked = v->player.docked; credits = v->player.credits; kills = v->player.kills;
                lift();
            }
            const game_player *p = &v->player;
            if (aims && frames % 20 == 0 && !p->docked && v->jump == JUMP_IDLE)     /* whom the pirates are after */
                for (int i = 0; i < GAME_CONTACTS; i++)
                    if (v->contacts[i].active && v->contacts[i].role == ROLE_PIRATE && v->contacts[i].range < 1500) {
                        const int who = cg_encounter_enemy(i);
                        after[who == -1 ? 0 : who < 0 ? 1 : v->contacts[who].role == ROLE_POLICE ? 2 : 3]++;
                    }
            if (!p->docked && m[M_FLY] < 0 && ui.launch_t <= 0) m[M_FLY] = T;
            if (p->docked && !docked && !dead) { if (m[M_LAND] < 0) m[M_LAND] = T; m[M_TRIPS]++; if (trace) printf("  %6.1f LANDED\n", (double)T); }
            for (int i = 0; i < GAME_GOODS; i++) {
                if (p->docked && docked && p->cargo[i] < hold[i] && m[M_SALE] < 0) m[M_SALE] = T;
                hold[i] = p->cargo[i];
            }
#ifdef CG_GOAL_LIGHTS
            if (p->docked && m[M_SALE] < 0 && game_last_deal() && game_last_deal()->sold > 0) m[M_SALE] = T;
#endif
            if (p->credits > credits && m[M_MONEY] < 0 && !dead && !p->dead) m[M_MONEY] = T;
            if (p->kills > kills && m[M_KILL] < 0) m[M_KILL] = T;
            if (p->kills > kills && trace) printf("  %6.1f WON A FIGHT\n", (double)T);
            if (p->dead && !dead) {
                m[M_DEATHS]++;
                size_t n = strlen(why);
                snprintf(why + n, sizeof why - n, "%s%.0f: %.60s", n ? " / " : "", (double)T, v->message_count > 1 && strstr(v->messages[0], "Commander lost") ? v->messages[1] : v->messages[0]);
                if (trace) printf("  %6.1f DEAD: %s\n", (double)T, why);
            }
            docked = p->docked; dead = p->dead; credits = p->credits; kills = p->kills;
        }
        m[M_WINS] = (float)v->player.kills;
        m[M_TAPS] = (float)taps; m[M_WASTED] = (float)wasted; m[M_TOLD] = (float)told; m[M_CREDITS] = (float)v->player.credits;
        printf("%d", s + first);
        for (int i = 0; i < M_N; i++) { printf(",%.0f", (double)m[i]); all[i][s] = m[i]; }
        printf(",%s\n", why);
        fflush(stdout);
        app->leave();
    }
    puts("\nmeasure            reached     median    best    worst");
    for (int i = 0; i < M_N; i++) {
        int n = 0;
        static float got[400];
        for (int s = 0; s < seeds; s++) if (all[i][s] >= 0) got[n++] = all[i][s];
        qsort(got, (size_t)n, sizeof *got, cmp);
        printf("%-18s %3d of %-3d", mname[i], n, seeds);
        if (n) printf(" %8.0f %8.0f %8.0f", (double)got[n / 2], (double)got[0], (double)got[n - 1]);
        puts("");
    }
    if (aims) printf("pirate seconds within 1500 m: after him %ld, nobody %ld, police %ld, other ships %ld\n", after[0], after[1], after[2], after[3]);
    return 0;
}
