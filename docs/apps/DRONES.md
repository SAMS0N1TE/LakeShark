# DRONES

Listens for drones: those that broadcast Remote ID over Bluetooth or Wi-Fi, and the radio links between a drone and its pilot.

| | |
|---|---|
| HOME group | RADIO |
| Radios | LoRa radio at 900 MHz and 2.4 GHz, HackRF at 5.8 GHz, the ESP32-C6 for Bluetooth and Wi-Fi Remote ID. Receive only |

## Pages

| Key | Page | Shows |
|---|---|---|
| 1 | WATCH | What is heard, in three groups: IDENTIFIED, PROBABLE and UNKNOWN, each entry with its reason |
| 2 | BANDS | What the radio measured in each band and how long ago |
| 3 | REMOTE ID | Drones that name themselves, on a radar and in a list |
| 4 | FIND | The direction and trend of the picked signal |
| 5 | LOG | Every contact of the session |

## Keys

| Key | Does |
|---|---|
| W | Start or stop the watch |
| Up / Down, or [ / ] | Select an entry |
| Enter | WATCH: open FIND. REMOTE ID: open the drone |
| R | REMOTE ID: start the Bluetooth receiver |
| N | REMOTE ID: Wi-Fi reception on or off |
| H, C | FIND: hold the bearing map, clear it |
| S, C | LOG: save as CSV, clear |
| O | OPTIONS |
| B or Esc | Back |

Every key has a touch button, and entries can be tapped.

## The groups in WATCH

- **IDENTIFIED** is a drone that sends its number. The sender supplies that number without proof. A location alone stays in UNKNOWN until a Basic ID arrives.
- **PROBABLE** is a signal that behaves like a drone link, or a Wi-Fi address that belongs to a drone maker (a drone, its controller or a camera).
- **UNKNOWN** is a 2.4 GHz signal that may be a drone or something else: LoRa calls that Wi-Fi can pass for, or a wide signal of a shape Wi-Fi does not have. It never gives an alert.

## Wi-Fi Remote ID

Some drones send Remote ID over Wi-Fi, in beacons or Wi-Fi Aware frames, usually on channel 6. DRONES reads both when WI-FI is on.

- It needs the monitor firmware on the C6: **SYSTEM > UPDATE > C6**.
- While it is on, the board does not join a network. A board that is on a network keeps it, and listens on that network's channel.
- It is off each time DRONES opens, and goes off when you leave.

## Limits

- The Remote ID table holds up to 32 drones. An entry goes 60 seconds after its last broadcast.
- Range and true bearing need your own GPS fix. Signal strength is no distance.
- IDs, positions and signatures are shown as sent and are not verified.
- Wi-Fi Remote ID in the French format of 2019 is not read.
- A digital video link on 2.4 GHz is shown when it is 10 MHz wide, or 20 MHz wide and beside Wi-Fi's channels. On a Wi-Fi channel or among many networks it is missed.
- 5.8 GHz analog video needs a HackRF.

## More guides

- [Controls and navigation](../UI_CONTROLS.md)
- [DRONES guide](../DRONES.md)
- [SWEEP](../SWEEP.md), which also hears nearby Bluetooth and Wi-Fi signals
- [All apps](README.md)
