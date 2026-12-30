# METERS RX

METERS RX is a store app for Wireless M-Bus metadata. It uses the fitted
SX1262 or LR2021 packet receiver and requires the Radio RX grant. Its store
ID is `meter_rx`. The built-in ERT METERS app has a separate ID and receiver.

Use **MODE** (M) to select S, T, C format A or C format B. **PAUSE** (L)
releases the receiver, and **LISTEN** resumes. **RADIO** (R) selects the next
supported radio, or retries the current one when there is only one choice.
**FIND SIZE** (S) starts frame-size discovery again.

The SDK gives both radios a fixed packet length. The app first receives a
short prefix and uses the length field to set the full receive length.
Format A checks the first block's CRC during discovery. Format B uses the
length as a hint and checks the CRCs only after it gets a complete frame.
The discovery frame does not add to the count. Wait for another frame of
the same size, or use **FIND SIZE** to listen for a different size. Use
**MODE** to change the sync and coding profile. The app listens to one
profile and one frame size at a time, so mixed traffic can be missed.

The screen shows the manufacturer code, device type, security indication
and RSSI from the last validated frame. Signal bars represent successive
validated frames that had RSSI. The counts are frames, including repeats.
They reset when you change the profile or receiver, or reopen the app.
`REJECTED` counts captured frames of the selected size that failed the
decoder. RF and queue losses fall outside these counts.

`ENCRYPTED` means the short or long transport configuration or the extended
link session field signals encryption. `CLEAR` requires an explicit zero in a
supported transport security field. Other headers appear as `UNKNOWN`.
The receiver reads link headers and checksums. It discards each raw capture
after processing and keeps only the displayed metadata and signal history in
RAM. The app has no storage, export, transmission or decryption path.

## SDK

Compile `lib/lap_meter.c` and include `lap_meter.h`. Use
`lap_meter_config(profile, 0, &cfg)` for the size probe, then
`lap_meter_probe(profile, data, bytes)` to obtain the required on-air byte
count. Pass the count back to `lap_meter_config` before opening the full
packet session. `lap_meter_decode` accepts the exact packed byte count
after sync, MSB first. The caller owns radio discovery, packet lifetime and
RSSI. The helper returns only the manufacturer code, device type and
security indication. It supports the short and long transport headers and
extended link layers I through IV.

The profiles use Manchester for S, 3-of-6 for T and uncoded bits for C.
The helper checks the first block CRC when normalizing Manchester polarity.
The app checks CRC-16/EN-13757 on all link blocks before showing metadata.
Format A has a 10-byte first data block and subsequent blocks of up to 16
data bytes. Format B has a second checksum when the frame runs past the
first 128 bytes. The four unused chips in the last byte of an odd-length
T frame are ignored. The SDK's 255-byte fixed capture limit applies after
line encoding, so the longest legal frames can exceed the capture limit.

| Profile | Air rate | Deviation | SX1262 filter | LR2021 filter |
| --- | ---: | ---: | ---: | ---: |
| S | 32,768 chips/s | 50 kHz | 187.2 kHz | 192.308 kHz |
| T | 100,000 chips/s | 50 kHz | 312 kHz | 333.333 kHz |
| C A and B | 100,000 bits/s | 45 kHz | 312 kHz | 333.333 kHz |

The SDK snaps each filter request upward on the fitted backend. Both use
whole-byte sync lengths within the SDK's 32-bit limit. The request uses
fixed payload lengths and leaves hardware CRC and whitening off. The
settings were checked against the SDK packet adapter, FSK validators and
filter tables. Over-the-air sync, polarity, packet end, sensitivity and
coexistence still need board verification. Use a fitted LR2021 that
advertises FSK packet receive in `lap_radio_modes`.

## Host and SIM checks

`bench/tests/test_meter_rx.c` is standalone. Compile it with
`app-sdk/lib/lap_meter.c` and the SDK include and lib directories.
`bench/tests/test_meter_rx_sim.py` takes the lssim executable, a host DLL of
the app and helper, a trace directory and an image directory. It uses
synthetic bytes after sync and scripted RSSI to exercise the adapter,
decoding, counts, pause and screen layouts. It cannot exercise either
chip's FSK demodulator, sync detector or FIFO timing.
