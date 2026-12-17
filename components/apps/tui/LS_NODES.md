# LS_NODES: one node table for every mesh

MeshCore peers, Meshtastic nodes, LoRaWAN devices and PARTY members in one
table with one record. MAP, WARDRIVE, PARTY and MESHLING read it; MeshCore,
the MESHTASTIC app, WARDRIVE's LoRa sampler and PARTY write it.

Code: `components/lakeshark/core/ls_nodes.h/.c` (core, because
`components/meshcore` already requires `lakeshark` and cannot reach
`components/apps`). Console: `components/apps/tui/ls_nodes_console.c`.
Host test: `bench/tests/test_ls_nodes.c`.

## T-Beam NODE app

`app-sdk/apps/tbeam_node` builds the card-installable `tbeam_node.lap`.
Its BLE model owns the T-Beam's job history and leaves the persistent mesh
table above to the core. Build with `python app-sdk/lsdk.py build app-sdk/apps/tbeam_node`.

- **WATCH** starts with `wd watch` and stops with `wd off`. It shows class
  counts, ten minutes of alert history, best RSSI, sightings and first/last
  times. New `WA` alerts queue through the board's per-app alert cooldown,
  including while the NODE background link is running.
  **CARRIER WATCH** still shows the frequency watch job and its `CA` events.
- **PAGERS** and **METERS** start with `pagers` and `meters`. METERS defaults
  to 912.600 MHz, with SCAN METERS under OPTIONS. Both stop with `stop`.
  Meter rows are keyed by protocol and ID and show deltas between valid readings.
  Pager rows show capcode, rate, length and P4 receive time below the rate split
  and pages-per-minute graph. Protocol 0.14 to 0.15 `PG` omits function and time,
  so the function cell is `--`. Times use the P4's clock when synced and show
  relative age otherwise. The app handles pager metadata only.
- **SUB-GHZ** starts capture with `census` and shows the node's `SG heard`
  decodes and `XT` bursts around 433.92 MHz. Use SUB-GHZ in OPTIONS for capture frequency, save, list and
  replay. Arm replay before selecting a saved file or a RAM clip. Replay sends
  one repeat at the node's default arm power. STOP ends the radio job. The
  node owns the replay gate and reports status and progress on `SG`.
- VIEW reaches all pages. The keyboard shortcuts are `8` for WATCH, `9` for
  PAGERS, `0` for METERS, `g` for SUB-GHZ, `w` to start, `x` to stop and `o`
  for OPTIONS. Swipe the live rows vertically or use Up/Down and Page Up/Down.

Parser regression tests run with `python app-sdk/apps/tbeam_node/test/run_tests.py`.

## Record

`ls_node_t`, 104 bytes, fixed-width fields, the same bytes in RAM and on the
card (little endian, size checked at compile time).

| offset | field | meaning |
|---|---|---|
| 0 | `uint64_t id` | MeshCore: first 8 key bytes. Meshtastic: node number. LoRaWAN: DevAddr, or DevEUI from a join. PARTY: FNV-1a 64 of the call sign |
| 8 | `uint64_t link_id` | the "same person" record on another network, 0 none |
| 16 | `int64_t heard_us` | monotonic time of the last hearing this boot, 0 not heard this boot |
| 24 | `char name[24]` | long name |
| 48 | `char short_name[8]` | Meshtastic short name (4 glyphs, UTF-8) |
| 56 | `uint8_t key_fp[8]` | first 8 bytes of the public key, when known |
| 64 | `int32_t lat_e7, lon_e7` | position, degrees x 1e7 |
| 72 | `int32_t alt_m` | altitude, metres |
| 76 | `uint32_t fix_unix` | when the position was taken, 0 unknown |
| 80 | `uint32_t heard_unix` | wall-clock time of the last hearing, 0 no clock |
| 84 | `uint32_t seq` | table sequence at the last hearing, 0 restored and not heard since |
| 88 | `int16_t rssi_tenths, snr_tenths` | INT16_MIN unknown |
| 92 | `uint16_t heard_n` | hearings, saturating |
| 94 | `uint8_t net, link_net` | `LS_NODE_NET_MESHCORE` 1, `MESHTASTIC` 2, `LORAWAN` 3, `PARTY` 4 |
| 96 | `uint8_t role` | 1 client, 2 repeater, 3 room, 4 sensor (the MeshCore values), 5 tracker, 6 gateway |
| 97 | `uint8_t hops` | 0xFF unknown |
| 98 | `uint8_t via` | which radio heard it: 0..15 local radio index, 0x40+n LakeShark Node n over BLE, 0xFF unknown |
| 99 | `uint8_t src` | who wrote the last hearing: MESH, APP, WARDRIVE, PARTY, LOAD |
| 100 | `uint8_t flags` | POS, ALT, KEY, FAV |

