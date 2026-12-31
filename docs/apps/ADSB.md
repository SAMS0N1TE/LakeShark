# ADSB

Track aircraft heard directly on 1090 MHz, as a list and on an offline mini map.

| | |
|---|---|
| HOME group | RADIO |
| Radio | RTL-SDR, HackRF or LR2021 |

## What it does

- Decodes ADS-B and Mode S messages from aircraft in range.
- Keeps up to 64 aircraft at once, each on one row whatever it was heard by, with their identity, altitude, speed, direction and age.
- Draws them on an offline mini map around your home or your GPS position.
- Follows the traffic on the map: all aircraft, the selected one, or the nearest one.
- Draws the sky from the side: how high and how far out each aircraft is.
- Shows full details for one aircraft, with a short altitude history.
- Hides the aircraft you do not want to see, and always says how many are hidden.
- Records everything it receives to the SD card and plays it back later.
- Can announce new and lost aircraft with a tone or a spoken callout.

## Radio

RADIO on R opens the radio picker. ADSB runs on an RTL-SDR or a HackRF in the USB-A port. A board with the LR2021 can receive 1090 MHz with the LoRa chip's own Mode S receiver. The SX1262 cannot receive 1090 MHz.

## How to use it

The tool row:

| Key | Button | Action |
|---|---|---|
| M | FULL MAP | Open the MAP app on your position |
| H | SET HOME | Choose where home is |
| V | MAP ONLY / LIST | Give the map the whole screen, or bring the list back |
| F | FOLLOW | Step through OFF, FIT ALL, SELECTED and NEAREST |
| + or = | ZOOM+ | Zoom the mini map in |
| - | ZOOM- | Zoom the mini map out |
| R | RADIO | Choose the receiver |
| O | OPTIONS | ADS-B settings |

Below the list are PREVIOUS, DETAILS and NEXT. Up and Down select an aircraft. Enter or DETAILS opens it, and Enter, BACK or Esc closes it again. Up and Down keep working while details are open.

Touch:

- Tap a row in the list to open that aircraft.
- Tap the map to select the nearest aircraft. Tap it again to open it.

### SET HOME

SET HOME offers four ways to set home: your GPS position (fresh fix only), typed latitude and longitude, a place chosen on the map, or the current map center. Home is kept after a restart. GPS is not needed to set it by hand.

### FOLLOW

- **OFF**: the map stays on home.
- **FIT ALL**: keeps every aircraft with a position in view.
- **SELECTED**: keeps the chosen aircraft in the middle.
- **NEAREST**: shows home and the closest aircraft.

With a fitted view, ZOOM+ and ZOOM- set the view a step closer or wider than the fit.

### OPTIONS

O opens the list. BACK goes up one level.

- **RECEIVER**: GAIN on an SDR (0 to 49.6 dB on the RTL-SDR, 0 is automatic; 0 to 113 on the HackRF). On the LR2021: GAIN STEP, BOOST, RX BANDWIDTH, DETECTION (AUTO or FIXED) and DETECT LEVEL.
- **VOICE**: NEW AIRCRAFT, LOST AIRCRAFT and POSITION, each OFF, TONE or SPOKEN, plus VOICE, VOICE LEVEL, SPEAKER and TEST.
- **DISPLAY**: VIEW (LIST + MAP, MAP ONLY or FROM THE SIDE), FOLLOW and MAP ZOOM.
- **FILTER**: KIND (helicopters, light aircraft and gliders, airliners), HEIGHT, WITHIN (distance from your place), HEARD ON (1090 MHz, 978 MHz, or ACARS and VDL2), ONLY FLYING, WITH PLACE, and SHOW ALL. The table still tracks every aircraft; the filter only decides which ones the page shows. The selected aircraft and any in an emergency always show, and the page says how many are hidden. The filter is empty again after a restart.
- **AIR LOG**: RECORD and PLAY A LOG, see below.
- **QUALITY**: STATUS, SOURCE, PER SECOND and GOOD / BAD for the receiver, and RESET QUALITY.

### AIR LOG

RECORD writes valid 1090 and 978 MHz messages to `/sdcard/adsb` with the time, band and received level when available. The files are plain text, one message a line, and a new one starts at 64 MB. Recording goes on until you turn it off or leave ADSB. FIS-B weather is not recorded.

