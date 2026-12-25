/* ARCADE: the same game with the sharp edges off. The ship levels itself, the guns
 * help and fire on their own, one press trades a whole hold, being shot down costs
 * seconds, and the pirates start slow and learn as you rise. PILOT never comes here:
 * every hook in the other files asks cg->arcade.on first. */
#include "internal.h"
#include "lap_steer.h"

void game_set_arcade(bool on) {
    if (!cg || cg->arcade.on == on) return;
    cg->arcade.on = on;
    cg->arcade.fire = false;
    cg->v.revision++;
}
#define HAND_S 4.f      /* this long after his last touch of the stick the flying is still his */
bool game_arcade(void) { return cg && cg->arcade.on; }
int game_first_flight(void) { return cg ? cg->arcade.step : 0; }

/* Somebody new is in space at once: out of the slot with a hold already filled. */
void game_first_start(void) {
    if (!cg || !cg->arcade.on || !cg->v.player.docked) return;
    game_deal d;
    game_trade_go(&d);
    for (int i = 0; i < GAME_CONTACTS; i++)     /* nobody shoots at him before he has moved */
        if (cg->v.contacts[i].active && cg->v.contacts[i].hostile) {
            if (cg->v.contacts[i].live) { cg->v.contacts[i].hostile = false; cg->v.contacts[i].role = ROLE_TRADER; continue; }
            cg->v.contacts[i].active = false;
            cg->dead_until[i] = cg->v.clock + 90;
        }
    cg->arcade.step = 1;
    cg->arcade.step_time = 0;
    game_action_press(ACT_LAUNCH);
}

/* ---- flying ------------------------------------------------------------------ */

/* Turn left and right about the world's up, not the ship's, lean into it and come back
   level. pitch and yaw are the stick as everywhere else; nobody has to know roll. */
void cg_arcade_turn(float turn, float dt) {
    game_view *v = &cg->v;
    game_player *p = &v->player;
    float yaw = p->yaw, pitch = p->pitch;
    /* the nose leans towards a target the player is already bringing to the cross */
    const int t = v->selected;
    if (t >= 0 && v->contacts[t].active && v->contacts[t].hostile && v->aim_valid && !p->cruising) {
        const l3_vec f = cg_forward(), to = l3_sub(v->aim_point, p->position);
        if (cg_len(to) < cg->rules.laser_range)
            lap_steer_pull(&yaw, &pitch, atan2f(to.x, -to.z) - atan2f(f.x, -f.z),
                           atan2f(to.y, hypotf(to.x, to.z)) - atan2f(f.y, hypotf(f.x, f.z)), 30);
    }
    p->attitude = lap_steer_level(p->attitude, yaw, pitch, turn, 28, dt);
}

/* The ground and the star push back instead of ending the game, and it costs shield first. */
bool cg_arcade_ground(l3_vec centre, float radius, const char *said) {
    if (!cg->arcade.on) return false;
    game_player *p = &cg->v.player;
    l3_vec out = l3_norm(l3_sub(p->position, centre));
    float impact = fmaxf(0, -l3_dot(p->velocity, out)), full = game_player_ship()->hull;
    p->position = l3_add(centre, l3_scale(out, radius));
    p->velocity = l3_add(l3_sub(p->velocity, l3_scale(out, l3_dot(p->velocity, out))), l3_scale(out, 20 + impact * .5f));
    if (impact > 4) {
        const float was = fminf(p->shield_fore, p->shield_aft);
        p->shield_fore = fmaxf(0, p->shield_fore - impact);
        p->shield_aft = fmaxf(0, p->shield_aft - impact);
        if (was < impact && p->hull > full * .25f) p->hull = fmaxf(full * .25f, p->hull - full * .1f);
        cg_message(said);
    }
    return true;
}

/* ---- the fight ------------------------------------------------------------------ */