Key is `(net, id)`. An update only overwrites what it carries: a name when
non-empty, a position when POS is set, a role when non-zero, hops when not
0xFF, signal when not INT16_MIN. Meshtastic roles fold into the classes
(CLIENT, CLIENT_MUTE, CLIENT_HIDDEN, TAK, LOST_AND_FOUND to client; ROUTER,
ROUTER_CLIENT, REPEATER, ROUTER_LATE to repeater; TRACKER, TAK_TRACKER to
tracker; SENSOR to sensor).

## Size and RAM

256 records. Eviction when full: the stalest record not heard this boot,
then the stalest heard this boot; favourites go last.

| what | where | bytes |
|---|---|---|
| table, 256 x 104 | PSRAM (`EXT_RAM_BSS_ATTR`) | 26,624 |
| save/load staging | PSRAM | 26,624 |
| MAP's copy (was 48 x 72 + 12 peers) | PSRAM | 26,624 |
| `nodes` console rows | PSRAM | 26,624 |
| sort index, marks, converted extnodes | PSRAM | about 7,400 |
| WARDRIVE's changed-since buffer, 32 x 104 (in the wardrive module) | PSRAM | 3,328 |
| two static mutexes, counters | internal DRAM | 184 + about 60 |

Measured on the T-Display P4 build against an exact build of `ebe6719c3`
(same IDF, same managed components):

| | `ebe6719c3` | with the node table | change |
|---|---|---|---|
| `lakeshark.bin` | 4,698,000 | 4,710,736 | +12,736 |
| ota slot free (0x480000) | 20,592 | 7,856 | -12,736 |
| internal statics (`ramgate.py`) | 66,928 | 67,792 | +864 |
| PSRAM statics (`.ext_ram.bss`) | 11,814,456 | 11,921,576 | +107,120 |

Of the +864 internal bytes, 184 are the two mutexes; the rest is section
alignment and LTO moving other modules' statics (a symbol diff of the two
ELFs sums to +242). The ota slot was already tight; 7.7 KB is left.

A mutex, not a spinlock: a copy of 256 records is too long to hold
interrupts off. Nothing calls in from an ISR.

## On the card

`nodes_io` calls `ls_nodes_tick` once a second and writes `/sdcard/lakeshark/nodes.bin`.

```
0  u32 magic "LSN1"
4  u16 version (1)
6  u16 record size (104)
8  u32 count
12 u32 CRC-32 of the records
16 count x ls_node_t
```

Saved 60 s after the first change, so a busy mesh writes at most once a
minute; a failed save is tried again a minute later. Written to
`nodes.bin.tmp`, synced, then renamed over `nodes.bin`; a load falls back to
`nodes.bin.tmp` when `nodes.bin` is missing or fails its CRC. A file with
another version or record size is renamed to `nodes.bin.old` and the table
starts empty, so a newer layout is never read as an older one. Until the
first load the tick tries every 5 s once the card answers, so a card that
mounts late still gets its list back.

