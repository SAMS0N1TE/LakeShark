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

## On the PC

`lssim` draws the same map from `sdcard/maps` beside it, or from
`LSSIM_PMTILES`. Without either it is the empty state.
