# Apps

Every app on the T-Display-P4 HOME screen, grouped as on HOME. Tap a name to
open its page: what it does, which radio it needs, the keys and touch
controls, and its limits.

On HOME, F1 to F4 (or the tabs at the top) choose RADIO, FIELD, SYSTEM or
USER. Arrows and Enter open a tile, or tap it. In an app, R opens RADIO to
pick the receiver, O opens OPTIONS, and Esc or BACK goes back. See
[Controls and navigation](../UI_CONTROLS.md) for the shared controls.

Pocket lock works in every app: hold the top row, or press CTRL then L. The
app keeps running while touch is ignored. To unlock, tap the screen, then tap
UNLOCK.

## RADIO

| App | What it does | Radio |
|---|---|---|
| [P25](P25.md) | Follow a P25 trunked system, decode Phase 1 voice and see active talkgroups | RTL-SDR or HackRF; LR2021 for Phase 1 voice |
| [FM](FM.md) | Listen to NFM, WFM or AM, decode pagers, ACARS, APRS, AIS and SAME, or sweep a band | RTL-SDR or HackRF; LoRa chip for POCSAG |
| [ADSB](ADSB.md) | Aircraft on 1090 MHz as a list and an offline mini map | RTL-SDR, HackRF or LR2021 |
| [FREQS](FREQS.md) | The frequency list every app tunes from and saves into: banks on the card, near me, import and export | None; TUNE opens the app for the mode |
| [FALLS](FALLS.md) | A waterfall of the last minute on the receiver you choose | RTL-SDR, HackRF or LoRa chip |
| [CELL WATCH](CELL_WATCH.md) | Compare cellular downlink power with a learned site baseline. In the WARDRIVE folder | RTL-SDR or LR2021; HackRF for HIGH RATE |
| [MESH](MESH.md) | A MeshCore node: hear, relay and message over LoRa | LoRa chip (SX1262 or LR2021) |
| [CHAT](CHAT.md) | Text chat over the internet relay, together with the mesh messages: find, day lines, who spoke when | None |
| BRIDGE | Relays text between a Meshtastic and a MeshCore channel you pair, with the air time each way and what became of every line. Off until armed | LoRa chip |
| XLATE | Reads mesh lines in other languages in English, on the board, and has phrases to answer with | None |
| [LORA LABS](LORA_LABS.md) | Packet capture, bearing plot, FSK and pager receive (spectrum: the RF LAB app) | LoRa chip (SX1262 or LR2021) |
| [EXPERIMENTS](EXPERIMENTS.md) | Radio trials that may grow into apps of their own | LoRa chip (SX1262 or LR2021) |
| [SUB-GHZ](SUBGHZ.md) | Watch the sub-GHz bands, keep repeating patterns and decode known ones | RTL-SDR, HackRF, CC1101 or LoRa chip |
| [FILES](FILES.md) | Browse the SD card, preview captures and text, send, rename or delete | None |
| [MUSIC](MUSIC.md) | Play WAV files, watch levels and spectra, record the microphone | None |
| [MIX-RF](MIXRF.md) | The keyboard board radios: sub-GHz monitor, 2.4 GHz survey and NFC | CC1101, nRF24 and NFC (keyboard board) |
| [NFC](NFC.md) | Identify and read MIFARE Classic cards you own, view blocks and save a capture. Opens from MIX-RF | NFC reader (keyboard board) |
| [DRONES](DRONES.md) | Bluetooth Remote ID drones and their operators. In the WARDRIVE folder | Bluetooth |
| [DIGI](DIGI.md) | Decode FT8, FT4 and WSPR from HF sideband audio, with signal, timing, distance and a WHERE ring | HF receiver in FM: RTL-SDR or HackRF |
| [METERS](METERS.md) | List utility meters: US ERT on 902 to 928 MHz with reading and use per hour, or European Wireless M-Bus on 868 MHz. In the LABS folder | RTL-SDR, HackRF or LR2021; SX1262 or LR2021 for Europe |

## FIELD

| App | What it does | Radio |
|---|---|---|
| [WARDRIVE](WARDRIVE.md) | Log Wi-Fi, Bluetooth, cells, drones, sub-GHz, aircraft and LoRa with where they were heard; HUNT for targets, ATLAS across drives | Wi-Fi, Bluetooth and GPS; LoRa chip and RTL-SDR or HackRF optional |
| [PARTY](PARTY.md) | Share where you are and what you find with other LakeShark users, ping a place, send small files | LoRa chip; GPS |
| [NOTES](NOTES.md) | Field notes on the SD card with the time, GPS, heading, map or radio inserted | None; GPS optional |
| [COMPASS](COMPASS.md) | True-north compass, guidance to a saved place, FIND by signal strength, level | GPS optional; FIND uses the receiver you pick |
| [SWEEP](SWEEP.md) | Passive scanner for nearby trackers, drones and camera hints. In the WARDRIVE folder | Bluetooth and Wi-Fi |
| [MAP](MAP.md) | Offline map with your position, aircraft, mesh nodes and marks | GPS optional |
| [TILES](TILES.md) | Install and manage offline map regions for MAP | Wi-Fi |
| [GPS](GPS.md) | Fix state, satellites in view and a GPX track recorder | GPS |

## SYSTEM

| App | What it does | Radio |
|---|---|---|
| [DIAG](DIAG.md) | Memory, temperature, SD card, radio health, the error log and crash reports | None |
| [ROUTINES](ROUTINES.md) | Your own rules: when this happens, do that. Places, times, battery, devices seen or gone, cameras and trackers, P25, aircraft | Bluetooth, Wi-Fi and GPS, only for rules that need them |
| [TERMINAL](TERMINAL.md) | The serial console commands, typed on the board | None |
| [UPDATE](UPDATE.md) | Install signed LakeShark builds over WiFi | Wi-Fi |
| [SET](SET.md) | Volume, brightness, mute, screen lock, display, sound, power, time zone and clock | None |
| [RADIOS](RADIOS.md) | Every radio on the board, and power for each one | All |
| [LINK](LINK.md) | Join Wi-Fi, connect a Flipper, remote access (the survey recorder is WIFI SURVEY's RECORD tab) | Wi-Fi and Bluetooth |

## USER

| App | What it does | Radio |
|---|---|---|
| [USER](USER.md) | Your own screens, written as `.lsapp` files on the SD card | None |
| [DETECTOR](DETECTOR.md) | Background rules that raise banners, sounds, speech, SD log lines or mesh shares for drones, aircraft emergencies, SWEEP categories, pagers, P25 and mesh | None of its own; uses what other apps receive |

## More guides

- [T-Display-P4 screens](../TDP4_SCREENS.md)
- [Controls and navigation](../UI_CONTROLS.md)
- [Updates and calls](../TDP4_UPDATES_AND_CALLS.md)
