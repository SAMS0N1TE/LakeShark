/* The 3D scene: black space, grey metal hulls, colour only where it means
 * something - engines, lasers, stars, planets, fire. No HUD here (ui_view.c). */
#include "internal.h"
#include "art.h"
#include "ui.h"
#include "pic.h"
#include "room.h"

/* Materials past the shared six, made once per scene in this order. */
static int m_steel, m_gun, m_police, m_alien, m_rock, m_star[4], m_fire, m_flash, m_ring, m_moon;
static int m_hull, m_hull_dark, m_frame, m_bay_wall, m_bay_high, m_bay_deck, m_bay_floor, m_wall, m_deck, m_hazard;     /* the station inside */
static int m_plate, m_panel, m_ceil, m_trim, m_strip, m_neon, m_neon2, m_pane, m_glow;   /* on foot */
static int m_band[4];           /* the walls' lower band, a colour a room: teal, blue, amber, red */
static int m_seat, m_scr;       /* the cockpit: the pilot's seat, a screen's dark glass */
/* A function of its own on the stack: folded into its caller, its locals would lie under everything the caller calls. */
#define DEEP __attribute__((noinline))
static void hull_seams(const l3_mesh *m, const l3_xform *at, uint8_t ink, uint8_t rim);
enum { P_EARTH, P_DESERT, P_ICE, P_LAVA, P_BARREN, P_GAS, P_TYPES };
static l3_vec star_world[3][64];
static uint32_t prepared_seed;
static ui_blast blasts[UI_BLASTS];
void (*render_new_system)(uint32_t seed);
l3_vec render_shake;   /* degrees of yaw/pitch the screen side jolts the camera by */   /* the screen side's hook: bake sky and worlds */

void render_blast(l3_vec p, float size) {
    for (int i = 0; i < UI_BLASTS; i++)
        if (blasts[i].life <= 0) { blasts[i] = (ui_blast){p, 1, size}; return; }
}
void render_tick(float dt) {
    for (int i = 0; i < UI_BLASTS; i++)
        if (blasts[i].life > 0) blasts[i].life -= dt * .9f;
}

static int planet_type(const game_planet *p) {
    if (p->radius > 520) return P_GAS;
    return (int)(p->seed % 5);
}

static l3_scene *space_done;            /* the scene whose materials are in */
static void prepare(l3_scene *sc) {
    cg->scene = sc;
    cg->render_ready = true;
    l3_reserve(sc, 400, 3072, 3072);
    l3_clip(sc, .5f, 26000);
    l3_shadows(sc, false);
    l3_fog(sc, 0, 0, 0);
    l3_outline(sc, LAP_BLACK);
    l3_sky(sc, LAP_DOT_CLEAR, LAP_DOT_CLEAR);   /* ui_view paints space behind */
    if (sc != space_done) {          /* a scene keeps its materials: add them once (32 at most) */
        static const uint8_t engine[] = {12}, glass[] = {LAP_BLACK, LAP_BLUE, 12}, dark[] = {LAP_BLACK, 8},
                             slot[] = {LAP_BLACK}, lamp[] = {11};
        l3_material(sc, engine, 1, 0, L3_UNLIT | L3_GLOW);
        l3_material(sc, glass, 3, .9f, 0);
        l3_material(sc, dark, 2, 0, 0);
        l3_material(sc, L3_RAMP_GREY, 4, .5f, 0);
        l3_material(sc, slot, 1, 0, L3_UNLIT);
        l3_material(sc, lamp, 1, 0, L3_UNLIT | L3_GLOW);
        static const uint8_t steel[] = {LAP_BLACK, 8, LAP_WHITE, 15}, gun[] = {LAP_BLACK, 8, LAP_WHITE, 9},
                             police[] = {LAP_BLACK, 8, LAP_BLUE, 12}, alien[] = {LAP_BLACK, LAP_GREEN, 10},
                             rock[] = {LAP_BLACK, 8, LAP_YELLOW, LAP_WHITE};
        m_steel = l3_material(sc, steel, 4, .3f, 0);
        m_gun = l3_material(sc, gun, 4, .45f, 0);   /* pirates: steel with red glints */
        m_police = l3_material(sc, police, 4, .4f, 0);
        m_alien = l3_material(sc, alien, 3, .2f, 0);
        m_rock = l3_material(sc, rock, 4, 0, L3_GRAIN);
        static const uint8_t star_ink[4][1] = {{9}, {11}, {15}, {12}};
        for (int i = 0; i < 4; i++)
            m_star[i] = l3_material(sc, star_ink[i], 1, 0, L3_UNLIT | L3_GLOW);
        static const uint8_t fire[] = {11}, flash[] = {15}, ring[] = {LAP_BLACK, 8, LAP_YELLOW, LAP_WHITE};
        m_fire = l3_material(sc, fire, 1, 0, L3_UNLIT | L3_GLOW);
        m_flash = l3_material(sc, flash, 1, 0, L3_UNLIT);
        /* the station inside: panelled walls, a darker deck, hazard yellow, lit windows */
        static const uint8_t wall[] = {LAP_BLACK, 8, LAP_WHITE}, deck[] = {LAP_BLACK, 8, LAP_WHITE}, hazard[] = {LAP_BLACK, LAP_YELLOW, 11};
        m_wall = l3_material(sc, wall, 3, 0, 0);
        m_deck = l3_material(sc, deck, 3, .15f, 0);
        m_hazard = l3_material(sc, hazard, 3, .2f, 0);
        m_ring = l3_material(sc, ring, 4, .1f, 0);
        static const uint8_t moon[] = {LAP_BLACK, 8, LAP_WHITE};
        m_moon = l3_material(sc, moon, 3, 0, 0);
        space_done = sc;
    }
    for (int k = 0; k < 3; k++)
        for (int i = 0; i < 64; i++) {
            uint32_t r = cg_hash(0x51A7 + (uint32_t)(k * 64 + i));
            float y = cg_unit(&r) * 2 - 1, a = cg_unit(&r) * 2 * CG_PI, radius = 12000 + k * 2800;
            float h = sqrtf(fmaxf(0, 1 - y * y));
            cg->stars[k][i] = l3v(cosf(a) * h * radius, y * radius, sinf(a) * h * radius);
        }
    prepared_seed = 0;
}

/* The walk view's own inks. The six shared ones keep their places for art.h. */
static int w_steel, w_hazard, w_panel, b_wall, b_deck, b_shade, b_hazard, b_window, b_red, b_steel, b_panel;
static bool walk_ready;
void render_walk_forget(void) { walk_ready = false; room_close(); }
DEEP static void prepare_walk(void) {
    if (walk_ready) return;
    walk_ready = true;
    static const uint8_t engine[] = {12}, glass[] = {LAP_BLACK, LAP_BLUE, 12}, dark[] = {LAP_BLACK, 8},
                         slot[] = {LAP_BLACK}, lamp[] = {11};
    room_material(engine, 1, 0, true);
    room_material(glass, 3, .9f, false);
    room_material(dark, 2, 0, false);
    room_material(L3_RAMP_GREY, 4, .5f, false);
    room_material(slot, 1, 0, true);
    room_material(lamp, 1, 0, true);
    /* its own steel and hazard: space's names keep space's numbers */
    static const uint8_t steel[] = {LAP_BLACK, 8, LAP_WHITE, 15}, hazard[] = {LAP_BLACK, LAP_YELLOW, 11};
    /* everything takes the light in dither, from its own colour down to black: at one dot
       a cell that was speckle, at two it is a wall with a lamp on it */
    w_steel = room_material(steel, 4, .2f, false);
    static const uint8_t hull_panel[] = {LAP_BLACK, 8, LAP_WHITE};
    w_panel = room_material(hull_panel, 3, .2f, false);       /* the hull's dark panels, close by */
    w_hazard = room_material(hazard, 3, .1f, false);
    static const uint8_t band[4][3] = {{LAP_BLACK, LAP_CYAN, 14}, {LAP_BLACK, LAP_BLUE, 12}, {LAP_BLACK, LAP_YELLOW, 11}, {LAP_BLACK, LAP_RED, 9}};
    for (int k = 0; k < 4; k++) m_band[k] = room_material(band[k], 3, 0, false);
    static const uint8_t panel[] = {LAP_BLACK, 8, LAP_WHITE, 15}, ceil_in[] = {LAP_BLACK, 8, LAP_WHITE}, deck_in[] = {LAP_BLACK, 8, LAP_WHITE},
                         trim[] = {LAP_BLACK, 8, LAP_WHITE}, strip[] = {11}, neon_c[] = {14}, neon_m[] = {13},
                         pane[] = {LAP_BLACK, LAP_BLACK, LAP_BLACK, LAP_BLUE}, glow[] = {15};
    m_panel = room_material(panel, 4, 0, false);
    m_ceil = room_material(ceil_in, 3, 0, false);
    m_plate = room_material(deck_in, 3, .1f, false);
    m_trim = room_material(trim, 3, 0, false);
    m_glow = room_material(glow, 1, 0, true);
    m_strip = room_material(strip, 1, 0, true);
    m_neon = room_material(neon_c, 1, 0, true);
    m_neon2 = room_material(neon_m, 1, 0, true);
    m_pane = room_material(pane, 4, .15f, false);  /* black glass, blue only in its glint: lit or glossy it went sky blue or white */
    static const uint8_t seat_in[] = {LAP_BLACK, LAP_RED, 9}, scr_in[] = {LAP_BLUE};
    static const uint8_t frame_in[] = {8, LAP_WHITE, 15};
    static const uint8_t bay_in[] = {LAP_BLUE, 12, LAP_WHITE}, bdeck_in[] = {8, LAP_WHITE, 15};
    static const uint8_t hull_in[] = {8, LAP_WHITE, 15}, hdark_in[] = {LAP_BLACK, 8, LAP_WHITE};
    m_hull = room_material(hull_in, 3, 0, false);   /* your ship on its pad: never darker than the deck's shadow */
    m_hull_dark = room_material(hdark_in, 3, 0, false);
    m_bay_wall = room_material(bay_in, 3, 0, false);  /* the bay outside the glass: cold, and lit */
    static const uint8_t high_in[] = {8, LAP_BLUE, LAP_BLUE}, bfloor_in[] = {LAP_BLACK, 8, LAP_WHITE};
    m_bay_high = room_material(high_in, 3, 0, false);
    m_bay_floor = room_material(bfloor_in, 3, 0, false);      /* a deck darker than the hull that stands on it */
    m_bay_deck = room_material(bdeck_in, 3, 0, false);
    m_frame = room_material(frame_in, 3, 0, false);   /* door frames: the brightest thing on a wall, so you see where to go */
    m_seat = room_material(seat_in, 3, .1f, false);
    m_scr = room_material(scr_in, 1, 0, true);
    /* the bay as seen from the seat */
    static const uint8_t wall[] = {LAP_BLACK, 8, LAP_WHITE}, shade[] = {LAP_BLACK, LAP_BLACK, 8}, window[] = {12}, red[] = {9};
    b_wall = room_material(wall, 3, 0, false);
    b_deck = room_material(wall, 3, .15f, false);
    b_shade = room_material(shade, 3, 0, false);          /* the shadow under the hull */
    b_hazard = room_material(hazard, 3, .2f, false);
    b_window = room_material(window, 1, 0, true);
    b_red = room_material(red, 1, 0, true);
    b_steel = room_material(steel, 4, .3f, false);
    b_panel = room_material(wall, 3, .25f, false);
}

void cg_render_reset(void) {
    if (cg)
        cg->render_seed = 0;
}

/* A new system: the screen side bakes its sky and surfaces. */
static void system_materials(l3_scene *sc) {
    uint32_t seed = cg->v.systems[cg->v.system].seed;
    (void)sc;
    if (cg->render_seed == seed && prepared_seed == seed)
        return;
    cg->render_seed = prepared_seed = seed;
    if (render_new_system) render_new_system(seed);
}

int render_planet_kind(int i) {
    return i >= 0 && i < cg->v.contents.planet_count ? planet_type(&cg->v.contents.planets[i]) : -1;
}

static void station(l3_scene *sc) {
    const game_view *v = &cg->v;
    l3_quat q = l3_quat_euler(0, 0, v->station_angle);
    l3_xform t = l3_pose(v->contents.station, q, 40);
    l3_tag(sc, 240);
    l3_draw_mesh(sc, v->contents.station_kind ? art_mesh(ART_DODECA) : game_mesh(SH_STATION), &t, m_steel);
    /* the slot's guide lights: green while you may enter, chasing toward the opening */
    float k = fmodf(v->clock * 2, 4);
    for (int j = 0; j < 4; j++) {
        if ((int)k != j) continue;
        float z = -40.5f - (3 - j) * 6;
        for (int sd = -1; sd <= 1; sd += 2)
            l3_point(sc, l3_add(v->contents.station, l3_quat_rotate(q, l3v(sd * 22.f, 0, z))), 2, 10);
    }
    l3_tag(sc, 0);
}

static void stars(l3_scene *sc) {
    const game_player *p = &cg->v.player;
    for (int k = 0; k < 3; k++) {
        for (int i = 0; i < 64; i++)
            star_world[k][i] = l3_add(p->position, cg->stars[k][i]);
        for (int i = 0; i < 64; i += 1) {
            uint8_t ink = k == 0 ? 15 : k == 1 ? LAP_WHITE : 8;
            if (i % 11 == 0) ink = k ? 12 : 11;      /* a few coloured stars */
            l3_point(sc, star_world[k][i], k == 0 && i % 5 == 0 ? 2 : 1, ink);
        }
    }
}

static void dust(l3_scene *sc) {
    const game_player *p = &cg->v.player;
    if (p->speed < .3f && cg->v.jump == JUMP_IDLE)
        return;
    l3_vec f = cg_forward();
    /* Motes fixed in space, in a box that travels with the ship (each wraps to
       the far side as it is passed), so they stream by along the real line of
       flight and swing across the view in a turn: the eye reads both. Each is a
       short tick behind its point, longer with speed but never more than a few
       dots, and fainter with distance. */
    const float half = 70;
    float len = fminf(3.2f, p->speed * .025f) + (cg->v.jump == JUMP_CHARGE ? cg->v.jump_progress * (18 / GAME_JUMP_CHARGE_S) : 0);
    l3_vec drift = p->speed > 1 ? l3_scale(p->velocity, 1 / p->speed) : f;
    for (int i = 0; i < 56; i++) {
        uint32_t r = cg_hash((uint32_t)i * 977u + 13u);
        l3_vec seed = l3v(cg_unit(&r) * 2 * half, cg_unit(&r) * 2 * half, cg_unit(&r) * 2 * half);
        l3_vec rel = l3_sub(seed, p->position);
        rel.x = fmodf(rel.x, 2 * half); if (rel.x < -half) rel.x += 2 * half; else if (rel.x > half) rel.x -= 2 * half;
        rel.y = fmodf(rel.y, 2 * half); if (rel.y < -half) rel.y += 2 * half; else if (rel.y > half) rel.y -= 2 * half;
        rel.z = fmodf(rel.z, 2 * half); if (rel.z < -half) rel.z += 2 * half; else if (rel.z > half) rel.z -= 2 * half;
        float ahead = l3_dot(rel, f), far = cg_len(rel);
        if (ahead < 2 || far < 4) continue;            /* behind, or in the cockpit's face */
        l3_vec a = l3_add(p->position, rel);
        uint8_t ink = far < 25 ? LAP_WHITE : far < 50 ? 7 : 8;
        if (len < .4f) l3_point(sc, a, 1, ink);
        else l3_line(sc, a, l3_sub(a, l3_scale(drift, len)), ink);
    }
}

static void worlds(l3_scene *sc) {
    game_view *v = &cg->v;
    game_contents *o = &v->contents;
    l3_tag(sc, 241);
    l3_sphere(sc, o->star, o->star_radius, m_star[o->star_type & 3]);
    for (int i = 0; i < o->planet_count; i++) {
        game_planet *p = &o->planets[i];
        l3_tag(sc, 242 + i);
        float tilt = (float)(p->seed % 40) - 20;
        l3_sphere(sc, p->position, p->radius, AM_SLOT);   /* ui_planets.c paints the surface */
        l3_tag(sc, 0);                                     /* rings and moons are not repainted */
        if (p->rings) {
            l3_xform r = l3_pose(p->position, l3_quat_euler(0, 0, tilt), 1);
            l3_torus(sc, &r, p->radius * 1.5f, p->radius * .05f, m_ring);
            l3_torus(sc, &r, p->radius * 1.7f, p->radius * .03f, m_rock);
            l3_torus(sc, &r, p->radius * 1.85f, p->radius * .015f, m_ring);
        }
        if (p->moon) {
            float a = v->clock * .05f + (float)(p->seed % 100);
            l3_sphere(sc, l3_add(p->position, l3v(cosf(a) * p->radius * 2.4f, .25f * p->radius,
                                                  sinf(a) * p->radius * 2.4f)),
                      p->radius * .18f, m_moon);
        }
    }
    l3_tag(sc, 0);
    {   /* the belt: the game's own rocks, so what you shoot is what you see */
        l3_vec pp = v->player.position;
        for (int i = 0; i < 18; i++) {
            const game_asteroid *a = &v->asteroids[i];
            if (!a->active) continue;
            float d = cg_len(l3_sub(a->position, pp));
            if (d > 2600) continue;
            if (d > 1000) { l3_point(sc, a->position, 1, 8); continue; }
            l3_tag(sc, 220 + i);
            l3_xform t = l3_pose(a->position, l3_quat_euler(i * 23 + v->clock * 6, i * 17, i * 9 + v->clock * 3), a->radius);
            l3_draw_mesh(sc, game_mesh((game_class)(SH_ROCK1 + i % 3)), &t, m_rock);
        }
        l3_tag(sc, 0);
    }
    station(sc);
}