/* What an enemy's shot is worth: half at the start, more than PILOT at the top. */
float cg_arcade_threat(void) {
    static const float by_rank[9] = {.45f, .6f, .8f, 1, 1.15f, 1.3f, 1.45f, 1.6f, 1.75f};
    int r = cg->v.player.rank > 8 ? 8 : cg->v.player.rank;
    return by_rank[r];
}
int cg_arcade_pack(int n) {
    if (!cg->arcade.on) return n;
    int most = cg->arcade.step ? 1 : 1 + cg->v.player.rank;
    return n < most ? n : most;
}
bool cg_arcade_safe(void) { return cg->arcade.on && cg->arcade.grace > 0; }
/* A stray shot never makes a criminal: only what the player picked himself is hurt. */
bool cg_arcade_spares(int target) {
    const game_contact *c = &cg->v.contacts[target];
    return cg->arcade.on && !c->hostile && cg->arcade.pick != c->id &&
           !(cg->encounter[target].kind == CE_SMUGGLERS && c->role == ROLE_TRADER);
}
void game_pick(int contact) {
    if (!cg || contact < 0 || contact >= GAME_CONTACTS || !cg->v.contacts[contact].active) return;
    cg->v.selected = contact;
    cg->arcade.pick = cg->v.contacts[contact].id;
    cg->arcade.pick_age = 0;
}

/* Who fired the last shot that hurt, so losing the ship says why. */
void cg_arcade_blame(game_damage_type type, l3_vec source) {
    if ((int)type < 0) { snprintf(cg->foe, sizeof cg->foe, "Broken up in a crash"); return; }
    int best = -1;
    float near = 1e9f;
    for (int i = 0; i < GAME_CONTACTS; i++) {
        const game_contact *c = &cg->v.contacts[i];
        float d = cg_len(l3_sub(c->position, source));
        if (c->active && c->hostile && d < near) { near = d; best = i; }
    }
    if (best >= 0) snprintf(cg->foe, sizeof cg->foe, "Shot down by %.20s", cg->v.contacts[best].name[0] ? cg->v.contacts[best].name : "a pirate");
}
const char *cg_arcade_reason(void) {
    return cg->foe[0] ? cg->foe : "The ship broke up";
}

static int nearest_foe(float range) {
    int best = -1;
    for (int i = 0; i < GAME_CONTACTS; i++) {
        const game_contact *c = &cg->v.contacts[i];
        if (!c->active || !c->hostile || c->jump_out > 0) continue;
        float d = cg_len(l3_sub(c->position, cg->v.player.position));
        if (d < range) { range = d; best = i; }
    }
    return best;
}

static void first_flight(float dt) {
    game_view *v = &cg->v;
    game_player *p = &v->player;
    cg->arcade.step_time += dt;
    if (cg->arcade.step == 1) {         /* a line of lights out from the slot */
        while (cg->arcade.light < CG_LIGHTS) {
            l3_vec d = l3_sub(cg_arcade_light(cg->arcade.light), p->position);
            if (cg_len(d) < 45 || l3_dot(d, l3v(0, 0, -1)) < 0) cg->arcade.light++;
            else break;
        }
        if (cg->arcade.light >= CG_LIGHTS || cg->arcade.step_time > 40) {
            /* one slow pirate, dead ahead */
            for (int i = 16; i < GAME_CONTACTS; i++) if (!v->contacts[i].active) {
                l3_vec at = l3_add(p->position, l3_scale(cg_forward(), 380));
                cg_spawn(i, cg->next_id++, SH_KRAIT, ROLE_PIRATE, l3_add(at, l3v(30, 15, 0)));
                game_contact *c = &v->contacts[i];
                c->hostile = true;
                cg->provoked[i] = cg->crime[i] = cg->police_origin[i] = false;
                c->hull *= .7f;
                c->shield *= .5f;
                cg->encounter[i] = (cg_encounter_contact){.kind = CE_PIRATES, .life = 300};
                cg->encounter_enemy[i] = -1;
                cg_message("Pirate ahead. Bring him into the cross.");
                break;
            }
            cg->arcade.step = 2;
            cg->arcade.step_time = 0;
        }
    } else if (cg->arcade.step == 2 && nearest_foe(2500) < 0 && cg->arcade.step_time > 2) {
        cg->arcade.step = 0;            /* from here on the game is the game */
    }
}

/* Not another live aircraft as a pirate now: the first flight, a pause after each fight
   and arrival, and never two at once. */
bool cg_arcade_calm(int slot) {
    if (!cg->arcade.on) return false;
    if (cg->arcade.step || cg->arcade.quiet > 0) return true;
    for (int i = 0; i < GAME_CONTACTS; i++)
        if (i != slot && cg->v.contacts[i].active && cg->v.contacts[i].hostile) return true;
    return false;
}

/* The port list says calm, rough or lawless, and that is what one meets: the lawless ones
   pay more because somebody waits there more often than not. */
