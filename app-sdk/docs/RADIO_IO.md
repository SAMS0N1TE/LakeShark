# API 2.4 radio I/O (R6-R11)

These are firmware services. Apps choose workflows, frequency lists, thresholds,
UI and protocol interpretation; they do not manipulate buses or radio registers.
The 228-byte RV32 descriptor, manifest capability byte and all older exports are
unchanged. `LAP_TARGET_API_23` retains the previous SDK declarations/target.
Direct imports of these calls require API 2.4 firmware, independently of hardware.
One API 2.4 `.lap` handles optional boards using `lap_caps` and `lap_radio_modes`.

## Receiver squelch

An app with `LAP_CAP_RADIO_RX` and radio control can set the active receiver's squelch through
`fm.sql`. The worker applies it to the speaker and the live receiver audio
tap. Read `fm.squelch` for the actual gate, including any required tone.
`fm.sql` reads back the requested setting, which can change before the next
block reaches the worker.

```c
char reply[24];
float setting, open;
lap_action("fm.rx", "wfm", reply, sizeof(reply));
lap_action("fm.sql", "25", reply, sizeof(reply));
/* In a later callback, while the receiver is streaming */
if (lap_value_float("fm.sql", &setting) && lap_value_float("fm.squelch", &open)) {
    /* open is 1 for OPEN and 0 for SHUT */
}
```

Zero bypasses the noise or level gate. At 100 the speaker stays shut. Each
family retains its setting in RAM across retunes and app changes. On reboot
NFM starts at 30, WFM at 0 and the AM family at 0. The console uses the same
actions, for example `call fm.sql 25`.

| Mode | Settings 1 through 99 |
| --- | --- |
| NFM, pager voice, continuous weather audio | Discriminator noise below 0.70 + (30 - setting) times 0.003 up to 30, then (100 - setting) times 0.01 |
| WFM | Envelope noise below 0.92 minus 0.004 times the setting through 50, then below (100 - setting) times 0.0144 |
| AM and HF | Level at or above -110 + 0.9 times setting dBFS on the HF meter. The onboard narrow AM path uses tenths of a percent of carrier level. |

WFM checks adjacent I/Q samples for correlation when clipping could make hiss look like a carrier.
The old NFM thresholds for 30 through 100 are unchanged. For an app that
stored a lower value to pass hiss, use 0. The previous thresholds above
0.789 have no exact equivalent. Stereo, RDS and data decoders receive input
even with the speaker shut. Weather alerts-only mode follows the alert.

## Receiver gain on handhelds

The host adds a gain tray to a foreground app with a running hardware
`lap_rx_open` session. Pull up at the bottom of the screen or press the menu
key. Tap or hold either end, drag the track, or use `-` and `+`. The AUTO
button and the `a` key return control to the receiver. Closing a session
releases its control. A replay has no tuner. Burst capture has its own
`lap_burst_gain` boundary so a burst keeps the same gain throughout.

A control app with `LAP_CAP_RADIO_RX` can use the same control for the
built-in receiver through `lap_action`. Select the receiver that owns the
stream. This call leaves its tuning and the current screen alone.

```c
char status[160];
int rc = lap_action("rx.gain", "fm.read", status, sizeof status);
if (rc == LAP_ACT_OK) {
    /* Preview step index 4. Send fm.4 on release to keep it. */
    rc = lap_action("rx.gain", "fm.~4", status, sizeof status);
}
```

Use `fm`, `p25` or `adsb` before the dot. After the dot use `read`, `auto`,
`up`, `down` or a zero-based index below `count`. The optional `~` previews
a change without saving it. Query again after a radio change because the
indexes belong to the attached driver. An unavailable gain table or invalid
index returns `LAP_ACT_BADARG`. A successful edit queues a request. Poll
`read` after the next sample block to see the receiver's answer.

The reply starts with the radio name followed by space-separated fields.
`index` is the request (-1 for AUTO). Check `live=1` before using `auto`,
`applied`, `level`, `noise` or `clips`. USB gains are in tenths of a dB.
Manual RTL uses the tuner's gain table. On R82xx tuners a nonnegative
`reg` gives the active mixer and LNA codes. Other tuners and failed reads
use the driver's last accepted setting (SET, `reg=-1`). RTL AUTO uses
tuner AGC and reports zero because the driver has no live AGC gain readout.
HackRF reports the total of the accepted stages. AUTO adjusts the stages
with sample peaks and respects fixed stages.

For LR2021 I/Q, `applied` is step 1 through 13. A nonzero `reg` is the step
read back from the chip. SET means only the command was confirmed. The
relative display uses the burst API's nominal 3.8 dB per step above step 1.
AUTO follows the I/Q peak controller. LR Mode S has no continuous I/Q meter
and uses its maximum preset for the short preamble.

`level` is peak component magnitude and `noise` is the mean absolute change
between adjacent samples of each component. Both use percent of full scale.
For weak signals, `levelpm` and `noisepm` give parts per thousand of full scale.
A carrier can affect both values. `clips` counts sampled components at a
rail during the last display interval (about 125 ms, up to 64 I/Q pairs
per block). OVERLOAD appears when that count is nonzero.

For RTL-SDR, wait for `live=1`. Manual `applied` is the supported step in
tenths of a dB accepted by the tuner driver. For example, a 12 dB request
selects 12.5 dB on an R820T. The R82xx monitor byte appears in `reg` only
when it matches the programmed LNA and mixer codes. Otherwise `reg=-1`.
This byte cannot measure analog gain.

