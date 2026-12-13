# BUG HUNT on the node (SD app since fw 0.10.0)

LakeShark's BUGHUNT, the receive-only sweep for hidden trackers and bugs, on the T-Beam 1W2. Since fw 0.10.0 it is
an SD app (SDK.md): `/apps/BUGHUNT.elf`, built from `sdk/apps/bughunt`. The detection is LakeShark's own:
`bh_core.c`, `bh_tags.c`, `bh_hunt.c` and the 802.11 parser byte for byte from `app-sdk/apps/bughunt`, and
`test/run_bughunt_test.py` runs LakeShark's core test on them (17 of 17). `bughunt.c` is the radio side and
`bhui.c` the screens. The main menu's BUG HUNT entry opens the app; without the file on the card it says so.

The 0.15.0 BUGHUNT ELF calls the firmware's shared SWEEP classifier for BLE names and signature findings.
Install the rebuilt `BUGHUNT.elf` on SD after updating the firmware to use the shared labels.

Console: `bughunt ARGS` (or `bh ARGS`) opens the app when it is not open and runs `app do ARGS`, so the old
commands below still work.

Nothing transmits. Put your own phone in airplane mode first: it sends in the same bands.

## What listens

| Source | On the node |
|---|---|
| RF | The LR2021 in GFSK receive with its 512.8 kHz filter, stepped through the band plan: cell uplinks (US: B12, B13, B5; AR: B28, B5, B8), ISM 315, 433.92 and 902-924 MHz, the UHF bug band 400-470 MHz (ROOM only) and 2.4 GHz energy on the HF input. Each look is what LakeShark's LR20xx scanner does: standby on the crystal, CalibFE when the tune moved 20 MHz, SetRfFrequency, SetRx, 300 us, GetRssiInst. So levels are the chip's dBm, and the core's "strong" and "close by" mean what they do on LakeShark |
| Bluetooth | The S3's passive observer (the same one WARDRIVE uses) feeds the tag engine: AirTag / Find My, SmartTag, Tile, Chipolo, Google Find Hub and the rest of LakeShark's list, with rotating addresses followed. GPS fixes go to it, so "moved with you" counts distance |
| Wi-Fi | Not fed. The S3's Wi-Fi belongs to the wardrive and the PAD route; the core gives no Wi-Fi verdict without frames |

One pass of the US ROOM plan (85 steps: 65 sub-GHz, 20 at 2.4 GHz) takes about 250 ms: 165 ms of sub-GHz looks,
44 ms at 2.4 GHz and 17 ms for each switch of input (`BS` lines show it).

The OLED's I2C bus reads as bursts in sub-GHz (PROTOCOL.md, `screen`), so the sweep never listens while a frame
goes out: about once a second, between passes, it asks the OLED for one frame and goes on when the panel says the
frame is out. The finder does the same four times a second.

## The app

BUG HUNT sits after WARDRIVE in the main menu. Its first page lists SWEEP, FINDINGS, HUNT, a STOP row while a
job runs, and CONFIG (kept with `napp_prefs`, NVS namespace `napp`, key `BUGHUNT`; the settings of fw 0.9.0 are not
carried over). BACK goes up one page; a sweep or a hunt that starts brings its page up.

- **SWEEP**: OK starts ROOM or CAR (RIGHT switches before the first sweep; CONFIG sets the times and region). The
  screen is LakeShark's timeline: a row a band, a column a time slot of the sweep, filled where a step rose over
  its own noise line; the strongest level per band on the right; passes and tags at the bottom. OK opens FINDINGS
  while it runs. When it ends: LEFT sweeps again, OK the findings.
- **FINDINGS**: the core's verdicts, most important first, with its confidence. OK opens one: its title and what
  it means. OK there hunts it (a frequency verdict on the radio, a Bluetooth one by its address).
- **HUNT**: the level, big, with the strongest so far; a meter whose range steps up 20 dB at a time as you close
  in; the last 24 s as a trace; bursts counted and their spacing (a tracker checking in every two minutes). HUNT
  with no finding picked listens on SUB-GHZ's frequency.
- **CONFIG**: SWEEP (ROOM, CAR), ROOM TIME (2, 4, 8 min), CAR TIME (10, 15, 30 min), REGION (US, AR, US+AR),
  2.4 GHZ (on, off).

ALT held stops a sweep; a stopped sweep still gives its verdicts.

## Changes from LakeShark's app

- The finder feeds every RSSI read (one every ~2 ms) to LakeShark's level and burst maths, as LakeShark does; no
  averaging, so a short keyed burst is not smoothed away.
- The finder's floor is the middle of its first half-second of reads (or the sweep's floor for that step, when one
  has run since boot and is higher), and a burst is a read 15 dB over it. One read of noise swings about 16 dB
  (-102 to -86 dBm at 420, 433.92 and 446 MHz in testing), and noise power per read is exponential: from the
  plan's -108 dBm, or the sweep's floor (which follows the lowest reads), noise alone counted 25-40 bursts a second
  on 420 and 446 MHz where nothing sends; 10 dB over the middle still crossed about once a second; 15 dB over it
  counted none in 30 s on 420 MHz.
- No TAGS tab, MINE / WATCH marks, direction plot, DUAL or SDR tools yet; no Wi-Fi.

## Not yet tested

A real GPS tracker or bug, the CAR timings, the AR region, and a tag following the node long
enough to raise TAG FOLLOWS.