Ageing: records not heard for 7 days drop on load and once an hour,
favourites never. A record heard with no wall clock has no `heard_unix`; it
is not aged by time and is evicted first.

## Same person

`ls_nodes_link(net_a, id_a, net_b, id_b)` joins two records on different
networks, both ways; a new link replaces any old one on either side.
Manual only, from the console:

```
nodes link MC:<16 hex> MT:<8 hex>
nodes unlink MC:<16 hex>
```

MAP shows the partner's network on the label (`=MT`). Forgetting or
evicting one side clears the other side's link. Nothing guesses from names
or positions.

Other console verbs: `nodes list [n]`, `nodes save`, `nodes load`,
`nodes age [secs]`, `nodes clear [MC|MT|LW|PT]`, `nodes fav NET:id [on|off]`,
`nodes forget NET:id`.

## Migration

1. `ls_extnode_put` (and SDK `lap_map_node`, API 2.6) is a shim: nodes go
   into this table as MESHTASTIC. The 1.5 app also sends waypoints through
   the same call (short name `WP`, signal INT16_MIN); those stay in the small
   marks table MAP already draws. `ls_extnodes()` still answers, converted.
   A put with `has_pos` false clears the record's position, which is how the
   1.5 app took a node off MAP.
2. MeshCore: `note_peer` and `touch_peer` in `ls_mesh.cpp` write every
   verified advert and every hearing; contacts restored from `peers.log` at
   start go in as restored (not heard).
3. MAP draws every network from this table. Live MeshCore peers keep their
   card, FOLLOW and INSPECT; a MeshCore record that is not a live peer (the
   stack is off, or it was evicted from the 12-peer table) is still drawn.
   GO TO lists every table record with a position under the live MeshCore
   peers, tagged by network (`MT Ana handheld`), and centres on it.
4. WARDRIVE logs records whose `seq` moved since its last pass, skipping
   its own writes; its LoRa sampler writes LoRaWAN and Meshtastic senders.
5. PARTY members with a position are written as PARTY records.
6. SDK API 2.13: `lap_node_put`, `lap_nodes`. Apps may write MESHTASTIC and
   LORAWAN records only. `LAP_NODE_SAVED` (or a `heard_unix` over a minute
   old) means "from my saved list, not heard now"; `LAP_NODE_FORGET` removes
   the record. MESHTASTIC 1.6 puts nodes with role, key and, from its saved
   list, the real heard time; remove and CLEAR NODES forget them; waypoints
   stay on `lap_map_node`. MESHLING 1.4 reads `lap_nodes` and meets MeshCore
   and Meshtastic nodes heard in the last 15 minutes; a MeshCore node hashes
   as before, so an old pet does not meet its old friends again. Both apps
   then need firmware with API 2.13 (MESHLING was built as API 1.3 before).
7. First boot on new firmware: no `nodes.bin`; MeshCore's contacts and the
   MESHTASTIC app's saved list fill it, and it is saved a minute later.

## What is actually proven

