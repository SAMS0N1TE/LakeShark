# StarLight DMR voice core

This internal codec handles clear ETSI conventional group and individual voice.
It supports mobile station, base station and the two direct-mode sync
families. `star_dmr.h` is the framing interface and `star_dmr_ambe.h` adds
AMBE+2 parameter packing and PCM synthesis.

## Receive

Use a context for each slot. Pass aligned 33-byte, MSB-first bursts with
`star_dmr_rx_burst`. The caller assigns mobile/base bursts to their slot.
For direct-mode streams, `star_dmr_dmo_rx_dibit` accepts normalized dibits at
4,800 symbols/s, including all guard and opposite-slot symbols, and acquires
the selected slot from sync. Its tracked slot recurs every 288 dibits.
Clock recovery, discriminator polarity selection and loss of input continuity
belong to the demodulator. Reset burst reception on an indicated slot gap and
reinitialize the direct-mode framer across a symbol discontinuity.

Voice release requires either a checked full voice LC header or successful
embedded LC reassembly in bursts B–E. Late entry starts playing at E. Color
code, Link Control identity, Voice Burst order and the EMB privacy indicator
are checked where carried. A checked group or individual voice LC is classified by its
opcode, protect flag and service options, as in the standalone DMR receiver.
A nonzero feature set ID alone does not mute it. Unsupported embedded LC
types still drop the current voice state. A voice event carries three 20 ms AMBE+2 frames. Its
first-voice flag resets the slot's PCM history before synthesis. Use one
synthesizer context per slot and produce 480 signed 16-bit samples at 8 kHz
per voice event. Coordinate the first decode with the existing LakeShark
AMBE decoder's shared FEC table initialization.

## StarLight integration

The T-Display voice module runs the DMR receiver on the same worker as P25.
Select DMR with the receive-only flag in the private voice configuration.
The stream accepts discriminator samples in Hz at 15,625 samples/s from
either T-Display. It recovers the symbol clock and polarity before decoding
the selected slot. Source and destination IDs retain all 24 bits. The
worker sends 16 kHz mono audio to the app and resets on a stream gap.
An app checks the worker marker before sending samples, so an older
P25-only module cannot masquerade as a DMR decoder.

## Clear voice transmit on ESP32-P4

The C backend accepts microphone or synthesized PCM. It has two radio
transports, SX1262 and LR2021, and uses one at a time. StarLight uses held PTT or a confirmed TTS clip. The codec itself has no radio access.

### Speech analysis

For each 160 new samples at 8 kHz, `star_dmr_encode` removes DC, estimates
pitch by correlation on a rolling 40 ms window and measures harmonic
power with a 512-point FFT. It selects band voicing, predicts the log
envelope from the reconstructed previous frame, then quantizes the
residual using a block cosine transform and the decoder's existing
codebooks. A trial reconstruction corrects the gain before the encoder
updates its local predictor. Silence uses pitch index 124.

The nine fields take 7, 5, 5, 9, 7, 5, 4, 4 and 3 bits. The C packer
protects two 12-bit groups with extended and ordinary Golay codes,
scrambles the second using the first and interleaves the four groups
(24, 23, 11 and 14 bits). Each 20 ms frame therefore carries 49 speech
bits in 72 wire bits. This analysis is an independent estimate of
AMBE+2 parameters. Bitwise tests of the packer compare identical
parameters, not the choices of a commercial speech encoder.

### Ownership and timing

1. Allocate a `star_dmr_voice_t` outside task stacks and initialize it
   once per call with `star_dmr_voice_init`. Use a monotonic microsecond
   clock. For an unsynchronized conventional mobile call use slot 1 as
   the local origin. For a synchronized call supply a recent slot 1
   epoch and the assigned slot. Direct mode also requires a timing
   callback for the terminating channel timing CSBK. The controller
   owns synchronization, leader selection, channel access and revocation.
2. A single producer calls `star_dmr_voice_write` with signed 16-bit mono
   samples at 8 or 16 kHz. The latter passes through a 31-tap decimator.
   Retain unwritten samples when the 500-frame queue fills. A negative
   result ends the call. On normal release call `star_dmr_voice_finish`
   and retry on backpressure while the fault is zero. Use
   `star_dmr_voice_abort` for immediate cancellation.
3. Run `ls_dmr_voice_run` in a separate worker after acquiring a grant.
   Its nonblocking permit callback must confirm the selected frequency
   and continued ownership, including timing lock when needed. It must
   remain valid through normal release. The worker takes the radio lock,
   checks permission throughout the call and closes the session on exit.
   Wait for both tasks before reusing the context. For offline use,
   `star_dmr_voice_next` provides the same packets without touching a radio.

The first three codewords arm a voice LC header. A shorter released
utterance can arm immediately. The scheduler sends three codewords per
voice burst at absolute 60 ms intervals in a single 30 ms slot. A carries
voice sync, B through E carry embedded LC, and F carries the null fragment.
On release the scheduler pads through F and sends the terminator in the
next assigned slot. Synchronized direct mode adds CT_CSBK_Term. A missed
setup deadline or underrun aborts the call without a catch-up burst.
The worker allows 500 ms to arm and caps the session at 30 seconds.

### Waveform and limits

A 132-dibit burst occupies 27.5 ms at 4,800 symbols/s. The four targets
are +648, +1944, -648 and -1944 Hz for 00, 01, 10 and 11. A root raised
cosine filter with roll-off 0.2 produces 14 samples per symbol. A
first-order error accumulator approximates these deviations with binary
chips at ±3600 Hz. Two filter symbols at either end make a 238-byte
packet at 67,200 bit/s. The first chip is due 833 µs after slot start,
less the configured command-to-chip delay for the launch command.
Both drivers preload the complete packet, issue a single bounded SetTx
and return to standby. The launch tolerance is 100 µs.

This approximation requires conducted measurements of actual launch
delay, PA ramp, occupied bandwidth, adjacent-channel emissions and
peer decoding before release. The development PTT path uses unsynchronized mobile simplex. It does not provide base-station
CACH generation, trunking, encryption or autonomous timing acquisition.

## Validation and references

Run `./bench/walkie/dmr/check.ps1` for framing. Build the host bench and
run `ctest -R 'test_dmr_|test_deviation_packets|test_lr_deviation_stream'`
in the build directory for the encoder, scheduler, matched-filter loop,
existing receiver, C++ reference packing comparison and simulated SPI.
The receiver and tests reuse the repository's OP25 and mbelib code.
The LC, BPTC and Slot Type functions are in `components/lakeshark/apps/dmr`.
See the source notices, `LICENSE` and `docs/THIRD_PARTY_NOTICES.md`.

* [ETSI TS 102 361-1, sections 4, 5, 9 and 10](https://www.etsi.org/deliver/etsi_ts/102300_102399/10236101/02.07.01_60/ts_10236101v020701p.pdf)
* [ETSI TS 102 361-2, figure 5.17 and sections 6.2 and 7.1](https://www.etsi.org/deliver/etsi_ts/102300_102399/10236102/02.05.01_60/ts_10236102v020501p.pdf)
* [DVSI AMBE+2 codec overview](https://www.dvsinc.com/soft_products/ambe_p2a.shtml)