void cg_arcade_arrival(void) {
    static const uint8_t percent[8] = {80, 80, 45, 45, 10, 10, 10, 10};
    cg->arcade.ambush = 0;
    cg->arcade.quiet = fmaxf(cg->arcade.quiet, 30);
    if (cg->arcade.on) cg->v.player.throttle = .6f;     /* in at a flying speed, not a crawl */
    if (cg->arcade.on && !cg->arcade.step && cg_hash(cg->v.galaxy_seed ^ (uint32_t)cg->v.market_day * 2654435761u ^ (uint32_t)cg->v.system) % 100 < percent[cg->v.systems[cg->v.system].government & 7]) cg->arcade.ambush = 1.5f;
}

/* On the pad: what the run pays beyond the price of the goods. */
static void arrived(void) {
    game_view *v = &cg->v;
    game_player *p = &v->player;
    game_deal *d = &cg->arcade.deal;
    char s[80];
    if (d->danger > 0 && d->destination == v->system && d->good >= 0 && p->cargo[d->good] >= d->amount) {
        p->credits += (uint32_t)d->danger;
        snprintf(s, sizeof s, "Danger pay for this port: %d cr.", d->danger);
        cg_message(s);
        d->danger = 0;
    }
    int worth = 0;
    for (int g = 0; g < GAME_GOODS; g++) worth += p->cargo[g] * v->market[g].price;
    if (cg->arcade.own > cg->arcade.way * .5f && worth >= 10) {
        p->credits += (uint32_t)(worth / 10);
        snprintf(s, sizeof s, "You flew her in yourself: %d cr on top.", worth / 10);
        cg_message(s);
    }
}

void cg_arcade_update(float dt) {
    if (!cg->arcade.on) return;
    game_view *v = &cg->v;
    game_player *p = &v->player;
    cg->arcade.fire = false;
    cg->arcade.grace = fmaxf(0, cg->arcade.grace - dt);
    cg->arcade.pick_age += dt;
    cg->arcade.hand_age += dt;
    cg->arcade.quiet = nearest_foe(1500) >= 0 ? 90 : fmaxf(0, cg->arcade.quiet - dt);
    if (p->docked || p->dead) {
        if (p->docked) {
            cg->arcade.step = 0;
            cg->arcade.out = false;
            if (cg->arcade.way > 0) arrived();
        }
        cg->arcade.own = cg->arcade.way = 0;
        return;
    }
    if (v->jump != JUMP_IDLE) cg->arcade.own = cg->arcade.way = 0;
    else if (!p->docking) {             /* the pad is the computer's; the way there is his if he wants it */
        cg->arcade.way += dt;
        if (cg->arcade.hand_age < HAND_S) cg->arcade.own += dt;
    }
    if (cg->arcade.step) first_flight(dt);
    if (cg->arcade.ambush > 0 && v->jump == JUMP_IDLE && !p->docking && (cg->arcade.ambush -= dt) <= 0 && cg_encounter_spawn(CE_PIRATES))
        cg_message("Somebody was waiting here. Fight or run for the port.");
    /* flying at the station is asking to land there */
    l3_vec port = l3_sub(v->contents.station, p->position);
    cg->arcade.out = cg_len(port) > 600 || cg->arcade.out;
    if (cg->arcade.out && !p->docking && cg_len(port) < 450 && nearest_foe(700) < 0 && l3_dot(port, p->velocity) > .93f * cg_len(port) * cg_len(p->velocity) && game_can_dock()) {
        cg->arcade.out = false;
        game_dock();
    }
    for (int i = 0; i < GAME_MODULES; i++) p->modules[i] = fmaxf(.4f, p->modules[i]);   /* hurt, never dead in the water */
    p->canopy = fmaxf(.3f, p->canopy);
    if (p->cruising || v->jump != JUMP_IDLE) return;
    int foe = nearest_foe(900), t = v->selected;
    bool his = t >= 0 && v->contacts[t].active && v->contacts[t].id == cg->arcade.pick && cg->arcade.pick_age < 12;
    if (foe >= 0 && !his && !(t >= 0 && v->contacts[t].active && v->contacts[t].hostile)) v->selected = t = foe;
    /* the guns open up by themselves on an enemy in the cross, and rest before they cook */
    if (p->heat > 80) cg->arcade.hot = true;
    if (p->heat < 45) cg->arcade.hot = false;
    if (cg->arcade.hand_age < HAND_S &&    /* for a pilot who steers; on its own the ship only holds him in the cross */
        t >= 0 && v->contacts[t].active && v->contacts[t].hostile && v->contacts[t].jump_out <= 0 && !p->docking &&
        !cg->arcade.hot && !cg->arcade.hold_fire && v->aim_assisted && v->contacts[t].range < cg->rules.laser_range * .95f)
        cg->arcade.fire = true;
    /* loose cargo comes aboard on touch */
    for (int i = 0; i < CG_CANS; i++) {
        cg_can *c = &cg->cans[i];
        if (c->life <= 0 || game_cargo_used() >= game_cargo_capacity()) continue;
        l3_vec d = l3_sub(p->position, c->p);
        float r = cg_len(d);
        if (r < 90) c->p = l3_add(c->p, l3_scale(d, fminf(1, dt * 1.6f)));
        if (r < 28) v->scooping = true;
    }
}
/* While the drive is being lined up the guns stay quiet: a shot would stop the jump. */
void game_hold_fire(bool on) { if (cg) cg->arcade.hold_fire = on; }

