/* CARRIER's live aircraft: a place of their own, no jumps, flown on without a feed. */
#include <assert.h>
#include <stdio.h>
#include <time.h>
#include "../apps/carrier/internal.h"

static lap_aircraft_t air[16];
static int nair;
static uint32_t ms = 1000;
int lap_aircraft(lap_aircraft_t *o, int max) { const int n = nair < max ? nair : max; memcpy(o, air, sizeof(*o) * (size_t)n); return n; }
int lap_ble_devices(lap_ble_dev_t *o, int max) { (void)o; (void)max; return 0; }
void lap_ble_scan(bool on) { (void)on; }
int lap_file_open(const char *p, const char *m) { (void)p; (void)m; return -1; }
void lap_file_close(int f) { (void)f; }
int lap_file_read(int f, void *b, size_t n) { (void)f; (void)b; (void)n; return -1; }
int lap_file_write(int f, const void *b, size_t n) { (void)f; (void)b; (void)n; return -1; }
long lap_file_size(const char *f) { (void)f; return -1; }
bool lap_gps(lap_gps_t *g) { memset(g, 0, sizeof(*g)); return false; }
int lap_mesh_nodes(lap_mesh_node_t *o, int max) { (void)o; (void)max; return 0; }
uint32_t lap_millis(void) { return ms; }
void lap_time(lap_time_t *t) { memset(t, 0, sizeof(*t)); }
int lap_wifi_aps(lap_wifi_ap_t *o, int max) { (void)o; (void)max; return 0; }
bool lap_wifi_scan(void) { return false; }
void cg_render_reset(void) {}                       /* render.c, not linked here */

/* An airliner 20 km north-east at 450 kt, to the south. */
static void plane(int i, uint32_t icao, float km_e, float km_n, float kt, float track)
{
    lap_aircraft_t *a = &air[i];
    memset(a, 0, sizeof(*a));
    a->icao = icao;
    snprintf(a->callsign, sizeof(a->callsign), "TST%d", 100 + i);
    a->has_pos = a->has_alt = a->has_speed = a->has_track = true;
    a->lat = 10 + km_n / 111.0f; a->lon = 20 + km_e / 109.0f;
    a->alt_ft = 30000; a->speed_kt = (int16_t)kt; a->track_deg = (int16_t)track;
    memcpy(a->category, "A3", 3);
    a->range_km = hypotf(km_e, km_n);
    a->bearing_deg = fmodf(atan2f(km_e, km_n) / CG_RAD + 360, 360);
}
static uint32_t peaceful(uint32_t id) { while (game_aircraft_hostile(id, cg->v.systems[cg->v.system].government)) id++; return id; }
static int slot_of(uint32_t id) { for (int i = 0; i < GAME_CONTACTS; i++) if (cg->v.contacts[i].active && cg->v.contacts[i].id == id) return i; return -1; }

#define DT (1.0f / 20)
static float jump_max, turn_max;
static void fly(uint32_t id, float seconds, void (*each)(float))
{
    int s = slot_of(id);
    l3_vec was = s >= 0 ? cg->v.contacts[s].position : l3v(0, 0, 0);
    for (float t = 0; t < seconds; t += DT) {
        if (each) each(t);
        cg->v.clock += DT;
        cg_traffic(DT);
        const int now = slot_of(id);
        if (now >= 0 && now == s) {
            const float d = cg_len(l3_sub(cg->v.contacts[s].position, was));
            if (d > jump_max) jump_max = d;
        }
        s = now;
        if (s >= 0) was = cg->v.contacts[s].position;
    }
}

