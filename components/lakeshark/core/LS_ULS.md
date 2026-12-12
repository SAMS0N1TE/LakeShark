# LS_ULS: who is licensed on a heard frequency

A heard frequency the board cannot name gets the nearest FCC licensee on it, from an installed LIC pack:
callsign, licensee and distance. Offline, US only, and only from packs the user installed in PACKS.
The board never downloads by position.

## Where it shows

- WHAT IS THAT (sig-id): a licence becomes a site in the board context (`main/ls_sigid_ctx.c`, `add_uls`).
  The reason line reads `licensed <callsign> <km> km away` and `who` is the licensee.
  An individual's licence shows as `individual licence`, `service <code>`, never a name.
- FREQS, landscape detail column: `LIC   <callsign> <licensee> <km> km`, with `+` when more licences
  share the channel within reach (`scr_freqs.c`, cached per entry).
- Search: within 80 km and 3 kHz for sig-id, 120 km and 1.5 kHz for FREQS.
- PACKS: a magenta `L` after the seven kind letters, and `L LICENCE` in the KINDS legend, marks a region with
  licence packs. Its second line ends `L: FCC licences name heard frequencies` (`scr_packs.c`).

## Packs "here"

`HERE_MAX` in `main/ls_packs.c` is 32, up from 16. With every pack in the catalog installed, the most
packs over one US point is 27 (western Massachusetts, with the 0.45 degree margin) and 21 without the margin,
on a 0.25 degree grid over 18 to 72 N, 180 to 60 W. 1,173 grid points had more than 16 and none more than 32.
Each entry is 36 B in PSRAM, so the change costs 576 B of PSRAM and no internal RAM.

## Audit: what was labelled offline before

- FREQS has no RadioReference data. Its built-in set is 32 channels (air, marine, CB, PMR446, ISS, ISM, LoRa,
  weather satellites). Banks are the user's own or the learned bank.
- `lm-us-*` packs hold P25, DMR and NXDN systems plus public-safety analog (services PW PA PB GP SP YP YW PX).
  Business analog (IG), paging and mobile-only channels are not in them.
- Sig-id named a licence only from the 10 nearest systems within 80 km, taken from a cache of the 32 nearest
  of each kind. In a city the matching system was rarely among them.
- The sigid pack's band-plan rows (itinerant, MURS, FRS/GMRS, NOAA, marine, pagers) give a service, not a licensee.

Test list (`data/uls/uls_audit.py`), six cities
(Miami, Chicago, Los Angeles, Dallas, Seattle, Billings):

- A: 50 commonly heard channels per city (itinerant, MURS, GMRS/FRS, NOAA, marine, AIS, rail, pagers, MED,
  airband, 800 MHz, ham, ISM): 300 lookups.
- B: 40 ULS base frequencies within 25 km of each centre, fixed seed: 240 lookups. Sampled from ULS itself, so
  "with ULS" here measures that the lookup works, not coverage.

| list | n | named before | service only before | unknown before | named, 4 nearest per kind | named with ULS | unknown with ULS |
|---|---|---|---|---|---|---|---|
| A | 300 | 4 (1%) | 186 (62%) | 110 (37%) | 12 (4%) | 139 (46%) | 44 (15%) |
| B | 240 | 13 (5%) | 4 (2%) | 223 (93%) | 31 (13%) | 240 (100%) | 0 (0%) |

- Still unknown in A: airband unicom 122.8, marine ship channels 156.45 and 157.1, pagers 152.24, 152.48 and
  929.6125, and a few VHF business channels in some cities. Ship, aircraft and most paging licences are not
  site-based in ULS.
- Service-only rows that stay service-only (MURS, FRS/GMRS, NOAA, CB, ham, ISM) are licence-by-rule or not in
  these files; that is the right answer.
- Which licence: B's known licence is first 124/240 (52%) and in the top 3 178/240 (74%). The rest share the
  channel with a nearer licence: ULS cannot say who is on the air, only who may be.

## Pack

`uls-us-<st>[-n].bin`, kind `LIC`:

- 64 B header, a page index (first frequency of every 256 records), 12 B records sorted by frequency
  (hz, coarse lat/lon, site, mode, class), 16 B sites, 20 B licences, a string table.
