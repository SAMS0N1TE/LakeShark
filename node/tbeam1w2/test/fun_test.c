#include "node_map.h"
#include "node_map_tiles.h"
#include "node_sound.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

static bool fix;
bool gps_place(int32_t *lat, int32_t *lon)
{
    *lat = 0;
    *lon = 0;
    return fix;
}

static void test_map(void)
{
    map_view_t view;
    map_heard(MAP_AP, 0, "DOCK", 10);
    map_snapshot(&view);
    assert(view.source == MAP_POSITION_NONE && !view.point[MAP_AP][0].used);
    map_peer_set((map_place_t){100, 200});
    map_snapshot(&view);
    assert(view.source == MAP_POSITION_P4 && view.center.lon == 200);
    map_home_set(true, (map_place_t){0, 0});
    map_snapshot(&view);
    assert(view.source == MAP_POSITION_HOME && view.center.lon == 0);
    fix = true;
    map_heard(MAP_AP, 0, "DOCK", 20);
    map_observe(MAP_AP, 0, "OLD", (map_place_t){10, 10}, 15);
    map_sensor_line("stat plan=all", 21);
    map_sensor_line("SENSOR Acurite Tower id=12 ch=A", 30);
    map_sensor_line("SENSOR Acurite Tower id=12 ch=B", 35);
    map_fix(true, (map_place_t){0, 0}, 1000, 900);
    for(unsigned n = 2; n < 7; n++) map_fix(true, (map_place_t){0, (int32_t)n}, n * 1000, 900);
    map_fix(false, (map_place_t){0, 0}, 7000, UINT16_MAX);
    map_fix(true, (map_place_t){8, 8}, 8000, 901);
    map_snapshot(&view);
    assert(view.source == MAP_POSITION_LAST && view.center.lat == 8 && view.count == 3 && view.fix_minute == 901);
    assert(!view.track[0].linked && view.track[1].linked && !view.track[2].linked);
    assert(view.point[MAP_AP][0].used && view.point[MAP_AP][0].place.lat == 0);
    assert(!strcmp(view.point[MAP_AP][0].label, "DOCK"));
    assert(view.point[MAP_SENSOR][0].ms == 30 && view.point[MAP_SENSOR][1].ms == 35);
    double east, north;
    map_offset((map_place_t){0, 179999900}, (map_place_t){0, -179999900}, &east, &north);
    assert(north == 0 && fabs(east - 22.239) < 0.001);
    for(unsigned i = 1; i <= MAP_PER_KIND; i++) map_heard(MAP_AP, i, "AP", i + 40);
    map_snapshot(&view);
    for(unsigned i = 0; i < MAP_PER_KIND; i++) assert(view.point[MAP_AP][i].id != 0);
}

static void test_sound(void)
{
    bool led;
    sound_player_t player = {0};
    assert(sound_frame(&player, 1u << SOUND_TRACKER | 1u << SOUND_METER, 10, &led) == 1976 && !led);
    assert(sound_frame(&player, 0, 90, &led) == 0);
    assert(sound_frame(&player, 0, 170, &led) == 2300);
    assert(sound_frame(&player, 0, 330, &led) == 2637);
    assert(sound_frame(&player, 0, 410, &led) == 1319 && led);
    assert(sound_frame(&player, 0, 490, &led) == 0 && !led);
    assert(sound_frame(&player, 0, 530, &led) == 1568 && led);
    assert(sound_frame(&player, 0, 630, &led) == 0 && !led);
    assert(sound_frame(&player, 1u << SOUND_TEST, UINT32_MAX - 119, &led) == 2000);
    assert(sound_frame(&player, 0, 120, &led) == 0);
    assert(sound_frame(&player, 0, 240, &led) == 2300);
    assert(sound_duty(SOUND_ACTIVE) == 0 && sound_duty(1) == 100 &&
           sound_duty(2) == 250 && sound_duty(SOUND_DEFAULT) == 500);
    sound_battery_t battery = {0};
    assert(!sound_battery_sample(&battery, NAN));
    assert(!sound_battery_sample(&battery, 3.25f));
    assert(sound_battery_sample(&battery, 3.25f));
    assert(!sound_battery_sample(&battery, 3.25f));
    assert(!sound_battery_sample(&battery, 3.6f));
    assert(!sound_battery_sample(&battery, 6.5f));
    assert(sound_battery_sample(&battery, 6.5f));
}

static bool ink(const map_ground_t *map, int x, int y)
{
    return (map->bits[y][x / 8] >> (x % 8)) & 1;
}

static void test_mvt(void)
{
    static const char mvt[] =
        /* Extent 256. Major diagonal (4,54) to (32,26), clipped at the bottom. */
        "\x1a\x2f\x0a\x07" "streets" "\x12\x0e\x12\x02\0\0\x18\x02\x22\x06\x09\x08\x6c\x0a\x38\x37"
        "\x1a\x04" "kind" "\x22\x09\x0a\x07" "primary" "\x28\x80\x02\x78\x02"
        /* Minor road (40,18) to (60,18). */
        "\x1a\x33\x0a\x07" "streets" "\x12\x0e\x12\x02\0\0\x18\x02\x22\x06\x09\x50\x24\x0a\x28\0"
        "\x1a\x04" "kind" "\x22\x0d\x0a\x0b" "residential" "\x28\x80\x02\x78\x02"
        /* Water ring (72,23) to (100,40), closed by the MVT ClosePath. */
        "\x1a\x3a\x0a\x0e" "water_polygons" "\x12\x14\x12\x02\0\0\x18\x03\x22\x0c"
        "\x09\x90\x01\x2e\x1a\x38\0\0\x22\x37\0\x0f"
        "\x1a\x04" "kind" "\x22\x07\x0a\x05" "water" "\x28\x80\x02\x78\x02"
        /* Coastline (15,49) to (64,49). */
        "\x1a\x33\x0a\x09" "coastline" "\x12\x0e\x12\x02\0\0\x18\x02\x22\x06\x09\x1e\x62\x0a\x62\0"
        "\x1a\x04" "kind" "\x22\x0b\x0a\x09" "coastline" "\x28\x80\x02\x78\x02"
        /* Named place (68,29). */
        "\x1a\x33\x0a\x0c" "place_labels" "\x12\x0c\x12\x02\0\0\x18\x01\x22\x04\x09\x88\x01\x3a"
        "\x1a\x04" "name" "\x22\x0a\x0a\x08" "Franklin" "\x28\x80\x02\x78\x02";
    map_ground_t map = {0};
    map_mvt_draw(&map, (const uint8_t *)mvt, sizeof(mvt) - 1, 0, 0, 256, 12);
    assert(ink(&map, 20, 38) && ink(&map, 20, 39) && !ink(&map, 20, 40));
    assert(ink(&map, 50, 18) && !ink(&map, 50, 19));
    assert(ink(&map, 72, 30) && ink(&map, 80, 23) && !ink(&map, 80, 35));
    assert(ink(&map, 40, 49) && !ink(&map, 40, 50) && !ink(&map, 4, 54));
    assert(map.count == 1 && !strcmp(map.labels[0].text, "Franklin"));
    assert(map.labels[0].x == 68 && map.labels[0].y == 29);
}

int main(void)
{
    test_map();
    test_sound();
    test_mvt();
    puts("map projection, places, track storage, MVT raster and sound sequencing passed");
    return 0;
}
