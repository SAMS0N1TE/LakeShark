# RECEIVER

The general receiver: NFM, WFM, AM, SAM, USB, LSB, CW and DSB on any frequency the radio tunes. It also decodes pagers and data, and sweeps a band to see what is transmitting. It was called FM; its id is still `fm`, and its settings and FREQS entries carry over.

| | |
|---|---|
| HOME group | RADIO |
| Radio | RTL-SDR or HackRF; the LR2021, or the T-Display P4's SX1262 for narrow FM |

<img src="../screenshots/tdp4/motion/fm-noaa.gif" width="300" alt="FM listening to a weather channel">

## What it does

RECEIVER is one receiver with several modes. The mode strip on the VFO page has a key for each receive mode, and a tap changes mode on the frequency you are on. MODE (E) lists every mode, decoders included:

| Mode | What it does |
|---|---|
| NFM | Narrow FM voice, with squelch and optional tone squelch |
| WFM | Broadcast FM |
| AM | AM voice, such as airband and CB |
| SAM | Synchronous AM: locks to the carrier, steadier when a signal fades |
| USB | Upper sideband: ham voice above 10 MHz, FT8 and other digital modes |
| LSB | Lower sideband: ham voice below 10 MHz |
| CW | Morse, heard as a tone at the CW pitch. CW again picks the lower side (CW-L) |
| DSB | Both sidebands through a product detector |
| POCSAG | Pager decoder, 512, 1200 and 2400 baud |
| FLEX | Pager decoder |
| ACARS | Aircraft data messages |
| SAME | Weather alert headers on the weather channels |
| APRS | Packet stations on the APRS channel |
| AIS | Ship reports on the two AIS channels |

SWEEP (W) is a separate band sweep that shows the power across a whole band.

Calls that pass squelch can be recorded to the SD card and played back in CALLS.

## Radio

RADIO on R opens the radio picker. RECEIVER runs on an RTL-SDR or a HackRF in the USB-A port, at any frequency the radio tunes. A common RTL-SDR hears nothing below 24 MHz, so the page says that the dongle cannot do shortwave; a dongle with its own converter or a HackRF can. On an LR2021 board it also runs on the chip from 85 to 2740 MHz: NFM, AM, SAM, USB, LSB, CW and DSB, but not WFM. The chip tunes exactly; what puts SSB or CW slightly off is its crystal (a fraction of a ppm, about 200 Hz at 915 MHz), so use CLARIFIER to put them exactly on. On a T-Display P4 with an SX1262 it runs on that chip from 150 to 960 MHz: NFM, POCSAG, FLEX, SAME and APRS. The chip gives only the sign of its I/Q, one bit each, so the meter shows how far the signal quiets the hiss and never a strength, GAIN has nothing to set, and AM, SSB and WFM need another radio. The waterfall is the 31 kHz around the dial. Without a dongle RECEIVER takes the LoRa chip by itself, and MESH waits while it does. The M5 CoreP4X's SX1262 has no I/Q; there it decodes POCSAG by itself.

## The band

The VFO page shows the band around the frequency: a live spectrum over a waterfall that stays put in frequency, so a signal keeps its place when you tune past it.

- Tap a signal to tune to it. Drag the band sideways to slide it under the marker; it tunes when you let go.
- The filter is drawn on the band. Drag an edge that has a grip to make it wider or narrower.
- SPAN - and SPAN + zoom from the whole width down to 1/32 of it.
- LEVEL is the last two or eight minutes of signal on a clock, with the squelch as a line you can drag. Time the receiver was off stays blank.
- MEMORY opens 12 memories kept in the board, with no card needed: tap one to go there, STORE or ERASE and then a slot to change it. They show as marks on the band.

## Mode, filter and step

Under TUNE on the VFO page:

- The mode strip: NFM WFM AM SAM USB LSB CW DSB. The lit key is the mode in use. D steps to the next mode, shift D to the one before.
- FILTER: the width in the middle (a tap lists them), < narrower and > wider. F is one wider and wraps round to the narrowest; shift F is one narrower. Each mode keeps its own width. NFM's width (12.5 or 25 kHz) applies on the LoRa chip; on an SDR it reads FIXED.
- AGC: FAST, SLOW or OFF for the AM family. G changes it.
- STEP in TUNE: each mode keeps its own step. / cycles the mode's list: 10 Hz up for SSB and CW, 1 kHz up for AM, 5 kHz up for NFM.

In landscape the strip and FILTER sit beside TUNE.

## How to use it

FM opens on the VFO page. The page tabs are:

- **VFO** (1): the receiver, with a waterfall below it when there is room.
- **PAGER** (2): the decoded list. It reads MESSAGES in ACARS, ALERTS in SAME, STATIONS in APRS and VESSELS in AIS, and AIRBAND or CB when that scanner runs. It only appears when there is something decoding or scanning.
- **SPECTRUM** (3): the waterfall. Opening it does not start a sweep.
- **SCANNER** (0): the channel scanner and saved lists. Esc or MORE returns to the VFO. In landscape it shows where the scan stopped: a bar at each frequency, taller the more often it stopped there. Tap a bar for the number of stops, the time on air and how long ago the last one was. SAVE adds that frequency to your channels. The list is kept until the board restarts.

The control row:

