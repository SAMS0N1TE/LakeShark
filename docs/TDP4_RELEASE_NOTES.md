# LakeShark release notes

## 3.7.0

For every T-Display-P4, including AMOLED, TFT, SX1262 and LR2021, and for the first time the M5Stack CoreP4X.

- **M5Stack CoreP4X.** LakeShark runs on the CoreP4X, with pages laid out for its square touch screen. Install it over USB-C from the web flasher. With the Wi-Fi add-on fitted, later versions arrive in UPDATE.

  Known issue on the CoreP4X: with a battery attached, the Wi-Fi add-on can get stuck after a restart and stay off. A restart from the menu does not clear it. Unplug USB, double-click the power button to switch off, wait a few seconds, then click it once to switch on. A permanent fix is in the works.

- **MAP** draws faster, needs less memory and keeps drawing when memory is short. It replays the last hours and measures between two taps.
- **CELL WATCH without a dongle.** An LR2021 board searches ten LTE bands by itself in about two minutes. Every cell it hears is kept with a page of its own, and WARDRIVE can log cells while you drive.
- **A menu from the top.** Swipe down for volume, brightness and shortcuts. HOME's pages turn with a swipe, and a swipe in from the left edge goes back. SETTINGS > SCROLL changes or turns off each one.
- **ROUTINES.** Build rules by tapping, such as a P25 profile that loads when you get home. Twenty are ready to use.
- **DMR** has a page with both time slots, talkgroups and the last calls.
- **ZIGBEE** lists the networks around you on LR2021 boards and takes each frame apart.
- **MIX-RF** has a page for each radio on the T-MixRF keyboard, and all three can work at the same time. The LoRa radio is found at power-on with the keyboard attached.
- **LAKE TV** goes full screen, upright and sideways, and starts with less free memory. The antenna can be changed while it plays.
- **Lighter on storage and memory.** On a full board, clearing storage for new apps takes about a quarter of the time it did. Closed apps give their memory back when it is needed, and an app that finds no room in the storage goes to the SD card.

Also in this version:

- FALLS shows 902 to 928 MHz in one picture on the LR2021.
- P25 holds a call better on a board with a single LR2021.
- RECEIVER: picking a band also sets its mode, so a weather channel tunes at once from any mode.
- CALLS filters your recorded calls and shows their times in local time.
- BAND SURVEY in EXPERIMENTS draws a whole band, with its peaks and a log of what came on the air.
- FREQS puts all your saved frequencies on one ruler.
- SETTINGS, STORE and NOTES have a search.
- GPS, RF SURVEY, RADIOS, LINK, FILES, TILES, TIME MACHINE, PACKS, RTL_TCP, COMPASS, TERMINAL and DIAG have new screens.
- UPDATE asks before it replaces an app in slot 2 and can park it on the SD card. MOVE TO SLOT 1 in MODULES frees the slot by hand.
- Apps write large recordings to the SD card several times faster.
- Sound from an app plays on without gaps when the screen goes dark.

After the update the board fetches its new app parts over Wi-Fi. Leave it connected for about ten minutes.

Thanks to Zenobik for work on DMR and ZIGBEE.

## 3.7.0-rc2

Test build for every T-Display-P4, with either screen and either radio. To get it over Wi-Fi, type `ota url dev` in TERMINAL or on the USB console and open UPDATE (`ota url default` goes back to the stable builds). The Experimental card on terminalbay.com installs it over USB. Settings and Wi-Fi are kept. After a Wi-Fi update the board downloads most apps the first time you open them, so stay connected until the ones you use are in.

New since rc1:

- CELL WATCH searches for LTE cells with the LR2021, so it works with no dongle plugged in. It lists each cell's channel, PCI and level, plus bandwidth and antenna ports on stronger cells. With an RTL-SDR plugged in as well, RADIO picks between the two.
- When an app is in slot 2, UPDATE offers to park it on the SD card and then carries on with the install. Afterwards, MOVE TO SLOT 1 in MODULES frees slot 2 so the app can load again.

## 3.7.0-rc1

New:

- Swiping down from the status bar opens a menu with volume, brightness and shortcuts. HOME's pages turn with a swipe, and a swipe in from the left edge goes back. SETTINGS > SCROLL changes or switches off each of these.
- ROUTINES runs rules you build by tapping, such as a warning when a tracker stays with you, or a P25 profile that loads when you get home. Twenty are ready to use.
- ZIGBEE lists the networks around you and takes each frame apart on LR2021 boards. LORA SNIFF does the same for LoRa packets on either radio.
- MIXRF has four new pages for the CC1101, nRF24 and NFC chips in the keyboard.
- CELL WATCH keeps every LTE cell it has heard, with a page for each one, and WARDRIVE can log cells on a drive.
- GPS, FOX HUNT, RF SURVEY, RADIOS, LINK, MESH, FILES, DIAG, SWEEP, TIME MACHINE and RTL_TCP have new screens, and each of the 14 EXPERIMENTS has a page of its own.
- LAKE TV plays full screen in portrait and landscape.
- F8 turns the keyboard light on and off.
- Store apps can use the map, serve web pages to a phone and read what the board hears around it (app API 2.18).

Better:

- When the keyboard's radios block the LoRa radio at power-on, the board power cycles them and looks again (issue 34).
- The keyboard light goes dark while the CC1101 listens, so 315 and 433 MHz remotes come through again.
- P25 opens on the last profile after a restart and holds up better on a single LR2021.
- MAP, PACKS and TILES give their memory back after you close them, which leaves more room for other apps.
- Apps install much faster on a board that still holds many old versions.

## 3.4.0

Update over Wi-Fi from UPDATE, or install `lakeshark-tdp4-3.4.0.zip` with the web flasher on terminalbay.com. One image runs every T-Display-P4: AMOLED or TFT, SX1262 or LR2021. Settings and Wi-Fi are kept.

New:

- HOME in seven groups with folders, a layout you can change, and a QUICK strip.
- RECEIVER with SSB, CW and AM on every radio.
- DISSECT in the app store: catch a burst, read its bits, edit a message and send it back.
- OPTIONS > LISTEN ON edits each job's frequencies. MESH shows its own frequency.
- WARDRIVE ADS-B runs on any SDR, and WARDRIVE, GPS and FIND follow the miles and mph choice.
- 433.92 MHz tyre sensors in North America.
- Antenna AUTO switch.
- Notes like these pop up on the first boot after an update.
- LakeShark Node for the LilyGO T-Beam 1W2 (ESP32-S3 with LR2021): a radio the P4 drives over Bluetooth for watch, survey, burst census, wardrive help and GPS, with OLED screens. Firmware source in `node/tbeam1w2`; the NODE app for the P4 is in `app-sdk/apps/tbeam_node`.

Better:

- The LR2021 works with the keyboard attached (issue 34). The keyboard's radios are parked at radio start, and the radio bus steps down to 20 MHz the first time a session misreads through the keyboard header, and remembers it.
- A radio session that cannot stop resets the LR2021 right away, so the radio comes back without a reboot.
- GPS set to Off in Settings stays off after a restart (issue 32).
- P25 on the LR2021: the I/Q goes straight to the 48 kHz demodulator, the receive gain steps itself, and the decoder no longer drops data when its queue fills. P25 keys no longer wait on the decoder.
- ACARS falls back to the LR2021 when no dongle is plugged in, and the DMR page hears the LR2021.
- After boot the map's per-state count runs only while its list is open; it used to read the whole card for minutes and slowed P25.
- DIAG: on USB-C while charging, the usb-a port row no longer says there is no 5 V.
- Screen rotation is right in both landscape orientations on the TFT.
- Fixes in PARTY, the picker, SWEEP, LOCKER and SUB-GHZ.

## 3.2.1

Update over Wi-Fi from UPDATE, or install `lakeshark-tdp4-3.2.1.zip` with the web flasher on terminalbay.com.

New:

- The C6 Wi-Fi chip updates itself. A minute after the board starts on Wi-Fi it checks the C6 and installs LakeShark's C6 firmware when it is missing, so WIFI WATCH, TAP and WIFI SURVEY capture frames on every board. A banner shows while it runs and the board restarts when done.
- One shared Bluetooth name file for every app: companies, services, characteristics, MAC makers and vendor UUIDs, over 46,000 names. Add your own, and devices are remembered by name once heard. It updates as a data pack from PACKS.
- WARDRIVE, SWEEP and FIND show those names.
- BLE EXPLORER 2.2: pairing with passkey or number check, link info, your own names, and FLOWS: 34 scripted read and write sequences for lights, printers, sensors and more.
- MESHTASTIC 1.5: a SCAN tab steps through every modem preset and shows which ones people use nearby.
- BUGHUNT 1.4: SDR spectrum strip, TUNE and SNAP, burst timing, and the shared names.
- PACKS: app data packs, installed and refreshed like language packs.

Better:

- MESH no longer freezes the screen when the radio is busy.
- BLE EXPLORER no longer gets stuck on "one GATT request at a time".
- WARDRIVE shows Bluetooth addresses in the right order and keeps MeshCore adverts over longer paths.
- LR2021 live I/Q, RF SURVEY and the waterfall share the chip cleanly; a stalled capture ends on its own.
- Holding the top-right corner for 1.5 s always goes HOME, even in a full-screen app.
- The store waits for a running app to close before updating it.
- WIFI WATCH, TAP and WIFI SURVEY say where to update the C6 when it lacks capture support.

## 3.2.0

Update over Wi-Fi from UPDATE, or install `lakeshark-tdp4-3.2.0.zip` with the web flasher on terminalbay.com. LakeShark Desktop, Studio and the ESP32-P4-NANO stay on 2.22.0.

New:

- WARDRIVE knows what it hears: Flock and other plate readers, Raven gunshot sensors, body cameras, police routers, trackers, drones, card skimmers, hack tools and camera glasses, from public sources. Add your own in /sdcard/wardrive/sigs.txt.
- WARDRIVE HUNT: every target by kind, where it was loudest, devices that move with you, and cars recognised from their hotspot, phone key and tyre sensors together. Each kind can alert with a banner, a buzz only, sound, or not at all.
- WARDRIVE RADIO: the LoRa chip and a USB SDR (RTL-SDR or HackRF) log tyre sensors, weather stations, aircraft and mesh nodes beside Wi-Fi and Bluetooth. They pick their job from where you are, how fast you are going and what they are finding, or pin one yourself.
- WARDRIVE ATLAS: every drive adds to one map of what you have heard. A route you drive again is recognised, with what is new, missing or moved since last time, and coverage for each radio along the road. Old drives can be imported.
- WARDRIVE: when the GPS is weak or gone, access points from earlier drives place you.
- WARDRIVE: each drive is saved in its own folder, and the drive list shows the day, time, length, distance, finds and size of each one.
- PARTY: a new app for LakeShark users together. Share where you are and what you find, ping a place, send small files, and get alerts as a buzz only for a pocket. Set up once with a party code everyone types.
- Pocket lock in every app: hold the top row, or CTRL then L, and the app keeps running while touch is ignored. Tap, then tap UNLOCK.
- HOME base sync: WARDRIVE units share drives over LoRa with a home base board. The Desktop side comes with the next Desktop release.
- Every app has a colour icon.
- Time zone setting with AUTO from GPS, and a 12 or 24 hour clock.
- SUB-GHZ: every page has its own SETTINGS key. READ, RECORD RAW, SEND and ANALYZER each open only their own options.
- SUB-GHZ: ON THE AIR draws the packet as it goes out and as it comes in: preamble, sync word, length, data and CRC in their own colours, filling at the packet's real airtime.
- SUB-GHZ: choose how READ and RECORD listen. An RTL-SDR takes OOK or 2-FSK; an LR2021 takes OOK, 2-FSK RAW or 2-FSK PACKET.
- SUB-GHZ: TX limits in SETTINGS. PROTECTED keeps the +10 dBm limit; UNLOCKED allows up to +22 dBm on the LoRa chip and is kept across a restart.
- Crash reports say where: after a crash, a report now carries the task, the code address and the panic reason.

Better:

