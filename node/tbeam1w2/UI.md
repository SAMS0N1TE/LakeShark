# Node OLED UI (fw 0.17.1)

Flipper-style: a short main menu, a mode list inside each app, and one CONFIG page per app
whose rows change with LEFT / RIGHT. Code: `main/node_ui.c` (navigation, desktop, menus, config engine, key map),
`main/node_ui_apps.c` (every screen, info page, config page and flow), `main/node_ui_draw.c` (drawing),
`main/node_cfg.c` (settings in NVS). Host preview of every screen: `python node/tbeam1w2/ui_host/render.py <outdir>`.

## Menu map

| App | Modes | CONFIG rows |
|---|---|---|
| SUB-GHZ | READ (heard list, RIGHT: lake view), FREQ ANALYZER, WATCH, SCANNER, SAVED, BURSTS | FREQ, SPAN, THRESH, WATCH THR, WINDOW, GAIN, RATE, SCAN LOCK, SCAN 1..6, SAVE / DROP PRESET, CLEAR HEARD, EXPORT |
| PAGERS | SCAN, LISTEN (page text and capcode, function, rate and time; OK opens the wrapped message) | PLAN (US PLAN, SCAN LIST, US + LIST, VHF 152.6000), RATE, POLARITY, SCAN 1..4 |
| METERS | SCAN, LISTEN (active center and channel hits, kind, reading and age; OK opens usage, RIGHT opens status and tamper data) | BAND (HOP by default, or CENTER), CENTER MHZ |
| LORA MESH | NODES, PACKETS | PRESET (Meshtastic, MeshCore, Z-Wave), FREQ, SORT, EXPORT |
| 2.4 GHZ | BLE ADVERTS, ZIGBEE, ANALYZER | BLE CH, ZIGBEE CH, SPAN, SORT |
| WARDRIVE | OVERVIEW, WIFI APS, BLE DEVICES, WATCH, FOUND | SCANNER, SORT (strong, new, gone), BLE FILTER (all, trackers, named), FLOCK ALERT, POLICE ALERT, TRACKER ALERT, QUIET MODE |
| GPS | POSITION, WAYPOINTS, MARK HERE, MAP | TRACK LOG, UNITS, MARK HERE, CLEAR WPTS, EXPORT |
| REMOTE | MOUSE, PC VOLUME, MEDIA KEYS, TUNE DIAL | USB + P4, BLUETOOTH, RADIO, WIFI, SPEED, PAIR RADIO |
| BUG HUNT | SWEEP (band timeline), FINDINGS (verdicts; OK a row: the detail, OK there: HUNT it), HUNT (level, range meter, history, bursts) | SWEEP (ROOM, CAR), ROOM TIME (2, 4, 8 MIN), CAR TIME (10, 15, 30 MIN), REGION (US, AR, US+AR), 2.4 GHZ |
| DRONES | LIST (aircraft heard over Remote ID, nearest or loudest first; OK a row: its page, UP/DOWN the next), RADAR (north up around your fix, aircraft as squares, operators as crosses, the range from 100 m to 25 km). RF WATCH, links found by RF alone, is an SD app since 0.9.0 (DRONES.md) | LISTEN, SORT (NEAREST, LOUDEST, NEWEST), NEW DRONE (a toast on any screen, for RF WATCH too), UNITS (shared with GPS), CLEAR LIST |
| SD APPS | the apps on the card. OK on a `.nap` app opens its rows; OK on a native app (chip icon, SDK.md) opens it, and its screen is the app's own. LEFT goes back to the list, and the app stays open until another opens or `app close` | |
| LOG | the event log, UP older | |
| SETTINGS | STATUS, POWER, STORAGE, DEVICE, DESKTOP, MAIN MENU, BUTTONS, PINS, MAP HOME | DEVICE: BRIGHTNESS, LED, FAN, STICK, LIVE VIEW, SD LOG, BOOT TO, UF2 MODE, SOUND TYPE, VOLUME, QUIET MODE, JOB CLICKS, TEST TONE. PINS lists the header roles and their P5 positions. LEFT / RIGHT edits the draft and OK validates and sets the map. DEFAULTS restores the TK21 wiring. |

An app list shows a STOP row while that app's job runs (STOP CENSUS, STOP DRIVE, STOP APP) and a CONFIG row.
A running mode shows RUN. Opening a mode starts its job, or keeps it when the same job already runs.

Desktop: the lake, the status card (P4 link, job, drive, GPS, PA temperature, uptime) and a shortcut bar: MENU plus
up to four modes (SETTINGS > DESKTOP). LEFT / RIGHT pick, OK opens, UP / DOWN open the menu.

## Flows

