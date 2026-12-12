<p align="center">
  <img src="assets/lakeshark-banner.png" alt="LakeShark" width="900">
</p>

<h3 align="center">A radio lab that fits in your hand</h3>

<p align="center">
  Open-source radio firmware for ESP32-P4 handhelds, desktops and LoRa nodes.
</p>

<p align="center">
  <strong><a href="https://terminalbay.com/?m=lakeshark">Install LakeShark</a></strong>
  &nbsp;·&nbsp;
  <strong><a href="https://terminalbay.com/?m=lakeshark-showcase">See it in action</a></strong>
  &nbsp;·&nbsp;
  <strong><a href="https://terminalbay.com/?m=wiki">Documentation</a></strong>
  &nbsp;·&nbsp;
  <strong><a href="https://discord.gg/R9sUumpwa">Discord</a></strong>
</p>

<p align="center">
  <img src="assets/lakeshark-divider.png" alt="" width="900">
</p>

<h2 align="center">Supported devices</h2>

<p align="center">Pick your board, flash it from Chrome or Edge, then update over Wi-Fi with the <strong>UPDATE</strong> app.</p>

<table>
  <tr>
    <td width="50%" valign="top">
      <a href="docs/devices/t-display-p4.md"><picture><source media="(prefers-color-scheme: dark)" srcset="docs/screenshots/devices/tdp4-paper-20261211.png"><img src="docs/screenshots/devices/tdp4-ink-20261211.png" width="100%" alt="LILYGO T-Display-P4"></picture></a>
      <br><strong>LILYGO T-Display-P4</strong> · Stable
      <br><strong>AMOLED or TFT screen · LR and NET editions</strong>
      <br>Handheld with touch, GPS, motion sensing and an optional MIX-RF keyboard.
      <br><sub>LR2021 or SX1262</sub>
      <br>Standard, 4.1" AMOLED: <a href="https://terminalbay.com/?m=lakeshark&board=tdp4">Flash</a>
      <br>Standard, 540 x 1168 TFT: <a href="https://terminalbay.com/?m=lakeshark&board=tdp4tft">Flash</a>
      <br>LR, the whole image for the LR2021: <a href="https://terminalbay.com/?m=lakeshark&board=tdp4lr">Flash</a>
      <br>NET, adds Wi-Fi, Bluetooth and Ethernet: <a href="https://terminalbay.com/?m=lakeshark&board=tdp4net">Flash</a>
      <br><a href="docs/devices/t-display-p4.md">Details</a>
    </td>
    <td width="50%" valign="top">
      <a href="docs/devices/t-beam-1w2-node.md"><picture><source media="(prefers-color-scheme: dark)" srcset="docs/screenshots/devices/tbeam-1w2-line-dark-20261211.png"><img src="docs/screenshots/devices/tbeam-1w2-line-20261211.png" width="100%" alt="LILYGO T-Beam 1W2, front and back"></picture></a>
      <br><strong>LILYGO T-Beam 1W2, LakeShark Node</strong> · Experimental
      <br>1 W radio node with OLED, GPS and apps on the SD card. Works on its own or with a T-Display-P4.
      <br><sub>LR2021, ESP32-S3</sub>
      <br><a href="https://terminalbay.com/?m=lakeshark&board=tbeamnode">Flash in browser</a> · <a href="docs/devices/t-beam-1w2-node.md">Details</a>
    </td>
  </tr>
  <tr>
    <td width="50%" valign="top">
      <a href="docs/devices/p4-nano-desktop.md"><picture><source media="(prefers-color-scheme: dark)" srcset="docs/screenshots/devices/nano-paper-20261211.png"><img src="docs/screenshots/devices/nano-ink-20261211.png" width="100%" alt="Waveshare ESP32-P4-NANO"></picture></a>
      <br><strong>Waveshare ESP32-P4-NANO</strong>
      <br><strong>Desktop and headless editions</strong>
      <br><sub>ESP32-C5 on the NANO-DB, USB SDR</sub>
      <br><a href="docs/devices/p4-nano-desktop.md">LakeShark Desktop</a> (NANO-DB) · Stable: your PC is the screen, every app in its own window over one USB cable. <a href="https://terminalbay.com/?m=lakeshark&board=nanodesk">Flash</a>
      <br><a href="docs/devices/p4-nano-headless.md">Headless</a> · Experimental: drive it from a serial console, the remote terminal or a Flipper Zero. <a href="https://terminalbay.com/?m=lakeshark&board=nano">Flash</a>
      <br><a href="docs/devices/p4-nano-desktop.md">Details</a>
    </td>
    <td width="50%" valign="top">
      <a href="docs/devices/waveshare-lcd-7b.md"><picture><source media="(prefers-color-scheme: dark)" srcset="docs/screenshots/devices/lcd-paper-20261211.png"><img src="docs/screenshots/devices/lcd-ink-20261211.png" width="100%" alt="Waveshare ESP32-P4 touch screens"></picture></a>
      <br><strong>Waveshare ESP32-P4 touch screens</strong>
      <br><strong>7" Touch-LCD-7B · 4.3" Touch-LCD-4.3, 4B and Smart 86 Box</strong>
      <br><sub>ESP32-C6, USB SDR</sub>
      <br><a href="docs/devices/waveshare-lcd-7b.md">Touch-LCD-7B</a> · Test build: 1024 x 600 touch. Flash <a href="https://terminalbay.com/?m=lakeshark&board=p4lcd7b">P4 v3.x</a> · <a href="https://terminalbay.com/?m=lakeshark&board=p4lcd7bv1">P4 v1.x</a>
      <br><a href="docs/devices/waveshare-lcd-4-3.md">Touch-LCD-4.3, 4B, Smart 86 Box</a> · Legacy: firmware 2.16.4 stays in the installer. <a href="https://terminalbay.com/?m=lakeshark&board=lcd43">Flash</a>
      <br><a href="docs/devices/waveshare-lcd-7b.md">Details</a>
    </td>
  </tr>
  <tr>
    <td width="50%" valign="top">
      <a href="docs/devices/p4-module-dev-kit.md"><picture><source media="(prefers-color-scheme: dark)" srcset="docs/screenshots/devices/nano-paper-20261211.png"><img src="docs/screenshots/devices/nano-ink-20261211.png" width="100%" alt="Waveshare ESP32-P4-Module-DEV-KIT"></picture></a>
      <br><strong>Waveshare ESP32-P4-Module-DEV-KIT</strong> · Test build
      <br>LakeShark Desktop on the DEV-KIT, with USB-A for an SDR.
      <br><sub>ESP32-C6, USB SDR</sub>
      <br><a href="https://terminalbay.com/?m=lakeshark&board=p4devkit">Flash in browser</a> · <a href="docs/devices/p4-module-dev-kit.md">Details</a>
    </td>
    <td width="50%" valign="top">
      <a href="docs/devices/m5stack-tab5.md"><picture><source media="(prefers-color-scheme: dark)" srcset="docs/screenshots/devices/tab5-paper-20261211.png"><img src="docs/screenshots/devices/tab5-ink-20261211.png" width="100%" alt="M5Stack Tab5"></picture></a>
      <br><strong>M5Stack Tab5</strong> · Test build
      <br>5" 720 x 1280 touch tablet, with Wi-Fi and pins for add-ons.
      <br><sub>ESP32-C6, USB SDR</sub>
      <br><a href="https://terminalbay.com/?m=lakeshark&board=tab5">Flash in browser</a> · <a href="docs/devices/m5stack-tab5.md">Details</a>
    </td>
  </tr>
