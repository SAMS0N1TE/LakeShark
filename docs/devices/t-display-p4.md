<p align="center">
  <img width="900" alt="LakeShark on the LILYGO T-Display P4" src="../../assets/lakeshark-tdp4.jpg">
</p>

<h1 align="center">LILYGO T-Display-P4</h1>

<p align="center">
  <strong>4.1&quot; AMOLED or TFT · ESP32-P4 · LR2021 or SX1262</strong><br>
  Touchscreen, GPS, motion sensing, and an optional detachable MIX-RF keyboard.
</p>

<p align="center">
  <strong><a href="https://terminalbay.com/?m=lakeshark&board=tdp4">Flash in browser</a></strong>
  &nbsp;·&nbsp;
  <a href="https://terminalbay.com/?m=wiki#tdp4/TDP4_FIRST_FLASH">First flash guide</a>
  &nbsp;·&nbsp;
  <a href="https://terminalbay.com/?m=wiki#tdp4/APPS">App guides</a>
  &nbsp;·&nbsp;
  <a href="../../README.md">Back to LakeShark</a>
</p>

## Editions

<table align="center">
  <thead>
    <tr><th>Edition</th><th>What it is</th><th>Radios</th><th>Firmware</th><th>Install</th></tr>
  </thead>
  <tbody>
    <tr><td><strong>Standard, AMOLED</strong></td><td>4.1" AMOLED handheld, universal image</td><td>LR2021 or SX1262</td><td>3.5.1 stable</td><td><a href="https://terminalbay.com/?m=lakeshark&board=tdp4">Flash</a></td></tr>
    <tr><td><strong>Standard, TFT</strong></td><td>540 x 1168 TFT, same image, <a href="#tft">screen found at boot</a></td><td>LR2021 or SX1262</td><td>3.5.1 stable</td><td><a href="https://terminalbay.com/?m=lakeshark&board=tdp4tft">Flash</a></td></tr>
    <tr><td><strong>LR</strong></td><td>The whole image for the LR2021</td><td>LR2021</td><td>3.5.1 stable</td><td><a href="https://terminalbay.com/?m=lakeshark&board=tdp4lr">Flash</a></td></tr>
    <tr><td><strong>NET</strong></td><td>Adds Wi-Fi, Bluetooth and Ethernet, AMOLED board</td><td>LR2021 or SX1262</td><td>3.5.1 stable</td><td><a href="https://terminalbay.com/?m=lakeshark&board=tdp4net">Flash</a></td></tr>
  </tbody>
</table>