- READ rows show a decoded protocol and value when one is available. OK opens the pulse picture of the first 48 edges.
  LEFT watches that frequency, OK saves the clip to the SD card, and RIGHT opens REPLAY.
  UP / DOWN walk the list. Rows without a keyed clip keep WATCH, SAVE (the older metadata entry),
  and LOG. READ keeps the normal RF HOLD behavior.
- SAVED lists each capture by file name, MHz and protocol. OK opens the file, then OK opens REPLAY.
  Existing saved metadata entries keep WATCH, READ and DELETE.
- PAGERS and METERS use RIGHT for CONFIG. PAGERS SCAN uses the selected plan. SCAN LIST uses the configured
  channels and US + LIST adds them to the US plan. LISTEN uses the first channel in the selected plan.
  METERS SCAN hops the 910-920 MHz band. METERS LISTEN follows BAND and CENTER MHZ.
  The OLED refreshes scan status between dwells. The pager ticker shows the selected page. UP / DOWN
  picks a page, OK opens it, and UP / DOWN scrolls longer messages in detail.
  Each meter has an odometer-style reading. The meter detail shows rate from successive reads and IDM intervals.
- BURSTS plots the eight seconds ending at the most recent SUB-GHZ burst. Stroke height shows the
  measured dB over the floor and width shows measured duration when it spans more than a pixel.
  RIGHT returns to READ. Burst history follows the selected census frequency.
- REPLAY shows the arm state, power and completed repeats. UP / DOWN select 1-8 repeats, OK sends
  when armed, and OK stops after the current repeat during a send. LEFT or BACK returns to the detail.
  Arm via USB or BLE with `sub arm`. The OLED can start a replay after you arm it.
- FREQ ANALYZER: LEFT / RIGHT move the cursor, UP / DOWN jump between peaks, OK opens READ on the cursor.
- WATCH / SCANNER: UP / DOWN pick a channel, OK opens READ on it. SCAN LOCK on: the first key-up jumps to READ.
- NODES row, OK: id, RSSI / SNR trend, hops, distance and bearing when it sent a position, its last packets.
  OK marks its position as a waypoint, RIGHT logs it (`nodes.csv`). RIGHT on NODES opens PACKETS; OK on a packet
  opens its sender.
- WIFI APS / BLE DEVICES row, OK: MAC, channel or kind, RSSI trend, best, count, first / last seen. RIGHT on the
  list cycles the sort.
- WARDRIVE > WATCH uses the same passive Wi-Fi and BLE scanners as the AP and device lists. OK starts or stops the
  scanner, RIGHT opens FOUND, and the watch keeps running when you leave the page. FOUND shows category and
  best RSSI. OK shows first and last seen, count, best RSSI, and the last place with GPS. The three category
  switches set which findings alert. The WATCH ring places a find at the bearing to the position where it was heard,
  with stronger RSSI nearer the center. Finds without a usable bearing appear in the NO BEARING count.
  OVERVIEW shows the latest AP count for each Wi-Fi channel and the session AP and BLE totals. RIGHT opens MAP.
- MAP shows roads, water and place names from SD beneath the position dot, track and observations.
  The map is north-up. LEFT / RIGHT zooms from z10 to z16 when following GPS. UP / DOWN or OK cycles
  observation layers. Without a fix, the arrows pan and OK switches between pan and zoom/layer controls.
  See [MAP.md](MAP.md) for the SD file and MAP HOME.
- WAYPOINTS row, OK: big distance, bearing compass. RIGHT twice deletes.
- CONFIG FREQ (and SCAN n, MESH FREQ): LEFT / RIGHT step through the presets (SCAN rows also reach OFF), OK opens
  the frequency dial (A / Y digit, X / B step, OK use, ALT cancel) and comes back to the page.
- Leaving a CONFIG page restarts the running job only when its command changed.
- BACK goes one level up from info, mode, app list or menu. A confirmation clears after
  about 0.8 seconds or on the next key press. That press only dismisses the confirmation.

## Keys

The stick (4 directions, press) and the board's BOOT key are fixed, so nothing depends on a key with no cap.
Everything else is mapped on SETTINGS > BUTTONS (any of NONE, UP, DOWN, LEFT, RIGHT, OK, BACK, CONFIG, STOP, HOME,
MENU, SCRN OFF; RESET KEYS puts the defaults back). A change there is a draft, boxed on its row: the keys keep their
old jobs until OK sets it, and leaving the page first drops it ("KEYS NOT SET"), so a key never changes job while you
are still pressing it. `python node/tbeam1w2/test/run_keymap_test.py` checks this on the host.

| Key | Default | Notes |
|---|---|---|
| stick | UP / DOWN / LEFT / RIGHT | fixed |
| stick press | OK (on release) | fixed |
| stick held 600 ms | CONFIG | mappable |
| X / B / A / Y (d-pad cross) | UP / DOWN / LEFT / RIGHT | mappable, repeat when held |
| ALT | BACK | mappable |
| ALT held | STOP (the job, or the drive) | mappable; also leaves MOUSE / DIAL / KEYS |
| MENU (U11) | CONFIG | mappable, optional |
| MENU held | SCRN OFF (any key wakes it) | mappable |
| board USER | next row; held: OK | fixed |
| board BOOT | BACK; leaves a REMOTE mode | fixed |