</table>

<p align="center"><strong>Coming soon:</strong> <a href="docs/devices/dual-lr.md">LakeShark DUAL LR</a> · <a href="docs/devices/m5stack-tab5.md#tab5x">M5Stack Tab5X</a></p>

<h3 align="center">Works with</h3>

<table align="center">
  <thead>
    <tr><th>Add-on</th><th>Use</th><th>Devices</th></tr>
  </thead>
  <tbody>
    <tr><td><strong>RTL-SDR Blog/Nooelec V3/V4</strong></td><td>USB SDR</td><td>All current P4 builds</td></tr>
    <tr><td><strong>HackRF One</strong></td><td>USB SDR (experimental)</td><td>All current P4 builds</td></tr>
    <tr><td><strong>MIX-RF keyboard</strong></td><td>Keys, CC1101, nRF24, NFC</td><td>T-Display-P4</td></tr>
    <tr><td><strong>Flipper Zero</strong></td><td>Control head (<a href="https://github.com/SAMS0N1TE/LakeShark-Flipper">LakeShark-Flipper app</a>)</td><td>T-Display-P4, headless NANO</td></tr>
    <tr><td><strong>LakeShark Node</strong></td><td>Bluetooth radio node (NODE app)</td><td>T-Display-P4</td></tr>
  </tbody>
