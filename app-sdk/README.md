# LakeShark apps

<!-- generated-api:start -->
Current default target: **API 2.25**. Exported SDK calls: **554**.
See the [generated API registry](docs/api.json) and [simulator coverage](docs/SIMULATOR.md).
<!-- generated-api:end -->

New here? An app is a folder with a C file in it, and becomes one `.lap` file on the board's SD card.
Get this whole repository (the simulator is made from the firmware's own source), let `lsdk setup`
say what your computer still lacks, and go to [your first app in 5 minutes](#your-first-app-in-5-minutes).
Two examples to read from end to end, each under 100 lines: [catch](templates/catch/main.c), a radio
that names what is new on the air, and [sky](templates/sky/main.c), the stars and planes over you.
Before you write something yourself, look at [what the libraries do](docs/LIBRARIES.md): Morse, pagers,
Bluetooth lists, charts, bearings, JSON, a web server, each with its memory and the API it needs.

[A short program for every call of API 2.15 to 2.22](docs/CALLS.md), each one built and run by a test.

[App, module or firmware](docs/MODULES.md): where code belongs, and checking a module without a firmware build.

[C calls in an app](docs/C_CALLS.md): what the board has, what the app brings along, and what to write instead of the rest.

API 2.22 aircraft: [which receivers hear one, and how far to trust its position](docs/AIRCRAFT.md) (`lap_aircraft_heard`).
API 2.21 how far another board is: [two LR2021 boards time a signal there and back](docs/DISTANCE.md) (`lap_range_*`).
API 2.19 menus and pictures: [the app's menus in the desktop window's own bar](docs/MENUS.md) (`lap_menu_bar`; `apps/dissect`), and [JPEG in and out by the chip's codec](docs/JPEG.md) (`lap_jpeg_*`).

API 2.18 what the board hears around it: [weather sensors, balloons, collars, pager channels, LoRa nodes and aircraft as one list](docs/HEARD.md) (`lap_hear_*`, `lap_heard`).

API 2.17 the board's map, a server and chip registers: [the offline map in an app](docs/MAPS.md), [a web page for phones on the network](docs/SERVER.md), [the keyboard's radio chips](docs/CHIPS.md). The board's own marks, bars and sliding sheets are [app libraries](lib/README.md#the-boards-own-look) that run on older firmware too.

API 2.16 LTE cells: [the board's cell search and list of towers](docs/CELLS.md). Example: `apps/towers`.

API 2.15 the keyboard's three radios: [live sweeps, levels and pulses, 2.4 GHz activity and packets, NFC fields and cards](docs/RADIO_IO.md#api-215-the-keyboards-three-radios). Example: `apps/mix_scope`.

API 2.12 bursts and raw-bit transmit: [burst queues, file capture, and dual radios](docs/RADIO_IO.md#api-212).

API 2.11 LR2021 frequency: [the crystal correction and TX grid in `lap_radio_info2`, TX that lands on the frequency asked, and the receive route in `lap_rx_route`](docs/RADIO_IO.md#api-211-lr2021-frequency-and-receive-route).

API 2.4 radio I/O: [packet/edge RX, scanning and channel banks, capture/local replay, TX and NFC](docs/RADIO_IO.md).

API 2.8 network diagnostics: [ping, traceroute, DNS, ARP and interface info](docs/NETDIAG.md). Examples: `apps/lan_scan`, `apps/net_diag`, `apps/throughput`.

API 2.7 raw capture: [Wi-Fi 802.11 frames and Bluetooth advertising reports, receive only](docs/CAPTURE.md). Examples: `apps/tap`, `apps/wifi_survey`, `apps/wifi_watch`.

API 2.6: [resident services, resource ownership and worker DSP](docs/SERVICES26.md).

Write a program for the board in C, copy one file to the SD card, and it shows
up on HOME under USER. One app is one `.lap` file.

Firmware can leave optional libraries out to fit its app partition.
`CONFIG_LS_LAP_3D` controls the native `l3_*` exports; when it is off, an app
importing them is rejected at load with a missing-symbol error. Other apps
still load. `CONFIG_LS_MUSIC_COMPRESSED` controls MP3/FLAC/Ogg decoding; WAV
playback, recording and SDK PCM audio remain available without it. Both default
off on Nano and are off in the T-Display OTA profile. The host simulator keeps
both enabled. Enabling them on T-Display requires reclaiming space elsewhere;
the partition tables have not changed. After adding Kconfig options to an
existing build, run `idf.py -B <build-directory> reconfigure` in its IDF
environment before rebuilding.

[Pure SDK libraries](lib/README.md) provide a fixed-step loop, bounded JSON and
CSV helpers. [Simulator contracts and verification](docs/PHASE1.md) explain
permissions, pointer ownership, worker lifecycle and the executable examples.

## Start

For ESP-IDF game firmware, see the [native P4 game SDK](native/README.md) for RGB565 3D and TK21 controls.

You need Python 3.9+ and Espressif's RISC-V toolchain. An ESP-IDF install has it, and on Windows
`lsdk setup --get` or LakeShark Studio's Get the compiler brings it alone (about 700 MB). The simulator
also needs cmake, ninja and gcc. `lsdk setup` lists all of it, with the command that gets what is missing.
The first build makes the SDK library for the board and takes a minute or two, later ones a few seconds.

```
python app-sdk/lap.py build app-sdk/apps/dice -o dice.lap
python app-sdk/lap.py info dice.lap
```

Every `.c` file in the folder is compiled into the app. The examples:

| App | Shows |
|---|---|
| `apps/dice` | 3D in dots the way COMPASS draws, the motion sensor (tilt and shake), physics, tones and haptics |
| `apps/sound_board` | API 2.4: SOUND BOARD, pads filled from the microphone, a station or a recording: the last sixteen seconds as a picture (`lap_wave.h`), several sounds at once that start when touched (`lap_voices.h`) |
| `apps/tcp_probe` | API 1.3 asynchronous outbound TCP using the joined LINK network |
| `apps/spectre` | API 2.1: a spectrum analyser on any radio (RTL-SDR, HackRF, LR2021) on the board's own controls: braille peak-hold trace, the shared waterfall, marker and delta marker, a PEAKS page that tracks the strongest signals, trace and peak CSV to the card, layered OPTIONS |
| `apps/sentry` | API 2.1: a background service: watches a channel for a carrier after you leave it, posts a notice, puts each up and down on the board's timeline, learns with `lap_week` which hours of the week it is used, marks what comes at a new one, and writes each carrier to a CSV on the card |
| `apps/detector` | API 2.2: DETECTOR, what the board's watchers see (`lap_seen_*`), aircraft and the mesh against rules, and why each did not match, with banner, sound, speech, vibration, mesh and SD log sinks, in the background |
| `apps/timer` | API 2.6: TIMER, a countdown that goes on in the background. Rules can start it and act when it is up (`lap_rules.h`) |
| `apps/towers` | API 2.16: TOWERS, the LTE cells around the board as a skyline by frequency and level, a lane for each operator, and a page that follows one tower: its level as you turn, and the direction it is strongest in |
| `apps/morse` | API 2.0: up to eight Morse stations read at once from I/Q with `lap_cw.h`, each with its tape and the hand that sends, a sidetone, a HISTORY page and a CSV on the card |
| `apps/mix_scope` | API 2.15: MIX SCOPE answers what a thing sends on. The T-Display keyboard's three radios (`lap_mixrf_*`) learn the room, then show only what is new: frequency, level over the room, and whether two presses of a remote carry the same code; tap a radio for its full screen, pulses and packets |

## Your first app in 5 minutes

`lsdk` makes an app, builds it, runs it on the PC and puts it on the board.
Put `app-sdk` on your PATH once and it works from any terminal (`lsdk.cmd` on
Windows, `lsdk` elsewhere; `python app-sdk/lsdk.py` does the same):

```
$env:PATH += ";$PWD\app-sdk"          # PowerShell, in the LakeShark folder
export PATH="$PATH:$PWD/app-sdk"      # sh
```

1. **Make it.** `lsdk new demo` writes `demo/` with a working `main.c`, an
   `app.json`, an MIT `LICENSE` and VS Code tasks. `--template` picks the start:

   | Template | What you get |
   |---|---|
   | `blank` (default) | a face in character art, one live value and its last minute, the board's keys and OPTIONS |
   | `catch` | a radio app in under 100 lines: it learns what is always on the air, names what is new, and keeps the whole sitting as one picture |
   | `sky` | a picture out of real data in under 100 lines: the stars, sun, moon and planes over you, turning as you turn |
   | `arcade2d` | scrolling sprites, tile collision, music and score slots |
   | `radio` | big rolling frequency, spectrum and the shared waterfall on any radio; RADIO, TUNE, OPTIONS |
   | `dots` | a picture in dots: a lit ball that rolls as the board tilts and flies when you swipe |
   | `cells` | every LTE tower around you, strongest first, and one to follow with the antenna (API 2.16) |
   | `3d` | the 3D engine: a lit, shadowed scene you walk round with a finger |
   | `flight3d` | a loaded mesh to fly with held keys or the mouse |
   | `biome` | an immersive RF screensaver with editable particles and live BLE and mesh inputs |
   | `service` | a background service that watches the decoded timeline and posts a notice |
   | `web` | a page the board serves to phones on its network, a code to scan, and a level and a word both sides share |
   | `map` | the board's offline map: drag, zoom, tap to put marks, distance and bearing to each, kept for next time |

2. **Build it.** `cd demo` then `lsdk build`: `build/demo.lap`. Mistakes come
   out one a line as `main.c:69:15: error: expected ';' ...`, and a call that
   is not in the app API points at the line that makes it.
3. **See it run.** `lsdk sim` compiles the app into the simulator (the first
   time builds the simulator too, ten minutes to most of an hour, after that
   it takes seconds) and runs it live in this terminal
   through `lsterm --sim`: keys and the mouse work, Ctrl-] quits.
   `lsdk sim --frames 60` writes pictures to `build/frames` instead, and
   `--script "20:tilt=0.4,0;40:swipe=L"` plays the sensors.
4. **Check it.** `lsdk check` builds it for the board and says how big it is, how
   deep its stack goes, which boards take it, whether it holds on all three
   screens and what the store still wants.
5. **Put it on the board.** `lsdk install --open` builds, uploads and opens it
   in a desk window. With LakeShark Desktop's window open, the upload goes
   through its bridge, which already holds the port; otherwise straight over
   USB (`--port COMx` when more than one board is plugged in).
6. **Change it and go again.** `lsdk logs` shows the board's console lines
   for your app (`lap_log`); `lsdk info`, `lsdk list` and `lsdk rm demo` do
   the rest.

**LakeShark Studio** is all of that in a browser: `lsdk studio` opens
http://127.0.0.1:8790/. What it does that an editor alone cannot:

- **Sim > RF Biome scene editor** opens a dockable preview. Choose a scene,
  vary the simulated radio input and edit the particle rules. Apply updates
  the preview. New scene app creates a project with that scene embedded in
  biome_scene.h. Save to app writes changes and Read from app restores them.
  Use F7 to build and F8 to install. Tap the board to exit. H toggles the meter.
  The app says LAP_SCREENSAVER(), so on the board SETTINGS > DISPLAY >
  Screensaver offers it: pick it there, set Saver after, and Preview opens it.
  Use Export and Import to share a 32-byte .bm file. The preview uses the
  template renderer bundled with Studio. After changing the template, rebuild
  that asset with python app-sdk/tools/build_biome.py and Zig 0.14.1.
- **Save, and the running app has the new code.** The simulator takes the new
  build between two frames and the app keeps what it had: the score, the page,
  the place in the list. A variable that is new starts at its own value; when a
  struct changed too much to carry over, Studio says why and starts the app
  again. *as you type* does it half a second after a clean edit.
- **Screens.** The app on the tall, sideways and square screens at once
  (Alt+D). Click a word, box, meter or key: Studio shows the call that drew it.
  Drag it, stretch it, give it other words, a color or an edge to stay on,
  and the arguments in your C change, with their `w - 4` or `3 + i * 4` kept.
  Add and delete pieces, paint character art and the tile icon cell by cell.
  Words that run past an edge on one of the screens are listed. There is no
  second file: the C is the drawing, and your edits to it show at once.
- **Which line?** Click a cell of the running screen and its line opens. A crash
  or a hang stops on its own line with the callers under it. Variables shows
  every global and static live; drag a number to change it.
- **Tests from use.** Record, use the app, keep it. See below.
- **Check (F9)** before you publish. See below.
- **A recording on the receiver.** Open I/Q from an RTL-SDR, a HackRF, SDR++, SDR#,
  gqrx, rtl_433 or a SigMF set in Radio, and every radio app in the simulator hears
  it: the spectrum, the samples, the channels and the board's own decoders. Over the
  recording's waterfall you see where it plays and the piece the app listens to; a
  click goes there. See below.
- **The world around the board.** Tilt, compass, swipes, keys, pages, APRS, ships,
  mesh, Wi-Fi, Bluetooth, a card on the reader, the LTE dongle in or out, or any
  step by name; or no radio at all, as on a Nano without an SDR.
- **One key to the real board.** Install (F8) builds and uploads, over USB or
  through LakeShark Desktop's bridge; Open on board shows it in a desk window.
- **The board's own log**, next to the sim's.
- **An AI with the same tools.** The AI panel and any MCP client (Claude
  Code, Claude Desktop, Codex, VS Code: Connect an AI has the text to paste)
  build, run the app in the simulator and read its screen, and install it
  when you say yes. A model is optional and pluggable: any OpenAI-compatible
  endpoint, its key from an environment variable or the per-user settings
  file, never a repository.

Around that, an IDE: apps open side by side in tabs with a recent list
(pins, last screens), a file manager (drag and drop, files dropped from
Explorer, rename with F2, delete to a trash with undo, images previewed),
an editor with completion and hover docs for the API, signature help,
several cursors (Ctrl+D), find and replace, a split view, an outline, git
marks and format on save, a command palette (Ctrl+Shift+P), keys you can
change, project search, an lsdk terminal, and panels you can drag, dock,
float and save as named layouts (Code, Board and Debug come with it). It
comes in Ink and Paper, and in the desk's schemes: Bay 95, Classic 95, High
Contrast, Teal, Amber and Night. On the desk it is under Start > Programs > Development >
LakeShark Studio; the bridge serves it at `/studio/`. It listens on this
computer only.

**VS Code:** open the app's folder. Ctrl+Shift+B builds and puts the errors
in Problems; the `lsdk: sim`, `install` and `logs` tasks are in Run Task;
typing an API name offers a snippet with its arguments. The SDK's own
`.vscode` does the same for the examples in `apps/`.

The simulator needs this repository's `bench/` and a host C compiler, CMake
and Ninja. lsdk finds them in the usual places on Windows (CLion's MinGW,
Espressif's Ninja); set `LSDK_HOST_PATH` to point it elsewhere. `install`,
`logs` and `rm` need pyserial.

## An app

```c
#include "lakeshark_app.h"

static void draw(void)
{
    lap_clear(LAP_ATTR(LAP_WHITE, LAP_BLACK));
    lap_put_str(1, 1, "hello", LAP_ATTR(LAP_GREEN | LAP_BRIGHT, LAP_BLACK));
}

LAP_APP(.id = "hello", .name = "HELLO", .sub = "my first app", .version = "1.0",
        .author = "you", .color = LAP_GREEN,
        .icon_art = { "  _____   ", " | o o |  ", " |  >  |  ", " | \\_/ |  ", "  '---'   ", "  HELLO   " },
        .draw = draw);
```

### The tile icon

Give the app a colour icon: HOME draws the built-in apps that way, and a tile
in one colour of character art looks unfinished beside them.

```c
LAP_ICON_PX("....................", "......ffffffff......", /* ... 18 rows of 20 ... */);
```

- 18 rows of 20 dots: the tile's 10 x 6 cells, 2 x 3 dots to a cell.
- A dot is `'0'`-`'9'` or `'a'`-`'f'`, theme colour 0-15 (`LAP_*`, `| LAP_BRIGHT`
  is +8), or `'.'` for clear (black, or the tile's colour when it is picked).
- A cell shows its two commonest colours, so keep each 2 x 3 block to two.
- Draw what the app does, in a few colours that mean something; don't rely on
  the tile's own colour, which fills the ground when the tile is picked.
- Keep `icon_art` (10 x 6 ASCII) too: boards before API 1.1 show that.
  `lap.py info` and the store catalog (`icon_px`) carry both; the STORE
  card shows the colour one.
- Every app in `apps/` has one to copy from; `lsdk sim` shows it on the USER tab.

`include/lakeshark_app.h` is the whole interface, with a comment on every call.
Callbacks run on the screen task about 25 times a second; return quickly and
keep local variables small (under 1 KB).

API 1.0 (firmware 2.18): drawing in cells (text, boxes, quadrant and sextant
blocks, braille, big digits, RGB565 pictures), keys and taps, time and random
numbers, read-only radio values, notification sounds, files in the app's own
folder, and `malloc`.

API 1.1 (firmware 2.19) gives an app the board, much as a Flipper app gets its
device:

| Area | Calls |
|---|---|
| Touch | `lap_touch` (the finger while it is down, in pixels), `lap_swipe`, every key including F1-F11 and RECORD |
| Screen | `lap_dots` (COMPASS's 2 x 3 dot packing), `lap_palette`, `lap_put_glass`, `lap_cell_px`, `lap_fullscreen`, `lap_hold_rotation`, `lap_keep_awake`, `lap_brightness`, `LAP_ICON_PX` for a tile icon in colour dots, and `LAP_GROUP` for the HOME tab the tile sits on |
| Motion | `lap_motion`: the 9-axis sensor in screen axes, pitch and roll, tilt-compensated heading |
| Sound and feel | `lap_tone` (sine, square, triangle, saw, noise, queued without gaps), `lap_haptic`, `lap_vibrate` |
| Where and when | `lap_gps`, `lap_time`, `lap_battery` |
| MeshCore | `lap_mesh_self`, `lap_mesh_nodes`, `lap_mesh_messages`, `lap_mesh_send`, `lap_mesh_dm`, `lap_mesh_advert` (sends need TRANSMIT armed in MESH) |
| Wi-Fi, Bluetooth | `lap_wifi_scan`, `lap_wifi_aps`, `lap_ble_scan`, `lap_ble_devices` |
| SD card | `lap_sd_read`, `lap_sd_write`, `lap_sd_list`, `lap_sd_size`, `lap_sd_mkdir`, `lap_sd_remove`: the whole card except `/sdcard/apps`, as jobs that never stall a frame |

Nothing in 1.1 blocks the screen: the mesh and the card are worked by the app
worker and handed over as copies. The default build target is generated at the top of this document.

## Outbound networking (API 1.3, experimental 2.18.1-rc1)

Declare `.flags = LAP_CAP_NETWORK` in `LAP_APP`. LakeShark asks **on every
launch**, for signed and unsigned apps, before any app code runs. BACK leaves
the app closed. Apps without this capability receive `LAP_NET_EACCES` from
`lap_tcp_connect`, even when they import the networking functions directly.
Permission expires when the app closes. This is a gate on the SDK API;
native machine-code apps run with firmware privilege and are **not sandboxed**.
Only install native apps you trust.

Join Wi-Fi in LINK first. `lap_net_status` returns a worker-refreshed snapshot
of the LINK station's IPv4 address and this launch's permission; it never
returns SSIDs, passwords, or other credentials. These calls do not join a
network or alter LINK settings. The first snapshot may be empty until the worker
runs; requesting status wakes it. AP-only operation reports disconnected.
Losing the station address closes live sockets with `LAP_NET_ENETDOWN`.

| Call | Result |
|---|---|
| `lap_tcp_connect(host, port, timeout_ms)` | Immediate handle >=0, or negative error. Starts DNS/connect in the background; timeout 1-30000 ms covers both. |
| `lap_tcp_state(handle)` | `LAP_TCP_PENDING`, `LAP_TCP_CONNECTED`, or a negative terminal error. |
| `lap_tcp_send(handle, buf, len)` | Bytes copied into the TX queue, possibly fewer than requested; retry remaining bytes later. `LAP_NET_EAGAIN` means pending/full. |
| `lap_tcp_recv(handle, buf, len)` | Bytes copied from the RX queue; `LAP_NET_EAGAIN` means pending/empty; zero means peer EOF after buffered data drains. |
| `lap_tcp_close(handle)` | Immediately invalidates this handle and schedules socket cleanup. |

All calls return without waiting for network I/O. Poll from draw/key callbacks
and return each frame. DNS runs asynchronously on the lwIP task; connect,
send, receive, and close run on the app IO worker. There are two outbound IPv4
TCP sockets and a 4096-byte queue in each direction per socket. Each send/recv
accepts at most 4096 bytes. Host names are at most 253 ASCII characters; numeric
IPv4 also works. There is no listening, UDP, IPv6, TLS or SSH implementation.

Use **app globals or app malloc buffers** for host names, status and data;
stack addresses are rejected by ownership checks. A send result acknowledges
queue acceptance, not delivery. Drain receive data even if state reports EOF
or an error. Close every handle you no longer need; terminal states retain
the slot until close. App exit closes all sockets and drops queued sends.
A canceled/timed-out DNS request may retain a slot until its late callback
returns; repeated immediate reconnects can temporarily return `LAP_NET_EBUSY`.

Build the working example:

```
python app-sdk/lap.py build app-sdk/apps/tcp_probe -o tcp_probe.lap
python app-sdk/lap.py info tcp_probe.lap
```

Copy it to `/apps` on the SD card, join Wi-Fi in LINK, open TCP PROBE and allow
network access. It sends an HTTP request to `example.com:80` and shows each
step and PASS or FAIL. To test a local service, edit `host`, `port` and
`request` in `apps/tcp_probe/main.c`, then rebuild. For a local HTTP test server, run
`python -m http.server 8080 --bind 0.0.0.0` on a reachable PC, use that PC's LAN
IPv4 and port 8080, and retain an HTTP GET request. This is an HTTP test server,
not an encrypted channel.

An app-supplied SSH library can adapt its nonblocking transport to these calls;
it must handle EAGAIN and partial writes and implement its own cryptography,
host-key verification and authentication. Whether it fits the 512 KiB ELF /
4 MiB app allocation limit depends on the library and enabled algorithms.
The firmware's existing inbound screen SSH service is separate from this API.
Networking was introduced in API 1.3; older firmware rejects apps importing it clearly.
Existing API 1.0-1.2 apps keep their descriptor layout and remain compatible.

## Radios (API 2.0)

API 2.0 makes an app a radio app: it can list the board's radios, open a
receive session, tune, set gain and rate, read I/Q and spectrum lines, hear
the receiver's audio and play its own, take what the board's decoders hear,
call the board's tuning actions and post notices. `include/lakeshark_app.h`
documents every call; this is the map.

| Area | Calls | Needs |
|---|---|---|
| Radios | `lap_radio_list`: name, kind, tuning and rate ranges, gain range, features, present, busy, and why not | `LAP_CAP_RADIO_RX` |
| Receive | `lap_rx_open`, `lap_rx_state`, `lap_rx_status`, `lap_rx_tune`, `lap_rx_gain`, `lap_rx_rate`, `lap_rx_close` | `LAP_CAP_RADIO_RX` |
| I/Q | `lap_rx_read`: int16 I/Q pairs with the block's first sample number, centre, rate and GAP / RETUNED flags | `LAP_CAP_RADIO_RX` |
| Spectrum | `lap_rx_spectrum`: averaged dBFS lines, about 10 a second, squeezed to the bins you ask for | `LAP_CAP_RADIO_RX` |
| Audio | `lap_audio_listen`, `lap_audio_read`: the receiver's demodulated audio, 16 kHz | `LAP_CAP_RADIO_RX` |
| | `lap_audio_write`, `lap_audio_status`: play PCM at the board's volume | none |
| Decoded | `lap_event_subscribe`, `lap_event_next`, `lap_event_dropped`: pages, APRS, AIS, ADS-B, mesh messages | `LAP_CAP_RADIO_RX` |
| Actions | `lap_action("fm.freq", "162.4", out, cap)`, `lap_action_count`, `lap_action_info` | read-only: none; tuning: `RADIO_RX`; mesh sends: `RADIO_TX` |
| Notices | `lap_notify` (a banner), `lap_alert` (detector-style: steady, with the board's ring and vibrate) | none |

Which radios: the RTL-SDR and the HackRF (I/Q at their own rates, gain,
rate), the LR2021 in the LoRa socket (125 kHz I/Q; `LAP_RX_WIDE` uses its
576 kHz front end with the channel moved off the LO), and the SX1262, which is
listed but has no I/Q (`why` says so). On the PC simulator there is one radio,
SIM: a noise floor, a steady carrier and a Morse-keyed one.

How it stays safe:

- **Asked once per install.** Declare `.flags = LAP_CAP_RADIO_RX` (and
  `LAP_CAP_RADIO_TX` for mesh sends). The board asks before the app is first
  opened and remembers the answer for that id, version and file size; an
  update asks again. BACK denies and the app stays closed. `LAP_CAP_NETWORK`
  is still asked on every launch.
- **The firmware owns the radio.** The lap_io worker opens, tunes and closes
  radios; capture tasks push into a bounded queue in PSRAM (32 blocks of 2048
  pairs). App code never runs in a capture task, and no `lap_*` call waits.
  When the app falls behind, the newest samples are dropped and counted
  (`lap_rx_status`), and the next block says `LAP_IQ_GAP`; `first_sample`
  says how much.
- **The board's ownership rules hold.** Opening an app already parks the
  receiver HOME was keeping. A dongle another job still holds answers
  `LAP_RX_EBUSY`; the LR2021 is taken from MeshCore the way FALLS takes it and
  given back. One session per app.
- **Everything is given back.** Closing the app, `lap_exit` or a crash closes
  the session, stops the capture, hands the radio back, drops queued audio and
  ends subscriptions. Transmitting stays with the board: there is no raw
  transmit call; `mesh.send` through `lap_action` still needs TRANSMIT armed.

### Write your first radio app

A spectrum line on any radio, in about thirty lines:

```c
#include "lakeshark_app.h"

static lap_radio_info_t radios[LAP_RADIOS_MAX];
static lap_rx_config_t cfg;
static float db[128];
static int h;

static void draw(void)
{
    lap_clear(LAP_ATTR(LAP_WHITE, LAP_BLACK));
    if (h <= 0) {                                  /* find a radio with a spectrum and open it */
        int n = lap_radio_list(radios, LAP_RADIOS_MAX);
        for (int i = 0; i < n && h <= 0; i++)
            if (radios[i].present && !radios[i].busy && (radios[i].features & LAP_RXF_SPECTRUM)) {
                cfg = (lap_rx_config_t){ 433920000, 0, LAP_GAIN_AUTO, LAP_RX_SPECTRUM_ONLY };
                h = lap_rx_open(i, &cfg);
            }
        lap_put_str(1, 1, "looking for a radio", LAP_ATTR(LAP_CYAN, LAP_BLACK));
        return;
    }
    if (lap_rx_spectrum(h, db, 128, NULL) != 128) return;   /* opening, or no line yet */
    for (int x = 0; x < lap_cols() && x < 128; x++) {
        int y = (int)(-db[x] / 5);                 /* 5 dB a row, 0 dBFS at the top */
        lap_put_cell(x, y < lap_rows() ? y : lap_rows() - 1, '*', LAP_ATTR(LAP_GREEN | LAP_BRIGHT, LAP_BLACK));
    }
}

LAP_APP(.id = "firstrx", .name = "FIRST RX", .sub = "my first radio app", .version = "1.0",
        .author = "you", .color = LAP_GREEN, .flags = LAP_CAP_RADIO_RX, .draw = draw);
```

Then, step by step:

1. **Build it and look at it on the PC.** `lsdk new firstrx`, put the lines above in place of its
   `main.c`, then `lsdk build` and `lsdk sim --frames 60` in that folder. The simulator has a radio of
   its own, and `--landscape` turns the board on its side.
2. **Read I/Q yourself** when the board's spectrum is not enough: open without
   `LAP_RX_SPECTRUM_ONLY`, then each frame
   `while ((n = lap_rx_read(h, iq, 2048, &meta)) > 0)` and process `n` pairs.
   Pick the lowest rate that holds your signal: an app runs on the screen task,
   about 25 frames a second. Reset your filters when `meta.flags` has
   `LAP_IQ_GAP` or `LAP_IQ_RETUNED`. `apps/morse` is a whole decoder built
   this way.
3. **Use what the board already decodes** instead of redoing it: name the
   receiver in the manifest (`.radio = LAP_RADIO_FM`), call
   `lap_event_subscribe(LAP_EV_PAGE)` and read pages with `lap_event_next`;
   `lap_audio_listen(true)` gives the same receiver's audio.
4. **Tune the board's receivers** with the console's own verbs:
   `lap_action("fm.freq", "162.400", NULL, 0)`; list them with `lap_action_info`.
5. **Tell the user** with `lap_notify` for news and `lap_alert` for something
   that must not be missed.
6. **Say what is new** instead of leaving the reader to compare two curves. Learn the
   quiet for a few seconds, then name only what stands over it. Add this after
   `lap_rx_spectrum` in the example above (`#include "lap_quiet.h"` and `<stdio.h>`):

```c
    static lap_quiet_t Q;
    int16_t v[128];
    for (int i = 0; i < 128; i++) v[i] = (int16_t)(db[i] * 10);        /* tenths of a dB */
    if (!Q.n) lap_quiet_clear(&Q, 128);
    char t[48] = "learning what is always here";
    if (Q.looks < 100) lap_quiet_learn(&Q, v);
    else {
        int first, last;
        const int over = lap_quiet_over(&Q, v, 100, &first, &last);    /* 10 dB or more */
        if (over) snprintf(t, sizeof(t), "new: steps %d to %d, %d dB over the room", first, last, over / 10);
        else snprintf(t, sizeof(t), "nothing new");
    }
    lap_put_str(1, 0, t, LAP_ATTR(LAP_YELLOW | LAP_BRIGHT, LAP_BLACK));
```

   Learn again (`lap_quiet_clear`) after a change of frequency, gain or bandwidth.
   `apps/mix_scope` is a whole app made this way.

Old apps keep working within the supported ABI families. The exported calls are
generated above. A build asks for the lowest API, 2.6 or newer, that has every
call and type the app uses, so it installs on every firmware that can run it.
To pick the level yourself, or to go below 2.6, put `#define LAP_TARGET_API_1` (2.18 / 2.19),
`#define LAP_TARGET_API_20` (2.20) or `#define LAP_TARGET_API_21` (2.21)
before the include. The examples that use
nothing newer do (MORSE is a 2.0 app).

## The board's own controls (API 2.1)

`include/lakeshark_ui.h` hands an app the building blocks the board's screens
are made of. They are the board's code, not copies: an app that uses them
looks and behaves like FM, P25 or RADIOS, and follows them when the board's
look changes.

| Control | Calls | What it is on the board |
|---|---|---|
| Tap keys | `lap_ui_keys`, `lap_ui_keys_rows`, `lap_ui_key_hit`, `lap_ui_key_find` | the filled keys along the bottom of every screen, label, value and letter |
| OPTIONS | `lap_options_open` with a `lap_opt_list_t`, `lap_options_close`, `lap_options_showing` | the one layered settings list: keys keep one order and one colour per kind (cyan sets, magenta opens, yellow acts, red erases), two choices flip in place and three or more open as a list, numbers open the keypad, MENU rows open a level below with BACK, an action with `LAP_OPT_ERASES`, `LAP_OPT_OPENS` or `LAP_OPT_SETS` in `step` is drawn as that kind, `LAP_OPT_DISPLAY` opens the waterfall's own settings |
| Lists, keypads | `lap_picker_open` / `_add` / `_select`, `lap_numpad_open`, `lap_ui_freq_pad`, `lap_ui_freq_hit` | the RADIO-style list, the number keypad, FM's inline frequency keypad |
| Radio glass | `lap_ui_bezel`, `lap_ui_chip`, `lap_ui_rail`, `lap_ui_frequency`, `lap_ui_bargraph`, `lap_ui_vfo`, `lap_ui_vfo_hit` | FM and P25's receiver face: ruled bezel, annunciator chips, big rolling figures, VFD bargraph, VFO card with its slider and +/- keys |
| Levels | `lap_ui_levels`, `lap_ui_levels_rows`, `lap_ui_levels_hit`, `lap_ui_levels_drag`, `lap_ui_real_keys` | Volume, gain and squelch as one control: a card each upright, one long slider sideways, two rows without - and + when the keyboard is fitted (API 2.20) |
| Meters, history | `lap_ui_meter`, `lap_ui_sparkline`, `lap_ui_history` | the ASCII meter `[===|==>--+--]`, line-character sparklines, SWEEP's braille history strips |
| Waterfall | `lap_wf_push`, `lap_wf_draw`, `lap_wf_key`, `lap_wf_touch`, `lap_wf_marker_hz` | the shared waterfall instrument, its palettes, contrast, speed and pixel rendering |
| Colours | `LAP_UI_TEXT`, `_DIM`, `_FAINT`, `_FRAME`, `_LIVE`, `_VALUE`, `_WARN`, `_ALARM` | the meanings the board's screens give their colours |
| Notices | `lap_notify`, `lap_alert` (API 2.0) | the board's banners |

On a handheld, `lap_options_open` and `lap_picker_open` put the list over the lower half of the app or less. The app keeps drawing behind it. Keep reading the current frame in your draw handler and use the picker callbacks for selection. Drag the list title down to close, or use CLOSE or Esc. Desk forms keep their existing layout. The firmware handles placement and input for existing binaries without an SDK rebuild.

In `lap_numpad_open`, the unit stays visible when the user deletes the whole value. The handheld keypad puts the cursor before the unit, where the next digit will go.

A screen in a few calls:

```c
static lap_btn_t keys[3];
static const lap_opt_t ROWS[] = {
    { .label = "PEAK HOLD", .kind = LAP_OPT_TOGGLE, .id = 0 },
    { .label = "DISPLAY",   .kind = LAP_OPT_DISPLAY },
};
static double get(int id) { return hold; }
static void set(int id, double v) { hold = v > 0.5; }
static const lap_opt_list_t OPTIONS = { "MYAPP", ROWS, 2, get, set };

static void draw(void)
{
    const int kh = lap_ui_keys_rows(3), ky = lap_rows() - kh;
    lap_wf_draw(0, 2, lap_cols(), ky - 2, LAP_WF_MINI);
    keys[0] = (lap_btn_t){ "RADIO", radio_name, 'r' };
    keys[1] = (lap_btn_t){ "HOLD", hold ? "on" : "off", 'h', hold };
    keys[2] = (lap_btn_t)LAP_BTN_OPTIONS;
    lap_ui_keys(0, ky, lap_cols(), kh, keys, 3, -1);
}
static bool touch(int col, int row)
{
    const int k = lap_ui_key_hit(col, row);
    if (k == 2) return lap_options_open(&OPTIONS);
    ...
}
```

`lap_cols()` and `lap_rows()` in `touch()` and `key()` are the size of the
last picture from API 2.21 on. Older firmware answers 0 there: an app that
should run on it keeps the size it had in `draw()` in a variable.

How they stay safe:

- **Copied in.** Labels, tables and values are copied when the call is made
  (an OPTIONS tree when it opens: up to 6 lists, 48 rows, 8 names a row).
  Hand the board **app globals, string literals or `malloc` memory, never a
  local array**: memory that is not the app's is refused (a key with a
  foreign label is drawn blank, an OPTIONS tree with one is not opened).
- **Clipped.** Every rectangle is the app's own cells and is held inside its
  area; nothing an app passes draws outside it.
- **Called back safely.** A list's choice, a keypad's number, an OPTIONS
  row's get and set reach the app on the screen task, inside the app's
  context, only if the pointer is the app's code. Closing the app closes
  anything of its still open, gives the waterfall back, and no callback
  reaches it afterwards.

## Background services (API 2.1)

An app may keep a small tick running after its screen closes: a decoder that
keeps listening, a watcher that posts a notice. Declare `LAP_CAP_SERVICE`
(asked once per install) and start it from any callback:

```c
static lap_service_t svc = { tick, stopped, 200 };   /* every 200 ms */
static void enter(void)
{
    if (ready) return;            /* back from the background: all still here */
    ...                           /* open the radio, allocate */
    lap_service_start(&svc);
}
static void leave(void)
{
    if (lap_service_running()) return;   /* keep the session for the tick */
    ...                                  /* otherwise close as usual */
}
```

- While the screen is closed **the app stays loaded**: its memory, its radio
  session and its subscriptions stay. Closing the screen calls `leave()`;
  opening the tile again calls `enter()` again with everything still there.
- The tick runs on the screen task every `period_ms` (50 ms to 10 s), open
  or not. It cannot draw and gets no keys; the radio, events, `lap_emit`,
  notices and the clock all work. `lap_screen_open()` says whether anyone is
  looking.
- **Budget:** a tick returns within `LAP_SERVICE_BUDGET_US` (4 ms). Three in
  a row over it, or one over ten times it, stop the service with a notice. A
  tick that never returns stops the board: it restarts, names the app and
  asks before running it again. No service starts by itself at boot.
- **The owner is in charge.** The first time the screen closes a notice says
  the app keeps running. RADIOS lists it under APP SERVICE with its rate,
  tick count and worst tick, and a STOP key; the console has `app svc` and
  `app stop <id>`. Opening another native app stops it (one service at a time,
  `LAP_SERVICES_MAX`). When it stops with the screen closed, `stopped` is
  called, then everything is freed and given back as when an app closes.

`apps/sentry` is a whole one, with its event log in `sentry_log.c`.

## Emitting decodes (API 2.1)

An app that decodes something puts it on the board's decoded timeline, the
same one the board's pagers, APRS, AIS, ADS-B and mesh decoders publish to,
and the one the radio head's decoded list reads:

```c
static lap_decoded_t d;                 /* app memory, not the stack */
d.kind = LAP_EV_TEXT;                   /* or PAGE, APRS ... SUBGHZ, LORA */
snprintf(d.from, sizeof(d.from), "SENTRY");
snprintf(d.text, sizeof(d.text), "carrier up 433.920 MHz +23 dB");
lap_emit(&d);
```

- Needs `LAP_CAP_RADIO_RX`. One `LAP_EV_*` kind a decode; `from` and `text`
  are cut at their size.
- Each decode is tagged with the app's id. A reader gets it from
  `lap_event_next` and asks `lap_event_source` who decoded it ("" for the
  board's own). 2.1 adds the kinds `LAP_EV_SAME`, `_ACARS`, `_SUBGHZ`,
  `_LORA` and `_TEXT`; `lap_event_t.kind16` holds the whole kind. A 2.0 app is
  never handed a kind it cannot hold.
- Up to 4 a second in bursts of 8; more answers `LAP_RX_EAGAIN` and is
  counted in `lap_emit_dropped`, so one app cannot push the board's own
  decodes out of the 256-entry ring.

`lap_decoder_t` stays reserved: it is the shape the radio head will load
decoders in (input, rate, offset, bandwidth), and their output is exactly
what `lap_emit` does today.

## What the board's watchers see (API 2.2)

2.2 adds three timeline kinds, `LAP_EV_P25` (a call starting: talkgroup,
unit), `LAP_EV_REC` (something new on REC's sub-GHz watch) and
`LAP_EV_DETECT` (a detector's alert), and one feed for a detector app:

```c
static lap_seen_t seen;                 /* app memory, not the stack */
lap_seen_watch(LAP_SEEN_BLE | LAP_SEEN_RID | LAP_SEEN_P25 | LAP_SEEN_PAGER);
while (lap_seen_next(&seen) == 1) {
    if (seen.source == LAP_SEEN_P25 && (seen.flags & LAP_SEEN_F_EMERGENCY)) ...
}
```

- Needs `LAP_CAP_RADIO_RX`. The sources: SWEEP's Bluetooth and Wi-Fi
  categories (`LAP_CAT_TRACKER` ...) and list sections, Remote ID, the LoRa
  drone-link listener, DRONES' drone watch, REC's watch and CATCH, the pager
  decoder and P25. Watching Bluetooth, Remote ID or LoRa starts the scan or
  listener the board runs for it; the decoders report while their own app
  runs them.
- No address is handed over: `entity` is a pseudonym that holds for one
  boot. 64 sightings wait; past that the newest are dropped and counted in
  `lap_seen_dropped`.
- While an app watches `LAP_SEEN_DRONE`, drone watch's alerts are its to
  raise; with none watching, the board raises them itself.
- `lap_mesh_channel_private(slot, name, cap)` says whether a mesh channel
  slot is keyed (not the public channel, not a hashtag channel), for an app
  that shares alerts.

`apps/detector` is DETECTOR on these, with the engine the board used to
carry (`det_engine.c`, tested on the bench as `test_detector_app`).

## The LakeShark look

An app on HOME sits next to the board's own screens, and it should look like
one of them. The two radio examples show how.

- **Characters, not widgets.** The screen is a character grid: ASCII art,
  box-drawing lines (`lap_box`, `lap_hline`), braille for graphs and traces
  (`LAP_BRAILLE`), `lap_dots` for colour pictures and waterfalls, line
  characters for meters (`[=====-----]`). Solid blocks only as small accents
  or one big headline value (`lap_big_char`). Nothing that looks like a stock
  widget kit: no grey boxes with labels, no plain list dumped on the screen.
- **A face of its own.** Give the app its own character art (a header emblem,
  `icon_art`, `LAP_ICON_PX`) and several theme colours, so it is known at a
  glance.
- **Motion from real data.** Move only when something happened: a new
  spectrum line, a decoded letter, a level. No spinners or decorative loops;
  a quiet radio is a still screen.
- **The first screen answers "what is happening now"**, with the next useful
  action one tap away. Detail goes behind a tap, not onto the first screen.
- **Touch first, controls the board's way.** Every action is a tap key at
  least 3 rows by 8 columns with its keyboard letter on it (`RADIO r`), along
  the bottom as the board's own screens have them: use `lap_ui_keys`. Settings
  go in one OPTIONS list on `o` (`lap_options_open`), deeper ones a level
  below; choices from a list (`lap_picker_open`), numbers on the keypad.
  Shared controls stay shared: do not redraw your own look-alike of a key, a
  list or a meter, and do not restyle them per app.
- **The board's colours mean things.** Words in `LAP_UI_TEXT` or `_DIM`,
  never in `_FAINT` (rules, grids and unlit scales only); live values
  `_LIVE`, settings `_VALUE`, trouble `_WARN` and `_ALARM`; frames `_FRAME`.
  Several colours, never one or two.
- **A service is a guest.** Keep the tick short, say what it is doing on its
  screen, and post a notice only for something the owner wants to know.
- **Check it** in `lssim`, portrait and landscape (`-l`), before a board runs
  it; `LAPSIM_SCRIPT` can press keys (`60:key=o` opens OPTIONS).

## Drawing in dots

`include/lap_canvas.h` is a header-only canvas on top of `lap_dots`: pixels,
lines, circles, lit balls, dithered ramps, ASCII-art sprites and a 3 x 5 dot
font. Two colours per cell survive, so keep text on a plain background and let
dither do the shading.

## AI clients (MCP)

`python app-sdk/lsdk.py mcp` starts the SDK's stdio MCP server. AI clients can
search the headers, make/edit/build apps, run the simulator and see PNGs, then
install through LakeShark Desktop or serial. See [mcp/README.md](mcp/README.md)
for tool schemas, Claude Code/Desktop, Codex CLI and VS Code configs, fake-host
tests, console confirmation rules and limits. No network listener is started.

## Looking at an app without a board

The host bench compiles every app in `apps/` into `lssim`, the TUI simulator,
with the real app API and renderer:

```
LAPSIM=dice LSSIM_FRAMES=frames lssim lap -A 40 -f 60
```

writes every frame as a picture. `LAPSIM_SCRIPT` plays the sensors by frame
(`5:tilt=0.3,-0.1;20:swipe=L;30:mesh;31:rx=4;40:down=120,300;44:up`), and
lssim's own `-x` taps cells. See `bench/shims/ls_lap_screen.c`. An app
folder anywhere else goes in with `LAPSIM_EXTRA_APPS` (what `lsdk sim` sets),
and `lssim lap --feed` streams the screen as the board's cell feed for a
viewer such as Studio's run panel.

A state that takes days to reach can still be looked at: hand the simulator a function
with `LAP_PREVIEW(fn)` in `enter` (inside `#ifdef LAP_PREVIEW`, the board has none), and
`40:pet=WORDS` in the script calls `fn("WORDS")`. MESHLING reaches its nine forms that way.

## Tests

A test is one file, `tests/NAME.test`: what somebody did, and what the screen
showed. Studio's Tests panel records one (Ctrl+Shift+R); by hand it is

```
# three hellos are counted
12 tap "HELLO"
20 key h
34 see "last one"
60 look
```

The number is the frame, 40 ms each on a clock that stands still between frames,
so a test plays the same every time. `tap` finds the word wherever that screen
puts it, the lowest first, which is why one recording plays on the tall, sideways
and square screens. `key enter`, `drag 10,30 10,12` and `step tilt=0.3,0` do the
rest. `see` wants words on the screen; `look` wants the app's whole screen as it
was kept under `[tall 60]`, `[wide 60]` and `[square 60]` in the same file. Every
play starts with an empty card, and a crash, a hang or a broken rule of the API
fails it.

`lsdk test` plays them all; `lsdk test . NAME --accept` keeps the screens as they
are now. In Studio they play again after every save, and a difference shows what
was kept beside what is there. Needs the Windows simulator. The store does not
get the `tests` folder.

## Recordings

`APP/air/` holds I/Q (`.cu8 .cs8 .cs16 .cf32 .wav .raw .sigmf-data`) for the
simulator's receiver to hear. The file, its name or the `.sigmf-meta` or `.TXT`
beside it usually says its rate and frequency; Radio in Studio asks for what is
missing and keeps it in `air/air.json`.

A recording stays at the frequency it was made on: `lap_rx_open` and `lap_rx_tune`
hear what a receiver there would have heard, filtered to the rate the app asked for,
and nothing when tuned outside it. *Under the app* moves it to wherever the app is tuned
instead. It plays over and over, 40 ms a frame, `LAP_IQ_GAP` where it starts again.
`lsdk sim --air NAME` plays one, and a line `air NAME` in a test plays the test on it,
the same every time.

It is what `lap_rx_*` hears. The packet radio, raw edges, NFC and cell calls have
simulators of their own and do not listen to it. The store does not get the folder.

## The check

`lsdk check`, or F9 in Studio: compiler warnings; the file against 512 KB; the
memory loaded; the stack (below); the API it asks for against what it uses,
since an app that asks for less runs on more boards; 50 frames on each screen and
with no radio, with words that run off an edge; the tests; the store's form. A
row names its file and line, and `--fix` (a button in Studio) does what can be
done for you: ask for a lower API, take the store's screenshots. Not covered: how
fast it draws on the board and real radio signals.

## Back and receiver cleanup

Return `false` for `LAP_KEY_BACK` on each tab so the host can leave the app.
Return `true` when Back closes an app-owned menu, editor, or detail page.
Host-owned options and keyboards handle Back before the app sees it.

Keep `leave()` short because it runs on the screen task. Apps can omit it
when they only need the host to close a receiver or stop a cell search.
For an app that closes without a background service, the host hands radio
cleanup to its worker after drawing the next screen. A service that stays
open can keep its receiver. Use the close APIs when changing receivers
inside a running app.

Use ready data in `draw()`. Poll each pending operation once and keep the
result to draw while it is pending. Use the receiver's DSP worker for
sustained IQ processing, or split work into bounded units and check the
frame budget between units. Keep the completed picture available while a
new one is being built.

## The stack

An app has no stack of its own: `draw()`, `key()`, `touch()`, `enter()` and `leave()` run on the board's screen
task, about 6.3 KB of its 8 KB are left in `draw()`, and every `lap_` call and every printf runs there too. Past
the end the board restarts, on the first frame that goes that deep. So big buffers are `static` or come from
`malloc`: a `static` array counts as app memory (4 MB), an array inside a function counts here.

Every build adds up the deepest way down and says it, `stack: draw 2.9 KB of 6.3 KB`, with the board's own calls in
it. Over the limit the build stops and names the function to look at; with less than 1 KB left it warns, because the
count cannot follow a call through a pointer or a function that calls itself (the line names those) and a board with
newer firmware can go a little deeper. What costs most: `lap_map_draw` 5.2 KB, `lap_ui_keys` 3.2 KB, the motion calls
and `lap_choose` 3.1 KB, a printf 1.5 KB and 2.0 KB when it prints a decimal (`%f`, `%g`). They do not add up
when called one after another, only when one is called from inside a function that holds a big array itself.

## Installing

- **From the store:** terminalbay.com, LakeShark hub, APPS. Connect the board
  with USB in Chrome or Edge and press INSTALL.
- **By hand:** copy the `.lap` into `/apps` on the SD card and restart the board.
- **From your PC:** `lsdk install` (above), or LakeShark Studio's Install.
- **Over USB from your own tools:** the board's console command `app`
  (`app put`, `app data`, `app end`, `app list`, `app info`, `app rm`);
  `lapboard.py` speaks it, directly or through the desktop bridge.

Store apps are signed by the store. An app from anywhere else runs too; the
board asks once before it opens one the store did not sign.

## Publish to the store

Anyone can send an app to the community store. You sign in with GitHub once,
but you never have to use GitHub itself: the store opens the pull request for
you, checks the app, and the owner approves it before it goes live. Community
apps are signed with the community key, which firmware 2.20.0 and later trust.

```
lsdk login                 # shows a code; type it at github.com/login/device
lsdk publish               # in the app's folder
lsdk submissions           # what became of it
```

- **app.json** says what the app is and how it was made (schema 2): category,
  description, optionally `group` (the HOME tab the tile sits on, beside the
  board's own apps and marked `[SD]`: `radio`, `field`, `system` or `user`;
  `lap.py` compiles it in as `LAP_GROUP`; left out, the board goes by the
  capabilities: radio to RADIO, network to SYSTEM, the rest to USER), license, whether AI was used and how much (`none`, `assisted`,
  `substantial`, `generated`, with the tools and what they did), every outside
  piece of code, data or art under `third_party`, sources under `references`,
  and four declarations that must all be true. `lsdk new` writes it with those
  answers empty, plus an MIT `LICENSE` in your name. At a terminal,
  `lsdk publish` asks for anything missing and saves the answers.
- **A board without the part an app lives on:** `"needs": ["ble_advertiser"]` in app.json (or `gatt_server`, `hid_device`: sending over Bluetooth, which the T-Display-P4's firmware leaves out). From 3.7.0 the STORE marks such an app NOT HERE and does not install it. Older firmware does not know the mark, so the description's first line should name the boards too.
- **The rules:** say how AI was used; no AI cleanroom copies of someone else's
  code or design; every dependency's license allows this use and is credited;
  nothing leaked, stolen or scraped against terms.
- **What is sent:** `app.json`, `LICENSE`, the `.c` and `.h` files (top level or
  `src/`), `README.md`, and in `media/` a `thumb.png`, up to four
  `screen-*.png` (300 KB each) and a `clip.gif` (1.5 MB). At most 64 files and
  2 MB zipped. `build/` and everything else stays home; `lsdk publish` says
  what it left out.
- **Before sending** it checks app.json and builds once, so mistakes show up
  here. `lsdk publish --dry-run` stops there and leaves the zip in `build/`.
- **Studio:** File > Publish to the store opens the Publish panel: sign in,
  fill in the form, Submit, and the list of what you sent.
- The sign-in stays in `%APPDATA%\lakeshark\store.json` (Windows) or
  `~/.config/lakeshark/store.json`; `lsdk logout` forgets it. `LSDK_STORE_API`
  points lsdk and Studio at another store API.

## Limits

- One app open at a time; it is loaded into PSRAM when opened and freed when
  closed, or when its background service ends. One service at a time.
- 512 KB per `.lap`; 4 MB of memory and cached files per app.
- An app can call the exported APIs in `lakeshark_app.h`, `lakeshark_ui.h` and `lap3d.h`. With
  `LAP_CAP_RADIO_RX` it can receive and tune (API 2.0). It can send on the
  mesh only through MeshCore, with TRANSMIT armed, and has no raw transmit
  call; it cannot write over installed apps. It is still native code with the
  board's privileges, so install apps from people you trust.
- One radio session per app; an I/Q queue of 32 x 2048 pairs; the last 256
  decodes kept for every reader; audio rings of 1 s (heard) and 1/2 s (played).
- File changes are written when the app closes.

## 3D (API 1.2)

`include/lap3d.h` is the firmware's 3D engine. It draws in the same dots as
`lap_canvas.h`, lit and dithered in the board's theme colours, and it lives in
the firmware: an app that uses it stays small, and the work runs on both cores
in code built for speed.

```c
#include "lakeshark_app.h"
#include "lap3d.h"

static l3_scene *sc;
static int steel;

static void draw(void)
{
    if (!sc) {
        sc = l3_create(lap_cols(), lap_rows());
        steel = l3_material(sc, L3_RAMP_METAL, 4, 0.6f, 0);
        l3_shadows(sc, true);
    }
    l3_begin(sc);
    l3_camera_orbit(sc, l3v(0, 0.5f, 0), 5, lap_millis() * 0.02f, 25, 40);
    l3_floor(sc, 0, steel);
    l3_flags(sc, L3_CAST);
    l3_sphere(sc, l3v(0, 0.8f, 0), 0.8f, steel);
    l3_end(sc);
    l3_show(sc, 0, 0);
}
static void leave(void) { l3_destroy(sc); sc = NULL; }
```

What there is:

| | |
|---|---|
| Shapes | sphere, ellipsoid, box, rounded box, cylinder, capsule, cone, torus, disc, quad, endless floor |
| Meshes | your own triangles, or made for you: lathe, extrude, height map, icosphere, 3D text |
| Models | `tools/obj2l3.py` turns an OBJ from Blender into C (below) |
| Worlds | `l3_terrain` (height-map landscapes, Voxel Space style), `l3_walls` (grid mazes, Wolfenstein style), `l3_particles` |
| Look | materials are ramps of theme colours; spec highlights, grain, checks, textures, round-dot textures (`L3_ROUND`), glow, wireframe (`L3_WIRE`), outline, fog, sky |
| Light | one sun with shadows, four lamps |
| Cameras | perspective or orthographic; `l3_camera_orbit`, `l3_camera_look`, `l3_drag_turn` for a finger |
| Asking | `l3_pick` (what is under a dot: taps), `l3_depth`, `l3_project`, `l3_ray`, `l3_raycast` (what a ray hits: aiming, collisions) |

### Keeping it fast

- Mark what does not move with `l3_flags(sc, L3_STATIC)`. When nothing has
  moved, a frame costs almost nothing; when a few things move, only the dots
  they (and their shadows) cover are drawn again.
- Set the camera, sun and materials only when they change. Moving the camera
  redraws everything.
- Shadows cost one more pass; turn them on only if the scene needs them, and
  give `L3_CAST` only to what should cast one.
- Curved shapes are traced exactly per dot; boxes, quads and meshes go
  through the faster triangle path. Prefer them for big flat things.
- `l3_stats` reports the engine's time and how many dots it drew.

### Memory

A scene keeps its buffers in PSRAM (about 1-2 MB at full screen) and a few KB
of internal RAM while it is open. Nothing is allocated once frames are
running. The default capacities are 256 draw calls, 1,024 vertices a mesh and
2,048 triangles; raise them with `l3_reserve` between frames, and check
`dropped` in `l3_stats`. Text, sprite rows, mesh and terrain arrays are read
at `l3_end`, so they must live until then; textures are copied when made.

### Models

```
python app-sdk/tools/obj2l3.py ship.obj -o app-sdk/apps/myapp/ship_model.c --name ship --size 2 --center
```

writes a `const l3_mesh ship` and lists the OBJ's materials in order. Make
your scene's materials in that same order before anything else, so their
numbers match, then `l3_draw_mesh(sc, &ship, &pose, 0)`.

API 2.6 Bluetooth peripheral services: see [BLE_PERIPHERAL.md](docs/BLE_PERIPHERAL.md)
for advertising, GATT server, keyboard/mouse/gamepad reports, exclusive leases,
Nano build options and RAM costs. Examples: `ble_beacon`, `gatt_sensor`, `board_gamepad`.

Board builds can independently disable `CONFIG_LS_LAP_HACKRF_TX`,
`CONFIG_LS_LAP_WORKER_DSP`, `CONFIG_LS_LAP_NFC` and `CONFIG_LS_LAP_MDNS`.
All default on. Disabled services keep their loader symbols and return
`LAP_RX_EUNSUPPORTED` (radio/DSP/NFC) or `LAP_IO_ENOTSUP` (mDNS/BLE).
Check `lap_caps`: HackRF's `radio_tx` bit, `LAP_HW_WORKER_DSP`,
`LAP_HW_NFC`/`LAP_HW_NDEF_WRITE`, `LAP_HW_MDNS` and the BLE peripheral bits
describe availability. The T-Display OTA profile disables these services;
Nano enables them. Receive channels, decoders, packet/scan/capture, HTTPS/UDP/time,
audio, input, 3D and compressed music remain enabled on both boards.
