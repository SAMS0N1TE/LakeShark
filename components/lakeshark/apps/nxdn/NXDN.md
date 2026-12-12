# NXDN receive

NXDN48 (4800 bps, 2400 baud, 6.25 kHz) and NXDN96 (9600 bps, 4800 baud,
12.5 kHz) 4FSK, receive only.

## Where it shows

- No new app. P25 screen, DMR page (`6`), key `N` or the NXDN button: the
  page swaps to the NXDN view. `N` again goes back to DMR. `1` or ESC is P25,
  `R` is the radio picker, `V` turns voice on or off.
- The view shows the rate (NXDN48 or NXDN96), lock, RAN, polarity, the call
  (TG or unit, source, live or ended, clear or encrypted, length, last
  message), the site (system and site code from CAC/SITE_INFO) and counters
  (frames, SACCH, FACCH, voice frames).
- Both C4FM paths feed it: the dongle path in `app_p25.c` and the LR2021 I/Q
  path in `p25_lr_iq_run.inc` (while the DMR page is up, same gate as DMR).
- It only decodes while the view has been drawn in the last 2 s. Leaving the
  view stops it with no leave hook.

## Module

- T-Display (`CONFIG_LS_APP_MODULES`): module `nxdn` in
  `components/apps/modules/modules.json`, built `-O2
  -fsingle-precision-constant`. The firmware keeps two stubs in
  `components/apps/tui/ls_mod_stubs.c`: `nxdn_samples` (sample path, never
  loads) and `nxdn_view_draw` (loads). The page's keys stay in the
  firmware (`scr_p25.c`): `N` and `V` are two bits of `s_nxdn`, and the voice
  bit goes to the module on each draw. With the module missing, the page
  stays on DMR.
- The module carries its own copy of mbelib (`nxdn_mbe.c` includes the
  Phase II `mbelib.c` and `ambe.c`, module builds only) and its own
  codeword decoder (`nxdn_vcw.c`), so it imports only
  `audio_write_p25_voice` for voice. mbelib's `exit()` on a bad quality
  argument is compiled out there (the argument is always 3). The P25 screen draws the mini
  waterfall and maps the touch keys, so the module imports nothing for
  those either.
- Nano: the same sources are compiled into the firmware; `nxdn_mbe.c` is
  empty there and the Phase II mbelib is used.

## Size

| Build | Base ebe6719c3 | With NXDN | Change |
| --- | --- | --- | --- |
| T-Display universal image | 4,717,648 B | 4,718,176 B | +528 B, 416 B of the slot free |
| `nxdn.lsm` module (app storage) | none | 50,884 B | decoder, view, mbelib copy |
| Nano DSI image (decoder built in) | 8,171,488 B | 8,186,464 B | +14,976 B, 13% of the slot free |
| T-Display internal RAM statics | | | about +170 B (module table slot), 22.4 KB free |
| Nano internal RAM statics | 237,712 B | 237,776 B | +64 B, budget 250 KB |

What the T-Display firmware pays for: two stubs (`nxdn_samples`,
`nxdn_view_draw`), the NXDN button and branch on the DMR page, the `N` and
`V` keys, two module imports (`audio_write_p25_voice`,
`ls_chandb_board_nxdn`) and the module table row. `draw_dmr` is
`noinline`: when LTO inlined it, `draw()` grew past the point where it
inlines `deck_fill`, which cost 286 B.

## Why not dsd_dibit.c

The plan named `components/lakeshark/apps/p25/dsd_dibit.c`. That file only
has old NXDN sync-type comments and runs at the P25 rate. NXDN48 needs its
own 2400 baud RRC and timing, and both rates need frame timing the DSD path
does not keep. So NXDN runs as its own watcher next to `dmr_watch`, on the
same discriminator output.

## Pipeline

1. 48 kHz discriminator output from `dsp_pipeline` (C4FM mode).
2. Two lanes at once: NXDN48 (pairs averaged to 24 kHz, 51-tap RRC) and
   NXDN96 (48 kHz). Each lane has a Gardner symbol clock, a renamed copy of
   `dmr_symsync.c` (`nxdn_symsync.c`, the DMR one is inlined away).
3. Hunt: FSW correlation (rho >= 0.80, at most 3 slicer errors). When it
   is near, also tried at 7 offsets from 0.7 symbol early to 0.5 late (the
   clock is still pulling in on the first frame of a call, and settles half
   a symbol off on preamble dotting). Normal and inverted polarity. A hit
   found off the clock counts as strong only with 0 slicer errors.