- Battery: one steady figure everywhere, and USB, CHG or FULL when plugged in instead of a wrong percentage.
- The clock shows local time, keeps time across a reboot, and GPS sets it when there is no network.
- An idle RTL-SDR or HackRF goes to standby when no app is using it, so it stays cool.
- MUSIC: mic recordings are louder, with a limiter so loud sounds do not clip.
- WARDRIVE: a GPS that is still settling no longer draws false jumps across the map.
- WARDRIVE 3D: nothing sits over the view when a drive ends.
- SWEEP, WARDRIVE and DETECTOR share one list of what devices are, and one "with you" setting.
- RTL-SDR Blog V4 is recognised again, so its HF range works (thanks to jdmills-edu).
- BUGHUNT 1.2: the finder's gauge and dial, AUTO RANGE, distance and direction, SDR and DUAL receivers, and device names.
- PARTY sits in FIELD beside WARDRIVE.
- LR2021 boards read LoRa status only when the radio signals it.
- SUB-GHZ opens at once, and SAVED and RECORD RAW no longer pause while the card is read.
- SUB-GHZ: a 2-FSK recording replays as the decoded packet, bit for bit, so a receiver that checks the CRC acts on it. A raw 2-FSK capture replays on the LR2021.
- SUB-GHZ: STOP stops listening at once, including while a send has paused READ, and the screen no longer freezes when it does.
- SUB-GHZ: READ opens on a radio the board has, and SEND says what it is doing.
- SUB-GHZ: READ's live trace on the SX1262 sits on the noise instead of drawing it as a constant signal.
- SUB-GHZ: RECORD RAW on the LR2021 keeps listening when it is armed during a burst.
- WARDRIVE keeps your KM/H or MPH choice across a restart. Until you pick one, a fix in the US or the UK shows mph.
- WARDRIVE 3D: markers glide to a stronger reading's place and grow in when first heard, and a drive that will not replay says why.
- DETECTOR: in portrait its five keys are two rows of big keys.

Better on LR2021 boards:

- Signal levels use Semtech's measured RSSI calibration, estimated across 104 MHz to 2.74 GHz.

Fixed:

- A rare restart when an app opened for the first time while an SDR was streaming.
- RF LAB no longer freezes the board with a HackRF, and TIME MACHINE gives its memory back a minute after the last receiver stops.
- Many fixes across WARDRIVE, PARTY, the LoRa link and the atlas found in review, including a long-uptime link stall and an atlas that could reset itself after a card hiccup.
- The `wf` console command no longer restarts the board before the waterfall has run.

For developers:

- Native ESP32-P4 game SDK in `app-sdk/native`: the e3d RGB565 3D renderer (MIT, from giltal's ESP32-P4 3D Engine) with textures and lightmaps, a BSP v30 map loader, the TK21 controller and Waveshare P4 audio, microSD and touch drivers, and the `game-firmware` example.
- The app simulator and every SDK test build and pass on Windows.
- `tui cast` sends the screen over Wi-Fi to a PC for recording.
- Each release keeps the ELF of every image it ships (`lakeshark-3.2.0-elf.zip`), and `tools/ls_crash_decode.py` turns a report's crash into functions and lines.

## 3.1.0

Update over Wi-Fi from UPDATE, or install `lakeshark-tdp4-3.1.0.zip` with the web flasher on terminalbay.com. LakeShark Desktop, Studio and the ESP32-P4-NANO stay on 2.22.0.

New:

- WARDRIVE REPLAY: play back any saved drive (R, or OPTIONS > REPLAY A DRIVE) from 1x to 32x, with pause and a seek bar. A three hour drive opens in about 11 seconds.
- WARDRIVE 3D: your drive over the real map, with place names. Turn, tilt and zoom with the keys or drag to pan; FOLLOW stays on the board, CHASE rides behind it, and FIT ALL shows the whole drive. Tap a marker for the network's card and every place it was seen. Zoomed out, finds gather into labelled columns.
- WARDRIVE 3D: HIDE gives the whole screen to the view, and LIGHT MAP switches to a light map. Speed, heading and counts sit on top, and the route is coloured by finds per minute.
- Card apps can use a USB SDR (RTL-SDR or HackRF) and the board's radio at the same time, for BUGHUNT's DUAL hunt.

Better:

- MAP always opens: when memory is short it starts with a lighter map, makes room, and returns to full detail by itself.
- MAP keeps your downloaded map while a pan crosses a coast or the edge of the downloaded area.
- MAP draws zoomed-out views much faster, and far out it keeps them readable: big rivers and main roads, with place names spread across the picture.
- WARDRIVE: the LIST scrolls with a finger, and MAP LAYER shows your drive on the map.
- The boot globe turns smoothly the whole time, with city lights on the night side.
- HOME: the WIFI/BT KIT folder sits in FIELD beside WARDRIVE, and BOOT LOG and MESH LANGUAGES are in SYSTEM.

Better on LR2021 boards:

- RTL-SDR and HackRF dongles work on LR2021 boards with the one firmware.
- LR2021 modules without a TCXO keep their crystal setting, and a learned frequency correction can be set from another board's packets.
- LoRa hears nodes that sit off frequency: up to a third of the channel width either side (41 kHz at 125 kHz), up from about 31 kHz. Nodes on modules without a TCXO now decode.
- LoRa takes the narrow bandwidths 7.8, 10.4, 15.6 and 20.8 kHz, and a long packet at those bandwidths is allowed the time it needs to send.
- DIAG shows the LR2021's own temperature and supply voltage.
- LoRa packet details show each packet's own coding rate.
- The radio checks every answer before using it, and front-end calibration tries again when a strong nearby signal interrupts it.

## 3.0.2

Update over Wi-Fi from UPDATE, or install `lakeshark-tdp4-3.0.2.zip` with the web flasher on terminalbay.com. LakeShark Desktop, Studio and the ESP32-P4-NANO stay on 2.22.0.

Fixed:

- MAP: panning stays on one map. The detailed map and the world tiles no longer swap back and forth while you drag, place names stay put, and the picture no longer redraws after it settles.
- MAP: the edge a pan uncovers fills in with detail directly, without a rough outline first.
- MAP: map files and cells count only where the card's map can draw them, so an old download no longer sends MAP to a blank picture.
- MAP: zoom out all the way to the whole world from a downloaded map; the world map takes over where the download stops.
- Chat and file locker downloads have a size and time limit.

From 3.0.1:

Fixed:

- PACKS: drag the list with a finger to scroll it, and drag the globe to turn it to any place in the world. The new + and - keys on the globe zoom in and out.
- STORE: the list stays where your finger scrolls it.

From 3.0.0:

One firmware for every T-Display P4: the board finds its radio (SX1262 or LR2021) and its screen at boot. TFT boards keep their own image until one has been tested on this one.

New:

- FREQS by location: a frequency database built from public data (FCC licences for P25, DMR, NXDN and public-safety FM, airports, NOAA weather radio, marine channels). Pick the areas you want in PACKS and install them over Wi-Fi, from terminalbay.com, or by copying to the card. In the field, GPS picks among the packs you installed, with no network. Installed packs update themselves on Wi-Fi.
- GPS is on from the first boot, and apps that care about where you are use it.
- World maps: line maps of the whole world in the style of an air-traffic terminal (roads, borders, coastlines, place names), streamed and cached as you move, or downloaded ahead for an area in TILES. LOOK switches DETAILED, DOTS and SIMPLE; GOTO GPS centres on your fix. Panning and zooming move the map with its markers instead of redrawing in bands.
- WARDRIVE: Wi-Fi, Bluetooth and radio sightings with GPS, live views and exports to the card.
- STORE on the board: browse, install and update apps over Wi-Fi.
- LOCKER: send files between the board and terminalbay.com. CHAT: an anonymous chat room for the world, your country or your area. REPORT A BUG: sends the board's report to us from the board.
- Lock screen: a PIN, automatic dimming, and wake on tap. A tap that wakes the screen never presses a button.
- HOME: coloured group tabs; card apps sit in their own group with a mark.
- MUSIC: equaliser and gain, and no more pauses every few seconds.
- The C6 Wi-Fi coprocessor updates from the board, with no cable.
- More room: many built-in apps now live on the board's own storage and come back by themselves after an update.

Fixed:

- The board answers about 11 s after power on (the map's card scan no longer holds the screen up).
- MAP: a large area download can no longer erase the tiles already saved, a damaged map tile can no longer restart the board, and memory is freed when MAP closes.
- P25: ESC leaves the app again. FM: AIRBAND keys say why they are off on an LR2021 board. LABS POCSAG and DRONES Remote ID options are all reachable.
- SWEEP: a saved hunt target no longer silences tracker alerts outside SWEEP.
- The PIN is saved in one piece, and wrong tries are remembered across a restart.
- MUSIC REC works on a card with no music folder. NOTES, COMPASS, FILES, BOOT LOG, METERS and TIME MACHINE fixes.
- Updates over Wi-Fi offer only the image for your board's radio and screen.

Good to know:

- The PIN protects the screen, not the card: anyone with the card or a USB cable can read your files.

Store apps updated alongside this release (they also run on 2.23.x): MESHTASTIC 1.4 (full settings, channel sharing, and a translator for nine languages via MESH LANGUAGES), SUPREME T. 0.9.1, PINBALL 2.1, MESHLING 1.3, DETECTOR 3.1, RF LAB 2.1, BURST SCOPE, IRIDIUM BURSTS and CARRIER LEVEL 1.1.

## 3.0.1

Update over Wi-Fi from UPDATE, or install `lakeshark-tdp4-3.0.1.zip` with the web flasher on terminalbay.com. LakeShark Desktop, Studio and the ESP32-P4-NANO stay on 2.22.0.

Fixed:

- PACKS: drag the list with a finger to scroll it, and drag the globe to turn it to any place in the world. The new + and - keys on the globe zoom in and out.
- STORE: the list stays where your finger scrolls it.

From 3.0.0:

One firmware for every T-Display P4: the board finds its radio (SX1262 or LR2021) and its screen at boot. TFT boards keep their own image until one has been tested on this one.

New:

- FREQS by location: a frequency database built from public data (FCC licences for P25, DMR, NXDN and public-safety FM, airports, NOAA weather radio, marine channels). Pick the areas you want in PACKS and install them over Wi-Fi, from terminalbay.com, or by copying to the card. In the field, GPS picks among the packs you installed, with no network. Installed packs update themselves on Wi-Fi.
- GPS is on from the first boot, and apps that care about where you are use it.
- World maps: line maps of the whole world in the style of an air-traffic terminal (roads, borders, coastlines, place names), streamed and cached as you move, or downloaded ahead for an area in TILES. LOOK switches DETAILED, DOTS and SIMPLE; GOTO GPS centres on your fix. Panning and zooming move the map with its markers instead of redrawing in bands.
- WARDRIVE: Wi-Fi, Bluetooth and radio sightings with GPS, live views and exports to the card.
- STORE on the board: browse, install and update apps over Wi-Fi.
- LOCKER: send files between the board and terminalbay.com. CHAT: an anonymous chat room for the world, your country or your area. REPORT A BUG: sends the board's report to us from the board.
- Lock screen: a PIN, automatic dimming, and wake on tap. A tap that wakes the screen never presses a button.
- HOME: coloured group tabs; card apps sit in their own group with a mark.
- MUSIC: equaliser and gain, and no more pauses every few seconds.
- The C6 Wi-Fi coprocessor updates from the board, with no cable.
- More room: many built-in apps now live on the board's own storage and come back by themselves after an update.

Fixed:

- The board answers about 11 s after power on (the map's card scan no longer holds the screen up).
- MAP: a large area download can no longer erase the tiles already saved, a damaged map tile can no longer restart the board, and memory is freed when MAP closes.
- P25: ESC leaves the app again. FM: AIRBAND keys say why they are off on an LR2021 board. LABS POCSAG and DRONES Remote ID options are all reachable.
- SWEEP: a saved hunt target no longer silences tracker alerts outside SWEEP.
- The PIN is saved in one piece, and wrong tries are remembered across a restart.
- MUSIC REC works on a card with no music folder. NOTES, COMPASS, FILES, BOOT LOG, METERS and TIME MACHINE fixes.
- Updates over Wi-Fi offer only the image for your board's radio and screen.

Good to know:

- The PIN protects the screen, not the card: anyone with the card or a USB cable can read your files.

Store apps updated alongside this release (they also run on 2.23.x): MESHTASTIC 1.4 (full settings, channel sharing, and a translator for nine languages via MESH LANGUAGES), SUPREME T. 0.9.1, PINBALL 2.1, MESHLING 1.3, DETECTOR 3.1, RF LAB 2.1, BURST SCOPE, IRIDIUM BURSTS and CARRIER LEVEL 1.1.

## 3.0.0

One firmware for every T-Display P4: the board finds its radio (SX1262 or LR2021) and its screen at boot. TFT boards keep their own image until one has been tested on this one.

Update over Wi-Fi from UPDATE, or install `lakeshark-tdp4-3.0.0.zip` with the web flasher on terminalbay.com. LakeShark Desktop, Studio and the ESP32-P4-NANO stay on 2.22.0.

New:

- FREQS by location: a frequency database built from public data (FCC licences for P25, DMR, NXDN and public-safety FM, airports, NOAA weather radio, marine channels). Pick the areas you want in PACKS and install them over Wi-Fi, from terminalbay.com, or by copying to the card. In the field, GPS picks among the packs you installed, with no network. Installed packs update themselves on Wi-Fi.
- GPS is on from the first boot, and apps that care about where you are use it.
- World maps: line maps of the whole world in the style of an air-traffic terminal (roads, borders, coastlines, place names), streamed and cached as you move, or downloaded ahead for an area in TILES. LOOK switches DETAILED, DOTS and SIMPLE; GOTO GPS centres on your fix. Panning and zooming move the map with its markers instead of redrawing in bands.
- WARDRIVE: Wi-Fi, Bluetooth and radio sightings with GPS, live views and exports to the card.
- STORE on the board: browse, install and update apps over Wi-Fi.
- LOCKER: send files between the board and terminalbay.com. CHAT: an anonymous chat room for the world, your country or your area. REPORT A BUG: sends the board's report to us from the board.
- Lock screen: a PIN, automatic dimming, and wake on tap. A tap that wakes the screen never presses a button.
- HOME: coloured group tabs; card apps sit in their own group with a mark.
- MUSIC: equaliser and gain, and no more pauses every few seconds.
- The C6 Wi-Fi coprocessor updates from the board, with no cable.
- More room: many built-in apps now live on the board's own storage and come back by themselves after an update.

Fixed:

- The board answers about 11 s after power on (the map's card scan no longer holds the screen up).
- MAP: a large area download can no longer erase the tiles already saved, a damaged map tile can no longer restart the board, and memory is freed when MAP closes.
- P25: ESC leaves the app again. FM: AIRBAND keys say why they are off on an LR2021 board. LABS POCSAG and DRONES Remote ID options are all reachable.
- SWEEP: a saved hunt target no longer silences tracker alerts outside SWEEP.
- The PIN is saved in one piece, and wrong tries are remembered across a restart.
- MUSIC REC works on a card with no music folder. NOTES, COMPASS, FILES, BOOT LOG, METERS and TIME MACHINE fixes.
- Updates over Wi-Fi offer only the image for your board's radio and screen.

Good to know:

- The PIN protects the screen, not the card: anyone with the card or a USB cable can read your files.

Store apps updated alongside this release (they also run on 2.23.x): MESHTASTIC 1.4 (full settings, channel sharing, and a translator for nine languages via MESH LANGUAGES), SUPREME T. 0.9.1, PINBALL 2.1, MESHLING 1.3, DETECTOR 3.1, RF LAB 2.1, BURST SCOPE, IRIDIUM BURSTS and CARRIER LEVEL 1.1.

## 2.23.2

The stable release for the T-Display P4, after 2.21.5. It takes in the 2.23.0 and 2.23.1 test builds (below) plus the work since. Four images (T-Display P4, LR, TFT and NET), the C6 file for Wi-Fi capture, and the card apps, which are also in the LakeShark app store on terminalbay.com.

New apps and app updates (in `lakeshark-apps-2.23.2.zip`, copy to `/sdcard/apps`):

- BUGHUNT 1.1: a receive-only sweep for hidden trackers and bugs. It listens on the LoRa radio (cellular uplink, ISM 315 / 433.92 / 902-924 MHz, the UHF bug band, and 2.4 GHz on an LR2021), on Bluetooth for AirTag, SmartTag, Tile, Chipolo and Google tags, and on Wi-Fi for camera makers' stations and steady video uploads, and says what it thinks each thing is. It takes in BLE WATCH (tag list, "a tag is following you", meter and tone), so BLE WATCH is retired; WIFI/BT KIT lists BUGHUNT in its place. Nothing transmits. The first run picks the region the board last knew it was in.
- MESHTASTIC 1.1: a mesh web of the nodes you hear, chat bubbles, a page per node, and TRANSLATE: Spanish on the mesh arrives in English, offline, in the banner and the list, and can be read aloud. TRANSLATE keeps a history on the card.
- WIFI SURVEY 1.3.0: RECORD, the Wi-Fi and Bluetooth survey recorder that used to live in LINK.

Fixed and changed:

- Sound: leaving MUSIC (or stopping a CALLS replay) while the player was still busy could keep the speaker, and every other sound stayed silent until a reboot. The board now finishes that close on its own a moment later.
- Console `audio` says whether the output is idle (parked: clocks stopped, DAC muted, amplifier off, which is normal) or playing, whether MUSIC holds the speaker, and its drop counts. `audio pa on` on an idle output says the amplifier alone makes no sound; `audio tone` tests the whole chain.
- LR2021: scans no longer fail after about 125 retunes, no -127 dBm readings after an app opens the radio, and MeshCore keeps its turn while a scan runs.
- MAP opens at the view it was left at (else your saved home), a tile too big to hold is drawn coarser instead of losing the whole frame, a single map file draws its lowest zoom, and the mini maps (ADS-B and the rest) follow the saved MAP STYLE and frame themselves.
- Opening a card app or starting Bluetooth from cold no longer risks a crash on a flash write.
- HOME holds up to 96 apps, 48 from the card.
- RF LAB has SPECTRUM; LORA LABS no longer carries its own.
- Console: errors are named instead of UNKNOWN ERROR, `sd cat` takes the same paths as `sd ls`, `map` and `carto status` describe the CartoCore cache, and a crash report names where a stuck core was.

## 2.23.1

Experimental. Everything in 2.23.0, plus the fixes from testing it on the boards. Same four images (T-Display P4, LR, TFT and NET) and the same C6 file.

- WIFI SURVEY no longer freezes while it hops channels with ALLOW LINK DROP on. Retuning happens behind the screen, and the board stops rejoining its network while the survey holds the radio (the Wi-Fi coprocessor refuses to change channel during a join). A retune can still take a few seconds now and then; the screen keeps answering while it does.
- WIFI SURVEY 1.2.0: CHANNELS stays readable with dozens of networks. The plot is much taller, only the strongest networks are named (never on top of each other), yours is highlighted, ZOOM spreads the channels and you drag sideways to pan, and a tap on a channel lists its networks.
- TAP 1.2.0, closer to Wireshark:
  - CAPTURE TO CARD writes long captures to `/sdcard/captures` as ring files (size and count yours), so nothing is lost when the in-memory list fills.
  - FILE > OPEN reads a saved capture back (pcapng or pcap).
  - Wireshark display filters work: `wlan.addr`, `wlan.fc.type_subtype`, `wlan.ssid`, `btle.advertising_address`, `frame.len`, `&&`, `||`, `!`, `contains`, `matches`, `in {..}` and more. A bad filter turns red and says why.
  - Colouring rules, time display (since start, since previous, time of day), marked packets, go to packet, find, and save all, displayed or marked.
  - Statistics: protocol hierarchy, conversations, endpoints, an I/O graph and expert information.
  - Files open cleanly in Wireshark: Bluetooth records carry their real CRC.
  - Menus opened with a finger are finger-sized; from the keyboard they stay compact.
- WIFI WATCH 1.2.0: alerts can go out over the LoRa mesh, to a channel or one node, rate limited with repeats counted (off until you turn it on), and each severity can sound, vibrate, speak or show a banner. Quiet hours and TEST ALERT. Sending on LoRa means it asks for transmit permission once.
- TAP, WIFI WATCH and the other network apps: a tap between rows no longer opens a menu or starts something.

## 2.23.0

Firmware for the T-Display P4 boards, with a fourth image: **LakeShark NET**, for heavy Wi-Fi, Bluetooth and Ethernet work. LakeShark Desktop, Studio and the ESP32-P4-NANO stay on 2.22.0.

New:

- TAP, the packet analyser, on the T-Display: Wi-Fi, Bluetooth advertising, LoRa and the board's decodes in one list, with a protocol tree, hex, filters and statistics, saving pcapng that opens in Wireshark. It says why a source is missing and shows dropped frames.
- Wi-Fi capture needs the coprocessor update attached here. Copy `lakeshark-tdp4-c6-2.23.0.bin` to the card as `lakeshark/c6/ls_c6_net.bin` and run `c6 flash /sdcard/lakeshark/c6/ls_c6_net.bin` on the console. It is the same ESP-Hosted 2.12.9 the board runs now, plus the monitor forwarder; Wi-Fi and Bluetooth work as before. `c6 mon 8` counts the frames it forwards.
- LakeShark NET (`lakeshark-tdp4-net-2.23.0.zip`, AMOLED T-Display P4): larger Wi-Fi, Bluetooth, network and capture buffers (4096 capture slots, up to 1000 forwarded Wi-Fi frames a second), three Bluetooth connections, and wired Ethernet through a USB adapter on the RTL-SDR's port: CDC-ECM adapters, including RTL8152/8153, and RNDIS for Android USB tethering. The RTL-SDR still works. To make room it leaves out MP3/FLAC/Ogg playback; WAV stays. 3D games such as PINBALL run. It updates from its own folder, so UPDATE keeps a NET board on NET.
- New apps for the card: WIFI SURVEY (access points, channels, signal history), WIFI WATCH (deauthentication and beacon floods, evil twins, handshakes), BLE WATCH (AirTag and other Find My tags, Tile, SmartTag and Google tags; warns when one stays with you), LAN SCAN (the hosts on your network and a port scan), NET DIAG (ping, traceroute, DNS, Wake-on-LAN) and THROUGHPUT (an iperf2 client). BLE EXPLORER 2.0 reads a device's whole GATT table and saves it.
- These apps and TAP have finger-sized keys and lists that follow your finger.
- HOME folds them into one WIFI/BT KIT tile in USER once two are installed.
- App SDK 2.8: apps can ping, look up names, read the ARP table and the interface addresses. App SDK 2.7: apps can capture raw Wi-Fi and BLE advertising frames.
- BOOT LOG: this boot's log and the last are saved to the card as `lakeshark/bootlog.txt` and `bootlog-prev.txt`.
- Console: `tui open ID` opens an app by its id; `c6 flash PATH` puts an ESP-Hosted image from the card on the coprocessor.

Fixed:

- Opening an app from the card no longer fails with "not enough memory" after radio apps have run.

Not tested yet: USB Ethernet has been checked against recorded adapter descriptors, not a real adapter, and THROUGHPUT has not been run against a real iperf2 server. Say on an issue which adapters work.

## 2.22.0

This release is for the Windows app (Desktop and Studio) and the ESP32-P4-NANO desktop board.

**T-Display P4 boards: 2.21.3 is the current firmware.** Get it from [2.21.3](https://github.com/SAMS0N1TE/LakeShark/releases/tag/v2.21.3), the web flasher, or UPDATE on the board. Its update files are attached here too so UPDATE's GitHub fallback keeps working.

Fixed:

- A NANO no longer comes up with a black desktop window when memory at boot is tight: the console's memory is set aside from the start of boot.
- Opening an app from the card no longer fails with "not enough memory" after radio apps have run.
- PINS: the console and Ethernet pins can no longer be picked. Saved pins that conflict, or that were saved before a failed start, are not used: the board starts on its defaults and PINS says why.

New:

- BOOT LOG: this boot's log and the last one, saved to the card as `bootlog.txt`, with SAVE TO CARD and SAVE TO PC. Attach it to an issue when a board misbehaves.
- Desktop shortcuts you make, rename, delete and arrange; Recycle Bin; a folder window for the card; Run and Start menu search; Task Manager; window switcher (Ctrl+Tab); windows remember where they were; resize from the edges; desktop gadgets.
- Control Panel: Display, Sound, Mouse and Keyboard, Network, Radios, Date and Time, Power, Storage, Updates, System.
- FREQS on the desktop: bank list, sortable table, details pane, band ruler with live FM and P25 marks, favourites, duplicates, scan list, CHIRP export, drag between banks, undo.
- MESH as a messenger, ADS-B as a sortable aircraft table, P25 with a talkgroup table, JOURNAL with a reading pane. Find, export and a clipboard between apps.
- App SDK 2.7: apps can capture raw Wi-Fi and BLE advertising frames.
- TAP, a packet analyser app: Wi-Fi, BLE, LoRa and the board's decodes; packet list, protocol tree, hex, filters, statistics; saves pcapng that opens in Wireshark.
- Wi-Fi capture on the NANO needs the C5 coprocessor update attached here: copy `lakeshark-nano-c5-2.22.0.bin` to the card and run `c6 flash /sdcard/lakeshark-nano-c5-2.22.0.bin` on the console.
- `c6 mon 8` counts the Wi-Fi frames the coprocessor forwards.

## 2.21.5

- SUB-GHZ is one app: REC is folded into it, and HOME has one SUB-GHZ tile with TIME MACHINE beside it. It opens on five large cards, Flipper style: READ, RECORD RAW, SAVED, FREQUENCY ANALYZER and SETTINGS, each in its own colour, saying how it stands. Every page has BACK, its frequency and one big START/STOP; the radio, TX power, LEARN, the detect threshold, the chart and the pulse inspector are in SETTINGS. FILES' REPLAY opens a capture in SUB-GHZ. CSV recording is in NOTES and the GPS track in GPS, as before.
- READ and RECORD RAW draw a live waveform while they listen: a second of what the radio hears, scrolling across the screen in braille dots, with a remote's burst lit green and its level shown.
- FREQUENCY ANALYZER (was BAND) uses no radio until START, its title names the chart it draws (BARS draws bars), and it no longer paints the band solid red: every frequency is judged against its own noise floor. The SX1262 sweep of 902-928 MHz stops reporting hits that are only the shape of the band.
- The LoRa chip is free when you leave SUB-GHZ: P25, FM, ADS-B, MESH and LORA LABS no longer show "LR2021 IN USE ELSEWHERE" after it, and START on READ is no longer refused with "Mesh would not release the radio".
- Transmit goes out the antenna you select, on the LR2021 and the SX1262. RADIOS > OPTIONS > MMCX1 USE: RX ONLY keeps transmits on the internal antenna if you want that.
- Drag the VOLUME, GAIN and SQUELCH bars on FM and P25, the scanner's bars, and SET's Volume and Brightness: the value follows your finger and is saved when you lift it.
- RADIOS: LORA TURN OFF is instant instead of freezing the screen for a second or more.
- MUSIC: no visual freezes the screen any more (SPECTRO drew at five frames a second), and the tracks are a list you tap.
- FM: WFM has a live signal meter and CARRIER reads PRESENT or none (it read SIG -- and CARRIER -- while a station played), BAND names the band you are tuned to (103.3 MHz is FM bcast, not VHF land), the IQ rate is a real per-second figure, and landscape shows the frequency in big figures.
- FM, P25 and ADS-B set to an RTL-SDR that is not plugged in say so, and FM on the LR2021 board offers NFM on the LR2021 instead.
- LakeShark Desktop and Studio stay on 2.21.4.

## 2.21.4

- LakeShark Studio and lsdk: installing an app on an ESP32-P4-NANO no longer stops with "invalid base64 chunk" or "sequence must be contiguous from zero". The upload keeps two lines in flight, and a line lost on the way starts the upload again one line at a time.
- LakeShark Desktop and Studio 2.21.4 installer, with the 2.21 desktop and Studio changes; the desktop app offers it as an update.
- ESP32-P4-NANO desktop firmware 2.21.4, built from 2.21.3. The T-Display boards stay on 2.21.3.

## 2.21.3

- FREQS, the frequency library: banks of frequencies on the card (CSV, plus CHIRP, gqrx and SDR++ imports), filters by band, group, NEAR (by GPS) and FIND, and TUNE straight into FM, P25, SUB-GHZ or LORA LABS in the right mode. SAVE TO FREQS from FM, SUB-GHZ, P25, LORA LABS and CELL WATCH. Ships with 566 sourced frequencies for Argentina.
- Lists scroll under a finger: drag FREQS, every OPTIONS list and picker, FILES, JOURNAL, NOTES, MESH, SUB-GHZ, ADS-B, DIGI, TIME MACHINE and the terminal. Dragging moves the list, not your selection, and lifting your finger never picks a row by accident.
- Waterfall ZOOM is a real zoom on FM: 2x to 32x around the mark, computed from the radio's own signal so close stations separate (32x is 8 kHz wide). TUNE MARK works on HF too.
- FALLS: the keys over the waterfall are smaller, so the waterfall gets more of the screen.
- SUB-GHZ is three places, WATCH, READ and BAND: LEARN and RECORD work right on READ, BAND draws a waterfall with a DETECT gate you drag or tap, and LISTEN HERE hands a detection to READ. On the LR2021, FSK WATCH and LEARN work from one burst. SEND is one press with one power setting. SAVED shows the newest 48 files. WATCH is ready seconds after boot.
- P25 trunk following: OPTIONS shows why a grant was not followed, stays on the voice channel briefly after an over so replies are heard, and keeps each system's talkgroup list and auto-follow to that system, so a profile for one system no longer silences another.
- MESHTASTIC app: hear and talk to Meshtastic nodes on the LoRa radio, nodes on MAP, and Meshtastic as the primary mesh (MESH > OPTIONS > RADIO, until restart).
- The LoRa chip changes hands reliably: MESH gets it back from background receivers and restores its settings, and apps no longer leave it held when you move on.
- RADIOS: STOP switches off whatever app is using a radio (STOP FM, STOP SUB-GHZ) instead of pausing it under the app; BLE and Wi-Fi boot switches.
- ADS-B: emergencies show on the list, and the list sorts by nearest or lowest.
- CELL WATCH: band 28, START with no GPS fix surveys where you are, and every band row goes out on the mesh.
- Bigger, simpler screens: LINK, NOTES, DIGI, LORA LABS, MIX-RF, RF SURVEY and EXPERIMENTS use big keys with the rest in OPTIONS; MUSIC has one VIEW key for its ten views; DIAG and TILES show chips under the title.
- SETTINGS: Vibrate is the one vibration switch for taps, alerts and detections, and alert sound and vibrate settings survive a reboot. Drones background watch and scan tuning settings stick.
- FM: RDS station name and type stop flashing.
- LR2021: Mode S no longer floods the console with "chip errors 0x0000" (#22).

## 2.21.2

- MAP: street-level zooms are clean and sharp. Hill shading now fades out past zoom 13, so city streets no longer sit on large smeared patches. Wider views keep their shading exactly as before.

## 2.21.1

- FM and REC work again with an RTL-SDR Blog V4: sound and spectrum are back. Newer V4s also switch their HF upconverter in and out on a band change.
- P25 GPS sites: getting a state pack or refreshing the list no longer restarts the board.
- P25 in portrait with an RTL-SDR: the big frequency stays big once talkgroups are heard.

## 2.21.0

- DOPPLER RADAR (EXPERIMENTS): the SX1262 board lights the room with a low-power tone and the LR2021 board sees what moves: an ASCII Doppler waterfall, the strongest echo with its speed and direction, a motion level, and how far apart the two boards' crystals are. Run it on both boards at the same FREQ. It finds the tone anywhere in the 125 kHz the LR2021 hears, so a crystal-only LR2021 module tens of ppm off still locks on the right frequency, and with no tone running it keeps searching instead of drawing motion that is not there.
- Transmitter protection counts heat and duty by energy: time on air at low power is charged as its share of the radio's full power, so a quiet tone can run for minutes. Full-power limits are unchanged. DOPPLER RADAR's TX LIMIT NONE is the plain ten-minute tone.
- UAT 978 (LR2021): listens for aircraft all the time instead of half the time, and long frames are no longer cut short. Every frame is read as a full 48 bytes and decoded as basic or long, so a source sending only long frames decodes them all (#13). OPTIONS > LISTEN DOWN + UPLINK brings back the ground uplink windows. The console now says which check a failed packet missed when it counts a radio error.
- FREQ OFFSET (EXPERIMENTS): the frequency offset tool for LR2021 boards. Start it on the SX1262 board (it sends a tone from its TCXO) and on the LR2021 board, same FREQ: after 5 s it shows the LR2021's error in ppm. On a crystal module, APPLY AS LRFCORR saves it as `lora lrfcorr`. `exp offset start [915|903|433|<MHz>] [apply]` on the console.
- LR2021: `lora lrfcorr` and the other `lora lr...` console commands no longer crash the board with a stack overflow.
- SETTINGS: volume and brightness as big bar sliders like the radio screens (tap a bar to set the level, drag, or use - and +), mute, lock and rotate up top, then six colour-coded pages (DISPLAY, SOUND, POWER, RADIO, NETWORK, SYSTEM), each with a live panel of what it controls.
- POWER modes: FULL, SAVER (half brightness, dims at 30 s, 15 fps) and WATCH. WATCH turns the screen off after 20 s and keeps only what you pick running: everything, the mesh, P25 or a GPS track. A touch brings the rest back. `power` on the console.
- The POWER page shows battery, current draw and the last hour of current, so you can see what a mode saves.
- The GPS rests in standby whenever nothing is reading it, about 23 mA less on every board.
- MUSIC: the seek bar spans the player and is easy to hit in portrait; all ten views are full-size tabs; SPECTRO and MELODIC are redrawn, with MELODIC a piano roll that follows the tune; the keys fill the width.
- More free memory for the RTL-SDR, USB and the radios, and more room for the task that keeps the RTL-SDR running.
- OPTIONS lists show on and off in colour.
- MAP says why when it can only draw outlines.

## 2.20.2

- Keyboard: Shift types capitals and Fn types the symbols printed on the keycaps, held or tapped (#20).
- The simulator builds on Linux, so the Linux install script works.

## 2.20.1

- FM SPECTRUM: the waterfall no longer wipes itself when the FM stream restarts; AUTO keeps the FM or P25 view through the restart instead of falling to the LoRa view for a moment.
- LR: the SPECTRUM view no longer freezes for 0.4 s, with an audio drop, whenever its picture changes. The LR2021's buffer is now read by the processor instead of by DMA (`lora lrdma on` goes back to DMA).
- Screen recordings (`tools/ls_record.py`) show the pixel waterfall again, SMOOTH included. Use the 2.20.1 recorder with 2.20.1 firmware.

## 2.20.0

LakeShark Desktop:

- Every LakeShark app in windows on your PC, run by a Waveshare ESP32-P4-NANO-DB over one USB cable: windows, taskbar, Start menu, wallpapers and Display Properties, all drawn in characters.
- LakeShark.exe opens it; nothing else to install. It checks once a day for a new version and updates in one click.
- Focused mode (Ctrl+F11): one app or game alone at twice the frame rate. F11 leaves it.
- One theme for everything: the window colours and every app follow the same choice.
- MAP pans and zooms without stalls; MUSIC plays without hitches; FILES opens tracks in MUSIC and maps in MAP.
- Held keys and held, moving presses reach apps the way they do on the board.

Make your own apps (App SDK 2.6):

- LakeShark Studio: write an app, build it, run it in the simulator and put it on the board from one window. `lsdk new`, `lsdk sim` and `lsdk install --open` from any terminal.
- Publish to the community store from Studio or `lsdk publish`.
- Apps can receive packets, OOK and RSSI, scan channels, capture and replay, and attach the firmware's decoders.
- Wi-Fi, HTTPS, TCP/UDP, time sync, an audio mixer, the microphone and WAV playback.
- Input from HID keyboards, mice, gamepads and multi-touch; GPS sky view, motion and raw sensors, tracks and waypoints.
- Games: PNG and mesh assets, sprites, tile maps, collision, particles and tracker music, with arcade 2D and 3D flight templates.
- Notifications with actions, a file picker, streaming files, and topics between apps.
- Several app services can stay resident, each with its own resources and budget, and run custom DSP on a worker.

LR2021 radio does the work itself:

- The LR2021 has a small CPU of its own. LakeShark now runs programs on it, from Alex Beal's [lr2021-re](https://github.com/beala/lr2021-re).
- FALLS on the LR: the radio captures, runs the FFT and works out the spectrum itself. Each row averages about 13 of its FFTs over 250 kHz (BAND shows LR CHIP 250k), and the ESP32-P4 just draws.
- Wide LR sweeps (US915, 433, full range) run on the radio too: rows about 20% faster, with the ESP32-P4 resting instead of timing every retune.
- `lora lrscan`: one LR2021 listens to up to 32 LoRa channels at once, hopping with channel activity detection and stopping on the first real packet.
- FM and the other receivers on the LR now take a 1 MHz slice of the band, and the radio narrows it to your channel itself. The handheld no longer filters it, so the LR runs FM lighter than ever (core load 51%/30%, against 73%/31% before), and the radio's own centre spike stays outside the channel.
- ON-CHIP in LR FRONT END turns this on and off, and is saved. P25 keeps its own capture either way.

Waterfalls:

- DETAIL draws smooth: rows glide in at the radio's own pace, and colours ramp continuously instead of in steps.
- On the desktop, waterfalls update every 30 ms instead of every 100 ms.

All boards:

- LR2021: instantaneous RSSI reads to the half dB again; it lost the half dB on every reading before.
- LR2021 modules without a TCXO (Waveshare Core2021) get a frequency correction: `lora lrfcorr` or `lora port ... fcorr=PPM` (thanks zenobik).
- Boot no longer sweeps the header pins looking for a wired Flipper head.
- T-Display: the screen task has more stack, so ADS-B opens and stays up.
- Transmit and replay are limited by power, duty and heat protection that keeps the radio safe. There are no band exclusions inside each radio's tuning ranges: what you transmit, and where, is up to you.
- ESP32-P4-NANO: the serial console and SSH start at boot again; the app SDK had left them too little internal memory.

Known issues:

- Desktop mode needs the NANO; T-Display boards get the app changes only.
- On the T-Display, apps cannot yet act as a Bluetooth peripheral or HID device, transmit on a HackRF, run worker DSP, use the NFC service or mDNS: those need room the T-Display does not have. The NANO has them.
- Over USB a full-screen map picture takes a few seconds to arrive; smaller windows are quicker.
- Bluetooth keyboards on the desktop are untested outside the bench.

## 2.19.3

- MAP: roads and rivers draw as continuous lines. Where two lines met in one character cell, one used to wipe the other.
- MAP: zoomed out over downloaded states, the map draws in full instead of falling back to broken dashes. It now keeps more memory for the picture.
- MAP: at zoom 7 and below, land over the downloaded states no longer shows as black squares.

New in 2.19 (from 2.19.0):

- HOME: related apps fold into folder tiles. LABS holds LORA LABS, EXPERIMENTS, MIX-RF and METERS; REC holds TIME MACHINE; MAP holds TILES; COMPASS holds FOX HUNT and RF SURVEY; DIAG holds TERMINAL.
- TIME MACHINE: the board keeps the last stretch of what the radio heard. WHAT WAS THAT? replays it through the decoders, and clips save to the SD card for REC.
- DIGI: FT8, FT4 and WSPR, decoded from SDR or HF SSB audio.
- HF on the RTL-SDR and HackRF: direct sampling, AM, SAM, USB, LSB and CW with a passband scope and a band picker.
- FM: WFM stereo with RDS, an airband and CB channel scanner, SSTV pictures, and NOAA weather channels in SAME.
- METERS: utility meters heard off the air, on an SDR or the LR2021.
- RF SURVEY and FOX HUNT: walk an area for a heat map, or take bearings to a transmitter; both show on MAP.
- RF LAB: front end controls for every SDR app (bias-T, PPM per dongle, AGC, HackRF amp and gains).
- SUB-GHZ: rtl_433 decoders on every WATCH capture.
- P25 CALLS: a live call card, the busiest talkgroups and the call history.
- LakeShark LR: an LR FRONT END option picks narrow or wide I/Q for P25, FM and the pager lab. Narrow is the default.
- Apps: DETECTOR, RF LAB, BURST SCOPE, CARRIER LEVEL and IRIDIUM BURSTS run from the SD card.
- App SDK 2.x: radio sessions, receiver audio, decoded events and the board's controls for native apps.
- Updates: a board that reaches neither update server tries the newest GitHub release.
- FM keeps its frequency, gain and mode across a reboot.
- LakeShark LR: P25 finds the LR2021 again after the mesh has stopped.
- MAP: failed map downloads back off up to 15 minutes instead of retrying every 5 seconds, and a missing file stops until REFRESH.
- FOX HUNT no longer crashes on opening.

## 2.19.2

- TILES: map downloads are about three times faster on the bench boards: one connection for a whole cell, larger reads, and no state count while a file comes in.
- TILES: a state download no longer stops for good when the server's maps have changed under it; the board loads the new catalog and carries on.
- TILES: a stopped download says WAITING and why, instead of DOWNLOADING with no data, and no longer keeps the processor busy while it waits.

## 2.19.1

- TILES: a new front page shows what is downloading: the region and percent as a dot-matrix sign, a meter, every cell of the job, and a live speed trace with time left.
- TILES: UPDATE ALL fetches every state with newer maps, one after another.
- TILES: GET MAPS no longer flickers, and the lists hold steady while maps download.
- TILES: a board still set to the old map server says so, and one tap moves it to the live one.
- TILES: the state list is ready in about a minute after boot instead of three.
- TILES: UPDATE ALL no longer makes the screen flash blue every few seconds while it works through the states.
- MAP: the download strip names the state and opens TILES, and the map holds still while a download runs.
- MAP: a state whose maps the server has updated keeps drawing its roads until you press UPDATE, and still counts as on the card.
- MAP: the centre cross is drawn over the map without a black box.
- MAP: where the card has no tiles, MAP shows the world's outlines on a lat/lon grid with your downloaded regions in colour, so you can pan and zoom your way to them.
- Updates: TFT boards get their own update channel. A TFT board on 2.19.0 or older still follows the AMOLED channel, so do not update it over Wi-Fi: install the TFT package over USB once, and from then on it updates on its own channel.
- Store: PINBALL, MESHLING and SUPREME T. (the space game) stay in the store.

## 2.19.0

- HOME: related apps fold into folder tiles. LABS holds LORA LABS, EXPERIMENTS, MIX-RF and METERS; REC holds TIME MACHINE; MAP holds TILES; COMPASS holds FOX HUNT and RF SURVEY; DIAG holds TERMINAL.
- TIME MACHINE: the board keeps the last stretch of what the radio heard. WHAT WAS THAT? replays it through the decoders, and clips save to the SD card for REC.
- DIGI: FT8, FT4 and WSPR, decoded from SDR or HF SSB audio.
- HF on the RTL-SDR and HackRF: direct sampling, AM, SAM, USB, LSB and CW with a passband scope and a band picker.
- FM: WFM stereo with RDS, an airband and CB channel scanner, SSTV pictures, and NOAA weather channels in SAME.
- METERS: utility meters heard off the air, on an SDR or the LR2021.
- RF SURVEY and FOX HUNT: walk an area for a heat map, or take bearings to a transmitter; both show on MAP.
- RF LAB: front end controls for every SDR app (bias-T, PPM per dongle, AGC, HackRF amp and gains).
- SUB-GHZ: rtl_433 decoders on every WATCH capture.
- P25 CALLS: a live call card, the busiest talkgroups and the call history.
- LakeShark LR: an LR FRONT END option picks narrow or wide I/Q for P25, FM and the pager lab. Narrow is the default.
- LakeShark LR: P25 finds the LR2021 again after the mesh has stopped.
- Apps: DETECTOR, RF LAB, BURST SCOPE, CARRIER LEVEL and IRIDIUM BURSTS run from the SD card.
- App SDK 2.x: radio sessions, receiver audio, decoded events and the board's controls for native apps.
- Apps: the demo games leave the store. DICE stays as the example game.
- Updates: a board that reaches neither update server tries the newest GitHub release.
- MAP: failed map downloads back off up to 15 minutes instead of retrying every 5 seconds, and a missing file stops until REFRESH.
- FM keeps its frequency, gain and mode across a reboot.
- FOX HUNT no longer crashes on opening.

## 2.18.0

- Apps: games and tools that run from the SD card, each with its own tile under USER on HOME.
- App store: terminalbay.com installs, updates and removes apps over USB with one click.
- Store apps are signed. An app from anywhere else asks once before it opens, and one that stopped the board asks again.
- LakeShark hub: the board's screen live in the browser, the SD card as a file manager, and the console.
- App SDK: write apps in C. SNAKE and DICE come as examples.
- MAP picture view: three times lighter when the map is still, and a new picture after a pan arrives in under half the time.
- 3D for apps: a dot engine with meshes, terrain, shadows, fog and cameras. ORBIT and DICE 3D show it off.
- More example apps: PINBALL and MESHLING, with colour icons on HOME.
- CARRIER: an early access space game. Trade, fight and explore a galaxy where live ADS-B aircraft fly as ships. Still in progress.
- The board's screen in a phone browser, served by the board at lakeshark.local.
- LINK: a REMOTE page for using the board from a phone or a PC.
- Desktop: one click opens LakeShark in its own window on your computer, with mouse drag, held keys and a settings panel for sound, voice, mesh and screen.
- ESP32-P4-NANO: works as a desktop computer, the window sets its screen size, and MAP and TILES run on it with map downloads.
- MESH: hashtag channels, plus `mesh chan` and `mesh send` on the console.
- App installs from a computer are about four times faster.
- New icons for LORA LABS and DETECTOR.

## 2.17.1

- FILES: WAV recordings play with a tap, including P25 calls.
- FILES: ACTIONS has PLAY, COPY TO MUSIC and MOVE TO MUSIC.
- MUSIC: FM and P25 receive again after leaving MUSIC, without a reboot.

From 2.17.0:

- Terminal: the whole interface in a terminal on your computer. Over USB with `lsterm.py`, or over Wi-Fi with `term net on` and a password (plain telnet works too).
- lsterm: the screen in a frame with a side panel. CONTROL for snapshots, recordings, screen off, mute, volume, brightness, theme and rotate. CONSOLE with completion and history. FILES for the SD card. HELP for the open app.
- ESP32-P4-NANO: runs the full interface with no display attached; the terminal is its screen. `panel term 160x40` sets its size.
- Boot: the Terminal Bay globe from the first second, with a progress line that follows each startup stage. The home screen arrives sooner.
- Boot: a new radio chirp at power on.
- MAP: a full colour picture view with shaded relief, rivers, lakes and place names.
- MAP: HIDE next to SELECT clears the screen for the map; SHOW brings the controls back.
- MAP: opens the most detailed map under you and stays where you put it when you pan or zoom.
- TILES: download whole states from a globe.
- Scanner: one tap starts FM and P25 scanning, with LIST, BAND and GPS lanes.
- P25: GPS sites follow you to the nearest site.
- DRONES: a receive-only early warning app.
- Ukrainian interface.
- Notification sounds: RADIO KEY, ROGER and CHIRP, chosen in Settings > Sound.
- Hotspot: each board has its own password, shown in Settings > Device > Hotspot.
- COMPASS: the heading follows the edge that is up on screen.
- SWEEP: SELECT DEVICE steps through devices and names each one.
- Smaller firmware, with more room for apps.

## 2.17.0

- Terminal: the whole interface in a terminal on your computer. Over USB with `lsterm.py`, or over Wi-Fi with `term net on` and a password (plain telnet works too).
- lsterm: the screen in a frame with a side panel. CONTROL for snapshots, recordings, screen off, mute, volume, brightness, theme and rotate. CONSOLE with completion and history. FILES for the SD card. HELP for the open app.
- ESP32-P4-NANO: runs the full interface with no display attached; the terminal is its screen. `panel term 160x40` sets its size.
- Boot: the Terminal Bay globe from the first second, with a progress line that follows each startup stage. The home screen arrives sooner.
- Boot: a new radio chirp at power on.
- MAP: a full colour picture view with shaded relief, rivers, lakes and place names.
- MAP: HIDE next to SELECT clears the screen for the map; SHOW brings the controls back.
- MAP: opens the most detailed map under you and stays where you put it when you pan or zoom.
- TILES: download whole states from a globe.
- Scanner: one tap starts FM and P25 scanning, with LIST, BAND and GPS lanes.
- P25: GPS sites follow you to the nearest site.
- DRONES: a receive-only early warning app.
- Ukrainian interface.
- Notification sounds: RADIO KEY, ROGER and CHIRP, chosen in Settings > Sound.
- Hotspot: each board has its own password, shown in Settings > Device > Hotspot.
- COMPASS: the heading follows the edge that is up on screen.
- SWEEP: SELECT DEVICE steps through devices and names each one.
- Smaller firmware, with more room for apps.

## 2.16.4

- FM and P25: tapping a volume, gain or squelch bar sets the value where you tap again, instead of opening a number pad. Tap the number for exact entry.
- P25 scanner: the volume bar sets the volume.
- P25: the TUNE card from FM. Step up and down, seek to the next P25 signal with << >>, and NEXT, SKIP, HOLD and STOP while scanning. P25 keeps its own step.

## 2.16.3

- FM: a TUNE card on the main screen steps up and down by the saved step, and << >> seek to the next signal from the current frequency (keys `,` and `.`).
- FM: while a scan or seek runs, the TUNE card shows NEXT, SKIP, HOLD and STOP. SKIP passes a channel for the rest of the session.
- FM on the LR2021: band scan, channel scan and seek now stop on signals.
- Squelch: 0% is fully open and low settings let noise through, like other receivers. 30% and up behave as before.
- Scanner: listens longer on each channel, so short transmissions are caught.
- Waterfall: TUNE MARK works while the frequency is locked, and the lock moves to the new frequency. Marks land on a 1.25 kHz grid, and a refused mark says why.
- P25 uses the FM display: big digits, typed entry over ghost digits, signal trace and peak hold, with the same volume and gain cards.
- GPS: the L76K's NMEA sentences are set at startup, so satellites show even after other firmware changed them. `gps reset` and GPS > OPTIONS > Reset receiver to factory restore the module.
- LR2021 on the header: the older T-LR2021 V0.2 module now works. Its RF switch on DIO5 no longer stops the radio from starting.
- `lora port header v02` sets the CON1 pins and the V0.2 switch table in one word.
- Settings > Device > LoRa module switches between the V0.3/V1.0 and V0.2 modules.
- The LoRa port is saved and read back before the board says it is saved. `lora port` shows how full the settings store is.
- `lora port` notes that the TCXO voltage has no effect on LilyGO's T-LR2021 modules.

## 2.16.2

- LoRa on the feature header: Settings > Device > LoRa radio now switches to an LR2021 module on the CON1 header, with no console needed.
- `lora port header con1` sets the CON1 wiring in one word: chip select IO36, BUSY IO33, reset IO27, interrupt IO25 on DIO11, and the onboard module's RF switch table and TCXO.
- The LoRa radio setting always picks real header pins, so a header module is used instead of the onboard radio. The boot log and `lora port` show which pins are in use.
- LakeShark LR gives a slow-starting LR2021 several tries before giving up, and its message names the pins it tried.

## 2.16.1

- A stalled screen recovers by itself: the board records which task held it and restarts within a minute.
- HOME stays responsive while SWEEP reads its rules from the SD card.

## 2.16.0

- LR2021: every LR app receives from 104 to 2740 MHz, well past the chip's datasheet bands. Transmit stays at 150 MHz and up.
- LR2021: pagers (POCSAG and FLEX), APRS, SAME weather alerts, ACARS and AM airband from its own I/Q, with no SDR.
- LR2021 I/Q gain follows the signal (`lora lrgain auto`, the default): 9 to 18 dB more signal to noise than the chip's AGC on medium and strong signals.
- REC decodes 2-FSK packets from every I/Q capture and every FSK capture: rate, sync word, payload and a CRC check, with nothing set in advance.
- LR433 adds 433 PKT and 915 PKT sessions for CC1101, RFM69 and Si443x style packets, and OFFSET for a transmitter that sits off its band's usual frequency.
- ACARS on an RTL-SDR reads the AM envelope through a proper channel filter: 18 of 18 test bursts decode, up from 3.
- LoRa on the feature header (experimental): an external LR2021 module with its own chip select, BUSY, reset, interrupt DIO, TCXO supply and RF switch table, set with `lora port` and switched in Settings > Device > LoRa radio. Header pins the keyboard uses turn the keyboard off while it is in use.
- LakeShark LR (experimental): a build for LR2021 boards only, without USB host, RTL-SDR, HackRF or SX1262 support, which frees about 250 KB of flash and 34 KB of internal RAM. Install it over USB; it does not update over Wi-Fi yet.
- RADIO lists a dongle once it has been plugged in this boot, and the keyboard's radios once the keyboard has been on.
- An empty USB port is left alone at boot: no power cycling and no replug warning.
- Flipper link: while the receiver is parked the head shows no mode as live.
- Console: `lora lrprobe`, `lora lrble` and `lora sxprobe`, receive-only probes of the LR2021 and SX1262 at any frequency. `rec arm` says when there is no SDR to record from.

## 2.15.0

- DETECTOR watches aircraft: rules over the ADS-B table, with emergency squawks and emergency status on by default. The AIRCRAFT view lists what matched.
- ADS-B decodes emergency status and marks squawk and emergency in the aircraft table.
- DETECTOR notices use the standard banner, and long notices scroll instead of being cut off.
- CELL (experimental): LTE band table, a cell table with power and MIB, and dongle clock correction from the cells it finds.
- CATCH watches only the channels you choose.
- ANTENNA: one tap selects MMCX1. MMCX1 is receive-only by default; transmit stays on the internal antenna.
- MAP: drag to pan, and a followed target stays on screen. Saved mark names show in landscape with the touch keys up.
- SPEECH: more even voice loudness on the board speaker.
- Flipper link: the head is told which receiver each mode uses, and can read MeshCore channels, direct messages and DETECTOR alerts, send messages and arm transmit.
- MeshCore: malformed encrypted packets are rejected instead of overrunning a buffer (upstream fix).
- The title bar no longer shows black boxes at its ends while switching screens.
- A UI that stops drawing is reported, and the board restarts with a core dump instead of staying frozen.

## 2.14.0

- DETECTOR: a new app that watches BLE Remote ID and SWEEP in the background and raises a notice when a rule matches. Built-in rules are used when the card has no rules file. The optional log on the card is off by default and stores no MAC addresses or locations.
- SURVEY under LINK: Wi-Fi war driving that writes WiGLE CSV files, estimates access point positions and shows a live dashboard.
- MAP: add, move and delete markers by touch, draw routes, and share markers with other nodes over MeshCore.
- REC on the LR2021: record I/Q at 125 kS/s and replay it. OOK captures are rebuilt from their edges; FSK and other signals replay as I/Q.
- COMPASS (still experimental): a steadier heading when the device is still, tilt from the viewing direction, and a warning when the magnetic field is disturbed.
- MeshCore listening uses about half the CPU it did, and the UI stays smoother while it runs.
- Meters and graphs in DETECTOR, SURVEY and SWEEP draw in ASCII and braille.
- UPDATE > C6 FIRMWARE installs a C6 co-processor image from the card. The `c6` console command adds `update` and `status`.
- The `perf` console command reports UI frame time, frame rate and input latency. `tui touch` lists recent touches and whether each one counted as a tap.
- [APP_FRAMEWORK.md](../bench/APP_FRAMEWORK.md) explains how to write an app, with an example app that is off by default.

## 2.13.2

- Opening animations finish within a 250 ms decoration budget. Navigation and OPTIONS presses cancel the animation and proceed immediately.
- RADIOS stays responsive during continuous LR2021 IQ reception. Reading transmit status no longer waits for the capture session to release the radio.
- LR2021 P25 reception now always uses raw IQ. The retired P25 FSK receiver and classifier models are excluded from firmware; FSK used by other apps remains available.
- Older saved P25 FSK selections use IQ automatically. The former LR control-channel/RTL voice split option falls back to RTL reception.
- LR IQ stays on C4FM. Its OPTIONS menu no longer exposes incompatible demodulation modes or ineffective FSK gain/path controls; SDR demodulation and gain settings remain available.
- Select the antenna connected to the board under RADIOS > ANTENNA. MMCX1 must be selected to use that external connector.

## 2.13.1

- REC and SUB-GHZ share one layout: RADIO, the page's controls and OPTIONS on filled keys across the top, and READ, SCAN, SAVED, RAW, LEARN and CATCH tabs along the bottom.
- One RADIO choice drives the whole app. Every setting is under OPTIONS.
- The LR2021 now reads OOK remotes from its I/Q stream, and sends OOK captures and OOK .sub files. FSK packet receive is under OPTIONS > LR2021 receive.
- SCAN on the LR2021 shows a live I/Q waterfall and sweeps without freezing the screen.
- Retuning or changing capture settings during a sweep asks to stop the sweep first.
- P25 now matches the FM VFO: VFO, WATERFALL and SCANNER tabs on every view, so the way back from the waterfall is one tap.
- P25 volume and gain are tall cards with large minus and plus keys that fill the screen down to the tabs.
- P25 uses the same inline frequency keypad as FM, opened from a full-size KEYBOARD key in the bottom-right corner.
- The scanner's MORE button is now BACK.
- Scanner status and waterfall zoom use less CPU per frame.
- FM and P25 view changes preserve active stored-channel scans; explicit tuning, mode changes and starting a sweep stop the scan. Unsupported saved channels are skipped when the selected LR2021 cannot receive them.
- Scanner controls add filled radio-style cards, direct level-bar adjustment, separate numeric entry, larger step targets, and accessible squelch and settings.
- FM, P25 and sweep waterfalls share a session-local 1x/2x/4x display zoom. Waterfall updates avoid redundant FFT windows and pixel renders.
- ASCII opening animations advance with presented frames, so they do not skip ahead or end early when rendering falls behind.

## 2.13.0

- Listen to analog narrowband FM through the onboard LR2021, with live I/Q waterfalls and quicker FM/P25 screen switches.
- FM VFO feels like a handheld radio: a large frequency display, animated VFD-style signal lines, and filled touch controls for volume, gain, and squelch. KEYBOARD replaces the lower controls with an inline frequency keypad; CONTROLS switches back. Spectrum combines the receiver panel with the detailed signal plot.
- LR2021 waveform playback preserves amplitude and phase for short custom radio bursts. Upload once and replay through the console; P25 and amplitude-coded examples are included in the [waveform guide](LR2021_IQ_TX.md).
- Waveform uploads use PSRAM only while loaded, leaving the receiver's internal RAM available. Abort releases the buffer.
- Memory diagnostics keep their quick summaries during LR2021 IQ reception and defer task-stack scans until the radio is idle. This avoids interrupting reception while inspecting memory.
- Stopping or changing the receiver through the UI cancels an in-progress waveform burst and restores the radio through the normal cleanup path.

## 2.12.0

- P25 on the LR2021 board: a raw I/Q receive path. The LR2021 streams 125 kS/s complex samples continuously and LakeShark demodulates C4FM from them. Choose it in P25 OPTIONS > LR2021 receive path > Raw I/Q (experimental). Phase 1 only; FSK stays the default.
- The P25 screen shows the I/Q stream state, block counts and any measured gaps. Lost samples are counted, never hidden.
- ADS-B dual band (experimental): the LR2021 takes 1090 MHz while the RTL takes UAT on 978 MHz, merged into one list and map. UAT weather text is under OPTIONS.
- P25 split (experimental): the LR2021 holds the trunked control channel while the RTL follows each call, and falls back to RTL only if control is lost.
- CATCH in REC (experimental): the RTL watches a 2.4 MHz slice and the LR2021 jumps to each burst to decode it.
- Waterfalls in FALLS, FM, P25, SUB-GHZ and user apps draw in pixels at about 40 ms a frame. DETAIL > ascii keeps the old look.
- MUSIC: restyled screen, a pixel spectrogram with HOLD, axis and zoom, and LEVEL follows volume and mute.
- FM VFO: one RECEIVER / SIGNAL panel and a larger spectrum. Tap either side of a stepper to step, or the middle to type a value.
- Speech stays smooth while heavy radio work runs.
- Accented text (Polish and more) shows as plain letters in MESH, MAP and pickers. Thanks to @zenobik.

## 2.11.0

Every app was reviewed and run on both boards for this release: about 250 fixes across 27 apps.

- ADS-B: callsign labels stay on one side of each aircraft, and two aircraft on the same path are both tracked. Speeds use the right units, ground track and zero readings show correctly, and old readings are marked stale.
- MESH: packets are handled by one owner task, each queued message gets its own delivery status, long messages arrive whole, and restarting MESH starts clean.
- MUSIC: a failed read still finishes the recording, STOP ends recording and is reachable by touch, and MUTE keeps your volume.
- NOTES and MAP: saves are confirmed, a failed save keeps your edits, and an interrupted save recovers the previous copy.
- GPS: an old fix expires everywhere it is used (GPS, MESH, Flipper, TRACK), and GPX exports are checked before they are kept.
- SWEEP, LINK and COMPASS share Bluetooth, so SWEEP, FIND and a Flipper connection run together.
- FM: ACARS messages have their own list and detail view, and a stalled receiver clears its readings.
- UPDATE: checks finish within a set time, RETRY rejoins WiFi, and the rollback guard stays on.
- P25, CELL, FALLS, SUB-GHZ and REC: radio hand-offs between apps keep each app's settings and no longer stop another app's scan.
- FILES, TILES, DRONES, LABS and more: touch paging on long lists, BACK works everywhere, and clear messages when a radio is busy or something fails.

## 2.10.2

- LINK scans and joins WiFi networks while SWEEP is running; before, it said a connection update was already running.

From 2.10.1:

- SWEEP uses the WiFi scan results the board already has instead of running its own scans, so the link to the WiFi and Bluetooth radio stays steady when SWEEP runs for hours.
- If that link ever stalls, the console names the stalled channel once a second instead of filling the log.
- T-Display-P4 TFT version (HI8561): build it from source with `boards/t_display_p4_tft.defaults`; the screen is laid out around the front camera. Thanks to @zenobik.

From 2.10.0:

- MAP: a new map engine, CartoCore, draws offline maps in smooth and braille styles alongside FIELD. Place names, aircraft, mesh nodes and marks share the screen cleanly: labels make room for live data and the basemap dims a step under overlays.
- MAP: range rings and aircraft trails are thin amber lines that stand out in every theme, and the map follows the selected colour theme, Daylight included.
- TILES: download map regions over WiFi, re-download a newer copy of a map that is open, and resume an interrupted download. Downloads run about 2.6x faster.
- TILES: whole-state cell maps with place search, and GO TO in MAP.
- SWEEP (new, FIELD): a passive scanner that lists trackers (Apple Find My, Google, Samsung, Tile), Remote ID drones and camera or bodycam hints, ranked as WITH YOU, NEW and PASSING, with a cold-to-hot HUNT view and a hand-off to FIND. Starts muted.
- DRONES (new): Remote ID receiver with drone and operator details.
- WiFi: keeps up to eight saved networks and joins the strongest one in range, and moves to another saved network when one disappears. A `wifi` console command adds, lists and forgets networks.
- CALLS: a media table with an embedded player and waterfall, keeps 30 days by default and pauses recording when the card runs low.
- Volume and mute respond instantly again, and mute is remembered after a restart.
- Faster screens: HOME, P25 and MUSIC switch quicker and idle work in the background is lighter.
- Steadier: built on ESP-IDF 5.5.4 for both the SX1262 and LR2021 boards, and fixes a rare freeze during flash writes.
- Flipper app 2.10 shows WiFi, SWEEP and DRONES pages.

## 2.10.1

- SWEEP uses the WiFi scan results the board already has instead of running its own scans, so the link to the WiFi and Bluetooth radio stays steady when SWEEP runs for hours.
- If that link ever stalls, the console names the stalled channel once a second instead of filling the log.
- T-Display-P4 TFT version (HI8561): build it from source with `boards/t_display_p4_tft.defaults`; the screen is laid out around the front camera. Thanks to @zenobik.

From 2.10.0:

- MAP: a new map engine, CartoCore, draws offline maps in smooth and braille styles alongside FIELD. Place names, aircraft, mesh nodes and marks share the screen cleanly: labels make room for live data and the basemap dims a step under overlays.
- MAP: range rings and aircraft trails are thin amber lines that stand out in every theme, and the map follows the selected colour theme, Daylight included.
- TILES: download map regions over WiFi, re-download a newer copy of a map that is open, and resume an interrupted download. Downloads run about 2.6x faster.
- TILES: whole-state cell maps with place search, and GO TO in MAP.
- SWEEP (new, FIELD): a passive scanner that lists trackers (Apple Find My, Google, Samsung, Tile), Remote ID drones and camera or bodycam hints, ranked as WITH YOU, NEW and PASSING, with a cold-to-hot HUNT view and a hand-off to FIND. Starts muted.
- DRONES (new): Remote ID receiver with drone and operator details.
- WiFi: keeps up to eight saved networks and joins the strongest one in range, and moves to another saved network when one disappears. A `wifi` console command adds, lists and forgets networks.
- CALLS: a media table with an embedded player and waterfall, keeps 30 days by default and pauses recording when the card runs low.
- Volume and mute respond instantly again, and mute is remembered after a restart.
- Faster screens: HOME, P25 and MUSIC switch quicker and idle work in the background is lighter.
- Steadier: built on ESP-IDF 5.5.4 for both the SX1262 and LR2021 boards, and fixes a rare freeze during flash writes.
- Flipper app 2.10 shows WiFi, SWEEP and DRONES pages.

## 2.10.0

- MAP: a new map engine, CartoCore, draws offline maps in smooth and braille styles alongside FIELD. Place names, aircraft, mesh nodes and marks share the screen cleanly: labels make room for live data and the basemap dims a step under overlays.
- MAP: range rings and aircraft trails are thin amber lines that stand out in every theme, and the map follows the selected colour theme, Daylight included.
- TILES: download map regions over WiFi, re-download a newer copy of a map that is open, and resume an interrupted download. Downloads run about 2.6x faster.
- TILES: whole-state cell maps with place search, and GO TO in MAP.
- SWEEP (new, FIELD): a passive scanner that lists trackers (Apple Find My, Google, Samsung, Tile), Remote ID drones and camera or bodycam hints, ranked as WITH YOU, NEW and PASSING, with a cold-to-hot HUNT view and a hand-off to FIND. Starts muted.
- DRONES (new): Remote ID receiver with drone and operator details.
- WiFi: keeps up to eight saved networks and joins the strongest one in range, and moves to another saved network when one disappears. A `wifi` console command adds, lists and forgets networks.
- CALLS: a media table with an embedded player and waterfall, keeps 30 days by default and pauses recording when the card runs low.
- Volume and mute respond instantly again, and mute is remembered after a restart.
- Faster screens: HOME, P25 and MUSIC switch quicker and idle work in the background is lighter.
- Steadier: built on ESP-IDF 5.5.4 for both the SX1262 and LR2021 boards, and fixes a rare freeze during flash writes.
- Flipper app 2.10 shows WiFi, SWEEP and DRONES pages.

## 2.9.1

- LR2021: the radio clock settles correctly every time receive starts, so pagers and every other receiver on the chip start cleanly after each hop.
- POCSAG on the LR2021: PAGER RECON keeps receiving after the first sync of a transmission and runs the chip at full gain, so many more batches decode. NATIVE STREAM is the new default; PACKET stays in OPTIONS.
- PAGER RECON keeps its frequency, probe and receive settings after a reboot or an update.
- POCSAG in LoRa Labs and FM on the LR2021 hears pagers, with the same detector and gain as PAGER RECON.

From 2.9.0:

- Updates over WiFi: UPDATE in SYSTEM checks for a newer build and installs it with one tap. Updates are signed, and a build that does not start is rolled back to the one before it.
- A daily check in the background shows a NEW tag on SYSTEM and UPDATE when a newer build is out. Builds come from ota.terminalbay.com.
- Install 2.9.0 once with the web flasher or USB. The partition layout now holds two app slots, so this one install is not an update over WiFi. Storage is rewritten, as with every full install; settings and WiFi are kept. Later releases update over WiFi.
- NOTES: a map picture in a new note is now saved.
- ADS-B mini map: FOLLOW fits all aircraft, the selected one or the nearest, and the choice is kept.
- EXPERIMENTS: a NOTE button and the N key save an experiment's readout to NOTES.
- COMPASS: the heading now moves smoothly when the board is raised, with no jump between its top and its back.
- New receivers: RS41 weather balloon sondes, AIS ship tracking, APRS, and SAME/EAS weather alerts.
- CTCSS and DCS tone squelch for voice receive.
- DMR view for digital voice activity. Encrypted traffic is shown as encrypted and is never decoded.
- CALLS keeps an archive of heard calls.
- Mesh INSPECT: trace a route, log in to a node and read its telemetry. LakeShark answers telemetry requests for peers you allow.
- LINK SURVEY logs the Wi-Fi and BLE devices it hears, with position and best signal, to a CSV per walk.
- Routes and GPX files can be followed on the map.
- LR433 sensor readings keep a history.
- LR2021: the radio now runs from the module's TCXO, as LilyGO's own driver does, for a steadier frequency. `lora lrclk xtal` returns to the old setting.
- The antenna choice, internal or MMCX1, is kept after a reboot.
- P25: one DECODE / SIGNAL window, the spectrum as a toggle tile, and full-size page tiles. CALLS tiles are taller.
- Fixes in FILES, LABS, MIX-RF and FALLS.
- Includes everything in [2.8.3](https://github.com/SAMS0N1TE/LakeShark/releases/tag/v2.8.3).

## 2.9.0

- Updates over WiFi: UPDATE in SYSTEM checks for a newer build and installs it with one tap. Updates are signed, and a build that does not start is rolled back to the one before it.
- A daily check in the background shows a NEW tag on SYSTEM and UPDATE when a newer build is out. Builds come from ota.terminalbay.com.
- Install 2.9.0 once with the web flasher or USB. The partition layout now holds two app slots, so this one install is not an update over WiFi. Storage is rewritten, as with every full install; settings and WiFi are kept. Later releases update over WiFi.
- NOTES: a map picture in a new note is now saved.
- ADS-B mini map: FOLLOW fits all aircraft, the selected one or the nearest, and the choice is kept.
- EXPERIMENTS: a NOTE button and the N key save an experiment's readout to NOTES.
- COMPASS: the heading now moves smoothly when the board is raised, with no jump between its top and its back.
- New receivers: RS41 weather balloon sondes, AIS ship tracking, APRS, and SAME/EAS weather alerts.
- CTCSS and DCS tone squelch for voice receive.
- DMR view for digital voice activity. Encrypted traffic is shown as encrypted and is never decoded.
- CALLS keeps an archive of heard calls.
- Mesh INSPECT: trace a route, log in to a node and read its telemetry. LakeShark answers telemetry requests for peers you allow.
- LINK SURVEY logs the Wi-Fi and BLE devices it hears, with position and best signal, to a CSV per walk.
- Routes and GPX files can be followed on the map.
- LR433 sensor readings keep a history.
- LR2021: the radio now runs from the module's TCXO, as LilyGO's own driver does, for a steadier frequency. `lora lrclk xtal` returns to the old setting.
- The antenna choice, internal or MMCX1, is kept after a reboot.
- P25: one DECODE / SIGNAL window, the spectrum as a toggle tile, and full-size page tiles. CALLS tiles are taller.
- Fixes in FILES, LABS, MIX-RF and FALLS.
- Includes everything in [2.8.3](https://github.com/SAMS0N1TE/LakeShark/releases/tag/v2.8.3).

## 2.8.3

- The VOLUME controls on the P25 and FM screens show the volume again.

## 2.8.2

- P25 on the LR2021 plays much more of every call. A small neural network on the P4's vector unit reads the chip's bits, and the voice error correction uses how sure it is of each symbol.
- P25 on the LR2021: the GAIN keys choose the chip's gain, AUTO or MAX, and the choice is kept. MAX helps far from the transmitter; AUTO is best close to it.
- P25: a clear call keeps playing through one ESS that reads encrypted, and a voice frame that needed too many corrections is replaced by the last good one.
- Settings: Rotate lock on the first page holds the screen the way it is.
- DIAG: ERROR LOG keeps crashes, watchdog resets and brownouts through power-off, with the last log lines before each one. `crumb log` shows them on the console.
- TERMINAL runs console commands from the board's own keyboard.
- Scanner: NFM channels hold on the noise squelch, which sets itself from the noise. New band presets for the 7.5 kHz VHF raster, NOAA weather and UHF 450-470.
- `search` finds active frequencies from 136 to 174 MHz with an RTL-SDR and logs them to the SD card.
- Steadier on long runs: every address-range cache operation takes one lock.
- Console: `p25 lr` shows and sets the LR2021's receive settings and captures its raw bits; `p25 sym` and `p25 imbe` capture the decoder's symbols and voice frames.

## 2.8.1

- P25 and ADS-B on the LR2021 hand the chip to EXPERIMENTS, LoRa Labs, the LoRa waterfall and `lora` whenever one of them asks, and take it back when it is free. P25 shows LR2021 IN USE ELSEWHERE in the meantime.
- PAGER RECON shows the probe picked in OPTIONS > PROBE before a run.

## 2.8.0

- P25 on the LR2021: the LR2021 version of the T-Display P4 decodes P25 Phase 1 voice by itself, with no SDR. Open P25 and it listens on the LR2021 whenever no SDR is plugged in, or pick it with RADIO. 150 MHz and up.
- P25 shows the LR2021's signal strength and stream rate while it is the receiver.
- PAGER RECON: POCSAG on VHF from the LR2021, from 150 MHz. POCSAG probes listen behind the LR2021's preamble detector, and OPTIONS > PROBE holds a one-frequency run on one rate and polarity. The console run also sets the filter, deviation and detector, and takes up to three batches in one capture.
- P25 SITE FINDER listens from 150 MHz, VHF sites included, and its console run sets the polarity, filter, deviation and detector.
- LoRa chip: FSK sessions can stream every received bit and set the LR2021's preamble detector. `lora` shows an FSK session's receive counters.
- COMPASS points calibration at OPTIONS, and SUB-GHZ READ RAW names both SDRs.

## 2.7.1

- HackRF One: FM, pagers, ACARS, P25 and REC can use it as their SDR. Rates below 2 MSPS run by decimation, and pagers decode the same pages as on an RTL-SDR.
- HackRF One: gain reaches 113 dB in P25, FM, REC and ADS-B, split between LNA and VGA. SUB-GHZ READ captures from it too.
- HOME, RADIOS and the value readers show whichever SDR is plugged in.
- Speech: a female voice, the third choice in Settings > Sound > Voice and `say voice female`.
- OPTIONS: MESH and ADS-B settings open in layers with BACK, and levels step with < and >. MESH SETUP is now part of OPTIONS.
- Settings: Volume, Brightness, Mute and Screen lock up front, the rest in DISPLAY, SOUND and DEVICE menus with BACK. Volume and Brightness step from a tap on either half of their box, and turning the volume unmutes.
- Settings: Voice uses the same lists, and mesh voice can speak direct messages only.
- MUSIC: pause is silent, and a tap away from the controls stays on the player.
- HOME: every tile subtitle fits its tile.
- Start-up: the audio driver starts without errors, and a USB setup fault leaves the board running with the USB radios off.
- Console: `hackrf` shows the HackRF's rates, gain and levels, and `status` counts POCSAG frames and pages.

## 2.7.0

- New board: the LilyGO T-Display-P4 with the LR2021 radio. The same firmware runs on both T-Display-P4 radios and finds the chip at start.
- LR2021: LoRa packets, FSK listening up to 1100 MHz at 500 bps to 2 Mbps, and a sweep of 150 to 1100 MHz and 1500 to 2500 MHz. It transmits at 960 MHz and below only.
- The LR2021 is found reliably at start, and resets and recovers by itself if it stops answering.
- ADS-B decodes aircraft from the LR2021 with no RTL-SDR attached, and the mini map names the receiver. DF18 messages decode too.
- RADIO: one radio picker in every app, with real chip names, remembered for each job.
- OPTIONS: one settings list on `o` in every app, showing only what the current mode and radio take. The waterfall's REF moved to `i`.
- SUB-GHZ opens on six tiles: READ, ANALYZER, SAVED, READ RAW, LEARN and SETTINGS. Every page has BACK.
- LoRa Labs has more bands, and POCSAG pages (512 baud too) are read on the LoRa chip.
- REC: FSK mode with a preset, settings kept across a reboot, autosave, and the newest files first.
- REC replays CC1101 raw 2-FSK captures, and REC SCAN sweeps a band on the SX1262 while the RTL-SDR keeps recording.
- EXPERIMENTAL: an EXPERIMENTS tab for trials that may become apps, one at a time. It has CARRIER LEVEL, BAND SURVEY, BURST SCOPE, RADIOSONDE (GRAW DFM), PAGER RECON, P25 SITE FINDER, IRIDIUM, LR433 (tire pressure, weather and meter sensors), AVIATION and UAT 978 receiver diagnostics, a LoRa monitor, and Z-Wave and Wi-SUN meters. Trials that need the LR2021 are marked. Expect rough edges.
- Speech: the Settings volume reaches the speaker.
- Settings are steady on every task. REC saves need an SD card.
- LoRa: `lora` and ADS-B share the SPI bus safely.
- Mesh: `mesh dm <n>` picks the same peer that `mesh peers` lists when signals tie.
- Console: `sd cat` prints a text file, `lora fsk` takes a short sync word, `labs` shows LoRa Labs, `exp` runs experiments, and `adsb chips` shows the chip's Mode S counters.

## 2.6.0

- MUSIC: a WAV player for the SD card, with a library, VFD level meters, an FFT spectrum, and scan and waterfall views.
- MUSIC: the microphone as a live source, and a recorder that saves WAV files to the SD card.
- COMPASS: gyro-fused heading that follows a turn without lag.
- COMPASS learns its own magnetometer drift, including the offset from battery and USB current.
- FIND aims using the whole turn and files each reading at the heading it was taken; FIND BAND.
- Landscape touch keys are taller when no keyboard is attached, and key hints follow the attached keyboard.
- Boot recovers from an I2C bus lockup instead of starting with no screen, touch or SD card.
- LoRa start-up reports what went wrong instead of blaming the radio.
- RTL-SDR retunes with about half the USB traffic.
- USB boot recovery counts only devices that actually enumerated.
- The LoRa sweep waterfall draws in its own window.
- The console starts once memory allows, instead of stopping the boot.
- GPS keeps satellite in-use flags whatever order the receiver reports them in.
- Flipper app 2.8 is unchanged and tested with this release.

## 2.5.0

- MAP draws aircraft, mesh nodes and your own marks over the map, with trails, callsigns and squawk codes.
- MAP: tap or TAB to select, FOLLOW an aircraft, GO TO a place, range rings, coverage and LAYERS.
- MAP: MARK places and DRAW lines, saved to the SD card.
- MAP: eight palettes, including Daylight, Night and two radar scopes.
- Night theme: the whole interface in reds.
- Speech: a formant voice announces aircraft as they appear, get a position and drop out, and reads mesh messages. Settings > Voice sets the voice, level and callouts.
- Mesh messages show in a small red notice.
- MESH lists saved contacts after a restart.
- Keyboard backlight dims with the screen.
- NOTES keyboard uses the full width; touch keys hide while a keyboard is attached.
- COMPASS keeps its heading moving while FIND scans.
- About 3 KB more memory free while ADS-B runs, so MESH keeps receiving alongside it.
- SD card writes keep working when memory is tight.
- Smoother switching between P25 and FM.
- Console: `say` speaks text and tests the voice; `crumb` shows where a crash stopped.
- Screen recordings show the map, and a recorder window: `tools/ls_record_gui.py`.

## 2.4.0

- NOTES replaces JOURNAL: Markdown notes on the SD card with checklists and live GPS, heading and radio lines.
- COMPASS: tilt-compensated compass with true north, GO TO a saved place, and a level.
- FIND: point to a transmitter by signal strength on any radio.
- FIND scans up to eight channels and runs two radios at once, with presets for FRS, MURS, NOAA, marine, ISM and LoRa.
- FIND hit log, and RADAR and HEAT views beside the dial.
- FIND calibrates against the Flipper's DF Beacon on 915 MHz, or 433.92 MHz.
- COMPASS LOOKS: orange direction letters, and settings for the signal fill, the heard trail and the style.
- Steady compass heading when the board is still.
- RTL-SDR gain follows the signal in FIND, so a nearby transmitter no longer overloads it.
- RTL-SDR keeps streaming through USB transfer errors.
- Battery percent from pack voltage.
- Console: `find` reports and sets FIND; `trail` shows where each task was after a watchdog reset; `tui rec` streams the screen, and `tools/ls_record.py` turns it into video.
- Flipper app 2.7: DF Beacon, 915 MHz at about -10 dBm by default.

## 2.3.2

- Waterfall runs at about 25 fps in both orientations.
- Unplugging the RTL-SDR no longer reboots the board; replug and it resumes.
- Swapping RTL-SDR dongles no longer crashes P25.
- Reconnecting the RTL-SDR no longer leaks memory.
- No colour-bar test screen at boot.

## 2.3.1

- P25 SYNC no longer flickers on noise: a NAC must repeat before it counts.
- P25 profiles with site coordinates follow the nearest site by GPS.
- A profile can turn on Phase II follow (`phase2_follow=true`).
- Load a P25 profile from the console: `p25 profile [name]`.
- Flipper app 2.6: a P25 SYSTEM page to see the profile and site, switch Phase II follow and load profiles.

## 2.3.0

- P25 voice no longer chops: whole calls play, including their first frames.
- Cleaner P25 audio from a steadier symbol clock.
- P25 SYNC, NAC and scanner ignore noise.
- P25 Phase II grant following (experimental, off by default).
- Phase II handles reversed polarity and up to 1.6 kHz offset.

## 2.2.2

- Wi-Fi and Bluetooth startup toggles in RADIOS; changes take effect after reboot.
- SUB-GHZ scanning with an animated sweep, selectable styles and colours, a draggable threshold and a detections list.
- SD-card file browsing and recording previews; FILES opens replay in RECORD with power controls and animated playback.
- ADS-B offline mini map and saved home, set from GPS, coordinates or the map.
- P25 profile picker and Journal marks.
- FM volume and squelch controls, a signal meter with a threshold marker, and animated tuning.
- Improved FM tuning and pager navigation, receiver recovery and GPS recording startup.

## 2.2.1 - T-Display P4

Install writes the complete firmware. Works on a new board or over any
existing install.

- Boots to the interface whatever state the storage partition is in, and a
  blank one formats itself on first mount.
- Sub-GHz scan and learn, SX1262 FSK transmit and a capture archive.
- GFSK and POCSAG in LORA LABS, with launch animations restored.
- One .sub writer, universal record and replay, and readable menus.
- FM touch routing fixed, and the FM spectrum leaves the radio alone.
- SUB-GHZ keeps its landscape rows, the tab strip is centred, and the top
  bar reaches the glass in portrait.
- Async sampler programmed at twice the capture bit rate.
- P25 profile format version 2 carries site coordinates.
- Waterfall and LoRa sweep measurements carried by the gauge.

Supersedes 2.2.0.

## 2.2.0-rc1: experimental T-Display P4 candidate

- FM/P25 waterfalls show a cursor: left/right selects a frequency; Space tunes to it. Radio panels retain direct arrow tuning and lists retain navigation.
- ADS-B map access and home selection from GPS or the map center.
- Clearer FM mode/sweep controls and centered portrait button rows.
- GPS landscape panels with borders, a larger sky plot and separate satellite details.
- Map follow controls, animated markers, additional zoom, and recording timestamps.
- Keyboard backlight control and more efficient HOME and recorder layouts.
- PCM16 queue alignment correction to prevent partial-sample corruption on overflow.
- Settings worker waits for suspension before deleting and reusing static task storage.
- Companion shutdown detaches its GUI before freeing data that drawing callbacks use.

Validation is in progress. An intermittent watchdog reboot, prior P25 audio
reports, GPS drive recording and other tracked hardware checks remain unresolved.
This candidate is experimental and is not cleared as a stable replacement for 2.1.1.


## 2.1.1: T-Display P4 hotfix

- Corrects ESP-Hosted transport-pool alignment for the P4's 128-byte external-RAM cache line.
- Prevents short Wi-Fi packets from failing SDMMC DMA validation and taking down the shared Wi-Fi/Bluetooth SDIO transport while the LakeShark Flipper app is connected.
- Hardware-tested with Wi-Fi connected, continuous Flipper BLE telemetry, RTL-SDR streaming and repeated FM/P25 transitions beyond the previous deterministic failure interval.

## 2.1.0: T-Display P4

- GPS coverage filtering for saved scan channels.
- Mixed conventional Phase I P25 and analog FM scan lists.
- CSV/JSON list imports over USB or SD; optional RadioReference adapter.
- Safer channel-list saving and transactional imports.
- Bluetooth discovery duplicate filtering and burst recovery.
- Expanded P25 settings, including AUTO/manual demodulation and CQPSK tuning.
- Experimental manual P25 Phase II voice reception, off by default.
- Separate channel-list and stepped-band scanning controls.
- Tap-to-mark waterfall tuning.
- Unified P25 radio/decoder page with the large frequency readout, scan
  controls, and retained NAC/talkgroup receive history.
- Reworked FM receiver controls with mode and band pickers, an integrated
  waterfall, and a carrier lock that survives a sweep and restores the exact
  custom frequency afterward.
- Explicit NFM selection is analogue-only and clears inherited mixed P25
  demodulation.
- More reliable simultaneous Wi-Fi, MeshCore, USB receiver, touch, and audio
  startup on T-Display P4; the web console has additional stack margin.
- Shared RTL/CC1101 recorder workspace and repeated OOK24 decoding.
- Single-tap app opening without a blocking launch splash.
- Buttons inset around the display's rounded corners.
- Reliable LoRa/Mesh startup with a USB receiver attached.
- USB Phase II capture replay and on-device performance diagnostics.
- ADS-B Scope original implementation credit: John Stockdale (@jstockdale) and Off by One, Inc.; reference for single-frame CPR decoding.

P25 AUTO demodulation selects C4FM or CQPSK using valid protocol results.
Phase II grant/slot recognition is present. Experimental voice reception requires
a manually selected traffic channel and slot; automatic Phase II call following
and live RF validation remain pending. See [Phase II testing](P25_PHASE2.md).

## 2.1.0-rc1: T-Display P4

- LoRa Labs with direct radio controls and live plots.
- Rotating compass with an expanded view and large heading display.
- Received-signal history and heard Mesh peer lists.
- Journal notes with radio, GPS and nine-axis attachments.
- Keyboard CC1101 energy monitor, nRF24 activity scan and NFC reader.
- NFC Classic reader with block maps, hex views and manual saves.
- Passive Sub-GHz watch with bounded storage and duplicate grouping.
- Grouped launcher and improved portrait touch controls.
- Animated map markers and live activity feedback.
- More stable rotation without the pixel wipe.
- Mesh notification and radio-restoration fixes.
- Compact P25 waterfall status and corrected shortcuts.
- ADS-B position-decoding fixes.
- Experimental HackRF USB reception support.

## 2.0.1

- Direct FM mode selection and frequency step controls.
- AM reception and separate band, mode and sweep controls.
- POCSAG message navigation in list and detail views.
- Live FM waterfall with a signal-level graph and optional band sweeps.
- Full-width waterfall, thin traces and faster live updates.

## T-Display-P4

The primary target is the LilyGO T-Display-P4 with the 4.1-inch, 568 x 1232 RM69A10 AMOLED and 16 MB flash.

- Touch and keyboard controls with automatic screen rotation.
- P25 Phase 1, FM, POCSAG, ADS-B and sub-GHz recording.
- MeshCore, LoRa spectrum view, GPS and SD-card maps.
- LINK app for Wi-Fi connections and Flipper Bluetooth controls.
- Flipper app selection opens the matching screen. POCSAG opens the FM pager page.
- Larger keyboard touch targets, key color feedback and optional password visibility.
- Brightness, themes and Daylight mode in SET.

See [first flash](TDP4_FIRST_FLASH.md) and [screens](TDP4_SCREENS.md).

## Headless boards

ESP32-P4-NANO and ESP32-P4-WIFI6 configurations provide serial and Flipper control without a display.

## Flipper Zero

The LakeShark control app supports UART and Bluetooth connections, receiver selection, tuning, volume and recording transfer.

## LCD-4.3 status

The Waveshare Touch-LCD-4.3 target is not supported by this release and no RC
binary is provided for it. Its files remain in the source tree for possible
future work; do not flash the T-Display-P4 image to that board.
