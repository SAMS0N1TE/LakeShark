# FILES

Browse the SD card, look inside sub-GHz captures and text files, and send, rename or delete them.

| | |
|---|---|
| HOME group | RADIO |
| Radio | None. Replay hands a capture to SUB-GHZ |

<img src="../screenshots/tdp4/development-20260923/files-preview-port.png" width="300" alt="FILES showing a .sub capture">

## What it does

- Lists the folders and files on the SD card, starting at `/sdcard`.
- Opens a `.sub` capture as a picture: frequency, modulation, a whole-capture overview, pulse lengths and a decode where the encoding is known.
- Opens text files (notes, logs, tracks, CSV) for reading.
- Copies a capture to the folder the Flipper LakeShark app reads.
- Hands a capture to SUB-GHZ for replay.
- Renames and deletes files and empty folders.

FILES records nothing and does not use GPS.

## Radio

FILES uses no radio itself. REPLAY opens the capture in SUB-GHZ, which uses the transmitter that suits the file.

## How to use it

Open **HOME > RADIO > FILES**.

One tap on a row opens it: a folder, a capture, a text file, or the file's own
page. The `...` key at the end of a row opens ACTIONS for it without opening it.

### Keys in the list

| Button | Key | Does |
|---|---|---|
| UP / BACK | U, Backspace or Esc | Up one folder; at the top of the card, leave FILES |
| OPEN | O or Enter | Open the selected row |
| SORT | S | Choose the order |
| OPTIONS | M | Filter, jump to a folder, refresh, card space |
| SEND | B | Send the file to your locker, which a web browser opens |
| RECEIVE | I | Get files from the locker onto the card |

A opens ACTIONS for the selected row. Up / Down move through the list.

### Keys on a file

Every file has a page with what it is, and the actions as keys: the main one
first (REPLAY for a capture, PLAY for sound, OPEN IN MAP for a map), then
RENAME, DELETE, BACK, PREV FILE, NEXT FILE and ACTIONS. A capture also has
FLIPPER, sound has COPY TO MUSIC, and other files have LOCKER.

If SUB-GHZ sent you here to pick a file, BACK at the top returns to SUB-GHZ.

### SORT

Folders always come first. Files can be sorted by NAME, NEWEST (the default), OLDEST, LARGEST or TYPE (grouped by extension).

### ACTIONS

The list depends on the file:

- **SEND TO FLIPPER** (`.sub` only): copies the capture to the REC folder on the card. On the Flipper it appears under LakeShark > FILES. A name already in use gets a number added.
- **OPEN CAPTURE / REPLAY** (`.sub`, from the list): opens the capture's page.
- **REPLAY** (`.sub`, in the capture view): opens it in SUB-GHZ. OOK captures use the CC1101, CC1101 FSK captures use the CC1101 in FSK, and other FSK captures use the LoRa radio.
- **REPLAY REFUSED** or **REPLAY UNAVAILABLE**: shown with the reason when a capture cannot be replayed.
- **VIEW AS TEXT**: shows the file as written.
- **COPY TO MUSIC**, **MOVE TO MUSIC**, **PLAY** (sound files).
- **SEND TO LOCKER**: sends it over Wi-Fi to your locker.
- **INFO**: type, exact size, modified date and folder.
- **RENAME**: type a new name. Normal FAT name rules apply.
- **DELETE**: asks first. A folder can be deleted only when it is empty. A deleted file cannot be brought back.

### OPTIONS

M or the OPTIONS button opens the list. BACK goes up one level.

- **SORT**: change the order. Left / Right step through the choices.
- **CAPTURES**: jump to the REC captures folder, the one the Flipper reads.
- **SUB-GHZ**: jump to SUB-GHZ watch exports and archives.
- **JOURNAL**: jump to field notes and tracks.
- **CARD ROOT**: jump to `/sdcard`.
- **SHOW**: ALL, .SUB, IMAGES or TEXT. Left / Right step through the choices.
- **REFRESH**: read the folder again. Mounts the card if it was not mounted.
- **CARD SPACE**: shows free and total space on the card.

## What the screen shows

**List.** The path along the top ("CARD / subghz") and the sort and filter at the right. Each row has a picture of its type, the name, what it is in plain words, and the size and date; a folder says how many files and folders it holds. A `.sub` shows its frequency. At the top of the card a bar shows how full it is.

**Capture view** (`.sub`):

- File name, frequency in MHz and protocol.
- Modulation: OOK, or 2-FSK with baud rate, deviation and sync word.
- Number of edges and the length of the capture.
- DECODE: the decoded value when the pulses match a known encoding, or "no known encoding".
- ONE COPY: one press of the code as a wave, wrapped over several rows, and how long it lasts.
- WHOLE RECORDING: everything in the file on one strip.
- PULSE LENGTH: how long the marks and spaces are, on a doubling scale.

**Text view.** The file a page at a time, with the byte range in the title. Characters the screen cannot draw show as `?`.

## Tips and limits

- Text view opens `.txt`, `.csv`, `.gpx`, `.json`, `.log`, `.md`, `.ini`, `.cfg`, `.nmea` and `.sub`.
- Other files show their facts and first bytes.
- Captures and copies are limited to 1 MB.
- A folder shows up to 256 entries. A larger folder shows the first 256 in the chosen order.
- Files whose names start with a dot are hidden.
- A date of "no date" means the clock was not set when the file was written.
- Reading a big folder, loading a capture or copying shows progress. BACK or a tap cancels it.
- WAV files play in [MUSIC](MUSIC.md), from `/sdcard/music`.

## More guides

- [Controls and navigation](../UI_CONTROLS.md)
- [Replay and aircraft](../REPLAY_AND_AIRCRAFT.md)
- [REC](REC.md)
- [All apps](README.md)