/* Half the widest span of a hull, in its own units: where the wingtip lights sit. */
static float wingspan(int cls) {
    static float span[SH_COUNT];
    if (cls < 0 || cls >= SH_COUNT) return 1;
    if (span[cls] == 0) {
        const l3_mesh *m = game_mesh((game_class)cls);
        span[cls] = .5f;
        for (int k = 0; m && k < m->nv; k++) span[cls] = fmaxf(span[cls], fabsf(m->v[k].x));
    }
    return span[cls];
}

static int hull_mat(const game_contact *c) {
    if (c->ship_class == SH_DRONE) return m_alien;
    if (c->role == ROLE_POLICE) return m_police;
    if (c->role == ROLE_PIRATE) return m_gun;
    return m_steel;
}

static void ships(l3_scene *sc) {
    game_view *v = &cg->v;
    game_player *p = &v->player;
    for (int i = 0; i < GAME_CONTACTS; i++) {
        game_contact *c = &v->contacts[i];
        if (!c->active)
            continue;
        float distance = cg_len(l3_sub(c->position, p->position));
        l3_tag(sc, i + 1);
        const game_ship_stats *st = game_ship(c->ship_class);
        float r = st ? st->radius : 10;
        if (distance > 900 * fmaxf(1, ui.zoom)) {   /* far: a point, amber when targeted; the smart zoom draws it whole further out */
            l3_point(sc, c->position, i == v->selected ? 2 : 1, i == v->selected ? HUD_HI : LAP_WHITE);
            continue;
        }
        if (c->jump_out > 0) {          /* leaving: a white-blue flash swallows it */
            float k = c->jump_out;
            l3_sphere(sc, c->position, r * (.6f + (1.2f - k) * 1.5f), k > .5f ? m_flash : m_star[3]);
            l3_vec fwd = l3_quat_rotate(c->attitude, l3v(0, 0, -1));
            l3_line(sc, c->position, l3_add(c->position, l3_scale(fwd, r * 8 * (1.2f - k))), 12);
            if (k < .4f) continue;
        }
        l3_xform t = l3_pose(c->position, c->attitude, r * .5f);
        l3_draw_mesh(sc, game_mesh(c->ship_class), &t, hull_mat(c));
        /* hurt ships trail smoke and spit sparks */
        if (st && st->hull > 0 && c->hull < st->hull * .45f && distance < 600) {
            l3_vec back = l3_quat_rotate(c->attitude, l3v(0, 0, 1));
            for (int k = 0; k < 7; k++) {
                uint32_t h = cg_hash((uint32_t)i * 131u + (uint32_t)k + (uint32_t)(v->clock * 10));
                l3_vec at = l3_add(c->position, l3_scale(back, r * (.4f + k * .45f)));
                at = l3_add(at, l3v(((h & 255) / 255.f - .5f) * r * .4f, ((h >> 8 & 255) / 255.f - .5f) * r * .4f, 0));
                l3_point(sc, at, k < 2 ? 2 : 1, k == 0 && (h >> 16) % 3 == 0 ? 11 : k < 3 ? LAP_WHITE : 8);
            }
        }
        /* nav lights on the wingtips, red to port, green to starboard, blinking out of step */
        if (distance < 420) {
            float span = wingspan(c->ship_class) * r * .5f;
            bool on = fmodf(v->clock + i * .37f, 1.2f) < .25f;
            if (on) {
                l3_point(sc, l3_add(c->position, l3_quat_rotate(c->attitude, l3v(-span, 0, 0))), 2, 9);
                l3_point(sc, l3_add(c->position, l3_quat_rotate(c->attitude, l3v(span, 0, 0))), 2, 10);
            }
        }
        /* exhaust: a short streak behind, longer the faster it flies */
        if (c->speed > 1 && distance < 600) {
            l3_vec back = l3_quat_rotate(c->attitude, l3v(0, 0, 1));
            l3_vec e = l3_add(c->position, l3_scale(back, r * .55f));
            l3_line(sc, e, l3_add(e, l3_scale(back, r * .3f + c->speed * .15f)), 12);
        }
    }
    l3_tag(sc, 0);
}

static void effects(l3_scene *sc) {
    game_player *p = &cg->v.player;
    for (int i = 0; i < CG_CANS; i++)
        if (cg->cans[i].life > 0) {
            l3_xform t = l3_pose(cg->cans[i].p, l3_quat_euler(cg->v.clock * 40 + i * 50, 35, cg->v.clock * 25), 2.2f);
            l3_draw_mesh(sc, art_mesh(ART_CANISTER), &t, m_steel);
        }
    for (int i = 0; i < CG_BEAMS; i++)
        if (cg->beams[i].life > 0 && !cg->beams[i].player) {
            cg_beam *b = &cg->beams[i];
            l3_line(sc, b->a, b->b, 9);
            l3_line(sc, l3_add(b->a, l3v(.2f, .1f, 0)), l3_add(b->b, l3v(.2f, .1f, 0)), 15);
        }
    for (int i = 0; i < CG_MISSILES; i++)
        if (cg->missiles[i].life > 0) {
            cg_missile *m = &cg->missiles[i];
            l3_vec d = l3_norm(m->v);
            l3_quat q = l3_quat_axis(l3_norm(l3_cross(l3v(0, 0, -1), d)),
                                     acosf(cg_clamp(-d.z, -1, 1)) / CG_RAD);
            l3_xform t = l3_pose(m->p, q, 2.5f);
            l3_draw_mesh(sc, art_mesh(ART_MISSILE), &t, m_steel);
            l3_line(sc, m->p, l3_sub(m->p, l3_scale(d, 18)), 11);
            l3_line(sc, l3_sub(m->p, l3_scale(d, 18)), l3_sub(m->p, l3_scale(d, 34)), 8);
        }
    for (int i = 0; i < GAME_PROJECTILES; i++) {     /* rattle tracers and the like */
        const game_projectile *q = &cg->v.projectiles[i];
        if (q->life <= 0) continue;
        if (q->kind == WEAPON_RATTLE) {
            l3_vec tail = l3_sub(q->position, l3_scale(q->velocity, .025f));
            l3_line(sc, q->position, tail, q->player ? 11 : 9);
        } else
            l3_point(sc, q->position, 2, q->player ? 15 : 9);
    }
    for (int i = 0; i < CG_DEBRIS; i++)
        if (cg->debris[i].life > 0) {
            cg_debris *d = &cg->debris[i];
            uint8_t ink = d->life > .8f ? 15 : d->life > .5f ? 11 : d->life > .25f ? 9 : LAP_RED;
            l3_line(sc, d->p, l3_sub(d->p, l3_scale(d->v, .04f)), ink);
        }
    for (int i = 0; i < UI_BLASTS; i++) {
        const ui_blast *b = &blasts[i];
        if (b->life <= 0) continue;
        float k = 1 - b->life;             /* 0 at the bang, 1 when gone */
        float s = b->size;
        uint32_t seed = (uint32_t)(b->p.x * 13.f) ^ (uint32_t)(b->p.z * 7.f);
        /* a white flash, then a ball of fire grains: white at the heart, yellow, red at the edge */
        if (k < .1f) l3_sphere(sc, b->p, s * (.3f + k * 5), m_flash);
        if (k < .7f) {
            float ball = s * (.35f + 1.6f * sqrtf(k));
            for (int e = 0; e < 70; e++) {
                uint32_t h = cg_hash(seed * 31u + (uint32_t)e * 2246822519u);
                l3_vec dir = l3_norm(l3v((h & 255) / 127.5f - 1, (h >> 8 & 255) / 127.5f - 1, (h >> 16 & 255) / 127.5f - 1));
                float r = (h >> 24) / 255.f;
                r = r * r;                                   /* most grains near the middle */
                float heat = (1 - r) * (1 - k * 1.3f);
                uint8_t ink = heat > .6f ? 15 : heat > .38f ? 11 : heat > .18f ? 9 : LAP_RED;
                if (heat < .05f && (e & 1)) continue;
                l3_point(sc, l3_add(b->p, l3_scale(dir, ball * r)), heat > .4f ? 3 : 2, ink);
            }
        }
        /* the shockwave: a thin blue ring racing out */
        if (k < .6f) {
            l3_xform ring = l3_pose(b->p, l3_quat_euler((float)(seed % 180), 70, (float)(seed % 90)), 1);
            l3_torus(sc, &ring, s * (.6f + k * 7), s * .04f, m_star[3]);
        }
        /* embers drifting out, cooling from white to red */
        for (int e = 0; e < 26; e++) {
            uint32_t h = cg_hash(seed + (uint32_t)e * 2654435761u);
            l3_vec dir = l3_norm(l3v((h & 255) / 127.5f - 1, (h >> 8 & 255) / 127.5f - 1, (h >> 16 & 255) / 127.5f - 1));
            float reach = s * (.5f + 4.5f * k) * (.5f + (h >> 24) / 255.f);
            uint8_t ink = k < .3f ? 15 : k < .55f ? 11 : k < .8f ? 9 : LAP_RED;
            l3_point(sc, l3_add(b->p, l3_scale(dir, reach)), k < .5f ? 2 : 1, ink);
        }
    }
    (void)p;
}

/* The view's field of view: the smart zoom (ui_zoom_update) narrows it. */
float ui_fov(void) {
    return 2 * atanf(tanf(UI_FOV * CG_RAD * .5f) / fmaxf(1, ui.zoom)) / CG_RAD;
}

/* Your drive seen from the chase camera, which sits behind and above: engines read as
   white-hot nozzles in blue halos with short flickering flames, and the exhaust they
   leave hangs in space as puffs that cool from white through blue to grey. One long
   line pointing back at the camera (3 hull lengths behind) used to project as a stick
   across the bottom of the view; the flames stay short, and a puff is only ever a dot. */
#define PUFFS 120
static struct { l3_vec at, vel; float age, life; } puffs[PUFFS];
static int puffs_n, puffs_head;
static uint32_t puffs_ms;
static float puffs_owed;

static float hull_rear(int cls) {       /* how far the hull reaches behind its centre, mesh units */
    static float rear[SH_COUNT];
    if (cls < 0 || cls >= SH_COUNT) return 1;
    if (rear[cls] == 0) {
        const l3_mesh *m = game_mesh((game_class)cls);
        rear[cls] = .5f;
        for (int k = 0; m && k < m->nv; k++) rear[cls] = fmaxf(rear[cls], m->v[k].z);
    }
    return rear[cls];
}

/* In space on lap3d's scene, in the bay (no scene) on the room's picture. */
static void flame_dot(l3_scene *sc, l3_vec p, float size, uint8_t ink) { if (sc) l3_point(sc, p, size, ink); else room_point(p, fmaxf(1, size), ink); }
static void flame_line(l3_scene *sc, l3_vec a, l3_vec b, uint8_t ink) { if (sc) l3_line(sc, a, b, ink); else room_line(a, b, ink | ROOM_AIR | ROOM_WIDE); }
/* `where` keeps the bay's puffs and space's apart: a switch starts the wake over */
static void drive_flame(l3_scene *sc, l3_vec position, l3_quat attitude, float mr, float heat, int where) {
    static int last_where = -1;
    if (where != last_where) { puffs_n = 0; puffs_owed = 0; last_where = where; }
    const uint32_t now = lap_millis();
    const float dt = puffs_n ? fminf(.1f, (now - puffs_ms) / 1000.f) : 0;
    puffs_ms = now;
    const int cls = game_player_class();
    const l3_vec nose = l3_quat_rotate(attitude, l3v(0, 0, -1));       /* the hull's, not the trailing camera's */
    const l3_vec side = l3_quat_rotate(attitude, l3v(1, 0, 0)), lift = l3_quat_rotate(attitude, l3v(0, 1, 0));
    const l3_vec back = l3_scale(nose, -1);
    /* two engines a fifth of the way out along the wings, at the back of the hull (pose scale mr / 2) */
    const float out = fminf(wingspan(cls) * mr * .5f * .2f, mr * .35f);
    /* just behind the hull: any further in and the deck hides them from a camera above */
    const l3_vec rear = l3_add(position, l3_scale(back, hull_rear(cls) * mr * .5f * 1.1f + mr * .05f));
    const l3_vec noz[2] = {l3_add(rear, l3_scale(side, -out)), l3_add(rear, l3_scale(side, out))};

    /* puffs: born at a nozzle, blown backwards, slowing and spreading as they cool */
    if (heat > .02f) {
        puffs_owed += dt * (30 + heat * 80);
        for (; puffs_owed >= 1; puffs_owed -= 1) {
            uint32_t h = cg_hash(now * 2654435761u + (uint32_t)puffs_head * 40503u);
            const float spill = where == 1 ? 2.6f : 1;     /* in the bay the wake spreads out across the deck */
            float jx = ((h & 255) / 255.f - .5f) * mr * .16f * spill, jy = ((h >> 8 & 255) / 255.f - .5f) * mr * .16f * spill;
            int k = puffs_head;
            puffs_head = (puffs_head + 1) % PUFFS;
            if (puffs_n < PUFFS) puffs_n++;
            puffs[k].at = l3_add(noz[h >> 24 & 1], l3_add(l3_scale(side, jx), l3_scale(lift, jy)));
            puffs[k].vel = l3_add(l3_scale(back, mr * (.9f + heat * 1.6f)), l3_add(l3_scale(side, jx * 3), l3_scale(lift, jy * 3)));
            puffs[k].age = 0;
            puffs[k].life = .6f + (h >> 16 & 255) / 255.f * .7f;
        }
    } else puffs_owed = 0;
    for (int i = 0; i < puffs_n; i++) {
        if (puffs[i].age >= puffs[i].life) continue;
        puffs[i].age += dt;
        puffs[i].at = l3_add(puffs[i].at, l3_scale(puffs[i].vel, dt));
        puffs[i].vel = l3_scale(puffs[i].vel, 1 - fminf(1, dt * 1.8f));
        float a = puffs[i].age / puffs[i].life;
        if (a >= 1 || l3_dot(l3_sub(puffs[i].at, render_eye), render_fwd) < mr * .6f) continue;
        uint8_t ink = a < .1f ? 15 : a < .25f ? 14 : a < .5f ? 12 : a < .78f ? LAP_BLUE : 8;
        flame_dot(sc, puffs[i].at, a < .15f ? 3 : a < .45f ? 2 : 1, ink);
    }

    if (heat <= .02f) return;
    const float zmin = mr * .9f;
    for (int e = 0; e < 2; e++) {
        const l3_vec n = noz[e];
        const float flick = .82f + .12f * sinf(now * .043f + e * 2.1f) + .1f * sinf(now * .127f + e * 0.7f);
        const float len = mr * (.18f + heat * .5f) * flick;
        const float zt = l3_dot(l3_sub(n, render_eye), render_fwd);
        /* the nozzle's halo: light blue round deep blue. Points keep their dots against
           later points; lines drawn later win over both. */
        if (sc) flame_dot(sc, n, 3 + heat * 2 * flick, 12);
        flame_dot(sc, n, 4 + heat * 3 * flick, LAP_BLUE);
        if (!sc) flame_dot(sc, n, 3 + heat * 2 * flick, 12);       /* there the last one lies on top */
        /* the flame: six blue tongues fanned round a white core, the core drawn last
           so the white-hot root shows through */
        for (int s = 6; s >= 0; s--) {
            float ang = s * (2 * CG_PI / 6) + e, r = s ? .3f : 0;
            float ox = cosf(ang) * r, oy = sinf(ang) * r;
            l3_vec root = l3_add(n, l3_add(l3_scale(side, ox * mr * .25f), l3_scale(lift, oy * mr * .25f)));
            float l = len * (s ? .55f + .2f * sinf(now * .09f + s * 1.7f + e) : 1);
            l3_vec dir = l3_norm(l3_add(back, l3_add(l3_scale(side, ox * .6f), l3_scale(lift, oy * .6f))));
            l3_vec tip = l3_add(root, l3_scale(dir, l));
            float ze = l3_dot(l3_sub(tip, render_eye), render_fwd);     /* never reach back to the camera */
            if (ze < zmin && zt > zmin) tip = l3_add(root, l3_scale(l3_sub(tip, root), (zt - zmin) / (zt - ze)));
            l3_vec a = l3_add(root, l3_scale(l3_sub(tip, root), .4f));
            flame_line(sc, root, a, s ? 14 : 15);
            flame_line(sc, a, tip, s ? LAP_BLUE : 12);
        }
        flame_dot(sc, n, 1 + heat * flick, 15);       /* overdrawn by nothing after it */
    }
}

/* Where mount m's muzzle sits on your hull, for shots seen from the chase camera:
   the pair under the canopy at the wing roots, the second pair higher and further in. */