4. Per frame, sampled at the nominal 10 samples a symbol from the sync, not
   at the clock's strobes: retime on the FSW, fit gain and DC on the FSW,
   track the DC forward through the frame (1/16 a symbol), then three passes
   of decision-directed gain plus a +/-16 symbol moving DC, then a timing
   fit over the whole frame: best offset, then a straight line through the
   best offsets of 24-symbol segments. The forward track is for the first
   frame of a call 1 to 2 kHz off: the demod's DC blocker is still settling
   then, and the DC moves about 1.7 levels across an NXDN48 header, which
   one DC for the whole frame turned into a slip of a whole level.
5. Soft dibits, LICH, descramble, SACCH, FACCH1, CAC, UDCH, Viterbi and
   CRCs, layer 3 (VCALL, TX_REL, SITE_INFO and names for the rest).
6. Each candidate decodes into a copy. Only a CRC pass (or a grid frame while
   locked) is committed, so false syncs inside payload never touch the call
   state.
7. Voice: 4 VCWs per voice frame, 36 dibits each. `nxdn_vcw.c`
   deinterleaves the 72 bits, Golay(24,12) and (23,12) decode with the PN
   mask on c1, unpacks the 9 AMBE+2 half rate parameters, then mbelib
   dequantizes and synthesizes 160 samples at 8 kHz for
   `audio_write_p25_voice`. Encrypted calls are muted, and so is a call
   whose running codeword error rate passes 0.096 (the Phase II rule).

## Proven on the host

Generator `bench/fixtures/nxdn_gen.c`: LICH, SACCH, FACCH1, CAC, UDCH,
scrambler, preamble (dotting and 0x5775FD), random payloads, RRC shaped
4FSK, white noise, frequency offset, clock error, inversion. I/Q goes
through the firmware's own `dsp_pipeline`. 6 calls of 12 voice frames per
point, 24 symbol preamble, NXDN48 at -300 Hz, NXDN96 at +700 Hz, +10 ppm.

`bench/tests/test_nxdn_fec.c`: 9 of 9 pass (all 128 LICH values, SACCH,
FACCH1, CAC, UDCH, layer 3, superframes, scrambler against the OP25 table).

`bench/tests/test_nxdn_over_iq.c`: 9 of 9 pass.

Codeword decoder against OP25's `process_vcw` (C++ Phase II code) on
20,000 codewords, half random, half valid with 0 to 3 dibit errors: the 9
parameters agree on all 20,000. The error tallies agree on 8,971: the Phase
II table keeps the error weight in its low bits and counts it with
popcount, so 3 errors count as 2 there; `nxdn_vcw.c` counts true bit
errors.

Random payloads. C/N in 6.25 kHz (NXDN48) or 12.5 kHz (NXDN96). Columns:
frames, SACCH CRC ok, FACCH1 CRC ok, voice codewords bit exact, calls seen.

| C/N dB | NXDN48 | NXDN96 |
| --- | --- | --- |
| 6 | 1, 1, 0, 0, 0/6 | 79, 60, 12, 21, 4/6 |
| 8 | 84, 30, 4, 5, 2/6 | 98, 96, 83, 78, 6/6 |
| 10 | 95, 85, 50, 57, 6/6 | 100, 100, 100, 96, 6/6 |
| 12 | 100, 97, 100, 95, 6/6 | 100, 100, 100, 100, 6/6 |
| 14 | 100, 100, 100, 98, 6/6 | 100, 100, 100, 100, 6/6 |
| 16 | 100, 100, 100, 100, 6/6 | 100, 100, 100, 100, 6/6 |
| 20 | 100, 100, 100, 100, 6/6 | 100, 100, 100, 100, 6/6 |
| 30 | 100, 100, 100, 100, 6/6 | 100, 100, 100, 100, 6/6 |

Voice with real AMBE+2 codewords (encoded by the OP25 encoder), parameters
after Golay FEC equal to the sent ones, percent of 288 codewords:

| C/N dB | NXDN48 | NXDN96 |
| --- | --- | --- |
| 6 | 0 | 39 |
| 8 | 12 | 85 |
| 10 | 67 | 98 |
| 12 | 95 | 99 |
| 14 | 99.7 | 100 |
| 16 | 99.7 | 100 |
| 20 | 100 | 100 |
| 30 | 100 | 100 |

