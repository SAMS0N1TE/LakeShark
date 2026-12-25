<p align="center">
  <a href="https://www.waveshare.com/esp32-p4-nano-wifi6-db.htm"><picture>
    <source media="(prefers-color-scheme: dark)" srcset="../screenshots/desktop/esp32-p4-nano-paper-20261101.png">
    <img src="../screenshots/desktop/esp32-p4-nano-ink-20261101.png" width="300" alt="Waveshare ESP32-P4-NANO board">
  </picture></a>
</p>

<h1 align="center">LakeShark Desktop and Studio</h1>

<p align="center"><strong>Run every app in windows on your PC. Write your own in minutes.</strong></p>

<p align="center">
  <strong><a href="https://terminalbay.com/?m=lakeshark&board=nanodesk">Flash in browser</a></strong>
  &nbsp;·&nbsp;
  <a href="https://terminalbay.com/?m=wiki#desktop/DESKTOP">Desktop guide</a>
  &nbsp;·&nbsp;
  <a href="https://github.com/SAMS0N1TE/LakeShark/blob/main/app-sdk/README.md#your-first-app-in-5-minutes">Make your first app →</a>
  &nbsp;·&nbsp;
  <a href="../../README.md">Back to LakeShark</a>
</p>

## Editions

<table align="center">
  <thead>
    <tr><th>Edition</th><th>Board</th><th>What it is</th><th>Status</th><th>Install</th></tr>
  </thead>
  <tbody>
    <tr><td><a href="p4-nano-desktop.md"><strong>LakeShark Desktop</strong></a></td><td>ESP32-P4-NANO-DB</td><td>Your PC is the screen, every app in its own window</td><td>Stable</td><td><a href="https://terminalbay.com/?m=lakeshark&board=nanodesk">Flash</a></td></tr>
    <tr><td><a href="p4-nano-headless.md"><strong>Headless</strong></a></td><td>ESP32-P4-NANO</td><td>Serial console, remote terminal or Flipper Zero</td><td>Experimental</td><td><a href="https://terminalbay.com/?m=lakeshark&board=nano">Flash</a></td></tr>
  </tbody>
</table>

<p align="center"><strong>Real hardware, not an emulator (but also an emulator too).</strong> The apps run on a
<a href="https://www.waveshare.com/esp32-p4-nano-wifi6-db.htm">Waveshare ESP32-P4-NANO-DB</a> with its radios and SD card. Your PC is its
screen, mouse and keyboard over one USB cable.</p>

<p align="center">
  <img src="../screenshots/desktop/desk-p25-20261224.png" width="49%" alt="P25 in a desktop window, receiver health and signal" />
  <img src="../screenshots/desktop/studio-20261101.png" width="49%" alt="LakeShark Studio with an app running in the simulator" />
</p>
<p align="center">
  <img src="../screenshots/desktop/music-20261101b.gif" width="49%" alt="MUSIC playing on the desktop, meters and waterfall" />
  <img src="../screenshots/desktop/focus-map-20261224.png" width="49%" alt="Focused mode: MAP alone at the full frame rate" />
</p>
<p align="center">
  <img src="../screenshots/desktop/desk-dissect-20261205.png" width="98%" alt="DISSECT listening on 433.92 MHz: captures, envelope and decoded rows" />
</p>

<p align="center">
  Run every app in its own window on your PC, or press Ctrl+F11 to give one app the whole screen at twice the frame rate. Write your own apps in Studio, test them in the simulator and put them on the board, or do the same from a terminal with lsdk. The app store installs anything in one click.
</p>

## Firmware

<table align="center">
  <thead>
    <tr><th>Board</th><th>Firmware</th><th>Install</th></tr>
  </thead>
  <tbody>
    <tr><td><strong>Waveshare ESP32-P4-NANO-DB</strong> (P4 rev 3, ESP32-C5)</td><td>3.5.0 stable, 3.4.0-rc2 test build</td><td><a href="https://terminalbay.com/?m=lakeshark&board=nanodesk">Stable</a> · <a href="https://terminalbay.com/?m=lakeshark&board=nanoexp">Test build</a></td></tr>
  </tbody>
</table>

- The test build also drives a 6.25" DSI LCD (B) as well as the PC screen.
- Plug in by the USB-C port (CH343).

<p align="center">
  <a href="https://github.com/SAMS0N1TE/LakeShark/releases/tag/v3.5.0">Get Desktop 3.5.0</a>
  &nbsp;·&nbsp;
  <a href="https://github.com/SAMS0N1TE/LakeShark/blob/main/app-sdk/README.md#your-first-app-in-5-minutes">Make your first app</a>
</p>

The same Desktop image runs on the [ESP32-P4-Module-DEV-KIT](p4-module-dev-kit.md).