l3_vec render_muzzle(int m) {
    const game_player *p = &game_state()->player;
    const game_ship_stats *me = game_player_ship();
    const float mr = me ? me->radius : 10, span = wingspan(game_player_class()) * mr * .5f;
    const l3_vec nose = l3_quat_rotate(p->attitude, l3v(0, 0, -1));
    const l3_vec side = l3_quat_rotate(p->attitude, l3v(1, 0, 0)), lift = l3_quat_rotate(p->attitude, l3v(0, 1, 0));
    const float s = (m & 1) ? 1 : -1, out = m < 2 ? .38f : .22f, up = m < 2 ? -.06f : .1f;
    return l3_add(p->position, l3_add(l3_scale(side, s * span * out), l3_add(l3_scale(lift, up * mr), l3_scale(nose, mr * .3f))));
}

static void plume(l3_scene *sc, const game_player *p, float mr) {
    const float th = fmaxf(0, p->throttle), boost = p->boost_left > 0 || p->cruising ? 1 : 0;
    drive_flame(sc, p->position, p->attitude, mr, fminf(1.4f, th + boost * .5f), 0);
}

/* Docked, W runs the drive up on the pad and TAB kicks it hard, just for show:
   each press holds it a moment; it spools up quickly and dies away slowly. */
static uint32_t bay_burn_until;
static bool bay_burn_boost;
static float bay_heat;
void render_bay_burn(bool boost) {
    const uint32_t now = lap_millis(), until = now + (boost ? 900 : 350);
    if (boost) bay_burn_boost = true;
    else if (now >= bay_burn_until) bay_burn_boost = false;    /* a W after the kick has died: back to a plain burn */
    if ((int32_t)(until - bay_burn_until) > 0) bay_burn_until = until;
}

/* Where the view looks from: the cockpit, or (render_view 1) a chase camera
   behind and above the ship that shows its own hull. The screen side projects
   every mark through the same eye and basis (ui_project). */
int render_view;
float render_cam_yaw, render_cam_pitch;
static l3_quat trail;               /* the chase camera's lagging attitude */
static uint32_t trail_ms;
static bool trailing;
l3_vec render_eye, render_fwd = {0, 0, -1}, render_up = {0, 1, 0};

void game_render(l3_scene *sc) {
    if (!cg || !sc)
        return;
    if (cg->scene != sc || !cg->render_ready)
        prepare(sc);
    system_materials(sc);
    game_view *v = &cg->v;
    game_player *p = &v->player;
    /* The sun lights from the star. */
    l3_vec sun = l3_norm(l3_sub(p->position, v->contents.star));
    l3_sun(sc, sun, .95f, .27f);
    l3_fog(sc, 0, 0, 0);                         /* the hangar and the slot fog their insides; space does not */
    l3_lamp(sc, 1, l3v(0, 0, 0), 0, 1);
    l3_lamp(sc, 0, p->position, .55f, 700);    /* the ship's floodlight: shows the near side */
    l3_quat look = l3_quat_mul(p->attitude, l3_quat_euler(render_shake.x, render_shake.y, 0));
    const game_ship_stats *me = game_player_ship();
    const float mr = me ? me->radius : 10;
    render_fwd = l3_quat_rotate(look, l3v(0, 0, -1));
    render_up = l3_quat_rotate(look, l3v(0, 1, 0));
    render_eye = p->position;
    if (render_view == 1) {             /* chase: behind and above, tipped down so the hull sits low in the view */
        /* The camera trails the ship's turns by a third of a second, so a roll or a
           turn shows as the hull banking and swinging; a big jump (launch, arrival)
           snaps it back behind. */
        const uint32_t now = lap_millis();
        const float tdt = trailing ? fminf(.25f, (now - trail_ms) / 1000.f) : 0;
        trail_ms = now;
        const l3_vec tf = l3_quat_rotate(trail, l3v(0, 0, -1));
        if (!trailing || l3_dot(tf, render_fwd) < .3f) trail = look;
        else trail = l3_quat_slerp(trail, look, 1 - expf(-tdt / .33f));
        trailing = true;
        l3_vec f = l3_quat_rotate(trail, l3v(0, 0, -1)), u = l3_quat_rotate(trail, l3v(0, 1, 0));
        /* from higher up than level flight would: the top of a hull is what tells it from another */
        render_eye = l3_add(p->position, l3_add(l3_scale(f, -mr * 2.7f), l3_scale(u, mr * 1.85f)));
        render_fwd = l3_norm(l3_sub(l3_scale(f, 1), l3_scale(u, .30f)));
        render_up = l3_norm(l3_sub(u, l3_scale(render_fwd, l3_dot(u, render_fwd))));
        if (render_cam_yaw != 0 || render_cam_pitch != 0) {     /* swung round: the same distance, looking at the ship */
            l3_quat o = l3_quat_mul(trail, l3_quat_euler(render_cam_yaw, render_cam_pitch, 0));
            render_eye = l3_add(p->position, l3_quat_rotate(o, l3v(0, mr * 1.15f, mr * 3.2f)));
            render_fwd = l3_norm(l3_sub(l3_add(p->position, l3_scale(u, mr * .25f)), render_eye));
            render_up = l3_norm(l3_sub(u, l3_scale(render_fwd, l3_dot(u, render_fwd))));
        }
    } else trailing = false;
    if (render_view == 1) {     /* one light on your hull, from ahead and high on the left: it falls off across the plates */
        const l3_vec right = l3_cross(render_fwd, render_up);
        l3_lamp(sc, 0, l3_add(p->position, l3_add(l3_scale(right, -mr * 1.5f), l3_add(l3_scale(render_up, mr * 1.7f), l3_scale(render_fwd, mr * .5f)))), .62f, mr * 4.4f);
        const float heat = fminf(1.3f, fmaxf(0, p->throttle) + (p->boost_left > 0 || p->cruising ? .5f : 0));
        const l3_vec tail = l3_quat_rotate(p->attitude, l3v(0, .1f, 1));
        l3_lamp(sc, 1, l3_add(p->position, l3_scale(tail, mr * .95f)), heat * .5f, mr * 1.5f);   /* the drive on its own metal */
    }
    l3_camera(sc, render_eye, l3_add(render_eye, render_fwd), ui_fov());
    l3_camera_up(sc, render_up);
    l3_outline(sc, PIC_EDGE);
    l3_begin(sc);
    stars(sc);
    if (v->jump != JUMP_TUNNEL) {
        dust(sc);
        worlds(sc);
        ships(sc);
        if (render_view == 1) {         /* your own hull, with its drive lit by the throttle */
            l3_xform t = l3_pose(p->position, p->attitude, mr * .5f);
            l3_tag(sc, PIC_HULL);
            l3_draw_mesh(sc, game_mesh(game_player_class()), &t, m_steel);
            l3_tag(sc, 0);
            plume(sc, p, mr);
        } else puffs_n = 0;
        if (render_extra) render_extra(sc);
        effects(sc);
    }
    l3_end(sc);
    pic_edges(sc, 8, LAP_WHITE);
}

/* The hangar's boxes never move: the first frame collects them into one
   mesh, later frames draw it. As traced boxes (shapes looked at over every
   dot they might cover) the bay took the Nano 400 ms a frame. */
#define HANGAR_BOXES 96
#define HANGAR_TUBES 6
#define TUBE_SIDES 10
#define PAD_SIDES 40
static l3_vec hg_v[HANGAR_BOXES * 8 + HANGAR_TUBES * TUBE_SIDES * 2 + PAD_SIDES];
static uint16_t hg_idx[HANGAR_BOXES * 36 + HANGAR_TUBES * (TUBE_SIDES * 2 - 2) * 2 * 3 + (PAD_SIDES - 2) * 3];
static uint8_t hg_mats[HANGAR_BOXES * 12 + HANGAR_TUBES * (TUBE_SIDES * 2 - 2) * 2 + PAD_SIDES - 2];
static l3_mesh hg_mesh = {hg_v, hg_idx, hg_mats, 0, 0};

static void box_at(l3_scene *sc, float x, float y, float z, float hx, float hy, float hz, int mat) {
    l3_xform t = l3_pose(l3v(x, y, z), l3_quat_euler(0, 0, 0), 1);
    l3_box(sc, &t, l3v(hx, hy, hz), mat);
}
static void hg_tri(int a, int b, int c, int mat) {
    uint16_t *t = &hg_idx[hg_mesh.ntri * 3];
    t[0] = (uint16_t)a; t[1] = (uint16_t)b; t[2] = (uint16_t)c;
    hg_mats[hg_mesh.ntri++] = (uint8_t)mat;
}
static void hg_box(float x, float y, float z, float hx, float hy, float hz, int mat) {
    /* corners by bit: 1 = +x, 2 = +y, 4 = +z; faces counter-clockwise from outside */
    static const uint8_t face[6][4] = {{0, 4, 6, 2}, {1, 3, 7, 5}, {0, 1, 5, 4}, {2, 6, 7, 3}, {0, 2, 3, 1}, {4, 5, 7, 6}};
    const int nv = hg_mesh.nv;
    if (nv + 8 > HANGAR_BOXES * 8) return;
    for (int k = 0; k < 8; k++) hg_v[nv + k] = l3v(x + (k & 1 ? hx : -hx), y + (k & 2 ? hy : -hy), z + (k & 4 ? hz : -hz));
    for (int f = 0; f < 6; f++) { const uint8_t *q = face[f]; hg_tri(nv + q[0], nv + q[1], nv + q[2], mat); hg_tri(nv + q[0], nv + q[2], nv + q[3], mat); }
    hg_mesh.nv = nv + 8;
}
static void hg_tube(l3_vec a, l3_vec b, float r, int mat) {        /* after the boxes */
    const l3_vec along = l3_norm(l3_sub(b, a)), u = l3_norm(l3_cross(along, fabsf(along.y) < .9f ? l3v(0, 1, 0) : l3v(1, 0, 0))), v = l3_cross(along, u);
    const int nv = hg_mesh.nv;
    for (int k = 0; k < TUBE_SIDES; k++) {
        const float t = k * 2 * CG_PI / TUBE_SIDES;
        const l3_vec out = l3_add(l3_scale(u, r * cosf(t)), l3_scale(v, r * sinf(t)));
        hg_v[nv + k] = l3_add(a, out); hg_v[nv + TUBE_SIDES + k] = l3_add(b, out);
    }
    for (int k = 0; k < TUBE_SIDES; k++) {
        const int n = (k + 1) % TUBE_SIDES, p = nv + TUBE_SIDES;
        hg_tri(nv + k, nv + n, p + n, mat); hg_tri(nv + k, p + n, p + k, mat);
        if (k > 1) { hg_tri(p, p + k - 1, p + k, mat); hg_tri(nv, nv + k, nv + k - 1, mat); }
    }
    hg_mesh.nv = nv + TUBE_SIDES * 2;
}

int walk_drawn;                 /* faces that show in the last walk picture */

/* Your hull seen close, in the bay or on foot: its AM_DARK panels drawn in a
   lighter hull grey. Built for far-off ships, black-and-grey panels made the
   belly and flanks one dark mass with only the canopy showing. */
#define HULL_TRIS 4096
static uint8_t hull_mats[HULL_TRIS];
static l3_mesh hull_close;
static const l3_mesh *hull_from;
static int hull_panel = -1;
static bool hull_cold;
/* The player's hull as drawn: half its size each way, and its middle, in mesh units. */
void render_hull_shape(l3_vec *half, l3_vec *middle) {
    const l3_mesh *m = game_mesh(game_player_class());
    *half = *middle = l3v(0, 0, 0);
    if (!m || !m->nv) return;
    l3_vec lo = m->v[0], hi = m->v[0];
    for (int i = 1; i < m->nv; i++) {
        const l3_vec v = m->v[i];
        lo = l3v(fminf(lo.x, v.x), fminf(lo.y, v.y), fminf(lo.z, v.z));
        hi = l3v(fmaxf(hi.x, v.x), fmaxf(hi.y, v.y), fmaxf(hi.z, v.z));
    }
    *half = l3_scale(l3_sub(hi, lo), .5f);
    *middle = l3_scale(l3_add(hi, lo), .5f);
}
static const l3_mesh *hull_up_close(const l3_mesh *m, int panel, bool cold) {
    if (!m || !m->mats || m->ntri > HULL_TRIS) return m;
    if (hull_from != m || hull_panel != panel || hull_cold != cold) {
        for (int i = 0; i < m->ntri; i++) hull_mats[i] = m->mats[i] == AM_DARK ? (uint8_t)panel : cold && m->mats[i] == AM_ENGINE ? AM_DARK : m->mats[i];     /* parked: the drives are out */
        hull_close = *m;
        hull_close.mats = hull_mats;
        hull_from = m;
        hull_panel = panel;
        hull_cold = cold;
    }
    return &hull_close;
}

/* The hull's plates: a line along every edge where two of its faces meet at an angle,
   lifted a hair off the metal. Found once a hull. */
/* `rim`: the ink of the edges that stand against the background from where you are, 0 for none. */
static void hull_seams(const l3_mesh *m, const l3_xform *at, uint8_t ink, uint8_t rim) {   /* after room_end */
    static const l3_mesh *from;
    static uint16_t seam[96][2];
    static l3_vec lift[96], face[96][2];
    static int seams;
    if (!m) return;
    if (from != m) {
        from = m;
        seams = 0;
        for (int i = 0; i < m->ntri; i++)
            for (int j = i + 1; j < m->ntri && seams < 96; j++) {
                uint16_t e[2];
                int n = 0;
                for (int a = 0; a < 3 && n < 2; a++)
                    for (int b = 0; b < 3; b++) {
                        const uint16_t p = m->idx[i * 3 + a], q = m->idx[j * 3 + b];
                        if (p == q || cg_len(l3_sub(m->v[p], m->v[q])) < 1e-4f) { e[n++] = p; break; }
                    }
                if (n < 2) continue;
                l3_vec f[2];
                for (int k = 0; k < 2; k++) {
                    const uint16_t *t = &m->idx[(k ? j : i) * 3];
                    f[k] = l3_norm(l3_cross(l3_sub(m->v[t[1]], m->v[t[0]]), l3_sub(m->v[t[2]], m->v[t[0]])));
                }
                if (l3_dot(f[0], f[1]) > .985f) continue;       /* one flat plate in two halves */
                seam[seams][0] = e[0]; seam[seams][1] = e[1];
                face[seams][0] = f[0]; face[seams][1] = f[1];
                lift[seams++] = l3_scale(l3_norm(l3_add(f[0], f[1])), .012f);
            }
    }
    for (int i = 0; i < seams; i++) {
        const l3_vec a = l3_apply(at, l3_add(m->v[seam[i][0]], lift[i])), b = l3_apply(at, l3_add(m->v[seam[i][1]], lift[i]));
        uint8_t with = ink;
        if (rim) {
            const l3_vec o = l3_apply(at, l3v(0, 0, 0)), to = l3_sub(render_eye, l3_scale(l3_add(a, b), .5f));
            const bool one = l3_dot(l3_sub(l3_apply(at, face[i][0]), o), to) > 0, two = l3_dot(l3_sub(l3_apply(at, face[i][1]), o), to) > 0;
            if (one != two) with = rim;
        }
        room_line(a, b, with);
    }
}

/* She stands with her nose to the big door, a little low on her front leg, and the
   ramp comes down under it: walking away and turning round you see her face and back. */
#define HULL_REST 7.f
static l3_xform hull_on_pad(const walk_hull *h) {
    return l3_pose(l3v(-h->mesh.x, h->mesh.y + h->half_length * sinf(HULL_REST * CG_RAD), -h->mesh.z), l3_quat_euler(180, -HULL_REST, 0), h->scale);
}

/* The layout as one mesh, rebuilt when it changes. Boxes are shapes traced
   per dot over all they might cover, and a room's floor, ceiling and walls
   each cover most of the glass: as boxes they took the Nano 190 ms a frame.
   As triangles they are rasterised once. */
#define WALK_PARTS (WALK_BOXES * 4)     /* each box, and the strips and windows dressed on walls */
static l3_vec walk_v[WALK_PARTS * 8];
static uint16_t walk_idx[WALK_PARTS * 36];
static uint8_t walk_mats[WALK_PARTS * 12];
static walk_box walk_built[WALK_BOXES];
static int walk_built_n = -1;
static l3_mesh walk_mesh = {walk_v, walk_idx, walk_mats, 0, 0};
/* the furniture, in its own mesh so it alone casts the sun's shadows (the
   ceiling would shade the whole room). Its own corners: every mesh works out all it is given */
#define WALK_PROPS (WALK_BOXES)
static l3_vec walk_pv[WALK_PROPS * 8];
static uint16_t walk_pidx[WALK_PROPS * 36];
static uint8_t walk_pmats[WALK_PROPS * 12];
static l3_mesh walk_props = {walk_pv, walk_pidx, walk_pmats, 0, 0};
static bool walk_casts(int kind) {
    return kind == WB_SEAT || kind == WB_CONSOLE || kind == WB_CRATE || kind == WB_TABLE || kind == WB_BUNK ||
           kind == WB_ENGINE || kind == WB_PIPE || kind == WB_CLAMP || kind == WB_RIB;
}
/* windows on space aboard: where their stars go (x on the room side) */
#define WALK_PANES 12
static struct { l3_vec c; float face_x, half_y, half_z; } walk_pane[WALK_PANES];
static int walk_panes;

