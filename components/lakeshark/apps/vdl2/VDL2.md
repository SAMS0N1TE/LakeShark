# VDL2

VHF Data Link mode 2: D8PSK at 10.5 ksym/s on 136.600 to 137.000 MHz,
AVLC frames, ACARS carried inside them. It is part of the ACARS app: tune
ACARS mode to a frequency from 136.600 to 137.000 MHz (the VDL2 channels sit
there, for example 136.650 and 136.975) and the same message list fills from
the SDR's I/Q instead of the AM audio path.

Credit and licence of what was
ported: `UPSTREAM.md` and `docs/THIRD_PARTY_NOTICES.md`.

## What goes where

| Decoded | Goes to |
|---|---|
| ACARS message in an AVLC I-frame (BCS check good) | the ACARS list (`acars_app_post`), and the decoded timeline as `LS_DECODED_ACARS` with the channel frequency set, so the learned channel database sees it |
| Aircraft position in an XID location parameter | the ADS-B aircraft table (source bit 4), so MAP draws it |
| Ground station position in an XID | one rate-limited timeline entry |

Files: `apps/vdl2/` (decoder core, no firmware dependencies, builds on the host),
`rx/rx_vdl2.c` (RX head plugin, id `vdl2`), `apps/fm/app_fm.c` (picks the
plugin when ACARS mode sits on a VDL2 channel).

## Signal path

0. Inputs of 252 kS/s and up are box-averaged by the integer factor down to
   about 126 kS/s first (an RTL at 256 kS/s halves, 1.05 MS/s divides by 8).
1. DC block (frozen while a burst is running), 4-pole Butterworth low-pass at 9.5 kHz.
2. Linear resample to 105 kS/s (10 samples per symbol).
3. Search: noise-floor power gate (floor learned over the first 400 samples,
   and re-learned when something holds the gate open for 17 ms, such as an
   adjacent carrier), then a preamble match on the 16 symbol cumulative phase
   pattern with a quarter-sample fine scan. The phase is only computed while
   the gate is open.
4. Symbols: cubic interpolation at the symbol instant, decision-directed
   phase and frequency loop, differential D8PSK decision, Gray map,
   descrambler.
5. Header (25 bits, single error correcting), block deinterleave, RS(255,249)
   per block with erasures, HDLC unstuff, FCS, AVLC parse.
6. After a frame decodes, a slow carrier correction nudges the next burst's
   starting frequency (this is the receiver's own offset, not the aircraft's).

Input rates 105 kS/s up to 4 MS/s, u8 (RTL), s16 (LR2021) or float.

## Proven table (host)

`bench/tests/test_vdl2.c` 19/19, `bench/tests/test_rx_vdl2.c` 4/4, both also under the UBSan trap build.

| Check | Result |
|---|---|
| Clean burst at 125000 (float, s16), 256000 (u8), 240000 (u8), 250000 (s16), 1050000, 105000 S/s | decodes |
| Text 1 to 900 bytes (1 to 5 RS blocks) | decodes |
| Carrier offset | reliable to about 2.5 kHz either way (10 of 10 from -3.5 to +2.5 kHz at 28 dB; +3.0 kHz 7 of 10, +3.5 kHz 5 of 10) |
| Timing offset, DC offset 0.05, 900 byte frame at 20 and 50 ppm | decodes |
| Two frames in one burst | both |
| Echo at 0.25 amplitude (-12 dB) | decodes at 0.5, 1.0, 1.5 symbols delay, lost at 2.0 and 2.5 |
| 30 s of noise | 0 frames (a few sync hits, none passes the header check) |
| Strong constant carrier for 0.3 s, then a burst, at 125 and 256 kS/s | decodes (the noise gate re-learns) |
| Header single-bit error | corrected |
| RS: 3 errors, erasures plus errors | corrected; 5 errors rejected 87% of the time by RS, the rest by FCS |
| ACARS list, timeline entry with frequency, MAP position through the real plugin | pass |

Decode rate against SNR, 100 random ACARS frames per point (30 to 230 text
bytes, random carrier offset within 2 kHz, random timing), SNR measured in a
10.5 kHz bandwidth, raised-cosine pulse:

| SNR (dB) | 14 | 16 | 18 | 19 | 20 | 21 | 22 | 24 | 28 |
|---|---|---|---|---|---|---|---|---|---|
| float, 125 kS/s | 0% | 3% | 55% | 89% | 95% | 100% | 100% | 100% | 100% |
| u8, 256 kS/s (RTL) | 0% | 2% | 63% | 88% | 95% | 99% | 100% | 100% | 99% |

