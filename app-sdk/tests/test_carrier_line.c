/* A galaxy made from a GPS fix is sent under a general name. */
#include <assert.h>
#include <stdio.h>
#include "../apps/carrier/internal.h"
#include "../apps/carrier/ui.h"
#include "../apps/carrier/together.h"
const tg_view *tg_state(void) { static tg_view v; return &v; }
#undef lap_sound

ui_state ui;
static uint32_t ms = 1000, seq;
static double lat, lon;
static bool fix;
static char said[8][186];
static int nsaid;
static lap_mesh_msg_t heard_one;
static int nheard;
int lap_aircraft(lap_aircraft_t *o, int max) { (void)o; (void)max; return 0; }
int lap_ble_devices(lap_ble_dev_t *o, int max) { (void)o; (void)max; return 0; }
void lap_ble_scan(bool on) { (void)on; }
int lap_file_open(const char *p, const char *m) { (void)p; (void)m; return -1; }
void lap_file_close(int f) { (void)f; }
int lap_file_read(int f, void *b, size_t n) { (void)f; (void)b; (void)n; return -1; }
int lap_file_write(int f, const void *b, size_t n) { (void)f; (void)b; (void)n; return -1; }
long lap_file_size(const char *f) { (void)f; return -1; }
bool lap_gps(lap_gps_t *g) { memset(g, 0, sizeof(*g)); g->fix = fix; g->lat = lat; g->lon = lon; return fix; }
int lap_mesh_nodes(lap_mesh_node_t *o, int max) { (void)o; (void)max; return 0; }
uint32_t lap_millis(void) { return ms; }
void lap_time(lap_time_t *t) { memset(t, 0, sizeof(*t)); }
int lap_wifi_aps(lap_wifi_ap_t *o, int max) { (void)o; (void)max; return 0; }
bool lap_wifi_scan(void) { return false; }
bool lap_mesh_self(lap_mesh_self_t *me) { memset(me, 0, sizeof *me); me->running = me->tx_armed = true; return true; }
int lap_mesh_send_state(void) { return 0; }
bool lap_mesh_send(int ch, const char *t) { (void)ch; assert(nsaid < 8); snprintf(said[nsaid++], 186, "%s", t); return true; }
uint32_t lap_mesh_seq(void) { return seq; }
int lap_mesh_messages(lap_mesh_msg_t *o, int max) { (void)max; if (nheard) *o = heard_one; return nheard; }
void cg_render_reset(void) {}
int render_material(int w) { (void)w; return 0; }
void l3_point(l3_scene *s, l3_vec p, float d, uint8_t ink) { (void)s; (void)p; (void)d; (void)ink; }
void l3_tag(l3_scene *s, int t) { (void)s; (void)t; }
void l3_draw_mesh(l3_scene *s, const l3_mesh *m, const l3_xform *t, int mat) { (void)s; (void)m; (void)t; (void)mat; }

/* A new commander at this place goes to three systems and says something. */
static uint32_t voyage(bool f, double la, double lo, char out[8][186]) {
fix = f; lat = la; lon = lo; nsaid = 0;
assert(game_init());
assert(cg->v.galaxy_seed == GAME_GALAXY_ALL);
/* Old saves retain their location-based universe. */
if (f) {
    cg->v.galaxy_seed = game_gps_seed(true, (float)la, (float)lo);
    game_universe(cg->v.galaxy_seed, cg->v.systems);
}
ui.mesh_on = true; ui.mesh_slot = 1;
static const int stops[] = {0, 17, 201};
for (int i = 0; i < 3; i++) {
    cg_arrive(stops[i]);
    ui_net_announce();
    assert(ui_net_say("Need fuel"));
}
memcpy(out, said, sizeof said);
const uint32_t seed = cg->v.galaxy_seed;
for (int i = 0; i < nsaid; i++) {
    char digits[8];
    snprintf(digits, sizeof digits, "/%04x", (unsigned)(seed & 0xFFFF));
    if (seed != GAME_GALAXY_ALL) {
        assert(!strstr(said[i], digits));
        for (int k = 0; k < GAME_SYSTEMS; k++) assert(!strstr(said[i], cg->v.systems[k].name));
    }
}
assert(nsaid == 6);
return seed;
}
static const ui_peer *hears(const char *from, const char *line) {
memset(&heard_one, 0, sizeof heard_one);
heard_one.id = ++seq;
heard_one.channel = 1;
snprintf(heard_one.peer, sizeof heard_one.peer, "%s", from);
snprintf(heard_one.sender, sizeof heard_one.sender, "%s", from);
snprintf(heard_one.text, sizeof heard_one.text, "%s: %s", from, line);
nheard = 1;
ui_net_update();
for (int i = 0; i < ui_net_count(); i++) if (!strcmp(ui_net_peer(i)->id, from)) return ui_net_peer(i);
return NULL;
}

int main(void) {
char a[8][186], b[8][186], c[8][186];
const uint32_t sa = voyage(true, 10, 20, a);
game_shutdown();
const uint32_t sb = voyage(true, -30, 140, b);
assert(sa != sb && sa != GAME_GALAXY_ALL && sb != GAME_GALAXY_ALL);
for (int i = 0; i < 6; i++) assert(!strcmp(a[i], b[i]));
assert(!strcmp(a[0], a[2]) && !strcmp(a[0], a[4]));
puts("PASS GPS galaxies use the general name");
printf("  %s\n", a[1]);

/* Check the supported mesh line formats. */
const ui_peer *p = hears("ann", a[1]);
assert(p && !strcmp(p->system, "Far Reaches") && !p->same_galaxy && !strcmp(ui_net_line(ui_net_lines() - 1)->text, "ann Need fuel"));
p = hears("bob", "CARRIER Lanqu/a1f3 Pup o7");            /* 0.9.4 and before */
assert(p && !strcmp(p->system, "Lanqu") && !p->same_galaxy && !strcmp(p->rank, "Pup"));
char near[60];
snprintf(near, sizeof near, "CARRIER %s/%04x Pup", cg->v.systems[5].name, (unsigned)(sb & 0xFFFF));
p = hears("cat", near);                                   /* A peer in the same galaxy. */
assert(p && p->same_galaxy);
game_shutdown();
assert(voyage(false, 0, 0, c) == GAME_GALAXY_ALL && strstr(c[0], "/5252 ") && strstr(c[2], cg->v.systems[17].name));
p = hears("dan", c[2]);
assert(p && p->same_galaxy && !strcmp(p->system, cg->v.systems[17].name));
game_shutdown();
puts("PASS old and new versions see each other, and the galaxy for all keeps its names");
return 0;
}