static bool walk_aboard;
static int walk_mat(const walk_box *x, int i) {
    if (!walk_aboard && x->kind == WB_WALL) return m_bay_wall;
    if (!walk_aboard && x->kind == WB_FLOOR) return m_bay_floor;
    switch (x->kind) {
    case WB_FLOOR: case WB_RAMP: case WB_PAD: return m_plate;
    case WB_CEILING: return m_ceil;
    case WB_RIB: case WB_DOOR: case WB_TABLE: return m_trim;
    case WB_SEAT: case WB_CONSOLE: return AM_DARK;
    case WB_CLAMP: case WB_HAZARD: case WB_PIPE: return w_hazard;
    case WB_WINDOW: return m_pane;      /* dark glass, stars drawn on it */
    case WB_LIGHT: return m_glow;
    case WB_CRATE: return (i * 7) % 3 ? m_trim : w_hazard;
    case WB_ENGINE: return w_steel;
    default: return m_panel;            /* walls and ceilings */
    }
}

/* Rebuilt when the layout or the eye changes (standing still keeps the
   engine's static cache): only boxes in front of the eye and inside a cone
   wider than the view, nearest first so the depth test turns the walls
   behind away before they are shaded, and only the faces turned to the eye. */
static l3_vec walk_eye_built;
static float walk_yaw_built, walk_pitch_built;

/* One box into a mesh: its corners, and the faces turned to the eye. A
   caster keeps all six: the sun's pass needs the faces it sees. */
static l3_vec walk_ahead;                /* where you look, for what cannot be seen */
static void walk_part_in(l3_vec c, l3_vec half, int mat, l3_vec eye, bool cast) {
    l3_mesh *m = cast ? &walk_props : &walk_mesh;
    l3_vec *v = cast ? walk_pv : walk_v;
    uint16_t *idx = cast ? walk_pidx : walk_idx;
    uint8_t *mats = cast ? walk_pmats : walk_mats;
    int nv = m->nv, nt = m->ntri;
    if (nv + 8 > (cast ? WALK_PROPS : WALK_PARTS) * 8 || nt + 12 > (cast ? WALK_PROPS : WALK_PARTS) * 12) return;
    if (!cast) {        /* outside a cone of 66 degrees round the look: nothing of it is on the glass */
        const l3_vec d = l3_sub(c, eye);
        const float on = l3_dot(d, walk_ahead), off = sqrtf(fmaxf(0, l3_dot(d, d) - on * on));
        const float slack = off * .4067f - on * .9135f;
        if (slack > 0 && slack * slack > l3_dot(half, half)) return;
    }
    /* corners by bit: 1 = +x, 2 = +y, 4 = +z; faces counter-clockwise from outside */
    static const uint8_t face[6][4] = {{0, 4, 6, 2}, {1, 3, 7, 5}, {0, 1, 5, 4}, {2, 6, 7, 3}, {0, 2, 3, 1}, {4, 5, 7, 6}};
    const bool shows[6] = {eye.x < c.x - half.x, eye.x > c.x + half.x, eye.y < c.y - half.y,
                           eye.y > c.y + half.y, eye.z < c.z - half.z, eye.z > c.z + half.z};
    int at[8] = {-1, -1, -1, -1, -1, -1, -1, -1};
    for (int f = 0; f < 6; f++) {
        if (!cast && !shows[f]) continue;
        const uint8_t *q = face[f];
        for (int k = 0; k < 4; k++)
            if (at[q[k]] < 0) {
                at[q[k]] = nv;
                v[nv++] = l3v(c.x + (q[k] & 1 ? half.x : -half.x), c.y + (q[k] & 2 ? half.y : -half.y), c.z + (q[k] & 4 ? half.z : -half.z));
            }
        uint16_t *t = &idx[nt * 3];
        t[0] = (uint16_t)at[q[0]]; t[1] = (uint16_t)at[q[1]]; t[2] = (uint16_t)at[q[2]];
        t[3] = (uint16_t)at[q[0]]; t[4] = (uint16_t)at[q[2]]; t[5] = (uint16_t)at[q[3]];
        mats[nt] = mats[nt + 1] = (uint8_t)mat;
        nt += 2;
    }
    m->nv = nv;
    m->ntri = nt;
}
/* Every flat face drawn anew each picture (the cockpit's struts, the bay outside), as one
   mesh: as a command each, a third of the picture's time went into keeping their books. */
#define FACES 512
static l3_vec face_v[FACES * 4];
static uint16_t face_i[FACES * 6];
static uint8_t face_m[FACES * 2];
static l3_mesh faces = {face_v, face_i, face_m, 0, 0};
static void quad(l3_vec a, l3_vec b, l3_vec c, l3_vec d, int mat) {
    if (faces.nv + 4 > FACES * 4) return;
    const l3_vec e = walk_eye_built;
    if (l3_dot(l3_sub(a, e), walk_ahead) < .06f && l3_dot(l3_sub(b, e), walk_ahead) < .06f && l3_dot(l3_sub(c, e), walk_ahead) < .06f && l3_dot(l3_sub(d, e), walk_ahead) < .06f) return;
    const bool turn = l3_dot(l3_cross(l3_sub(b, a), l3_sub(c, a)), l3_sub(a, e)) >= 0;     /* seen from behind: the other way round */
    const int n = faces.nv, t = faces.ntri;
    face_v[n] = a; face_v[n + 1] = turn ? d : b; face_v[n + 2] = c; face_v[n + 3] = turn ? b : d;
    static const uint8_t k[6] = {0, 1, 2, 0, 2, 3};
    for (int i = 0; i < 6; i++) face_i[t * 3 + i] = (uint16_t)(n + k[i]);
    face_m[t] = face_m[t + 1] = (uint8_t)mat;
    faces.nv = n + 4;
    faces.ntri = t + 2;
}
static void walk_part(l3_vec c, l3_vec half, int mat, l3_vec eye) { walk_part_in(c, half, mat, eye, false); }

/* The cockpit, front room aboard: walk.c's boxes stay the solid layout, these
   are what you see. F is the nose end of the glass, z grows toward the door, 2.9 m on. */
static bool ck_on;
static float ck_F, ck_hw;
#define CK_W 1.5f       /* half its width: a tight room, the corridor behind it is twice that */
static bool in_cockpit(const walk_box *x) {
    return ck_on && (x->kind == WB_SEAT || x->kind == WB_CONSOLE || x->kind == WB_WINDOW) && x->c.z < ck_F + 3.2f;
}
/* its edges, drawn as one-dot lines once the picture is in */
#define CK_EDGES 700
static struct { l3_vec a, b; uint8_t ink; } ck_edges[CK_EDGES];
static int ck_nedges, ck_medges;    /* all of them, and those the mesh put in */
static void ck_edge(l3_vec a, l3_vec b, uint8_t ink) {
    if (ck_nedges < CK_EDGES) { ck_edges[ck_nedges].a = a; ck_edges[ck_nedges].b = b; ck_edges[ck_nedges++].ink = ink; }
}
static void ck_part(l3_vec c, l3_vec h, int mat, l3_vec eye, bool cast) {
    walk_part_in(c, h, mat, eye, cast);
    l3_vec k[8];
    for (int j = 0; j < 8; j++)
        k[j] = l3v(c.x + (j & 1 ? h.x : -h.x), c.y + (j & 2 ? h.y : -h.y), c.z + (j & 4 ? h.z : -h.z));
    for (int j = 0; j < 8; j++)
        for (int axis = 1; axis <= 4; axis <<= 1)
            if (!(j & axis)) ck_edge(k[j], k[j | axis], LAP_BLACK);
}
DEEP static void cockpit_mesh(l3_vec eye) {
    ck_nedges = 0;
    const float F = ck_F, S = F + 1.2f;
    /* the pilot's seat on its step: a deep shell with side bolsters, seen from behind */
    ck_part(l3v(0, .05f, S), l3v(.52f, .05f, .42f), m_trim, eye, false);
    ck_part(l3v(0, .25f, S), l3v(.1f, .16f, .1f), AM_DARK, eye, false);
    ck_part(l3v(0, .46f, S), l3v(.25f, .07f, .26f), m_seat, eye, true);
    ck_part(l3v(0, .76f, S + .24f), l3v(.21f, .26f, .06f), m_frame, eye, true);
    ck_part(l3v(0, .74f, S + .31f), l3v(.05f, .24f, .015f), AM_DARK, eye, false);
    ck_part(l3v(0, 1.12f, S + .24f), l3v(.12f, .08f, .05f), m_seat, eye, false);
    for (int s = -1; s <= 1; s += 2) {
        ck_part(l3v(s * .24f, .74f, S + .18f), l3v(.04f, .26f, .12f), m_seat, eye, true);       /* bolsters */
        ck_part(l3v(s * .24f, 1.005f, S + .18f), l3v(.04f, .012f, .12f), m_band[2], eye, false);     /* the disc's light on their tops */
        ck_part(l3v(s * .34f, .68f, S - .08f), l3v(.05f, .035f, .24f), m_trim, eye, false);
        ck_part(l3v(s * .3f, .7f, S - .08f), l3v(.012f, .02f, .24f), m_band[2], eye, false);
        ck_part(l3v(s * (CK_W - .19f), .36f, F + 1.75f), l3v(.18f, .36f, .55f), m_trim, eye, true);      /* the side consoles */
        ck_part(l3v(s * (CK_W - .37f), .7f, F + 1.75f), l3v(.02f, .02f, .55f), m_band[2], eye, false);   /* their lit edge */
    }
    ck_part(l3v(0, 2.3f, F + 1.95f), l3v(.5f, .05f, .22f), m_trim, eye, false);       /* the switches overhead */
    ck_medges = ck_nedges;
}

DEEP static void walk_mesh_build(const walk_box *b, int n, l3_vec eye, float yaw, float pitch, bool aboard) {
    if (n == walk_built_n && !memcmp(walk_built, b, (size_t)n * sizeof *b) && !memcmp(&eye, &walk_eye_built, sizeof eye) &&
        yaw == walk_yaw_built && pitch == walk_pitch_built)
        return;
    if (n > WALK_BOXES) n = WALK_BOXES;
    const float yr = yaw * CG_RAD, pr = pitch * CG_RAD;
    const l3_vec fwd = l3v(sinf(yr) * cosf(pr), sinf(pr), -cosf(yr) * cosf(pr));
    const float cone = 66 * CG_RAD;
    static int order[WALK_BOXES];           /* draw() runs on the board's own small stack: nothing large lives on it */
    static float key[WALK_BOXES];
    int m = 0;
    for (int i = 0; i < n; i++) {
        const walk_box *x = &b[i];
        /* the eye's distance to the box (0 inside it) */
        float dx = fmaxf(0, fabsf(eye.x - x->c.x) - x->half.x), dy = fmaxf(0, fabsf(eye.y - x->c.y) - x->half.y),
              dz = fmaxf(0, fabsf(eye.z - x->c.z) - x->half.z);
        float gap = sqrtf(dx * dx + dy * dy + dz * dz);
        const l3_vec d = l3_sub(x->c, eye);
        const float r = sqrtf(l3_dot(x->half, x->half)), dist = sqrtf(l3_dot(d, d));
        if (dist > r) {
            const float ahead = l3_dot(d, fwd);
            if (ahead < -r) continue;
            const float spread = cone + asinf(r / dist);   /* the cone, widened by the box's own size */
            if (spread < CG_PI && ahead / dist < cosf(spread)) continue;
        }
        int j = m++;
        while (j > 0 && key[j - 1] > gap) { key[j] = key[j - 1]; order[j] = order[j - 1]; j--; }
        key[j] = gap;
        order[j] = i;
    }
    walk_mesh.nv = walk_mesh.ntri = walk_props.nv = walk_props.ntri = 0;
    walk_ahead = fwd;
    walk_panes = 0;
    float side = 0, zmin = 1e9f, zmax = -1e9f;      /* the ship's outer walls, for windows; its length, for room colours */
    for (int i = 0; i < n; i++) {
        if (aboard && b[i].kind == WB_WALL && b[i].half.z > b[i].half.x) side = fmaxf(side, fabsf(b[i].c.x));
        if (b[i].kind == WB_FLOOR) { zmin = fminf(zmin, b[i].c.z - b[i].half.z); zmax = fmaxf(zmax, b[i].c.z + b[i].half.z); }
    }
    ck_on = aboard && side > 1;
    ck_F = zmin - 2.9f;                 /* the corridor's deck starts at the cockpit's door */
    if (ck_on) zmin -= 3;               /* the room colours count from the nose */
    ck_hw = side - .1f;
    if (ck_on) cockpit_mesh(eye);
    for (int o = 0; o < m; o++) {
        const int i = order[o];
        const walk_box *x = &b[i];
        if (in_cockpit(x)) continue;    /* drawn as the cockpit instead */
        if (x->kind == WB_DOOR && x->half.y > 1) continue;  /* the bay's big door: bay_front draws it */
        walk_part_in(x->c, x->half, walk_mat(x, i), eye, walk_casts(x->kind));
        if (x->kind == WB_CEILING) {        /* light panels down the length, three rows on a wide ceiling */
            const bool along_z = x->half.z >= x->half.x;
            const float run = along_z ? x->half.z : x->half.x, wide = along_z ? x->half.x : x->half.z;
            const int rows = wide > 6 ? 0 : 1;       /* the bay has its lamp bars */
            const float y = x->c.y - x->half.y - .02f;
            const float deep = aboard ? .06f : .2f;
            for (float u = -run + (aboard ? .9f : 3); u < run; u += aboard ? 1.3f : 6)     /* beams, always as far apart: they shrink with distance */
                walk_part(along_z ? l3v(x->c.x, y - deep, x->c.z + u) : l3v(x->c.x + u, y - deep, x->c.z),
                          along_z ? l3v(x->half.x, deep, deep) : l3v(deep, deep, x->half.z), AM_DARK, eye);
            for (int r = 0; r < rows; r++) {
                const float across = 0;
                for (float u = -run + 1.55f; u <= run - .5f; u += 1.3f) {      /* between two beams */
                    const l3_vec c = along_z ? l3v(x->c.x + across, y, x->c.z + u) : l3v(x->c.x + u, y, x->c.z + across);
                    walk_part(c, along_z ? l3v(.08f, .02f, .34f) : l3v(.34f, .02f, .08f), m_glow, eye);     /* a line of lamps running away from you */
                }
            }
            continue;
        }
        if (x->kind == WB_DOOR) {           /* the frame's two posts under its header */
            if (x->half.y > 1) continue;
            const bool across = x->half.x > x->half.z;
            const float w = across ? x->half.x : x->half.z, d = (across ? x->half.z : x->half.x) + .02f, h = (x->c.y - x->half.y) / 2;
            for (int s = -1; s <= 1; s += 2)
                walk_part(across ? l3v(x->c.x + s * (w - .05f), h, x->c.z) : l3v(x->c.x, h, x->c.z + s * (w - .05f)),
                          across ? l3v(.07f, h, d) : l3v(d, h, .07f), m_frame, eye);
            walk_part(l3v(x->c.x, h * 2 + .04f, x->c.z), across ? l3v(w, .05f, d) : l3v(d, .05f, w), m_frame, eye);
            continue;
        }
        if ((x->kind == WB_CRATE || x->kind == WB_CONSOLE || x->kind == WB_TABLE || x->kind == WB_ENGINE || x->kind == WB_CLAMP) &&
            x->c.y - x->half.y < .06f)      /* a dark foot: what stands on the deck stands on it */
            walk_part(l3v(x->c.x, .012f, x->c.z), l3v(x->half.x + .08f, .012f, x->half.z + .08f), AM_SLOT, eye);
        if (x->kind == WB_CRATE)            /* its lid, a hand wider than the box */
            walk_part(l3v(x->c.x, x->c.y + x->half.y - .05f, x->c.z), l3v(x->half.x + .03f, .05f, x->half.z + .03f), m_frame, eye);
        if (x->kind == WB_RAMP && aboard) { /* the hatch down: a dark opening in an amber frame */
            const float hx = x->half.x, hz = x->half.z;
            walk_part(l3v(x->c.x, .006f, x->c.z), l3v(hx, .006f, hz), AM_SLOT, eye);
            for (int s = -1; s <= 1; s += 2) {
                walk_part(l3v(x->c.x + s * hx, .02f, x->c.z), l3v(.07f, .02f, hz + .07f), w_hazard, eye);
                walk_part(l3v(x->c.x, .02f, x->c.z + s * hz), l3v(hx, .02f, .07f), w_hazard, eye);
                walk_part(l3v(x->c.x + s * .26f, 1.25f, zmax - .28f), l3v(.04f, 1.2f, .04f), w_hazard, eye);   /* the ladder on the end wall */
            }
            for (int k = 0; k < 7; k++) walk_part(l3v(x->c.x, .3f + k * .32f, zmax - .28f), l3v(.24f, .03f, .03f), w_hazard, eye);
            continue;
        }
        if (x->kind != WB_WALL) continue;
        /* dress the walls: neon where they meet the deck, a band of light up
           high, and windows in the hull's own sides */
        const bool along_z = x->half.z >= x->half.x;
        const float run = along_z ? x->half.z : x->half.x;
        if (run < .6f) continue;
        const float base = x->c.y - x->half.y;
        const l3_vec thick = along_z ? l3v(x->half.x + .025f, 0, 0) : l3v(0, 0, x->half.z + .025f);
        const l3_vec len = along_z ? l3v(0, 0, run) : l3v(run, 0, 0);
        {   /* a coloured band to waist height: cockpit teal, corridor blue, hold amber, engines red; the hangar teal */
            const float f = zmax > zmin ? (x->c.z - zmin) / (zmax - zmin) : 0;
            const int room = !aboard ? 0 : f < .28f ? 0 : f < .42f ? 1 : f < .78f ? 2 : 3;
            const l3_vec bt = along_z ? l3v(x->half.x + .012f, 0, 0) : l3v(0, 0, x->half.z + .012f);
            const float h = fminf(.36f, x->half.y);
            walk_part(l3v(x->c.x, base + h, x->c.z), l3_add(l3_add(bt, len), l3v(0, h, 0)), m_band[room], eye);
        }
        walk_part(l3v(x->c.x, base + .07f, x->c.z), l3_add(l3_add(thick, len), l3v(0, .035f, 0)), m_neon, eye);
        if (aboard && along_z && side > 0 && fabsf(x->c.x) > side - .3f)      /* the hull's ribs, one under every beam */
            for (float u = -run + .7f; u < run; u += 1.3f)
                if (fabsf(u) > 2.5f)         /* not across the window */
                    walk_part(l3v(x->c.x, 1.2f, x->c.z + u), l3v(x->half.x + .11f, 1.2f, .07f), m_trim, eye);
        if (aboard && along_z && side > 0 && fabsf(x->c.x) > side - .3f && run > 1.4f && walk_panes < WALK_PANES) {
            const float hz = fminf(run - .5f, 2.4f);
            /* glass set back in a deep frame: head, sill and jambs stand 15 cm out
               of the wall, so the pane reads as an opening, not a picture on it */
            const float fx = x->half.x + .15f;
            walk_part(l3v(x->c.x, 1.45f, x->c.z), l3v(x->half.x + .02f, .42f, hz), m_pane, eye);
            walk_part(l3v(x->c.x, 1.91f, x->c.z), l3v(fx, .05f, hz + .1f), m_trim, eye);
            walk_part(l3v(x->c.x, .99f, x->c.z), l3v(fx + .04f, .05f, hz + .12f), m_trim, eye);
            walk_part(l3v(x->c.x, 1.45f, x->c.z - hz - .05f), l3v(fx, .42f, .05f), m_trim, eye);
            walk_part(l3v(x->c.x, 1.45f, x->c.z + hz + .05f), l3v(fx, .42f, .05f), m_trim, eye);
            walk_pane[walk_panes].c = l3v(x->c.x, 1.45f, x->c.z);
            walk_pane[walk_panes].face_x = x->c.x + (x->c.x > 0 ? -1 : 1) * (x->half.x + .03f);
            walk_pane[walk_panes].half_y = .38f;
            walk_pane[walk_panes].half_z = hz - .05f;
            walk_panes++;
        }
    }
    memcpy(walk_built, b, (size_t)n * sizeof *b);
    walk_built_n = n;
    walk_eye_built = eye;
    walk_yaw_built = yaw;
    walk_pitch_built = pitch;
}