For RTL-SDR, wait for `live=1`. Manual `applied` is the supported step in
tenths of a dB accepted by the tuner driver. For example, a 12 dB request
selects 12.5 dB on an R820T. The R82xx monitor byte appears in `reg` only
when it matches the programmed LNA and mixer codes. Otherwise `reg=-1`.
This byte cannot measure analog gain.

## Execution and ownership

Every API is called from an app callback and copies synchronous buffers before
returning. Callback-stack inputs and outputs are valid. A positive handle admits
an immutable request; it does not mean the bus operation succeeded. Poll status
for QUEUED, RUNNING, DONE, FAILED or CANCELLED and a numeric error. No app code
runs on radio, NFC, capture or SD tasks. All handles are invalidated on unload;
physical work is stopped/released by the firmware worker. IDs are not reused on
ordinary app restarts.

One packet/edge/scanner session owns a radio. It excludes the app's physical I/Q
session and TX. One TX, one database job and one recording/local replay can exist
at a time. The last database result remains until the next database request;
recording results remain until the next record/replay request. Stop a recording
and wait for DONE before opening it for replay. NFC has a separate frontend lease.

A bounded packet already on air finishes before its lease is released. Raw I/Q
cancel/unload requests interrupt the driver's FIFO loop without doing bus I/O in
the screen callback. Jobs never retry a physical transmission automatically.
Lease acquisition can remain QUEUED for up to 250 worker passes.

## Discovery and implemented receive modes

`lap_caps.hardware` adds PACKET, EDGES, RECORD, NFC and NDEF_WRITE bits, without
changing `lap_caps_t`. SD mounting is independently visible in `LAP_HW_SD`.
`lap_radio_modes(radio, &modes)` supplies per-radio mode bits and hardware limits.
Queries do not acquire the device. A missing radio gives ENODEV, an unimplemented
mode EUNSUPPORTED, a conflicting lease EBUSY. Check both service and mode bits.

| Backend | Packet reception | Edges | RSSI | TX backend |
|---|---|---|---|---|
| LR2021 | LoRa, FSK; OOK decisions when implemented by fitted backend | Run-length encoded OOK decisions | Instantaneous/channel and packet level | LoRa/FSK/OOK packets; bounded IQ8 on supported ROM; short OOK edge replay |
| SX1262 | LoRa and implemented fixed-length FSK | Unsupported | Driver-dependent instantaneous/packet level | LoRa/FSK packets, OOK edges, raw bits, I/Q of one level (FSK, GFSK, FM) |
| MIX-RF CC1101 | OOK raw edge service; no packet reconstruction | Captured signed pulse durations | CC1101 receiver level | OOK captured edges, nominal -10/0/5/10 dBm steps |
| RTL-SDR/HackRF | Existing I/Q receive APIs | Unsupported by this adapter | Unsupported by this adapter | Existing HackRF firmware driver has no TX backend; EUNSUPPORTED |
| SIM | Scripted LoRa/FSK/OOK packets and edges | Scripted signed pulses | Scripted trajectory | Synthetic completion and the shared protection ledger; never RF |

For packet/edge configuration use `size=sizeof(cfg)`, `version=1`, zero reserved
bytes, frequency, bandwidth and modulation-specific settings. LoRa uses SF 5-12,
CR 5-8, preamble symbols, sync byte and CRC flag. FSK uses bitrate, deviation,
sync bits/word, preamble bits and fixed payload length (LR2021 starts at
500 bit/s; SX1262 at 600 bit/s). Current FSK backends use
CRC-off frames; requesting CRC gives EUNSUPPORTED rather than silently dropping
the setting. OOK uses a detector pattern (bit 0 first), pattern length and sampled
frame size; edge mode reports signed high/low microsecond runs (fractional periods are rounded to integer microseconds). Backend-specific
limits are applied asynchronously and reported through status. MIX-RF exposes
its existing fixed OOK capture profile; it does not claim configurable packet CRC.

Eight RX batches wait. Overflow drops newest, increments counters and marks gaps.
Too-small output buffers return ESIZE without consuming a batch. Packet timestamps
are monotonic firmware arrival times, not RF sample-clock timestamps. RSSI/SNR use
tenths of dB; INT16_MIN means unavailable. A CRC-rejected hardware packet is a
counted receive gap, not proof of a bus failure. `lap_radio_rssi` reads a cached
worker snapshot; it never performs SPI on the screen task.

## Scanner and channel banks

`lap_scan_start` copies up to 64 frequencies, receiver settings, dwell and hang
intervals and a squelch threshold. It tunes the selected packet radio after each
dwell, holds while the carrier exceeds squelch, and reports rising squelch hits.
Sixteen hits wait; overflow is counted. HOLD, NEXT, SKIP and RESUME are typed
controls. SKIP suppresses one list position until stop. Thresholds are receiver-
relative RSSI, not claims of absolute calibration. A list may contain database
rows or frequencies generated by the app. The firmware's existing SDR audio
scanner remains separate from this packet-radio scanner.