| | evidence |
|---|---|
| Both networks in one table, newest first | `test_ls_nodes` both_networks_in_one_table_newest_first, 13/13 cases pass, also 13/13 under `LS_SANITIZE` |
| App puts: saved records stay apart, FORGET removes, bad sizes refused | lap_node_put_keeps_saved_apart_and_forgets |
| An update keeps what it does not carry | an_update_only_overwrites_what_it_carries |
| Age-out, favourites and clockless records stay | nodes_age_out_but_favourites_and_clockless_ones_stay, nodes_heard_without_a_clock_age_by_uptime |
| Save and reload keep both networks, links, favourites | save_and_reload_keeps_both_networks_links_and_favourites |
| A torn save falls back; another layout is set aside | a_torn_save_falls_back_and_a_new_layout_is_set_aside |
| Full table evicts the stalest, keeps favourites | a_full_table_evicts_the_stalest_and_keeps_favourites |
| Same person link is manual, both ways, cleaned up | same_person_link_is_manual_both_ways_and_cleaned_up |
| `ls_extnode_put` is a shim; waypoints stay marks | extnode_put_is_a_shim_and_waypoints_stay_marks |
| PARTY still passes with the table linked in | `test_party_core`, `test_party_voice` exit 0; `test_party_core` also under `LS_SANITIZE` |
| MeshCore feed links and passes | `test_mesh_backend` 24/24 (plain and `LS_SANITIZE`), `test_radio_release` 3/3 |
| MAP draws MC, MT and PT from the table | lssim `LSSIM_MAP_NODES=1` portrait and landscape render; GO TO lists `MC Ana`, `MT Ana handheld`, `MT Lake Base`, `PT BEN` |
| MAP with a full table (256 + 6 puts) | `LSSIM_MAP_STRESS=120` under `LS_SANITIZE`: "map stress: ok, 120 frames" |
| Firmware cost | see Size and RAM above; `ramgate.py` PASS, `size_gate.ps1` PASS (7,856 bytes free) |
| Host gate | `bench/verify.ps1 -Level host` VERIFY OK (689 s) before the GO TO entries; the MAP, lssim and node tests rerun after them |
| Heap on the board, same board A/B | SX1262 T-Display P4, clean boot, 40 s, `perf_probe.py` against an `ebe6719c3` build: internal free -368, DMA low-water -368, PSRAM free -105,588; GATE PASS. Against the October 2.13.2 baseline file it fails on PSRAM and DMA low-water, which the same-board A/B shows predates this change |
| MeshCore adverts feed the table on air | SX1262 board, real adverts from another MeshCore node nearby (-25 to -37 dB): `nodes list` shows it with RSSI, hops, via radio 0; a second contact comes in as restored from MeshCore's own list |
| MESHTASTIC 1.6 puts its saved list through `lap_node_put` | the app's 17 saved nodes appear as `MT ... saved` records after ALLOW; no live Meshtastic packet was heard in 5 minutes on the default MediumFast slot |
| The table survives a reboot | `nodes save`, esptool hard reset, apps do not autostart: 16 Meshtastic and 2 MeshCore records back from `nodes.bin`, MeshCore ages marked as before this boot |
| Age-out on load | one Meshtastic record last heard 21 days earlier was dropped by the 7-day limit when `nodes.bin` loaded |
| MAP after the reboot | GO TO lists `NODE` MeshCore peers and `MT` table records in one list; picking an `MT` record centres MAP on two Meshtastic node symbols drawn from the table; picking the MeshCore node shows it with live RSSI |
| MESHLING 1.4 reads `lap_nodes` | on the board it counts the one MeshCore node heard in the last 15 minutes |
| WARDRIVE and PARTY modules link against the new exports | `mod put` of both rebuilt modules, `mod load`: loaded and linked; WARDRIVE opens to READY |
| A live Meshtastic packet feeds the table | LR2021 T-Display P4 as the sender (MESHTASTIC 1.5, US MediumFast, 1 dBm, internal antenna), the SX1262 board running MESHTASTIC 1.6 receive only: the sender's NodeInfo shows in `nodes list` within seconds as an `MT` record heard this boot at -45 dB; SEND POSITION NOW adds its position to the same record |
| MAP shows the live Meshtastic node | GO TO lists it as `MT` with range, bearing and age; picking it centres MAP on its symbol drawn from the table, before and after a reboot |
| The live record survives a reboot | `nodes save`, esptool hard reset: the record is back with name, RSSI and position, its age marked as before this boot |
| Same person link on the board | `nodes link` joins the sender's MeshCore and Meshtastic records; `nodes list` shows the link on both, and it is still there after the reboot and after the MeshCore node is heard again |

Not proven yet: WARDRIVE logging table records during a drive; PARTY writing
members; the link tag on the MAP label (checked in `nodes list` only); the
board-side per-frame cost of the MAP node layer (`perf_probe.py` got no `top`
figures from this firmware).
