# The offline map in an app (API 2.17)

The board's own map in any rectangle of an app: the tiles, style and colours
MAP has, from the card. Declared in `include/lakeshark_app.h` under
`LAP_API_217`. No permission.

| Call | Does |
|---|---|
| `lap_map_draw(x, y, w, h, lat, lon, zoom, flags, &view)` | draws the map with that place in the middle; `LAP_MAP_NAMES` adds place names, zoom 0 keeps the last one |
| `lap_map_cell(lat, lon, &x, &y)` | which cell a place is in; false when it is off the map |
| `lap_map_at(x, y, &geo)` | what is under a cell, for a tap |
| `lap_map_path(places, n, attr, flags)` | a line through places, in dots |
| `lap_map_ring(lat, lon, radius_m, attr, flags)` | a circle on the ground; `LAP_MAP_DASHED` for both |
| `lap_map_last(&geo, &zoom)` | where MAP was last looking |
| `lap_geo_range(lat0, lon0, lat1, lon1, &bearing)` | metres between two places and the bearing |

```c
static lap_map_view_t view = { .size = sizeof(view) };

static void draw(void)
{
    lap_gps_t g;
    if (!lap_gps(&g)) return;
    lap_map_draw(0, 0, lap_cols(), lap_rows(), g.lat, g.lon, 13, LAP_MAP_NAMES, &view);
    lap_map_ring(g.lat, g.lon, 1609, LAP_ATTR(LAP_CYAN | LAP_BRIGHT, LAP_BLACK), 0);
    int x, y;
    if (lap_map_cell(g.lat, g.lon, &x, &y)) lap_put_cell(x, y, '@', LAP_ATTR(LAP_BLACK, LAP_YELLOW | LAP_BRIGHT));
    if (view.state == LAP_MAP_EMPTY) lap_put_str(0, 0, view.text, LAP_ATTR(LAP_YELLOW, LAP_BLACK));
}
```

Only in `draw()`, every frame it is shown, and before what goes over it. A new
place takes a few frames; `view.state` says when it is all there and
`view.text` why there is nothing. `view.m_per_col` and `m_per_row` turn a
finger's movement into degrees.

Letters over the map read best with `lap_put_glass`.

## Names, and what MAP has heard (API 2.20)

Under `LAP_API_220`. Example: `apps/track_viewer`.

| Call | Does |
|---|---|
| `lap_map_mark(lat, lon, name, attr, flags)` | a dot with its name beside it, on the map just drawn |
| `lap_map_things(out, max, size, kinds)` | everything with a place the board has heard, newest first |
| `lap_map_track(kind, id, out, max, size)` | where one of them has been, oldest first |
| `lap_observe_v1(&reading)` | gives MAP a reading with a place, for its coverage and weather layers |

Names never cover one another. Call `lap_map_mark` for what matters most first;
it answers 1 when the name found room, 0 when only the dot did.

`lap_map_things` is MAP's memory: aircraft, mesh nodes, ships, APRS stations,
balloons, drones and the board's own GPS, whichever screen heard them, up to 512
of them since the start. It is thinned: a straight flight keeps a place a minute,
a turn as many as it takes. All three need `LAP_CAP_RADIO_RX`. A return of
`LAP_RX_EAGAIN` means it is being written just now: keep what you have and ask
again next frame.

```c
static lap_map_thing_t t[64];
static int n;

static void draw(void)
{
    static lap_map_view_t view = { .size = sizeof(view) };
    const int got = lap_map_things(t, 64, sizeof(t[0]), LAP_THINGS(LAP_THING_AIRCRAFT));
    if (got >= 0) n = got;
    lap_map_draw(0, 0, lap_cols(), lap_rows(), 42.36, -71.06, 10, LAP_MAP_NAMES, &view);
    for (int i = 0; i < n; i++) lap_map_mark(t[i].lat, t[i].lon, t[i].name, LAP_ATTR(LAP_YELLOW | LAP_BRIGHT, LAP_BLACK), 0);
}
```

## On the PC

`lssim` draws the same map from `sdcard/maps` beside it, or from
`LSSIM_PMTILES`. Without either it is the empty state.

`LSSIM_MAPKIT=60` makes up an hour of what was heard, for `lap_map_things` and
for MAP's own REPLAY, which then says SIM.