A scan steps by retuning the open receiver in place, keeping the radio lease,
where the backend can (LoRa on both LoRa chips, FSK on the LR2021). At the end
of a pass of the list, at most every 2 s, it hands the lease back and stays
off the radio for 250 ms (status QUEUED meanwhile), so MeshCore and other
radio users still get the chip.
Configuration **version 2** (firmware after 2.23.1) is a max-hold scanner: dwell
1..10000 ms, the worker reads the RSSI as fast as the bus answers through
each dwell (a worker pass spends at most 8 ms listening; a longer dwell
continues in the next pass), and `lap_scan_next` returns one report per
finished step whose peak reaches the squelch (INT16_MIN reports every step):
`rssi_tenths_dbm` is the strongest reading, `length` the readings taken,
`sequence` the list index. It never holds on a carrier by itself; HOLD,
NEXT, SKIP and RESUME work as before. Firmware that predates it refuses
version 2 with EINVAL.

`lap_channels_query(bank, first, count)` queues a page (up to 64 rows).
`lap_channels_read(job, rows, max)` returns EAGAIN until ready. Rows preserve name,
frequency, firmware scan mode, zone/bank, enabled/lockout/priority flags, tone and
geographic fields. `lap_channels_write` queues a complete bounded replacement of
a named bank or the active bank; `lap_io_status` reports persistence completion.

`active` uses the board's channel store, including its NVS/SD replacement path.
Named banks use the firmware's `/sdcard/channels/<bank>.bin` format with magic,
version, build identifier and checksum. Existing `.bak` recovery and `.new`
staging/rename paths are reused. Bank names are 1-32 ASCII letters, digits, `-`
or `_`, never arbitrary paths. Reads/writes of shared profile files are serialized
across firmware and app workers. A replacement is one bank transaction, not an
incremental edit; query pages to inspect a larger existing database first. The
active firmware store can impose stricter row/mode limits than a named profile.
Apps decide when to request a write; no new confirmation dialog is introduced.

## Recording and local replay

Record I/Q16, 16 kHz mono audio16, packets or edge batches with
`lap_record_start`. The source for packets/edges is its handle; source 0 selects
the app I/Q/audio tap. Files live only in
`/sdcard/apps_data/<app-id>/<plain-name>`. Existing files are refused using
exclusive creation. File names are at most 32 characters; no slash or traversal.
The file cap is 1 KiB-64 MiB. Eight 2048-byte blocks buffer capture; SD stalls
produce counted gaps. `lap_record_mark` queues a bounded metadata label.
`lap_record_stop` drains, flushes and closes; failures retain a partial file.

`lap_replay_open(name)` is local analysis with no RF output. Packet/edge batches
can be read using the replay handle and normal packet/edge readers.
`lap_replay_read` is a format-neutral byte reader for all four formats, carrying
REPLAY and any SYNTHETIC/GAP flags. Use `lap_replay_status.format` to interpret its
payload. This is the preferred input for app decoders that need explicit
provenance. The existing I/Q queue can also receive replay via
`lap_rx_open(-1, &cfg)`; I/Q metadata carries LAP_IQ_REPLAY throughout. Audio
replay also feeds the app's listening ring; the legacy audio reader has no
metadata, so new decoders use `lap_replay_read` for provenance. Neither service
publishes fabricated live detections into the firmware decoded timeline.

Replay injects one bounded block per worker pass, not sample-clock-timed RF
playback. Packet/edge replay pauses on a full reader queue. Sample replay uses
bounded queues and explicit drops if its reader falls behind. Seek positions
are **file block indices**, including marker blocks, and advance at most one
skipped block per worker pass. Seeking after EOF reopens the recording. A
malformed/truncated header/block gives EFORMAT; missing/read-failed files EIO.

### LSR2 format (version 1)

All integers and signed 16/32-bit samples are little-endian. There are no native
struct dumps, pointers or target-dependent padding.

| Header offset | Bytes | Meaning |
|---|---:|---|
| 0 | 4 | ASCII `LSR2` |
| 4 / 6 | 2 / 2 | version 1 / header bytes 128 |
| 8 / 12 / 16 | 4 / 4 / 8 | format / sample or bit rate / frequency Hz |
| 24-29 | 6 | modulation, sync bits, CRC, SF, CR, fixed payload bytes |
| 32 / 36 / 40 / 44 / 48 | 4 / 4 / 4 / 4 / 2 | bitrate, bandwidth, deviation, sync word, preamble |
| remaining | | zero, reserved |

Each block has a 48-byte header followed by at most 2048 payload bytes:
length u32 at 0, flags u32 at 4, timestamp u64 at 8, frequency u64 at 16,
RSSI/SNR i16 at 24/26, sequence u32 at 28, cumulative drops u32 at 32,
kind u16 at 36 (0 data, 1 NUL-terminated marker), and rate u32 at 40.
Other bytes are reserved. Format IDs are IQ16=1, AUDIO16=2, PACKETS=3, EDGES=4.
Data flags are REPLAY=1, SYNTHETIC=2, GAP=4, RETUNED=8.

## Transmit: declaration and physical protection

`lap_tx_packet`, `lap_tx_iq` and `lap_tx_replay` require the app manifest's
LAP_CAP_RADIO_TX. There are **no legal, band, region, licence, trusted-confirmation
or user-consent gates**. Physical tuning ranges and RX-only ports are hardware
constraints. Payloads/settings are copied at admission; status reflects the
actual worker/driver result. Local replay never invokes these operations.