/* What a window shows: stars far outside, each traced from your eye through the
   glass, so they slide behind the frame as you walk and turn, as real distant
   stars do (drawn on the pane they looked painted on). c/h are the glass's centre
   and half sizes, `thin` the axis it faces along. A faint glint crosses the glass. */
static l3_vec ck_bay;           /* the bay round the ship: half width, height, half length */
DEEP static void window_view(l3_vec eye, const float c[3], const float h[3], int thin, float t) {
    const float e[3] = {eye.x, eye.y, eye.z};
    const float side = e[thin] > c[thin] ? 1 : -1;            /* the room's side of the glass */
    const float face = c[thin] + side * (h[thin] + .025f);
    const float gap = face - e[thin];
    if (gap * side >= 0) return;                               /* behind the glass: nothing to see */
    const int u = thin == 0 ? 1 : 0, v = thin == 2 ? 1 : 2;   /* the glass's two in-plane axes */
    if (thin != 1 && ck_bay.x > 0) {    /* docked: the bay's wall goes by outside, its foot, catwalk and ribs */
        const int up = 1, along = thin == 0 ? 2 : 0;
        const float wall = -side * (thin == 0 ? ck_bay.x : ck_bay.z), k = gap / (wall - e[thin]);
        const float lo = c[up] - h[up] * .96f, hi = c[up] + h[up] * .96f, l = c[along] - h[along] * .94f, q = c[along] + h[along] * .94f;
        const float level[2] = {-1.4f, -1.4f + ck_bay.y * .8f};
        float y[4] = {lo, 0, 0, hi};
        for (int i = 0; i < 2; i++) y[i + 1] = cg_clamp(e[up] + (level[i] - e[up]) * k, lo, hi);
        const int mat[3] = {m_bay_floor, m_bay_wall, m_bay_high};
        #define ON_GLASS(Y, Z, lift) (thin == 0 ? l3v(face + side * (lift), Y, Z) : l3v(Z, Y, face + side * (lift)))
        for (int i = 0; i < 3; i++)
            if (y[i + 1] - y[i] > .01f) quad(ON_GLASS(y[i], l, 0), ON_GLASS(y[i], q, 0), ON_GLASS(y[i + 1], q, 0), ON_GLASS(y[i + 1], l, 0), mat[i]);
        for (int i = -12; i <= 12; i++) {
            const float a = e[along] + (i * 5 - .5f - e[along]) * k, b = e[along] + (i * 5 + .5f - e[along]) * k;
            const float z0 = cg_clamp(a, l, q), z1 = cg_clamp(b, l, q);
            if (z1 - z0 > .005f) quad(ON_GLASS(y[1], z0, .006f), ON_GLASS(y[1], z1, .006f), ON_GLASS(hi, z1, .006f), ON_GLASS(hi, z0, .006f), m_bay_high);
        }
        #undef ON_GLASS
        return;
    }
    /* the same sky through every window: one fixed set of directions out of the ship */
    uint32_t r = 0x5747u;
    for (int s = 0; s < 260; s++) {
        float d[3] = {cg_unit(&r) * 2 - 1, cg_unit(&r) * 2 - 1, cg_unit(&r) * 2 - 1};
        float out = -side * fabsf(d[thin]) - .15f * side;      /* every star outward of this glass */
        d[thin] = out;
        float k = gap / d[thin];
        float pu = e[u] + d[u] * k, pv = e[v] + d[v] * k;
        if (fabsf(pu - c[u]) > h[u] * .96f || fabsf(pv - c[v]) > h[v] * .94f) continue;
        float p[3];
        p[thin] = face; p[u] = pu; p[v] = pv;
        uint8_t ink = s % 7 == 0 ? ((int)(t * 2.3f + s) % 3 ? 15 : 7) : s % 3 ? 7 : s % 5 ? 12 : 8;
        room_point(l3v(p[0], p[1], p[2]), s % 11 ? 1 : 1.6f, ink);
    }
    /* the glint: two thin slanted streaks on the glass (not on a canopy this wide:
       they crossed its braces into an X) */
    for (int g = 0; g < 2 && h[u] < 1.5f; g++) {
        float a[3], b[3];
        a[thin] = b[thin] = face;
        a[u] = c[u] - h[u] * (.55f - g * .18f); b[u] = c[u] - h[u] * (.25f - g * .18f);
        a[v] = c[v] - h[v] * .8f;               b[v] = c[v] + h[v] * .8f;
        room_line(l3v(a[0], a[1], a[2]), l3v(b[0], b[1], b[2]), 8);
    }
}

/* Edges for the eye. Flat inks at half resolution made rooms one blob: a wall,
   a crate and the engine in similar tones ran together. Every box near you gets
   its twelve edges in black (only real edges, so the floor is not the stepped
   black mess full outlines made of it), the deck a metre grid and the ceiling
   its panel seams, so you can read distance. Twelve metres round you. */
static void walk_lines(const walk_box *b, int n, l3_vec eye)
{
    const float reach = 12.f;
    for (int i = 0; i < ck_nedges; i++) room_line(ck_edges[i].a, ck_edges[i].b, ck_edges[i].ink);
    for (int i = 0; i < n; i++) {
        const walk_box *x = &b[i];
        if (x->kind == WB_LIGHT || in_cockpit(x)) continue;  /* light strips glow; the cockpit edges its own parts */
        const float dx = fmaxf(0, fabsf(eye.x - x->c.x) - x->half.x), dy = fmaxf(0, fabsf(eye.y - x->c.y) - x->half.y),
                    dz = fmaxf(0, fabsf(eye.z - x->c.z) - x->half.z);
        if (dx * dx + dy * dy + dz * dz > reach * reach) continue;
        l3_vec k[8];
        for (int j = 0; j < 8; j++)
            k[j] = l3v(x->c.x + (j & 1 ? x->half.x : -x->half.x), x->c.y + (j & 2 ? x->half.y : -x->half.y),
                       x->c.z + (j & 4 ? x->half.z : -x->half.z));
        for (int j = 0; j < 8; j++)              /* each corner to its neighbour along +x, +y, +z */
            for (int axis = 1; axis <= 4; axis <<= 1)
                if (!(j & axis)) room_line(k[j], k[j | axis], LAP_BLACK);
        if (x->kind == WB_FLOOR || x->kind == WB_PAD) {
            const float y = x->c.y + x->half.y, plank = ck_on ? .5f : 4, joint = ck_on ? 1 : 4;
            const float x0 = fmaxf(x->c.x - x->half.x, eye.x - 14), x1 = fminf(x->c.x + x->half.x, eye.x + 14);
            const float z0 = fmaxf(x->c.z - x->half.z, eye.z - 14), z1 = fminf(x->c.z + x->half.z, eye.z + 14);
            if (x0 >= x1 || z0 >= z1) continue;
            for (float gx = ceilf(x0 / plank) * plank; gx < x1; gx += plank) room_line(l3v(gx, y, z0), l3v(gx, y, z1), LAP_BLACK);
            for (float gz = ceilf(z0 / joint) * joint; gz < z1; gz += joint) room_line(l3v(x0, y, gz), l3v(x1, y, gz), LAP_BLACK);
        } else if (x->kind == WB_WALL) {            /* panel seams up both faces */
            const bool along_z = x->half.z >= x->half.x;
            const float run = along_z ? x->half.z : x->half.x, y0 = x->c.y - x->half.y, y1 = x->c.y + x->half.y;
            const float face = along_z ? x->half.x : x->half.z;
            for (float u = -run + 1.2f; u < run - .3f; u += 1.2f)
                for (int s = -1; s <= 1; s += 2) {
                    const l3_vec p = along_z ? l3v(x->c.x + s * face, 0, x->c.z + u) : l3v(x->c.x + u, 0, x->c.z + s * face);
                    if (fabsf(p.x - eye.x) + fabsf(p.z - eye.z) > reach) continue;
                    room_line(l3v(p.x, y0, p.z), l3v(p.x, y1, p.z), LAP_BLACK);
                }
        } else if (x->kind == WB_CEILING && x->half.x < 6) {       /* its seams run away from you like the deck's */
            const float y = x->c.y - x->half.y;
            for (float gx = -2.5f; gx < 3; gx += 1)
                if (fabsf(gx) < x->half.x) room_line(l3v(gx, y, eye.z - 14), l3v(gx, y, eye.z + 14), LAP_BLACK);
        }
    }
}

/* The cockpit's live parts: the console's sloped face with three screens
   (systems from your own ship, a radar, a nav readout), screens on the side
   consoles, switch lights on the hood and overhead, the stick and throttle,
   the canopy's corner braces and the sky through the glass. */
static float ck_frac(float v) { return cg_clamp(v > 1.5f ? v / 100 : v, 0, 1); }
static walk_hull ck_hull;
void render_walk_bay(const walk_ship *ship) { walk_bay(ship, &ck_hull, &ck_bay); }
/* A straight bar with six flat sides, only those you can see. A traced cylinder
   costs its whole bounding box in dots, and a slanting strut has a big one. */
static void bar(l3_vec a, l3_vec b, float r, int mat) {
    const l3_vec along = l3_norm(l3_sub(b, a)), u = l3_norm(l3_cross(along, fabsf(along.y) < .9f ? l3v(0, 1, 0) : l3v(1, 0, 0))), v = l3_cross(along, u);
    l3_vec ring[6];
    for (int k = 0; k < 6; k++) ring[k] = l3_add(l3_scale(u, r * cosf(k * CG_PI / 3)), l3_scale(v, r * sinf(k * CG_PI / 3)));
    for (int k = 0; k < 6; k++) {
        const l3_vec p = ring[k], q = ring[(k + 1) % 6], out = l3_add(p, q), at = l3_add(a, p);
        if (l3_dot(out, l3_sub(walk_eye_built, at)) <= 0) continue;
        quad(at, l3_add(a, q), l3_add(b, q), l3_add(b, p), mat);
    }
}
/* A box standing square to the room, the same way. */
static void slab(l3_vec c, l3_vec h, int mat) {
    const l3_vec e = walk_eye_built;
    for (int axis = 0; axis < 3; axis++) {
        const float at[3] = {c.x, c.y, c.z}, half[3] = {h.x, h.y, h.z}, from[3] = {e.x, e.y, e.z};
        if (fabsf(from[axis] - at[axis]) <= half[axis]) continue;
        const int u = (axis + 1) % 3, v = (axis + 2) % 3;
        const float side = from[axis] > at[axis] ? 1 : -1;
        l3_vec q[4];
        for (int k = 0; k < 4; k++) {
            float p[3];
            p[axis] = at[axis] + side * half[axis];
            p[u] = at[u] + (k == 1 || k == 2 ? side : -side) * half[u];
            p[v] = at[v] + (k > 1 ? 1 : -1) * half[v];
            q[k] = l3v(p[0], p[1], p[2]);
        }
        quad(q[0], q[1], q[2], q[3], mat);
    }
}
/* What stands at the bay's front wall, the same from the seat and from the deck:
   the big door in its hazard frame, the control room's lit window over a gantry,
   a ladder up to it. y0 the deck, z the wall; `line` draws an edge. */
DEEP static void bay_front(float y0, float z, float in, void (*line)(l3_vec, l3_vec, uint8_t)) {
    const float dw = 5, dh = 8, d = z + .1f * in, e = z + .2f * in;
    quad(l3v(-dw, y0, d), l3v(dw, y0, d), l3v(dw, y0 + dh, d), l3v(-dw, y0 + dh, d), m_bay_deck);
    for (int s = -1; s <= 1; s += 2) quad(l3v(s * dw, y0, e), l3v(s * (dw + .5f), y0, e), l3v(s * (dw + .5f), y0 + dh + .5f, e), l3v(s * dw, y0 + dh + .5f, e), w_hazard);
    quad(l3v(-dw, y0 + dh, e), l3v(dw, y0 + dh, e), l3v(dw, y0 + dh + .5f, e), l3v(-dw, y0 + dh + .5f, e), w_hazard);
    line(l3v(0, y0, e), l3v(0, y0 + dh, e), LAP_BLACK);
    for (int k = 1; k < 6; k++) line(l3v(-dw, y0 + dh * k / 6, e), l3v(dw, y0 + dh * k / 6, e), LAP_BLACK);
    for (int s = -1; s <= 1; s += 2) {
        const float x = s * 9.6f, y = y0 + 5.6f;
        quad(l3v(x - 2.6f, y, e), l3v(x + 2.6f, y, e), l3v(x + 2.6f, y + 1.7f, e), l3v(x - 2.6f, y + 1.7f, e), m_strip);      /* the window */
        for (int k = 1; k < 4; k++) line(l3v(x - 2.6f + k * 1.3f, y, e + .02f * in), l3v(x - 2.6f + k * 1.3f, y + 1.7f, e + .02f * in), LAP_BLACK);
        slab(l3v(x, y - .9f, z + .7f * in), l3v(3.4f, .12f, .6f), m_trim);                       /* the gantry and its rail */
        line(l3v(x - 3.4f, y - .1f, z + 1.3f * in), l3v(x + 3.4f, y - .1f, z + 1.3f * in), LAP_YELLOW | ROOM_AIR);
        for (int k = 0; k < 6; k++) line(l3v(x - 3.4f + k * 1.36f, y - .8f, z + 1.3f * in), l3v(x - 3.4f + k * 1.36f, y - .1f, z + 1.3f * in), LAP_YELLOW | ROOM_AIR);
        for (int k = -1; k <= 1; k += 2) line(l3v(x + k * .25f, y0, z + 1.3f * in), l3v(x + k * .25f, y - .8f, z + 1.3f * in), LAP_BLACK | ROOM_AIR);     /* the ladder */
        for (int k = 0; k < 9; k++) line(l3v(x - .25f, y0 + .3f + k * .5f, z + 1.3f * in), l3v(x + .25f, y0 + .3f + k * .5f, z + 1.3f * in), LAP_BLACK | ROOM_AIR);
    }
}
/* The bay's walls have ribs, a dark upper half above a catwalk's rail, and pipes. */
DEEP static void bay_walls(float W, float y0, float y1, float z, float back) {
    const float up = y0 + (y1 - y0) * .8f;
    for (int k = -3; k <= 3; k++) {
        const float x = k * 6.6f;
        if (fabsf(x) < W) slab(l3v(x, k ? (y0 + y1) / 2 : (y0 + 9 + y1) / 2, z + .35f), l3v(.35f, k ? (y1 - y0) / 2 : (y1 - y0 - 9) / 2, .35f), m_bay_high);
    }
    quad(l3v(-W, up, z + .12f), l3v(W, up, z + .12f), l3v(W, y1, z + .12f), l3v(-W, y1, z + .12f), m_bay_high);
    slab(l3v(0, up, z + .6f), l3v(W, .22f, .5f), m_trim);
    bar(l3v(-W, up + 1.4f, z + .5f), l3v(W, up + 1.4f, z + .5f), .16f, w_hazard);
    bar(l3v(-W, up + 2.1f, z + .4f), l3v(W, up + 2.1f, z + .4f), .1f, m_trim);
    for (int s = -1; s <= 1; s += 2) {
        quad(l3v(s * (W - .1f), up, back), l3v(s * (W - .1f), up, z), l3v(s * (W - .1f), y1, z), l3v(s * (W - .1f), y1, back), m_bay_high);
        for (float q = z + 4; q < back; q += 5) {
            slab(l3v(s * (W - .3f), (y0 + y1) / 2, q), l3v(.3f, (y1 - y0) / 2, .3f), m_bay_high);
        }
    }
}
/* What the glass looks out on: aboard on foot means docked, so it is the bay you
   walk into down the ramp, seen from where the nose stands in it. */
