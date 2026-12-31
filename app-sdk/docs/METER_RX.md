# Wireless M-Bus frames

`lap_meter` reads the link header of Wireless M-Bus meters (modes S, T and C):
manufacturer, device type and a security indication. The built-in METERS app
uses it when its REGION is EU WM-BUS ([guide](../../docs/apps/METERS.md#europe)).
There is no separate store app.

## Using it

Compile `lib/lap_meter.c` and include `lap_meter.h`. Use
`lap_meter_config(profile, 0, &cfg)` for the size probe, then
`lap_meter_probe(profile, data, bytes)` to obtain the required on-air byte
count. Pass the count back to `lap_meter_config` before opening the full
packet session. `lap_meter_decode` accepts the exact packed byte count
after sync, MSB first. The caller owns radio discovery, packet lifetime and
RSSI. This helper returns the manufacturer code, device type and security
indication. It supports the short and long transport headers and extended
link layers I through IV.

Use `lap_meter_decode_link` when an app also needs to group frames by source.
Compare all eight bytes of `lap_meter_address_t` in RAM. The key includes
the manufacturer, identification number, version and type. Use
`lap_meter_address_suffix` to get the last three decimal digits for display
with `%03d`. Show a placeholder when it returns `-1` for a non-BCD ID.
See [OMS Volume 2, section 3.1.5](https://oms-group.org/wp-content/uploads/2024/10/OMS-Spec_Vol2_Primary_v501_01.pdf#page=35)
and [Annex N](https://oms-group.org/wp-content/uploads/2024/10/Open-Metering-System-Specification_Annex-N.pdf#page=7)
for the address fields and identification byte order.

The profiles use Manchester for S, 3-of-6 for T and uncoded bits for C.
The helper checks the first block CRC when normalizing Manchester polarity.
`lap_meter_decode` checks CRC-16/EN-13757 on all link blocks before returning metadata.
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

The security indication is `LAP_METER_ENCRYPTED` when the short or long
transport configuration or the extended link session field signals encryption.
`LAP_METER_CLEAR` requires an explicit zero in a supported transport security
field. Other headers are `LAP_METER_SECURITY_UNKNOWN`.

Discard each raw capture after decoding it, and keep the whole address in RAM
only.

## Host checks

`bench/tests/test_meter_rx.c` covers the decoder. Compile it with
`app-sdk/lib/lap_meter.c` and the SDK include and lib directories.
`bench/tests/test_wmbus.c` covers METERS' receiver over a scripted radio, and
`bench/tests/test_meters_eu_ui.py` its page. Chip demodulation, sync detection
and FIFO timing require hardware.