The common physical protection entry point is `ls_tx_protect` in `tx_policy.c`.
The existing LoRa dispatcher (including MeshCore callers), LR2021 IQ upload and
MIX-RF replay worker charge it before RF starts. The old unconnected plan/broker
interfaces remain internal; production callers do not use their legacy
region/licence/confirmation checks. No new broker token is an app requirement.

Protection includes socket -9..22 dBm and MIX-RF -10..10 dBm ceilings, discrete
MIX-RF steps, the existing IQ-upload -9..10 dBm/amplitude/rate envelope, refusing
an explicitly RX-only port, and the board's physical antenna routing. A fitted LR2021's MMCX1 remains
receive-only even if the older firmware MMCX-TX option was enabled; AUTO routes
transmission to the internal TX path and restores the receive selection afterward. A rolling
60-second hardware ledger admits at most 10 seconds of charged airtime. Its
conservative thermal model admits at most 5 seconds of accumulated TX heat and
cools at one second of heat per five elapsed seconds; a driver thermal latch can
also refuse TX. These are hardware envelopes, independent of frequency/region.
Charges survive app restart and cancellation; uncertain/failed transmissions
are not refunded. Firmware packet paths use their actual configured airtime.

Errors distinguish EPOWER (-21), EDUTY (-22), ETHERMAL (-23), ERXPORT (-24), normal
busy/unsupported/range/I/O errors, EFORMAT (-25), cancellation (-26), ESIZE (-20)
and recording file-cap/data-write-full errors (-27). There are no automatic RF retries.

Direct packet payloads are at most 255 bytes. Direct IQ8 has at most 32767 pairs;
the current LR2021 ROM 1.24 backend further requires rates 4800/9600/19200/38400/
76800/125000, <=900 ms and vector magnitude <=56. RF replay reads a bounded LSR2
recording: one packet (plus marks), up to 32767 IQ16 pairs converted to IQ8, or
up to 4096 signed edges. Multiple-packet clips return ESIZE rather than merging
frames. Audio-to-RF replay is unsupported. LR2021 edge replay must fit the current
255-byte OOK chip buffer; longer edge captures can use MIX-RF where fitted.

## NFC

The existing MIX-RF SPI task owns NFC-A selection. SDK access adds bounded UID,
ATQA/SAK and NDEF snapshots; no bus, authentication key or emulation interface.
Read buffers are bounded at 2048 bytes; the current frontend reads at most 496
user-memory bytes and reports oversized tags explicitly. Eight SDK events wait.
NDEF writes validate up to 16 records before queueing. Absent frontends give
ENODEV; unsupported layouts/read-only tags return explicit error events.

Writes support the canonical short NDEF TLV at page 4 of the 144-byte NTAG213
layout, with static/dynamic locks clear and password protection disabled.
Capacity is checked, UID is reselected/compared, the TLV length is cleared first,
user pages are ACK-checked, length is published last, and content is read back.
No lock, capability-container, manufacturer or configuration page is written.
An interrupted write can leave an empty/partial NDEF message; tag writes are not
a filesystem transaction. Other Type-2 layouts remain readable where bounded,
but do not become writable just because they share a tag enum.

## Simulator and examples

`LAPSIM_SCRIPT` uses ordinary `frame:command` steps. Radio commands:
`packet=text`, `packethex=010203ff`, `edges=100,-200,300,-400`, `iorssi=-650` (tenths dBm),
`iorssif=840,-600` (one frequency within 1 MHz reads its own level; up to 16; level 0 clears it),
`ionoise=40` (+-20 tenths of reproducible jitter on every RSSI reading),
`ioretune=0|1` (0: the receiver cannot retune in place, so scans close and open at every step),
`ioburst=MHZ,TENTHS,N` (every Nth RSSI reading within 1 MHz of MHZ reads TENTHS: a burst a reading long; N 0 clears),
`iomodes=255` (bit mask; 0 removes modes), `ioerror=-7` (receiver/TX failure),
`iotemp=1|0`, `iofilefail=-27|0`, `nfc=text`, `nfc=removed`, `nfc=none`, `nfclock=1|0`.
`LAPSIM_NFC=1` advertises a frontend before enter; scripted `nfc=text` presents
an NDEF text fixture. Existing `radio=none`/`LAPSIM_RADIO=none` removes the radio.
Synthetic receive metadata is tagged; scripted TX never accesses RF hardware.
The simulator uses the same queues, file format, profiles and protection ledger.

Examples: `packet_io` (LoRa/FSK/OOK receive, what the bytes mean, record, mark, local
playback, sending after a question), `scanner_db` (which channels of the board's list are alive,
and a shorter list for SCAN), and `nfc_tags` (what is on a tag, a drawer of earlier ones, writing with a question first).

## Board verification still required

No firmware image was built or flashed. Verify physical packet timing/RSSI/SNR,
LoRa/FSK CRC behavior, OOK edge quantization and FIFO loss, MeshCore/receiver
lease handoff, port switching with MMCX1 selected, calibrated power, airtime and
thermal envelopes under sustained TX, IQ ROM/rate/amplitude behavior and cancel,
SD removal/full/power-loss recovery, and real NTAG213 ACK/lock/auth/tag-swap cases.
The host chip emulators and syntax checks do not establish RF or thermal safety.

## Firmware implementation files