DEEP static void cockpit_bay(float F) {
    const float W = ck_bay.x, z = F - (ck_bay.z - ck_hull.half_length), y0 = -1.4f, y1 = y0 + ck_bay.y;
    quad(l3v(-W, y0, F + 1), l3v(W, y0, F + 1), l3v(W, y0, z), l3v(-W, y0, z), m_bay_floor);
    quad(l3v(-W, y1, z), l3v(W, y1, z), l3v(W, y1, F + 2), l3v(-W, y1, F + 2), m_ceil);
    quad(l3v(-W, y0, z), l3v(W, y0, z), l3v(W, y1, z), l3v(-W, y1, z), m_bay_wall);
    bay_walls(W, y0, y1, z, F + 1);
    for (int s = -1; s <= 1; s += 2) {
        quad(l3v(s * W, y0, F + 2), l3v(s * W, y0, z), l3v(s * W, y1, z), l3v(s * W, y1, F + 2), m_bay_wall);
        for (float q = F - 2; q > z; q -= 3) ck_edge(l3v(s * W, y0, q), l3v(s * W, y1, q), LAP_BLACK);
        ck_edge(l3v(s * W, y0, F), l3v(s * W, y0, z), LAP_BLACK);
        ck_edge(l3v(s * W, y0, z), l3v(s * W, y1, z), LAP_BLACK);
    }
    bay_front(y0, z, 1, ck_edge);
    ck_edge(l3v(-W, y0, z), l3v(W, y0, z), LAP_BLACK);
    /* the painted line, deck plates, and the lamp bars where the bay has them */
    for (float q = F - 1; q > z + 1; q -= 2) quad(l3v(-.12f, y0 + .03f, q), l3v(.12f, y0 + .03f, q), l3v(.12f, y0 + .03f, q - 1), l3v(-.12f, y0 + .03f, q - 1), w_hazard);
    for (float q = F - 2; q > z; q -= 2) ck_edge(l3v(-W, y0, q), l3v(W, y0, q), 8);
    for (int k = -4; k <= 4; k++) if (k) ck_edge(l3v(k * 2, y0, F), l3v(k * 2, y0, z), 8);
    for (float q = z + 3; q < F; q += 6) quad(l3v(-W * .6f, y1 - .3f, q), l3v(W * .6f, y1 - .3f, q), l3v(W * .6f, y1 - .3f, q - .6f), l3v(-W * .6f, y1 - .3f, q - .6f), m_glow);
}
/* A frame bar: dark metal, and a thin edge of amber where the instruments light it. */
DEEP static void ck_strut(const l3_vec *p, int n, float thick) {
    for (int k = 0; k + 1 < n; k++) {
        bar(p[k], p[k + 1], thick, AM_DARK);
        const l3_vec in = l3v(p[k].x > .05f ? -thick : p[k].x < -.05f ? thick : 0, 0, thick * 1.6f);
        if (k < 3) ck_edge(l3_add(p[k], in), l3_add(p[k + 1], in), (k < 2 ? 11 : LAP_YELLOW) | ROOM_AIR);      /* lit from below by the instruments */
    }
}
/* The two panes hanging in the air, turned toward the seat: lower left corner, across, up. */
static void ck_pane(int side, l3_vec *o, l3_vec *u, l3_vec *v) {
    const float turn = side * 32 * CG_RAD, w = .48f;
    *u = l3v(w * cosf(turn), 0, w * sinf(turn));
    *v = l3v(side * .015f, .33f, -.04f);
    *o = l3_sub(l3v(side * .52f, 1.36f, ck_F + 1.0f), l3_scale(*u, .5f));
}
/* A place on a pane for the words that hang there: fractions across and up. */
l3_vec render_walk_pane(int side, float fu, float fv) {
    l3_vec o, u, v;
    ck_pane(side, &o, &u, &v);
    return l3_add(o, l3_add(l3_scale(u, fu), l3_scale(v, fv)));
}
/* The instrument disc: a flat ring plane floating over the dash, tilted to the seat. */
static l3_vec ck_disc(float x, float up, float z) {
    const float tilt = 14 * CG_RAD;
    return l3v(x, 1.2f + up - z * sinf(tilt), ck_F + .88f + z * cosf(tilt));
}
static void ck_ring(float r, float from, float to, uint8_t ink) {    /* degrees, 0 toward the nose, clockwise */
    const int n = (int)(fabsf(to - from) / 12) + 1;
    for (int k = 0; k < n; k++) {
        const float a = (from + (to - from) * k / n) * CG_RAD, b = (from + (to - from) * (k + 1) / n) * CG_RAD;
        ck_edge(ck_disc(r * sinf(a), 0, -r * cosf(a)), ck_disc(r * sinf(b), 0, -r * cosf(b)), ink | ROOM_AIR);
    }
}
DEEP static void cockpit_live(void) {
    const game_view *g = game_state();
    const game_player *p = &g->player;
    const float F = ck_F, S = F + 1.2f, D = F + 2.9f, H = F + 1.6f;        /* H: the hoop the glass ends at */
    /* the shell behind the glass: deck, walls, a low ceiling */
    quad(l3v(-CK_W, 0, F + .3f), l3v(CK_W, 0, F + .3f), l3v(CK_W, 0, D + .1f), l3v(-CK_W, 0, D + .1f), m_plate);
    quad(l3v(-CK_W, 2.38f, D), l3v(CK_W, 2.38f, D), l3v(CK_W, 2.38f, H), l3v(-CK_W, 2.38f, H), m_ceil);
    for (int k = -2; k <= 2; k++) ck_edge(l3v(k * .5f, 0, F + .9f), l3v(k * .5f, 0, D), LAP_BLACK);
    for (int k = 1; k < 5; k++) ck_edge(l3v(-CK_W, 0, F + .4f + k * .5f), l3v(CK_W, 0, F + .4f + k * .5f), LAP_BLACK);
    /* the glass: two heavy struts up from the nose and over your head, a hoop, a cross bar - nothing else in the way */
    const l3_vec top = l3v(0, 2.4f, H);
    for (int s = -1; s <= 1; s += 2) {
        const l3_vec arch[5] = {l3v(s * .62f, .5f, F), l3v(s * .74f, 1.05f, F + .02f), l3v(s * .72f, 1.65f, F + .22f), l3v(s * .55f, 2.15f, F + .72f), l3v(s * .3f, 2.4f, H)};
        const l3_vec hoop[5] = {l3v(s * CK_W, .5f, F + 1.2f), l3v(s * CK_W, 1.1f, F + 1.3f), l3v(s * 1.4f, 1.7f, F + 1.45f), l3v(s * 1.05f, 2.2f, H), top};
        ck_strut(arch, 5, .06f);
        ck_strut(hoop, 5, .08f);
        bar(arch[3], hoop[3], .045f, AM_DARK);
        bar(arch[0], hoop[0], .06f, m_trim);
        quad(l3v(s * .62f, 0, F + .2f), l3v(s * CK_W, 0, F + 1.2f), hoop[0], arch[0], m_trim);
        quad(l3v(s * CK_W, 0, F + 1.2f), l3v(s * CK_W, 0, D), l3v(s * CK_W, 2.38f, D), l3v(s * CK_W, 2.38f, H), m_panel);
        quad(l3v(s * CK_W, 0, F + 1.2f), l3v(s * CK_W, 2.38f, H), hoop[1], hoop[0], m_panel);
        ck_edge(l3v(s * CK_W, 0, F + 1.2f), l3v(s * CK_W, 0, D), LAP_BLACK);
        ck_edge(l3v(s * CK_W, 2.38f, H), l3v(s * CK_W, 2.38f, D), LAP_BLACK);
        /* a grab bar on the hoop, a cable run along the wall */
        bar(l3v(s * 1.36f, 1.35f, H + .12f), l3v(s * 1.36f, 1.7f, H + .12f), .02f, w_hazard);
        bar(l3v(s * (CK_W - .03f), 2.1f, H + .1f), l3v(s * (CK_W - .03f), 2.1f, D), .025f, AM_DARK);
        bar(l3v(s * (CK_W - .03f), 2.03f, H + .1f), l3v(s * (CK_W - .03f), 2.03f, D), .018f, m_band[3]);
    }
    /* the dash: one dark curve under the glass, amber along its edge */
    l3_vec rim[9];
    for (int k = 0; k < 9; k++) {
        const float a = (k - 4) * 17 * CG_RAD;
        rim[k] = l3v(1.12f * sinf(a), .84f, F + 1.62f - 1.12f * cosf(a) * .93f + .06f);
    }
    for (int k = 0; k < 8; k++) {
        const l3_vec a = rim[k], b = rim[k + 1], up = l3v(0, .05f, -.03f);
        const l3_vec fa = l3v(a.x * 1.05f, .74f, a.z - .5f), fb = l3v(b.x * 1.05f, .74f, b.z - .5f);
        quad(l3_add(a, up), l3_add(b, up), fb, fa, AM_DARK);
        quad(a, b, l3_add(b, up), l3_add(a, up), m_band[2]);
        quad(a, b, l3v(b.x * .94f, 0, b.z - .12f), l3v(a.x * .94f, 0, a.z - .12f), AM_DARK);
        ck_edge(a, l3v(a.x * .94f, 0, a.z - .12f), 8);
        ck_edge(a, b, LAP_BLACK);
    }
    /* the disc: rings, a cross, your ship in the middle; every contact stands on
       it with a stalk to the plane. Docked, the pad's outline lies round you. */
    #define AIR(a, b, ink) ck_edge(a, b, (ink) | ROOM_AIR)
    for (int k = 0; k < 6; k++)         /* light rising from the dash to the disc */
        AIR(l3v(.05f * sinf((k + .5f) * CG_PI / 3), .86f, F + .8f + .05f * cosf((k + .5f) * CG_PI / 3)), ck_disc(.2f * sinf((k + .5f) * CG_PI / 3), 0, .2f * cosf((k + .5f) * CG_PI / 3)), 8);
    ck_ring(.4f, 0, 360, 11); ck_ring(.405f, 0, 360, 11); ck_ring(.2f, 0, 360, LAP_YELLOW);
    for (int k = 0; k < 4; k++) {       /* four ticks at the rim, no cross through the picture */
        const float a = k * CG_PI / 2;
        AIR(ck_disc(.33f * sinf(a), 0, -.33f * cosf(a)), ck_disc(.4f * sinf(a), 0, -.4f * cosf(a)), LAP_YELLOW);
    }
    if (p->docked) {
        static const float c[5][2] = {{-.13f, -.15f}, {.13f, -.15f}, {.13f, .15f}, {-.13f, .15f}, {-.13f, -.15f}};
        for (int k = 0; k < 4; k++) AIR(ck_disc(c[k][0], 0, c[k][1]), ck_disc(c[k + 1][0], 0, c[k + 1][1]), LAP_CYAN);
    }
    /* your ship: a solid arrow, bigger than anything else on it */
    for (int k = -4; k <= 4; k++) AIR(ck_disc(k * .016f, .015f, .075f - abs(k) * .004f), ck_disc(0, .015f, -.1f), 15);
    const float reach = 5000;
    for (int i = 0; i < GAME_CONTACTS; i++) {
        const game_contact *q = &g->contacts[i];
        if (!q->active || !q->detectable) continue;
        const l3_quat back = {-p->attitude.x, -p->attitude.y, -p->attitude.z, p->attitude.w};
        const l3_vec d = l3_quat_rotate(back, l3_sub(q->position, p->position));
        const float far = sqrtf(d.x * d.x + d.z * d.z), k = far > 1 ? (.17f + .21f * sqrtf(fminf(far, reach) / reach)) / far : 0;     /* never on top of your own ship */
        const float up = cg_clamp(d.y / reach * .6f, -.16f, .22f);
        const uint8_t ink = q->hostile ? 9 : q->live ? 14 : 10;
        AIR(ck_disc(d.x * k, 0, d.z * k), ck_disc(d.x * k, up, d.z * k), ink);
        AIR(ck_disc(d.x * k - .025f, 0, d.z * k), ck_disc(d.x * k + .025f, 0, d.z * k), ink);     /* its foot on the plane */
        room_point(ck_disc(d.x * k, up, d.z * k), 2, ink);
    }
    /* round it: speed on the left, heat on the right, as far as they are; shields fore and aft inside */
    ck_ring(.47f, 230, 310, 8); ck_ring(.47f, 130, 50, 8);
    const float top_speed = game_player_ship() ? game_player_ship()->speed : 1;
    ck_ring(.49f, 230, 230 + 80 * cg_clamp(p->speed / fmaxf(top_speed, 1), 0, 1), 10);
    ck_ring(.49f, 130, 130 - 80 * ck_frac(p->heat_level), 9);
    const float sf = ck_frac(p->shield_fore), sa = ck_frac(p->shield_aft);
    if (sf > .01f) { ck_ring(.33f, -55 * sf, 55 * sf, 12); ck_ring(.35f, -55 * sf, 55 * sf, 12); }
    if (sa > .01f) { ck_ring(.33f, 180 - 55 * sa, 180 + 55 * sa, 12); ck_ring(.35f, 180 - 55 * sa, 180 + 55 * sa, 12); }
    /* the panes: dark glass in a thin frame, the words are put on them by the screen side */
    for (int s = -1; s <= 1; s += 2) {
        const float out = s < 0 ? 0 : 1, in = 1 - out;
        quad(render_walk_pane(s, 0, 0), render_walk_pane(s, 1, 0), render_walk_pane(s, 1, 1), render_walk_pane(s, 0, 1), AM_DARK);
        AIR(render_walk_pane(s, 0, 1), render_walk_pane(s, 1, 1), 11);
        AIR(render_walk_pane(s, out, 0), render_walk_pane(s, out, 1), 11);
        AIR(render_walk_pane(s, 0, 0), render_walk_pane(s, 1, 0), LAP_YELLOW);
        AIR(render_walk_pane(s, in, 0), render_walk_pane(s, in, .25f), LAP_YELLOW);
        AIR(render_walk_pane(s, in, .75f), render_walk_pane(s, in, 1), LAP_YELLOW);
    }
    #undef AIR
    /* overhead: a row of lamps for what is fitted, one for each module's health */
    for (int k = 0; k < EQ_COUNT; k++)
        room_point(l3v(-.42f + k * .12f, 2.24f, F + 1.82f), 1.6f, p->equipment & (1u << k) ? 14 : 8);
    for (int k = 0; k < GAME_MODULES; k++)
        room_point(l3v(-.36f + k * .12f, 2.24f, F + 2.0f), 1.6f, p->modules[k] > .7f ? 10 : p->modules[k] > .3f ? 11 : 9);
    /* side consoles: the hold's filling on the left, power to systems, engines and weapons on the right */
    const int room = game_cargo_capacity();
    const float full[2][3] = {{room > 0 ? cg_clamp((float)game_cargo_used() / room, 0, 1) : 0, 0, 0}, {p->pips[0] / 4, p->pips[1] / 4, p->pips[2] / 4}};
    for (int s = 0; s < 2; s++) {
        const float x = (s ? 1 : -1) * (CK_W - .19f);
        for (int b = 0; b < (s ? 3 : 1); b++)
            for (int q = 0; q < (s ? 3 : 9); q++) {
                const float px = x - .1f + b * .075f + q * .022f;
                room_line(l3v(px, .75f, F + 1.96f), l3v(px, .75f, F + 1.96f - .5f * cg_clamp(full[s][b], .02f, 1)), s ? (b == 0 ? 14 : b == 1 ? 10 : 9) : 11);
            }
    }
    /* the stick on the right armrest, the throttle on the left */
    bar(l3v(.34f, .7f, S - .24f), l3v(.34f, .95f, S - .27f), .024f, m_trim);
    room_ball(l3v(.34f, .97f, S - .27f), .04f, m_seat);
    const float th = cg_clamp(p->throttle, 0, 1);
    bar(l3v(-.34f, .7f, S - .16f), l3v(-.34f, .88f, S - .2f - th * .1f), .022f, m_trim);
    room_ball(l3v(-.34f, .9f, S - .2f - th * .1f), .035f, w_hazard);
}