</table>

<p align="center">
  <img src="assets/lakeshark-divider.png" alt="" width="900">
</p>

<h2 align="center">LakeShark Desktop and Studio</h2>

<p align="center"><strong>Run every app in windows on your PC. Write your own in minutes.</strong></p>

<h3 align="center"><a href="https://github.com/SAMS0N1TE/LakeShark/blob/main/app-sdk/README.md#your-first-app-in-5-minutes">Make your first app →</a></h3>

<p align="center">
  <a href="https://www.waveshare.com/esp32-p4-nano-wifi6-db.htm"><picture>
    <source media="(prefers-color-scheme: dark)" srcset="docs/screenshots/desktop/esp32-p4-nano-paper-20261101.png">
    <img src="docs/screenshots/desktop/esp32-p4-nano-ink-20261101.png" width="300" alt="Waveshare ESP32-P4-NANO board">
  </picture></a>
</p>

<p align="center"><strong>Real hardware, not an emulator (but also an emulator too).</strong> The apps run on a
<a href="https://www.waveshare.com/esp32-p4-nano-wifi6-db.htm">Waveshare ESP32-P4-NANO-DB</a> with its radios and SD card. Your PC is its
screen, mouse and keyboard over one USB cable.</p>

<p align="center">
  <img src="docs/screenshots/desktop/desk-p25-20261101.png" width="49%" alt="P25 in a desktop window, receiver health and signal" />
  <img src="docs/screenshots/desktop/studio-20261101.png" width="49%" alt="LakeShark Studio with an app running in the simulator" />
</p>
<p align="center">
  <img src="docs/screenshots/desktop/music-20261101b.gif" width="49%" alt="MUSIC playing on the desktop, meters and waterfall" />
  <img src="docs/screenshots/desktop/focus-map-20261101.png" width="49%" alt="Focused mode: MAP alone at the full frame rate" />
</p>
<p align="center">
  <img src="docs/screenshots/desktop/desk-dissect-20261205.png" width="98%" alt="DISSECT listening on 433.92 MHz: captures, envelope and decoded rows" />
</p>

<p align="center">
  Run every app in its own window on your PC, or press Ctrl+F11 to give one app the whole screen at twice the frame rate. Write your own apps in Studio, test them in the simulator and put them on the board, or do the same from a terminal with lsdk. The app store installs anything in one click.
</p>

<p align="center">
  <a href="https://github.com/SAMS0N1TE/LakeShark/releases/tag/v3.5.0">Get Desktop 3.5.0</a>
  &nbsp;·&nbsp;
  <a href="https://github.com/SAMS0N1TE/LakeShark/blob/main/app-sdk/README.md#your-first-app-in-5-minutes">Make your first app</a>
</p>

<p align="center">
  <img src="assets/lakeshark-divider.png" alt="" width="900">
</p>

<h2 align="center">No dongle needed</h2>

<p align="center">On LR2021 boards the LoRa chip is the radio. P25 voice, aircraft, FM and pagers with nothing plugged in, plus live waterfalls, raw I/Q capture and programs that run on the chip's own CPU.</p>

