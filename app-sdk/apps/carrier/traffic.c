/* ADS-B copies become contacts; received trajectories remain separate from AI.
 */
#include "internal.h"
static bool prefix(const char *s, const char *p) { return !strncmp(s, p, strlen(p)); }
static bool military(const char *s) {
    return prefix(s, "RCH") || prefix(s, "REACH") || prefix(s, "DUKE") || prefix(s, "NAVY") ||
           prefix(s, "AF") || prefix(s, "RRR");
}
static bool airline(const char *s) {
    return s[0] >= 'A' && s[0] <= 'Z' && s[1] >= 'A' && s[1] <= 'Z' && s[2] >= 'A' && s[2] <= 'Z' &&
           s[3] >= '0' && s[3] <= '9';
}
bool game_aircraft_hostile(uint32_t id, int government) {
    return cg_hash(id) % 100 < (uint32_t)(28 - cg_clamp((float)government, 0, 7) * 3);
}
game_class game_aircraft_class(const lap_aircraft_t *a) {
    if (!a)
        return SH_ASP;
    if (military(a->callsign) || !strcmp(a->category, "A6"))
        return (cg_hash(a->icao) & 1) ? SH_VIPER : SH_KRAIT;
    if (a->category[0] == 'A')
        switch (a->category[1]) {
        case '1':
            return SH_SIDEWINDER;
        case '2':
            return SH_ADDER;
        case '3':
        case '4':
            return SH_COBRA;
        case '5':
            return (cg_hash(a->icao) & 1) ? SH_ANACONDA : SH_BOA;
        case '7':
            return a->callsign[0] ? SH_MORAY : SH_DRONE;
        default:
            break;
        }
    if (a->category[0] == 'B')
        switch (a->category[1]) {
        case '1':
        case '2':
            return SH_PROBE;
        case '4':
            return SH_WORM;
        case '6':
            return SH_DRONE;
        default:
            break;
        }
    if (airline(a->callsign))
        return SH_PYTHON;
    return a->callsign[0] ? SH_ADDER : SH_ASP;
}
int game_aircraft_faction(const lap_aircraft_t *a) {
    if (!a || !airline(a->callsign))
        return 0;
    return 1 + (int)(cg_hash((uint32_t)a->callsign[0] * 65536u + (uint32_t)a->callsign[1] * 256u +
                             a->callsign[2]) %
                     12);
}
int cg_register(const game_contact *c) {
    if (!c->active) return -1;
    game_view *v = &cg->v;
    int i;
    for (i = 0; i < v->registry_count; i++)
        if (v->registry[i].id == c->id)
            break;
    if (i == GAME_REGISTRY)
        return -1;
    if (i == v->registry_count) {
        v->registry_count++;
        v->registry[i].visits = 1;
    }
    game_registry_entry *e = &v->registry[i];
    e->id = c->id;
    memcpy(e->callsign, c->callsign, 9);
    e->ship_class = c->ship_class;
    e->faction = c->faction;
    e->altitude_ft = c->altitude_ft;
    e->speed_kt = c->aircraft_speed_kt;
    e->live = c->live;
    snprintf(e->name, sizeof(e->name), "%.15s", c->name);
    return i;
}
void cg_spawn(int i, uint32_t id, game_class type, game_role role, l3_vec p) {
    if (i < 0 || i >= GAME_CONTACTS || (cg->v.traffic_mode == 2 && !cg->importing))
        return;
    game_contact *c = &cg->v.contacts[i];
    /* A reused slot must not inherit AI, ordnance, dialogue or scan state. */
    if (cg->rescue_target == i) cg->rescue_target = -1;
    if (cg->v.talk.open && cg->v.talk.who == i) game_talk_close();
    for (int m=0;m<CG_MISSILES;m++) if (cg->missiles[m].target==i) cg->missiles[m].life=0;
    memset(&cg->encounter[i], 0, sizeof(cg->encounter[i]));
    cg->encounter_enemy[i] = -2;
    for(int j=0;j<GAME_CONTACTS;j++) if(cg->encounter_enemy[j]==i) cg->encounter_enemy[j]=-2;
    cg->cooldown[i] = 0;
    cg->dead_until[i] = 0;
    memset(c, 0, sizeof(*c));
    c->id = id;
    cg_name(c);
    cg->mapped[i] = false;
    cg->npc_control[i] = true;
    cg->police_origin[i] = role == ROLE_POLICE;
    cg->lane_out[i] = role == ROLE_TRADER && !(i & 1);
    cg->talk_used[i] = 0;
    c->active = true;
    c->ship_class = type;
    c->role = role;
    c->hostile = role == ROLE_PIRATE && !cg_friendly(id);
    c->faction = cg_hash(id) % 13;
    c->position = p;
    c->attitude = (l3_quat){0, 0, 0, 1};
    c->hull = game_ship(type)->hull;
    c->shield = game_ship(type)->shield;
    cg->contact_age[i] = 0;
    cg->provoked[i] = cg->crime[i] = false;
    cg->rescued[i] = false;
    memset(&cg->track[i], 0, sizeof(cg->track[i]));
    cg->anchor[i] = p;
    cg_combat_contact_init(i);
}
/* A real aircraft flies its own track over this sky: km east and north of the
   board, flown on by its last speed and heading until the next report. The ship
   steers after that track and never jumps to it. The sky stays where it was laid
   out; when the player leaves it behind, the next arrivals get a new one. */
