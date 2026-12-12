# DOG COLLARS (exp atemos): Garmin Atemos collar fixes on MAP

A LABS experiment that receives the position bursts of Garmin Atemos K5 and KT15 dog collars and puts each
collar on MAP. Receive only. Protocol from garmin-atemos by spicemank (MIT, commit 6d12372), credited in
`docs/THIRD_PARTY_NOTICES.md` with its licence in `LICENSE.garmin-atemos`.

## Where it lives

- LABS, row DOG COLLARS (`exp_atemos.c`), the same pattern as RS41 SONDES: start, poll, live lines, OPTIONS.
- OPTIONS: CHANNEL, AUTO or one of the five. Console: `exp atemos start 3` or `exp atemos start auto`.
- MAP: each collar is a node `COLLAR <addr>` on the mesh layer, through `ls_extnodes` (source `GA`, id channel
  and address). MAP already draws that store, so MAP needed no change.
- WARDRIVE reads `ls_extnodes` as Meshtastic nodes, so it now skips every source but `MT`.
- WHAT IS THAT: curated row `atemos` (169.4125 to 169.4625 MHz, 2FSK 2500 Bd, 1116 Hz deviation, 41.6 ms bursts,
  ITU region 1).
- Not FOX HUNT: a collar sends its own GPS fix, so there is no bearing to take. The receive-only experiment and
  MAP's node layer already do the rest, without a new app.

## Which receiver hears 169 MHz

| Receiver | 169.4 MHz | Used here |
| --- | --- | --- |
| LR2021 | Inside its datasheet sub-GHz range, 150 to 960 MHz (`ls_lap_radio_hw.c`); the measured reach starts at 104 MHz | Yes: its GFSK packet engine |
| SX1262 | Inside its datasheet range, 150 to 960 MHz | The same session, without the LR20xx pulse shape. Never tried |
| RTL-SDR | R820T tunes 24 to 1766 MHz; one 250 kS/s capture covers all five channels | No. It needs an I/Q demodulator on the P4 (upstream `receiver.py`), and the T-Display image has about 1 KB free |

The collar is a Si446x sending 24 bits of preamble (1010...), sync 0xA5 and 9 body bytes, MSB first, at 2500
symbols/s GFSK (BT 0.5), deviation 1116 Hz, no whitening, no Manchester, no radio CRC. The session:

- 2500 bps, 1116 Hz deviation, filter `ls_lora_fsk_bw_snap(12000)`.
- 16-bit sync `0xAAA5`: the last preamble byte plus 0xA5. A bare 8-bit sync would trigger on noise ten times
  a second at 2500 bps; 16 bits about once every 26 s, and the checksum throws those out.
- Fixed 9-byte payload, no CRC, no whitening. Pulse shape 0x05 on an LR2021, as RS41 uses.
- The preamble detector stays off: with 24 preamble bits and 8 of them inside the sync, a 16-bit detector
  would leave no margin.

## Channels

169.4125, 169.4250, 169.4375, 169.4500, 169.4625 MHz. AUTO stays 6 s on a channel, then moves on, until a burst
passes the check; it then holds that channel until 60 s pass with none. A collar sends every 2.5, 5, 10, 30 or
120 s, so AUTO finds the fast ones; for a 30 or 120 s collar pick its channel.

## The burst

Bytes b0..b8 after the sync:

- b0 address (one byte; it can repeat across collars, so the node id also carries the channel).
- 17 low bits of latitude, 19 low bits of longitude, unit 360/2^24 degree.
- GNSS quality, behaviour (parked, moving, on point, treed), battery bucket times six plus the interval.
- A 10-bit check over b0..b6 and b7>>2: register 0x5FA, polynomial 0x712, reflected. Bits 4:2 of b7 must be 0.
- A body that also passes the extended-reply CRC pair is not a position; those count as OTHER.

The high bits are missing: latitude repeats every 2.8125 degrees, longitude every 11.25. The board takes the
alias nearest its own position (live fix, last fix or HOME, `ls_location_here`). That is the right one while the
collar is within about 156 km north to south of the receiver; a collar's VHF range is far less. With no board
position a burst is counted and shown but not placed on MAP.

## Proven

| What | How | Result |
| --- | --- | --- |
| Upstream vector `4291a2c5678da001ef`: check 0x1ef, raw 0x12345 and 0x45678, moving, 10 s, 51-75 % | `bench/tests/test_atemos.c` | pass |
| Nearest alias: (-3.4, -16.4) gives -4.0250086784, -16.4000129700; across the antimeridian 174.8499870300; 2.8 km from (-4, -16.4) | `test_atemos` | pass, to 1e-9 degree |
| Every one-bit flip of the position and version vectors refused; reserved bits refused; the version reply is extended, not a position | `test_atemos` | 144 of 144 refused |
| Synthesized GFSK I/Q (50 kS/s, BT 0.5, 1116 Hz deviation, +900 Hz offset, noise), two bursts among random bits, through a discriminator and a model of the packet engine (16-bit sync, 72 bits) | `test_atemos` | both bodies decoded and placed |
| Random bit stream, 4,000,000 bits (27 min of air) | `test_atemos` | 69 sync matches, 0 passed the check |
| 4,000,000 random 9-byte bodies | `test_atemos` | 477 pass as positions (1 in 8,386; 1 in 8,192 expected) |
| WHAT IS THAT on a 2500 Bd 2FSK burst at 169.4375 MHz in Germany | `test_sigid_eval` | atemos top1 3/3, 0 failed checks |
| `bench/size_gate.ps1 t-display-p4` | host | PASS, 4,717,664 B, 928 B free. The experiment builds into the `experiments` module (`modules.json`), 175,472 B on the storage partition; the main image paid 352 B for this commit (PACKS mark, here table, WARDRIVE filter, module exports) |
| `bench/ramgate.py --config t-display-p4` | host | PASS, +304 B over 2cabc7cee, unchanged by this commit |
| `bench/verify.ps1 -Level host` | host | 654/655. `test_lap_services26_examples` passes 8 of 8 run alone. `test_lssim_rs41` tap points moved for the 14-tile LABS grid |
| Experiment, lr433 and screen tests with the new experiment registered | `test_experiments`, `test_exp_lr433`, `test_tui_screens` | 15/15, 18/18, 209/209 |

## Not proven yet

- No collar heard: nothing about the radio session is proven on air. The I/Q test models the chip's demodulator;
  the LR2021's own sensitivity and timing on a 24-bit preamble at 2500 bps are untested.
- The SX1262 session was never started.
- These collars are a European model (169.400 to 169.475 MHz). US Alpha collars use other channels and a format
  nobody has decoded; this does not hear them.
- Extended replies and 18-byte large reports are counted as OTHER, not decoded.
- The 153 MHz entries upstream found in the firmware table are not listened to.
- AUTO can miss a 30 or 120 s collar for minutes.
