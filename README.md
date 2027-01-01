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
  <strong><a href="https://github.com/SAMS0N1TE/esp32p4-xash3d">Try Half-Life GoldSrc on your ESP32-P4!</a></strong>
</p>
<p align="center">
  <img src="assets/lakeshark-divider.png" alt="" width="900">
</p>

<h2 align="center">Supported devices</h2>

<p align="center">Pick your board and flash it from Chrome or Edge. After that it updates over Wi-Fi from the <strong>UPDATE</strong> app.</p>

<table>
  <tr>
    <td width="50%" align="center" valign="top">
      <a href="https://terminalbay.com/?m=lakeshark&board=tdp4"><picture><source media="(prefers-color-scheme: dark)" srcset="docs/screenshots/devices/tdp4-paper-20261211.png"><img src="docs/screenshots/devices/tdp4-ink-20261211.png" width="100%" alt="LILYGO T-Display-P4"></picture></a>
      <br><a href="https://terminalbay.com/?m=lakeshark&board=tdp4"><strong>LILYGO T-Display-P4</strong></a><br>3.7.2 stable
    </td>
    <td width="50%" align="center" valign="top">
      <a href="https://terminalbay.com/?m=lakeshark&board=tbeamnode"><picture><source media="(prefers-color-scheme: dark)" srcset="docs/screenshots/devices/tbeam-1w2-line-dark-20261211.png"><img src="docs/screenshots/devices/tbeam-1w2-line-20261211.png" width="100%" alt="LILYGO T-Beam 1W2, front and back"></picture></a>
      <br><a href="https://terminalbay.com/?m=lakeshark&board=tbeamnode"><strong>LILYGO T-Beam 1W2</strong></a>
    </td>
  </tr>
  <tr>
    <td width="50%" align="center" valign="top">
      <a href="https://terminalbay.com/?m=lakeshark&board=nanodesk"><picture><source media="(prefers-color-scheme: dark)" srcset="docs/screenshots/devices/nano-paper-20261211.png"><img src="docs/screenshots/devices/nano-ink-20261211.png" width="100%" alt="Waveshare ESP32-P4-NANO"></picture></a>
      <br><a href="https://terminalbay.com/?m=lakeshark&board=nanodesk"><strong>Waveshare ESP32-P4-NANO</strong></a>
    </td>
    <td width="50%" align="center" valign="top">
      <a href="https://terminalbay.com/?m=lakeshark&board=p4lcd7b"><picture><source media="(prefers-color-scheme: dark)" srcset="docs/screenshots/devices/lcd-paper-20261211.png"><img src="docs/screenshots/devices/lcd-ink-20261211.png" width="100%" alt="Waveshare ESP32-P4 touch screens"></picture></a>
      <br><a href="https://terminalbay.com/?m=lakeshark&board=p4lcd7b"><strong>Waveshare ESP32-P4 touch screens</strong></a>
    </td>
  </tr>
  <tr>
    <td width="50%" align="center" valign="top">
      <a href="https://terminalbay.com/?m=lakeshark&board=p4devkit"><picture><source media="(prefers-color-scheme: dark)" srcset="docs/screenshots/devices/devkit-paper-20261213.png"><img src="docs/screenshots/devices/devkit-ink-20261213.png" width="100%" alt="Waveshare ESP32-P4-Module-DEV-KIT"></picture></a>
      <br><a href="https://terminalbay.com/?m=lakeshark&board=p4devkit"><strong>Waveshare ESP32-P4-Module-DEV-KIT</strong></a>
    </td>
    <td width="50%" align="center" valign="top">
      <a href="https://terminalbay.com/?m=lakeshark&board=tab5"><picture><source media="(prefers-color-scheme: dark)" srcset="docs/screenshots/devices/tab5-paper-20261211.png"><img src="docs/screenshots/devices/tab5-ink-20261211.png" width="100%" alt="M5Stack Tab5"></picture></a>
      <br><a href="https://terminalbay.com/?m=lakeshark&board=tab5"><strong>M5Stack Tab5</strong></a>
    </td>
  </tr>
  <tr>
    <td colspan="2" align="center" valign="top">
      <a href="https://terminalbay.com/?m=lakeshark&board=corep4x"><picture><source media="(prefers-color-scheme: dark)" srcset="docs/screenshots/devices/corep4x-paper-20261231.png"><img src="docs/screenshots/devices/corep4x-ink-20261231.png" width="50%" alt="M5Stack CoreP4X"></picture></a>
      <br><a href="https://terminalbay.com/?m=lakeshark&board=corep4x"><strong>M5Stack CoreP4X</strong></a><br>3.7.0 stable<br>Wi-Fi needs the add-on.
    </td>
  </tr>
</table>

