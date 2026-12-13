# Node MAP

Copy a PMTiles v3 archive to **`/node/map.pmtiles`** on the SD card
(`/sd/node/map.pmtiles` on the node). It holds uncompressed MVT and uncompressed
directories, the same format ZeroMesh uses. The reader accepts root directories
up to 48 KiB and leaves up to 4 KiB with 256 entries each. Each tile can be up
to 128 KiB. A small town at zooms 10 to 12 is about 12 tiles and 100 KB.

Make an extract from an existing local PMTiles archive or a ZeroMesh `z/x/y.mvt`
directory. The extractor accepts raw or gzip-compressed input and writes raw
tiles. It reports how many requested tile positions were in the source and which
zoom levels it kept. Use your own source archive and its attribution.

```sh
python node/tbeam1w2/tools/map_extract.py source.pmtiles map.pmtiles --bbox=WEST,SOUTH,EAST,NORTH --max-zoom 12 --attribution "OpenStreetMap contributors, ODbL 1.0"
python node/tbeam1w2/ui_host/render.py node/tbeam1w2/build/map-preview --tiles map.pmtiles
```

Use a small bounding box around the area you need. The same file works from z10
to z16. When the source stops below the selected zoom, MAP magnifies the best
available lower zoom. For street-level detail, use a source with native tiles at
those levels. Coverage follows the archive. The node loads tiles when the LR2021
is idle because the SD card shares its SPI bus. The map can keep showing a
previously drawn view while a receive job owns the bus.

The position source is live GPS, `LAST FIX hh:mm` from the node's GPS (UTC),
`HOME`, then `P4`. A first GPS fix is saved when the radio is idle. Movement
and fix loss can refresh the saved position once a minute, and a stationary fix
refreshes the saved time at least every 15 minutes while idle. In SETTINGS >
MAP HOME, use the current fix, select a saved waypoint, or clear HOME. On USB,
`map home <lat> <lon>` takes coordinates in decimal degrees. The P4 T-Beam Node
app sends its own GPS fix on a connected link with a compatible node.

With GPS, LEFT / RIGHT zooms and UP / DOWN or OK cycles layers. Without a fix,
the arrows pan. OK switches between pan and zoom/layer controls. In zoom mode
LEFT / RIGHT zooms and UP / DOWN changes the layer. A is Wi-Fi AP, B is BLE,
W is WATCH, M is meter, S is sensor and L is mesh. Markers show where the node
last heard a GPS-tagged observation. There are 16 slots per layer and 48 track
points, sampled every five seconds when moving. GPS gaps break the track.
BACK leaves MAP.

## Notices

The PMTiles reader comes from ZeroMesh (GPL-3.0) via
[the shared component](../../components/pmtiles/upstream/PROVENANCE.txt).
The node's viewport and MVT decoder adapt ZeroMesh's `zeromesh_map.c`,
`zeromesh_mvtlabel.c` and modified CartoTUI `lib/carto/mvt.c` (GPL-3.0).
Copyright and license information are in [ZeroMesh's third-party notices](https://github.com/SAMS0N1TE/ZeroMesh/blob/main/THIRD_PARTY_NOTICES.md)
and the repository [GPL text](../../LICENSE).

The firmware image contains no map data. OpenStreetMap data is ODbL 1.0.
[OpenStreetMap copyright and license](https://www.openstreetmap.org/copyright)
