# MIX-RF

The three radios on the T-MixRF keyboard board, live together: sub-GHz,
2.4 GHz and NFC.

| | |
|---|---|
| HOME group | RADIO |
| Radio | Keyboard board: CC1101, nRF24 and NFC |

## What it does

- **DECK** shows all three radios at once. Tap one to open its page.
- **SUB-GHZ** sweeps a band, stays on a peak, catches the burst it sends and sends it again.
- **2.4 GHZ** shows where the band is busy and quiet, and lists packets from an address you know.
- **NFC** shows a reader's field, a card and its links and text, and writes text or a link to a tag.

The radios start with the page and rest when you leave. When another app
holds one, its page says which.

## Keys

| Key | Does |
|---|---|
| 1 2 3 4, TAB | DECK, SUB-GHZ, 2.4 GHZ, NFC |
| X | RECEIVE on or off. LOOK when the keyboard board was not found |
| J | MARK: keeps the reading in NOTES with the GPS fix |
| F | Types a frequency and holds it |
| C | Card blocks |
| P | Looks for the radios again |
| R | Picks the radio. On NFC, reads the card |
| O | OPTIONS |
| ESC | Lets go of a held frequency, then DECK, then HOME |

**SUB-GHZ**

| Button | Key | Does |
|---|---|---|
| BAND | B | 433, 915, 315, 868, 300-348, 400-464 or 779-928 MHz |
| HOLD | T | Stays on the loudest peak. A tap on a peak does the same |
| SWEEP | B | Goes back to the sweep |
| TUNE | T | Types the held frequency |
| SEND | S | Sends the last catch again |

**2.4 GHZ**

| Button | Key | Does |
|---|---|---|
| PACKETS | K | Listens on one channel for one address |
| CHANNEL | T | Types the channel, 2400 to 2483 MHz |

**NFC**

| Button | Key | Does |
|---|---|---|
| READ | R | Reads the card on the keyboard. A new card is read by itself |
| WRITE | W | Writes text or a link to a writable tag |

## Options

| Option | Choices |
|---|---|
| BAND | The sweep's band |
| HOLD AS | OOK or 2-FSK |
| HOLD WIDTH | 102, 203, 406 or 650 kHz |
| DATA RATE | 1200, 3800, 9600 or 38400 bit/s |
| SEND POWER | -10, 0, +5 or +10 dBm |
| PACKET ADDRESS | Six hex digits |
| CARD BLOCKS | The card workbench: MIFARE Classic memory, keys and saving |
| MARK IN NOTES | Keeps the reading |
| LOOK FOR RADIOS | Checks the keyboard board again |
| RADIO | Picks the radio |

## What the screen shows

- **Spectrum**: height and colour both follow the level. White dots hang where the loudest reading was.
- **Waterfall**: one line a sweep, newest at the top.
- **LAST CATCH**: the burst drawn to scale, its shortest pulse and rate.
- **HIGH / LOW**: how long the pulses are. Each heap is one symbol.
- **WHERE THE TRAFFIC SITS**: the share of passes that heard Wi-Fi 1, 6 and 11, Bluetooth's advertising channels and the band's top end, with the quietest spot under it.
- **WHICH BYTES MOVE**: how often each byte changes between packets.
- **NFC loop**: lights with a reader's field. A card is drawn on it with its UID, ATQA and SAK.

## Good to know

- Levels are the chips' own estimates.
- The nRF24 hears anything over about -64 dBm on each of 84 channels.
- PACKETS lists what matches the address, rate and checksum.
- Card blocks reads MIFARE Classic Mini, 1K and 4K.

## More guides

- [Keyboard radios](../MIX_RF.md)
- [Field and lab guide](../FIELD_LABS.md)
- [Controls and navigation](../UI_CONTROLS.md)
- [All apps](README.md)
