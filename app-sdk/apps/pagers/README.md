# PAGERS

PAGERS listens to a board I/Q receiver, or to the LoRa chip when no I/Q
radio is free, and saves decoded pages to
`/sdcard/pagers/messages.jsonl`. It needs the SDK radio receive capability.
The card package contains the channel plan, signal processing and decoders.

## Operation

**PAGES** is a pager over the whole width with the picked page on its glass and
one line a page below. A message that is sent again counts up in its line, and
a later copy fills the letters the first one lost. A letter that came through
is plain, a letter the error correction put right stands on yellow, and a letter
that did not get through is a red gap. **WHO** has one line for every receiver:
when it was called through the whole sitting, how often, the last time, and
whether it gets words, digits or a tone. Tap one to see who is called together
with it, or show only its pages. **BAND** draws the measured level of every
channel in the plan and what was decoded there. **SIGNAL** shows the bits as they
arrive, the words that were clean, repaired and lost, and how far the sender is
beside its channel, with its deviation.

Keys: Tab changes the page, the arrows move, Enter opens. M switches between
AUTO and HOLD, T tunes (on BAND), O opens the options.

AUTO starts at 929.6125 MHz. The first presets include common 900 MHz channels,
the four high-VHF paging channels, and on-site channels. The rest of the plan
includes the 929 and 931 MHz 25 kHz rasters, the 152 MHz base-channel groups,
457.525-457.600 MHz, 462.750/462.775 MHz, and all eight 467.750-467.925 MHz
presets. [US paging channel tables](https://www.govinfo.gov/content/pkg/CFR-2025-title47-vol2/xhtml/CFR-2025-title47-vol2-part22.html)
Channels beside the tuned one that fit into the radio's span are measured at the
same time, and AUTO skips them for that round. Up to three channels are decoded
at once. A channel beside gets its decoder when a carrier shows up there, so the
first message on it can be missed. When decoding takes more than 0.4 seconds of a second, the app drops one
of them. A preamble, a sync word or a valid word keeps AUTO on a channel for
another 2.2 seconds.

**LoRa chip.** With no free I/Q radio, AUTO receives POCSAG on the board's
SX1262 or LR2021 FSK receiver instead: the chip matches the POCSAG sync word
and hands over each 16-codeword batch, which the same decoder reads. AUTO
runs 1200 baud; MANUAL can pick 512 (LR2021 only), 1200 or 2400. FLEX needs
an I/Q radio. Polarity BOTH spends half of each visit on the inverted sync
word, so inverted systems are found too. OPTIONS > Receiver pins the I/Q
radio or the chip. The source, polarity and MANUAL frequency and mode are
kept between runs. Pages from the chip are logged with source `lora chip`.
The chip decides about every bit itself, so there is no better ear on it, one
channel at a time and no SIGNAL picture.

The app keeps the 64 newest messages and up to 256 receivers of a sitting. The SD
line says how many were written and how many could not be.

Each JSON line records local time (or app elapsed time until clock sync), app
milliseconds, frequency in Hz, protocol, bit rate, levels, capcode, function,
message type, source and text. FLEX uses its vector type for the function
field. POCSAG uses the two address function bits. `bits_fixed`, `letters_lost`
and `offset_hz` say how well the page came through, and a lost letter is written
as U+FFFD. Replay and synthetic
sources are labeled in the log.

## The decoder

It is `lap_pager` in [app-sdk/lib](../../lib/README.md), free for other apps. It
compares the pager's two tones over exactly one bit, looks for them in the
spectrum first, and uses the levels to put a word right. With made-up signals and
noise, 100 pages of 44 letters at each level, the signal-to-noise ratio in
12.5 kHz down to which at least 95 came through whole:

| Signal | 1.2.0 | 2.0.0 |
| --- | --- | --- |
| POCSAG 512 | 17 dB | -1 dB |
| POCSAG 1200 | 11 dB | 2 dB |
| POCSAG 2400 | 8 dB | 5 dB |
| FLEX 1600, 2 tones | 8 dB | 2 dB |
| FLEX 3200, 2 tones | 8 dB | 5 dB |
| FLEX 3200, 4 tones | 17 dB | 2 dB |
| FLEX 6400, 4 tones | 14 dB | 5 dB |

Each number is the worst of a sender on frequency, 1 kHz and 2 kHz off. No wrong
letter was given as a sure one. The old decoder is the one of
1.2.0, an FM detector as in FM's PAGER mode. Real signals fade and echo, and this
has not been measured with them yet.

FLEX is acquired at 1600 symbols/s, then read at the announced symbol rate and
levels, up to 11 eight-word blocks on each active phase, following the
address/vector offsets. Numeric, alphanumeric
and tone pages are supported. Multi-frame alpha fragments are displayed
individually. Secure/binary vectors and group membership expansion are outside
the decoder's coverage. [FLEX receiver reference](https://github.com/EliasOenal/multimon-ng/blob/master/demod_flex.c)
[FLEX encoder reference](https://github.com/Theldus/tinyflex/blob/master/tinyflex.h)

LRS specifies 467.750 MHz POCSAG at 1200/2400 bps for its USB transmitter.
AUTO also tries 512 bps. Leetek documents 457.575 MHz POCSAG. Vendor-specific
coaster protocols such as LRS guest signaling and Retekess OOK require
different decoders. [LRS engineering specifications](https://paging-systems.readme.io/docs/specifications)
[Leetek transmitter manual](https://fccid.io/m/1ec63c508f09b76dcafcab877f850dffc6ede8768dcd17bd6f091c8c09a5bdd1.pdf)
[Restaurant protocol implementation](https://github.com/baycom/rps)

## Build and test

From the worktree root, run

```powershell
python app-sdk/lap.py build app-sdk/apps/pagers -o bench/build-zb/pagers.lap
python app-sdk/apps/pagers/tests/test_pagers.py
```

The suite covers scanning, the LoRa chip's batches, repeats and the list of
receivers. The decoder has its own, `python app-sdk/tests/test_pager.py`: every
speed with and without noise, inverted signals, gaps in the samples, and signals
that are no pager and must give no page.
`tests/make_fixtures.py` regenerates both checked-in gzip files. Each contains
little-endian signed 16-bit I/Q pairs at 125,000 pairs/s and capcode 123456.
The default POCSAG fixture carries `TABLE READY` at 1200 bps. The FLEX
fixture carries `GATE OPEN` on phase D at 6400 bps.

For interactive PC replay, place the chosen fixture in the simulator's
working SD tree and press **R**. For the source
SDK working directory, use

```powershell
python app-sdk/apps/pagers/tests/make_fixtures.py --protocol flex --replay app-sdk/apps/pagers/build/sim/sdcard/apps_data/pagers/fixture.lsr
$env:LSDK_SIM_BUILD = (Resolve-Path bench/build-zb).Path
python app-sdk/lsdk.py sim app-sdk/apps/pagers
```

The end-to-end test supplies its own temporary SD card. Pass an lssim host
built with PAGERS, or add `--dll path/to/app.dll` for a Studio host with
dynamic app support.

```powershell
python app-sdk/apps/pagers/tests/test_sim.py bench/build-zb/lssim.exe
```