<table align="center">
  <thead>
    <tr><th>Radio</th><th>What it does on its own</th></tr>
  </thead>
  <tbody>
    <tr><td><strong>LR2021</strong></td><td>P25 voice, FM, ADS-B, pagers, MeshCore and LoRa tools, no dongle</td></tr>
    <tr><td><strong>SX1262</strong></td><td>MeshCore, LoRa and pagers. Add an RTL-SDR for FM, P25 and ADS-B</td></tr>
  </tbody>
</table>

<p align="center"><sub>The on-chip programs build on <a href="https://github.com/beala/lr2021-re">Alex Beal's lr2021-re</a>: his FFT, sweep and LoRa scanner, and the ARC toolchain and Patch RAM loader. <a href="https://beala.substack.com/p/your-node-doesnt-need-a-microcontroller">Read his write-up</a> · <a href="https://github.com/SAMS0N1TE/lr2021-sdr">Explore LR2021-SDR</a></sub></p>

<p align="center">
  <img src="docs/screenshots/tdp4/motion/dissect-catch-20261205.gif" width="32%" alt="DISSECT catching bursts, then their bits and signal" />
  <img src="docs/screenshots/tdp4/motion/tap-live-20261205.gif" width="32%" alt="TAP listing live WiFi and BLE packets" />
  <img src="docs/screenshots/tdp4/motion/carrier-chase-20261205.gif" width="32%" alt="SUPREME T. flying and firing in chase view" />
</p>
<p align="center">
  <img src="docs/screenshots/tbeam/clock-minute-flip-20261211.gif" width="48%" alt="T-Beam Node CLOCK: GPS time on split flaps" />
  <img src="docs/screenshots/tbeam/pocsag-board-pages-flip-20261211.gif" width="48%" alt="T-Beam Node POCSAG: pages on a flip board" />
</p>

<h2 align="center">What's New</h2>

<p align="center"><strong>3.5:</strong> One inbox for MeshCore and Meshtastic · One node table on MAP · BRIDGE between the two meshes · RTL_TCP network SDR · VDL2 in ACARS and NXDN · WHAT IS THAT shows its reasons</p>
<p align="center"><strong>New device, experimental:</strong> <a href="docs/devices/t-beam-1w2-node.md">LakeShark Node 0.11.0</a> on the LILYGO T-Beam 1W2 · Apps on the SD card that open instantly · Split-flap CLOCK, GPS sky, LORA SNIFF, SWEEP and POCSAG</p>
<p align="center"><strong>3.4:</strong> DISSECT takes a radio burst apart, shows its bits and sends it back · RECEIVER with SSB, CW and AM on every radio · HOME groups and folders · exFAT cards · Steadier LR2021 and USB SDR capture</p>

<details>
<summary><strong>Earlier releases</strong></summary>
<br>

<p align="center"><strong>3.3:</strong> PARTY TALK walkie-talkie · IDENTIFY names a signal · LORA LABS HUNT and ZIGBEE · DRONES hears ELRS and Crossfire · PAGERS store app</p>
<p align="center"><strong>3.2:</strong> WARDRIVE logs every radio and knows plate readers, trackers and drones · PARTY shares where you are and what you find over LoRa · Colour icons · Pocket lock in every app · SUB-GHZ opens at once · Crash reports say where · 3.2.1: the Wi-Fi chip updates itself for capture, Bluetooth names in every app</p>
<p align="center"><strong>3.1:</strong> WARDRIVE replays your drives in 3D over the real map · MAP always opens and draws far out faster · LR2021 hears off-frequency LoRa nodes</p>
<p align="center"><strong>3.0:</strong> One firmware for every T-Display P4 · FREQS by location · World maps · <a href="https://terminalbay.com/?m=lakeshark-apps">App store</a> on the board · LOCKER and CHAT · Lock screen</p>
<p align="center"><strong>2.20:</strong> LR2021 on-chip programs · LakeShark Desktop · App SDK and Studio</p>

</details>

<p align="center">
  <a href="https://github.com/SAMS0N1TE/LakeShark/releases/latest">Latest release notes</a>
  &nbsp;·&nbsp;
  <a href="https://github.com/SAMS0N1TE/LakeShark/releases">All releases</a>
