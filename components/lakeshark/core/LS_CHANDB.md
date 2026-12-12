# LS_CHANDB: the learned channel database (plan Phase 6.2)

Every decoder writes what it heard to one table, keyed by frequency, place and mode. That table is the board's own channel list. It is built from the air, not from RadioReference or RepeaterBook.

## Table

- Records:
  - `ls_chan_t`, 120 bytes
  - 4096 records, held in PSRAM
  - saved to `/sdcard/lakeshark/chandb.bin`: header with magic, version and CRC32, written to a temp file then renamed
- Merging:
  - one record per mode within 1 kHz and the same 5 km cell
  - P25 records split when NAC or system differ
- Each record keeps:
  - first seen, last seen, seconds up, hits
  - best and last RSSI
  - place
  - NAC, WACN, SYSID, RFSS, site
  - DMR colour code
  - the last 6 distinct ids (talkgroups, capcodes, ICAO, MMSI), with a count of all distinct ids seen
  - label, flags: favourite, user, hidden
- Ageing: rows unseen for 90 days age out on load. Favourite and user rows never age out.
- Eviction when full: the stalest unprotected row goes first.

## Writers

- Timeline tap, `ls_decoded_tap` in `main/ls_chandb_board.c`:
  - called first thing in `ls_decoded_publish` (`components/lakeshark/core/ls_decoded.c:36`), so it learns even with no timeline reader
  - weak, so builds without the board service link and skip it
  - kinds: POCSAG and FLEX (capcode), APRS, AIS (MMSI), ADS-B (ICAO, 1090 MHz when the event has no frequency), mesh, P25 calls (talkgroup), ACARS, LoRa
  - events from `sim` and events with no frequency are skipped
  - an 8-entry cache drops the same frequency, mode and identity within 10 s before any lookup
  - no allocation, no logging and no card I/O on the decoder's task
- Frequencies now carried by the decoders:
  - POCSAG and FLEX page events: the receiver frequency
  - APRS: the RX head centre (`rx/rx_fm_data.c:101`) or radio B's session frequency (`radio/lrb/lrb_chip.c:160`)
  - AIS: the centre plus or minus 25 kHz for channel A or B (`apps/fm/ais_store.c`)
  - MeshCore direct and channel messages: the LoRa frequency (`components/meshcore/ls_mesh.cpp:992`, `:1155`)
  - raw LoRa packets from the app radio API go to the tap only, not the shared timeline (`components/apps/tui/ls_lap_radio_io_hw.c:307`)
- P25 control channel, `ls_chandb_board_p25` (`apps/p25/app_p25.c:1271`):
  - only after the acquisition epoch accepts the frame, with the tune captured before decoding
  - network status gives NAC, WACN and SYSID; RFSS status gives SYSID, RFSS and site
- DMR, `ls_chandb_board_dmr` (`apps/dmr/dmr_watch.c:200`): colour code from checked link control, embedded signalling, slot type, CSBK and data headers; the group talkgroup when there is one.
- Start and save:
  - start after the boot SD mount (`main/headless_main.c:3910`) or a later `sd mount` (`main/compact_ui.cpp:2868`)
  - the deferred housekeeping loop saves a dirty table every 60 s (`main/headless_main.c:1234`), never the UI task
- CSV and CHIRP import: `chandb import <file>` from `/sdcard/lakeshark`. Frequencies parse as exact decimals (no floating point), rounded half up to 1 Hz.
- User edits (label, favourite, hide, forget) and a full CSV export exist in the core API and its host tests, but nothing in the image calls them yet, so the linker leaves them out. They wait for a FREQS or SCAN screen. Until then `/sdcard/freqs/learned.csv` is the board's export.

## Readers

- FREQS: a `learned` bank (`/sdcard/freqs/learned.csv`, group LEARNED, up to 512 rows), rewritten when FREQS opens and the table changed (`components/apps/tui/ls_freqs_learned.c`).
- SCAN: `chandb scan [km]` replaces the active SCAN list with learned channels near here (30 km default; all rows without a fix). An empty result keeps the active list.
- WHAT IS THAT: a learned channel within 3 kHz and 50 km adds +20 to the matching family. Its reason reads `heard here before: NAC 293 SYS 1A2` (`main/ls_sigid_ctx.c`).
- Console: `chandb [list|near] [n|km] | save | import <f> | scan [km] | clear yes`.

## Size

- Internal RAM: +16 B for the service (a lock and two atomics). The 8-entry cache is in PSRAM. `bench/ramgate.py`: +240 B over baseline with sig-id, PASS.
- PSRAM: 499,712 B for records and indices.
- Flash: T-Display image 4,718,048 B, 544 B free in the 0x480000 slot (`bench/size_gate.ps1` PASS). Base `ebe6719c3` was 4,717,648 B (944 B free), so this and sig-id together are +400 B net.
- How it fits:
  - a `strtold` frequency parser had pulled in 15 KB of 128-bit float library; it is an integer decimal parser now
  - `sigid.c`, `sigid_pack.c` and `sigid_channel.c` build at -Os (they run once per identify request), about 4 KB
  - the console edit and export verbs went; their core functions stay for a future screen

## Proven

| What | Where | Result |
| --- | --- | --- |
| Merge, splits, id ring, eviction, ageing, save/load, torn and damaged files, concurrent observers, CHIRP and CSV import, exact decimal frequencies, export paging, SCAN conversion | `bench/tests/test_ls_chandb.c` | 21/21 pass, plain and UBSan trap build |
| Board service: boot load and repeated mount, decoded kinds, sim and burst filter, P25 and DMR identities, `chandb scan` with and without a fix, 60 s save, console import and re-import, refused paths | `bench/tests/test_ls_chandb_board.c` | 1/1 pass |
| Learned rows to a FREQS bank and back: P25 NAC/SYSID/favourite/place, DMR colour code, pager label | `bench/tests/test_freqs_learned.c` | pass |
| Learned P25 site lifts WHAT IS THAT and names its NAC | `test_sigid_eval` site checks | pass |
| RX head builds that do not link the board service | `test_rx_head` | 6/6 pass |

## Not proven yet

- Anything on a board.
- Real decoders filling the table over a drive.
- The standalone Meshtastic app publishes no decoded event, so its packets are learned as LoRa, not MESHTASTIC.
