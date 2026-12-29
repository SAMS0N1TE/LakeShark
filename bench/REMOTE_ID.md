# DRONES and Remote ID

The receiver in `components/apps/tui/ls_rid.c` implements the public ASTM
F3411 byte layouts independently. It consumes complete BLE advertising data
from LakeShark's existing BLE owner. It neither connects nor transmits.

The parser accepts service-data AD fields for UUID 0xFFFA with application
code 0x0D, an advertising counter and a validated message. It handles 25-byte
Basic ID, Location, Authentication, Self ID, System and Operator ID messages,
plus bounded message packs. AD framing and message lengths are checked before
publishing table changes. Authentication metadata is displayed but signatures
are not verified; broadcast identities and coordinates are untrusted reports.

The live table holds at most 32 entries and expires contacts after 60 seconds.
DRONES displays identity, signal, age, reported aircraft and operator positions
and decoded flight details. With a receiver GPS fix and a recent reported
aircraft position, it computes distance and true bearing. Otherwise the radar
uses illustrative RSSI ranking, which is not physical distance or bearing.
DRONES keeps no persistent records. The console supports `rid`, `rid detail N`
and `rid clear`.

SWEEP also consumes validated Remote ID observations. Its optional alert log
records uptime, MAC, category, radio and RSSI, without location or payload.

Over Wi-Fi, `app-sdk/lib/lap_rid.c` finds the same messages in a management
frame: a beacon's vendor element FA:0B:BC with type 0D, or the service
discovery frame of Wi-Fi Aware with the service ID 88:69:19:9D:92:09. The
layouts are those of ASTM F3411 and of the Wi-Fi Aware specification. `lap_rid_ad()`
wraps the messages as Bluetooth service data, so `ls_rid_advert()` checks and
reads both alike. `components/apps/tui/ls_rid_wifi.c` in the drones module takes
the frames from the capture code apps use (`ls_lap_capture_own()`), on channel 6
or on the channel of the network the board is on. The C6 needs the monitor
firmware. The French element 6A:5C:35 of 2019 is not read.

Host checks in `bench/tests/test_rid.c` exercise message vectors, bounds,
random AD lengths, concurrent scanning/snapshots and fresh-position summaries.
`bench/tests/test_lap_rid.c` does the same for the two Wi-Fi frames, and
`bench/tests/test_drones_wifi_ui.py` plays a made-up capture through the page.
They establish parser behavior, not hardware reception or identity authenticity.
