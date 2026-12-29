# MAP and TILES

MAP draws offline maps from the SD card with CartoCore, the T-Display-P4's map
engine. TILES downloads and manages those maps over WiFi. Both are in
**HOME > FIELD**.

## MAP styles

**STYLE** (or **S**) opens MAP STYLE:

- **Fill**: field, blocks, lines, **CartoCore smooth** or **CartoCore braille**.
  **V** cycles the fill.
- **Theme fills** or **Theme outlines**. Colours follow the selected theme,
  Daylight included.
- **Map file on the card** picks the map to show. **M** opens the same list:
  `.ctile` maps for the CartoCore fills, `.pmtiles` archives for the others,
  both from `/sdcard/maps`.

Place names, aircraft, mesh nodes and marks share the screen: labels make room
for live data and the basemap dims a step under overlays. Range rings and
aircraft trails are thin amber lines.

## GO TO and place search

**GO TO** (or **F**) lists aircraft, mesh nodes, marks, drawn lines and
places on the map, plus **SEARCH PLACES**. In search, type two or more letters
for a country, state or city, or tap **KEYBOARD**, and pick a result. The map jumps
there without downloading anything.

[Field map](map-field.md) covers routes, marks, layers and following aircraft.

## TILES

Open **HOME > FIELD > TILES** with WiFi connected and an SD card fitted.

1. **OPTIONS > REFRESH CATALOG** reads the list of map regions.
2. Select a region with Up/Down or a tap. Enter opens INFO.
3. **OPTIONS > SELECTED REGION > DOWNLOAD / RE-DOWNLOAD** fetches it. A globe
   shows progress.
4. **OPEN** shows the selected map.

SELECTED REGION also has **SHOW REGION LOCATION** (centres MAP on the region),
**VERIFY**, **DELETE** (asks first) and **INFO**. A newer copy in the catalog
shows as UPDATE AVAILABLE. A map can be re-downloaded while it is open; the new
copy is installed once that map is closed. Every download is checked before it
replaces the installed copy.

## Cell maps

Cell maps cover whole states in small cells, so you download only the area you
need.

1. **SEARCH** (or **S**) in TILES opens place search.
2. Pick a country, state or city. TILES shows which cells are installed, the
   download size and the free space on the card. For a city, **< RADIUS** and
   **RADIUS >** set the radius in 5 km steps, from 25 km up to 500 km.
3. **DOWNLOAD** starts the queue. **OPTIONS > DOWNLOAD PROGRESS** reopens it.

The queue continues after you leave TILES and after a restart, and an
interrupted download picks up where it stopped. **INSTALLED** lists up to 32
places with **UPDATE** and **DELETE**; a cell shared by another place stays.
Cells live in `/sdcard/maps/cells`. Place names come from GeoNames
(CC BY 4.0).

## From a laptop

**OPTIONS > RECEIVE FROM LAPTOP** listens on the board's IP, port 8080, for
five minutes:

```sh
curl --fail --upload-file my_region.ctile "http://BOARD_IP:8080/maps/my_region.ctile"
```

Add `?f=1` to replace an existing file. `tools/carto_push.py` uploads a
prepared cell-map set. Use this on your own trusted network.

## Gestures and layout

Drag to pan. On a screen that reports two contacts, spread or pinch over
a place to change zoom. Pixel views scale the last picture around the
midpoint while the map worker draws a new view. Lifting both fingers
settles on a whole zoom step. The text views use whole steps throughout.

Drag the bottom handle up to open the map keys. You can pan, pinch and
select markers above the keys, even with a list open. Drag the handle down
or tap **HIDE** to close the panel. **X** or the joystick button toggles
the panel. Use the arrows to focus a key and press **Enter** to use it.

**OPTIONS** includes **MEASURE** and **REPLAY** when MAPKIT is installed.
While drawing, open the panel and tap **DRAW** again for **ADD POINT**,
**UNDO**, **FINISH** and **CANCEL**. The same commands appear at the top of
**OPTIONS**. Choose **OPTIONS > Layout** to switch to the classic controls.

## Picture tiles on the card

Choose **OPTIONS > Card pictures** in a pixel view. The choices are Off,
Street, Satellite and Topo. The MAPKIT module blends local imagery into
the vector map. Vector strokes retain more of their colour than the ground
does. The module reads one tile per worker step and keeps up to twelve
decoded tiles (1.5 MiB) plus one temporary decode. Missing or unsupported
files leave the vector drawing in place.

Put 256 by 256 baseline JPEGs in the card's `maps` folder. Choose the
layer name `street`, `satellite` or `topo`. For example, Street checks
`maps/street/z/x/y.jpg` and `.jpeg` using XYZ coordinates, then
`maps/street.mbtiles` using TMS rows. Replace z, x and y with decimal
numbers. The JPEG limit is 192 KiB per tile.

The direct MBTiles reader supports a flat SQLite rowid table named
`tiles` with columns `zoom_level, tile_column, tile_row, tile_data`
in that order, one index on the first three columns and a single leaf
page for the schema. Close the database and checkpoint any WAL before
copying it. For normalized databases with a tiles view, PNGs, progressive
JPEGs or very large archives, prepare XYZ folders on the computer.
The helper needs Python 3.11 or newer and Pillow.

```sh
python bench/tools/map_pictures.py /path/to/card/maps topo --mbtiles terrain.mbtiles
```

Only use imagery you have permission to store offline. Follow the source's
attribution and redistribution terms. The helper has no default service.
For a source you supply, use `--url` with an HTTPS template containing
`{z}`, `{x}` and `{y}`, plus `--xyz Z X0 Y0 X1 Y1` for an inclusive
rectangle of at most 256 tiles. It skips existing files, refuses redirects
and waits a second between requests. MAP itself only reads these layers
from the card.

## Fences

In **OPTIONS > Draw a fence**, tap at least three corners of a simple
polygon and choose **FINISH**. The final edge closes automatically.
You can draw up to 63 corners. Fences share the twelve saved line slots
and live in `maps/marks.txt`. Use **OPTIONS > Lines** to select, rename
or delete a fence. A shared line does not arm a fence on the recipient.

After MAP opens, its notice probe watches the live MAPKIT log, including
while another screen is open. It checks reported positions for the owner,
mesh nodes and aircraft about once a second. The first position sets a
baseline. Crossing in either direction posts a silent notice. A boundary
point counts as inside. The last 16 pending notices fit in the queue.
Crossings between two fixes on the same side can go undetected.
The log and notices require MAPKIT and enough free memory for its history.