In REMOTE modes the keys go to the pad (PROTOCOL.md, PAD); ALT held, MENU held, stick held or BOOT leave.
Remapping applies at once, including to the key being changed: if one gets lost, the stick and BOOT still work.

Testing: `keys tap up|down|left|right|ok|ok_long|menu|menu_long|alt|alt_long|stick_left|stick_right|stick_up|stick_down`
presses one physical key (mapping applies), `shot` reads the panel back.

## Buzzer and speaker

- Set **SETTINGS > PINS > BUZZER** to a free 3.3 V GPIO, then press OK. The default is OFF.
  An existing `/node/pins.txt` mapping wins at boot. After moving any I2C role, reboot before
  using its old pin for a buzzer.
- **SETTINGS > DEVICE > SOUND TYPE** sets PASSIVE for a piezo or an amplified speaker input
  and ACTIVE for a self-oscillating buzzer. ACTIVE drives steady high for each note and low
  for rests. Use a suitable external driver for a low-impedance speaker or higher-current buzzer.
- **VOLUME** sets passive duty to OFF, 10%, 25% or 50%. In ACTIVE it selects ON or OFF.
  **QUIET MODE** is shared with WARDRIVE and keeps LED alerts, toasts and event output.
  **TEST TONE** plays two short notes on the configured pin. The three WATCH classes, a received pager,
  a newly heard meter, a mesh text message and a low battery have distinct sound patterns. **JOB CLICKS**
  adds the optional start and stop cues.
- T-Beam 1W2 free output choices with the default TK21 map are IO48 (P5-7), IO39 (P5-9),
  IO42 (P5-10), IO44 (P5-13 and CN1 UART RXD0) and IO43 (P5-14 and CN1 UART TXD0).
  IO2 (P5-15) and IO47 (P5-6) also qualify when the button ladder and stick press roles are unused
  and disconnected. IO43 carries boot messages. For a buzzer on CN1 use IO44 and GND, with the UART roles off.
  The pin validator excludes strapping pins, board peripherals, and pins assigned to other roles.
- The USB-only test command `soundprobe IO44 IO42` counts passive PWM on IO42 through an external
  jumper and checks the active GPIO levels on that input. Add `mirror` for an unwired board to route
  the same LEDC output to the IO42 pad via the matrix and check active levels directly on IO44.
  The test command uses a temporary output and keeps the saved pin map.

## What is kept

NVS namespace `nodeui`: blob `cfg` (last app and mode per app, menu order and hidden apps, shortcuts, key map,
brightness, every CONFIG value, 16 presets, 6 scan channels; v5 since fw 0.7.0; a v3 blob from 0.5.0 or a v4 from 0.6.0 is read into it
with every setting kept, BUG HUNT placed after WARDRIVE and DRONES after BUG HUNT, `test/run_cfg_migrate_test.py`).
The 0.14.0 v6 layout inserts PAGERS and METERS after SUB-GHZ. An installed v5 blob is expanded
in RAM and written in v6 format at the next settings save. The other blobs are `sig` (24 saved signals)
and `wpt` (16 waypoints). WATCH choices and shared quiet mode are stored in `wd_watch`.
Buzzer type, volume and job clicks use a separate `sound` byte after the first change.
MAP uses two additional blobs, `map_fix` and `map_home`, for the last local GPS position and optional HOME.
Writes stall the flash cache and drop radio FIFO data, so they wait until no radio job runs; before the UI starts a
job it queues `stop`, `uisave`, then the job. LED, fan and stick sensitivity stay in the old `node` namespace.
BOOT TO LAST APP lands on the last app's list after a reboot; no job starts by itself.

Keyed signal clips live on the SD card under `/node/subghz/` as Flipper `.sub` files.

SD session files (CSV with a header): `saved.csv`, `heard.csv`, `nodes.csv`, `waypoints.csv`,
`track.csv` (GPS > TRACK LOG every 5 s, 30 s or 1 min).
PAGERS appends P4-format text records to `/pagers/messages.jsonl` on the card.
PAGERS, METERS and WARDRIVE WATCH also append daily metadata CSVs once their radios are idle (PROTOCOL.md).

## RF HOLD

Below 1 GHz the OLED draws one frame and then keeps the I2C bus quiet (PROTOCOL.md, `screen`). A key press draws one
fresh frame; a toast (SAVED, LOGGED) gets one more frame when it goes. READ, ANALYZER and WATCH refresh on any key.
SETTINGS > DEVICE > LIVE VIEW redraws all the time (with the 434.000 MHz spur).
