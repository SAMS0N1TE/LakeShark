<p align="center">
  <img src="../screenshots/tbeam/clock-minute-flip-20261211.gif" width="48%" alt="CLOCK: GPS time on split flaps" />
  <img src="../screenshots/tbeam/pocsag-board-pages-flip-20261211.gif" width="48%" alt="POCSAG: pages flipping in on a board" />
</p>

<h1 align="center">LakeShark Node on the LILYGO T-Beam 1W2</h1>

<p align="center">
  <strong>ESP32-S3 · LR2021 · 1 W PA · 1.3" OLED · GPS · SD card · 16 MB flash</strong><br>
  A pocket radio node with its own menus and apps on the SD card. Use it on its own, or pair it with a T-Display-P4 over Bluetooth.<br>
  Experimental: included with LakeShark 3.5.0, not field-tested yet.
</p>

<p align="center">
  <strong><a href="https://terminalbay.com/?m=lakeshark&board=tbeamnode">Flash in browser</a></strong>
  &nbsp;·&nbsp;
  <a href="https://terminalbay.com/?m=lakeshark-apps#app/tbeam_node">NODE app for the P4</a>
  &nbsp;·&nbsp;
  <a href="../../README.md">Back to LakeShark</a>
</p>

## Firmware

<table align="center">
  <thead>
    <tr><th>Board</th><th>Firmware</th><th>Install</th></tr>
  </thead>
  <tbody>
    <tr><td><strong>LILYGO T-Beam 1W2</strong> (ESP32-S3 + LR2021)</td><td>LakeShark Node 0.11.0 (experimental)</td><td><a href="https://terminalbay.com/?m=lakeshark&board=tbeamnode">Flash</a></td></tr>
    <tr><td><strong>SD card apps</strong></td><td>Apps bundle 0.11.0</td><td><a href="https://terminalbay.com/fw/lakeshark-node-tbeam1w2-0.11.0/lakeshark-node-apps-0.11.0.zip">Download</a>, then copy its <code>apps</code> folder to the card</td></tr>
  </tbody>
</table>

1. Plug the T-Beam in by its USB-C port and open the [browser installer](https://terminalbay.com/?m=lakeshark&board=tbeamnode) in Chrome or Edge.
2. Choose the USB JTAG/serial port when the picker opens. Erasing is offered: the node replaces Meshtastic or any other firmware on the board.
3. Fit an antenna on the SMA jack before the node runs a job.
4. Copy the apps bundle's `apps` folder to a FAT32 or exFAT card and put it in the T-Beam.

## On its own

Flipper-style menus: one app per radio, a mode list inside each, and one CONFIG page per app. The desktop shows the lake, a status card (P4 link, job, drive, GPS, PA temperature, uptime) and shortcuts.

| App | What it does |
|---|---|
| **SUB-GHZ** | READ (heard list), FREQ ANALYZER, WATCH, SCANNER, SAVED signals with names, time and position |
| **LORA MESH** | Meshtastic and MeshCore nodes and packets, with distance and bearing from their positions |
| **2.4 GHZ** | BLE adverts, Zigbee and a band analyzer |
| **WARDRIVE** | Wi-Fi access points and BLE devices, with trackers and named devices one filter away |
| **GPS** | Position, waypoints and MARK HERE |
| **DRONES** | Remote ID list and a radar around your position, with a NEW DRONE alert on any screen |
| **REMOTE** | Mouse, PC volume, media keys and a tuning dial |
| **SD APPS** | The apps on the card |
| **LOG**, **SETTINGS** | Event log, power, storage, brightness, LED, fan, buttons |

With a card in, every line the node sends is logged to `/node/NNNN.log`, and wardrive finds go to a WiGLE CSV once GPS has a fix.

## With a T-Display-P4

The P4's [NODE app](https://terminalbay.com/?m=lakeshark-apps#app/tbeam_node) drives the node over Bluetooth. The node runs the radio jobs (watch, survey, census, wardrive, mesh) and sends its finds back, so the P4 keeps its own radio free. LoRa frames the node hears on Meshtastic and MeshCore reach the P4 the same way.

## SD card apps

Apps live on the card, not in the firmware. They load once at boot and stay loaded, so opening one, switching to another and coming back is instant, even while a radio job runs.

| App | What it shows | |
|---|---|---|
| **CLOCK** | GPS time on split flaps, or as plain numbers | Ready |
| **GPS** | The sky: every satellite where it is, used or only heard, with a signal bar each, and the fix as numbers | Ready |
| **LORA SNIFF** | Any LoRa channel, every frame: a rain view, a log and each frame's bytes | Ready |
| **SWEEP** | A band's spectrum, 128 looks a pass, with peak hold and a peaks list | Ready |
| **POCSAG** | Pagers on the LR2021's FSK stream: a flip board, a feed and stats | Ready |
| **BUG HUNT** | Tracker and bug sweep for a room or a car, then HUNT a finding | Ready |
| **RF WATCH** | Drone links found by RF alone | Ready |
| **FOBS**, **GMRS**, **BANDS**, **TUNE** | Text apps: rows of node commands, one key to run | Ready |
| **WARDRIVE**, **MESH LISTEN**, **ZIGBEE**, **433**, **TPMS**, **FT8** | | Coming |

<p align="center">
  <img src="../screenshots/tbeam/clock-flip-20261211.png" width="48%" alt="CLOCK, split flaps" />
  <img src="../screenshots/tbeam/gps-sky-20261211.png" width="48%" alt="GPS sky view" />
</p>
<p align="center">
  <img src="../screenshots/tbeam/lora-rain-meshcore-20261211.png" width="48%" alt="LORA SNIFF rain view on a MeshCore channel" />
  <img src="../screenshots/tbeam/lora-log-meshcore-20261211.png" width="48%" alt="LORA SNIFF log of MeshCore frames" />
</p>
<p align="center">
  <img src="../screenshots/tbeam/lora-frame-bytes-20261211.png" width="48%" alt="LORA SNIFF, one frame's bytes" />
  <img src="../screenshots/tbeam/sweep-scope-902-928-20261211.png" width="48%" alt="SWEEP scope over 902 to 928 MHz with peak hold" />
</p>
<p align="center">
  <img src="../screenshots/tbeam/sweep-peaks-902-928-20261211.png" width="48%" alt="SWEEP peaks list, 902 to 928 MHz" />
  <img src="../screenshots/tbeam/pocsag-board-20261211.png" width="48%" alt="POCSAG flip board" />
</p>
<p align="center">
  <img src="../screenshots/tbeam/pocsag-feed-20261211.png" width="48%" alt="POCSAG feed" />
  <img src="../screenshots/tbeam/pocsag-stats-20261211.png" width="48%" alt="POCSAG stats" />
</p>

<p align="center"><sub>Real frames from the T-Beam's OLED.</sub></p>

## Build and write apps

- Firmware: its own ESP-IDF 5.5.4 project in [`node/tbeam1w2`](../../node/tbeam1w2). The link protocol is in [PROTOCOL.md](../../node/tbeam1w2/PROTOCOL.md).
- Native apps: C against the node SDK, built to one `.elf` file with `sdk/napp.py`, and sent over USB or copied to `/apps` on the card.
- Text apps: a `.nap` file of rows, each a list of node commands with waits, loops and stick prompts.

SD apps load with Espressif's [elf_loader](https://github.com/espressif/esp-iot-solution/tree/master/components/elf_loader) (Apache-2.0).