/* ---- shot down ---------------------------------------------------------------------- */

uint32_t game_again_cost(void) {
    if (!cg) return 0;
    uint32_t tenth = cg->v.player.credits / 10;
    return tenth < 500 ? tenth : 500;
}
/* Back outside the station in the same ship, load and contracts kept. */
bool game_again(void) {
    if (!cg || !cg->arcade.on || !cg->v.player.dead) return false;
    game_view *v = &cg->v;
    game_player *p = &v->player;
    uint32_t cost = game_again_cost();
    p->credits -= cost;
    p->dead = p->docked = p->docking = p->firing = p->firing2 = p->cruising = false;
    p->hull = game_player_ship()->hull;
    for (int i = 0; i < GAME_MODULES; i++) p->modules[i] = 1;
    p->canopy = 1;
    p->oxygen = cg->rules.combat.defence[CF_OXYGEN];
    p->shield_fore = p->shield_aft = game_player_ship()->shield * ((p->equipment & (1u << EQ_SHIELD)) ? 1.5f : 1);
    p->shield_reboot[0] = p->shield_reboot[1] = 0;
    p->energy = p->weapon_capacitor = 100;
    p->heat = p->cabin_heat = p->heat_level = 0;
    if (p->missiles < 2 && p->pylons >= 2) p->missiles = 2;
    for (int i = 0; i < GAME_CONTACTS; i++)
        if (v->contacts[i].active && v->contacts[i].hostile && !v->contacts[i].live && !cg->mapped[i]) {
            v->contacts[i].active = false;
            cg->dead_until[i] = v->clock + 5;
        }
    cg_combat_reset();
    v->selected = -1;
    v->jump = JUMP_IDLE;
    v->jump_progress = 0;
    p->position = l3_add(v->contents.station, l3v(60, 40, -620));
    p->attitude = lap_steer_face(l3_sub(v->contents.station, p->position), 0);
    p->velocity = l3v(0, 0, 0);
    p->throttle = .5f;
    cg->alarm_hull = p->hull;
    cg->foe[0] = 0;
    cg->arcade.grace = 10;
    cg->arcade.step = 0;
    if (cg->encounter_due < 40) cg->encounter_due = 40;
    cg_actions();
    char s[80];
    snprintf(s, sizeof s, "Picked up and patched. %u cr. Cargo and contracts are safe.", (unsigned)cost);
    cg_message(s);
    return true;
}

/* ---- trade in one press ---------------------------------------------------------------- */

/* Calm enough for somebody new: law and order keeps the pirates few (choose() in encounters.c). */
static bool calm(int system) { return cg->v.systems[system].government >= 4; }
/* The best hold for each place one jump from here: what the money and the space allow,
   legal goods only, sold at the other end at tomorrow's price. Kept: one calm and short,
   the best of the calm ones, and the best of those where pirates wait. */