PLAY A LOG empties the table and sends a recorded file through the same decoder at the speed it was heard. The radio is closed while it plays, and a strip on top shows the time in the log with +1 MIN and LIVE, which stops it. During replay, announcements, routines and WARDRIVE ignore recorded aircraft. A surface report needs a recent position for that aircraft in the log. The current receiver location cannot resolve a surface report recorded elsewhere. On a handheld, J skips a minute and B returns to live reception. The picker shows up to 40 files in descending filename order.

To read the 1090 MHz messages of a log with dump1090 on a computer: `awk '$1==1090 {print "*" $4 ";"}' FILE.log`.

An air log shows where it was made. Think before you share one.

## What the screen shows

- **AIRCRAFT (\* stale)**: ICAO address, callsign, altitude, speed, direction, age, message count and level in dB (a dash when the radio gives none). When there are more than fit, the frame says which ones are in view. A star marks an aircraft that has not been heard for a while.
- **FROM THE SIDE**: height against distance, with each aircraft's track and climb. G gives it the whole page; a small one sits under the list when there is room. The picked aircraft and any in an emergency are always named, the others where there is room.
- The row under the list: aircraft heard, the last minute of messages per second, and messages that failed their check.
- **MINI MAP**: home or your GPS position, the aircraft coloured by altitude (yellow under 5000 ft, green under 20000 ft, cyan above) with trails, and the zoom and width of the view.
- Details, with the map beside or below them (not on a square screen): CALLSIGN, SOURCE, CATEGORY, SQUAWK, ALTITUDE, vertical rate, SPEED, HEADING or TRACK, POSITION, LAST SEEN, TRUST, SIGNAL and a recent altitude graph.
- **CALLSIGN** also gives the tail number, counted out of a US address or taken from its ACARS and VDL2 messages, and the airline's own flight number.
- **TRUST**: how exact the aircraft says its position is, whether two reports in a row agree, and how many positions were refused because it cannot have flown there in the time. A refused position is never drawn. It is used only when a second one, from other messages, agrees with it.
- **SIGNAL**: the level on the last radio to hear it, when available, and the combined message rate.

In landscape the list and the map sit side by side.

## Tips and limits

- The mini map needs a map archive on the SD card. Where there are no tiles it says so; FULL MAP opens the map controls.
- Without a saved home, the map uses a fresh GPS fix.
- When all 64 rows are taken, the aircraft that has been silent longest gives up its row. If none has been silent for 15 seconds a new one is turned away, and the row under the list counts them.
- ACARS and VDL2 messages join an aircraft by its address or its tail number. A flight number alone never joins two, since two aircraft can fly one number on one day.
- To be told about aircraft near a place, write a rule in [ROUTINES](ROUTINES.md): `aircraft within 5mi below 3000ft of lake`.
- Aircraft without a position report appear in the list but not on the map.

## More guides

- [Scanning, replay and aircraft tracking](../REPLAY_AND_AIRCRAFT.md)
- [Field map](../map-field.md)
- [HackRF](../HACKRF_BRINGUP.md)
- [Controls and navigation](../UI_CONTROLS.md)
- [All apps](README.md)

## On the desktop

In a LakeShark Desktop window ADS-B is laid out around a table of aircraft.
The handheld layout is one key away (Ctrl+L, and Ctrl+L again to come back).

- **The table**: callsign, ICAO address, altitude, vertical rate, speed,
  heading, range and bearing from home or GPS, squawk, source, last seen and
  message count. Click a header to sort by it, again to turn the order
  round, a third time for the tracker's own order. A value followed by `*`
  has not been heard for a while.
- **Emergencies** (squawk 7500, 7600, 7700 or a declared state) are drawn in
  red, named on the frame, and kept at the top unless Emergencies first is
  switched off.
- **The map and This one** at the right: the same map the handheld draws,
  and every field of the aircraft under the cursor with its altitude trend.
- **The right button** on a row: its own page, Show on MAP, and Copy for the
  callsign, the address, the position or the whole row as CSV.
- **Keys**: Enter opens the aircraft's page, Ctrl+F finds by callsign,
  address, squawk or EMERGENCY, Ctrl+E saves the table to `/sdcard/adsb` as
  CSV. F, R, O, V, M, H, W, + and - do what they do on the handheld.
