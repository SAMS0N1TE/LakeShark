# Scanning, replay and aircraft tracking

Browse recordings, replay captures and follow aircraft on the T-Display-P4.

## Open a recording from FILES

1. Open **FILES**, browse the SD card and select a supported `.sub` file.
2. Open its preview, then **ACTIONS → REPLAY**. REC opens with the file loaded. Loading does not transmit.
3. Check the destination radio, format, frequency, duration and nominal power.
4. Use **POWER− / POWER+**, then **PLAY ONCE**. On the keyboard, **P** plays once and **+/−** changes power.

RAW OOK files use CC1101. Compatible FSK recordings use SX1262.

![FILES preview in landscape](screenshots/tdp4/development-20260923/files-preview-land.png)

<img src="screenshots/tdp4/development-20260923/files-preview-port.png" width="280" alt="FILES preview with portrait touch controls">

## Replay controls and the moving line

REC has **RECORD**, **REPLAY** and **FILES** tabs. Tap a pulse in the replay preview to see its HIGH/LOW duration. Yellow marks the selected pulse.

A white line with a blue/cyan trail shows playback activity. Read the status line for completion or errors.

![REPLAY loaded and ready in landscape](screenshots/tdp4/development-20260923/replay-land.png)

<img src="screenshots/tdp4/development-20260923/replay-port.png" width="280" alt="REPLAY with large portrait play and power controls">

## Recording sources

Choose from RTL-SDR, CC1101, GPS/GNSS, HackRF, SX1262/LoRa, nRF24, NFC, Wi-Fi and Bluetooth. Select a source to see its available formats.

![RECORD capture view in landscape](screenshots/tdp4/development-20260923/record-land.png)

<img src="screenshots/tdp4/development-20260923/record-port.png" width="280" alt="RECORD capture view in portrait"> <img src="screenshots/tdp4/development-20260923/record-sources-port.png" width="280" alt="Recording source picker with all nine sources">

## ADS-B mini map and remembered home

The aircraft screen combines the traffic list with an offline mini map. **MAP ONLY** gives the map more space; **FULL MAP** opens the map application. **ZOOM+ / ZOOM−** adjusts the view.

**FOLLOW** (F) moves the mini map with the traffic: **FIT ALL** keeps every aircraft with a position in view, **SELECTED** keeps the chosen aircraft centred, **NEAREST** shows home and the closest aircraft, and **OFF** stays on home. With FIT ALL or NEAREST, ZOOM+ / ZOOM− set the view a step closer or wider than the fit. The choice is kept across restarts and is also in OPTIONS > DISPLAY.

Open **SET HOME** and choose a GPS fix, decimal latitude/longitude, a place on the map, or the current map center. Save your home location to reuse it in later sessions. GPS is optional when setting home manually. Offline terrain requires a compatible map archive on the SD card.

The on-screen legend identifies home, aircraft, selected aircraft and stale positions.

![ADS-B mini map](screenshots/tdp4/development-20260923/adsb-land-20261224.png)

<img src="screenshots/tdp4/development-20260923/adsb-port-20261224.png" width="280" alt="ADS-B portrait mini map"> <img src="screenshots/tdp4/development-20260923/adsb-set-home-port-20261224.png" width="280" alt="Four ways to set and remember home">

## Wi-Fi and Bluetooth

Open **RADIOS** and use **ON AT BOOT / OFF AT BOOT** for **WI-FI** and **BLE**. Restart to apply the saved choices. **LINK** manages Wi-Fi networks and shows the Flipper connection.

![Wi-Fi and Bluetooth startup controls](screenshots/tdp4/development-20260923/radios-land.png)

## SUB-GHZ

On **BAND** (2), use **SCAN / N** and choose a band or a range around the current frequency. The chart and the detections it found share the page. **OPTIONS** on BAND has the spectrum style and colour palette.

Tap or drag the red track on the right edge to set the detection threshold at that height; a tap on the chart itself never moves it. Tap a detection or a column of the chart, then choose **LISTEN HERE** (tune READ to it and start WATCH), **TUNE HERE** or **ZOOM IN**. **OPTIONS → On detection** selects NOTHING, BUZZ or BUZZ + LISTEN. **SCAN** again ends the sweep.

![SUB-GHZ scan in landscape](screenshots/tdp4/development-20260923/subghz-scan-land.png)

<img src="screenshots/tdp4/development-20260923/subghz-scan-port.png" width="280" alt="SUB-GHZ scan in portrait">

![SUB-GHZ capture view in landscape](screenshots/tdp4/development-20260923/subghz-land.png)

<img src="screenshots/tdp4/development-20260923/subghz-port.png" width="280" alt="SUB-GHZ capture view in portrait">