</p>

<p align="center">
  <img src="assets/lakeshark-divider.png" alt="" width="900">
</p>

<h2 align="center">Coming soon: LakeShark DUAL LR</h2>

<p align="center">
  <img width="900" alt="LakeShark DUAL LR next to its keyboard module" src="assets/dual-lr-pair-20261205.webp">
</p>

<p align="center">
  <img width="48%" alt="DUAL LR with the keyboard module, running P25" src="assets/dual-lr-front-20261205.webp">
  <img width="48%" alt="DUAL LR rail modules: keyboard, comfort grip, power grip and desk stand" src="assets/dual-lr-modules-20261205.webp">
</p>

<p align="center"><sub>Renders of the design in progress. <a href="docs/devices/dual-lr.md">More about DUAL LR</a>.</sub></p>

<p align="center">
  <img src="assets/lakeshark-divider.png" alt="" width="900">
</p>

## Applications

About thirty built in: P25 voice and trunking, FM with pagers, ADS-B, waterfalls, MeshCore, Sub-GHz capture and replay, FT8, wardriving with target HUNT and a route ATLAS, PARTY for groups, world maps, compass, GPS and music. More in the [app store](https://terminalbay.com/?m=lakeshark-apps), including DISSECT for taking bursts apart and community apps. Each one has a guide in the [wiki](https://terminalbay.com/?m=wiki#tdp4/APPS).

The [web tools](https://terminalbay.com/?m=lakeshark) make P25 profiles, GPS scan lists, channel memories and map tiles. See also [replay and aircraft details](docs/REPLAY_AND_AIRCRAFT.md) and the [experimental features](docs/devices/t-display-p4.md#experimental-features).

**Write your own.** Test apps in the simulator with [LakeShark Studio](docs/devices/p4-nano-desktop.md) or `lsdk`, then put them on the board. [Make your first app →](https://github.com/SAMS0N1TE/LakeShark/blob/main/app-sdk/README.md#your-first-app-in-5-minutes)

<p align="center">
  <img src="assets/lakeshark-divider.png" alt="" width="900">
</p>

## Build from source

ESP-IDF **5.5.4** with the six fixes in `bench/patches/`, applied once:

```powershell
pwsh -File bench/patch-idf.ps1 -IdfPath /path/to/esp-idf -Apply
```

One build directory per target:

```sh
# T-Display P4, every edition: the release image (radio and screen found at boot)
idf.py -B build_tdp4_u -D SDKCONFIG=build_tdp4_u/sdkconfig -D SDKCONFIG_DEFAULTS="sdkconfig.defaults;boards/t_display_p4.defaults;boards/t_display_p4_universal.defaults" build

# T-Display P4 AMOLED only (568 × 1232, 16 MB)
idf.py -B build_tdp4 -D SDKCONFIG=build_tdp4/sdkconfig -D SDKCONFIG_DEFAULTS="sdkconfig.defaults;boards/t_display_p4.defaults" build

# T-Display P4 TFT only (HI8561, 540 × 1168)
idf.py -B build_tdp4_tft -D SDKCONFIG=build_tdp4_tft/sdkconfig -D SDKCONFIG_DEFAULTS="sdkconfig.defaults;boards/t_display_p4.defaults;boards/t_display_p4_tft.defaults" build

# LakeShark LR: LR2021 only, no USB host, RTL-SDR, HackRF or SX1262
idf.py -B build_tdp4_lr -D SDKCONFIG=build_tdp4_lr/sdkconfig -D SDKCONFIG_DEFAULTS="sdkconfig.defaults;boards/t_display_p4.defaults;boards/t_display_p4_lr2021.defaults" build

# Waveshare P4 headless
idf.py -B build_nano -D SDKCONFIG=build_nano/sdkconfig -D SDKCONFIG_DEFAULTS="sdkconfig.defaults;boards/nano_headless_ble.defaults" build
```

`boards/` holds the target defaults and partition layouts; `main/idf_component.yml` pins dependencies. Host checks: `pwsh -File bench/verify.ps1 -Level host`

The T-Beam node is its own ESP-IDF project in [`node/tbeam1w2`](node/tbeam1w2). See its [device page](docs/devices/t-beam-1w2-node.md#build-and-write-apps).

<p align="center">
  <img src="assets/lakeshark-divider.png" alt="" width="900">
</p>

## Contributors

<table align="center">
  <tbody>
    <tr>
      <td><a href="https://github.com/zenobik">@zenobik</a></td>
      <td>T-Display P4 TFT support (<a href="https://github.com/SAMS0N1TE/LakeShark/pull/8">#8</a>), UTF-8 text shown as ASCII letters (<a href="https://github.com/SAMS0N1TE/LakeShark/pull/9">#9</a>), LR2021 frequency correction for modules without a TCXO (<a href="https://github.com/SAMS0N1TE/LakeShark/pull/19">#19</a>)</td>
    </tr>
    <tr>
      <td><a href="https://github.com/KonradIT">@KonradIT</a></td>
      <td>Waveshare ESP32-P4-Module-DEV-KIT support (<a href="https://github.com/SAMS0N1TE/LakeShark/pull/35">#35</a>)</td>
    </tr>
    <tr>
      <td>Community apps</td>
      <td><a href="https://github.com/zenobik">zenobik</a> (WM-BUS) and <a href="https://github.com/old386">old386</a> (FISHNOID) in the <a href="https://terminalbay.com/?m=lakeshark-apps">app store</a></td>
    </tr>
  </tbody>
</table>

## Credits and open-source projects

<table align="center">
  <thead>
    <tr>
      <th>Project</th>
      <th>Contribution</th>
    </tr>
  </thead>
  <tbody>
    <tr>
      <td><a href="https://github.com/beala/lr2021-re">lr2021-re</a></td>
      <td>Alex Beal. Patch RAM programs for the LR2021's internal CPU that LakeShark runs on the radio: the on-chip FFT waterfall, the band sweep and the LoRa scanner. Our on-chip down-conversion is built with his ARC toolchain and loader. <a href="https://beala.substack.com/p/your-node-doesnt-need-a-microcontroller">Write-up</a>. MIT</td>
    </tr>
    <tr>
      <td><a href="https://github.com/Lora-net/usp">Semtech LR20xx driver</a></td>
      <td>Semtech. The LR2021 Patch RAM image used by the bench build's radio probes. Clear BSD</td>
    </tr>
    <tr>
      <td><a href="https://osmocom.org/projects/rtl-sdr">rtl-sdr / librtlsdr</a></td>
      <td>Osmocom. RTL-SDR driver foundation. GPL-2.0+</td>
    </tr>
    <tr>
      <td><a href="https://github.com/XTR1984/xtrsdr">xtrsdr</a></td>
      <td>XTR1984. ESP32-optimized librtlsdr implementation, essential to this project</td>
    </tr>
    <tr>
      <td><a href="https://github.com/boatbod/op25">OP25</a></td>
      <td>Pavel Yazev's fixed-point <code>imbe_vocoder</code>. Experimental Phase II work by Max H. Parke, Graham J. Norbury and contributors. GPL-3.0+</td>
    </tr>
    <tr>
      <td><a href="https://github.com/watson/libmodes">libmodes</a> / <a href="https://github.com/antirez/dump1090">dump1090</a></td>
      <td>Thomas Watson and Salvatore Sanfilippo. Mode S decoder lineage. BSD-2-Clause</td>
    </tr>
    <tr>
      <td><a href="https://github.com/jstockdale/T-Display-P4/tree/adsb">ADS-B Scope</a></td>
      <td>John Stockdale and Off by One, Inc. Original implementation and single-frame CPR reference</td>
    </tr>
    <tr>
      <td><a href="https://github.com/szechyjs/dsd">DSD</a> / <a href="https://github.com/lwvmobile/dsd-fme">dsd-fme</a></td>
      <td>szechyjs and lwvmobile. P25 symbol and framing foundations. ISC-style notices</td>
    </tr>
    <tr>
      <td><a href="https://github.com/szechyjs/mbelib">mbelib</a></td>
      <td>szechyjs. Fallback vocoder. ISC</td>
    </tr>
    <tr>
      <td><a href="https://github.com/espressif/esp-idf">ESP-IDF</a></td>
      <td>Espressif. Embedded development framework</td>
    </tr>
    <tr>
      <td><a href="https://github.com/espressif/esp-iot-solution/tree/master/components/elf_loader">elf_loader</a></td>
      <td>Espressif. Loads the T-Beam node's SD card apps. Apache-2.0</td>
    </tr>
    <tr>
      <td><a href="https://github.com/Xinyuan-LilyGO/lilygo_device_driver">LILYGO device drivers</a></td>
      <td>T-Display P4 and MIX-RF hardware drivers, wiring and power examples</td>
    </tr>
    <tr>
      <td><a href="https://github.com/meshcore-dev/MeshCore">MeshCore</a></td>
      <td>Scott Powell / Ripple Radios and contributors. Mesh radio stack</td>
    </tr>
    <tr>
      <td><a href="https://github.com/SAMS0N1TE/CartoTUI">CartoTUI</a> / <a href="https://github.com/SAMS0N1TE/ZeroMesh">ZeroMesh</a></td>
      <td>libcarto rendering and embedded PMTiles reader</td>
    </tr>
    <tr>
      <td><a href="https://github.com/protomaps/PMTiles">PMTiles</a></td>
      <td>Protomaps. Seekable, single-file offline map storage</td>
    </tr>
    <tr>
      <td><a href="https://www.openstreetmap.org/copyright">OpenStreetMap</a></td>
      <td>Open map data. ODbL</td>
    </tr>
    <tr>
      <td><a href="https://github.com/flipperdevices/flipperzero-firmware">Flipper Zero firmware</a></td>
      <td>Flipper Devices and contributors. Control-head platform and Crypto1 helpers</td>
    </tr>
    <tr>
      <td><a href="https://dejavu-fonts.github.io/">DejaVu</a></td>
      <td>Interface fonts</td>
    </tr>
    <tr>
      <td><a href="https://github.com/waveshareteam">Waveshare</a></td>
      <td>ESP32-P4 board support and hardware examples</td>
    </tr>
  </tbody>
</table>

The field-map design drew on [Cardputer offgrid map](https://github.com/yuiseki/m5-cardputer-offgrid-tiny-map) by yuiseki and [HikePod](https://github.com/nongxl/HikePod) by nongxl. No source code was copied from either.

<p align="center">
  <img src="assets/lakeshark-divider.png" alt="" width="900">
</p>

<p align="center"><strong>Open source. Built for experimentation.</strong></p>

<p align="center">
  <a href="https://terminalbay.com/?m=lakeshark">Install</a>
  &nbsp;·&nbsp;
  <a href="https://terminalbay.com/?m=wiki">Documentation</a>
  &nbsp;·&nbsp;
  <a href="https://github.com/SAMS0N1TE/LakeShark/releases">Releases</a>
  &nbsp;·&nbsp;
  <a href="https://terminalbay.com/?m=lakeshark-roadmap">Roadmap</a>
  &nbsp;·&nbsp;
  <a href="https://terminalbay.com/?m=lakeshark-roadmap#ask">Suggest a feature</a>
</p>

<p align="center">Questions, bench results, builds and ideas: <strong><a href="https://discord.gg/R9sUumpwa">discord.gg/R9sUumpwa</a></strong></p>

<p align="center">Contact: <a href="mailto:support@terminalbay.com">support@terminalbay.com</a></p>

<p align="center">
  LakeShark is licensed under <a href="LICENSE">GPL-3.0</a>.
  Third-party components retain their respective licenses.
  <a href="docs/THIRD_PARTY_NOTICES.md">Third-party license inventory</a>.
</p>

<p align="center">
  AI-assisted development and source-derived reimplementations:
  <a href="AI_USE.md">AI use and attribution policy</a>.
</p>

<p align="center"><sub>Radio reception and transmission are subject to local laws and regulations.</sub></p>