/* Up and down 70 degrees, more on an upright glass: across it 70 up and down leaves
   35, which shows one wall and never a room. */
static float walk_fov(void) {
    int w, h;
    room_size(&w, &h);
    return w < h ? 70 + 32 * fminf(1, ((float)h / w - 1) / 1.1f) : 70;
}

/* On foot: the layout walk.c built, as boxes in the station's materials, lit
   by the two ceiling lights nearest you and a little lamp at your eye; your
   ship on the pad when in the hangar; a soft mark on every place to use, the
   one in reach brighter. */
DEEP static void walk_over(const walk_state *w) {      /* what goes on top of the finished picture */
    const walk_box *b;
    const int n = walk_boxes(&b);
    const l3_vec eye = walk_eye(w);
    walk_lines(b, n, eye);
    const walk_hull *hl = w->place == WALK_SHIP ? NULL : walk_hull_on_pad();
    if (hl) {
        const l3_xform s = hull_on_pad(hl);
        render_eye = eye;
        hull_seams(game_mesh(game_player_class()), &s, LAP_BLACK, 11);
    }
}
DEEP static void render_walk(const walk_state *w, float t) {
    prepare_walk();
    const bool aboard = w->place == WALK_SHIP;
    const walk_hull *hl = aboard ? NULL : walk_hull_on_pad();
    /* every wall its own brightness: the light comes slanting from one side and a
       little along, so left, right, ahead, deck and ceiling all differ */
    if (!aboard) room_sun(l3v(-.55f, -1, -.3f), .5f, .16f);      /* the bay's lamps are all overhead */
    l3_vec eye = walk_eye(w);
    const bool render_ahead = aboard && ck_on && eye.z < ck_F + 3;      /* in the cockpit the bay's far wall counts */
    room_fog(LAP_BLACK, aboard ? (render_ahead ? 30 : 10) : 30, aboard ? (render_ahead ? 90 : 30) : 90);
    const walk_box *b;
    int n = walk_boxes(&b);
    /* the two ceiling lights nearest the eye light the room */
    int near[2] = {-1, -1};
    float nd[2] = {1e9f, 1e9f};
    for (int i = 0; i < n; i++) {
        if (b[i].kind != WB_LIGHT) continue;
        l3_vec d = l3_sub(b[i].c, eye);
        float dd = l3_dot(d, d);
        if (dd < nd[0]) { nd[1] = nd[0]; near[1] = near[0]; nd[0] = dd; near[0] = i; }
        else if (dd < nd[1]) { nd[1] = dd; near[1] = i; }
    }
    if (aboard) {       /* a lamp a room, over its middle: a pool on the deck, dimmer toward the walls */
        float z0 = 1e9f, z1 = -1e9f, door[2] = {0, 0};
        int doors = 0;
        for (int i = 0; i < n; i++) {
            if (b[i].kind == WB_FLOOR) { z0 = b[i].c.z - b[i].half.z - 3; z1 = b[i].c.z + b[i].half.z - .2f; }
            if (b[i].kind == WB_DOOR && b[i].half.x > b[i].half.z && doors < 2) door[doors++] = b[i].c.z;
        }
        const float hold = doors ? door[doors - 1] : z0 + 3, len = z1 - hold;
        /* the cockpit is dark: its light comes in through the glass and off the
           screens; the sun that lights the corridor fades as you step in */
        const float in = cg_clamp((z0 + 3.4f - eye.z) / .8f, 0, 1);
        room_sun(l3v(-.8f, -.35f, .3f), .32f - .14f * in, .24f - .1f * in);
        const float yr = w->yaw * CG_RAD, pr = w->pitch * CG_RAD;
        render_fwd = l3v(sinf(yr) * cosf(pr), sinf(pr), -cosf(yr) * cosf(pr));
        /* a lamp whose light ends behind you is not worth asking every dot about */
        const l3_vec at[4] = {l3v(0, 1.3f, z0 + 1.05f), l3v(0, 1.2f, doors > 1 ? (door[0] + door[1]) / 2 : hold + .6f), l3v(0, 1.2f, hold + len * .3f), l3v(0, 1.2f, hold + len * .8f)};
        static const float bright[4] = {.9f, .5f, .55f, .55f}, range[4] = {1.9f, 3.6f, 5.5f, 5.5f}, reach[4] = {1.9f, 3.4f, 5.5f, 5.5f};
        for (int k = 0; k < 4; k++) {
            const bool on = (at[k].z - eye.z) * (render_fwd.z < 0 ? -1 : 1) >= -reach[k] - .5f;
            room_lamp(k, on ? at[k] : l3v(0, 0, 0), on ? bright[k] : 0, on ? range[k] : 1);
        }
    } else {
        /* one ceiling light and the eye's lamp */
        if (near[0] >= 0) room_lamp(0, l3_add(b[near[0]].c, l3v(0, -.4f, 0)), aboard ? .6f : .6f, aboard ? 7 : 20);
        else room_lamp(0, l3v(0, 0, 0), 0, 1);
        {   /* where you look is always lit (the ship has no ceiling lights), from up and
               behind you: at the eye it was a torch, a hard white disc on the near wall */
            const float yr = w->yaw * CG_RAD, pr = w->pitch * CG_RAD;
            const l3_vec fwd = l3v(sinf(yr) * cosf(pr), sinf(pr), -cosf(yr) * cosf(pr));
            room_lamp(1, l3_add(eye, l3_add(l3v(0, .7f, 0), l3_scale(fwd, -2.2f))), aboard ? .5f : .26f, aboard ? 7.5f : 13);
            render_fwd = fwd;
        }
        if (hl) {   /* a flood on the pad on your side of the hull: its flank lit, not a dark wall in front of you */
            l3_vec to = l3v(eye.x - hl->centre.x, 0, eye.z - hl->centre.z);
            float d = sqrtf(l3_dot(to, to));
            to = d > .01f ? l3_scale(to, 1 / d) : l3v(1, 0, 0);
            float out = fminf(d, hl->half_width + 2.5f);
            room_lamp(2, l3_add(hl->centre, l3v(to.x * out, .2f, to.z * out)), .5f, hl->half_width + 5);
        } else room_lamp(2, l3v(0, 0, 0), 0, 1);
    }
    walk_aboard = aboard;
    walk_mesh_build(b, n, eye, w->yaw, w->pitch, aboard);
    static l3_vec cast[WALK_BOXES * 2];      /* the furniture casts the key light's shadows; the cockpit has next to none of it */
    int casts = 0;
    for (int i = 0; i < n && !render_ahead; i++)
        if (walk_casts(b[i].kind) && !in_cockpit(&b[i])) { cast[casts * 2] = b[i].c; cast[casts++ * 2 + 1] = b[i].half; }
    room_shadows(cast, casts);
    room_begin(eye, render_fwd, walk_fov());
    faces.nv = faces.ntri = 0;
    room_mesh(&walk_mesh, NULL, AM_METAL, false);
    room_mesh(&walk_props, NULL, AM_METAL, false);
    for (int i = 0; i < n; i++) {
        const walk_box *x = &b[i];
        if (x->kind == WB_CONSOLE && !in_cockpit(x)) {     /* a lit screen on its top */
            float s = fminf(x->half.x, x->half.z) * .8f;
            room_point(l3v(x->c.x, x->c.y + x->half.y + .02f, x->c.z), s * 6, (int)(t * 3 + i) % 4 ? 12 : 10);
        }
        if (x->kind == WB_ENGINE)          /* the drive's glow at its aft face */
            room_disc(l3v(x->c.x, x->c.y, x->c.z + x->half.z + .01f), l3v(0, 0, 1),
                    fminf(x->half.x, x->half.y) * .7f, AM_ENGINE);
    }
    /* the hull casts no shadow: across the bay's coarse shadow map it shaded its
       own flanks into one dark dither from end to end */
    if (hl) {
        l3_xform s = hull_on_pad(hl);
        room_mesh(hull_up_close(game_mesh(game_player_class()), m_hull_dark, true), &s, m_hull, false);
        static l3_mesh flat;                        /* her shadow on the deck: the upper side of the hull pressed flat */
        static const l3_mesh *flat_of;
        static uint16_t flat_i[HULL_TRIS * 3];
        const l3_mesh *whole = game_mesh(game_player_class());
        if (flat_of != whole) {
            flat_of = whole;
            flat = (l3_mesh){.v = whole->v, .idx = flat_i, .nv = whole->nv};
            for (int i = 0; i < whole->ntri; i++) {
                const uint16_t *q = &whole->idx[i * 3];
                if (flat.ntri < HULL_TRIS && l3_cross(l3_sub(whole->v[q[1]], whole->v[q[0]]), l3_sub(whole->v[q[2]], whole->v[q[0]])).y > 0) memcpy(&flat_i[flat.ntri++ * 3], q, 6);
            }
        }
        s = l3_pose(l3v(-hl->mesh.x * .86f, 0, -hl->mesh.z * .86f), l3_quat_euler(180, 0, 0), hl->scale * .86f);
        for (int i = 3; i < 6; i++) s.m[i] *= .01f;
        s.m[10] = .07f;
        room_mesh(&flat, &s, AM_DARK, true);
        /* three legs with their feet, a lamp over each */
        for (int k = 0; k < 3; k++) {
            const l3_vec foot = l3v(k ? (k == 1 ? -.42f : .42f) * hl->half_width : 0, 0, (k ? -.45f : .6f) * hl->half_length);
            bar(l3v(foot.x, 1.6f + (hl->half_length - foot.z) * tanf(HULL_REST * CG_RAD), foot.z), l3v(foot.x, .15f, foot.z), .22f, m_trim);
            slab(l3v(foot.x, .1f, foot.z), l3v(.6f, .1f, .8f), w_hazard);
        }
    }
    if (ck_on) {
        ck_nedges = ck_medges;
        if (eye.z < ck_F + 8 && render_fwd.z < .55f) cockpit_bay(ck_F);     /* not when you look the other way */
        cockpit_live();
    }
    else ck_nedges = 0;
    if (!aboard && hl) {
        bay_front(0, ck_bay.z, -1, ck_edge);
        bay_walls(ck_bay.x, 0, ck_bay.y, -ck_bay.z, ck_bay.z);
    }
    for (int i = 0; i < n; i++) {               /* the layout's own windows */
        const walk_box *x = &b[i];
        if (x->kind != WB_WINDOW || in_cockpit(x)) continue;
        const int thin = x->half.x <= x->half.y && x->half.x <= x->half.z ? 0 : x->half.z <= x->half.y ? 2 : 1;
        const float c[3] = {x->c.x, x->c.y, x->c.z}, h[3] = {x->half.x, x->half.y, x->half.z};
        window_view(eye, c, h, thin, t);
    }
    for (int k = 0; k < walk_panes; k++) {     /* the hull's windows */
        const float c[3] = {walk_pane[k].face_x, walk_pane[k].c.y, walk_pane[k].c.z};
        const float h[3] = {0, walk_pane[k].half_y, walk_pane[k].half_z};
        window_view(eye, c, h, 0, t);
    }
    const walk_spot *sp;
    int ns = walk_spots(&sp);
    for (int i = 0; i < ns; i++) {
        bool on = i == w->spot;
        float pulse = .5f + .5f * sinf(t * 4 + i);
        room_point(sp[i].p, on ? 3 + pulse * 2 : 1.5f, on ? 15 : pulse > .5f ? 11 : 3);
    }
    room_mesh(&faces, NULL, AM_METAL, false);
    room_end();
    walk_drawn = room_faces();
}
/* Keys lie on the picture as dark glass in a thin frame, like the panes: every
   second dot goes black, so what is behind them still shows. */
static struct { int x, y, w, h; bool on; } glass[6];
static int glasses;
void render_walk_keys(int n, const ui_rect *r, int on) {
    glasses = n < 6 ? n : 6;
    for (int k = 0; k < glasses; k++) { glass[k].x = r[k].x; glass[k].y = r[k].y; glass[k].w = r[k].w; glass[k].h = r[k].h; glass[k].on = k == on; }
}
static int glass_on(void) { for (int k = 0; k < glasses; k++) if (glass[k].on) return k; return -1; }
DEEP static void glass_keys(int cols, int rows) {
    int w, h;
    room_size(&w, &h);
    uint8_t *d = room_dots();
    for (int k = 0; k < glasses; k++) {
        const int x0 = glass[k].x * w / cols, y0 = glass[k].y * h / rows, x1 = (glass[k].x + glass[k].w) * w / cols - 1, y1 = (glass[k].y + glass[k].h) * h / rows - 1;
        for (int y = y0 < 0 ? 0 : y0; y <= y1 && y < h; y++)
            for (int x = x0 < 0 ? 0 : x0; x <= x1 && x < w; x++) {
                const bool rim = x == x0 || x == x1 || y == y0 || y == y1;
                d[y * w + x] = rim || glass[k].on ? 11 : LAP_BLACK;     /* plain: a mark on dither is lost. Two inks: a cell holds no third */
            }
        if (k > 3) continue;
        /* the four walk keys: a solid arrow in the middle, clear of the frame all round.
           A key is 12 dots wide and 7 high inside: 7 x 4 up and down, 6 x 5 to the sides. */
        const int cx = (x0 + x1) / 2, cy = (y0 + y1) / 2, lay = k > 1;
        for (int a = 0; a < (lay ? 6 : 4); a++)
            for (int half = lay ? a / 2 : a, b = -half; b <= half; b++) {
                const int x = lay ? (k == 2 ? cx - 2 + a : cx + 3 - a) : cx + b, y = lay ? cy + b : cy + (k == 0 ? a - 1 : 2 - a);
                if (x > x0 && x < x1 && y > y0 && y < y1 && x < w && y < h) d[y * w + x] = glass[k].on ? LAP_BLACK : 11;
            }
    }
}
/* The view on foot over the whole glass. The same dots in every picture, walking, looking
   round or standing, and every picture whole. Standing still it is drawn again five times
   a second, for its lamps and contacts. */
bool render_walk_fine(const walk_state *w, float t, int cols, int rows) {
    static walk_state was;
    static float drawn;
    static int held;
    static const uint8_t *in;
    if (!cg || !w || !room_open(cols, rows)) return false;
    const bool same = walk_ready && in == room_dots() && w->place == was.place && w->yaw == was.yaw && w->pitch == was.pitch && w->spot == was.spot &&
                      w->feet.x == was.feet.x && w->feet.z == was.feet.z && t >= drawn && held == glass_on();
    if (!same || t - drawn >= .2f) {
        render_walk(w, t);
        walk_over(w);
        glass_keys(cols, rows);
        was = *w;
        drawn = t;
        held = glass_on();
        in = room_dots();
    }
    room_show(0, 0);
    return true;
}
/* The cell a point of the room stands in. */
bool render_walk_in_cockpit(void) { return ck_on && walk_eye_built.z < ck_F + 3.1f; }
bool render_walk_cell(l3_vec p, int cols, int rows, int *col, int *row) {
    float x, y;
    if (!room_project(p, &x, &y)) return false;
    *col = (int)(x / 2);
    *row = (int)(y / 3);
    (void)cols; (void)rows;
    return true;
}


/* The hangar: a closed bay round your ship on its pad - panelled walls with
   ribs, rows of ceiling lights, the pad's markings and landing lights, clamps
   on the hull, crates and a fuel line, the control room's lit window and a
   lift door with its warning lamp - seen by a camera walking slowly round. */