- `components/apps/tui/ls_lap_api.c`
- `components/apps/tui/ls_lap_audio.c`
- `components/apps/tui/ls_lap_channels.c`
- `components/apps/tui/ls_lap_exports.inc`
- `components/apps/tui/ls_lap_manifest.h`
- `components/apps/tui/ls_lap_radio.c`
- `components/apps/tui/ls_lap_radio_hw.c`
- `components/apps/tui/ls_lap_radio_io.c`
- `components/apps/tui/ls_lap_radio_io.h`
- `components/apps/tui/ls_lap_radio_io_hw.c`
- `components/apps/tui/ls_lap_radio_sim.c`
- `components/lakeshark/apps/subghz/subghz_file.c`
- `components/lakeshark/board/lr2021_tx_upload.inc`
- `components/lakeshark/board/ls_board_hw.c`
- `components/lakeshark/board/ls_board_hw.h`
- `components/lakeshark/board/ls_cc_capture.c`
- `components/lakeshark/board/ls_cc_capture.h`
- `components/lakeshark/board/ls_lora.c`
- `components/lakeshark/board/ls_mixrf.c`
- `components/lakeshark/board/ls_mixrf.h`
- `components/lakeshark/board/ls_mixrf_control.h`
- `components/lakeshark/core/scan_sd_store.c`
- `components/lakeshark/nfc/ls_nfc_suite.c`
- `components/lakeshark/nfc/ls_nfc_suite.h`
- `components/lakeshark/radio/tx_policy.c`
- `components/lakeshark/radio/tx_protection.h`

## API 2.10 on the LR2021

Declare `LAP_CAP_RADIO_RX` in the app manifest. `lap_radio_features()` returns a
bitmask, zero for an unsupported socket, or a negative permission or context
error. Check the return value before testing bits. The fitted LR2021 reports
`LAP_RADIO_IEEE802154` and `LAP_RADIO_RX_24GHZ`. ROM 1.24 also reports
`LAP_RADIO_MULTI_SCAN` and `LAP_RADIO_CHIP_SWEEP`. An unavailable operation
returns `LAP_IO_ENOTSUP`.

A fitted SX1262 reports the same two for 150 to 960 MHz. The firmware steps it
through the channels one at a time and stays where a preamble shows, so it
hears everything on two or three channels and misses short preambles on a long
list. Packets with a bad check sum are counted in `lost` and not handed out.

* **LoRa.** Initialize a `lap_lrscan_config_t` with its size, version 1, one
  sync byte and 1 to 32 channels. Each channel supplies Hz, SF 5 to 12 and
  bandwidth in Hz (7813 to 1000000, rounded to the nearest chip setting).
  All frequencies must be within 104 to 2740 MHz and on the same input.
  The HF input starts at 1500 MHz. `lap_lrscan_start` copies the table and
  returns a positive handle. Poll `lap_lrscan_next` for a packet and its
  zero-based channel index. RSSI is in dBm and SNR in dB. The eight-packet
  queue drops new arrivals when full. `lap_lrscan_status` reports the job
  state, error, passes, CAD operations and total losses. The chip counters
  refresh about four times a second. End the session with `lap_lrscan_stop`.
* **802.15.4.** `lap_zb_start` takes a channel from 11 through 26. Use
  `lap_zb_hop` to request a new channel. The worker takes the latest request.
  `lap_zb_next` returns frames in arrival order, including any queued before
  the hop. A frame carries the receive channel, timestamp in microseconds
  since boot, RSSI in half-dBm units, LQI in quarter-dB units, FCS result
  and up to 127 PSDU bytes including FCS. RSSI and LQI are 0 when an ACK
  overtook the frame: the chip keeps them for the newest one only.
  `lap_zb_stop` releases the
  session. The app queue holds eight frames and drops new arrivals when full.
* **RSSI sweep.** `lap_sweep_start(start_hz, stop_hz, step_hz)` queues
  measurements from 104 to 2740 MHz. It includes each point at or below
  the stop, up to 256 points. A single point is valid. The chip uses a
  62.5 kHz filter and averages four readings. Poll `lap_sweep_result` with
  a float array and its capacity in elements. It returns `LAP_IO_EAGAIN`
  while pending, then the point count and dBm values in frequency order.
  A short array returns `LAP_IO_ELIMIT` and preserves the result for retry.
  Reading a completed result or a terminal job error consumes the handle.

* **A band, row after row (API 2.25).** `lap_band_start(lo_hz, hi_hz,
  columns)` watches a range the way FALLS does: 125 kHz to stay on one
  frequency, or tens of MHz as a sweep. A row has as many levels as asked
  for, 64 to 640, low frequency first, and a column holds the strongest
  signal under it. `lap_band_row` returns the columns of a new row, or 0
  when there is none, and its `lap_band_row_t` has the range, the time the
  row took and how many points were measured. `lap_band_tune` moves the
  range without stopping. The range lies between 104 and 1500 MHz or
  between 1500 and 2740 MHz. `lap_wf_push` takes a row of any of these
  sizes. End with `lap_band_stop`.
  An SX1262 looks at one frequency at a time, between 150 and 960 MHz. It
  returns as many columns as fit in half a second, at most what was asked:
  about 200 over 26 MHz and 16 over 125 kHz, so size the picture by the
  count that `lap_band_row` returns. Its `missed_ms` is the whole row, since
  a frequency gets its next look one row later.

An app can own one of these handles at a time. Both `next` calls return 1 for data, 0 for an empty queue, or a negative
error. Start calls return before the radio is ready. The worker acquires
the mesh hold and restores the chip before releasing it. A busy socket,
a service yielding to a foreground screen, or a change of service visibility
can report `LAP_IO_EBUSY`. Stop the receive handle before retrying. Stop and
app exit invalidate handles immediately. Hardware cleanup can still be in
progress when the next start is attempted.

