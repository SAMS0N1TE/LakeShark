# LakeShark Node protocol (T-Beam 1W2)

The node is a radio the P4 drives. The P4 is the BLE central and the node is a
peripheral. Everything is text: one command per line in, one event per line out.
The commands also work on the node's USB console (COM port, any baud), with
link-only commands called out below.

## BLE

| | UUID | |
|---|---|---|
| service | `6c730001-4e4f-4445-8000-4c616b655368` | in the advert |
| CMD | `6c730002-...` | write or write-without-response. Use **without response** (see below). |
| EVT | `6c730003-...` | notify. Every line ends in `\n`; a line longer than MTU-3 arrives in several notifications, so join until `\n`. |

- The advert name is `LS-NODE-XXXX` (the last two BT MAC bytes).
- The scan response carries company `0xFFFF` with `'L' 'S' job wd batt`. `job` is 0 idle, 1 watch, 2 survey, 3 census, 4 mesh, 5 SD app, 6 replay, 7 pagers or 8 meters. `wd` is 0 or 1. `batt` is in 0.05 V steps, and 0 means USB with no cell.
- There is no pairing and no bonding, and the node never asks for a connection update.
- The node sends `HI ...` as soon as EVT notifications are enabled.
- Send commands with write-without-response. With a radio job running, a Windows central's write-with-response failed while notifications kept flowing. Write-without-response held the link through every job.

## Commands