The cliff at 18 to 19 dB is the RS code (3 byte errors per block) meeting the
noise bandwidth of the plain low-pass. An 11 ms lead-in of noise (120 symbols) now
precedes each generated burst (the noise gate needs it to learn its floor), so
these points are not comparable frame for frame with the first sweep.

## Board (T-Display-P4 with LR2021 and an RTL-SDR)

| Check | Result |
|---|---|
| Universal image flashed, module `vdl2` listed and loaded from storage | pass (13,264 B, read 18 ms, link 6 ms, init 0 ms) |
| FM app, ACARS mode, 136.975 MHz: head attached, RTL I/Q at 256 kS/s u8 | pass, `status` shows `acars: msgs=0 bad_crc=0 synced=1`, no dropped bytes, `fm_rx` stack 12.9 KB free |
| Listening on the VDL2 head at 136.975 MHz, about 5 minutes | no frame decoded, no crash, no false sync in the last 90 s (`synced` stayed at 7) |
| CPU busy with the first decoder: core 0 31%, core 1 68% (plain NFM listening: 32 to 36% and 16 to 19%) | the noise gate never closed; fixed on the host |
| CPU busy with the final decoder: core 0 31 to 32%, core 1 21 to 22% | about 3 to 5% of core 1 for the VDL2 head over NFM listening; 0 B dropped on the USB I/Q ring |
| First `freq tune 136.975` after a boot (before the fix) | ended on 131.550: the FM app applied its saved ACARS frequency over the list route, for every ACARS list entry; a second `freq tune` stuck |
| `freq tune 136.975` (the VDL2 CSC list entry) | lands in ACARS mode on the VDL2 head |
| `freq tune 136.725` and `136.775` (not list entries) | land in plain NFM listen, so those two channels are reached with the ACARS CHANNEL option |

No real VDL2 burst was heard: the antenna was on MMCX1 and the RTL
heard little on airband.

## Not proven

- No real VDL2 signal has been decoded. The generator is written from the same
  published constants the decoder uses, so a shared misreading would pass every
  host test. The first real burst is the proof.
- The transmit pulse is assumed to be a full raised cosine (alpha 0.6). The
  reference receiver this was ported from only low-pass filters and works on
  air, which fits that shape, but the spec text was not read. The generator has
  a root-raised-cosine option; it is not characterised.
- The learned channel table reads the timeline events this decoder publishes, with the channel frequency set as its format asks. The pair was never run together.
- Sensitivity on real signals, adjacent-channel and VHF AM interference.
- LR2021 (S16) path through the plugin: only the host decoder with s16 input.
- Carrier offsets beyond about 3 kHz need the SDR's ppm correction.
- The first-tune fix has run on the host only; the board still needs a check that the first `freq tune 136.975` after a boot stays on 136.975.

## Size

Measured with the first-tune fix and the constant Reed-Solomon tables.

| Build | Result |
|---|---|
| t-display-p4-universal (modules on) | image 4,717,600 B, 992 B free of the 4,718,592 B slot (base `ebe6719c3`: 4,717,648 B, 944 B free; the export table packing gives back 3,348 B, the stubs, plugin and first-tune fix take the rest); module `vdl2` 13,264 B, 2 imports |
| ramgate, universal | internal statics 67,152 B (base 66,992 B, +160 B), budget 88 KB, PASS |
| t-display-p4-lr (modules on, decoder in the module) | image 4,522,784 B, 195,808 B free, ramgate 63,088 B PASS |
| p4-nano (no modules, decoder in the image) | image 3,436,608 B (+1,232 B), fits its 9 MB slot, ramgate statics 80,840 B PASS |
| PSRAM per attach | 30,960 B decoder state plus a small plugin block, freed on detach |

The Reed-Solomon, log and CRC tables in `vdl2_rs.c` are `static const` flash
tables (1,280 B) with no start-up fill. Measured on the object for the RISC-V
target: bss 1,281 B before, 0 after; text and read-only data 1,690 B before,
2,794 B after. Only a build without modules (p4-nano) links the decoder into
the image, and its image grew 1,232 B. The ramgate figure of that build did not
move (80,840 B before and after), so the RAM saving is shown on the object, not
by the gate.

## Tests

```
cmake --build <hostbuild> --target test_vdl2 test_rx_vdl2
```

The first-tune fix is covered by `test_fm_lr_runtime` (explicit tune on a live
receiver, before the receiver opens, a plain tune that stays with the current
mode, a newer mode request that drops a stale tune, locked and AIS landings)
and `test_fm_mode_handoff` (the tune follows the pending mode once, a later
mode request discards it, the scanner and 0 Hz take none).
