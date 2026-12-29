# CELL WATCH

List the LTE towers around you with their operator, level and place, and compare cellular power with a learned baseline for this site.

| | |
|---|---|
| HOME group | RADIO |
| Radio | RTL-SDR or LR2021 for the search; RTL-SDR for the survey; HackRF for HIGH RATE |

## What it does

- Walks one band or every band and lists each LTE cell it hears by itself: channel, PCI, level, and with HIGH RATE the operator, area and cell number the cell broadcasts (SIB1).
- Keeps every cell in one list with its best level, first and last time heard and the GPS position where it was strongest. The list is saved to `/sdcard/cell/cells.txt` and comes back after a restart.
- Marks a cell CHECK when something about it is worth a look, and says what was measured.
- Sweeps one cellular downlink band, plots the power across it, learns a baseline for the site from three complete passes, and flags power that rises and stays.
- Writes a survey report to the SD card: when, which receiver, the bands searched, the bands not searched, the cells and what changed since the last visit.
- Can send short reports over LoRa to a chosen MeshCore contact.
- Gives its cells to WARDRIVE, which searches them during a drive.

CELL WATCH only listens to broadcast downlink signals. It does not read subscriber traffic. Operator, area and number come from SIB1; the other SIB messages are not decoded.

## Radio

| Receiver | Sees | Reads |
|---|---|---|
| RTL-SDR | The middle 1.4 MHz of a cell, 600 to 960 MHz | Channel, PCI, bandwidth, antenna ports, level |
| LR2021 | The middle 513 kHz of a cell, 600 to 960 MHz and 1800 to 2690 MHz | Channel, PCI, level; bandwidth and antenna ports on stronger cells |
| HackRF, in HIGH RATE | 10 MHz of a cell, 600 to 3700 MHz | The same, and operator, area and cell number |

With the RTL-SDR or the LR2021 the screen says that names need HIGH RATE. A cell HIGH RATE has named keeps its name when either of them hears it again nearby.

RADIO in OPTIONS opens the radio picker. A board with an LR2021 and no RTL-SDR plugged in searches with the LR2021 by itself, and the picker chooses when both are there. A cell has to be a few dB stronger for the LR2021 than for the RTL-SDR. MeshCore uses the same chip, so it receives nothing while the LR2021 searches, and a message that has to go out pauses the search for a moment.

### Regions

REGION in OPTIONS says whose bands a search takes, in which order, and what a frequency is called when several bands hold it. AUTO, the default, goes by the country code of the cells heard, then by where the board is, and takes every band while neither is known.

| Region | Bands |
|---|---|
| US | 12, 13, 5, 26, 14, 17, 71, 29, 2, 4, 25, 66, 30, 70, 41, 48 |
| CANADA | 12, 13, 5, 26, 17, 71, 29, 2, 4, 25, 66, 30, 7, 38, 41, 42 |
| LATIN AM. | 28, 5, 8, 2, 4, 66, 3, 1, 7, 38 |
| EUROPE (with Africa and the Middle East) | 20, 8, 28, 3, 1, 7, 38, 40, 42 |
| ASIA PAC. | 28, 5, 8, 3, 1, 40, 7, 38, 41, 42 |
| JAPAN | 8, 26 (holds 18 and 19), 28, 3, 1, 41, 42 |
| CHINA | 5, 8, 3, 1, 34, 39, 40, 41 |
| ALL | every band above |

A search takes the bands of the region the receiver in use can tune. The RTL-SDR stops at 960 MHz here, the LR2021 at 2690 MHz, and bands 42 and 48 need the HackRF. A band that lies whole inside another one of the list is searched once. Band 29 only adds downlink to other bands, so a cell found there may not say whose it is.

The windows the RTL-SDR takes, one by one:

| Band | Window | EARFCN | Where it is a downlink |
|---|---|---|---|
| 850 DL / B5 | 869-894 MHz | 2400-2649 | Americas, including Argentina |
| 900 DL / B8 | 925-960 MHz | 3450-3799 | Europe, Asia, Africa |
| 700 DL / B12 | 729-746 MHz | 5010-5179 | US |
| 700 DL / B13 | 746-756 MHz | 5180-5279 | US |
| 800 DL / B20 EU | 791-821 MHz | 6150-6449 | Europe only |
| 700 DL / B14 | 758-768 MHz | 5280-5379 | US |
| 700 DL / B17 | 734-746 MHz | 5730-5849 | US |
| 850 DL / B26 | 859-894 MHz | 8690-9039 | US |
| 600 DL / B71 | 617-652 MHz | 68586-68935 | US |
| 700 DL / B28 lo | 758-783 MHz | 9210-9459 | APT 700: Argentina, Brazil, Chile and others |
| 700 DL / B28 hi | 778-803 MHz | 9410-9659 | APT 700 |
| 700 DL / B29 | 717-728 MHz | 9660-9769 | US, Canada |

B28 is 45 MHz, wider than one survey window holds, so it is two windows that share 778-783 MHz. In Argentina the B28 carriers are Movistar 758-768, Personal 768-778 and Claro 778-793 MHz; survey B28 lo and B28 hi, not B20. In the Americas 791-803 MHz is B28 and 806-821 MHz is phones transmitting (uplink), so B20 EU there shows bursts of uplink, not cells.

Bands overlap between regions: 758-768 MHz is B14 in the US and B28 in Argentina. A frequency is labelled by the window being surveyed; where there is no window (HIGH RATE) both bands are shown, as in `B14 5330/B28 9260`.

## How to use it

| Key | Button | Action |
|---|---|---|
| S | SEARCH, STOP | Walk the bands, or stop |
| B | WHERE | All bands, or one band. HIGH RATE adds one channel and the raw-sample presets |
| 1, 2, 3, 4 | ALL, NAMED, CHECK, DIFF | Which cells the list shows; DIFF has what changed since the last visit here |
| Up, Down, Enter | tap a row | Pick a cell and open its page |
| I | the receiver's name | What each radio reads of a cell |
| V | VIEW | Change between the cell list and the power survey |
| P | HIGH RATE | Offer a restart into HIGH RATE |
| L | LEARN | Survey: take three passes and save a baseline |
| O | OPTIONS | Everything else |
| Esc, H | BACK, HOME | Back to the list; leave CELL WATCH |

On a cell's page: FREQS (W) saves its channel, MAP (G) goes to its tower when bearings were taken from two places, else to where the cell was strongest, and CHECKED (K) clears its CHECK mark when it has one. On a square screen the page is three sheets, NUMBERS, VISITS and LEVELS: swipe, press Left or Right, or tap the name.

For the survey, hold the board still and press LEARN. Later, press START at the same place to compare. SITE GPS picks the baseline for this place from a fresh fix; SITE LOCAL ignores GPS, which helps indoors.

### OPTIONS

O opens CELL OPTIONS. BACK goes up one level.

- BAND, CELL SEARCH and HIGH RATE.
- REGION: whose bands a search takes. It is kept across restarts.
- LIST ORDER: newest, strongest or channel.
- SURVEY REPORT writes this visit to the SD card, `cell/survey_<time>.txt` to read and the same as `.csv` for a spreadsheet. The bands nobody searched have their own list with the reason, so an empty place in the report is not taken for an empty band.
- PLACE IN REPORT: LEFT OUT or IN IT. It is LEFT OUT after every start. The cell numbers in a report are in public lists, so a report without the position can still tell roughly where it was made.
- WHAT EACH RADIO READS: what the LR2021, the RTL-SDR and the HackRF can tell of a cell, and how many cells here have a name.
- LOG IN WARDRIVE opens WARDRIVE, which logs cells along a drive.
- ALL CHECKED clears every CHECK mark. CLEAR CELLS empties the list, the saved one too.
- LOAD BASELINE and SITE: the survey.
- RTL GAIN: 7.7, 14.4, 19.7, 25.4, 29.7 (the usual) or 37.2 dB, for the survey and the RTL-SDR's search. The LR2021 sets its own gain. A baseline is compared only at the gain it was learned at, so LEARN again after changing it.
- LTE SCAN: GATED looks at the channels that carry power and the usual ones. FULL tries every 100 kHz.
- DONGLE PPM, LORA REPORTS, RECENT SD LTE, REPORT TEST / HEALTH, RADIO and SAVE TO FREQS.

### HIGH RATE