| command | does |
|---|---|
| `hello` | `HI node=tbeam1w2 name= fw= mac= radio=ok lr=1.24 spi_khz= session_khz= caps=...` |
| `ping` | `PONG <ms since boot>` |
| `stat` | `ST up= job= wd= bat= pa= heap= psram= gps=fix,sats ev=` (also every 15 s while linked) |
| `health` (USB) | `HEALTH` reports uptime in ms, job, wardrive state, internal heap and PSRAM free bytes and low-water marks, boot reset reason, P4 link state and disconnect count. It is followed by one `STACK id= bytes=` record per task. |
| `wd on` / `wd off` | wardrive helper: the S3's Wi-Fi and BLE observer. `wd off` takes Wi-Fi down again (about 60 KB of heap back) |
| `wd watch` | start WARDRIVE's category watch on the same Wi-Fi and BLE scanners. It keeps running across screen changes. `wd off` stops it |
| `watch <MHz>[,<MHz>...] [thr=8] [bw] [g] [b=4]` | channel activity on up to 6 frequencies. `bw` (kHz, up to 125) defaults to 100 when every frequency is in an ISM band (300-350, 433.05-434.79, 863-870, 902-928 MHz), so both 2-FSK tones count, and 12.5 elsewhere |
| `survey <lo> <hi> [k=500] [pb=100] [g] [b=4]` | peak-hold spectrum, 128 columns. `k` is 125, 250 or 500 kS/s; each dwell uses `pb` % of the k/4 kHz filter width, so a 20 MHz span is 160 dwells at k=500 |
| `census <MHz> [ksps=500] [thr=5] [fp=1500] [g] [b=4]` | burst census with fingerprints. `thr` is dB over the floor, `fp` is the match window in Hz, `g`/`b` fixed gain and boost (chip AGC pins the floor near -17 dBFS) |
| `mesh <preset> [MHz] [sf= bw= cr= sync= pre=]` | packet listener on the LR2021's own modems. Presets: LF MF SF LS MS SS LM (Meshtastic, US default slots), MC (MeshCore US), ZW, B37..B39, Z11..Z25. On a LoRa preset the options replace its setup (`bw=62.5\|125\|250\|500`, `cr=5..8` for 4/5..4/8, `sync` in hex, `pre` the preamble in symbols, send and receive) and the job forwards frames and sends (Mesh job below). Echo: `OK mesh <name> <MHz> sf<n> bw<kHz> cr<n> sync=<hex> pre=<n>` |
| `mesh arm [dBm]` / `mesh disarm` / `mesh tx` | the send gate (Mesh job below) |
| `mesh stat` | `MX stat job= frames= bad= irq=<hex> preambles= polls= rssi_pre= floor=`: frames and bad frames this job, every IRQ bit seen (OR), preamble IRQs, the strongest RSSI read at a preamble and the band floor. For a job that hears preambles and no frames |
| `mtx <seq> <k>/<n> <hex>` | one part of a frame to send on the running mesh job |
| `bughunt room\|car [min] [us\|ar\|both] [no24]` | (the BUGHUNT SD app: the node opens it and runs `app do ARGS`; any `NAME ARGS` with `/apps/NAME.elf` on the card works the same) BUGHUNT sweep for trackers and bugs (BUGHUNT.md): ROOM 4 min, CAR 10 min by default; `ar` Argentina's cell bands, `both` the two; `no24` leaves 2.4 GHz out. `bh` is the same command |
| `bughunt hunt <MHz>` / `bughunt hunt ble <aa:bb:cc:dd:ee:ff>` | the finder on a frequency (150-1100, 1500-2500 MHz) or on one Bluetooth address, as `HL` lines |
| `bughunt find` | the verdicts of the last sweep again, as `BF` lines |
| `drones on\|off` | keep the Bluetooth observer on for drone Remote ID and report aircraft as `RI` lines (DRONES.md). `rid` is the same command |
| `drones [list]` / `drones detail [n]` | the aircraft heard in the last 60 s as `RI` lines (detail adds UA type, ID type, message set, operator ID, self ID), then `DR <n> on\|off` |
| `drones clear` | forget every aircraft |
| `app open\|close\|do\|info\|putb` | native SD apps (SDK.md). RF WATCH is one: `app open rfwatch`, then `app do on\|off\|list\|clear\|src <elrs900\|elrs24\|hopper900\|wide24\|rid> on\|off`; `list` sends `DW` lines, then `DWS <n> on\|off cycle=<ms> [-<source> ...]` (sources turned off) |
| `drones inject <hex>` | one complete BLE advert's bytes, decoded as if heard from 00:00:00:00:00:01 at -50 dBm: the path from the table to the screen without a transmitter |
| `stop` | ends the radio job (`wd` is separate) |
| `note <text>` | text on the node's OLED |
| `screen home\|wd\|watch\|survey\|census\|mesh\|bughunt\|drones\|pagers\|meters\|napp\|apps\|log\|gps\|sys\|pad\|next\|prev\|off\|on\|live\|hold` | OLED screen (UI.md has the menus). The panel's 400 kHz I2C radiates into the sub-GHz input (434.000 MHz = 1085 x 400 kHz; at census thr=5 it made 165 false bursts a minute, 20 with the screen off). Below 1 GHz the OLED follows RF HOLD. Pager and meter scans can refresh at retunes. `live` keeps it redrawing anyway, `hold` goes back to that default; `off` darkens the panel |
| `screen wdwatch\|wfound\|wdaps\|wddevs\|bleadv` | preview WATCH, FOUND, the WARDRIVE AP or device lists, or 2.4 GHz BLE ADVERTS on the OLED |
| `shot` | the OLED framebuffer as `FB` lines, with pager message text masked in both live grabs and framebuffer recordings |
| `keys tap <key>` | press one TK21 key: `up down left right ok ok_long menu menu_long alt alt_long stick_left stick_right stick_up stick_down` (the BUTTONS map applies) |
| `uisave` | write the OLED UI settings to NVS once no radio job runs (waits up to 3 s, else `ER uisave 1`). The UI sends `stop`, `uisave`, then a new job when its settings changed |
| `gps` | `GP lat lon alt sats hdop utc`, or `GP nofix sats= utc=` |
| `map home <lat> <lon>` / `map home clear` (USB) | Set or clear the MAP HOME position in decimal degrees. It is saved when the radio goes idle. |
| `map peer <lat> <lon>` | Map fallback from the P4 over BLE, also accepted on USB for preview. Nodes advertising `mappos` accept positions in decimal degrees. A valid update has no reply and is kept in RAM for the current boot. |
| `screen map` / `screen maphome` | Preview the map or its HOME settings. |
| `clock <hz>` | FIFO session SPI clock (default 26666666; 0 = command clock) |
| `pins` | the pin map: a `PN <role> <pin\|off> <P5-n\|-> <kind> [reboot]` line per role, then `OK pins` (fw 0.12.0, SDK.md) |
| `pins set <role> <pin>` / `pins off <role>` | move a role: pin as `47`, `IO47`, `P5-6` or `off`. Checked (board pins, straps, ADC1, sharing, I2C buses); `ER pins: <why>` when refused. I2C roles apply at the next boot. Saved to NVS and `/node/pins.txt` once the radio is idle |
| `pins default` / `pins load` / `pins check` / `pins text` | the TK21 wiring back; read `/node/pins.txt` again; check the map; the file's text as `PT` lines |
| `uf2` / `uf2 info` | restart into the TinyUF2 drive (UF2.md), or `ER uf2: ...` when TinyUF2 is not on the flash; `info` only reports. Not from an SD app |

Only one radio job runs at a time, and starting one stops the last. `wd` runs beside any radio job.

`g` defaults to gain step 12 below the LF/HF split (the sub-GHz input has no LNA on this board) and 10 on 2.4 GHz. `OK watch` and `OK census` echo the values in use.

### 433.92 MHz remotes

| command | what it does |
|---|---|
| `census 433.92` | every burst measured: 2-FSK or OOK, carrier, deviation, symbol rate, one ID per transmitter |
| `watch 433.92` | key-ups within +-50 kHz of 433.92, as `CA` |
| `survey 433.05 434.79` | the whole ISM band, 14 dwells, about 0.1 s a pass |
| `census 433.92 thr=3` | weaker senders (more bursts from other things) |

## Events