#define SKY_LEFT   900.0f       /* the player is this far from the sky's middle: lay a new one */
#define SKY_LOST  2200.0f       /* a ship this far off jumps out, and comes in again closer */
#define FEED_GAP    12.0f       /* seconds without a report that count as one gap */
#define FEED_GAPS       4       /* this many, and a regular pilot has the ship */
#define FEED_LOST   60.0f
static l3_vec sky_at(float e, float n) {
    const float km = hypotf(e, n), range = fminf(100 + sqrtf(km) * 35, 850);
    return km > .01f ? l3v(e / km * range, 0, -n / km * range) : l3v(0, 0, -range);
}
static float flight_level(const game_contact *c) {
    return c->altitude_ft ? cg_clamp(((float)c->altitude_ft - 12000) * 0.008f, -110, 180) : 0;
}
/* The player had to do with it: talked, shot, was shot at. It is a pilot now,
   and reports only keep its papers up to date. */
static void own_pilot(int i) {
    cg->mapped[i] = false;
    cg->npc_control[i] = true;
    cg->track[i].own = true;
    cg->anchor[i] = cg->v.contacts[i].position;
}
static bool touched(int i) {
    const game_view *v = &cg->v;
    const game_contact *c = &v->contacts[i];
    const game_ship_stats *s = game_ship(c->ship_class);
    if (cg->provoked[i] || cg->talk_used[i] == c->id || (v->talk.open && v->talk.who == i)) return true;
    if (c->hull < s->hull || c->shield < s->shield - .5f) return true;
    return c->hostile && cg_encounter_enemy(i) == -1 &&
           cg_len(l3_sub(c->position, v->player.position)) < 260;
}
static void reported(int i, const lap_aircraft_t *a) {
    cg_track *t = &cg->track[i];
    if (a->has_track && a->has_speed) {
        const float kms = (float)a->speed_kt * 0.000514f, h = (float)a->track_deg * CG_RAD;
        t->ve = sinf(h) * kms;
        t->vn = cosf(h) * kms;
    }
    if (a->range_km < 0) {
        /* No position to go by: a place of its own, kept between reports. */
        if (!t->placed) {
            const uint32_t h = cg_hash(a->icao);
            const float at = (float)(h % 360) * CG_RAD, km = 4 + (float)(h >> 9 & 127);
            t->e = sinf(at) * km;
            t->n = cosf(at) * km;
        }
    } else if (!t->placed || !t->ranged || a->lat != t->lat || a->lon != t->lon) {
        /* The list repeats an old position until there is a new one. */
        t->e = sinf(a->bearing_deg * CG_RAD) * a->range_km;
        t->n = cosf(a->bearing_deg * CG_RAD) * a->range_km;
        t->lat = a->lat;
        t->lon = a->lon;
        t->ranged = true;
    }
    t->placed = true;
    /* The same report comes every second, a little older each time: a new one is much younger. */
    const float age = (float)a->age_ms / 1000;
    if (cg->contact_age[i] > FEED_GAP && age < cg->contact_age[i] - 3) t->gaps++;
    cg->contact_age[i] = age;
}
static void papers(game_contact *c, const lap_aircraft_t *a) {
    c->live = (a->icao & 0xFFFFF8) != 0xF00000;
    memcpy(c->callsign, a->callsign, 9);
    c->callsign[8] = 0;
    if (a->has_alt) c->altitude_ft = a->alt_ft;
    if (a->has_speed) c->aircraft_speed_kt = a->speed_kt;
    c->squawk = a->squawk;
    c->emergency = a->emergency;
}
static void import(const lap_aircraft_t *a) {
    game_view *v = &cg->v;
    int slot = -1;
    for (int i = 0; i < GAME_CONTACTS; i++) {
        if (v->contacts[i].id != a->icao) continue;
        if (!v->contacts[i].active) { if (cg->dead_until[i] > v->clock) return; continue; }
        if (cg->track[i].own) { papers(&v->contacts[i], a); return; }
        if (cg->mapped[i]) { slot = i; break; }
    }
    if (slot >= 0 && v->contacts[slot].jump_out > 0) return;
    if (slot < 0)
        for (int i = 0; i < GAME_CONTACTS; i++)
            if (!v->contacts[i].active && cg->dead_until[i] <= v->clock) {
                slot = i;
                break;
            }
    if (slot < 0) {
        /* Receiver snapshots have priority over simulated residents. */
        float farthest=-1;
        for (int i=0;i<GAME_CONTACTS;i++)
            if (!v->contacts[i].live && !cg->track[i].own && !(v->talk.open && v->talk.who==i)) {
                float d=cg_len(l3_sub(v->contacts[i].position,v->player.position));
                if (d>farthest) {farthest=d;slot=i;}
            }
    }
    if (slot < 0) return;
    bool fresh = v->contacts[slot].id != a->icao || !v->contacts[slot].active;
    game_class type = game_aircraft_class(a);
    game_role role = game_aircraft_hostile(a->icao, v->systems[v->system].government) ? ROLE_PIRATE
                     : type == SH_VIPER                                               ? ROLE_POLICE
                                                                                      : ROLE_TRADER;
    if (a->squawk == 7500 || a->emergency == 5)
        role = ROLE_PIRATE;
    else if (a->squawk == 7600 || a->emergency == 4)
        role = ROLE_DERELICT;
    else if (a->squawk == 7700 || a->emergency == 1 || a->emergency == 2 || a->emergency == 3 ||
             a->emergency == 6)
        role = ROLE_RESCUE;
    if (military(a->callsign) || !strcmp(a->category,"A6"))
        type=role==ROLE_PIRATE?SH_KRAIT:SH_VIPER;
    if (role == ROLE_PIRATE && (fresh || !v->contacts[slot].hostile) && !cg->provoked[slot] && cg_arcade_calm(slot)) role = ROLE_TRADER;
    if (fresh) {
        if (!cg->sky_set || cg->sky_system != v->system || cg_len(l3_sub(cg->sky, v->player.position)) > SKY_LEFT) {
            cg->sky = v->player.position;
            cg->sky_system = v->system;
            cg->sky_set = true;
        }
        cg->importing = true;
        cg_spawn(slot, a->icao, type, role, cg->sky);
        cg->importing = false;
        cg->track[slot].home = cg->sky;
    }
    cg->mapped[slot] = true;
    game_contact *c = &v->contacts[slot];
    reported(slot, a);
    if (fresh) {
        if (a->has_alt) c->altitude_ft = a->alt_ft;
        c->position = l3_add(cg->sky, sky_at(cg->track[slot].e, cg->track[slot].n));
        c->position.y += flight_level(c);
        c->heading = a->has_track ? a->track_deg : 0;
        c->attitude = l3_quat_euler(-c->heading, 0, 0);
    }
    if (role == ROLE_RESCUE && (cg->rescued[slot] || cg_friendly(c->id)))
        role = ROLE_TRADER;
    if (fresh || c->squawk != a->squawk || c->emergency != a->emergency) {
        if (role == ROLE_RESCUE)
            cg_message("Distress call: supplies requested.");
        if (role == ROLE_DERELICT) {
            cg_message("Silent derelict: cargo ejected.");
            for (int k = 0; k < CG_CANS; k++)
                if (cg->cans[k].life <= 0) {
                    cg->cans[k] = (cg_can){c->position, 120, 11};
                    break;
                }
        }
        if (a->squawk == 7500 || a->emergency == 5)
            cg_message("Hijacked contact: bounty authorized.");
    }
    c->role = cg->provoked[slot] && !cg->police_origin[slot] ? ROLE_PIRATE : role;
    c->hostile = (role == ROLE_PIRATE || cg->provoked[slot]) && !cg_friendly(c->id);
    c->faction = game_aircraft_faction(a);
    c->ship_class = type;
    papers(c, a);
    if (a->has_track) c->heading = a->track_deg;
    cg_register(c);
}
void cg_traffic(float dt) {
    game_view *v = &cg->v;
    cg->poll += dt;
    if (cg->poll >= 1) {
        cg->poll = fmodf(cg->poll, 1);
        int n = v->traffic_mode == 1 ? 0 : lap_aircraft(cg->aircraft, 16);
        for (int i = 0; i < n; i++)
            if (cg->aircraft[i].age_ms < 30000 &&
                (v->traffic_mode != 2 || (cg->aircraft[i].icao & 0xFFFFF8) != 0xF00000))
                import(&cg->aircraft[i]);
    }
    cg_encounters(dt);
    for (int i = 0; i < GAME_CONTACTS; i++) {
        game_contact *c = &v->contacts[i];
        if (!c->active || !cg->mapped[i] || c->jump_out > 0)
            continue;
        cg->contact_age[i] += dt;
        if(!cg->fighters[i].initialized || cg->fighters[i].id!=c->id) cg_combat_contact_init(i);
        if (touched(i)) {
            own_pilot(i);
            continue;
        }
        cg_track *t = &cg->track[i];
        if (cg->contact_age[i] > FEED_LOST || t->gaps >= FEED_GAPS) {
            /* Too thin a feed to follow: a regular pilot flies on from here. */
            if (v->traffic_mode == 2) cg_depart(i);
            else { own_pilot(i); c->live = false; }
            continue;
        }
        if (cg_len(l3_sub(c->position, v->player.position)) > SKY_LOST) {
            cg_depart(i);
            continue;
        }
        if (c->role == ROLE_DERELICT) {
            c->velocity = l3v(0, 0, 0);
            c->speed = 0;
            continue;
        }
        t->e += t->ve * dt;
        t->n += t->vn * dt;
        const l3_vec now = sky_at(t->e, t->n), next = sky_at(t->e + t->ve, t->n + t->vn);
        l3_vec off = l3_sub(l3_add(t->home, now), c->position);
        off.y += flight_level(c);
        const float far = cg_len(off), most = 14;       /* what it may fly beside its track */
        off = l3_scale(off, far * .15f > most ? most / far : .15f);
        l3_vec want = l3_add(l3_sub(next, now), off);
        const float fast = cg_len(want);
        if (fast > 32) want = l3_scale(want, 32 / fast);    /* right overhead the bearing spins */
        c->velocity = l3_add(c->velocity, l3_scale(l3_sub(want, c->velocity), fminf(1, dt * .8f)));
        c->speed = cg_clamp((float)c->aircraft_speed_kt * 0.045f, 0, 45);      /* its engines, as reported */
        c->position = l3_add(c->position, l3_scale(c->velocity, dt));
        c->attitude = l3_quat_slerp(c->attitude, l3_quat_euler(-c->heading, 0, 0), fminf(1, dt * 1.2f));
    }
}
void cg_contacts(void) {
    game_view *v = &cg->v;
    v->contact_count = 0;
    l3_vec right = l3_quat_rotate(v->player.attitude, l3v(1, 0, 0)), forward = cg_forward();
    for (int i = 0; i < GAME_CONTACTS; i++)
        if (v->contacts[i].active) {
            game_contact *c = &v->contacts[i];
            l3_vec d = l3_sub(c->position, v->player.position);
            c->range = cg_len(d);
            c->height = d.y;
            c->bearing = atan2f(l3_dot(d, right), l3_dot(d, forward)) / CG_RAD;
            c->detectable=v->player.modules[MODULE_SENSORS]>0 &&
                c->range<cg->rules.combat.defence[CF_SCAN_RANGE]*v->player.modules[MODULE_SENSORS] &&
                game_poi_detectable(v->player.position,c->position);
            if(c->detectable) v->contact_count++;
        }
    if(v->player.modules[MODULE_SENSORS]<=0) {v->selected=-1;v->subtarget=-1;return;}
    if (v->selected < 0 || !v->contacts[v->selected].active)
        game_target_nearest(true);       /* never an innocent: a careless shot would make a criminal */
}
