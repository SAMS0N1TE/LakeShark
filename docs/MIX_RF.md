# Keyboard radios

Open RADIO > MIX-RF with the keyboard board attached. Its CC1101, nRF24 and
NFC radios start with the screen and rest when you leave it. See
[MIX-RF](apps/MIXRF.md) for the pages and keys.

## Sharing the CC1101

REC and SUB-GHZ use the same radio. RADIO/R in each picks RTL-SDR, HackRF,
CC1101 or the LoRa chip where fitted. The app that is receiving keeps the
CC1101, and MIX-RF names it until it lets go.

CC1101 WATCH in REC and SUB-GHZ receives raw OOK pulse timing at 650 kHz
bandwidth with a 40 us filter and a 30 ms end gap. PIN keeps a capture in the
archive, SAVE .SUB exports it, and JOURNAL bookmarks it to NOTES with the GPS
and motion readings of that moment.

OOK24 names a repeated 24-bit pattern with about 1:3 timing and a 1:31 sync
gap. It names a timing family. Raw OOK and 2-FSK captures can be sent again.

## Sub-GHz

A sweep measures 64 steps across the chosen band. HOLD stays on one frequency
with the width, rate and modulation from OPTIONS, and draws its level and the
last burst. SEND repeats that burst at SEND POWER.

Bands: 300 to 348, 387 to 464 and 779 to 928 MHz.

## 2.4 GHz

The nRF24 checks 84 channels from 2400 to 2483 MHz for energy over about
-64 dBm. Wi-Fi fills many neighbouring channels at once and Bluetooth hops
across them, and the page counts each on its own line.

PACKETS stays on one channel and lists what arrives for one address, with
the bytes that changed since the last packet in green.

## NFC

The page listens for a reader's field and looks for a card in turn. A new card
is read by itself: UID, ATQA, SAK, and links and text on NFC Forum Type 2 tags.
WRITE puts text or a link on a writable tag and reads it back.

CARD BLOCKS opens the workbench for MIFARE Classic Mini, 1K and 4K memory.
READ uses factory `FFFFFFFFFFFF` keys by default, KEY A/B sets a key. Unread
bytes show `??`. SAVE writes a text capture under `/sdcard/nfc`; MARK/J keeps a
note. Use cards you own or have permission to read.

Arrows select blocks, Enter opens one, Tab moves between controls. A tap
selects a block and VIEW shows its bytes.

For setup and saved observations, see [Field and lab guide](FIELD_LABS.md).
RADIOS > ANTENNA selects the board's own antenna or MMCX1 and keeps the
choice after reboot. The keyboard's CC1101 has its own antenna.
