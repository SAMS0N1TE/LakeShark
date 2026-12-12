<h1 align="center">Waveshare ESP32-P4-NANO, headless</h1>

<p align="center">
  <strong>ESP32-P4 · 16 MB flash · no screen</strong><br>
  The same receivers without a screen.
</p>

<p align="center">
  <strong><a href="https://terminalbay.com/?m=lakeshark&board=nano">Flash in browser</a></strong>
  &nbsp;·&nbsp;
  <a href="https://terminalbay.com/?m=wiki#flipper/Getting-Started">Getting started</a>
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

## Firmware

<table align="center">
  <thead>
    <tr><th>Board</th><th>Use</th><th>Firmware</th><th>Install</th></tr>
  </thead>
  <tbody>
    <tr><td><strong>Waveshare ESP32-P4-NANO</strong></td><td>Headless (serial, Flipper)</td><td>2.0.2 in the installer, newer from source</td><td><a href="https://terminalbay.com/?m=lakeshark&board=nano">Flash</a></td></tr>
    <tr><td><strong>ESP32-P4-NANO + 4-DSI-TOUCH-A</strong></td><td>Display test, 480 x 800</td><td>Experimental</td><td><a href="https://terminalbay.com/?m=lakeshark&board=nanodsi">Flash</a></td></tr>
  </tbody>
</table>

The **Waveshare ESP32-P4-NANO** and **ESP32-P4-WIFI6** run the same receivers without a screen. Control them from a serial console, a Flipper Zero or the remote terminal. On the NANO the terminal is the full interface; `panel term 160x40` sets its size. The Wi-Fi terminal also offers SSH on port 22 on NANO builds.

The display test installer detects the P4 silicon revision on connect. See the [Nano display test guide](https://terminalbay.com/?m=wiki#experimental/Nano-Display-Test).

## Flipper Zero

The [LakeShark-Flipper app](https://github.com/SAMS0N1TE/LakeShark-Flipper) uses a Flipper Zero as the screen and buttons. It connects over Bluetooth (no pairing code) or GPIO.

<table align="center">
  <thead>
    <tr>
      <th align="center">Offline aircraft map</th>
      <th align="center">ADS-B traffic</th>
    </tr>
  </thead>
  <tbody>
    <tr>
      <td align="center"><img src="https://raw.githubusercontent.com/SAMS0N1TE/LakeShark-Flipper/9eff8f06eb8899a3ac1b6058837897c3fe8bbbda/docs/screenshots/adsb_map.png" alt="Offline aircraft map" /></td>
      <td align="center"><img src="https://raw.githubusercontent.com/SAMS0N1TE/LakeShark-Flipper/9eff8f06eb8899a3ac1b6058837897c3fe8bbbda/docs/screenshots/adsb_traffic.png" alt="ADS-B traffic" /></td>
    </tr>
    <tr>
      <td align="center">App launcher</td>
      <td align="center">P25 radio</td>
    </tr>
    <tr>
      <td align="center"><img src="https://raw.githubusercontent.com/SAMS0N1TE/LakeShark-Flipper/9eff8f06eb8899a3ac1b6058837897c3fe8bbbda/docs/screenshots/launcher.png" alt="App launcher" /></td>
      <td align="center"><img src="https://raw.githubusercontent.com/SAMS0N1TE/LakeShark-Flipper/9eff8f06eb8899a3ac1b6058837897c3fe8bbbda/docs/screenshots/p25_vfo.png" alt="P25 radio" /></td>
    </tr>
  </tbody>
</table>

<p align="center">
  <strong><a href="https://terminalbay.com/?m=wiki#flipper/Home">Flipper setup guide →</a></strong>
</p>

## Build

```sh
idf.py -B build_nano -D SDKCONFIG=build_nano/sdkconfig -D SDKCONFIG_DEFAULTS="sdkconfig.defaults;boards/nano_headless_ble.defaults" build
```

The ESP32-P4-WIFI6 headless build uses `boards/wifi6_headless_ble.defaults`.