<p align="center">The <a href="https://terminalbay.com/?m=lakeshark-laketv">LAKE TV station</a> for the LILYGO T-Beam 1W2 and <a href="https://terminalbay.com/?m=lakeshark-w16">LakeShark W16</a> for the Meshnology W16 are out as experimental builds. <a href="docs/devices/dual-lr.md">LakeShark DUAL LR</a> and support for the <a href="docs/devices/m5stack-tab5.md#tab5x">M5Stack Tab5X</a> are still in the works.</p>

<p align="center">
  <img src="assets/lakeshark-divider.png" alt="" width="900">
</p>

<h2 align="center">No dongle needed</h2>

<p align="center">The onboard LoRa chip is also the receiver. LakeShark takes raw I/Q from both the SX1262 and the LR2021, so P25, FM and pagers decode with nothing plugged in. An RTL-SDR on USB adds HF and more bandwidth.</p>

<table align="center">
  <thead>
    <tr><th align="left">Feature</th><th>SX1262</th><th>LR2021</th><th>RTL-SDR</th></tr>
  </thead>
  <tbody>
    <tr><th colspan="4" align="left">Voice</th></tr>
    <tr><td>P25 Phase 1, conventional and trunked</td><td align="center">✅</td><td align="center">✅</td><td align="center">✅</td></tr>
    <tr><td>P25 Phase 2 (experimental)</td><td align="center">🟥</td><td align="center">✅</td><td align="center">✅</td></tr>
    <tr><td>DMR</td><td align="center">✅</td><td align="center">✅</td><td align="center">✅</td></tr>
    <tr><td>NXDN</td><td align="center">🟥</td><td align="center">✅</td><td align="center">✅</td></tr>
    <tr><td>Narrow FM</td><td align="center">✅</td><td align="center">✅</td><td align="center">✅</td></tr>
    <tr><td>AM, SSB and CW</td><td align="center">🟥</td><td align="center">✅</td><td align="center">✅</td></tr>
    <tr><td>Broadcast FM</td><td align="center">🟥</td><td align="center">✅</td><td align="center">✅</td></tr>
    <tr><td>Two-way voice with TALK</td><td align="center">✅</td><td align="center">✅</td><td align="center">🟥</td></tr>
    <tr><th colspan="4" align="left">Data</th></tr>
    <tr><td>POCSAG and FLEX pagers</td><td align="center">✅</td><td align="center">✅</td><td align="center">✅</td></tr>
    <tr><td>AIS ships</td><td align="center">✅</td><td align="center">✅</td><td align="center">✅</td></tr>
    <tr><td>APRS</td><td align="center">✅ <sup>1</sup></td><td align="center">✅</td><td align="center">✅</td></tr>
    <tr><td>Weather alerts (SAME)</td><td align="center">✅</td><td align="center">✅</td><td align="center">✅</td></tr>
    <tr><td>ADS-B aircraft</td><td align="center">🟥</td><td align="center">✅</td><td align="center">✅</td></tr>
    <tr><td>ACARS</td><td align="center">🟥</td><td align="center">✅</td><td align="center">✅</td></tr>
    <tr><td>Radiosondes (RS41, DFM17)</td><td align="center">✅</td><td align="center">✅</td><td align="center">🟥</td></tr>
    <tr><td>FT8, FT4 and WSPR on HF</td><td align="center">🟥</td><td align="center">🟥</td><td align="center">✅</td></tr>
    <tr><th colspan="4" align="left">Meters, mesh and links</th></tr>
    <tr><td>Wireless M-Bus meters</td><td align="center">✅</td><td align="center">✅</td><td align="center">🟥</td></tr>
    <tr><td>ERT meters</td><td align="center">🟥</td><td align="center">✅</td><td align="center">✅</td></tr>
    <tr><td>Z-Wave and Wi-SUN</td><td align="center">✅</td><td align="center">✅</td><td align="center">🟥</td></tr>
    <tr><td>LoRa, MeshCore and Meshtastic</td><td align="center">✅</td><td align="center">✅</td><td align="center">🟥</td></tr>
    <tr><td>ZIGBEE</td><td align="center">🟥</td><td align="center">✅</td><td align="center">🟥</td></tr>
    <tr><td>ELRS and Crossfire at 868 and 915 MHz</td><td align="center">✅</td><td align="center">✅</td><td align="center">🟥</td></tr>
    <tr><td>DECT base stations</td><td align="center">🟥</td><td align="center">✅</td><td align="center">🟥</td></tr>
    <tr><td>LTE cells</td><td align="center">🟥</td><td align="center">✅</td><td align="center">✅</td></tr>
    <tr><td>LAKE TV</td><td align="center">🟥</td><td align="center">✅</td><td align="center">🟥</td></tr>
    <tr><th colspan="4" align="left">Tools</th></tr>
    <tr><td>Live waterfall</td><td align="center">✅</td><td align="center">✅</td><td align="center">✅</td></tr>
    <tr><td>Raw I/Q capture</td><td align="center">✅</td><td align="center">✅</td><td align="center">✅</td></tr>
    <tr><td>Sub-GHz replay</td><td align="center">✅</td><td align="center">✅</td><td align="center">🟥</td></tr>
  </tbody>