The PC simulator's SIM radio delivers three LoRa packets and three
802.15.4 frames per session, one per worker pass. The third has a failed
CRC or FCS. Sweeps return a repeatable frequency-dependent level.
`LAPSIM_RADIO=none` exercises the unsupported path.

## API 2.11: LR2021 frequency and receive route

**Frequency.** Pass `sizeof(lap_radio_info2_t)` to `lap_radio_info2`. On
2.11 firmware the result is version 2 and adds:

* `rx_ppb`: the crystal correction the receiver measured, in parts per
  billion, positive when the crystal runs fast. `correction` is
  `LAP_CORR_SAVED` when the board has one (`lora lrfcorr`, measured on an LTE
  tower with `lora lrcell` or learned from a reference board) and
  `LAP_CORR_NONE` otherwise.
* `tx_offset_ppb`: how far the transmitter sits above that crystal. It is
  55 once a correction is saved (measured +44 and +65 on two boards) and 0
  without one.
* `tx_step_hz`: the transmit synthesizer step, 122.07 Hz on the LR2021.
  `LAP_FREQ_TX_GRID` means packet, FSK, OOK and LoRa transmit goes to the
  nearest step, at most half a step off. `LAP_FREQ_TX_IQ_EXACT` means
  `lap_tx_iq` and I/Q replay turn the samples by the rest and land on the
  frequency asked.
* `LAP_FREQ_WARMING`: the board booted less than 5 minutes ago. One LR2021
  read 0.04 ppm lower in its first minutes, so wait before trusting a
  narrow measurement.

The board applies all of it. Receive tunes include `rx_ppb`. LR2021
`lap_tx_packet`, `lap_tx_iq` and `lap_tx_replay` also subtract
`tx_offset_ppb`, as the board's FT8 sender does. Always ask for the nominal
frequency. An app built for 2.10 or earlier passes the 504-byte size and
still gets version 1. Other radios report `LAP_CORR_NONE` and zeros.

**Receive route.** `lap_rx_route(h, &r, sizeof r)` describes an open LR2021
session. It returns `LAP_RX_EAGAIN` while the session opens and
`LAP_RX_EUNSUPPORTED` on a USB SDR.

* `route`: `LAP_RX_ROUTE_CHIP` by default. The radio samples 1 MS/s and its
  own CPU mixes by fs/4 and decimates by 8 to 125k, with the LO 250 kHz
  below the channel (`lo_offset_hz` -250000, or +250000 near the bottom of
  a band). `LAP_RX_ROUTE_FILLED` says the chip program restores the input
  pairs lost at each FIFO buffer switch, so a carrier keeps its phase.
  `LAP_RX_ROUTE_WIDE` (576k down-converted on the board) and
  `LAP_RX_ROUTE_NARROW` run when the radio refused the chip program
  (`LAP_RX_ROUTE_CHIP_REFUSED`) or the board's setting turns it off.
* `lost_pairs` and `gaps` count losses before the app queue since the last
  open or tune. `overflows` counts radio FIFO overflows and chip ring laps,
  and `runs` counts streams started, one per tune, both for the whole
  session. Queue drops stay in `lap_rx_status`.

The simulator's SIM radio reports a saved correction of -249 ppb and the
chip route with no losses. `LAPSIM_SCRIPT` step `lrfcorr=PPB[,WARM]`
changes the correction (0 for none) and sets warming. `LAPSIM_RADIO=hackrf`
answers like a USB SDR.


## API 2.12

Use `lap_radio_list` and `lap_radio_modes` to find `LAP_RXF_BURST` and
`LAP_MODE_TX_BITS`. The dual LR2021 Nano lists `LR2021 A` and, when ready,
`LR2021 B`. A uses the native 576 kpair/s IQ8 route with a 513 kHz filter.
B uses 250 kpair/s IQ8 with the 192 kHz filter. B has a burst session only.
HackRF and RTL-SDR keep their existing receive APIs.

Start a burst session with `lap_burst_start`. Poll its status and drain the
oldest bursts with `lap_burst_next`. Read IQ8 in chunks with `lap_burst_read`.
Eight bursts or 2 MiB can wait per session. A full queue drops the newest.
`lap_burst_save` creates an app-local LSR2 IQ16 file with one burst metadata
marker. Poll it with `lap_io_status`. Use radio -1 to cut bursts from that
file or a SUB-GHZ `LR2021_IQ` `.sub` recording. File errors appear in status.

The trigger measures DC-removed power in roughly 1 ms blocks. The receiver
keeps pre-trigger samples and closes each burst after the requested quiet
time or the size limit. Gain stays fixed within each burst. The LR2021
gain uses a nominal 3.8 dB per step relative to its lowest step. AUTO starts
at the settled AGC step and ranges between bursts. A send pauses a burst
session on the same radio. `LAP_BURST_ONLY_TX` admits a burst that starts
during this app's send on another radio or within the hang time after it.

