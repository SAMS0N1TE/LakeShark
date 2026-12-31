# LoRa apps: the app map

LORA LABS held seven tools behind one experimental screen. Each job now has
one app a normal user can find on HOME, with its own flow, saved settings and
a way to keep what it found. LABS stays as the raw radio bench for people who
want every LoRa and FSK setting by hand.

## Where each Labs tool went

| Labs tool | Now | HOME group | Radios |
|---|---|---|---|
| DIRECT packets (one channel) | LORA SNIFF, one channel | SIGNALS | SX1262, LR2021 |
| HUNT / BAND (32 channels at once) | LORA SNIFF, band plan | SIGNALS | LR2021 |
| GFSK packets | LABS (bench) | SIGNALS | both |
| POCSAG listen | PAGERS (LoRa chip source) | RADIO | both |
| BEARING with the compass | FOX HUNT (LORA, MESH, BAND sources) | SURVEY | both |
| ZIGBEE | ZIGBEE | NETWORKS | LR2021 |
| (none) | DECT | NETWORKS | LR2021 |
| Compass calibration | COMPASS > CALIBRATE | FIELD | any |

## LORA SNIFF (new, id `lorasniff`)

Watch LoRa traffic and keep it.

- PLAN picks what to listen to: this board's mesh, Meshtastic US/EU/2.4,
  MeshCore US, LoRaWAN US/EU/433, or the whole US band.
- LR2021 hunts every channel of the plan at once. SX1262 listens on one
  channel of the plan, picked with < and >.
- PACKETS lists every packet newest first, named by its header:
  Meshtastic (from, to, hops, channel), LoRaWAN (type, device, frame count),
  MeshCore (type, route). FILTER narrows it (good CRC, one protocol, a
  signal floor).
- DETAIL shows one packet whole: every header field, signal, carrier
  offset, and the payload as hex and text.
- SAVE writes every packet to the card while on: a CSV for reading and a
  PCAP (LoRaTap) for Wireshark, in `/sdcard/lakeshark/lora/`.
- Settings (plan, channel, filter, signal floor, save) are kept in
  `/sdcard/lakeshark/lora/sniff.cfg` and come back next time.
- FINGERPRINTS and SKYLINE from HUNT stay on tall screens.

## ZIGBEE (new, id `zigbee`)

The 802.15.4 receiver from Labs as its own app beside the Wi-Fi and BLE
tools. SCAN, LISTEN, channel strip, networks, frames and the live map as
before, plus a NETWORK page for each PAN: channel and the Wi-Fi channel on
top of it, security, every device and its last frames. SAVE writes the
networks and their devices to `/sdcard/lakeshark/zigbee/` as CSV; the driver
keeps writing each session's frames to a `zbNNNNNN.pcap` on the card (link
type 283: channel, level and LQI with every frame). The
channel, scan dwell and last mode are kept, and it starts on open.

It only listens and opens nothing encrypted; what it says is sent in the clear.
A network is a PAN on a channel. Its name and whether devices may join come
from beacons, sent only when something looks for a network. A device's long
address comes from the seal of its packets, and its maker from the names pack.
SENDS and "heard here" on a frame come from the sender's frame counter, which
steps for packets not heard too; the share needs LISTEN, as a scan leaves the
channel. A dash for the level means the chip no longer had it: an ACK came in
before the frame was read.

## DECT (id `dect`)

The cordless phone bases near the board, on the LR2021's 2.4 GHz input. US has
five carriers, 1921.536 to 1928.448 MHz, Europe ten, 1881.792 to 1897.344 MHz.
BASES lists each base by its RFPI with level, carrier, bursts, when it was last
heard, and CALL while handset bursts come in; the marked one shows what it
broadcasts about itself. AIR is the 10 ms frame, 24 slots on every carrier.

It receives only, and reads only the 64 bit A-field at the head of a burst:
identities and system information, sent in the clear. The speech behind it is
dropped with the noise and never decoded or stored. Nothing goes to the card
but the page's own settings.

`ls_dect` (components/lakeshark/radio) decodes, shared with `lrb dect` on the
dual radio board; `ls_dect_watch` learns bases, slots and calls from the
bursts. Slot numbers come from the base itself, about once in 1.3 seconds.

## PAGERS (store app, id `pagers`)

One pager app for every receiver. It already decodes POCSAG and FLEX from
an RTL-SDR, HackRF or the LR2021 I/Q stream. It gains the LoRa chip as a
source: POCSAG at 512, 1200 or 2400 baud from the SX1262 or LR2021 FSK
receiver, so a board with no SDR still reads pagers. The FM app's FLEX and
POCSAG modes and Labs POCSAG stay where they are.

## Direction finding

FOX HUNT already finds a LoRa transmitter: its LORA, MESH and BAND sources
take the LoRa radio from the mesh and plot signal against heading. Labs
BEARING was the first version of that.

## Built how

- LORA SNIFF, ZIGBEE and DECT are screens in the `compass` firmware module with
  Labs, the first two sharing its HUNT and ZIGBEE engines. The app slot only carries their
  tiles, docs and proxies.
- PAGERS is an SD app (`app-sdk/apps/pagers`).

## Thin apps deepened

Ranked by how little they do beyond one screen: ADSB, FALLS, GPS and LINK
first (all in the app slot), then DIGI, DRONES and METERS (modules).

- DIGI: Up and Down pick a decode, Enter opens its STATION page (grid,
  range and bearing on a rose, signal, dial plus offset, every line heard
  from that call). EXPORT ADIF in OPTIONS, or A, writes the stations heard as
  SWL records to `/sdcard/lakeshark/digi/heard-*.adi`.
- FALLS: moved into its own firmware module, which frees its code from the
  app slot. X, or MARKER TO FREQS in OPTIONS, keeps the marker frequency in
  FREQS `mine.csv` with the mode and the GPS fix. The display settings moved
  one level down, under DISPLAY.
- DRONES: a fifth page, CONTACT LOG (5, or OPTIONS), keeps every link
  WATCH hears after it fades out of the live list: first and last heard,
  time on air, peak, channel or Remote ID, and your fix at the peak. Alerts
  that fire while DRONES is closed land in it too. S saves it as CSV to
  `/sdcard/lakeshark/drones/contacts-*.csv`, C clears it.
- ADSB: FLIGHT LOG (L, or OPTIONS) keeps every aircraft heard while ADS-B
  is open after it ages out of the 16-row list: ICAO, callsign, first and
  last heard, altitude low and high, closest pass and its bearing from home
  or the GPS fix, message count, emitter category. S saves it as CSV to
  `/sdcard/adsb/flights-*.csv` beside the desk's aircraft export, C clears.
- Next: GPS MARK HERE and METERS, best done after moving GPS into a module
  the way FALLS went.