Install from Chrome or Edge with the [browser installer](https://terminalbay.com/?m=lakeshark). After that, the **UPDATE** app updates over Wi-Fi.

> **Power:** use the P4's own USB-C port, not the keyboard's 5V output, or it keeps restarting.

### TFT

The TFT board (HI8561, 540 x 1168) runs the same universal image as the AMOLED board. The screen is found at boot, so there is nothing extra to pick. TFT support came from [@zenobik](https://github.com/zenobik) ([#8](https://github.com/SAMS0N1TE/LakeShark/pull/8)).

### LR and NET editions

- **LakeShark LR:** LR2021 only. No USB host, RTL-SDR, HackRF or SX1262, so the whole image goes to the LR2021.
- **LakeShark NET:** Wi-Fi, Bluetooth and Ethernet edition for the AMOLED board.

## Radios

<table align="center">
  <thead>
    <tr><th>Radio</th><th>What it does on its own</th></tr>
  </thead>
  <tbody>
    <tr><td><strong>LR2021</strong></td><td>P25 voice, FM, ADS-B, pagers, MeshCore and LoRa tools, no dongle</td></tr>
    <tr><td><strong>SX1262</strong></td><td>MeshCore, LoRa, pagers, FM, P25 Phase 1 and DMR. Add an RTL-SDR for ADS-B, AM and HF</td></tr>
  </tbody>
</table>

Add an RTL-SDR Blog/Nooelec V3/V4 or a HackRF One (experimental) on USB, the MIX-RF keyboard (keys, CC1101, nRF24, NFC), a Flipper Zero as a control head, or a [LakeShark Node](t-beam-1w2-node.md) over Bluetooth.

## Screens

<p align="center">
<img src="../screenshots/tdp4/motion/dissect-catch-20261205.gif" width="32%" alt="DISSECT catching bursts, then their bits and signal" />
<img src="../screenshots/tdp4/motion/tap-live-20261205.gif" width="32%" alt="TAP listing live WiFi and BLE packets" />
<img src="../screenshots/tdp4/motion/carrier-chase-20261205.gif" width="32%" alt="SUPREME T. flying and firing in chase view" />
</p>

<p align="center">
<img src="../screenshots/tdp4/motion/pinball-play-20261205.gif" width="32%" alt="PINBALL in play" />
<img src="../screenshots/tdp4/motion/rflab-noaa-20261205.gif" width="32%" alt="RF LAB on a NOAA weather channel" />
<img src="../screenshots/tdp4/motion/dice3d-roll-20261205.gif" width="32%" alt="DICE 3D rolling" />
<img src="../screenshots/tdp4/home-20261025.png" width="32%" alt="HOME" />
<img src="../screenshots/tdp4/motion/music-scan-20261014.gif" width="32%" alt="MUSIC analyzer and waterfall" />
<img src="../screenshots/tdp4/motion/adsb-20261224.gif" width="32%" alt="ADS-B" />
<img src="../screenshots/tdp4/motion/p25-call-20261224.gif" width="32%" alt="P25 decoding a call" />
<img src="../screenshots/tdp4/motion/music-waterfall-smooth-20261022.gif" width="32%" alt="MUSIC waterfall drawing a picture hidden in a WAV" />
<img src="../screenshots/tdp4/motion/boot-splash-20261022.gif" width="32%" alt="Boot globe and progress line" />
<img src="../screenshots/tdp4/motion/update.gif" width="32%" alt="UPDATE over WiFi" />
<img src="../screenshots/tdp4/motion/map-20261224.gif" width="32%" alt="MAP following an aircraft" />
<img src="../screenshots/tdp4/motion/compass.gif" width="32%" alt="COMPASS FIND" />
<img src="../screenshots/tdp4/motion/falls-chip-20261103.gif" width="32%" alt="FALLS on the LR2021, computed on the chip" />
<img src="../screenshots/tdp4/motion/subghz_scan2.gif" width="32%" alt="SUB-GHZ scan" />
<img src="../screenshots/tdp4/motion/subghz-lr2021-hackrf-ook-decode-20261014.gif" width="32%" alt="SUB-GHZ decoding a Flipper" />
<img src="../screenshots/tdp4/motion/fm-pager-20261025.gif" width="32%" alt="FM on a busy VHF channel" />
<img src="../screenshots/tdp4/motion/music-bands-20261022.gif" width="32%" alt="MUSIC 2/3 octave bands" />
<img src="../screenshots/tdp4/motion/mesh-notice-20261224.gif" width="32%" alt="Mesh message notices" />
<img src="../screenshots/tdp4/gallery-20261007/experiments-port.png" width="32%" alt="EXPERIMENTS" />
<img src="../screenshots/tdp4/motion/night-theme-20261224.gif" width="32%" alt="Night theme" />
<img src="../screenshots/tdp4/files-to-music-20261022.png" width="32%" alt="FILES sending a P25 call to MUSIC" />
</p>

## Applications

About thirty built in: P25 voice and trunking, FM with pagers, ADS-B, waterfalls, MeshCore, Sub-GHz capture and replay, FT8, wardriving with target HUNT and a route ATLAS, PARTY for groups, world maps, compass, GPS and music. More in the [app store](https://terminalbay.com/?m=lakeshark-apps), including DISSECT for taking bursts apart and community apps. Each one has a guide in the [wiki](https://terminalbay.com/?m=wiki#tdp4/APPS).

The [web tools](https://terminalbay.com/?m=lakeshark) make P25 profiles, GPS scan lists, channel memories and map tiles. See also [replay and aircraft details](../REPLAY_AND_AIRCRAFT.md).

<p align="center">
  <img width="48%" alt="CARRIER, an early access space game" src="../screenshots/apps/carrier-0.4.gif">
  <img width="48%" alt="DICE, an example app" src="../screenshots/apps/dice-showcase.gif">
</p>

<p align="center"><a href="https://github.com/SAMS0N1TE/LakeShark/blob/main/app-sdk/README.md#your-first-app-in-5-minutes">Make your first app →</a></p>

## Experimental features

<table align="center">
  <thead>
    <tr>
      <th>Feature</th>
      <th>Status</th>
    </tr>
  </thead>
  <tbody>
    <tr>
      <td><strong>P25 Phase II</strong></td>
      <td>Grant following, bench-tested with public recordings; live RF unverified. Off after restart. <a href="../P25_PHASE2.md">Details</a></td>
    </tr>
    <tr>
      <td><strong>HackRF One</strong></td>
      <td>FM, POCSAG, ACARS, P25, recording and ADS-B. Pagers verified; live P25 unconfirmed. <a href="../HACKRF_BRINGUP.md">Status</a></td>
    </tr>
    <tr>
      <td><strong>LR2021 I/Q TX</strong></td>
      <td>Short custom waveforms, including P25 test tones and temperature packets. <a href="../LR2021_IQ_TX.md">Research</a></td>
    </tr>
    <tr>
      <td><strong>LR2021 I/Q replay</strong></td>
      <td>433 and 915 MHz captures from SUB-GHZ and DISSECT. OOK and FSK replay verified over the air</td>
    </tr>
    <tr>
      <td><strong>C6 firmware update</strong></td>
      <td>From the SD card. Recovery still needs the UART header. <a href="../../c6_firmware/README.md">Details</a></td>
    </tr>
    <tr>
      <td><strong>Wi-Fi terminal</strong></td>
      <td>Telnet on 2323 with a password. SSH on 22 on ESP32-P4-NANO builds. USB is the tested link</td>
    </tr>
    <tr>
      <td><strong>LoRa bearing plots</strong></td>
      <td>RSSI by compass heading. Not validated direction finding</td>
    </tr>
    <tr>
      <td><strong>Location scanning</strong></td>
      <td>Mixed P25/FM lists, GPS filtering and CSV/JSON import. <a href="../LOCATION_SCAN.md">Details</a></td>
    </tr>
    <tr>
      <td><strong>RadioReference adapter</strong></td>
      <td>Needs an approved API key and Premium account. Live sign-in unverified</td>
    </tr>
  </tbody>
</table>

## More

- [First flash](../TDP4_FIRST_FLASH.md) · [Screens](../TDP4_SCREENS.md) · [Decoders](../TDP4_DECODERS.md) · [Updates and calls](../TDP4_UPDATES_AND_CALLS.md) · [USB power](../T_DISPLAY_P4_USB_POWER.md) · [Release notes](../TDP4_RELEASE_NOTES.md)
- [MIX-RF keyboard](../MIX_RF.md) · [UI controls](../UI_CONTROLS.md)

Build commands for every edition are in the [main README](../../README.md#build-from-source).
