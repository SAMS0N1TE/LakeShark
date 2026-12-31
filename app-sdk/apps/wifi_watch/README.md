# WIFI WATCH

It guards your own Wi-Fi and warns about trouble on the air. It listens to management and data frames through
`lap_wifi_capture_*` (API 2.7) and raises an alert when something looks like
an attack. Receive only on Wi-Fi: it never transmits, joins, deauthenticates
or decrypts there. An alert can sound, vibrate, speak, raise the board's
banner and go out over the LoRa mesh (see [Alert delivery](#alert-delivery));
the mesh is off until the owner turns it on.

| Alert | When |
|---|---|
| DEAUTH, DISASSOC | 10 or more from one source to one target within 2 s (once per 10 s per pair); rate, reason and target are shown |
| FLOOD | 30 or more new BSSIDs within 3 s (once per 30 s) |
| TWIN | the same SSID from another BSSID with other protection ("open here, WPA2 there"), or one BSSID changing its protection |
| HIDDEN | a hidden network named by its own probe response or by a station's association request |
| HANDSHAKE | messages of a 4-way handshake seen between an AP and a station |
| PMKID | message 1 of a handshake carries a PMKID |
| NEW AP | an access point with your network's name that is not one of yours |
| NEW DEV | a device on your network that is not one of yours |
| GONE | an access point of yours not heard for 2 minutes, and when it is back |

Handshakes are a seen/not-seen mark. Nonces, MICs, key data and PMKIDs are
not copied out of the frame, kept, shown or written.

## MY NET

The first tab. It lists the names heard, strongest first; pick yours (tap it
twice, or `MINE`). When the board is on a network, that one is taken. For the
next ten minutes of listening everything on it counts as yours, `ALL OF IT IS
MINE` under MORE ends that early. After that anything new gets a `!` and an
alert, until you mark it with `MINE`.

- Each access point and device has its level, when it was last heard, and a
  lane: `-` `=` `#` for a little, more and a lot heard, `.` for listened and
  quiet, empty for not listened. `SPAN` switches between 15 minutes and 8 hours.
- `NAME` gives a device your own name. The names are the ones BUGHUNT and the
  other Bluetooth apps use (`/sdcard/lakeshark/ble-names.txt`).
- The picked device is drawn below with its strength over the last 15 minutes
  where the page has room, so you see whether it moves.
- KICKS AT IT counts deauthentication and disassociation frames that name your
  access points.

A device counts as being on the network only once the access point has sent
something to it. Anybody can throw a frame at an access point, that alone does
not make a row. What a device sends or receives is encrypted and is not looked
at. A phone that changes its private address shows up as a new device.

With a network picked the radio spends every second stop on its channels and
the rest on 1, 6 and 11 (`CHANNELS: MINE FIRST`). While the board itself is on
Wi-Fi it stays on that channel.

## Screens

Seven tabs: MY NET, ALERTS, COUNTERS, DEAUTH (source, target, frames, rate, reason),
NETWORKS (SSID, BSSID, channel, security, hidden/named/twin notes), PROBES
(each client, the names it asks for, `R` for a randomised address) and
HANDSHAKES (which of messages 1-4 went past, PMKID present).

- Header: a radar of the networks heard (nearer the middle the louder; a twin
  or a changed network flashes) with its beam turning while listening, the
  alert count, the channel's activity as a VFD bar, frames a second in
  braille and the newest alert. Each kind of alert has its own mark
  (`-x>` deauth, `-/>` disassoc, `)))` flood, `<=>` twin, `(?)` hidden,
  `o~o` handshake, `[k]` PMKID); a new one flashes for six seconds. At the
  right of the second row, what an alert will do: `<))` sound (`<x` the
  board is muted), `{v}` vibrate (`{x}` no motor), `"A"` voice, `(Y)` LoRa
  mesh (flashes `)Y(` as a notice goes; yellow while alerts are held back,
  red when nothing can go), `zz` quiet hours. Lit when on, faint when off;
  a tap there opens the alert options.
- Handheld: one tab at a time. Swipe left and right, or tap `<` `>` on the
  tab strip. Drag the list with a finger; `UP` `DOWN` page it, `PAUSE`
  pauses, `MORE` opens the options. Notes show over the title for a few
  seconds; a tap there clears one.
- Desk window (90 columns or more): all tab names across the top; click one.
- Keys: LEFT/RIGHT tabs, 1-7 a tab, on MY NET K mine, N name, S span, UP/DOWN/PGUP/PGDN scroll, ENTER or M
  MORE, O alert options, T test alert, SPACE pause, H channel plan, L log
  on/off.

MORE: pause, alert options, channel plan (hop 1/6/11, hop 1-13, stay),
allow link drop, log to card, test alert, clear, restart capture, close.

COUNTERS ends with DELIVERY: where notices go and why none can, the last
notice and what the mesh did with it (`lap_mesh_send_state`: waiting,
handed to the mesh, or refused and why), alerts held back and when the next
notice may go, the sound/vibrate choices, the motor, mute, voice, banner,
quiet hours and the last test.

## Alert delivery

MORE > ALERT OPTIONS (or `O`, or a tap on the header marks) opens the
board's OPTIONS list. The choices are kept in the app's own file
(`/sdcard/apps_data/wifi_watch/alerts.cfg`) and come back on the next start.

| List | Row | Choices (default first) |
|---|---|---|
| LORA MESH | SEND TO | **OFF**, CH0 PUBLIC, CH1-CH3 (named from MESH), DM NODE |
| | PICK NODE | the board's list of nodes heard (`lap_mesh_nodes`); picking one selects DM NODE |
| | SEVERITY | **ALERT ONLY**, WARN AND UP, INFO AND UP |
| | REPEAT AFTER | **10**, 1-120 minutes: one notice per kind of alert |
| | MAX PER HOUR | **6**, 1-30 notices an hour, all kinds together |
| SOUND AND VIBRATE | ALERT (KICK,FLOOD,TWIN) | **BOTH**, NONE, SOUND, VIBRATE |
| | WARN (HANDSHAKE,PMKID) | **NONE**, SOUND, VIBRATE, BOTH |
| | INFO | **NONE**, SOUND, VIBRATE, BOTH |
| | SPEAK | **OFF**, ON |
| | BANNER | **OFF**, QUIET (`lap_notify`), BOARD ALERT (`lap_alert`) |
| QUIET HOURS | QUIET HOURS | **OFF**, ON |
| | QUIET FROM / UNTIL | **22** / **7** (local hour; equal means all day) |
| | NIGHT LORA | **ON**, OFF (OFF holds notices until the hours end) |
| (top) | TEST ALERT | runs the ALERT row's outputs, the voice, the banner and the mesh once |

**LoRa mesh.** A notice like `WIFI WATCH DEAUTH x12 ch6 14:03` gives the
kind, count, channel and local time of the latest alert. Names and device
addresses stay on the board. The first alert of a kind goes at
once; more of that kind within REPEAT AFTER are counted and go as one
notice when the gap ends, and no more than MAX PER HOUR go in any hour, so a
deauthentication flood cannot flood the mesh. Nothing is sent while the mesh
is not running or TRANSMIT is off in MESH; the alerts wait and COUNTERS says
why ("no LoRa mesh: the board has no LoRa radio, or MESH is not running",
"TRANSMIT is off in MESH"). Channel 0 is the public channel and a channel
not keyed in MESH shows `(open)`: anyone in range can read those notices.

**Sound, vibrate, voice.** Per severity: NONE, SOUND (`lap_sound`: the
alert tone, a chirp for WARN, roger for INFO), VIBRATE (`lap_vibrate`: 600,
300 or 120 ms) or BOTH. At most one sound or buzz every 3 s and one spoken
alert every 5 s; a burst of alerts sounds once, for the most severe. The
board's mute silences the sound, WIFI WATCH does not speak while the board
is muted, and VIBRATE still buzzes; the options then show `SOUND:MUTE`. Without a vibration motor (`lap_haptic` false) the
options show `NO MOTOR` and COUNTERS says so. Quiet hours silence all of
these and the banner.

**Banner.** QUIET puts up the board's silent banner (at most one a second).
BOARD ALERT uses the detector-style alert, which rings and vibrates with the
board's own ring and vibrate settings (at most one every 5 s); when it goes
up, WIFI WATCH does not sound or buzz a second time. The app runs only while
it is open, so banners are mostly for when another overlay is up.

There is no "only while the screen is off" choice: the SDK has no call that
says whether the panel is dimmed.

## Firmware and permissions

WIFI WATCH 2.0.2 requests NETWORK to read the connected network name
with `lap_wifi_status` when MY NET has no saved choice. A manual choice
takes priority, even if you clear the name while the app starts.

RADIO_RX covers passive Wi-Fi capture. RADIO_TX covers mesh notices
after you choose SEND TO. Wi-Fi stays receive only.

## Channels and the board's own link

Hopping retunes the radio, which drops the board's Wi-Fi network (LINK,
remote screens, network apps). While the board is joined, WIFI WATCH watches
the link's channel only and says so; MORE > ALLOW LINK DROP asks before it
hops.

## T-Display: the C6 forwarder

The T-Display's Wi-Fi radio is an ESP32-C6 coprocessor. Its stock firmware
does not forward monitor frames, so capture starts with
`LAP_CAPTURE_NO_TRANSPORT` and the app shows NOT LISTENING with the fix:

```
c6 flash /sdcard/lakeshark/c6/ls_c6_net.bin
```

## Log

Each session writes `/sdcard/wifi_watch/alerts-YYYYMMDD-HHMMSS.csv` on its
first alert:

```
time,severity,kind,channel,source,target,detail
```

## Limits

- Tables are fixed: 64 networks, 64 probing clients, 32 deauthentication
  pairs, 24 handshakes; the least recently heard entry makes room. 128 alerts
  stay on screen; all of them go to the log.
- A full firmware ring drops frames; the count shows in the title bar and
  under COUNTERS.
- Protected management frames (802.11w) are counted; their reason codes are
  sealed and show as `sealed`.

## Simulator

```
LAPSIM_CAPTURE=capture.pcapng lsdk sim wifi_watch
```

`LAPSIM_CAPTURE_NO_TRANSPORT=1` shows the C6 message, `LAPSIM_CAPTURE_JOINED=1`
the link guard. `LAPSIM_SCRIPT=0:mesh` brings up a mesh with TRANSMIT armed
and three nodes; each notice handed over is logged as
`[app wifi_watch] mesh <where>: <text>`. The simulator has no vibration
motor, so it shows `{x}` and NO MOTOR. `app-sdk/tests/test_wifi_apps.py` builds its captures with
`app-sdk/tests/pcapng_gen.py`.
