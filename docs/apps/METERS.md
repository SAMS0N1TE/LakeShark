# METERS

A receive-only list of the utility meters around you. **REGION** picks which:

- **US ERT**: Itron ERT meters on 902-928 MHz, with each meter's ID, its reading
  and how fast it is changing. This is the default.
- **EU WM-BUS**: Wireless M-Bus meters on 868 MHz, with each meter's maker, type,
  security and signal. See [Europe](#europe).

Your choice is kept across restarts.

| | |
|---|---|
| HOME group | RADIO (inside the LABS folder) |
| Radio | US: RTL-SDR, HackRF or LR2021. Europe: SX1262 or LR2021 |

## What it does

METERS listens for Itron ERT meters of three kinds: SCM, SCM+ and IDM. It decodes
each message and files it by meter type and ID. Each meter keeps its latest
reading, when it was last heard, and a short history. From that history METERS
works out the use per hour and per day, and draws the use as braille bars.

The big panel shows the selected meter: the register in large figures with its
last digit lit, the rate per hour and per day, the ID, how many times it was
heard, and the use over time. The HEARD list has two lines for each meter:
its name, type and ID on the first, a mechanical counter, a small use strip and
the rate on the second. A lamp in the header lights for two seconds when a
reading lands.

Meters heard by SUB-GHZ WATCH or by the LR2021 LR433 session appear here too.
METERS only listens; it never transmits.

On HOME, METERS is a tile inside the LABS folder.

## Radio

R opens the radio picker. METERS starts from the radio SUB-GHZ READ uses, but
your choice here does not change SUB-GHZ.

- **RTL-SDR or HackRF**: METERS uses REC's stream. A capture sees only 0.25 MHz of
  the 902-928 MHz band, so METERS sits on one centre, or hops between five.
- **LR2021**: runs the LR433 ERT session at 912.600 MHz, 2.2 MHz wide.

Any other radio shows "cannot hear ERT; pick an SDR or the LR2021". If SUB-GHZ
WATCH is using the SDR, METERS asks you to stop it first.

Opening METERS starts listening. Leaving it stops the receiver.

## How to use it

| Key | Touch | Action |
|---|---|---|
| R | RADIO | Pick the radio |
| L | LISTEN, PAUSED | Start or pause listening |
| Up, Down, [ ] | Tap a meter in the list | Select a meter |
| P | PIN, UNPIN | Pin or unpin the selected meter |
| N | NAME | Name the selected meter |
| E | REGION in OPTIONS, or the REGION key on a square screen | US ERT or EU WM-BUS |
| O | OPTIONS | Open OPTIONS |
| Esc | | Back to HOME |

Pinned meters sort first, then the most recently heard.

NAME offers HOUSE, NEIGHBOUR, GARAGE, SHOP, WATER, GAS and POWER. Choose
"(none)" to go back to the ID.

OPTIONS holds:

- **REGION**: US ERT or EU WM-BUS.
- **CENTRE MHz** (SDR only): 912.6, 911.0, 914.6, 916.5, 919.5 or SCAN. 912.6 is the default. SCAN visits all five.
- **CH TIME** (SDR only): 10 to 300 seconds at each centre, in steps of 10. The default is 30.
- **SHOW**: ALL or PINNED.
- **CLEAR**: forgets every meter that is not pinned or named.

## What the screen shows

**The header** shows the radio and frequency, LISTENING or STOPPED, the number of
meters and readings, and the receiver state. On an SDR the state reads bursts and
decoded counts. With nothing heard, a drawing of a meter face shows what is
happening: the frequency, and a note that meters send every 30 seconds to a few
minutes.

**The type** has its own colour everywhere: SCM green, SCM+ cyan, IDM magenta.

**Use** needs two readings at least a minute apart. Until then the panel says so.
The rate needs at least a minute of history. A reading that has not moved is
still recorded about every ten minutes, so a quiet stretch counts as zero use.

On a wide screen the list and the detail sit side by side. On a narrow one the
detail sits above the list. If the screen is too small it asks for more space.

## Europe

With REGION on EU WM-BUS, METERS listens on the LoRa chip for Wireless M-Bus
meters. An SDR cannot do this; without a LoRa chip the page says so.

| Key | Touch | Action |
|---|---|---|
| M | MODE | How the meter sends: S (868.300 MHz), T, C A or C B (868.950 MHz) |
| S | SIZE | Look for another frame size |
| L | LISTEN | Start or pause listening |
| Up, Down, Page Up, Page Down | Drag the list | Scroll |
| E, O | REGION, OPTIONS | Back to US ERT, or MODE and CLEAR |

The chip receives one mode and one frame size at a time. METERS reads the length
from the first frame it catches, then counts whole frames of that size; SIZE
shows it. Meters that send another size are missed until you press SIZE. If
nothing appears after some minutes, try each MODE.

Each row has the maker's code, the last three digits of the ID, the type,
whether the reading is encrypted, how long ago it was heard, how many frames,
the signal in dBm and the last 12 signal levels. OPEN means the meter says its
data is not encrypted, and UNKNOWN that it does not say. The list holds the 64
meters heard last. Frames with a wrong checksum count as rejected.

While no meter is heard, the page shows how loud the channel has been over the
last 30 seconds.

METERS does not read what the meter says, encrypted or not. It uses the whole ID
only in memory, to tell meters apart, and writes nothing to the card. The list is
cleared when you change MODE or leave METERS. PIN, NAME, SHOW and the `meters`
command are for US meters.

## Tips and limits

- METERS shows the meter's own counter. It does not convert to kWh, gallons or cubic feet.
- It holds up to 24 meters. When full, it drops the oldest meter that is not pinned.
- Readings stay in memory only. Pins and names are saved on the card in `/sdcard/lakeshark/meters.json`. GPS is not used.
- A meter only sends every 30 seconds to a few minutes, so a new meter can take a while to appear. On an SDR, hopping between centres makes it slower.
- From TERMINAL: `meters` lists them, `meters pin <id>`, `meters unpin <id>`, `meters name <id> <text>`.

## More guides

- [LORA LABS](LORA_LABS.md)
- [SUB-GHZ](SUBGHZ.md)
- [REC](REC.md)
- [Controls and navigation](../UI_CONTROLS.md)
- [All apps](README.md)