</table>

<p align="center"><sub><sup>1</sup> The SX1262 tunes from 150 MHz, so 2 m APRS needs one of the other two.</sub></p>

<p align="center">
  <img src="assets/lakeshark-divider.png" alt="" width="900">
</p>

<p align="center">
  <picture><source media="(prefers-color-scheme: dark)" srcset="docs/screenshots/tdp4/lakeshark-starlight-clear-dark-20261231.png"><img src="docs/screenshots/tdp4/lakeshark-starlight-clear-light-20261231.png" width="40%" alt="LakeShark StarLight"></picture>
</p>

<h3 align="center">LS-SL voice</h3>

<p align="center">Normal radio voice sits on one channel, so interference or a weak spot can take the whole call down. We built LS-SL (LakeShark StarLight) to talk right through that using the small radio chips already inside LakeShark.</p>

<p align="center">LS-SL hops channels 17 times a second and spreads heavy error correction across those hops, so the other radio can rebuild your voice even when parts of the signal drop out. You can tune in mid-call with caller ID on screen, or set a shared passphrase for private AES-256 calls. Open <b>TALK</b>, pick LS-SL, and hold to talk.</p>

<p align="center">
  <img src="docs/screenshots/tdp4/motion/ls-sl-waterfall-framed-20261231.gif" width="80%" alt="Waterfall of an LS-SL call hopping over 49 channels" />
</p>

<details>
<summary><b>How LS-SL works</b></summary>

| | |
|:--|:--|
| **Speech** | Codec 2 700C |
| **Carrier** | MSK at 5.3 kbaud, constant envelope |
| **Hopping** | 49 channels, 17 hops a second |
| **Error correction** | Rate 0.18 polar code, interleaved over 8 hops, so a call carries on through hops lost to fading or interference |
| **Encryption** | AES-256 with no extra airtime |
| **Radios** | SX1262 and LR2021 |

</details>

<p align="center">
  <img src="assets/lakeshark-divider.png" alt="" width="900">
</p>

<h3 align="center">SX1262</h3>

<p align="center">A test register in the SX1262 puts the sign bits of I and Q on the MISO and BUSY pins, which the T-Display-P4 already has wired. The ESP32-P4 filters that stream to 125 kS/s for the live waterfall and the decoders, which cover P25 Phase 1, DMR, narrow FM, pagers, AIS, radiosondes, Z-Wave and Wi-SUN between 150 and 960 MHz.</p>

<p align="center">TALK transmits FM, P25, DMR, FLRC, GFSK, LoRa and LS-SL voice from the same chip. Because hard limiting removes the amplitude, AM, SSB and signals wider than 125 kHz need an LR2021 or an RTL-SDR.</p>

<p align="center">
  <img src="docs/screenshots/tdp4/sx1262-falls-live-20261231.png" width="32%" alt="FALLS on the SX1262: an FM transmission at 433.92 MHz in the live 125 kHz waterfall" />
  <img src="docs/screenshots/tdp4/sx1262-talk-ls-sl-20261231.png" width="32%" alt="TALK on the SX1262 receiving an LS-SL call" />
  <img src="docs/screenshots/tdp4/sx1262-fm-20261231.png" width="32%" alt="RECEIVER on the SX1262 with a narrow FM signal" />
</p>

<p align="center"><sub><a href="https://github.com/jeffersonpimenta/sx1262-re">Jefferson Pimenta</a> discovered the I/Q output. Our decoder, transmitter and measurements are in <a href="https://github.com/SAMS0N1TE/SX1262-LS">SX1262-LS</a>, under MIT.</sub></p>

<p align="center">
  <img src="assets/lakeshark-divider.png" alt="" width="900">
</p>

<h3 align="center">LR2021</h3>

<p align="center">The LR2021 receives from 85 MHz to 2.74 GHz with full amplitude, which adds AM and SSB, ADS-B, broadcast FM, NXDN, LTE cells, ZIGBEE, DECT and LAKE TV. Some of LakeShark's code runs on the chip's own CPU.</p>

<p align="center"><sub>The on-chip programs build on <a href="https://github.com/beala/lr2021-re">Alex Beal's lr2021-re</a>: his FFT, sweep and LoRa scanner, and the ARC toolchain and Patch RAM loader. <a href="https://beala.substack.com/p/your-node-doesnt-need-a-microcontroller">Read his write-up</a> · <a href="https://github.com/SAMS0N1TE/lr2021-sdr">Explore LR2021-SDR</a></sub></p>

