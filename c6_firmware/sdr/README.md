# ESP32-C6 radio trials

The T-Display-P4 talks to a matching ESP-Hosted 2.12.9 image over SDIO.
It retains the LakeShark Wi-Fi monitor forwarder. The normal C6 image
without the IQ service still works for Wi-Fi and Bluetooth. These builds
need board validation before deployment.

FALLS and SWEEP have a C6 / 2.4 GHz choice in OPTIONS. A row covers
2400 to 2484 MHz in three separate captures centred at 2414, 2442 and
2470 MHz. Each uses the middle 28 MHz of an 80 MS/s look. The screen
shows the most recent start spacing and lost looks, and CLEAR resets the
peak hold. Short transmissions between looks can go unseen. The scale
is dBFS. [CELL WATCH](../../docs/CELL_WATCH.md#high-bands-with-the-t-display-p4-c6)
uses the slower rate to fit a subframe into one look.

The C6 has one radio. Accepting a search or wide view suspends Wi-Fi
scans, Bluetooth listening and Remote ID reception on it. The network
connection can drop. A hotspot, update, remote desk, active monitor
capture or Bluetooth connection can prevent a start. BACK or STOP
releases the radio and lets the station retry. If the link fails, the
C6 lease expires after two seconds without a host message. After reset
the receiver starts idle. Check that normal service has returned before
relying on either watcher.

## App API 2.22

Use LAP_CAP_RADIO_RX. A lap_c6_plan_t specifies a centre in whole kHz
expressed as Hz, a rate of 16000000, 40000000 or 80000000 pairs/s and a
gain step or -1 for automatic gain. For one frequency set steps to 1.
For a sweep set step_hz and steps. Call lap_c6_start, then lap_c6_read
with room for 16380 pairs of signed 16-bit I,Q. The ten sample bits are
left aligned. Zero means wait. Check negative returns, sequence numbers,
device_us, clipped and lost. Call lap_c6_stop on exit.

Use device_us as the reference for a timed request. The clock wraps at
32 bits. Set timed and choose first_us up to 500000 microseconds ahead
with time for the link and tune. Set every_us to zero for a single look
or 2000 to 500000 for periodic attempts. Leave jitter_us zero for these
requests. Use the actual trigger stamp to place a look. The service
rejects a missed one-shot and skips missed periods. No samples cover
those gaps. Apps can request a search with lap_cell_start using
LAP_CELL_C6_LTE or LAP_CELL_C6_NR and zero Hz, or a single LTE
downlink frequency. An app cannot consent to interrupt background users.

## Short transmissions in API 2.24

RF LAB has a C6 signal generator in OPTIONS. The MODE key cycles through
a single carrier, a stepped sweep, an editable amplitude pattern and
capture. DISSECT and SUB-GHZ have the envelope recorder under OPTIONS
and SETTINGS respectively. RECORD checks up to 64 short looks at a
fixed gain. The first unclipped look with at least 10 dB between its
quietest and loudest 32 us intervals supplies 31 relative levels.
REPLAY applies those levels to a new carrier for 992 us. A partial
burst, an unrelated signal or a gap between looks can change the result.
The phase, frequency deviations and original power are lost.

Start a plan with `lap_c6_tx` in response to a user action. Declare
`LAP_CAP_RADIO_TX`. A return of zero queues a private copy of the plan.
Poll `lap_c6_result` each frame until it returns 1 or a negative error.
Use `lap_c6_stop` to cancel or leave. A lost reply leaves delivery
uncertain, so the driver never repeats a TX request on timeout.

The C6 checks every plan against 2400 to 2483.5 MHz with an 11 MHz
margin on each side of the outermost centres. A sweep advances in 5 MHz
steps on channels 1 through 13 with the carrier off between steps.
Each plan allows up to 300 ms of programmed dwell and gaps, followed by
a two second cooldown. The C6 checks the run number on each heartbeat
and cuts the plan after 100 ms of silence. An independent 75 ms timer
resets the chip if the carrier fails to stop. These software checks
cannot measure spectral leakage or antenna power.

For a post-burst look, declare `LAP_CAP_RADIO_RX` too and set `listen`.
After completion use `lap_c6_read` once. Subtract `off_us` from `rx_us`
as unsigned 32-bit values for the time between the carrier stop routine
returning and the capture trigger. The requested `first_us` schedules the
first tune command. The reported `first_us` follows that call. Neither
stamp measures the RF edge.

For a small Wi-Fi broadcast, set `packet_bytes` and copy the payload
into the plan. Use one step on channel 1 through 11 and specify the
power limit in dBm. The driver supplies the addresses and a fixed
experimental EtherType. The Wi-Fi modem chooses the airtime. The
[SDK header](../../app-sdk/include/lakeshark_app.h) lists the allowed
combinations.

The C6 build uses the IDF 5.5.4 carrier test function and an experimental
digital attenuation control. Its 32-point memory holds gain settings at
32 us intervals. The IDF C6 RF test library has empty `fedump_wr_txmem`
and `fedump_rd_txmem` functions. Its `dactrig` writes a pattern and
returns without starting a DAC transfer. This build has no raw I/Q,
continuous FM or phase modulation output. Verify power, occupied width
and timing on a shielded bench before field use.

## Building and testing

Use build.ps1 with the local Hosted component and an external output
directory. The default builds a temporary memory probe. The `-Capture` switch
builds the receiver and burst service. The hardware takes ownership of the
128 KiB dump bank during a look, so the bank stays out of the general heap.
The SDR service packs output in the bank after the CPU takes ownership back.
Its memory report reads the heap low-water mark without a test allocation.
Check the map for static data below 0x40840000. The build leaves the board
alone. Before installing a trial, verify the return image and the available
ROM recovery path. The trial chooses the previous app at application entry.

For a one-boot trial on the T-Display-P4, the development console accepts
`c6 update <SD path> force trial`. After the C6 accepts activation the P4
restarts without pulsing C6 reset. A normal reset here would end the
trial early. Check `c6 ver` and `c6 sdr` together because the return
image can have the same Hosted version. Once the trial timer has expired
and the receiver is idle, `c6 rejoin` restarts the P4 alone so you can
verify the C6 returned on its own. Check the monitor forwarder and both
wireless services before another trial.

## Keeping the radio image and returning to the forwarder

Run `c6 sdr keep` during a working capture trial to make it the normal C6
image. The memory probe and a trial without a working return slot cannot
be kept. The OTA partition is marked valid, and the C6 records the exact
image and its boot count in NVS. A fresh OTA starts a new trial.

Each kept start records an attempt at app entry. A Hosted RPC reply, an
open transport and a ready SDR message channel let the C6 clear the record
after five seconds. A start that reaches two minutes without that check
restarts itself. A panic or watchdog reset also counts. A short power cut
or intentional restart before the deadline cancels the unfinished attempt.
After three failed starts the C6 verifies and selects the other OTA slot.
If that slot is missing or corrupt, the C6 leaves the running app selected.
The monitor skips timed restarts if it cannot read or save the kept image's
count. A failure before app entry can still require C6 ROM recovery.

To return manually, copy `c6_firmware/net/network_adapter.bin` to the card
as `/lakeshark/c6/ls_c6_net.bin`. At the P4 console run
`c6 update /sdcard/lakeshark/c6/ls_c6_net.bin force`. When `c6 status`
reports that the image is verified, restart the P4 with `safemode reboot`
to bring Wi-Fi and Bluetooth back. Check `c6 ver` and `c6 mon 8` after boot.
The P4's automatic update already accepts a C6 that answers the radio
service or the monitor forwarder ping.

If control replies still arrive but no complete untimed capture arrives
for three seconds, the P4 closes the app's receiver session and reports
`LAP_RX_EIO`. This timeout also applies to FALLS and SWEEP. A scheduled
capture can have a longer wait before its first sample.

The register sequence, filter and tuning work in ls_c6_radio.inc are
adapted from ESPARGOS/esp-sdr at 3ab3b65 under GPL-3.0. The host tests
test_c6_sdr, test_cell_c6, test_nr_ssb and test_c6_inspect exercise
the simulated link, replay and recovery checks. No host test measures
RF coverage, trigger latency, SDIO speed or service restoration on a board.