static int find_offers(game_deal out[GAME_OFFERS]) {
    const game_view *v = &cg->v;
    const game_player *p = &v->player;
    for (int k = 0; k < GAME_OFFERS; k++) out[k] = (game_deal){.destination = -1, .good = -1};
    int room = game_cargo_capacity();   /* what is aboard goes first */
    float money = (float)p->credits - game_refuel_cost();
    for (int g = 0; g < GAME_GOODS; g++) money += (float)p->cargo[g] * v->market[g].price;
    game_deal near = {.destination = -1};
    for (int i = 0; i < GAME_SYSTEMS; i++) {
        float ly = game_distance(&v->systems[v->system], &v->systems[i]);
        if (i == v->system || ly > p->fuel_max) continue;
        int extra = 0;                  /* a contract that goes there counts too */
        for (int m = 0; m < 6; m++)
            if (v->missions[m].accepted && !v->missions[m].done && !v->missions[m].failed && v->missions[m].destination == i)
                extra += (int)v->missions[m].reward;
        game_deal d = {.destination = -1};
        int best = 0;
        for (int g = 0; g < GAME_GOODS; g++) {
            const game_market_item *it = &v->market[g];
            if (it->illegal || it->price <= 0) continue;
            int n = it->stock + p->cargo[g];
            if (n > room) n = room;
            if ((float)n * it->price > money) n = (int)(money / it->price);
            if (n <= 0) n = 0;
            int gain = (game_price(&v->systems[i], g, v->market_day + 1) - it->price) * n + extra;
            if (gain > best) {
                best = gain;
                d = (game_deal){.destination = i, .good = g, .amount = n, .cost = n * it->price, .profit = gain, .ly = ly};
            }
        }
        if (d.destination < 0) continue;
        const int gov = v->systems[i].government;
        d.danger = gov < 2 ? d.profit / 2 + d.cost / 4 : gov < 4 ? d.profit / 4 + d.cost / 8 : 0;     /* the pirates there are real, so is the pay */
        d.profit += d.danger;
        if (calm(i) && ly < p->fuel_max * .5f && (near.destination < 0 || d.profit > near.profit)) near = d;
        const int k = gov < 4 ? 2 : 1;
        if (out[k].destination < 0 || d.profit > out[k].profit) out[k] = d;
    }
    out[0] = near.destination >= 0 ? near : out[1].destination >= 0 ? out[1] : out[2];
    /* the calm one is not listed twice */
    int n = out[0].destination >= 0;
    if (out[1].destination >= 0 && out[2].profit <= out[1].profit) out[2].destination = -1;     /* nobody goes where pirates wait for less */
    for (int k = 1; k < GAME_OFFERS; k++)
        if (out[k].destination >= 0 && out[k].destination != out[0].destination) out[n++] = out[k];
    for (int k = n; k < GAME_OFFERS; k++) out[k].destination = -1;
    return n;
}
/* Sell what is aboard, refuel, repair, rearm, buy that hold and plot the way. */
bool game_trade_go(game_deal *done) {
    if (!cg || !cg->v.player.docked || cg->v.player.dead) return false;
    game_player *p = &cg->v.player;
    uint32_t before = p->credits;
    int sold = 0;
    for (int g = 0; g < GAME_GOODS; g++) {
        int n = p->cargo[g];
        if (!n || cg->v.market[g].illegal) continue;    /* contraband stays his own decision */
        if (game_market_sell(g, n)) sold += n;
    }
    uint32_t takings = p->credits - before;
    int fuel = p->fuel < p->fuel_max * .98f ? (int)game_refuel_cost() : 0;
    if (!game_refuel()) {                               /* broke: enough to reach the next port, on the house */
        float units = p->credits / fmaxf(1, cg->rules.fuel_price);
        p->fuel = fminf(p->fuel_max, fmaxf(p->fuel + units, p->fuel_max * .6f));
        p->credits = 0;
        fuel = 0;
    }
    game_repair();
    if (game_rearm_cost() < p->credits / 6) game_rearm();
    game_deal now[GAME_OFFERS], d;
    int n = find_offers(now), k = cg->arcade.pick_offer;
    bool found = n > 0;
    d = now[k < n ? k : 0];
    cg->arcade.pick_offer = 0;
    if (found && d.amount > 0) found = game_market_buy(d.good, d.amount) || d.amount == 0;
    if (found) game_plot_jump(d.destination);
    d.sold = sold;
    d.takings = (int)takings;
    d.fuel = fuel;
    cg->arcade.deal = d;
    if (done) *done = d;
    char s[80];
    if (sold) snprintf(s, sizeof s, "Sold %d t for %u cr. %s", sold, (unsigned)takings, found ? "New load aboard." : "");
    else snprintf(s, sizeof s, "%s", found ? "Load aboard, route plotted." : "Nothing here worth hauling today.");
    cg_message(s);
    cg->arcade.traded = cg->v.market_day + 1;
    game_save();
    return found || sold;
}
const game_deal *game_last_deal(void) { return game_traded() ? &cg->arcade.deal : NULL; }
int game_offers(const game_deal **out) {
    if (!cg || !cg->v.player.docked) return 0;
    uint32_t key = cg_hash(cg->v.player.credits) ^ cg_hash((uint32_t)cg->v.system * 977u + cg->v.market_day * 13u + 1u);
    for (int g = 0; g < GAME_GOODS; g++) key = cg_hash(key + (uint32_t)cg->v.player.cargo[g]);
    if (key != cg->arcade.offer_for) {
        cg->arcade.offer_for = key;
        find_offers(cg->arcade.offer);
        cg->arcade.pick_offer = 0;
    }
    int n = 0;
    while (n < GAME_OFFERS && cg->arcade.offer[n].destination >= 0) n++;
    if (out) *out = cg->arcade.offer;
    return n;
}
int game_offer_pick(int offer) {
    if (!cg) return 0;
    if (offer >= 0 && offer < game_offers(NULL)) cg->arcade.pick_offer = offer;
    return cg->arcade.pick_offer;
}
void game_hands_on(void) { if (cg) cg->arcade.hand_age = 0; }
/* What a win pays: the whole bounty to a pilot, half when the computer did the flying. */
uint32_t cg_arcade_bounty(uint32_t full) { return cg->arcade.on && cg->arcade.hand_age > HAND_S ? full / 2 : full; }
bool game_traded(void) { return cg && cg->arcade.traded == cg->v.market_day + 1 && game_cargo_used() > 0; }

