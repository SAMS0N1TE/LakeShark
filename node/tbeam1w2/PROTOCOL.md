# LakeShark Node protocol (T-Beam 1W2)

The node is a radio the P4 drives. The P4 is the BLE central and the node is a
peripheral. Everything is text: one command per line in, one event per line out.
The same commands also work on the node's USB console (COM port, any baud).

## BLE

| | UUID | |
|---|---|---|
| service | `6c730001-4e4f-4445-8000-4c616b655368` | in the advert |
| CMD | `6c730002-...` | write or write-without-response. Use **without response** (see below). |
| EVT | `6c730003-...` | notify. Every line ends in `\n`; a line longer than MTU-3 arrives in several notifications, so join until `\n`. |

- The advert name is `LS-NODE-XXXX` (the last two BT MAC bytes).
- The scan response carries company `0xFFFF` with `'L' 'S' job wd batt`. `job` is 0 idle, 1 watch, 2 survey or 3 census. `wd` is 0 or 1. `batt` is in 0.05 V steps, and 0 means USB with no cell.
- There is no pairing and no bonding, and the node never asks for a connection update.
- The node sends `HI ...` as soon as EVT notifications are enabled.
- Send commands with write-without-response. With a radio job running, a Windows central's write-with-response failed while notifications kept flowing (2026-12-08). Write-without-response held the link through every job.

## Commands

| command | does |
|---|---|
| `hello` | `HI node=tbeam1w2 name= fw= mac= radio=ok lr=1.24 spi_khz= session_khz= caps=...` |
| `ping` | `PONG <ms since boot>` |
| `stat` | `ST up= job= wd= bat= pa= heap= psram= gps=fix,sats ev=` (also every 15 s while linked) |
| `wd on` / `wd off` | wardrive helper: the S3's Wi-Fi and BLE observer |
| `watch <MHz>[,<MHz>...] [thr=8] [bw=12.5] [g=10] [b=4]` | channel activity on up to 6 frequencies |
| `survey <lo> <hi> [k=500] [g=10] [b=4]` | peak-hold spectrum, 128 columns. `k` is 125, 250 or 500 kS/s |
| `census <MHz> [ksps=500] [thr=10] [fp=500] [g=10] [b=4]` | burst census with fingerprints. `thr` is dB over the floor, `fp` is the match window in Hz, `g`/`b` fixed gain and boost (chip AGC pins the floor near -17 dBFS) |
| `stop` | ends the radio job (`wd` is separate) |
| `note <text>` | text on the node's OLED |
| `screen home\|wd\|watch\|survey\|census\|log\|next` | OLED screen |
| `shot` | the OLED framebuffer as `FB` lines (mirror it on the P4) |
| `gps` | `GP lat lon alt sats hdop utc`, or `GP nofix sats= utc=` |
| `clock <hz>` | FIFO session SPI clock (default 26666666; 0 = command clock) |

Only one radio job runs at a time, and starting one stops the last. `wd` runs beside any radio job.

## Events

| line | meaning |
|---|---|
| `OK <cmd> ...` / `ER <cmd> <reason>` | command result |
| `JOB <name> done` | the radio job ended |
| `WF <bssid> <rssi> <ch> <auth> <ssid>` | Wi-Fi AP: new, or seen again after 60 s. The SSID is the rest of the line. |
| `BL <addr> <atype> <rssi> <kind> <name>` | BLE device: new, or again after 60 s. `kind` is one of findmy, tile, smarttag, chipolo, fmdn, apple, msft, samsung, google, fastpair, beacon, sensor, hid, audio or `-`. |
| `DT tracker <addr> <kind> seen=<min>m n=<count> rssi=<r> [moved=<m>]` | a tracker that has stayed with the node 10+ minutes; repeats every 5 min |
| `GP lat lon alt sats hdop utc` | node GPS (L76K), every 5 s while `wd` is on |
| `CA <hz> on <dB_over_floor> <dBFS> <node_ms>` | carrier keyed on a watched channel. `node_ms` is the node's uptime clock in ms (wraps after 49 days), for dropping stale key-ups and comparing two nodes |
| `CA <hz> off <ms> <peak_dB_over_floor> <node_ms>` | carrier dropped |
| `WS <passes> <ms>/pass <ms>/dwell <hz>:<dB_over>:<floor_dBFS> ...` | watch levels every 10 s |
| `SV <lo_hz> <hi_hz> <first_col> <hex>` | 64 columns per line; each byte is dBFS+160 |
| `SP <hz> <dBFS> <ms_per_pass> <steps>` | strongest column of a pass |
| `XT t_s abs_hz off_hz p2_off_hz p2_db width_hz dur_ms rise_us pwr_db n fp=<id>` | one burst (census), at most 10 a second |
| `FP <id> new <hz> <dev_hz\|ook\|wide> <dur_ms>` | a new emitter fingerprint. `wide` fills the filter, so it matches on duration only |
| `FP <id> sum <hz> n=<count> <first_s>s..<last_s>s` | per fingerprint, when census ends |
| `CS <session> bursts <n> ids <n> floor <dBFS> peak <dBFS> overruns <n> quiet <n>` | every 30 s session. `quiet` counts XT lines held back by the rate cap |
| `FB <n> <hex>` | framebuffer rows 0..15: page n/2, columns (n%2)*64, bit 0 = top row |

## Radio notes

- Commands run at 16 MHz SPI. FIFO sessions run at 26.67 MHz once the TCXO runs.
- watch and survey keep **one** FIFO session open and retune inside it. The vendored library gained `lr2021_iq_session.hop` for this: standby on the crystal, SetRfFrequency, clear the FIFO, receive.
- A dwell costs about 8 ms at 500 kS/s and 14 ms at 125 kS/s. That compares with about 75 ms for a full configuration plus a session (chip reset and restore) per frequency. Survey sweeps about 50 MHz/s.
- Hops never recalibrate the front end and never change the RX path. A survey span or a watch list must stay on one side of the LF/HF split.
- census copies the FIFO into a 512 KB PSRAM ring and analyses on core 0. At 500 kS/s the 1 KB FIFO leaves about 0.5 ms of slack, so the FIFO sink only copies. The S3 has no double-precision FPU; per-sample math stays integer.
- census at `ksps=1000` uses the IQ8 route and its floor sits near -20 dBFS; use 500 or less for detection.
- Stay off 915.000 MHz ±200 kHz while the other bench session runs carrier tests there.