`lap_tx_bits` takes packed MSB-first FSK, GFSK or OOK symbols. LR2021
FSK/GFSK uses the first 1 to 15 bits as the hardware sync field and up to
255 payload bytes, with CRC and whitening off. It reports any required
alternating preamble in `lead_bits`. OOK accepts up to 2040 bits. A partial
final OOK byte is padded with carrier-off symbols that count toward airtime.
An SX1262 sends FSK and GFSK bits by their frequency (500 to 12500 bit/s, up to
50 kHz deviation, 900 ms) and OOK bits by switching the carrier (100 to 10000
bit/s). Primary LR2021 OOK uses ROM 1.24 I/Q playback and its power, sample and
duration limits. Radio B OOK and LR2021 FSK/GFSK use the packet engine.
HackRF, when enabled, modulates an IQ8 waveform of
up to 32767 pairs per repeat. `lap_tx_bits_result` reports the backend,
carrier, bitrate, and charged airtime for the completed send.

## API 2.15: the keyboard's three radios

`lap_mixrf_*` gives an app what the MIXRF screens show: the keyboard's CC1101
(sub-GHz), nRF24 (2.4 GHz) and NFC front end, all three at once, one job each.
Example: `apps/mix_scope`, which sweeps six sub-GHz bands in turn, listens where
something new appears, and reads the press with `lib/lap_press.h`.

| Job | Call | Read |
|---|---|---|
| Level sweep, 2 to 64 steps | `lap_mixrf_sweep(first_hz, step_hz, bins, profile)` | `lap_mixrf_spectrum`: the newest whole sweep |
| One frequency | `lap_mixrf_listen(hz, pulses, profile)` | `lap_mixrf_level(age)`: 128, ten a second. `lap_mixrf_burst`: the newest pulse capture, 256 edges of up to 1024 |
| 2400 to 2483 MHz activity | `lap_mixrf_activity()` | `lap_mixrf_row(age)`: 32 rows of 84 channels |
| nRF24 packets | `lap_mixrf_packets(channel, address, width, crc)` | `lap_mixrf_packet(age)`: 16 |
| Readers' fields, NFC-A cards | `lap_mixrf_nfc(cards)` | `lap_mixrf_nfc_point(age)`: 64 |
| Who has what, and how it goes | | `lap_mixrf_status` |

A profile is OOK or 2-FSK, 102, 203, 406 or 650 kHz wide, at 1200, 3800, 9600
or 38400 bit/s. NULL is OOK, 650 kHz, 3800 bit/s. The CC1101 covers 300-348,
387-464 and 779-928 MHz; a sweep stays inside one of the three.

**Permission.** Every call but `lap_mixrf_stop` needs `LAP_CAP_RADIO_RX`.
Nothing here transmits, but for the card poll's own 13.56 MHz field. Send with
`lap_tx_*` and read or write whole tags with `lap_nfc_*`. Sending wants the
CC1101 free and a tag reader all three radios: `lap_mixrf_stop` them first.

**Ownership.** Each radio has one owner, and an app never takes one from REC,
FIND, the MIXRF screen, a tag reader, a transmission or another app: the start
call answers EBUSY and `lap_mixrf_status` says who has it. While an app has one,
the screens are refused the same way. `lap_edges_*` on `LAP_RADIO_KIND_MIXRF`
uses the same CC1101 and counts as another user, even in the same app. One app
at a time holds these radios. They stop when it closes, for whatever reason; a
background service keeps them while its screen is hidden.

**Starting.** A start call returns at once. The first one has the keyboard
looked for and answers EAGAIN until that is done, so start from the poll and
repeat while `lap_mixrf_status_t.mine` lacks the bit. A second start changes
the job. A radio that stops answering lets go by itself and leaves the reason
in `text`; the next start tries again.

**Reading.** Reads copy one sample into the app's struct and never wait: 1
copied, 0 nothing that old. Only what the current job heard is there, so a
stop or a new start empties it; copy what you want to keep. `ms` is on the
`lap_millis` clock and is the way to tell a new sample from one already seen.
Levels are tenths of a dBm as the CC1101 reports them, not calibrated against
the antenna. The 2.4 GHz rows are the nRF24's one-bit detector (about -64 dBm),
not a level. A packet received with `crc` false is unchecked and often noise.

**Simulator.** `bench/shims/ls_mixrf_sim.c` lists what is on the air; all of it
follows from the clock, so a scripted run always reads the same.
`mixrf=card`, `reader`, `none`, `busy`, `blank` or `wait` as a `LAPSIM_SCRIPT`
step (or `LSSIM_MIXRF` for the whole run) picks a state.

Not checked on a keyboard: sweep speed with all three radios busy, and levels
against a known source.

## API 2.20: the voice and pager logs

The board keeps the last 192 calls of its P25, DMR and NXDN receivers and the
last 200 pages, until a restart. An app reads copies, newest first, with
`LAP_CAP_RADIO_RX`:

- `lap_talk_read(out, max, sizeof(out[0]), systems)`: talkgroup, radio, channel,
  slot, flags, the share received, and how long ago the call began and ended.
  `systems` is a set of `LAP_TALK_P25`, `LAP_TALK_DMR` and `LAP_TALK_NXDN`, 0 for all.
  `lap_talk_seq()` changes when there is something new.
- `lap_pages_read(out, max, sizeof(out[0]), skip)`: address, kind, rate, age and text.

The logs fill while the receiver's own page is open; an app with its own
session (`lap_rx_open`) does not add to them. P25 calls the board was only told
about by the control channel are in the log without `LAP_TALK_HEARD`.

## Broadcast FM in RECEIVER