/* ---- the one next thing ---------------------------------------------------------------------- */

l3_vec cg_arcade_light(int i) {
    static const float way[CG_LIGHTS][3] = {{0, 0, -190}, {18, 6, -290}, {52, 14, -390}, {60, 4, -490}, {30, -4, -590}, {0, 0, -690}};
    return l3_add(cg->v.contents.station, l3v(way[i][0], way[i][1], way[i][2]));
}

bool game_next_goal(game_goal *out) {
    if (!cg || !out) return false;
    const game_view *v = &cg->v;
    const game_player *p = &v->player;
    *out = (game_goal){.kind = GOAL_NONE, .index = -1};
    if (p->dead) { out->kind = GOAL_AGAIN; return true; }
    if (p->docked) {
        out->kind = game_traded() && v->plotted >= 0 ? GOAL_LAUNCH : GOAL_TRADE;
        return true;
    }
    if (v->jump != JUMP_IDLE) return false;
    if (cg->arcade.step == 1 && cg->arcade.light < CG_LIGHTS) {
        *out = (game_goal){GOAL_LIGHTS, cg_arcade_light(cg->arcade.light), 12, cg->arcade.light};
        return true;
    }
    int foe = nearest_foe(1100);
    if (foe >= 0) {
        *out = (game_goal){GOAL_FIGHT, v->contacts[foe].position, game_ship(v->contacts[foe].ship_class)->radius, foe};
        return true;
    }
    if (game_cargo_used() < game_cargo_capacity()) {
        float near = 500;
        for (int i = 0; i < CG_CANS; i++) {
            float d = cg_len(l3_sub(cg->cans[i].p, p->position));
            if (cg->cans[i].life > 0 && d < near) { near = d; *out = (game_goal){GOAL_CARGO, cg->cans[i].p, 4, i}; }
        }
        if (out->kind) return true;
    }
    for (int m = 0; m < 6; m++) {       /* a contract with something to do right here */
        game_mission_marker k;
        if (!v->missions[m].accepted || v->missions[m].ready || !game_mission_target(m, &k) || !k.local || k.kind == MARK_STATION) continue;
        *out = (game_goal){GOAL_MISSION, k.position, k.radius, m};
        return true;
    }
    if (v->plotted >= 0 && v->plotted_ly <= p->fuel) {
        l3_vec d;
        if (game_jump_direction(&d)) {
            *out = (game_goal){GOAL_JUMP, l3_add(p->position, l3_scale(d, 9000)), 0, v->plotted};
            return true;
        }
    }
    *out = (game_goal){GOAL_LAND, v->contents.station, 48, 0};
    return true;
}