static uint32_t id;
static float lost_from = 1e9f, lost_to = 1e9f;
static void straight(float t)
{
    if (t >= lost_from && t < lost_to) { air[0].age_ms += (uint32_t)(DT * 1000); if (air[0].age_ms > 30000) nair = 0; return; }
    /* a report every two seconds, repeated in between */
    if (fmodf(t, 2) < DT) { plane(0, id, 14, 14 - t * 450 * .000514f, 450, 180); nair = 1; }
    else air[0].age_ms += (uint32_t)(DT * 1000);
}
static void side_to_side(float t)
{
    cg->v.player.position = l3v(5000 + 200 * sinf(t), 0, 5000 + 200 * cosf(t));      /* the player flies circles */
    straight(t);
}

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    assert(game_init());
    game_view *v = &cg->v;
    v->player.docked = false;
    v->player.position = l3v(5000, 0, 5000);
    v->encounter_level = 0;
    id = peaceful(0x4B1234);

    plane(0, id, 14, 14, 450, 180);
    nair = 1;
    fly(id, 1.1f, NULL);
    int s = slot_of(id);
    assert(s >= 0 && v->contacts[s].live && cg->mapped[s]);
    const l3_vec d = l3_sub(v->contacts[s].position, v->player.position);
    assert(d.x > 150 && d.z < -150);                    /* north-east of the player */
    puts("PASS a new aircraft is where it is heard");

    /* The player's own flying does not carry it along, and nothing jumps. */
    const l3_vec first = v->contacts[s].position;
    jump_max = 0;
    fly(id, 40, side_to_side);
    s = slot_of(id);
    l3_vec moved = l3_sub(v->contacts[s].position, first);
    printf("  moved %.1f %.1f %.1f, longest step %.3f\n", (double)moved.x, (double)moved.y, (double)moved.z, (double)jump_max);
    assert(jump_max < 32 * DT + .01f && moved.z > 20 && cg_len(moved) < 200);
    puts("PASS it flies its own way south while the player circles");

    /* The feed goes for 25 s and comes back: flown on, then steered, no step longer than its speed. */
    lost_from = 5; lost_to = 30; jump_max = 0;
    l3_vec before = v->contacts[s].position;
    fly(id, 60, straight);
    printf("  slot %d %d, mapped %d, step %.3f, gaps %d\n", s, slot_of(id), cg->mapped[s], (double)jump_max, cg->track[s].gaps);
    assert(slot_of(id) == s && cg->mapped[s] && jump_max < 32 * DT + .01f);
    assert(v->contacts[s].position.z > before.z + 20);
    puts("PASS flown on through a gap, no jump when it comes back");

    /* Somebody else's track: 12 km to the side at once. It gets there by flying. */
    jump_max = 0;
    plane(0, id, 26, 0, 450, 180);
    nair = 1;
    fly(id, 1.5f, NULL);
    assert(jump_max < 32 * DT + .01f);
    puts("PASS a report far off the track is steered to");

    /* No feed any more: a minute later a regular pilot has it. */
    nair = 0;
    fly(id, 70, NULL);
    s = slot_of(id);
    assert(s >= 0 && !cg->mapped[s] && !v->contacts[s].live && cg->npc_control[s]);
    /* The same aircraft again: papers only, it stays where its pilot is. */
    before = v->contacts[s].position;
    plane(0, id, -100, -100, 300, 90);
    nair = 1;
    jump_max = 0;
    fly(id, 5, NULL);
    assert(slot_of(id) == s && !cg->mapped[s] && v->contacts[s].live && v->contacts[s].aircraft_speed_kt == 300);
    assert(cg_len(l3_sub(v->contacts[s].position, before)) < .01f);
    int same = 0;
    for (int i = 0; i < GAME_CONTACTS; i++) same += v->contacts[i].active && v->contacts[i].id == id;
    assert(same == 1);
    puts("PASS a lost one becomes a regular pilot, and never two of it");

    /* Shot at: its pilot flies it, whatever the feed says. */
    const uint32_t two = peaceful(0x4C0000);
    plane(0, two, 10, -10, 250, 0);
    fly(two, 2, NULL);
    s = slot_of(two);
    assert(s >= 0 && cg->mapped[s]);
    v->contacts[s].hull -= 5;
    fly(two, 1, NULL);
    assert(!cg->mapped[s] && cg->track[s].own && v->contacts[s].live);
    /* Destroyed: not back in another slot the next second. */
    v->contacts[s].active = false;
    cg->dead_until[s] = v->clock + 60;
    fly(two, 5, NULL);
    assert(slot_of(two) < 0);
    puts("PASS a ship the player met is a pilot of its own, and a dead one stays dead");

    /* Six aircraft whose list changes order, without a position fix: each keeps its place. */
    uint32_t six[6];
    for (int i = 0; i < 6; i++) { six[i] = peaceful(0x500000u + (uint32_t)i * 4099u); plane(i, six[i], 0, 0, 0, 0); air[i].has_pos = false; air[i].range_km = -1; }
    nair = 6;
    fly(six[0], 2, NULL);
    l3_vec at[6];
    for (int i = 0; i < 6; i++) { s = slot_of(six[i]); assert(s >= 0); at[i] = v->contacts[s].position; }
    for (int i = 0; i < 6; i++) for (int j = 0; j < i; j++) assert(cg_len(l3_sub(at[i], at[j])) > 5);
    lap_aircraft_t swap = air[0]; air[0] = air[5]; air[5] = swap;
    fly(six[0], 5, NULL);
    for (int i = 0; i < 6; i++) assert(cg_len(l3_sub(v->contacts[slot_of(six[i])].position, at[i])) < 1);
    puts("PASS no fix: each has a place, whatever the order of the list");

    /* Heard once in twenty seconds: too thin to follow, a regular pilot has it before long. */
    const uint32_t thin = peaceful(0x600000);
    nair = 1;
    plane(0, thin, -8, 9, 200, 90);
    fly(thin, 1.1f, NULL);
    s = slot_of(thin);
    assert(s >= 0 && cg->mapped[s]);
    for (int i = 1; i <= 5; i++) {
        for (int k = 0; k < 20; k++) { fly(thin, 1, NULL); air[0].age_ms += 1000; }
        plane(0, thin, -8 + (float)i * 2, 9, 200, 90);
    }
    assert(slot_of(thin) == s && !cg->mapped[s] && cg->track[s].own);
    puts("PASS a spotty one becomes a regular pilot");
    for (int i = 0; i < GAME_CONTACTS; i++) v->contacts[i].active = false;

    /* The player goes far: they jump out and come in again around the player. */
    nair = 6;
    for (int i = 0; i < 6; i++) six[i] = peaceful(0x700000u + (uint32_t)i * 4099u);
    for (int i = 0; i < 6; i++) plane(i, six[i], 10 + (float)i, 5, 200, 90);
    fly(six[0], 2, NULL);
    assert(slot_of(six[0]) >= 0 && cg->mapped[slot_of(six[0])]);
    v->player.position = l3v(9000, 0, 5000);
    fly(six[0], 12, NULL);
    s = slot_of(six[0]);
    assert(s >= 0 && cg_len(l3_sub(v->contacts[s].position, v->player.position)) < 900);
    puts("PASS a sky left behind is laid out again near the player");
    return 0;
}
