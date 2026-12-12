# PAGERS

PAGERS listens to a board I/Q receiver, or to the LoRa chip when no I/Q
radio is free, and saves decoded pages to
`/sdcard/pagers/messages.jsonl`. It needs the SDK radio receive capability.
The card package contains the channel plan, signal processing and decoders.

## Operation

AUTO starts at 929.6125 MHz. The first presets include common 900 MHz channels,
the four high-VHF paging channels, and on-site channels. The rest of the plan
includes the 929 and 931 MHz 25 kHz rasters, the 152 MHz base-channel groups,
457.525-457.600 MHz, 462.750/462.775 MHz, and all eight 467.750-467.925 MHz
presets. Scanning uses channel centers. [US paging channel tables](https://www.govinfo.gov/content/pkg/CFR-2025-title47-vol2/xhtml/CFR-2025-title47-vol2-part22.html)

Each visit starts with two seconds of samples at the confirmed frequency. A
24-transition alternating POCSAG preamble, POCSAG sync or BCH-valid word in a
batch, or a matching FLEX header or validated frame information word extends
the visit. Each new indication starts another 2.2 seconds of listening. The
spectrum reading shows center-channel power independently. Gaps, sample-rate
changes and retunes discard partial decoder state.

**MODE** pins the current frequency in MANUAL. Tap a channel to pin that preset.
**OPTIONS** selects an exact frequency, one of seven protocol modes, gain,
sample rate or local I/Q replay. A fixed-rate receiver keeps its hardware
rate. AUTO tries all supported decoders. The LR2021 uses its native rate,
USB receivers with wide sample streams use the SDK's decimated channel, and
the demodulator follows the sample rate reported on each block.

**LoRa chip.** With no free I/Q radio, AUTO receives POCSAG on the board's
SX1262 or LR2021 FSK receiver instead: the chip matches the POCSAG sync word
and hands over each 16-codeword batch, which the same decoder reads. AUTO
runs 1200 baud; MANUAL can pick 512 (LR2021 only), 1200 or 2400. FLEX needs
an I/Q radio. Polarity BOTH spends half of each visit on the inverted sync
word, so inverted systems are found too. OPTIONS > Receiver pins the I/Q
radio or the chip. The source, polarity and MANUAL frequency and mode are
kept between runs. Pages from the chip are logged with source `lora chip`.

**VIEW** cycles through the channel activity table, newest-first pages and
capcode counts. **PREV** and **NEXT** page through a list. Tap a message to
read the full text. The arrow keys move one row or switch views. Counts cover
the current session. The app retains 64 recent messages and up to 256 distinct
protocol/capcode pairs. SD status shows completed writes and reports backlog
loss if the card stays unavailable.

Each JSON line records local time (or app elapsed time until clock sync), app
milliseconds, frequency in Hz, protocol, bit rate, levels, capcode, function,
message type, source and text. FLEX uses its vector type for the function
field. POCSAG uses the two address function bits. Replay and synthetic
sources are labeled in the log.

## Protocol coverage

The POCSAG port comes from `components/lakeshark/apps/fm/pocsag.c`. It retains
FM's polarity search, symbol timing, BCH correction, batch and frame-slot
addressing, numeric and alpha interpretations, and tone-only pages.

For FLEX, the app uses FM's timing and adaptive slicing, the firmware BCH
check and PAGER RECON's sync marker and mode codes. It acquires the header
at 1600 symbols/s, checks the frame information word, then switches to the
announced symbol rate and levels. It deinterleaves up to 11 eight-word blocks
per active phase and follows address/vector offsets. Numeric, alphanumeric
and tone pages are supported. Multi-frame alpha fragments are displayed
individually. Secure/binary vectors and group membership expansion are outside
the decoder's coverage. FM's compact bench framing differs from the wire
layout used here. [FLEX receiver reference](https://github.com/EliasOenal/multimon-ng/blob/master/demod_flex.c)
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

The host suite compiles the app's C signal path with GCC, then feeds split
I/Q blocks, including inverted signals, discontinuities and quiet channels.
`tests/make_fixtures.py` regenerates both checked-in gzip files. Each contains
little-endian signed 16-bit I/Q pairs at 125,000 pairs/s and capcode 123456.
The default POCSAG fixture carries `TABLE READY` at 1200 bps. The FLEX
fixture carries `GATE OPEN` on phase D at 6400 bps.

For interactive PC replay, place the chosen fixture in the simulator's
working SD tree and press **R** (or choose **Replay I/Q**). For the source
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

At base commit `2e6dbaf0c`, a fresh source lssim link can fail on symbols
from LORA LABS. The build-only workaround is to include the existing
`screens/ext/labs_hunt.c` and `screens/ext/labs_zigbee.c` in that host target.
A prebuilt dynamic simulator host can run the PAGERS DLL directly.