| line | meaning |
|---|---|
| `OK <cmd> ...` / `ER <cmd> <reason>` | command result |
| `JOB <name> done` | the radio job ended |
| `WF <bssid> <rssi> <ch> <auth> <ssid>` | Wi-Fi AP: new, or seen again after 60 s. The SSID is the rest of the line. |
| `BL <addr> <atype> <rssi> <kind> <name>` | BLE device: new, or again after 60 s. `kind` is the signature token, a general advert class such as `apple` or `fastpair`, or `-`. |
| `DT tracker <addr> <kind> seen=<min>m n=<count> rssi=<r> [moved=<m>]` | legacy tracker report during `wd on`, outside category WATCH |
| `WA <class> <wifi\|ble> <addr> <signature> first=<s> last=<s> n=<count> best=<dBm> [hint=unverified] [pos=<lat>,<lon>]` | category WATCH alert from the node. Classes are `flock`, `police`, `tracker-follow`. First and last are seconds since node boot, and position is the node's last fix at a sighting. Transmitted on EVT when subscribed and printed on USB. |
| `GP lat lon alt sats hdop utc` | node GPS (L76K), every 5 s while `wd` is on |
| `CA <hz> on <dB_over_floor> <dBFS> <node_ms>` | carrier keyed on a watched channel. `node_ms` is the node's uptime clock in ms (wraps after 49 days), for dropping stale key-ups and comparing two nodes |
| `CA <hz> off <ms> <peak_dB_over_floor> <node_ms>` | carrier dropped |
| `WS <passes> <ms>/pass <ms>/dwell <hz>:<dB_over>:<floor_dBFS> ...` | watch levels every 10 s |
| `SV <lo_hz> <hi_hz> <first_col> <hex>` | 64 columns per line; each byte is dBFS+160 |
| `SP <hz> <dBFS> <ms_per_pass> <steps>` | strongest column of a pass, after discounting each column's steady level: a carrier there every pass (a spur) stops hiding newer, weaker peaks |
| `XT t_s abs_hz off_hz p2_off_hz p2_db width_hz dur_ms rise_us pwr_db n fp=<id> mod=<fsk\|ook\|cw\|wide> dev=<Hz> baud=<Bd>` | one burst (census), at most 10 a second. For fsk, abs_hz/off_hz are the centre between the two tones and `dev` is half their spacing; for ook and cw, the carrier. `cw` is a narrow carrier that stays on through the middle 80% of the burst (no keying, baud 0). `baud` is 0 when the runs do not agree or the keying is faster than 3 decimated samples (gate chatter, not a rate). p2 is the second FFT line |
| `XE <fp> <hex>` | the burst's power envelope right after its XT: 32 points, 2 hex digits each, dB over the floor (max of each slice) |
| `FP <id> new <hz> <dev_hz\|ook\|cw\|wide> <dur_ms> [baud=<Bd>]` | a new transmitter. fsk matches on centre, deviation and symbol rate; ook on carrier and rate; cw on carrier and duration; `wide` fills the filter, so it matches on duration only |
| `FP <id> sum <hz> n=<count> <first_s>s..<last_s>s mod=<m> dev=<Hz> baud=<Bd>` | per fingerprint, when census ends |
| `CS <session> bursts <n> ids <n> floor <dBFS> peak <dBFS> overruns <n> quiet <n> dsp <ms>` | every 30 s session. `quiet` counts XT lines held back by the rate cap; `dsp` is the longest burst analysis that session |
| `BH start <room\|car> <s>s steps= lf= hf= bands=` / `BH done <findings> <s>s <passes> passes` / `BH hunt <hz> floor=<tenths> burst=<tenths>` | a BUGHUNT sweep starts or ends (also when stopped early: the verdicts so far), or the finder starts |
| `BS <s> <passes> <samples> <adverts> <findings> <ms>ms lf=<ms>ms hf=<ms>ms open=<ms>ms` | sweep progress every 10 s: one pass of the plan, the sub-GHz and 2.4 GHz looks of the last pass, the last switch of input |
| `BF <i> <kind> <conf> <hz_khz\|addr> <level_tenths> <period_ms> <title>` | one verdict, most important first. `kind`: cell_periodic, ble_follow, wifi_stream, carrier, strong, ism_periodic, wifi_cam, ble_tag, phone, cell_bursts, ble_signature. A frequency verdict gives kHz, a Bluetooth one the address. Level is in tenths of a dBm. `ble_signature` has no confidence score. |
| `DW <n> <source> <possible\|likely\|confirmed> <MHz\|-> <dBm\|-> <steady\|closer\|away> <dB/10s> <label> [rate=<Hz> score=<0..100> ch=<channels> hits=<n>] [id=<uas_id>] age=<s>` | a drone watch entry (RF WATCH, `app do list`). A link verdict has a rate and no level. `DA new ...` / `DA closer ...` (same fields) when an entry is new or starts getting louder, at most once in 30 s for one entry |
| `AN <app\|-> api=<n> radio=on\|off setups_retried=<n>` | `app info`: the open native app (SDK.md). `AK <bytes>` answers each hex line of `app putb` |
| `DS cycle=<ms> looks=<n> bursts=<n> rows9=<n> (<ms>) rows24=<n> (<ms>) floor9=<dBm> floor24=<dBm> live=<n>` | the watch, once a cycle of its turns: RSSI looks and burst starts in the ELRS 900 turn, rows and row time in the others, each band's lowest bin |
| `RI <mac> <ble\|wifi> <rssi> <uas_id\|-> st=<status> age=<s> [pos=<lat>,<lon> [d=<m> brg=<deg>]] [alt=<m>] [h=<m>] [spd=<m/s>] [trk=<deg>] [op=<lat>,<lon>]` | an aircraft's Remote ID, when first heard, when it reports a new position (2 s apart at most) and every 10 s. Status 0 undeclared, 1 ground, 2 airborne, 3 emergency, 4 system failure. `d`/`brg` from this node's GPS fix. A field is left out when the aircraft has not said it or its position is older than 60 s. Spaces in the ID become `_` |
| `HL <now> <peak> <trend> [<bursts> <period_ms>]` | the finder's level twice a second (frequency) or once (Bluetooth), tenths of a dBm, -32768 none heard; trend +1 hotter, -1 colder |
| `FB <n> <hex>` | framebuffer rows 0..15: page n/2, columns (n%2)*64, bit 0 = top row |
| `UI save <MHz> <mod> baud=<Bd> name=<name>` | a signal saved on the node (SUB-GHZ signal page, OK) |
| `UI log sig <MHz> <mod> baud= dbfs= snr= n=` | a heard signal logged from its page |
| `UI log node <id> <name> rssi=` / `UI log ap\|ble <mac> <name> rssi=` | a mesh node, AP or BLE device logged from its page |
| `UI mark <name> <lat> <lon>` | a waypoint marked (GPS > MARK HERE, or a node's position) |
| `MS T\|C\|B\|Z\|W ...` | a mesh job packet as the node decoded it (Meshtastic, MeshCore, BLE, Zigbee, Z-Wave), for people |
| `MR <seq> <tag> <hz> <rssi> <snr> <len> <crc16> <node_ms>` | a LoRa frame heard on the mesh job, CRC good; its bytes follow in MD lines |
| `MD <seq> <k> <hex>` | part k (1..) of frame seq, 96 bytes a part |
| `MT <seq> sent <len> <ms> <dBm>` / `MT <seq> fail <why>` | an `mtx` frame went out (ms from SetTx to TX done) or did not |
| `MX latch <C>` / `MX disarm link` / `MX armed= dbm= sent= fail= queued= latch= pa= trip= clear= by= job=` | the send gate: tripped hot, dropped with the P4 link, or its state (`mesh tx`); `MX stat ...` answers `mesh stat` |

## WARDRIVE WATCH (0.15.0)

BLE and Wi-Fi labels use the P4 signature table and SWEEP's packet checks. A name or other weak pattern can be an
**unverified hint**. WATCH finds Flock and police gear when first seen. A tracker qualifies at three places at least
125 m apart over at least 10 minutes of sightings with a GPS fix, or after at least 15 minutes of sightings without
a fix. A break of more than five minutes resets tracker continuity. An advert that reports an owner nearby resets
the tracker timer. WATCH matches BLE address and address type within a boot. A tag that changes address starts a
new identity. A vehicle signature seen at another place or after a five-minute absence is a repeat sighting.

Each qualifying identity enters FOUND once while retained. CONFIG controls which categories emit `WA` and
trigger the toast, LED and optional buzzer. Quiet mode keeps the LED, OLED and link alerts and silences the buzzer.
The piezo uses the BUZZER pin role if mapped. Vehicle repeats go to FOUND and CSV.

With SD LOG enabled, qualifying sightings enqueue one snapshot for `/node/watch/YYYYMMDD.csv`. The date is UTC at
the finding, with `00000000.csv` used until UTC is available. Position fields are empty without a fix. The SD writer
appends queued snapshots after the WARDRIVE scanner stops and the LR2021 is idle. FOUND continues updating its
in-memory first and last sighting, count, best RSSI and latest place after the snapshot.

## PAGERS and METERS

These LR2021 jobs receive only. With no console arguments, PAGERS scans the
13 P4 US priority channels and METERS scans 910-920 MHz.
Select VHF 152.6000 in PAGERS CONFIG or tune to 152.600 MHz directly.

| Command | Result |
|---|---|
| `pagers [scan[,MHz...]\|us\|[list:]MHz[,MHz...]] [auto\|512\|1200\|2400] [auto\|normal\|invert] [counts]` | POCSAG via the native 2-FSK FIFO. SCAN probes each channel and stays for a detected preamble and its batches. Append up to four user centers to `scan` to include them with the US plan. Use `list:` to scan only user centers, including a single center. AUTO tries all rates and both sync polarities. One center without `list:`, a fixed rate and a fixed polarity listen continuously. With `counts`, each page emits only a `PT` length record and the session ends with `PC`. |
| `pagers stat` | `OK pagers 512=<n> 1200=<n> 2400=<n>`, boot totals. |
| `meters [MHz\|scan]` | ERT SCM, SCM+ and IDM via IQ magnitude and Manchester decoding. Fixed center in 902-928 MHz or 101 overlapping centers from 910.0 to 920.0 MHz. |
| `meters stat` | `OK meters scm=<n> scmplus=<n> idm=<n>`, boot totals. |
| `meters channels` | One `MC <center_hz> <hits> <dwells>` line per center of the latest run, then `OK meters channels`. |

| Event | Fields |
|---|---|
| `PG <capcode> <rate> <len> <channel_hz> <function> <heard_ms> <utc_date> <utc_s> [<kind> <text64>]` | Pager event, rate in bits/s and `heard_ms` in node uptime. UTC is zero until available. The optional suffix contains the message type and text. |
| `PR rssi_x10_min=<n> rssi_x10_max=<n> samples=<n> energy=<n>` | Running RSSI extremes in tenths of dBm and counts of samples and RSSI-gated probes on a single center using the scan modem. |
| `PT rate=<bps> len=<n> text=<0\|1>` | Counts mode only. Decoded character count and whether the message had text. |
| `PC pages=<n> text=<n> syncs=<n> codewords=<n> fixed=<n> bad=<n>` | Counts mode summary. Codeword totals include idle and address words. `fixed` counts corrected words and `bad` counts uncorrectable words. |
| `EM <SCM\|SCM+\|IDM> <id> <consumption> <heard_ms> <use_per_hour\|-> <center_hz>` | Meter reading in its native units, node uptime in ms at reception, and use per hour since the oldest retained reading after any counter reset. A rate needs at least one minute of observations. |

Since 0.16.3, BLE `PG` appends `A` for alphanumeric, `N` for numeric,
`T` for tone-only or `?` for an uncertain interpretation. `text64` is
standard padded Base64 of up to 255 decoded 7-bit characters, or `-`
when empty. `len` counts the characters before the display limit and
excludes the synthetic `(tone)` label. A line fits in 420 bytes before LF.
Join BLE notifications until LF. USB, SD app events and the generic
session log use the existing metadata prefix. Counts mode skips page
history, `PG` and both pager files.

The node keeps 16 recent pages in RAM and meter history for 24 meter IDs
keyed by protocol. SD uses the P4 PAGERS JSONL schema at
`/pagers/messages.jsonl` on the card (`/sd/pagers/messages.jsonl` on the node).
Records include time or uptime, frequency, protocol, baud, levels, capcode,
function, type, source and decoded text. The daily metadata CSVs remain
`/node/pager-md/YYYYMMDD.csv` and `/node/meters/YYYYMMDD.csv`. UTC and the day
come from GPS. Without UTC, rows go to `00000000.csv` and carry uptime.
Writes follow SD LOG and drain after the radio goes idle. Read the pager
JSONL directly from the card. `sd cat` blocks directories named `pagers`.

The METERS OLED classifies ERT types using the rtlamr commodity table.
Type 12 is shared by electric and gas endpoints. The node shows kWh for
the CENTRON type 4 SCM and version 1 type 23 IDM formats. Registers with
unspecified units or multipliers show `raw`, including programmable SCM+
registers. The `EM` fields and daily CSV retain the original counts.
[rtlamr protocol](https://github.com/bemasher/rtlamr/wiki/Protocol) ·
[ERT types](https://github.com/bemasher/rtlamr/blob/master/meters.md) ·
[CENTRON reference](https://www.manualzz.com/doc/7242801/itron-centron-technical-reference-manual?lang=bg)

## SUB-GHZ capture and replay (0.13.0)

The READ screen and `census` share the same OOK and 2-FSK burst decoder.
The existing `XT`, `XE` and `FP` events retain their meanings. A decoded
sender's row follows its protocol and identity as well as its RF signature.
The node keeps a raw clip for each recent keyed row. CW and wide signals
keep their census measurements. Raw clips live in RAM until replaced or reset.

| Command over USB or BLE | Result |
|---|---|
| `sub save <id> [<name>.sub]` | Write the heard clip to `/node/subghz/` on the SD card. The ID comes from `SG heard`. The default name is numbered and includes the protocol. A supplied basename allows letters, digits, underscores and hyphens, up to 32 characters including `.sub`. Existing files are protected. |
| `sub list` | Up to 24 saved RAW files, as `SG file` lines, then `OK sub list <n>`. Refreshes from the card when the radio is idle. |
| `sub arm [dBm]` / `sub disarm` / `sub stat` | The replay gate. Arm and disarm require the BLE link or USB console. An arm lasts for this boot, and a BLE arm ends with its own connection. |
| `sub replay <name>.sub [<repeats>]` | Load a saved RAW file and send it on the LR2021. Default 1, range 1-8. |
| `sub play <id> [<repeats>]` | Send a heard clip from RAM, with the same gate and repeat count. |
| `stop` | End replay at the next burst boundary. |

| Event | Fields |
|---|---|
| `SG heard <id> <hz> <ook\|fsk> <baud> <deviation_hz> <edges> <protocol> <value>` | New or updated keyed row. Zero means the rate or deviation is unavailable. The display value occupies the rest of the line. For raw-only captures the protocol is `OOK` or `2-FSK` and the value is `-`. |
| `SG saved <id> <file> <hz> <protocol> <edges>` | Written successfully. `ER sub save <id> <reason>` means the file was not written. |
| `SG file <file> <hz> <protocol> <edges>` | One replayable saved file. |
| `SG stat armed= hot= dbm= sending= repeat=<done>/<total>` | Replay gate and progress. |
| `SG tx start <total> id=<id> hz=<hz> dbm=<dBm>` | The radio task is starting this request. A file has ID 0. |
| `SG tx repeat <done>/<total> us=<elapsed>` | The radio completed one finite burst. |
| `SG tx <result> <done>/<total>` | Terminal event. `done` means all repeats completed. Other results include `stopped`, `hot`, `disarmed`, `nopa` and `radio error`. |

Saving and file replay pause a running census so the card and radio can share
the SPI bus. Other active radio jobs must be stopped before card access.
Reopen READ to start a new census. SD files use `Protocol: RAW` and signed
microsecond `RAW_Data`. A comment carries the decoded protocol name. 2-FSK
files have a Flipper CC1101 async preset and the measured deviation for node
replay. The CC1101 preset uses its closest available register settings.

Replay uses the same 70 °C PA trip and below-55 °C rearm as mesh. Power
is -9 to +10 dBm at the LR2021 LF PA, with -9 dBm the default. The node
checks the gate and PA reading before every repeat. A temperature latch
or BLE disconnect stops further repeats. Timing must fit the LR2021's
32,767-pair burst buffer, and the frequency must be tunable on the LF path.
There is no regional band list.

## Mesh job: the P4's second mesh radio

A `mesh` job on a Meshtastic or MeshCore preset keeps the LR2021 in LoRa receive and is a second mesh radio for the
P4: the P4 runs the mesh stack, the node moves frames. MESHJOB.md has the design and what is proven.

Received frames (CRC good only):

- `MR` first, then `MD 1..n` with n = ceil(len / 96). `seq` counts frames, 0..65535 and round.
- `crc16` is CRC-16/CCITT-FALSE (poly 1021, init FFFF) of the frame bytes, 4 hex digits. Join the MD parts in order,
  check the length and the CRC, drop the frame if either is off (a line can be lost when the BLE queue is full).
- `tag` is the preset (LF, MF, ..., MC); `hz` the frequency; `rssi` dBm and `snr` dB from the chip, 0.5 dB steps;
  `node_ms` the node's uptime clock.
- MR lines also go to the SD log; MD lines go to BLE and USB only, never the LOG screen.

Sending:

- `mtx <seq> <k>/<n> <hex>`: parts 1..n in order, any size, the frame at most 255 bytes. Keep each line under
  240 characters and under the link's ATT payload (MTU - 3). Part 1 starts a new frame and drops an unfinished one.
- After the last part: `OK mtx <seq> <len>` (queued, up to 4) or `ER mtx <seq> <why>`. A bad part gives
  `ER mtx <seq> args|hex|order|len`. Then `MT <seq> sent ...` or `MT <seq> fail ...` once the radio is done.
- `why`: `disarmed`, `hot` (latched), `nojob` (no LoRa mesh job), `band` (the job is at 1.5 GHz or above; the node
  sends on its sub-GHz PA only), `nopa` (no PA reading for 60 s), `full`, `host only` (it came from the OLED or an SD
  app).
- `MT <seq> fail <why>`: `disarmed`, `hot`, `nojob` or `band` when the gate closed while the frame was queued (a
  latch or a disarm drops the whole queue), `radio <err>` when the chip refused a step or TX_DONE never came.
- The frame goes out with the job's SF, BW, CR, sync word and `pre` (default 16; 32 for MeshCore SF 7..8, as
  LakeShark's MeshCore sends), explicit header, CRC on. Receive uses the same `pre`: the LR2021 loses a frame whose
  preamble is much longer than its setting (set to 8, it flagged the preambles of 32-symbol MeshCore frames and
  never found a header), so `pre` should match what the senders use. The node waits while a preamble was heard in the last
  header time (at most 3 s), then sends and goes straight back to receive.

The send gate:

- Off at boot and never stored. `mesh arm [dBm]` turns it on, only from the BLE link or the USB console:
  `OK mesh arm <dBm> pa=<C> by=link|usb`. dBm is the LR2021's LF PA, -9..22, default -9 (the lowest); the board's
  1 W PA follows it.
- Armed over BLE, it drops when that P4 connection ends (`MX disarm link`); a new connection must arm again.
  `mesh disarm` turns it off. Queued frames then fail with the reason.
- PA thermal latch: the PA thermistor is read before arming, before a send if the last reading is over 2 s old,
  and every 5 s during a LoRa mesh job while armed or latched, the link up or not. At 70 C the gate latches off (`MX latch <C>`) and `mesh arm`
  is refused until the PA is under 55 C. The fan stays on its own setting (AUTO spins at 50 C).
- The gate does not follow the job: changing preset keeps it armed. It does nothing without a LoRa mesh job.

## PAD: the stick as a mouse, a dial and a remote

The TK21 stick (JOYSTICK.md) drives a pad mode on the node. On the OLED: PAD tab, OK, pick one; MENU leaves.

| Command | What it does |
| --- | --- |
| `pad` | `PD st mode= to= speed= dial= val= stick= moves= clicks= keys= hid= host= sent= dropped=`, `PD rf ...` and `PD wifi ...` |
| `pad mouse` / `pad keys` / `pad dial [PCVOL\|FREQ\|THRESH\|OLED\|LEVEL]` / `pad off` | the mode |
| `pad to line,hid,radio,wifi` | where the pad goes, any mix. `line` is USB serial plus the P4 link; `hid` makes the node a Bluetooth mouse and remote; `radio` sends LR2021 frames (below); `wifi` sends the same frames as UDP (below). `pad to +radio` / `-line` switch one route and keep the rest. Saved; Wi-Fi comes back once the network is joined |
| `pad speed <px/s>` | pointer speed at full lean (default 1400) |
| `pad val PCVOL <0..100>` | the PC says its volume, so the PC VOL dial shows it |
| `pad press <key>` | as if the pad sent the key: up down left right enter esc vol+ vol- mute next prev play |
| `pad move <dx> <dy> [buttons]` | one exact pointer move, as if the pad sent it (tests, remotes); buttons 1 left 2 right 4 middle |
| `pad pair [new\|off]` | pair the frames (below): `PD pair <id> <key hex> ctr=<n>` on the line, or `PD pair <id> off`. `pad pair` keeps a key that exists, `new` makes another |
| `pad wifi [join SSID [PASS] \| to HOST[:PORT] \| off \| forget]` | the Wi-Fi route: `PD wifi state= ssid= ip= to= route= sent= err=`. Joins as a station, never a hotspot; the password is saved, never printed. Refused while WARDRIVE runs (it needs the S3's Wi-Fi) |
| `pad radio [MHz] [pwr=<half dB>] [gap=<ms>] [inv\|norm]` | the radio frames' channel (default 915.000), power (-18 = -9 dBm, the tested setting), rest between frames, frequency sense. Saved |
| `pad hid [forget]` | the Bluetooth mouse's state; `forget` drops every bonded host |
| `pad sim <x> <y> <ms> [held]` | a fake stick lean for tests (-1..1) |
| `pad nudge <N>` | N steps on the dial that is up |
| `pad set [value]` | the stick press on the dial that is up (puts it to work, or answers a card app's `ask`) |

Lines (`line` route; not on the SD log or the LOG screen):

| Line | Meaning |
| --- | --- |
| `PD m <dx> <dy> <buttons> <wheel>` | pointer move, 50 a second at most; buttons 1 left, 2 right, 4 middle |
| `PD k <key>` | a key |
| `PD d <NAME> <value>` | a dial moved |
| `PD set <NAME> <value>` | the stick press put the dial's number to work (FREQ retunes the running watch or census) |
| `PD mode <mouse\|dial NAME\|keys\|off>` | the mode changed |
| `PD ask <DIAL> <app>` | a card app's row waits on this dial (APPS.md) |
| `PD hid paired` / `PD hid lost` | a Bluetooth host paired or left |
| `PD pair <id> <key> ctr=<n>` / `PD pair <id> off` | the frames' pairing changed (the NODE app keeps the key; it is not forwarded to PC OUT) |

`pad/nodepad.py COMx` turns these lines into this PC's mouse, keys and volume (Windows SendInput, else pynput).

### Bluetooth mouse (`pad to hid`)

HID over GATT beside the P4 link, two connections at most. Report map: ID 1 mouse (3 buttons, 16-bit X/Y, wheel), ID 2 consumer (volume, mute, next, previous, play), ID 3 keyboard (arrows, Enter, Esc). Battery and Device Information services (PnP 0x303A:0x8001). Just Works pairing, bonded in NVS; only the HID characteristics ask for encryption, so the P4 link stays unpaired. A new connection is nobody's until it subscribes to EVT or writes CMD (the P4) or subscribes to a report or encrypts (a HID host). While HID is on the advert carries 0x1812 and appearance 0x03C2.

### Radio frames (`pad to radio`)

Like a 2.4 GHz dongle mouse, sub-GHz. 2-FSK, 9600 baud, +/-20 kHz, unshaped, 48 preamble bits (0x55), 32-bit sync 0x4C535032 ("LSP2"), 16 bytes, no chip CRC or whitening: the frame carries its own tag and is PN9-scrambled. Sent as an I/Q burst through the radio library (125 kS/s, LF PA): about 25 ms on air and 78 ms a frame with the radio's reset after it, so 8 to 13 frames a second. Only while no radio job runs (`busy=` counts the skips). A send the FIFO slips on (the S3 late topping it up) goes again once (`retry=`, with the FIFO `flags=` and the longest `gap_us=`). Any LR2021 or SX126x hears it in GFSK packet mode with a fixed 16-byte payload.

| Byte | Content |
| --- | --- |
| 0 | kind: `M` mouse, `K` key, `D` dial, `H` hello (once a second when idle, every 5 s when busy) |
| 1 | node id: the BT MAC's last byte |
| 2..3 | counter, low 16 bits LE; +1 a frame; a key frame goes twice on the air with the same counter |
| 4 | M: buttons; K: key code 1..12 (up down left right enter esc vol+ vol- mute next prev play); D: dial 0..4 (PCVOL FREQ THRESH OLED LEVEL); H: mode |
| 5..9 | M: dx, dy int16 LE, wheel int8; D: value int32 LE (FREQ in Hz), place (step 10^place); H: the whole 32-bit counter LE |
| 10 | pad mode: 0 off, 1 mouse, 2 dial, 3 keys |
| 11 | flags: bit 0 paired |
| 12..15 | tag: SipHash-2-4 over bytes 0..11 and the counter's high 16 bits LE (14 bytes), low 32 bits LE |

The tag's key is the pairing key, or 16 zero bytes when not paired (then the tag only checks the frame, like a CRC). The counter is 32 bits and never goes back: the node keeps it in NVS, reserving 1024 at a time, so a restart skips ahead rather than repeating. A receiver takes nothing until a hello gives it the counter, rebuilds the high bits of the rest within +/-32768 of the last one, and refuses a counter it has seen (`dup`, the key's second copy) or an older one (`replay`). Paired, it also refuses frames from other nodes and open frames (`other`, `keyless`).

Then all 16 bytes XOR PN9 (x^9 + x^5 + 1, seed 0x1FF; the sequence starts FF E1 1D 9A). The NODE app's PAD tab (AIR on) receives them on the P4's own LR2021 and, with PC OUT on, writes the same `PD` lines to the P4's USB console for `nodepad.py COMy --dongle`.

Pairing: the node makes a random 128-bit key (`pad pair`, or PAIR on the OLED's PAD menu or the NODE app's PAD tab) and sends it only over the P4 link or USB, never the air. The NODE app keeps it with the last counter in its settings, so a restart of either side keeps the pairing.

### Wi-Fi frames (`pad to wifi`)

The same 16 bytes without PN9, after the 4 bytes "LSP2", one UDP datagram each, to 255.255.255.255:47011 unless `pad wifi to` says otherwise. Hellos and frames as on the air, keys once. `pad wifi join SSID PASS` once; the node rejoins at boot while the route is saved. `nodepad.py --udp --key <hex>` listens on the PC: on 127.0.0.1 unless `--bind` says otherwise, and any other address needs `--key`, since anyone on the network can send it datagrams.

## Radio notes

- Commands run at 16 MHz SPI. FIFO sessions run at 26.67 MHz once the TCXO runs.
- watch and survey keep **one** FIFO session open and retune inside it. The vendored library gained `lr2021_iq_session.hop` for this: standby on the crystal, SetRfFrequency, clear the FIFO, receive.
- METERS uses the same FIFO hop. Its 500 kS/s IQ16 stream passes roughly 125 kHz, with scan centers 100 kHz apart. Each 70 ms capture leaves time for a roughly 45 ms IDM frame. The receiver compares energy in successive 32,768-chip/s half-symbols and checks the CRC before counting a hit at that tuning center.
- A dwell costs about 8 ms at 500 kS/s and 14 ms at 125 kS/s. That compares with about 75 ms for a full configuration plus a session (chip reset and restore) per frequency. Survey sweeps about 50 MHz/s.
- Hops never recalibrate the front end and never change the RX path. A survey span or a watch list must stay on one side of the LF/HF split.
- census copies the FIFO into a 512 KB PSRAM ring and analyses on core 0. At 500 kS/s the 1 KB FIFO leaves about 0.5 ms of slack, so the FIFO sink only copies. The S3 has no double-precision FPU; per-sample math stays integer.
- census at `ksps=1000` uses the IQ8 route and its floor sits near -20 dBFS; use 500 or less for detection.
- Source 2 (the IQ16 route) passes about its LoRa bandwidth, k/4: the -10 dB width of a flat signal measured 130..160 kHz at 500 kS/s.
- census starts a burst on two hot blocks in a row (a lone noise block at 5 dB is ignored; bursts under 256 us at 500 kS/s are not counted). FSK symbol timing interpolates where the discriminator crosses the middle between the tones, so a fast narrow sender (4.9 kBd, tones 1.6 kHz apart, 2..3 decimated pairs per symbol) still times right; `baud=0` means the runs did not fit whole symbols (weak burst), not a wrong rate.
- census mixes each burst to its occupied band and decimates to about 4x its width before the discriminator, so narrow 2-FSK (tones 1.6 kHz apart, 5..10 dB over the floor) still splits into two tone clusters. A tail (a burst under 15 ms within 300 ms of a sender's burst over 30 ms, near its carrier, or a broadband click, or anything under 3 ms) gets that sender's `fp=` and leaves its fingerprint alone (some remotes send one about 182 ms after the start of every frame). A steady carrier reads `cw`. Analysis avoids libm per pair, so the ring keeps up. A burst ends after 5 ms of quiet so OOK frames stay whole. `node/tbeam1w2/test/run_census_test.py` replays synthetic 433.92 traffic through `main/census_dsp.c` on the PC.