An app with `LAP_CAP_RADIO_RX` can use `lap_action("fm.broadcast", ...)` while RECEIVER runs WFM. The actions share the dial and the current station card with the operator. They take no new radio lease. Use `fm.submode` with `wfm` for the receiver's last WFM frequency, or `fm.rx` with `wfm` to keep the current dial. Use `fm.freq_hz` for a specific frequency.

```c
char station[96], text[96];
if (lap_action("fm.broadcast", "ps", station, sizeof station) == LAP_ACT_OK &&
    lap_action("fm.broadcast", "text", text, sizeof text) == LAP_ACT_OK)
    lap_printf(1, 3, 7, "%.8s  %.32s", station, text);
```

Arguments and replies use ASCII. Check the return value before reading a reply. The action can be absent on older firmware, and a busy radio, a dial lock or a scanner can prevent a search.

| Argument | Reply or effect |
| --- | --- |
| `status` | State (idle, live, search or timeout), centres checked, elapsed search ms and de-emphasis in us, separated by spaces |
| `source` | Current WFM input (`lr`, `usb` or `idle`). Wait for this to change after a radio request. |
| `lr`, `radio` | Prefer the onboard LR2021 in the broadcast band, or return to the operator's radio choice. This override ends on a manual RADIO choice, mode exit or receiver shutdown. The saved choice stays intact. |
| `search`, `stop` | Request or cancel a single pass. Poll status on later ticks. The pass visits 87.5 through 108.0 MHz every 100 kHz and returns to the original dial unless someone retunes. |
| `hit0` through `hit205` | Nth candidate in ascending frequency order, Hz and quieting score (1 to 100), or empty at the end. The score estimates carrier quality from envelope variance. The search checks tuning offset and accepts correlated FM samples or a distinct 19 kHz pilot. |
| `mem0` through `mem11` | WFM preset in that RECEIVER memory, Hz and optional name. Empty for other modes or unused slots. Use SAVE on the station page for shared presets or `lap_file_write` for private ones. |
| `50`, `75`, `default` | Override the audio time constant for this WFM session or return to the saved setting. |
| `pilot` | Two flags for 19 kHz pilot lock and stereo decoding. The speaker uses the mono sum. |
| `ps`, `pty`, `text` | Complete eight-character station name, programme type number and regional label, or RadioText. These require RDS sync. The name can assemble across repeat transmissions. RadioText grows as contiguous characters arrive and starts over when its message flag or group format changes. |
| `errors` | Counts of clean, corrected and rejected RDS blocks. |

Select a hit and wait for RDS. The search dwell is shorter than a full station name. On LR2021 the 250 kS/s path uses a 192 kHz filter, so modulation near the channel edges can lose sidebands. The decoder reports pilot lock but stays mono on LR. The 256 kS/s RTL-SDR and HackRF inputs support stereo separation when locked. All three use the same RDS block checks and burst correction.

PTY is carried in block B of every group. PS needs all four addresses in type 0 groups, and RadioText needs the payload blocks of type 2 groups. Both accept clean words on the first observation and require a matching repeat when the address or payload needed correction. A RadioText format or message flag change needs a clean block B. A valid PTY and even block sync can precede either text field. Some stations omit RadioText.

Include `lap_fm_rds.h` and call `lap_fm_rds_errors(&errors)` for a typed counter snapshot from the `errors` action. The counters include blocks checked during sync, so the ratio of rejected blocks to total checked blocks covers the tracked periods. Corrected blocks can maintain framing even when their payload is withheld on a noisy channel. A receiver retune or reset starts the counters over.

The bench console's `bcast` report includes `RDS57`. Its level is the estimated RMS around the 57 kHz subcarrier in millionths of full FM deviation and includes in-band noise. The frequency estimate uses the decoder's sample clock and is zero during sync acquisition. The type mask and RadioText completion flag describe the received groups.

`bcast rdsbits start` arms a ten-second metadata capture. Once complete, `bcast rdsbits read` returns hex-encoded bytes, MSB first, between the `RDSBITS` row prefix and the `RDSBITS end` marker. A retune or receiver shutdown discards the capture. Keep live captures private. The host `test_fm_rds_recovery --capture` check takes the decoded bytes and reports block counters, bits observed while synced, sync acquisitions and field presence.

To compare sample rates, run `test_wfm_rds` in the host bench. Its four-second synthetic station has the same programme and noise seed at both rates. At 12 dB carrier-to-noise ratio the 250 kS/s decoder recovered 41 RDS groups against 44 at 256 kS/s. A separate 250 kS/s run with a model 192 kHz filter recovered 42. All three decoded the name, programme type and RadioText at 12, 18 and 24 dB. None recovered the name or text at 6 dB. These results describe this waveform. The filter model does not measure the LR2021 response or predict antenna sensitivity.


## Leaving a receiver app

Return `false` for `LAP_KEY_BACK` on the receiver's tabs. A genuine detail
page or app-owned modal can use Back to close one level. Shared keyboards,
pickers, and menus handle their own Back.

The radio template leaves receiver cleanup to the host. After the next
screen is drawn, the worker releases the closing app's radio sessions.
The app can still call `lap_rx_close()` while it is running to switch
receivers. A service that stays active can keep its sessions.

Keep `leave()` free of waits and work that drains a receiver or card job.
In `draw()`, read one ready snapshot or work through a bounded batch.
For IQ that needs continuous processing, use a DSP worker and display
its latest completed result.