<p align="center">
  <img src="docs/screenshots/tdp4/lake-tv-bird-360.png" width="32%" alt="LAKE TV watching a channel, with the signal, picture and channel list" />
  <img src="docs/screenshots/tdp4/dmr-both-slots-20261225.png" width="32%" alt="DMR on the LR2021: a call with voice on, and the last minute of both time slots" />
  <img src="docs/screenshots/tdp4/lake-text-360.png" width="32%" alt="LAKE TV in TEXT mode: the LAKETEXT index page" />
</p>
<p align="center">
  <img src="docs/screenshots/tdp4/motion/dissect-catch-20261205.gif" width="32%" alt="DISSECT catching bursts, then their bits and signal" />
  <img src="docs/screenshots/tdp4/motion/tap-live-20261205.gif" width="32%" alt="TAP listing live WiFi and BLE packets" />
  <img src="docs/screenshots/tdp4/motion/carrier-chase-20261205.gif" width="32%" alt="SUPREME T. flying and firing in chase view" />
</p>
<p align="center">
  <img src="docs/screenshots/tbeam/clock-minute-flip-20261211.gif" width="48%" alt="T-Beam Node CLOCK: GPS time on split flaps" />
  <img src="docs/screenshots/tbeam/pocsag-board-pages-flip-20261211.gif" width="48%" alt="T-Beam Node POCSAG: pages on a flip board" />
</p>

<h3 align="center">Works with</h3>

<table align="center">
  <thead>
    <tr><th>Add-on</th><th>Use</th><th>Devices</th></tr>
  </thead>
  <tbody>
    <tr><td><strong>RTL-SDR Blog/Nooelec V3/V4</strong></td><td>USB SDR</td><td>All P4 builds</td></tr>
    <tr><td><strong>HackRF One</strong></td><td>USB SDR (experimental)</td><td>All P4 builds</td></tr>
    <tr><td><strong>MIX-RF keyboard</strong></td><td>Keys, CC1101, nRF24 and NFC, with a page for each radio</td><td>T-Display-P4</td></tr>
    <tr><td><strong>Flipper Zero</strong></td><td>Control head (<a href="https://github.com/SAMS0N1TE/LakeShark-Flipper">LakeShark-Flipper app</a>)</td><td>T-Display-P4, headless NANO</td></tr>
    <tr><td><strong>LakeShark Node</strong></td><td>Bluetooth radio node (NODE app)</td><td>T-Display-P4</td></tr>
    <tr><td><strong>Meshnology W16</strong></td><td>Bluetooth radio node (NODE app), or a radio desk in the browser (<a href="https://terminalbay.com/?m=lakeshark-w16">W16 node</a>)</td><td>T-Display-P4</td></tr>
    <tr><td><strong>LAKE TV station</strong></td><td>Your own TV, radio and text channels from a T-Beam 1W2 (<a href="https://terminalbay.com/?m=lakeshark-laketv">build a card</a>)</td><td>LR2021 builds</td></tr>
  </tbody>
</table>

<p align="center">
  <img src="assets/lakeshark-divider.png" alt="" width="900">
</p>

<h2 align="center">LakeShark Desktop and Studio</h2>

<p align="center"><strong>Run every app in a window on your PC, and write your own in Studio.</strong></p>

<h3 align="center"><a href="https://github.com/SAMS0N1TE/LakeShark/blob/main/app-sdk/README.md#your-first-app-in-5-minutes">Make your first app</a></h3>

<p align="center">
  <a href="https://www.waveshare.com/esp32-p4-nano-wifi6-db.htm"><picture>
    <source media="(prefers-color-scheme: dark)" srcset="docs/screenshots/desktop/esp32-p4-nano-paper-20261101.png">
    <img src="docs/screenshots/desktop/esp32-p4-nano-ink-20261101.png" width="300" alt="Waveshare ESP32-P4-NANO board">
  </picture></a>
</p>

<p align="center">The apps run on a <a href="https://www.waveshare.com/esp32-p4-nano-wifi6-db.htm">Waveshare ESP32-P4-NANO-DB</a> with its own radios and SD card,
and your PC is its screen, mouse and keyboard over one USB cable. Studio has a simulator too, so you can write and try an app before you own the board.</p>

<p align="center">
  <img src="docs/screenshots/desktop/desk-p25-20261224.png" width="49%" alt="P25 in a desktop window, receiver health and signal" />
  <img src="docs/screenshots/desktop/studio-20261101.png" width="49%" alt="LakeShark Studio with an app running in the simulator" />
</p>
<p align="center">
  <img src="docs/screenshots/desktop/music-20261101b.gif" width="49%" alt="MUSIC playing on the desktop, meters and waterfall" />
  <img src="docs/screenshots/desktop/focus-map-20261224.png" width="49%" alt="Focused mode: MAP alone at the full frame rate" />
</p>
<p align="center">
  <img src="docs/screenshots/desktop/desk-dissect-20261205.png" width="98%" alt="DISSECT listening on 433.92 MHz: captures, envelope and decoded rows" />
</p>

