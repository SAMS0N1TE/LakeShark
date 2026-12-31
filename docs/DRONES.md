# DRONES

DRONES listens for drones nearby: the ones that say who they are, and the radio
links between a drone and its pilot. It receives only.

Open **HOME > RADIO > DRONES**, or **LINK > DRONES** (or **N** in LINK).

## WATCH

WATCH starts listening when you open it and sorts what it hears into three
groups. Under each name is the reason it is there.

- **IDENTIFIED**: a drone that sends Remote ID, with its number. The number is
  what the sender says; nothing proves it. A drone that sends it over Bluetooth
  and over Wi-Fi is listed once.
- **PROBABLE**: a signal that behaves like a drone link (ExpressLRS at 900 MHz
  or 2.4 GHz, another 900 MHz hopper, analog video at 5.8 GHz, digital video at
  2.4 GHz), or a Wi-Fi address that belongs to a drone maker. That address can also be a controller
  or a camera of the same maker.
- **UNKNOWN**: a 2.4 GHz signal that may be a drone or something else: calls
  that a control link or Wi-Fi can make, or a wide signal of a shape Wi-Fi
  does not have, as a digital video link is. It gives no alert.

Each entry shows its strength, how the strength changed, and whether it comes
closer. The strength is no distance.

With nothing heard, the page says which bands were listened to. A quiet page
with three of seven sources listening is worth less than one with all seven.

**OPTIONS > SOURCES > 2.4 VIDEO** listens for digital video links with the
C6 and tells them from Wi-Fi by the length of their symbols. It takes the C6
away from Wi-Fi and Bluetooth for up to 4 seconds in every 10, and the board
loses its network each time, so it is off while you are on a Wi-Fi network
until you switch it on.

## BANDS

What the radio measured across 900 MHz, 2.4 GHz and 5.8 GHz, and how long ago.

## REMOTE ID

Drones that broadcast Remote ID, on a radar and in a list, with ID, range,
signal and age. Entries go 60 seconds after the last broadcast.

- **BLUETOOTH** starts with a tap. It hears the drones that broadcast on
  Bluetooth's advertising channels.
- **WI-FI** (or **N**) hears the drones that broadcast over Wi-Fi, on channel 6.
  It needs the monitor firmware on the C6 (**SYSTEM > UPDATE > C6**). While it
  is on, the board does not join a Wi-Fi network. If it is on one already, it
  stays on that network's channel and hears only the drones there. It is off
  each time you open DRONES.
- Tap the count to sort by distance, signal or age.

With your GPS fix and a drone position, the radar shows true bearing and
distance. Without both, it ranks drones by signal strength and the placement
says nothing about direction.

Up/Down selects a drone. Enter, **D** or a tap opens it: position, altitude,
speed, track, the pilot's position, IDs, and which radio heard it. Signatures
are shown as seen and are not checked.

## FIND

Points you to the picked signal. Turn slowly on the spot and the strongest
direction shows on the bearing map, with how sure it is. While you walk,
HOTTER and COLDER follow the level.

## CONTACT LOG

Every contact of this session, also the ones that are gone and the ones heard
with DRONES closed. **S** saves them as CSV to `/sdcard/lakeshark/drones`.

## OPTIONS

- **KEEP WATCHING IN BACKGROUND** and **ALERTS** for a drone link or a new
  Remote ID.
- **SOURCES** switches each source on or off.
- **FIND** has the bearing map's settings.
- On REMOTE ID: **SORT**, **NEW DRONE ALERT**, **WI-FI REMOTE ID** and
  **CLEAR TABLE**.

## Good to know

- 5.8 GHz video needs a HackRF.
- A digital video link on 2.4 GHz is shown under UNKNOWN when it is 10 MHz wide,
  or 20 MHz wide and beside Wi-Fi's channels. One that sits on a Wi-Fi channel,
  or among the many networks of a block of flats, is missed. This was measured
  on a test bench with made-up signals.
- The French Wi-Fi format of 2019 is not read, only ASTM F3411.
- The console has `drones list`, `rid`, `rid detail N` and `rid clear`.
- [SWEEP](SWEEP.md) also counts drones and can guide you toward one.
- The [Flipper companion](https://github.com/SAMS0N1TE/LakeShark-Flipper)
  (app 2.10) shows the drone count, the nearest range and its ID.