#define BAY_B 15.f              /* half the bay's width and depth */
#define BAY_TOP 9.f             /* ceiling and deck heights */
#define BAY_DECK (-1.2f)
#define BAY_HULL 251            /* the tag of your own ship */
DEEP static void bay_build(void) {         /* once: what never moves */
    const float B = BAY_B, top = BAY_TOP, deck = BAY_DECK;
    /* the bay: deck, ceiling, four walls */
    hg_box(0, deck - .5f, 0, B, .5f, B, b_deck);
    hg_box(0, top + .5f, 0, B, .5f, B, b_wall);
    hg_box(0, (top + deck) / 2, -B - .5f, B, (top - deck) / 2, .5f, b_wall);
    hg_box(0, (top + deck) / 2, B + .5f, B, (top - deck) / 2, .5f, b_wall);
    hg_box(-B - .5f, (top + deck) / 2, 0, .5f, (top - deck) / 2, B, b_wall);
    hg_box(B + .5f, (top + deck) / 2, 0, .5f, (top - deck) / 2, B, b_wall);
    /* ribs up every wall, beams across the ceiling, a light row along each beam */
    for (int i = -3; i <= 3; i++) {
        float u = i * B / 3.5f;
        hg_box(u, (top + deck) / 2, -B + .35f, .25f, (top - deck) / 2, .35f, AM_DARK);
        hg_box(u, (top + deck) / 2, B - .35f, .25f, (top - deck) / 2, .35f, AM_DARK);
        hg_box(-B + .35f, (top + deck) / 2, u, .35f, (top - deck) / 2, .25f, AM_DARK);
        hg_box(B - .35f, (top + deck) / 2, u, .35f, (top - deck) / 2, .25f, AM_DARK);
        hg_box(u, top - .3f, 0, .3f, .3f, B, AM_DARK);
    }
    /* crates by the walls, a fuel line from the wall to the pad's edge */
    hg_box(B - 2.2f, deck + .8f, B - 2.4f, .8f, .8f, .8f, b_wall);
    hg_box(B - 3.9f, deck + .6f, B - 2.1f, .6f, .6f, .6f, b_hazard);
    hg_box(B - 2.3f, deck + 2.15f, B - 2.4f, .55f, .55f, .55f, b_wall);
    hg_box(-B + 2.5f, deck + .7f, B - 3.0f, 1.2f, .7f, .7f, b_wall);
    hg_box(-6, 4.2f, -B + .4f, 3.4f, .15f, .4f, AM_DARK);    /* the control room's sill */
    /* the lift door: hazard frame, its lamp blinking while the bay is pressurised */
    hg_box(B - .05f, deck + 2.8f, 4, .1f, .25f, 2.6f, b_hazard);
    hg_box(B - .05f, deck + .15f, 4, .1f, .15f, 2.6f, b_hazard);
    hg_box(B - .05f, deck + 1.5f, 1.5f, .1f, 1.4f, .2f, b_hazard);
    hg_box(B - .05f, deck + 1.5f, 6.5f, .1f, 1.4f, .2f, b_hazard);
    for (int i = 1; i < 16; i += 2) {                       /* hazard blocks round the pad's rim */
        const float a = i * CG_PI / 8;
        const l3_xform h = l3_pose(l3v(cosf(a) * 5.6f, deck + .05f, sinf(a) * 5.6f), l3_quat_euler(-a / CG_RAD, 0, 0), 1);
        const int nv = hg_mesh.nv;
        hg_box(0, 0, 0, .22f, .04f, .5f, b_hazard);
        for (int k = nv; k < hg_mesh.nv; k++) hg_v[k] = l3_apply(&h, hg_v[k]);
    }
    hg_tube(l3v(B - .6f, deck + .4f, -3), l3v(6.2f, deck + .4f, -3), .2f, b_hazard);
    hg_tube(l3v(6.2f, deck + .4f, -3), l3v(6.2f, deck + 1.6f, -3), .2f, b_hazard);
    for (int i = 0; i < 4; i++) {                           /* the four clamps */
        const float a = CG_PI / 4 + i * CG_PI / 2;
        const l3_vec foot = l3v(cosf(a) * 2.4f, deck, sinf(a) * 2.4f);
        hg_tube(foot, l3_add(foot, l3v(0, 1.0f, 0)), .22f, b_hazard);
    }
    const int nv = hg_mesh.nv;                              /* the pad, a dark disc */
    for (int k = 0; k < PAD_SIDES; k++) hg_v[nv + k] = l3v(cosf(k * 2 * CG_PI / PAD_SIDES) * 5.2f, deck + .02f, -sinf(k * 2 * CG_PI / PAD_SIDES) * 5.2f);
    /* in strips across: slivers from one corner would be many short rows */
    for (int a = 0, b = PAD_SIDES - 1; a + 1 < b; a++, b--) {
        hg_tri(nv + a, nv + a + 1, nv + b, AM_DARK);
        if (a + 1 < b - 1) hg_tri(nv + a + 1, nv + b - 1, nv + b, AM_DARK);
    }
    hg_mesh.nv = nv + PAD_SIDES;
}
/* Where the ship burns on the pad, and the lamp the flame is. */
DEEP static void bay_things(float t) {
    const float B = BAY_B, top = BAY_TOP, deck = BAY_DECK;
    for (int i = -3; i <= 3; i++)
        for (int k = -4; k <= 4; k++) room_point(l3v(i * B / 3.5f, top - .65f, k * B / 4.5f), 1, 15);
    for (int i = 0; i < 20; i++) {
        const float a = i * CG_PI / 10;
        room_point(l3v(cosf(a) * 4.6f, deck + .1f, sinf(a) * 4.6f), 1, (i + (int)(t * 6)) % 5 ? 3 : 11);
    }
    for (int k = -2; k <= 2; k++) {                     /* the pad's centre line and cross */
        room_point(l3v(k * .9f, deck + .06f, 0), 1, 11);
        room_point(l3v(0, deck + .06f, k * .9f), 1, 11);
    }
    if (((int)(t * 2)) & 1) room_ball(l3v(B - .3f, deck + 3.5f, 4), .22f, b_red);
}
DEEP static void bay_lines(const l3_xform *s) {   /* deck plates three metres wide, wall panels, and the hull's own plates */
    const float B = BAY_B, deck = BAY_DECK;
    for (int i = -4; i <= 4; i++) {
        const float u = i * 3.f;
        room_line(l3v(u, deck, -B), l3v(u, deck, B), LAP_BLACK);
        room_line(l3v(-B, deck, u), l3v(B, deck, u), LAP_BLACK);
    }
    for (int i = 1; i < 4; i++)
        for (int k = -1; k <= 1; k += 2) {
            const float y = deck + i * 2.5f;
            room_line(l3v(-B, y, k * B), l3v(B, y, k * B), LAP_BLACK);
            room_line(l3v(k * B, y, -B), l3v(k * B, y, B), LAP_BLACK);
        }
    hull_seams(game_mesh(game_player_class()), s, 8, 0);
}
/* The bay over w x h cells at x, y. False: no memory for it. */
bool render_hangar(float t, int x, int y, int w, int h) {
    int across = w * 3 / 2 * 2, down = h * 3 / 2 * 3;       /* finer dots than characters have */
    if (across * down > 65536) { across = w * 2; down = h * 3; }
    if (!cg || !room_open_dots(across, down)) return false;
    prepare_walk();
    if (!hg_mesh.ntri) bay_build();
    const float B = BAY_B, top = BAY_TOP, deck = BAY_DECK;
    const float off = across < down * 5 / 4 ? 14.2f : 10.5f;    /* upright it stands off until the wing tips are in it */
    /* the burn: up fast, down slow; while it runs the camera swings round to a rear
       quarter to watch the drive (from the nose the flames were behind the hull) */
    const uint32_t now = lap_millis();
    static uint32_t heat_ms;
    static float bay_cam;
    const float dt = fminf(.1f, (now - heat_ms) / 1000.f);
    heat_ms = now;
    const bool burning = (int32_t)(bay_burn_until - now) > 0;
    const float want = burning ? (bay_burn_boost ? 1.4f : .9f) : 0;
    bay_heat += (want - bay_heat) * fminf(1, dt * (want > bay_heat ? 9 : 2.2f));
    bay_cam += ((burning || bay_heat > .15f ? 1.f : 0.f) - bay_cam) * fminf(1, dt * (burning ? 1.6f : .5f));
    const float base = fmodf(t * 9 + 140, 360), ease = bay_cam * bay_cam * (3 - 2 * bay_cam);
    float swing = fmodf(30 - base + 540, 360) - 180;                 /* the short way round to the rear quarter */
    const float yaw_deg = base + swing * ease, pitch_deg = 24 + 4 * ease;
    const float yaw = yaw_deg * CG_RAD, pitch = pitch_deg * CG_RAD;
    const l3_vec cam = l3v(-sinf(yaw) * cosf(pitch) * off, sinf(pitch) * off, cosf(yaw) * cosf(pitch) * off);   /* from the target */
    render_eye = l3_add(l3v(0, .6f, 0), cam);
    render_fwd = l3_norm(l3_scale(cam, -1));
    room_sun(l3v(-.55f, -1, -.35f), .34f, .22f);
    room_lamp(0, l3v(4.5f, top - 1.5f, 2.5f), .62f, 15);     /* the pad's flood, from one side: a bright flank and a dark one */
    room_lamp(1, l3v(-B + 4, 5, -B + 5), .55f, 20);          /* the control room's spill */
    /* a fill from the camera's side, low: the face you see is never the unlit one
       (seen from the nose with the ceiling flood behind it, the hull went black) */
    room_lamp(2, l3v(cam.x * 7.35f / off, 1.2f, cam.z * 7.35f / off), .22f, 14);
    /* the drive lights the bay behind it, flickering with the flame */
    const float flick = .8f + .2f * sinf(now * .05f) + .1f * sinf(now * .17f);
    room_lamp(3, l3v(0, .5f, 3.4f + bay_heat), bay_heat * .55f * flick, 6 + bay_heat * 10);
    room_fog(LAP_BLACK, 34, 64);         /* nearer, the far walls' feet went black right behind the hull */
    room_shadows(NULL, 0);
    room_begin(render_eye, render_fwd, 52);
    room_outline(LAP_BLACK, BAY_HULL, 15);
    room_mesh(&hg_mesh, NULL, AM_DARK, false);
    for (int i = 0; i < 6; i++) {                           /* a painted lane from the pad to the lift door; the control room's window */
        const float u = 7 + i * 1.6f;
        const l3_vec lane[4] = {l3v(u, deck + .02f, 4.2f), l3v(u + 1, deck + .02f, 4.2f), l3v(u + 1, deck + .02f, 3.8f), l3v(u, deck + .02f, 3.8f)};
        static const l3_vec window[4] = {{-9, 6.2f, -BAY_B + .02f}, {-9, 4.4f, -BAY_B + .02f}, {-3, 4.4f, -BAY_B + .02f}, {-3, 6.2f, -BAY_B + .02f}};
        static const uint16_t two[6] = {0, 1, 2, 0, 2, 3};
        const l3_mesh flat = {i < 5 ? lane : window, two, NULL, 4, 2};
        room_mesh(&flat, NULL, i < 5 ? b_hazard : b_window, true);
    }
    const l3_xform s = l3_pose(l3v(0, .3f, 0), l3_quat_euler(0, 0, 0), 2.1f);       /* your ship on the pad */
    {   /* its shadow on the deck: the hull itself, pressed flat, away from the flood */
        l3_mesh flat = *game_mesh(game_player_class());
        flat.mats = NULL;
        l3_xform down = s;
        for (int i = 3; i < 6; i++) down.m[i] *= .01f;
        down.m[9] -= .9f; down.m[10] = deck + .06f; down.m[11] -= .5f;
        room_mesh(&flat, &down, b_shade, true);
    }
    room_tag(BAY_HULL);
    room_mesh(hull_up_close(game_mesh(game_player_class()), b_panel, false), &s, b_steel, false);
    room_tag(0);
    bay_things(t);
    room_end();
    bay_lines(&s);
    drive_flame(NULL, l3v(0, .3f, 0), l3_quat_euler(0, 0, 0), 4.2f, bay_heat, 1);     /* a burn on the pad, the exhaust rolling out across the deck */
    room_image(x, y, w, h);
    return true;
}

/* The station's slot from inside: a long square corridor of ribs and light
   rows, guide lights running out along the deck, turning with the station.
   `k` goes 0 to 1 through it; leaving, the mouth opens on stars; arriving,
   the far end is the bright hangar. */
void render_tunnel(l3_scene *sc, float k, bool leaving) {
    if (!cg || !sc)
        return;
    if (cg->scene != sc || !cg->render_ready)
        prepare(sc);
    l3_outline(sc, LAP_BLACK);
    const float W = 7, H = 4, L = 150;          /* half width and height; length */
    k = cg_clamp(k, 0, 1);
    float z = 10 - k * (L + 6), roll = (leaving ? 1 : -1) * (20 + k * 50) * CG_RAD;
    l3_sun(sc, l3v(.2f, -1, -.2f), .22f, .1f);
    l3_lamp(sc, 0, l3v(0, 0, z - 8), .5f, 38);
    l3_lamp(sc, 1, l3v(0, 0, 0), 0, 1);
    l3_fog(sc, LAP_BLACK, 60, L + 40);         /* dark down the corridor, the far mouth still shows */
    l3_camera(sc, l3v(0, 0, z), l3v(0, 0, z - 10), 72);
    l3_camera_up(sc, l3v(sinf(roll), cosf(roll), 0));
    l3_begin(sc);
    box_at(sc, 0, -H - .4f, -L / 2, W, .4f, L / 2, m_deck);
    box_at(sc, 0, H + .4f, -L / 2, W, .4f, L / 2, m_wall);
    box_at(sc, -W - .4f, 0, -L / 2, .4f, H, L / 2, m_wall);
    box_at(sc, W + .4f, 0, -L / 2, .4f, H, L / 2, m_wall);
    for (int i = 0; i <= (int)(L / 10); i++) {      /* ribs: a frame every ten metres, a lamp in each corner */
        float zz = -i * 10.f;
        box_at(sc, 0, H - .25f, zz, W, .3f, .5f, AM_DARK);
        box_at(sc, 0, -H + .25f, zz, W, .3f, .5f, AM_DARK);
        box_at(sc, -W + .25f, 0, zz, .3f, H, .5f, AM_DARK);
        box_at(sc, W - .25f, 0, zz, .3f, H, .5f, AM_DARK);
        l3_point(sc, l3v(-W + .7f, H - .7f, zz), 2, 15);
        l3_point(sc, l3v(W - .7f, H - .7f, zz), 2, 15);
    }
    for (int i = 0; i < 64; i++) {                  /* guide lights: a pulse running out along the deck */
        float zz = -i * 2.4f;
        bool lit = ((i - (int)(k * 160)) % 8 + 8) % 8 == 0;
        uint8_t ink = lit ? (leaving ? 11 : 15) : 8;
        l3_point(sc, l3v(-W + 1.3f, -H + .05f, zz), lit ? 2 : 1, ink);
        l3_point(sc, l3v(W - 1.3f, -H + .05f, zz), lit ? 2 : 1, ink);
    }
    for (int i = -3; i <= 3; i++)                   /* hazard bands at both mouths */
        if (i & 1) {
            box_at(sc, i * 2.f, -H + .1f, -2, .9f, .1f, .6f, m_hazard);
            box_at(sc, i * 2.f, -H + .1f, -L + 2, .9f, .1f, .6f, m_hazard);
        }
    if (leaving)                                    /* space through the far mouth */
        for (int i = 0; i < 40; i++) {
            uint32_t r = cg_hash((uint32_t)i * 2654435761u);
            l3_point(sc, l3v((cg_unit(&r) * 2 - 1) * 9, (cg_unit(&r) * 2 - 1) * 6, -L - 8 - cg_unit(&r) * 20), 1, i % 3 ? LAP_WHITE : 15);
        }
    else                                            /* the hangar's light at the end */
        l3_quad(sc, l3v(-W, -H, -L), l3v(W, -H, -L), l3v(W, H, -L), l3v(-W, H, -L), m_flash);
    l3_end(sc);
}

/* One hull alone on black, turning, pushed sideways by `shift` so words fit beside it. */
void render_showcase(l3_scene *sc, int ship, float t, float shift, float back) {
    if (!cg || !sc)
        return;
    if (cg->scene != sc || !cg->render_ready)
        prepare(sc);
    l3_sun(sc, l3v(-.5f, -.6f, -.6f), .95f, .16f);
    l3_lamp(sc, 0, l3v(0, 0, 0), 0, 1);
    l3_camera(sc, l3v(shift, 3 * back, 11 * back), l3v(shift, 0, 0), 40);
    l3_camera_up(sc, l3v(0, 1, 0));
    l3_begin(sc);
    l3_xform s = l3_pose(l3v(0, 0, 0), l3_quat_euler(t * 20, 8, 0), 2.2f);
    l3_draw_mesh(sc, ship == SH_STATION ? art_mesh(ART_DODECA) : game_mesh((game_class)ship), &s, m_steel);
    l3_end(sc);
}

/* For the screen side's own scene extras (mesh commanders): a material by name. */
int render_material(int which) {
    switch (which) {
    case 1: return m_police;
    case 2: return m_gun;
    case 3: return m_fire;
    case 4: return m_flash;
    case 5: return m_rock;
    case 6: return m_moon;
    case 7: case 8: case 9: case 10: return m_star[which - 7];
    default: return m_steel;
    }
}
void (*render_extra)(l3_scene *sc);

/* One hull turning, centred `lift` units above the view's middle (a card on top of a list). */
void render_hull_card(l3_scene *sc, int ship, float t, float lift) {
    if (!cg || !sc)
        return;
    if (cg->scene != sc || !cg->render_ready)
        prepare(sc);
    const l3_mesh *m = game_mesh((game_class)ship);
    float r = 1;
    for (int k = 0; m && k < m->nv; k++) r = fmaxf(r, cg_len(m->v[k]));
    l3_sun(sc, l3v(-.5f, -.6f, -.6f), .95f, .2f);
    l3_lamp(sc, 0, l3v(0, 0, 0), 0, 1);
    l3_camera(sc, l3v(0, 2.2f * r - lift, 6.5f * r), l3v(0, -lift, 0), 40);
    l3_camera_up(sc, l3v(0, 1, 0));
    l3_begin(sc);
    l3_xform s = l3_pose(l3v(0, 0, 0), l3_quat_euler(t * 25, 10, 0), 1);
    l3_draw_mesh(sc, m, &s, m_steel);
    l3_end(sc);
}