| Key | Button | Action |
|---|---|---|
| E | MODE | Choose the mode |
| N | BAND | Choose a band for the sweep and waterfall |
| V | VOLUME | Type a volume, 0 to 100 |
| Q | SQUELCH | Type a squelch level |
| K | LOCK | Hold the current frequency |
| R | RADIO | Choose the receiver |
| O | OPTIONS | Settings for the current mode |
| 5 | CALLS | Recorded calls |
| B | MUTE | Mute on or off |

On the VFO page the quick controls are TUNE (T), VOLUME (+ / -), GAIN (U / J) and SQUELCH (S / A). [ and ] step the frequency by the mode's step: by default 12.5 kHz in NFM, 100 kHz in WFM, 100 Hz in SSB, 50 Hz in CW, and in AM the band's own step, 5 kHz below 30 MHz or 25 kHz above it. W starts or stops SWEEP.

On VFO and SPECTRUM, Left and Right move the waterfall marker and Space tunes to it. A tap on the waterfall marks a signal.

On a decoded list, Up and Down move through it and Enter opens the selected entry. With touch, the first tap selects and a second tap opens. APRS and AIS draw what they heard on a chart around you, and CLOSER and WIDER change how much of it shows.

### OPTIONS

O opens the settings for the mode in use. BACK goes up one level.

- NFM: CHANNEL (12.5 or 25 kHz, LoRa chip), TONE (TONE SQUELCH with CTCSS or DCS, DETECTED), "Call archive", SQUELCH and GAIN.
- AM, SAM, USB, LSB, CW and DSB: FILTER, CLARIFIER, BAND, SQUELCH (a level on the dB meter), GAIN, and HF SOUND (AGC, BLANKER, CW PITCH, CW SIDE).
- WFM and FLEX: GAIN.
- POCSAG: BAUD (AUTO, 512, 1200 or 2400 on an SDR; AUTO, 1200 or 2400 on the LoRa chip), POLARITY on the M5 CoreP4X's SX1262, and GAIN.
- ACARS: CHANNEL (131.550, 130.025, 129.125, or the VDL2 channels 136.975, 136.725 and 136.775 MHz) and GAIN. On a VDL2 channel the decoder reads the RTL-SDR's I/Q for D8PSK and the same message list fills; aircraft positions go to MAP.
- SAME: MY LOCATIONS (up to six FIPS codes), ONLY MINE, TESTS and LOG TO SD.
- APRS: FREQUENCY (US 144.390, EU 144.800 or a custom frequency), KEEP FOR, MAX DISTANCE, SHOW MSGS and ON MAP.
- AIS: TRACKING (KEEP FOR, MAX DISTANCE) and DISPLAY (SHOW NAMES, ON MAP).

GAIN runs from 0 to 49.6 dB on an SDR. 0 is automatic. MAX DISTANCE needs a fresh GPS fix; 0 shows everything.

## What the screen shows

- **RECEIVER**: the frequency, CARRIER (OPEN or CLOSED), squelch, volume and gain.
- **SIGNAL**: a signal meter with the squelch point, and decoder counts in a pager mode.
- The waterfall with a marker readout and its display buttons.
- **AIS**: a chart of the vessels around you with six minutes of travel ahead of each, and how near each one passes.
- **APRS**: a chart of the stations with wind and temperature, a page for a weather station, and the messages.
- **SAME**: the seven weather transmitters by strength, and an alert with its time left and counties.
- **AIRBAND and CB**: who is talking now, the band with every channel heard marked on it, and ten minutes of talk for each channel. A channel takes its name from FREQS, from an airport in the packs near you, or from NAME. LAST goes back to the last one heard and REPLAY plays its newest recording when calls are kept.
- **PAGES** in POCSAG and FLEX, once a page has come: arrivals on a clock, the
  addresses paged most as lanes on the same clock, and every page by time with
  its whole text. The same words sent to several addresses read as one page
  with all of them named. Tap an address or a page to see only that address.
  CLOCK is 5 or 15 minutes, 1 or 4 hours, SHOW picks text, numbers or tones,
  FIND looks for a word or an address, NEWER and OLDER page through the last
  200. The list starts over at a restart.
- **VDL2** (ACARS mode between 136.600 and 137.000 MHz, with an SDR): above the
  messages, each aircraft and ground station on the channel has a lane for the
  last ten minutes. Green frames carry data, yellow ones set up the link, short
  ones confirm.
- The decoded list for the other modes: pages and ACARS messages.

## Tips and limits

- NFM squelch measures noise quieting in percent. It is not a calibrated dBm level.
- AM-family squelch opens at a level on the dB meter: 0 is open, 1 to 100 is -110 to -20 dBFS.
- The console runs the same receiver: `rx usb`, `rx tune 915.0 usb`, `rx filter 2.4k`, `rx step 100`, `rx agc slow`, `rx cw l`, `rx modes`.
- WFM and the decoder modes have no squelch, so the squelch reading shows `--`.
- A manual tune or mode change stops channel scanning.
- A/B on the scanner panel swaps the active and standby frequencies on one receiver.

## More guides

- [Controls and navigation](../UI_CONTROLS.md)
- [GPS scanning and list imports](../LOCATION_SCAN.md)
- [Updates and calls](../TDP4_UPDATES_AND_CALLS.md)
- [All apps](README.md)