After the restart, SEARCH walks the bands with the HackRF. It sets its own gain for each channel and adds several short captures together, so a weak cell still gets its turn. ONCE (C) takes one capture of the channel in OPTIONS and keeps the raw samples on the SD card. EXIT restarts back to the normal firmware.

## What the screen shows

- NOW: the receiver, the channel it is on, what it is doing and how far through the walk it is.
- The bands: every channel heard, as wide as it is, with its MHz where there is room. The height is the level, the color the carrier, and each `o` is one sector.
- The list: the cells by tower, with the carrier, the site number, and each sector's channels and levels. With bearings to it the tower's line has the way to it, and its distance once bearings from two places cross.
- SINCE: how many cells are new, lost, up or down since the last visit within 400 m of here. DIFF lists them, and VISIT BY VISIT shows each one over the last visits. `---` was not heard, a dot was not searched.
- A cell's page: operator, area, number, channel, band, bandwidth, first and last heard, the best level and how far away that was, a graph of every capture's level, and the other cells on the same channel or site.
- CHECK, with the measurement behind it: the operator, area or number of a cell changed; the operator is a test code or not in the list for its country; two cells claim the same number; a newcomer much stronger than the usual cells of its channel; or the usual neighbours are gone. Network work does most of these.
- The survey: the spectrum against this pass's noise floor. Within 5 dB of the floor the trace is faint: that is the receiver's own noise. Carriers are green, other signals cyan, and the baseline is yellow dashes.
- `RTL overloaded at 786 MHz - lower gain`, in red, when the receiver clipped during the pass. That pass is neither learned nor compared. Lower OPTIONS > RTL GAIN and LEARN again at that gain.
- The bottom row: how many cells, how many named, how many to check, the strongest and the latest.

## When a cell is new or lost

A cell counts as lost only when this visit searched its whole band with the same receiver as last time and did not hear it. It counts as new only when the last visit did the same. Both also need a level at least 6 dB above the weakest cell heard on the visit that missed it, because cells at the edge of hearing come and go by themselves. Up and down mean 6 dB or more.

A visit ends when you go 400 m away or hear nothing for half an hour, and one shorter than a minute and a half is not kept. Without a GPS fix the place is not known, so nothing is compared. The last 24 visits are in `/sdcard/cell/visits.txt`.

## Tips and limits

- A CHECK mark says what was measured. It does not identify a cell site simulator.
- Levels are close to dBm for the gain in use, but the receivers are not calibrated. Compare cells with each other.
- Use the same receiver, antenna and gain for the baseline and later passes. Learn again after changing any of them.
- PCI is reused across networks. It is not a unique cell identity.
- SIB1 is sent in the clear and is not authenticated. A transmitter can claim any operator, area or cell, so the identity shown is a claim, not proof.
- The 10 MS/s capture is narrower than a 15 or 20 MHz cell. SIB1 still decodes from the part that is received, unless the cell places the message at a channel edge outside it.
- HIGH RATE recognises TDD cells on the bands that use them (34, 38 to 41 and 53). This is tested on generated signals only, not yet on a real cell.
- The search covers FDD with normal cyclic prefix. GSM and 5G NR are not searched.
- LTE detections are saved to `/sdcard/cell/lte.jsonl`. A report carries a position only with a fix under five seconds old and HDOP of five or better.

## More guides

- [Cell Watch](../CELL_WATCH.md)
- [Controls and navigation](../UI_CONTROLS.md)
- [All apps](README.md)

## Short looks at a recording

After a successful `celliq replay-end` checksum check, run `celliq looks`.
Use a complete CU8 recording centred on one channel. The decoder takes
separate windows of about 1 ms with varying gaps. At 16 MS/s each window
contains 16,380 I/Q pairs before filtering. Every window is filtered on
its own. The command leaves the live survey and receiver calibration alone.

Two windows must agree on PCI, duplex, timing and frequency offset. The
command gives the latest sync level per SSS tone in dBFS. Multipath and
receiver gain affect it. The command reports resource blocks and antenna ports only after two matching
broadcasts with advancing frame numbers. Zero for either field means unread.
Short recordings can miss both sync symbols or the broadcast. A count of
zero gives no evidence that the band is empty. This mode reads no SIB1.