- Generator `data/uls/uls_lic.py`: FCC ULS l_LMpriv, l_LMcomm and l_paging,
  25 MHz to 1 GHz, active licences. GMRS (ZA) and amateur (HA HV HB) refused by service. Individuals keep
  only service and flag. Sites outside their state dropped or sign-fixed, and logged. Bad boxes refused
  (box_check.py), as for `lm-us-*`. Packs over 1.5 MB split by area.
- Build: 68 packs, 41,239,508 B, 1,809,600 records, largest 1,369,159 B (`uls-us-tx-2`).

## Lookup

- `core/ls_uls.c`: checks every header offset against the file size, binary-searches the page index,
  reads 32 records (384 B) at a time until the frequency passes, keeps the best 8 by distance plus 1 km per
  100 Hz off, then reads their sites and licences. One file open per pack.
- `main/ls_packs.c` `ls_packs_licensees`: every installed LIC pack "here" (box holds the position, then within
  0.45 degrees), merged nearest first.
- LIC packs count as "here" but `ls_packs_scan` never reads them as frequency text, and "install around" never
  takes them.
- Sig-id's text-pack lookup now asks for the 4 nearest systems of each kind within 80 km, instead of the
  10 nearest of all kinds.

## Proven

| What | Where | Result |
| --- | --- | --- |
| Generator round trip on a synthetic ULS set: exclusions, individual, sign fix, region drop, paging, mobile area, determinism, date keeping, box refusals | `data/uls/test_uls_lic.py` | PASS, 10 records, 582 B fixture |
| Every record of the 68 real packs read back | `uls_lic.py` round trip | 1,809,600 of 1,809,600 |
| Reader on the fixture: known licences, distance order, GMRS/expired/misplaced absent, tolerance, bad arguments | `bench/tests/test_ls_uls.c` | 6/6 pass |
| 5,000 truncated or mutated packs | `test_ls_uls` | no crash, also under a UBSan trap build |
| Big pack (125,000 records, 2.5 MB) | `test_ls_uls` | 379 us, 30 reads, 3,852 B a lookup; 4,000 co-channel records: 569 us, 151 reads |
| Real packs, 240 known licences in six cities, all overlapping packs | `test_ls_uls` with `LS_ULS_PACK`, `LS_ULS_LIST` | top1 122/240, top3 173/240; 25 to 106 reads a lookup |
| LIC catalog rows: accepted only alone with a `.bin` path, placed by box, looked up, never scanned as text; mixed rows refused | `test_fault_packs` | 22/22 pass |
| The same catalog on the pre-LANG parser skips the LIC row | `test_fault_packs_old` | 15/15 pass |
| Licensed paging site names the carrier on a POCSAG capture; licensed FM site shows its callsign | `test_sigid_eval` | 0 failed checks |
| TUI screens with the FREQS licence line | `test_tui_screens` | 209/209 pass |
| Audit table above | `data/uls/uls_audit.py` | see table |
| `bench/size_gate.ps1 t-display-p4` | host | PASS, 4,717,312 B, 1,280 B free (605c5ed10: 4,718,048 B, 544 B free). Paid for by moving `apps/fm/fm_hf.c` (settings, labels), `audio/tone.c` (UI beeps) and `apps/p25/grant_follower.c` (grant bookkeeping) to -Os |
| `bench/ramgate.py --config t-display-p4` | host | PASS, +304 B over 2cabc7cee (+64 B over 605c5ed10) |
| `bench/verify.ps1 -Level host` | host | VERIFY OK, 654/654 tests |
| Most packs over one point, all installed, 0.25 degree grid | pack index scan | 27 with margin, 21 without; none over 32 |
| 30 overlapping installed packs all count as here; none at a far point | `test_fault_packs` | 23/23 pass |
## Not proven yet

- Nothing on a board: no SD read timing on the P4. 25 to 150 small reads a lookup is an estimate from the host.
- A state install takes the LIC packs with the others; "install around" never does.
- A later catalog with more overlapping packs could pass 32 again; the grid scan above has to be rerun then.
- Microwave (l_MW) left out: point-to-point links above 1 GHz are not heard on these receivers.
