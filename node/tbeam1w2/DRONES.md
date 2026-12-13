# DRONES on the node (fw 0.9.0)

Drone Remote ID (ASTM F3411) on the T-Beam 1W2: the aircraft broadcasting their identity and position nearby, on
the OLED and as `RI` lines. The decoder is LakeShark's: `components/rid/ls_rid.c` is its `components/apps/tui/ls_rid.c`
(with a pthread lock on the host and without LakeShark's "seen" log hook and console command), and
`test/run_rid_test.py` runs LakeShark's `bench/tests/test_rid.c` on it, plus a Wi-Fi case (8 of 8). The node supplies
the feeds (`main/node_drones.c`) and the app (`main/node_ui_dr.c`).

Receive-only: nothing connects to an aircraft and nothing is sent.

## What is heard

| Source | On the node |
|---|---|
| Bluetooth 4 legacy adverts | Service data for UUID 0xFFFA with application code 0x0D, from the S3's passive observer. Every advert the observer hears goes to the decoder, whoever turned it on (WARDRIVE, BUG HUNT or DRONES), so a drone heard during a wardrive is in the table too |
| Wi-Fi beacons | The vendor element with OUI FA:0B:BC, type 0x0D (the same messages after a counter), from beacons and probe responses while WARDRIVE scans. Added on the node: LakeShark's survey adapter does not pass these elements |
| Not heard | Bluetooth 5 Long Range (coded PHY) extended adverts: this firmware's NimBLE build scans legacy adverts only, and turning on extended advertising would change how the link advertises. Wi-Fi NAN action frames. Proprietary links (DJI's own drone ID and the like) |

The table holds 32 aircraft; one is dropped 60 s after its last message. Basic ID, Location, Authentication, Self ID,
System and Operator ID messages and message packs are decoded; malformed packs change nothing. An aircraft that
sends a serial number and a registration ID is one entry, and two aircraft behind one address stay two.

Identities and positions are what the aircraft says about itself. Authentication pages are shown as seen, never
verified.

## The app

DRONES sits after BUG HUNT in the main menu.

- **LIST**: the aircraft, nearest first when the node has a GPS fix (CONFIG: loudest or newest instead). A row is
  the end of the ID (serials share their maker's prefix), the distance or the RSSI, then height, speed, age and
  WIFI when it came in a beacon. A pin marks an aircraft with a position, a star one in emergency or system failure.
  OK opens its page; OK on an empty list starts listening.
- **RADAR**: north up around the node's fix, aircraft as squares, their operators as crosses, a dotted ring at half
  the range; the range steps from 100 m to 25 km to hold the farthest. UP/DOWN chooses an aircraft, shown on the
  right; OK opens its page. Without a fix it says so: positions need yours.
- **An aircraft's page**: status, RSSI and age; distance and bearing (or its coordinates); altitude and height
  (above ground or take-off, as it says); speed, track and climb; the operator's distance and bearing, or the
  operator ID; the self ID text, or the UA type. UP/DOWN goes through the list.
- **CONFIG**: LISTEN, SORT, NEW DRONE (a toast on any screen when an aircraft joins the table while listening),
  UNITS (shared with GPS), CLEAR LIST.

## RF WATCH (an SD app since fw 0.9.0)

Control links and video by RF alone, on the LR2021, for aircraft that send no Remote ID. It ports LakeShark's drone watch: its evidence engine (`components/apps/tui/ls_drone_watch.c`) and its ELRS/Crossfire cadence test (`components/lakeshark/radio/lr_link_detect.c`, copied as it is).

- In fw 0.8.0 it was a third DRONES screen, built into the firmware.
- Since 0.9.0 it is a native app on the SD card (SDK.md): `sdk/apps/rfwatch/` holds `dwatch.c`, `lr_link_detect.c` and `rfwatch.c`, which has the radio job and the screen.
- Install it with `python sdk/napp.py put sdk/apps/rfwatch/build/RFWATCH.elf --port COMx`, then open it from SD APPS.

The radio job takes 2 s turns:

| Turn | What it does | At best |
|---|---|---|
| ELRS 900 | 27 ms on each ExpressLRS 900 channel (FCC915: 52 x 500 kHz from 902.25 MHz; EU868: 14 from 863.25), RSSI read as fast as the bus goes (about 12,000 a second). Each burst start goes to the cadence test, which names ELRS (1000 Hz bursts) or Crossfire (150 / 50 Hz) hopping by its packet rate. Five turns on one plan, then the other | POSSIBLE (LIKELY needs LoRa CAD, below) |
| 900 HOP | rows of 71 bins over 860..930 MHz: narrow bursts on five channels or more at a steady cadence | POSSIBLE |
| 2.4 GHz | rows of 84 bins over 2400..2483.5 MHz, to two tests: wide bursts repeated off Wi-Fi channels 1/6/11 and off beacon cadence (2.4 WIDE, a digital video link maybe), and narrow hops (ELRS 2.4 by RSSI) | POSSIBLE |
| Remote ID | the aircraft in the Remote ID table; the watch keeps the BLE observer on | CONFIRMED |

What is not here from LakeShark: LoRa CAD on SF5..SF9 (its chip program), the ELRS 2.4 LoRa preamble listen, analog 5.8 GHz video (needs a HackRF), its settings file and its seen log. While WARDRIVE scans, the S3's own probe requests can show up in the 2.4 GHz rows.

- OK on its screen, or `app do on`, starts the job. It replaces any running radio job.
- STOP, `app stop` or `app do off` ends it.
- `app do list` lists what it has as `DW` lines.
- A new or approaching entry also sends a `DA` line and, with DRONES' NEW DRONE setting on, a toast on any screen while the app is open.
- Entries go 60 s after they were last seen.
- The OLED holds its frame during the 900 MHz turns, as for every sub-GHz job, and runs freely during the 2.4 GHz turn.
- The screen has one row an entry (MAYBE, LIKELY or RID), with frequency, link rate or level, CLOSER / AWAY and age.
- `app do src NAME on|off` turns one source off or on; `app do clear` empties the list.

## Not yet tested

A real aircraft's Remote ID broadcast, and a real ELRS or Crossfire transmitter.