<p align="center">
  Each app opens in its own window, and Ctrl+F11 gives one of them the whole screen at twice the frame rate. When your own app works in the simulator, Studio puts it on the board, or you can do the same from a terminal with <code>lsdk</code>. Everything in the app store installs with one click.
</p>

<p align="center">
  <a href="https://github.com/SAMS0N1TE/LakeShark/releases/tag/v3.5.3">Get Desktop and Studio 3.5.3</a>
  &nbsp;·&nbsp;
  <a href="https://github.com/SAMS0N1TE/LakeShark/blob/main/app-sdk/README.md#your-first-app-in-5-minutes">Make your first app</a>
</p>

<p align="center">
  <img src="assets/lakeshark-divider.png" alt="" width="900">
</p>

<h2 align="center">What's New</h2>

**3.7.2** ([release notes](https://github.com/SAMS0N1TE/LakeShark/releases/tag/v3.7.2))

- SUB-GHZ signal library with folders, search and import of Flipper .sub collections
- Custom remotes built from saved signals
- Apps borrow a radio another app is using and give it back
- Projects and a file manager in DISSECT

**3.7.1** ([release notes](https://github.com/SAMS0N1TE/LakeShark/releases/tag/v3.7.1))

- TALK: two-way voice on the onboard LR2021 or SX1262, with AES-256 for LS-SL, LoRa, FLRC and GFSK calls
- Narrow FM, pagers, AIS and radiosondes on the SX1262 without a dongle
- Typed frequencies and saved sweep ranges in FALLS
- DECT on the LR2021 and Wireless M-Bus in METERS

**3.7** ([release notes](https://github.com/SAMS0N1TE/LakeShark/releases/tag/v3.7.0))

- Support for the M5Stack CoreP4X
- Drop-down menu and swipe navigation
- CELL WATCH and ZIGBEE on the LR2021 without a dongle
- ROUTINES for rules such as loading a P25 profile when you get home

<p align="center">
  <img src="docs/screenshots/tdp4/top-menu-20261225.png" width="32%" alt="The menu from the top, open over a waterfall in FALLS" />
  <img src="docs/screenshots/tdp4/cell-watch-lr2021-20261225.png" width="32%" alt="CELL WATCH on the LR2021: the LTE bands and the cells it heard" />
  <img src="docs/screenshots/tdp4/zigbee-networks-20261225.png" width="32%" alt="ZIGBEE: three networks, and who talks to whom in one of them" />
</p>

<p align="center">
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

<p align="center"><sub>These are renders of a design that is still in progress. The <a href="docs/devices/dual-lr.md">DUAL LR page</a> has the details.</sub></p>

<p align="center">
  <img src="assets/lakeshark-divider.png" alt="" width="900">
</p>

## Applications

47 apps are built in, and 37 more install over Wi-Fi from STORE. Linked names open a guide.

<p align="center">
  <a href="https://terminalbay.com/?m=lakeshark-apps">App store</a> ·
  <a href="https://terminalbay.com/?m=wiki#apps/APPS">Wiki</a> ·
  <a href="https://terminalbay.com/?m=lakeshark">Web tools</a> ·
  <a href="docs/devices/p4-nano-desktop.md">LakeShark Studio</a> ·
  <a href="https://github.com/SAMS0N1TE/LakeShark/blob/main/app-sdk/README.md#your-first-app-in-5-minutes">Your first app in 5 minutes</a> ·
  <a href="docs/devices/t-display-p4.md#experimental-features">Experimental features</a> ·
  <a href="docs/REPLAY_AND_AIRCRAFT.md">Replay and aircraft notes</a>
</p>

<p align="center">
  <img src="docs/screenshots/tdp4/motion/p25-call-20261224.gif" width="32%" alt="P25 decoding a voice call" />
  <img src="docs/screenshots/tdp4/motion/adsb-20261224.gif" width="32%" alt="ADSB with aircraft on the mini map" />
  <img src="docs/screenshots/tdp4/motion/map-20261224.gif" width="32%" alt="MAP following an aircraft" />
</p>

### Listen and decode

| App | What it does |
|:--|:--|
| **[RECEIVER](https://terminalbay.com/?m=wiki#apps/APP_FM)** | FM, AM, SSB and CW receiver with pager, APRS and AIS decoders |
| **[P25](https://terminalbay.com/?m=wiki#apps/APP_P25)** | P25 voice and trunking, plus DMR and NXDN calls |
| **[ADSB](https://terminalbay.com/?m=wiki#apps/APP_ADSB)** | Aircraft on 1090 MHz as a list and a live map |
| **[DIGI](https://terminalbay.com/?m=wiki#apps/APP_DIGI)** | FT8, FT4 and WSPR decoding with distance and signal reports |
| **[LAKE&nbsp;TV](https://terminalbay.com/?m=wiki#apps/APP_TV)** | TV, radio and text channels over FLRC |
| **[METERS](https://terminalbay.com/?m=wiki#apps/APP_METERS)** | Readings from US ERT and European Wireless M-Bus utility meters |
| **[FREQS](https://terminalbay.com/?m=wiki#apps/APP_FREQS)** | Frequency list shared by every radio app |

### Spectrum, capture and replay

| App | What it does |
|:--|:--|
| **[FALLS](https://terminalbay.com/?m=wiki#apps/APP_FALLS)** | Waterfall for every radio on the board, live or swept |
| **[SUB-GHZ](https://terminalbay.com/?m=wiki#apps/APP_SUBGHZ)** | Capture, decode and replay of remotes and sensors |
| **[TIME&nbsp;MACHINE](https://terminalbay.com/?m=wiki#apps/APP_TMACH)** | Last half minute of radio, kept for saving and decoding |
| **[MIX-RF](https://terminalbay.com/?m=wiki#apps/APP_MIXRF)** | Sub-GHz, 2.4 GHz and NFC on the T-MixRF keyboard |
| **LEARN** | Signals found by a T-Beam 1W, one row each |
| **[RTL_TCP](https://terminalbay.com/?m=wiki#apps/APP_RTLTCP)** | Network SDR source for SDR++, GQRX and SDRangel |
| **[EXPERIMENTS](https://terminalbay.com/?m=wiki#apps/APP_EXPERIMENTS)** | Radio trials: weather balloons, dog collars, sensors |

### Mesh, LoRa and chat

| App | What it does |
|:--|:--|
| **[MESH](https://terminalbay.com/?m=wiki#apps/APP_MESH)** | MeshCore node, with Meshtastic messages in the same inbox |
| **BRIDGE** | Text relay between a MeshCore and a Meshtastic channel |
| **XLATE** | Mesh messages translated to English on the board |
| **[CHAT](https://terminalbay.com/?m=wiki#apps/APP_CHAT)** | Anonymous text chat over the internet |
| **[PARTY](https://terminalbay.com/?m=wiki#apps/APP_PARTY)** | Group positions, finds and small files over LoRa |
| **[LORA&nbsp;SNIFF](https://terminalbay.com/?m=wiki#apps/APP_LORASNIFF)** | Every LoRa packet nearby, named by protocol and opened in full |
| **[LORA&nbsp;LABS](https://terminalbay.com/?m=wiki#apps/APP_LORA_LABS)** | LoRa and FSK packet capture and signal bearings |

### Find what's around you

| App | What it does |
|:--|:--|
| **[WARDRIVE](https://terminalbay.com/?m=wiki#apps/APP_WARDRIVE)** | Wi-Fi, Bluetooth, LTE cells and drones logged with GPS |
| **[SWEEP](https://terminalbay.com/?m=wiki#apps/APP_SWEEP)** | Bluetooth trackers, cameras and drones nearby |
| **[DRONES](https://terminalbay.com/?m=wiki#apps/APP_DRONES)** | Drone control links, video and Remote ID |
| **[CELL&nbsp;WATCH](https://terminalbay.com/?m=wiki#apps/APP_CELL_WATCH)** | LTE cells, compared with a baseline for the location |
| **[ZIGBEE](https://terminalbay.com/?m=wiki#apps/APP_ZIGBEE)** | Zigbee networks, their devices and traffic |
| **DECT** | Cordless phone base stations and call activity |
| **[FOX&nbsp;HUNT](https://terminalbay.com/?m=wiki#apps/APP_FOX)** | Transmitter location from crossed bearings |
| **[RF&nbsp;SURVEY](https://terminalbay.com/?m=wiki#apps/APP_RFSURVEY)** | Heat map of signal levels across an area |

### Maps and field

| App | What it does |
|:--|:--|
| **[MAP](https://terminalbay.com/?m=wiki#apps/APP_MAP)** | Offline map with aircraft, mesh nodes and routes |
| **[TILES](https://terminalbay.com/?m=wiki#apps/APP_TILES)** | Map downloads to the SD card |
| **[GPS](https://terminalbay.com/?m=wiki#apps/APP_GPS)** | Position, satellites and GPX track recording |
| **[COMPASS](https://terminalbay.com/?m=wiki#apps/APP_COMPASS)** | True-north compass, guidance to saved places and a level |
| **[NOTES](https://terminalbay.com/?m=wiki#apps/APP_NOTES)** | Field notes with time, position and radio readings |

<details>
<summary><b>Board and tools</b> (13 apps)</summary>

| App | What it does |
|:--|:--|
| **[ROUTINES](docs/apps/ROUTINES.md)** | Automation rules for places, times, devices and signals |
| **[MUSIC](https://terminalbay.com/?m=wiki#apps/APP_MUSIC)** | WAV player with meters, spectra and scopes |
| **[FILES](https://terminalbay.com/?m=wiki#apps/APP_FILES)** | SD card browser with file transfer over Wi-Fi |
| **[STORE](https://terminalbay.com/?m=wiki#apps/APP_STORE)** | App installs, updates and removal |
| **[PACKS](https://terminalbay.com/?m=wiki#apps/APP_PACKS)** | Offline frequency data by country and state |
| **[RADIOS](https://terminalbay.com/?m=wiki#apps/APP_RADIOS)** | Power and status of every radio |
| **[LINK](https://terminalbay.com/?m=wiki#apps/APP_LINK)** | Wi-Fi, Flipper connection and remote access |
| **[UPDATE](https://terminalbay.com/?m=wiki#apps/APP_UPDATE)** | Signed firmware updates over Wi-Fi |
| **[SET](https://terminalbay.com/?m=wiki#apps/APP_SET)** | Display, sound, lock, keyboard and clock settings |
| **[PINS](https://terminalbay.com/?m=wiki#apps/APP_PINS)** | Header pin assignments for add-ons |
| **[DIAG](https://terminalbay.com/?m=wiki#apps/APP_DIAG)** | Board health, error log and boot log |
| **[TERMINAL](https://terminalbay.com/?m=wiki#apps/APP_TERMINAL)** | Serial console on the board |
| **[MODULES](https://terminalbay.com/?m=wiki#apps/APP_MODULES)** | Native firmware from the SD card, on the AMOLED board |

</details>

### From the app store

<p align="center">
  <img src="docs/screenshots/tdp4/motion/rflab-noaa-20261205.gif" width="32%" alt="RF LAB measuring a NOAA weather station" />
  <img src="docs/screenshots/tdp4/motion/pinball-play-20261205.gif" width="32%" alt="PINBALL in play" />
  <img src="docs/screenshots/tdp4/motion/dice3d-roll-20261205.gif" width="32%" alt="DICE rolling in the felt tray" />
</p>

| App | What it does |
|:--|:--|
| **TALK** | Two-way voice in FM, P25, DMR, FLRC, GFSK, LoRa and LS-SL |
| **DISSECT** | Burst capture, demodulation and message editing |
| **PAGERS** | POCSAG and FLEX scanner for US paging channels |
| **RF&nbsp;LAB** | Spectrum, SNR, bandwidth and frequency error |
| **BURST&nbsp;SCOPE** | Repeating senders and when each is due next |
| **CARRIER&nbsp;LEVEL** | Signal level of one channel over time and by direction |
| **SENTRY** | Channel watch that learns the usual hours of activity |
| **SCANNER&nbsp;DB** | Scanner channels in use over the last 14 days |
| **IRIDIUM&nbsp;BURSTS** | Iridium satellite bursts and Doppler shift |
| **WM-BUS** | Wireless M-Bus meter readings with AES decryption |
| **NODE** | Bluetooth control of a T-Beam 1W2 LakeShark Node |

<details>
<summary><b>Mesh, Wi-Fi and Bluetooth</b> (14 apps)</summary>

| App | What it does |
|:--|:--|
| **MESHTASTIC** | Full Meshtastic node on the onboard LoRa radio |
| **MESH&nbsp;LANGUAGES** | Translation packs for MESHTASTIC |
| **BUGHUNT** | AirTags, GPS trackers, bugs and Wi-Fi cameras |
| **DETECTOR** | Alert rules for drones, aircraft, pagers, P25 and mesh |
| **TAP** | Packet analyser for Wi-Fi, Bluetooth and LoRa mesh |
| **WIFI&nbsp;SURVEY** | Wi-Fi coverage by room and access point |
| **WIFI&nbsp;WATCH** | Deauth, beacon flood and evil twin alerts |
| **WIFI&nbsp;ENERGY** | 2.4 GHz interference and the freest Wi-Fi channel |
| **BLE&nbsp;EXPLORER** | Bluetooth LE devices, services and values |
| **LAN&nbsp;SCAN** | Devices on your network, with names and open ports |
| **NET&nbsp;DIAG** | Ping, traceroute, DNS tests and Wake-on-LAN |
| **THROUGHPUT** | iperf2 speed test with a live graph |
| **BOARD&nbsp;GAMEPAD** | Bluetooth keyboard, mouse or gamepad |
| **PACKET&nbsp;I/O** | Packet send and receive sample for the SDK |

</details>

<details>
<summary><b>Games, screensavers and extras</b> (12 apps)</summary>

| App | What it does |
|:--|:--|
| **SUPREME&nbsp;T.** | Space trading and combat, in early access |
| **PINBALL** | Two pinball machines in 2D or 3D |
| **DICE** | 3D dice that roll when the board is tilted or shaken |
| **MESHLING** | Virtual pet that feeds on mesh packets |
| **FISHNOID** | Brick breaker with a marine theme |
| **ROLIMA** | Simple racing game |
| **REEF** | Undersea screensaver |
| **AFTERGLOW** | Lakeside sunset screensaver |
| **SUN&nbsp;GARDEN** | Forest garden screensaver |
| **SOUNDINGS** | Rainy city night screensaver |
| **CALC** | Calculator |
| **HELLO** | Sample app for developers |

</details>

<p align="center">
  <img src="assets/lakeshark-divider.png" alt="" width="900">
</p>

## Build from source

LakeShark builds with ESP-IDF **5.5.4** and the fixes in `bench/patches/`, which you apply once:

```powershell
pwsh -File bench/patch-idf.ps1 -IdfPath /path/to/esp-idf -Apply
```

Each target gets its own build directory:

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

The target defaults and partition layouts are in `boards/`, and `main/idf_component.yml` pins the dependencies. To run the host checks, use `pwsh -File bench/verify.ps1 -Level host`.

The T-Beam node is a separate ESP-IDF project in [`node/tbeam1w2`](node/tbeam1w2), and its [device page](docs/devices/t-beam-1w2-node.md#build-and-write-apps) covers building it.

<p align="center">
  <img src="assets/lakeshark-divider.png" alt="" width="900">
</p>

## Contributors

<table align="center">
  <tbody>
    <tr>
      <td><a href="https://github.com/zenobik">@zenobik</a></td>
      <td>T-Display P4 TFT support (<a href="https://github.com/SAMS0N1TE/LakeShark/pull/8">#8</a>), UTF-8 text shown as ASCII letters (<a href="https://github.com/SAMS0N1TE/LakeShark/pull/9">#9</a>), LR2021 frequency correction for modules without a TCXO (<a href="https://github.com/SAMS0N1TE/LakeShark/pull/19">#19</a>), DMR voice and Basic Privacy (<a href="https://github.com/SAMS0N1TE/LakeShark/pull/40">#40</a>), work on DMR and ZIGBEE in 3.7.0</td>
    </tr>
    <tr>
      <td><a href="https://github.com/KonradIT">@KonradIT</a></td>
      <td>Waveshare ESP32-P4-Module-DEV-KIT support (<a href="https://github.com/SAMS0N1TE/LakeShark/pull/35">#35</a>)</td>
    </tr>
    <tr>
      <td>Community apps</td>
      <td><a href="https://github.com/zenobik">zenobik</a> (WM-BUS) and <a href="https://github.com/old386">old386</a> (FISHNOID, ROLIMA and CALC) in the <a href="https://terminalbay.com/?m=lakeshark-apps">app store</a></td>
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
      <td><a href="https://github.com/jeffersonpimenta/sx1262-re">sx1262-re</a></td>
      <td>Jefferson Pimenta. The SX1262's sign I/Q output on register 0x0587, which LakeShark's SX1262 receiver uses. The decoder is our own</td>
    </tr>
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
      <td>Pavel Yazev's fixed-point <code>imbe_vocoder</code>. Experimental Phase II work by Max H. Parke, Graham J. Norbury and contributors. The NXDN decoder by Max H. Parke. GPL-3.0+</td>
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
      <td><a href="https://github.com/szpajder/dumpvdl2">dumpvdl2</a> / <a href="https://github.com/szpajder/libacars">libacars</a></td>
      <td>Tomasz Lemiech. VDL2 burst, frame and message layouts for ACARS. GPL-3.0+ and MIT</td>
    </tr>
    <tr>
      <td><a href="https://github.com/szechyjs/dsd">DSD</a> / <a href="https://github.com/lwvmobile/dsd-fme">dsd-fme</a></td>
      <td>szechyjs and lwvmobile. P25 symbol and framing foundations. ISC-style notices</td>
    </tr>
    <tr>
      <td><a href="https://github.com/szechyjs/mbelib">mbelib</a></td>
      <td>szechyjs. AMBE+2 voice for DMR and NXDN, and the fallback vocoder. ISC</td>
    </tr>
    <tr>
      <td><a href="https://github.com/udevbe/tinyh264">tinyH264</a></td>
      <td>H.264 decoder for LAKE TV, prebuilt in Espressif's <a href="https://github.com/espressif/esp-h264-component">H.264 component</a>. Apache-2.0</td>
    </tr>
    <tr>
      <td><a href="https://opus-codec.org/">libopus</a></td>
      <td>Xiph.Org Foundation and contributors. Decoder for LAKE TV soundtracks. BSD-3-Clause</td>
    </tr>
    <tr>
      <td><a href="https://github.com/merbanan/rtl_433">rtl_433</a></td>
      <td>Benjamin Larsson and contributors. ISM device timings that WHAT IS THAT uses to name a signal. GPL-2.0+</td>
    </tr>
    <tr>
      <td>garmin-atemos</td>
      <td>spicemank. Garmin Atemos collar protocol for DOG COLLARS in LORA LABS. MIT</td>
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

<p align="center">Bring your questions, bench results, builds and ideas to <strong><a href="https://discord.gg/R9sUumpwa">discord.gg/R9sUumpwa</a></strong>.</p>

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