No voice is muted from 12 dB up. Before the first-frame fix, NXDN96 lost
the header of one call at every C/N from 20 dB up (+700 Hz), muting 12
codewords until the superframe gave the call.

At 30 dB the synthesizer gives sound on 273 of 288 frames (NXDN48) and 274
of 288 (NXDN96); the rest are random parameters that are tones or erasures.

Other cases:

- No preamble at all: 6/6 calls, 100% of frames at 12, 20 and 30 dB.
- 25 dB with offsets: 2400 baud +600 Hz, 2400 baud -900 Hz +40 ppm
  inverted, 4800 baud +1500 Hz -40 ppm, 4800 baud -2000 Hz +20 ppm
  inverted: 20/20 frames, 8/8 FACCH1, 64/64 codewords, 0 muted each.
- First frame at 25 dB, +20 ppm: NXDN96 at -2 and +2 kHz and NXDN48 at -1
  and +1 kHz, both polarities on NXDN96, 4 seeds each: 24 runs, 0 frames
  lost, 0 codewords muted. The watcher before this fix lost 6 frames and
  muted 100 codewords on the same runs.
- Noise only, 23k symbols: 486 FSW hits, 0 frames, 0 calls.

## Not proven

- Over the air: nothing. No
  real NXDN signal was received. Bit order of the voice codeword in a real
  NXDN transmitter is OP25's (same `process_vcw` as P25 Phase II); a real
  call is the test.
- Board: not flashed, not run. CPU cost of the two lanes on the P4 is not
  measured.
- NXDN96 voice is decoded as half rate (EHR), 4 codewords per voice frame,
  as on NXDN48. Full rate (EFR) is not decoded; dsd-fme notes it has never
  been seen on air.
- Type-D (IDAS) and NXDN trunking beyond the layer 3 names: not decoded.
  Encryption: muted, never decoded.
- The real numbers above are from a generator written from the same reading
  of the standard as the decoder, plus OP25's encoders. Independent only
  where OP25 is.

## AMBE+2

`docs/TDP4_DECODERS.md` says AMBE+2 is "patent-encumbered, deliberately
absent" for DMR, and the DMR page says "Voice unavailable". P25 Phase II
already plays AMBE+2 half rate through the same decoder, and NXDN voice
goes through it too. NXDN voice is on and has a `V` toggle.

## Channel DB

NXDN is not wired to `ls_chandb` yet.
NXDN calls a weak no-op in `app_p25.c`:

    void ls_chandb_board_nxdn(unsigned ran, uint32_t tg);

It is called once per new (RAN, talkgroup) pair. The frequency is looked up
on the firmware side, so the module imports nothing more for it. To wire it,
add the strong one to `ls_chandb_board.c` (next to
`ls_chandb_board_dmr`), with the same tune check DMR uses:

    void ls_chandb_board_nxdn(unsigned ran, uint32_t tg)
    {
        ls_iq_control_status_t rx;
        p25_get_receiver_status(&rx);
        if (ran > 63 || !rx.effective_center_known || rx.tune_state == LS_IQ_RESULT_PENDING ||
            rx.tune_state == LS_IQ_RESULT_FAILED)
            return;
        ls_chan_obs_t o = { .hz = rx.effective_center_hz, .mode = LS_CH_NXDN, .cc = (uint8_t)ran,
                            .have = LS_CHO_CC };
        if (tg) { o.have |= LS_CHO_ID; o.id = tg; }
        observe(&o);
    }

`observe()` is the static helper `ls_chandb_board_dmr` uses in that file.

RAN goes in the colour code slot. The record has no room for NXDN's system
code (up to 17 bits, `sysid` is 16) or its site code (up to 12 bits, `site`
is 8), so those are not stored yet.

## Upstream

Parts of the decoder (scrambler, interleave and puncture tables, CRCs, the
voice codeword bit map and parameter unpack from `p25p2_vf.cc`) and of the
test transmitter (LICH, SACCH, FACCH1, CAC encoders) are ported from OP25
(`nxdn.cc`, `nxdn_const.h`, `nxdn_tx_sb_impl.cc`, `p25p2_vf.cc`),
Copyright Max H. Parke KA1RBI, GPL-3.0-or-later. The Golay(23,12) decoder
is written here from the generator polynomial. Preamble facts from MMDVM
(`NXDNTX.cpp`). Speech synthesis is mbelib as shipped in
`components/p25_phase2/upstream` (ISC notice there).
