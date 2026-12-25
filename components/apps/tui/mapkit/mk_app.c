/* The log, as apps see it: lap_map_things and lap_map_track (API 2.20). */
#include "../../../../app-sdk/include/lakeshark_app.h"
#include "mk.h"
#include <string.h>

_Static_assert(sizeof(lap_map_thing_t) == 72 && sizeof(lap_map_fix_t) == 24, "app ABI");

static const uint8_t KIND[MK_KINDS] = {
    [MK_AIR] = LAP_THING_AIRCRAFT, [MK_NODE] = LAP_THING_NODE, [MK_SHIP] = LAP_THING_SHIP, [MK_APRS] = LAP_THING_APRS,
    [MK_SONDE] = LAP_THING_SONDE, [MK_DRONE] = LAP_THING_DRONE, [MK_HEARD] = LAP_THING_HEARD, [MK_ME] = LAP_THING_ME,
};
/* Two networks may use one number; an app sees one id. */
static uint64_t whole(const mk_thing *p) { return p->id ^ (uint64_t)p->sub << 56; }

int mk_things(void *to, int max, unsigned kinds)
{
    lap_map_thing_t *out = to;
    const uint32_t now = mk_now();
    int n = 0;
    if (!mk_book) return 0;
    if (!mk_hold()) return LAP_RX_EAGAIN;
    for (int i = 0; i < mk_book->things; i++) {
        const mk_thing *p = &mk_book->thing[i];
        const int kind = p->kind < MK_KINDS ? KIND[p->kind] : 0;
        if (!kind || (kinds && !(kinds & LAP_THINGS(kind)))) continue;
        const uint32_t age = now - p->last;
        int at = n;
        while (at && out[at - 1].age_s > age) at--;
        if (at == max) continue;
        if (n < max) n++;
        memmove(out + at + 1, out + at, (size_t)(n - 1 - at) * sizeof *out);
        lap_map_thing_t t = { .size = sizeof t, .version = 1, .kind = (uint8_t)kind, .moving = p->moving, .fixes = p->fixes,
                              .id = whole(p), .lat = p->lat / 1e6, .lon = p->lon / 1e6, .value = p->value, .level = p->level,
                              .age_s = age, .first_s = now - p->first, .heard = p->heard };
        memcpy(t.name, p->name, sizeof p->name);
        t.name[sizeof p->name - 1] = 0;
        out[at] = t;
    }
    mk_drop();
    return n;
}

int mk_track(int kind, uint64_t id, void *to, int max)
{
    lap_map_fix_t *out = to;
    const uint32_t now = mk_now();
    int n = 0, thing = -1;
    if (!mk_book) return 0;
    if (!mk_hold()) return LAP_RX_EAGAIN;
    for (int i = 0; i < mk_book->things && thing < 0; i++) {
        const mk_thing *p = &mk_book->thing[i];
        if (p->kind < MK_KINDS && KIND[p->kind] == kind && whole(p) == id) thing = i;
    }
    if (thing >= 0) {
        /* The log's own rows are smaller: at the front of the room, then
           opened out from the back. */
        _Static_assert(sizeof(mk_fix) <= sizeof(lap_map_fix_t), "room");
        mk_fix *f = to;
        n = mk_log_track(mk_book, thing, f, max);
        for (int i = n - 1; i >= 0; i--) {
            mk_fix one;
            memcpy(&one, (char *)to + (size_t)i * sizeof one, sizeof one);
            out[i] = (lap_map_fix_t){ .age_s = now - one.t, .value = one.value, .level = one.level, .lat = one.lat / 1e6, .lon = one.lon / 1e6 };
        }
    }
    mk_drop();
    return n;
}
