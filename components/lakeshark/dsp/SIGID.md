# SIGID: what is that signal

WHAT IS THAT on the waterfall listens for 600 ms, then names the signal. It gives a confidence and the reasons.

## How it decides

- `sigid.c` measures the I/Q:
  - class: CW, OOK, 2FSK, 4FSK, LoRa, FM, AFSK, DBPSK, wide, ASK
  - width, symbol clock, deviation, tone spacing
  - burst length and gap, duty
  - LoRa SF and bandwidth
- `sigid_pack.c` scores every pack row on:
  - class
  - clock: within 3%, 8% or 15%
  - band: exact channel, within 2 MHz, within 20 MHz
  - width, pattern, burst ms, gap, deviation, tone spacing, LoRa SF/BW
  - country or ITU region
  - the row's prior
- A row for another country or ITU region is dropped. With no country known, the row is kept unscored.
- Nearby sites raise a row of the same family:
  - +16 for an installed pack licence within 80 km (the 4 nearest systems of each kind)
  - +16 for an FCC licence from an installed LIC pack within 80 km and 3 kHz (`core/LS_ULS.md`); the reason names its callsign
  - +20 for a channel learned here before
- A site with no matching row becomes a `site-<family>` candidate.
- Two families within 2 points of each other both lose 8, and the leader's reasons say `also fits <id>`.
- Class unknown but in bursts on a known band: band-only rows still match, from a low base, marked `class unclear`.
- OOK burst length is measured per symbol, so `ms=` is not scored for OOK.

## Pack format v2

`id|label|MHz list or ranges|BW Hz|classes|rates Bd|any/burst/continuous|ext|source`

- `classes`:
  - a comma list of class names
  - `*` means band plan only, so the measured class is kept
- `ext`: `-` or `k=v;k=v`
  - `ms`, `gap`, `dev`, `sp`, `sf`, `lbw`: ranges
  - `cc`: country list
  - `itu`: regions
  - `fam`: family
  - `w`: prior, 0 to 12
- A bad row is skipped and counted in `pack_skipped`. The rest of the pack still loads.
- Packs larger than 256 KiB are refused.
- Card order:
  1. `/sdcard/sigid/sigs.txt`
  2. `/sdcard/lakeshark/packs/sigid.bin` (the DATA pack)
  3. the 28 built-in rows

## Data

- `data/sigid/make_pack.py` merges three files into `sigid_pack.txt`. A later layer wins on the same id.
  - `sigs.txt`: the 28 rows built into the image
  - `curated.txt`: 156 rows, each citing its public spec or regulation
  - `rtl433.txt`: 336 ISM device rows made by `rtl433_rows.py` from rtl_433 `src/devices` (GPL-2.0-or-later). The 6 files without an or-later grant are left out.
- Pack: 497 rows, 82,106 bytes (with the `atemos` collar row).
- Families covered:
  - weather 114, ISM 97, TPMS 38, remotes 28, meters 27, alarms 23, key fobs 16
  - pagers, P25, DMR, NXDN, dPMR, TETRA, EDACS, SmartNet, MPT1327
  - LoRaWAN, Meshtastic, MeshCore, LoRa APRS, ELRS, Sigfox, Z-Wave, wM-Bus, Wi-SUN
  - airband, ACARS, VDL2, ADS-B, UAT, ELT
  - AIS, DSC, marine, NOAA, APT/LRPT, radiosondes, GOES DCS
  - ham FM, packet, APRS, D-STAR, YSF, M17, CW beacons
  - rail, FRS/GMRS, PMR446, MURS
  - GSM, LTE, DECT, broadcast FM/DAB/TV
- Never used: RadioReference or RepeaterBook data.

## Proven

| What | Where | Result |
| --- | --- | --- |
| Labelled synthetic captures, 42 cases x 3 noise/offset variants, old engine + old 28 rows | `bench/tests/test_sigid_eval.c` | top1 50/126 (40%), top3 65/126 (52%) |
| Same captures, new engine, 28 built-in rows | host | top1 53/126 (42%), top3 71/126 (56%) |
| Same captures, new engine + 496-row pack, country known | host | top1 120/126 (95%), top3 126/126 (100%) |
| Same, no country | host | top1 117/126 (93%), top3 126/126 (100%) |
| Learned P25 site names its NAC and SYSID; licensed FM site names its licensee; licensed DMR site lifts dmr; P25 rows drop in DE; bad rows skipped | `test_sigid_eval` site checks | 5/5 pass |
| Existing fixtures (real MeshCore advert, LR pulses, confusion matrix) | `test_sigid` | 0 failed checks |
| The eval under a UBSan trap build | host | clean |
| Pack parser, 5,000 mutated packs under UBSan | host | clean |
| `bench/ramgate.py` on the T-Display ELF | host | PASS, +240 B internal RAM over baseline |
| `bench/size_gate.ps1 t-display-p4` | host | PASS, 4,718,048 B, 544 B free (sigid files at -Os) |
| Licensed paging site names the carrier on a POCSAG capture; site reasons carry the callsign | `test_sigid_eval` | 0 failed checks |
| 497-row pack with the `atemos` row and a 43rd case (2500 Bd 2FSK burst at 169.4375 MHz, DE) | `test_sigid_eval` | atemos top1 3/3; all cases top1 123/129 (95%), top3 129/129 (100%); 0 failed checks |

## Not proven yet

- Real over-the-air captures with a known answer. The accuracy above is on synthetic captures.
- Misses still open:
  - a 433.92 MHz OOK weather sensor and a remote both rank `key-ook` first
  - without a country, LoRaWAN ranks the bare LoRa class first
- `sigid_board_context` filling country, learned and licensed sites on the board.
- The identify card's new who and why lines on the panel.
- The T-Display image fits with 1,280 B free after LS_ULS. Any later feature needs room made first.
- The pack installs as `sigid` (DATA). Until it is installed, a board has the 28 built-in rows only.
