# CELL WATCH: experimental cellular anomaly monitor

Open HOME > CELL WATCH.

The current product focus is a standalone P4 passive cell-site-simulator
detector with an attached SDR. A PC or cellular hotspot is not a required part
of that target.

The PC page is part of a separate ground station program and keeps its
selected theme. Open View > Cell Watch,
or use the supplied launcher. HackRF/PC reception and P4/LoRa reports appear
side by side, with Rayhunter connection evidence below. Splitter widths and
the Animate activity preference persist. Animation stops when hidden or idle.
Spectrum and waterfall data come from captured IQ; the LoRa timeline shows
received reports, not transmitter locations or inferred signal strength.

## P4 RF survey and SD baselines

Select a supported downlink band; START repeats a visible sweep. SITE switches
between GPS AUTO and an explicitly selected LOCAL site (useful indoors).
LEARN takes
three complete stationary passes, retains their per-bin maxima and freezes a
baseline. It saves under `/sdcard/cell/` using a temporary file and previous-file
backup. LOAD reads and validates the SD baseline on demand. GPS baselines are
selected automatically when starting at the corresponding location. Without a
fresh fix, LOAD explicitly selects a manual-site baseline: the operator must
verify the location and antenna setup. Baselines do not modify channel profiles.
LOCAL mode ignores GPS for baseline selection and comparison, while leaving
the GPS receiver available to other apps. It still enforces the IMU gate.

The scanner uses the radio-session broker, 256 ksample/s complex U8 IQ, 25 kHz
peak-held bins, 8 FFTs per tune and 29.7 dB requested gain unless OPTIONS >
RTL GAIN chooses another R820T step (7.7, 14.4, 19.7, 25.4 or 37.2 dB). A
baseline records its gain and is only compared at that gain. It discards the
DC region and settles after each retune. It is a sequential survey, not a
simultaneous wideband capture. The UI reports actual completed tune counts and
last-completed-pass measurements. STOP cancels between bounded radio reads;
leaving waits for the worker to release its session before the next app starts.

A changed bin must rise by at least 12 dB, reach at least -65 dBFS, and persist
for three complete comparable passes. These are initial engineering thresholds,
not validated CSS classifiers. Displayed power is uncalibrated dBFS, not dBm.
Adjacent flagged bins may belong to one signal. The baseline is not silently
updated by monitoring, so a persistent change cannot train itself away.

IMU samples are requested every 250 ms and must remain within the acceleration
and gyro quiet thresholds across a pass. Brief driver contention is tolerated;
sensor data older than one second suppresses comparison. The angular-rate
threshold is 5 degrees/second (allowing for observed uncalibrated gyro bias),
and acceleration magnitude squared must stay between 0.85 and 1.15 g squared.
A three-second settling period precedes scanning.
This is a motion screen, not proof of being stationary: constant-velocity travel
and motion between samples can escape it. GPS uses fresh fixes (<5 seconds,
HDOP <=5) and 0.001 degree tiles. A tile or antenna-route change stops comparison.
Tile boundaries can split nearby locations; changing antennas, gain hardware,
orientation or nearby obstructions can still change RF levels at one location.
Use the same RTL receiver and physical antenna for baseline and monitoring;
changing the dongle or antenna requires learning a new baseline.

Supported presets are the windows of B5 (869-894 MHz, also GSM850), B8
(925-960, also E-GSM900), B12, B13, B14, B17, B20 EU, B26, B71 and B28 (APT
700) as two windows, B28 lo (758-783) and B28 hi (778-803). These are
frequency windows, not assertions about which radio technology is present.
The bands above the RTL-SDR tuner (B1, B2, B3, B4, B7, B25, B30, B34, B38 to
B42, B48, B66, B70) are in the table too. A search takes those of the region
set in OPTIONS that the receiver reaches (cell_region_walk, cell_row_reach);
the survey offers only the RTL-SDR's windows. Saved baselines, visits, LoRa
reports and apps name a window by its row, so rows never move and a new one goes
to the end: bench/tests/test_cell_region.c holds the whole table. Not in it:
B11, B21, B31, B32, B43, B85 and B106.

Each window is a downlink only in the region its band belongs to. B20 EU
(791-821 MHz) is Europe's 800 band. In the Americas 791-803 MHz is B28
downlink and 806-821 MHz is handset and SMR uplink: phones transmitting in
bursts, which reads as noise in a survey and is no cell. In Argentina use
B28 lo and B28 hi (Movistar 758-768, Personal 768-778 and Claro 778-793 MHz
in the 2015 award), B5 (869-894) and, with the HackRF, B4/B66; B7 (2620-2690)
and B2 are above the RTL-SDR.

B28 is 45 MHz and a baseline holds 1400 bins of 25 kHz (35 MHz), so it is
two windows. They share the block 778-783 MHz: the LTE search keeps 700 kHz
off each window's edges, and the overlap leaves every raster centre from
758.7 to 802.3 MHz searchable in one of them (with no overlap, centres such
as 780.5, a plausible 5 or 15 MHz carrier, would be in neither). Each of the
three Argentine carriers is whole in one window. EARFCN is TS 36.101's band 28
(`F_DL = 758 + 0.1 (N - 9210)`): B28 lo is 9210-9459 and B28 hi 9410-9659.
A baseline names its window by position in the table (file
`..._b<index>_a<antenna>.bin` and its `band` field), so the nine windows that
shipped before B28 keep their positions; B28 lo and B28 hi are 9 and 10, and
baselines saved earlier still load. The baseline format is unchanged
(version 2).

Where bands overlap, a frequency is labelled by the window being surveyed
(795 MHz in B28 hi is EARFCN 9580, not B20's 6190). Without a window, as in
HIGH RATE, both readings are shown: 763.0 MHz is `B14 5330/B28 9260`, FirstNet
in the US and Movistar in Argentina.

Published values: `cell.busy`, `cell.changed_bins`, `cell.frequency` (MHz).
Actions: `cell.start` and `cell.stop`, both requiring tuning capability.
Start requires the CELL WATCH screen to be open; no RF transmission is added.

## Display and tuner integration

The original 60 MHz pixel clock produced visible whole-screen blue
flashes and repeated 36.8 ms refresh gaps on a 20.1 ms schedule. At 40 MHz the
flashing stopped, with slightly slower-looking updates. Twelve injected touch-route screen changes took 21.6-26.7 ms and the
UI frame interval stayed 42.6 ms; the panel recorded zero late frames across
more than four minutes with GPS and autorotation enabled. These timings do
not measure the entire physical finger-to-photon path.

The current setting is 48 MHz, targeting approximately 40 Hz panel refresh,
as an intermediate setting for on-device validation. UI sleep cadence is
unchanged. Refresh counters are available with `display`. The legacy `disp`
diagnostic concerns the retired LVGL path and is not the right measurement
for this TUI panel.

An explicit park request now rechecks the actual receiver even if the UI's
previous request was also parked: a console `mode p25` can otherwise start RX
without updating the UI's cached request. Opening CELL WATCH parks the
previous decoder, and leaving it cancels the sweep and releases the tuner.

### Hardware validation

* At 48 MHz, the board delivered approximately 40 refreshes/second with zero
  late frames across 6,204 refreshes during baseline learning. After a restart,
  another 4,249 refreshes including live comparison also had zero late frames.
  No blue flashing was seen at this setting. This is an observed
  improvement under tested loads, not proof against every possible load.
* Earlier live scanning measured 42.1-42.6 ms UI frames; a later RF scan measured
  62.9 ms, mostly input/sensor time and the existing sleep interval. The latest
  post-flash idle CELL check measured 42.6 ms with 40 Hz panel refresh and zero
  late frames across 12,980 refreshes. These are load-dependent measurements.
  GPS and autorotation
  were enabled. Touch-route navigation measured 21.6-26.7 ms at the earlier
  40 MHz test setting; post-restart opening at 48 MHz measured 25.3 ms.
* Three local-site B13 (746-756 MHz) passes completed at about 36.2 seconds per
  pass and saved a 1,452-byte `local_0_0_b3_a0.bin` baseline on SD.
* Restarted the board, selected B13 and LOCAL, and used LOAD. The app read the
  SD baseline as READY before new samples were taken. A subsequent full pass
  compared real RF readings against it; observed changes were below the
  persistent-rise threshold. No simulator detection is claimed.
* HOME navigation during an active sweep cancelled it and released the tuner.
  The test also exposed and fixed the cached-park issue described above.
* The original police and fire channel entries and the active, local and
  new-england SD profiles remained present with unchanged listed sizes.
* Latest host verification passed 169 test executables, 62 C++ header checks, board
  rules and module-shadow checks. The four added cases exercise persistence
  thresholds, invalid data/motion, baseline checksum/context rejection and
  coverage of every planned bin across all five presets.

The early B13 baseline checks used the earlier antenna setup. Both SDRs now
have larger 915 MHz antennas. Later local B5 learning and comparisons used the
larger antenna, and that baseline was successfully loaded after a reset. Learn
again after any antenna or receiver change. Learning
refuses moving or stale IMU data and leaves the old SD file intact on failure.

## Corrections to the supplied proposal

* R820T coverage ending at 1766 MHz excludes DCS1800 downlink (1805-1880 MHz),
  PCS1900 downlink, LTE B2/B4/B25 downlink. Do not confuse uplink with downlink.
  See [3GPP TS 45.005, band definitions](https://www.etsi.org/deliver/etsi_ts/145000_145099/145005/18.00.00_60/ts_145005v180000p.pdf)
  and [TS 36.101, table 5.5-1](https://www.etsi.org/deliver/etsi_ts/136100_136199/136101/12.24.00_60/ts_136101v122400p.pdf).
* GSM shutdown does not make all energy in its former spectrum suspicious.
  Cellular allocations overlap across technologies; power alone cannot identify
  GSM, a cell identity, an operator, or a simulator. The supplied T-Mobile 2024
  shutdown date is not a sound basis for a detector rule. Consult the operator's
  [network evolution page](https://www.t-mobile.com/support/coverage/t-mobile-network-evolution).
* T3212 = 0 disables periodic updating; it does not force constant updates.
  [TS 24.008, MM timer information](https://www.etsi.org/deliver/etsi_ts/124000_124099/124008/14.08.00_60/ts_124008v140800p.pdf).
* Seeing the same cell while a receiver changes position does not prove a moving
  tower. A real fixed tower can cover a large area.
* Carrier offset inferred from arbitrary undecoded energy is not a reliable
  transmitter fingerprint. Receiver oscillator error and modulation must be
  separated first. This app does not pretend to measure that fingerprint.
* A nominal 200 kHz GSM channel does not establish that continuous GSM decoding
  works through this USB path. Symbol timing, filtering and dropped samples
  require a separate measured receiver experiment.

[SeaGlass](https://techpolicylab.uw.edu/wp-content/uploads/2018/07/SeaGlass-Enabling-City-Wide-IMSI-Catcher-Detection.pdf)
supports investigating several independent anomalies with historical context;
its observations do not turn a generic spectral change into confirmed CSS
detection. P4 RF observations leave identity unknown; separate, successfully
decoded PC broadcast observations can include identity. Neither issues a
"safe area" verdict when no anomalies are found.


## One search, one book of cells (2026-12-22)

Both receivers now run the same analysis (`cell_look.c`) on 80 ms captures
and file what they find in one book (`cell_book.c`, `cell_store.c`): up to
256 cells in PSRAM, saved to `/sdcard/cell/cells.txt`. A cell counts once
something backs the first sight of it: a MIB, a SIB1 or a second capture.

What changed in the analysis:

- Every cell in a capture is found, not only the strongest sync. Two sectors
  of one site send the same timing, and the older search kept the first PCI
  that matched. At 751 MHz on the bench that was one sector while the readable
  cell was its neighbour: 1 of 54 windows gave a MIB. The same recordings now give
  SIB1 in 54 of 54, from 2.8 counts rms up to 9 % clipped samples.
- MIB and SIB1 soft bits are added over captures while the cell stays the
  same, so a weak cell is read after a few looks.
- HIGH RATE sets its own gain for each channel: up while the samples are
  quiet, down as soon as any of them reach the rail.

The HIGH RATE console search is `celliq auto <Hz|list|all|band <row>>`.
On the P4, CELL WATCH uses the middle of each carrier for RTL-SDR discovery.
When the search finishes, it tries SIB1 on the strongest cells with a confirmed
MIB. It can read narrow cells in one capture. For wider cells it retunes across
the downlink at 2.4 MS/s and uses the same subframe and redundancy version from
repeated broadcasts. Each slice has its own timing and phase estimate. A name
requires both the SI-RNTI control CRC and the SIB1 transport CRC. Grant changes,
weak signals and gaps can prevent a read. The follow-up has a ten-second budget.

With the US region active, an LTE channel wholly inside the FirstNet broadband
block can show AT&T as **likely by frequency**. The hint follows the nationwide
Band 14 licence and does not supply a PLMN. Apps reading the cell book receive
the PLMNs from successful SIB1 reads. [FCC 24-114, paragraphs 13-14](https://docs.fcc.gov/public/attachments/FCC-24-114A1.pdf#page=7)

WARDRIVE runs the RTL-SDR search as one of the SDR's jobs (`CELL_LTE_DRIVE`,
one band a time) under the same receiver lease, and reads the book for its
finds, whichever receiver made them.

## High bands with the T-Display-P4 C6

On boards with the matching [C6 receiver firmware](../c6_firmware/sdr/README.md),
open OPTIONS and choose C6 HIGH BANDS. For a short check, choose an LTE
preset. The full LTE search tries those centres first, then checks the
500 kHz grid before the remaining 100 kHz centres. A full pass takes many
short captures and can take a long time. STOP keeps the observations so far.

The LR2021 can finish its low-band search first. Both searches update the
same list, and the C6 needs no USB receiver. The C6 search covers the part
of the [LTE downlink raster](https://www.etsi.org/deliver/etsi_ts/136100_136199/136101/15.10.00_60/ts_136101v151000p.pdf#page=43)
at 1950 to 1995, 2010 to 2025, 2110 to 2200, 2300 to 2400 and 2496 to
2690 MHz (upper edges excluded). The antenna and front end limit what the
board will actually hear.

Two agreeing sync observations establish a candidate. Two consistent
broadcasts give a frame number and timing for subframe 5 of an even frame.
Only a decoded SIB1 supplies a network identity. The displayed operator
comes from the advertised PLMN and the local name table. Unnamed means
there is no decoded identity for that entry. A gap, a weak signal or a
late trigger can cost a broadcast.

5G NR / SS BLOCKS searches selected FR1 synchronisation rasters at 15
and 30 kHz spacing. A result requires PSS and SSS plus a PBCH with a
valid CRC. The details show the MIB and the beam index. The block carries
no operator name, so the list says 5G NR UNNAMED. The search decodes
public broadcast channels only. See the [raster](https://www.etsi.org/deliver/etsi_ts/138100_138199/138104/15.21.00_60/ts_138104v152100p.pdf#page=46),
[SS block mapping](https://www.etsi.org/deliver/etsi_ts/138200_138299/138211/17.10.00_60/ts_138211v171000p.pdf#page=110)
and [broadcast channel coding](https://www.etsi.org/deliver/etsi_ts/138200_138299/138212/16.14.00_60/ts_138212v161400p.pdf#page=19).

## LTE physical-cell search on the P4

SEARCH walks one band or all of them. The screen displays the actual
frequency and completed/total frequency count. This is a finite pass; START is
the separate repeating RF survey. STOP and HOME cancel the current task and
release the RTL receiver. A completed pass does not mean the area is safe.

The LTE detector searches FDD, normal cyclic prefix, at 1.92 MS/s. It requires
repeated PSS/SSS matches at the expected five-millisecond spacing and checks
both half-frame sequences. It reports physical cell identity (PCI), frequency,
carrier offset and correlation quality. PCI is reused across networks and is
not a globally unique network/cell identity.
TDD, extended CP, GSM and 5G NR are not supported by this search.

The worker uses 80 ms captures, rejects incomplete or reported-loss captures,
and stops the USB stream between frequencies. Detections are journaled at
`/sdcard/cell/lte.jsonl`, rotating at 1 MB to `lte.previous.jsonl`.

### Band table, occupancy gating

The band table is the TS 36.101 FDD downlink table (E-UTRA band, N_offs-DL),
so every cell row shows its EARFCN (`F_DL = F_low + 0.1 MHz * (N - N_offs)`),
and the band picker shows each band's EARFCN range.

LTE is gated by default (OPTIONS > LTE SCAN: GATED). The search first sweeps
the band with the 25 kHz energy pass at 1.92 MS/s (about 37 tunes for B5
instead of 447 at 256 kS/s). Bins held 5 dB above the pass's fifth-percentile
floor, at least 0.8 MHz wide, become plateaus. A plateau close to 1.08, 2.7,
4.5, 9, 13.5 or 18 MHz yields its midpoint on the 100 kHz raster (and the
neighbour when the midpoint is near a raster boundary); other widths, such as
merged carriers, yield the points half a standard width from each edge. Only
those raster points get the PSS/SSS search. OPTIONS > LTE SCAN: FULL tries
every raster point as before. A cell weaker than about 5 dB over the floor in
a 25 kHz bin can be missed by the gate and found by FULL; a band with no
plateau reports that and suggests FULL. The occupancy trace, the plateaus,
the points searched and the cells found are drawn on the band chart (braille
dots, with `=` occupied, `+` searched, `*` cell).

### Survey chart against the floor, and clipping

The survey chart used to draw raw dBFS on a fixed -110..-30 scale. Receiver
noise alone reads about -68..-57 dBFS in a 25 kHz bin peak-held over its
tune, so noise filled more than half of the chart and a carrier 15 dB above
it barely stood out: it read as huge noise in
the 800 MHz band. Every survey pass now takes the same fifth-percentile
floor and plateau reading as the LTE pre-pass (`cell_floor`,
`cell_columns`). The chart runs from about 6 dB below the floor to 54 dB
above it, the floor is a dotted line, columns within 5 dB of it are drawn
faint, carriers (plateaus at least 0.8 MHz wide and 8 dB over the floor) are
green as in the LTE view, and anything else clear of the noise is cyan. The
legend gives the floor in dBFS. A baseline dash is drawn only where the
baseline held more than noise. The LTE occupancy chart uses the same scale.
Each pass prints `CELL_PASS band= floor= carriers= compared= changed=` on
the console.

The sweep counts the I/Q bytes at the converter's rails (0 or 255) in what
each tune folds into the spectrum, and keeps the worst tune
(`ls_sweep_run_rails`). A tune with more than one rail byte in a thousand is
clipping: its levels, and the images clipping folds into other bins, are the
receiver's. Such a pass is neither learned nor compared. LEARN stops at it,
WATCH shows it without comparing and resets persistence, and the screen
reads `RTL overloaded at 786 MHz - lower gain` in red until a pass comes
back clean. The LTE pre-pass reports it too but still searches, since only a
cell that synchronises is listed. Each pass prints `CELL_RAILS band= gain=
worst_hz= worst=rails/bytes pass=rails/bytes overload=`. The threshold is per
tune, not per pass: a strong carrier clips the tunes that hold it, and a
whole-pass share would dilute that by every quiet tune. A nearby site that
clips at 29.7 dB can be surveyed at a lower OPTIONS > RTL GAIN, with a new
baseline learned at that gain. The threshold has not yet been checked on
hardware against a site known to clip.

### Dongle clock from the cells

An eNodeB carrier is within about 0.05 ppm of nominal, so the carrier offset
measured on a synchronised cell is the dongle's own crystal. Each cell gives
`ppm = applied - 1e6 * cfo / carrier` (positive: the dongle runs fast), one
observation per carrier and PCI. The median over them is shown as
`DONGLE +9.6 ppm / 3 cells / +-0.4`. Until a cell is heard the PSS search
covers +-40 kHz (17 templates per root) where the scan showed a carrier and
+-5 kHz elsewhere; with one cell heard it covers +-5 kHz around the expected
offset, and with two that agree only that offset. On the P4 an empty channel
takes 0.74 s at +-5 kHz and 0.28 to 0.30 s at one offset (2.17 s before the
shared transform and sums), a channel with a cell 0.45 to 1.4 s with its MIB. When two observations agree within
2.5 ppm the tuner correction is set to the rounded median through the radio
endpoint (`rtlsdr_set_freq_correction`), for every app, until the dongle is
replugged. The first capture after a correction searches the whole range and
must land within 3 ppm of the estimate; otherwise the correction is taken
back. OPTIONS > DONGLE PPM clears it. The sign of the correction on a real
dongle is therefore checked by the receiver itself, not assumed.

### Cells, power and MIB on the RTL path

Several cells on one carrier (sectors with different N_ID(2) or timing) are
all reported and go into the book of cells. Each
has an RSRP-like level: the mean power of the port 0 reference signals in the
central six resource blocks, dB relative to a full-scale complex tone per
resource element, at the survey's RTL gain (29.7 dB unless OPTIONS > RTL GAIN
says otherwise). It compares cells heard with one antenna at one gain; it is
not dBm. When the PSS/SSS search finds cells, the search
captures 80 ms once per carrier and runs the existing PBCH decoder on each
(MIB: bandwidth, antenna ports, SFN) with no HackRF restart.
The journal gains `earfcn`, `rsrp_dbfs` and `ppm` on
`LTE_SYNC` lines, and `LTE_MIB` lines.

A public recorded signal was independently decoded by LTE-Cell-Scanner's C++
CellSearch as PCI 301, 100 resource blocks, normal CP, two antenna ports. The
same signal replayed through the P4 detector produced PCI 301, six hits, five
consistent pairs, and completed in 1.976 seconds. This is a replay validation,
not a locally received tower. Replay diagnostics cannot emit live reports or
train RF baselines. Host regression also rejects noise, cancelled analysis,
and broken repeated synchronization sequences.

The local 739 MHz signal has also been received directly on the P4/Nooelec:
an 80 ms capture at 1.92 MS/s completed with zero reported drops, PCI 244,
eight synchronization hits and seven consistent pairs. The latest post-flash
repeat produced PSS 0.555, SSS 0.729 and took 2.567 seconds to analyze. An
automatic B12 scan previously found the same PCI and delivered it over LoRa.

## LoRa remote reporting

The onboard LoRa radio carries reports; it does not decode cellular signals.
The T-Beam Supreme on COM4 runs a MeshCore USB companion and feeds the PC
P4/LoRa panel inside CELL WATCH. The P4 REPORT picker selects a known MeshCore destination;
Reports OFF disables these automatic addressed messages. Destination choice
is persisted at `/sdcard/cell/report.txt` and loaded at startup.

Current pair: P4 SHARK -> LS Cell Gateway. Both use 910.525 MHz, SF7,
62.5 kHz bandwidth and coding rate 4/5. P4 transmit power remains 22 dBm and
receiver power 10 dBm. This preserves the configured local link; it does not
claim compatibility with every public MeshCore preset. Receiver firmware is
MeshCore companion-v1.17.1, source commit
`d92964352441e53b93e8667b802e04f6e072b39e`, built for
`T_Beam_S3_Supreme_SX1262`.

CW1 messages carry a boot identifier, sequence, observation type, current
frequency, optional PCI, quality flags and fresh GPS when available. Types
include RF unverified/compared/rise, LTE progress/completion/failure, receiver
loss, stop and explicit test. LTE progress is sent every two minutes; new
physical-cell observations and terminal state changes are sent promptly.
The recipient ACK is shown separately from merely queuing a transmission.
The authenticated MeshCore return-path ACK handling was corrected and actual
recipient ACKs have been observed. The ground station rejects malformed
reports, deduplicates them and marks stale/disconnected reception clearly.
It does not infer a simulator from a report or from an absent report.

PC LoRa logs are under `%LOCALAPPDATA%/LakeShark/cell-watch/`. There is no
persistent P4 outbound report queue yet; a disconnected gateway can miss data.

## HackRF broadcast identities on the PC

The normal arrangement is HackRF on the PC and Nooelec on the P4. Direct
HackRF-to-P4 support is undergoing a separate USB test. The PC page displays
LoRa reports and HackRF broadcasts side by side. Select Lower cellular
bands, PCS 1900, AWS 2100, or a custom center and press Search. Capture and
analysis run in a worker so the window remains responsive. Search is one pass.
Stop cancels the receiver/decoder and preserves completed observations.

Native `hackrf_transfer` captures at 19.2 MS/s with RF amplifier and bias power
off, LNA/VGA gain 32/32. It requires the full sample count and rejects captures
with more than 1% saturated sample components. Initial settling samples are
discarded. The same C synchronization detector searches each capture on a
100 kHz raster; candidates get a new centered recording for full decoding.
This limited search can miss weak cells, other duplex modes and signals with
larger receiver offset. Antenna coverage does not expand decoder support.

An external AGPL-3.0 LTE-Cell-Scanner Octave process decodes broadcast system
information from SI-RNTI allocations. Only CRC-verified BCCH blocks accepted
by its ASN.1 decoder enter the table. SIB1 supplies advertised PLMN, tracking
area code, cell identity, barred status and receive-selection threshold.
SIB presence and reselection priorities are extracted. A legacy-network
priority review requires LTE priorities from the same capture, frequency,
PCI and SIB1 identity. If SIB1 schedules SIB5 and it was not decoded, the
comparison stays incomplete. A short SIB1 schedule is informational.
These rules are not proof of a downgrade attack. No subscriber traffic,
paging identities, attach procedure or
cellular transmission is used by this adapter. Broadcast identities are not
authenticated and can be spoofed.

Replay is explicitly labeled and excluded from live baseline learning. A manual area
baseline requires the same advertised cell identity in three distinct live
captures in that area, followed by Store area baseline. Later identities,
TAC changes and access/selection changes are marked for review. The baseline
is frozen until explicitly replaced; three sightings do not establish trust.
Keep location, antenna, receiver settings and orientation comparable.

These PC broadcast baselines and observations are stored under
`%LOCALAPPDATA%/LakeShark/cell-broadcast/`, not on the P4 SD card. P4 RF baselines,
LTE journal and report destination remain on SD. Captures are retained locally
for diagnosis; there is no automatic capture-retention limit yet. Under the
packaged desktop host, Windows may redirect LOCALAPPDATA into its package
LocalCache; the application uses the environment's actual path.

### Decoder setup and source

The configured PC already has native HackRF tools at `C:/HackRF/bin`, Python
3.12 with PySide6/pyserial/numpy, and Ubuntu under WSL with Octave, signal,
communications and statistics packages. The external decoder is checked out at
`work/lte-reference`, source commit
`e7f71cbd4fa9f5ee5b97a58b2fb236ac13e4b8b1` from
[JiaoXianjun/LTE-Cell-Scanner](https://github.com/JiaoXianjun/LTE-Cell-Scanner).
The supplied patch includes the adapted receiver, incremental JSONL BCCH
output, SI-RNTI-only PDCCH selection, and corrected control-region mapping.
The reference code assumed fixed pilot positions; using the actual PCI modulo
three resolved the local PCI 244 SIB1 decoding failure. See
[TS 36.211](https://www.etsi.org/deliver/etsi_ts/136200_136299/136211/16.07.00_60/ts_136211v160700p.pdf).
Decode always reads the supplied
IQ; it does not reuse upstream filename-only MAT caches. Temporary ASN.1
payload names are unique per decoded block.

For another installation:

1. Install Python and the ground station `requirements.txt` dependencies.
2. Clone the external decoder at the commit above and apply
   `LTE-Cell-Scanner-cell-broadcast.patch` at that repository root.
3. In Ubuntu WSL install `octave octave-signal octave-communications
   octave-statistics gnuplot-nox build-essential`. Build its ASN.1 decoder:
   `cd asn1_test/LTE-BCCH-DL-SCH-decode && make -f Makefile.am.sample -j6`.
4. Set `LAKESHARK_HACKRF_TRANSFER` to the native Windows `hackrf_transfer.exe`,
   `LAKESHARK_LTE_DECODER` to that repository, and `LAKESHARK_LTE_SYNC_DLL` to
   `lte_sync.dll`. The supplied DLL is compiled from the included P4 C source
   (`lte_sync.c`, `-shared -O3 -DLTE_SYNC_SEARCH_SAMPLES=57600`, with its
   include directory, linking libm). The PC DLL searches the full capture;
   the P4 retains a shorter search window to control processing time.
5. Run `python run.py --cell-watch --cell-connect` from the patched ground
   station. Select the receiver's actual COM port if Windows renumbers it.

The supplied PowerShell launcher uses this PC's existing paths. The DLL,
firmware and patches have SHA-256 values in the build manifest. The external
AGPL license is included separately; original attribution is retained.

### Additional hardware validation

* A P4 panic was decoded from its saved core dump: an assertion in USB host
  bulk descriptor completion, rather than a display or LTE DSP stack overflow.
  The old stop/re-prime path relied on delays before freeing/reusing transfers.
  It now tracks pending callbacks and waits for ownership to return; on timeout
  it keeps those buffers and refuses a new stream. USB errors mark sample loss.
* The rebuilt application was flashed at 0x10000 and verified by esptool.
  One complete 237-frequency B5 scan then finished without restart. At 28,817
  panel refreshes it reported 40 Hz and zero late frames, reset reason power-on.
  LoRa delivered periodic progress and the end-of-pass report.
* Switching into P25 started a live RTL stream; returning to CELL WATCH parked
  it. Cancelling an LTE search through HOME released the receiver. Route timing
  was about 26-41 ms in those checks, not a finger-to-photon measurement.
  One 45.9 ms panel gap occurred during the later P25 test. This is not a claim
  of zero late frames under every load, and local P25 speech quality was not
  established by that idle-channel test.
* Full firmware host verification passed, including the new delayed-USB-callback
  ownership regression, LTE recorded-signal cases, C++ header checks, board
  rules and module-shadow checks. Twenty-three ground-station parser/baseline/analysis tests
  passed.
* A known public 1815.3 MHz recording decoded PCI 301, PLMN 206-01, TAC 9340,
  ECI 46136578, plus SIB2/SIB3. The GUI labeled all these observations REPLAY.
  These identities are not evidence of a local Belgian operator or local tower.
* Native HackRF captures completed across lower cellular, PCS and AWS centers.
  A 739 MHz recording decoded its PCI, 50 resource blocks (10 MHz),
  PLMNs, TAC, ECI and an unbarred SIB1, matching an independent reference.
  Reanalysis in the integrated GUI repeatedly recovered CRC-verified SIB1
  records.
  This successful file was originally captured at 10 MS/s and resampled to
  19.2 MS/s. Fresh native 19.2 MS/s tests have recovered MIB but have not yet
  reliably recovered SIB1. Three distinct live SIB1 captures have not been
  established, so no validated local identity baseline is claimed.
* Native Qt verification passed embedded tabs, side-by-side layout, theme use,
  motion controls, hidden-animation suspension, bounded external logs and
  asynchronous process cancellation on close.

## Rayhunter connection evidence

Rayhunter complements the SDR observations by analyzing a modem's connection
messages. The integrated panel imports desktop JSON or daemon NDJSON, preserves
severity/timestamps/version metadata and runs the official Windows checker on
QMDL or compatible cellular PCAP/PCAPNG recordings. It cannot consume raw
HackRF IQ. See [EFF's reanalysis guide](https://efforg.github.io/rayhunter/reanalyzing.html).

The configured checker is v0.12.0. Its official Windows release ZIP was verified
against published SHA-256
`30acca2c5d639cd55d32e0df9b4744565a901cc7c3745e47ee5b19680a469d2a`.
Set `LAKESHARK_RAYHUNTER_CHECK` to `rayhunter-check.exe`. Download and licensing
details are in the [official release](https://github.com/EFForg/rayhunter/releases/tag/v0.12.0).
It runs as a separate executable; the supplied source patches do not embed it.

Each reanalysis writes a separate report and checker log under the configured
ground-station directory, normally `%APPDATA%/LakeShark/rayhunter-analysis/`.
Original inputs remain unchanged. Stop and a ten-minute timeout cancel the
owned process. Failed runs retain the previous report. Imports are historical
evidence and never train the SDR baseline or generate LoRa observations.

The official checker passed an end-to-end empty-QMDL GUI test, correctly showing
"No analyzable messages". Parser fixtures test formats and malformed inputs.
No real modem capture or controlled simulator dataset has been tested here.
Live Rayhunter operation requires a supported modem diagnostic interface;
the P4, HackRF and LoRa radio do not supply it. See
[supported devices](https://efforg.github.io/rayhunter/supported-devices.html) and
[porting requirements](https://efforg.github.io/rayhunter/porting.html).

## HackRF directly on P4: bounded diagnostic

The CELL WATCH screen now has **HIGH RATE**. Its picker explains the restart;
choose **Restart into HackRF** to start a focused capture session. C6/Bluetooth
and audio startup are skipped. The display, touch, keyboard, 9-axis IMU, GPS,
LoRa and SD remain available. The normal OS's saved receiver and audio settings
are not replaced. **NORMAL OS** opens the return/restart choice. The boot button
also returns to normal once a capture has finished. The mode is a one-session
software-restart request: an ordinary reset or power cycle returns to normal.

The focused screen provides CHECK CELL, frequency, sample rate, capture length,
LoRa destination and NORMAL OS controls. Complete captures save CU8 IQ and
matching JSON metadata under `/sdcard/cell/hrf_*.cu8`. Metadata includes CRC,
frequency, sample rate, dropped bytes, GPS validity and the accelerometer,
gyroscope, magnetometer and heading at capture start. The nine axes provide
orientation/motion context, not proof of a simulator. A single start snapshot
cannot exclude movement later during capture. The amplitude plot is measured
IQ amplitude across capture time, not a calibrated frequency spectrum.

With CELL WATCH open and scanning stopped, the new command
`celliq hackrf 739000000 2000000 80` requests an 80 ms HackRF capture.
Permitted values are 600-2690 MHz, 2-20 MS/s and 20-1000 ms, limited to 4 MB.
`celliq status` reports the actual source, bytes, duration, reported drops and
completion; the diagnostic explicitly rejects an unavailable HackRF endpoint.
RF amplifier is off. The existing adapter converts signed HackRF IQ to the
unsigned format used by LakeShark.

CHECK CELL now performs filtering and repeated LTE FDD normal-CP PSS/SSS
analysis on the P4 after a valid capture. It displays PCI, repeat/pair counts
and processing time, then saves that evidence in the IQ sidecar. USB reception,
filtering, synchronization and SD writes have separate progress labels.
`celliq sync` also accepts complete captures at 1.92 MS/s or 2-20 MS/s; it
examines at most 80 ms. The 129-tap, 96-phase filter keeps the central LTE
channel and rejects aliases before conversion to 1.92 MS/s. It does not replace
the separate full-bandwidth path needed for SIB decoding. Raw IQ is preserved.

This is physical-cell synchronization, not decoded operator/TAC/ECI or a CSS
classification. The normal automatic survey still uses RTL-specific rates;
the focused HackRF screen currently checks the selected center frequency.
Noise, missing sync or an incomplete capture never mean the area is safe.

Before the focused profile, ordinary-OS 2 and 4 MS/s 80 ms captures completed
without reported drops. At 8 MS/s, an 80 ms capture overflowed the ring and was
rejected; two 30 ms captures completed without reported drops. Moving a console
log before RX activation fixed an additional startup loss. All losses, including
startup/discard failures, are now included in diagnostic output.

The second 8 MS/s short capture was exported and verified against its CRC32
`db1ef573` (480,000 bytes). Offline filtering/resampling and C synchronization
analysis on the PC found local PCI 244, six hits, five pairs, PSS 0.930 and
SSS 0.978. This earlier check established usable signal reception through
HackRF directly on P4; that particular analysis ran on the PC. HackRF's
manufacturer recommends sampling at least 8 MS/s and filtering/decimating for
lower-bandwidth work; the lower-rate tests are transport diagnostics.
[HackRF sample-rate guidance](https://hackrf.readthedocs.io/en/latest/sampling_rate.html)

With the focused profile and dedicated capture worker, 8 MS/s and 10 MS/s
80 ms captures completed without reported drops and were saved with GPS/IMU
metadata. The measured acquisition times were 80.7 ms and 82.0 ms. At 19.2 MS/s,
the same requested duration took 151.9 ms despite a zero ring-drop counter.
That rate is not validated: USB backpressure can lose samples inside the radio.
The new timing check rejects captures taking more than 125% of nominal duration
plus 5 ms. Successful short captures are not proof of sustained operation.

The high-rate boot showed about 71 KB of DMA-capable free memory after backend
startup versus about 2.7 KB in the earlier normal boot. Display checks during
capture showed approximately 40 Hz, zero late frames and about 42.5 ms UI frames.
Both IMU chips initialized, and actual accelerometer, gyro, magnetic and GPS
values appeared in the screen and SD sidecars. Heading is an uncalibrated,
level-board magnetic estimate; nearby metal and tilt can distort it.

The on-device restart picker was tested both by cancelling and by entering the
focused profile. NORMAL OS returned through its picker, restored the ordinary
P25 preference and restarted the C6/BLE link successfully. No persistent mode
preference was overwritten.

The earlier high-rate build checks repeated 10 MS/s at 80 ms: 1,600,000 bytes in
82.0 ms, zero reported drops, CRC32 `1b3421f3`. A 19.2 MS/s attempt took
151.7 ms and was correctly rejected rather than saved as a complete capture.
The earlier over-slow test file and sidecar were renamed with `.rejected` on
SD. A real MeshCore link test from the focused profile reached the PC receiver.
The normal RF/LTE scan reports remain automatic; the focused raw-IQ capture
screen does not yet generate automatic capture summaries over LoRa.

The subsequent on-P4 analysis build (SHA-256
`b45f1119b8c0c8df757eafa30af364d3b39482de15a96ef8911a290f6bd52f69`)
found PCI 244 in two fresh 739 MHz, 8 MS/s, 80 ms captures. Both had 16 matched
observations and 15 timing/half-frame pairs. Analysis took 3.906 and 4.469 seconds;
the IQ and result metadata were saved on SD. A 10 MS/s capture completed but
did not synchronize, so the board is left at 8 MS/s. A slow 19.2 MS/s capture
was rejected, and its result screen and console correctly withheld LTE evidence.
UI frames measured 47.2 ms during filtering and 42.5 ms while idle. This moves
LTE synchronization onto the device. The following build adds the next stage.

The PBCH/MIB build (SHA-256
`e5caf9725f065b2737d4ea0127bbaec0ed387fd521228b33ea270f559b0bdb6c`)
decodes bandwidth, antenna ports, PHICH configuration and frame number on the
P4. It requires separate CRC-valid occasions with matching configuration and
progressing frame numbers. Two fresh 739 MHz, 8 MS/s captures each yielded
eight such occasions: 10 MHz bandwidth and two ports. The MIB stage took
2.298 and 2.294 seconds with 33,296 bytes of workspace; total analysis took
about 6.6 and 6.1 seconds. A UI timing check during decoding measured 42.5 ms
per frame. IQ and the nested `lte.mib` result are saved with GPS/9-axis context.
A complete 10 MS/s capture again failed synchronization, so 8 MS/s remains the
proven setting. No network identity or simulator verdict is inferred from MIB.

Recorded-data validation recovered consistent MIBs from an earlier P4 capture,
a separate local PC recording, and the independent public Belgian fixture.
Host validation passed 171 test programs and 62 C++ header checks. Numerical
vectors additionally exercise 1/2/4 antenna ports, frame-number rollover and
nonzero MIB extension bits. Tests reject noise, DC, wrong-cell observations,
a lone CRC, replayed unchanged frame numbers, damaged codewords and cancellation.
HIGH RATE also reads SIB1, the message in which a cell names its operators,
tracking area and cell identity; the `lte.sib1` record is saved next to
`lte.mib`. A validated passive CSS classifier remains work to do on the P4.

## Antennas for this setup

Both SDRs now use larger 915 MHz antennas. The 739 MHz signal was received
with this setup, but 1900/2100 MHz performance is not established. A
2.4 GHz Wi-Fi antenna is an experiment there, with unknown off-band response.
Check center contacts: RP-SMA Wi-Fi antennas need a matching adapter to make
contact with HackRF's standard SMA socket.
[HackRF connector documentation](https://hackrf.readthedocs.io/en/latest/hackrf_connectors.html).

Recommended first purchase: two Proxicast ANT-120-008 standard SMA male paddle
antennas, one per SDR. Manufacturer specifications cover 600-6000 MHz with an
integrated ground plane; peak gain is not constant gain across that range.
[Amazon two-pack](https://www.amazon.com/dp/B09K63LQX3) /
[single](https://www.amazon.com/dp/B09K627KGQ) /
[manufacturer specifications](https://www.proxicast.com/shopping/ANT-120-008).
Optional PC positioning base: Proxicast ANT-120-MB5, SMA female top/SMA male
lead, 6.5 ft CFD240 cable:
[Amazon](https://www.amazon.com/dp/B09SYD86QC) /
[specifications](https://www.proxicast.com/shopping/ANT-120-MB5).
Amazon checkout price/availability was not verified. Keep the existing
915 MHz LoRa antennas while the reporting link works; they do not need to
cover cellular spectrum. Supplied T-shaped antennas cannot be identified by
shape alone; check their labels, dimensions and connectors before assigning
them to a receiver. Learn a new RF baseline after any antenna swap.

## What is still needed for a credible detector

The app is an experimental measurement and anomaly-review tool, not a validated
Stingray detector. The next evidence needed is repeatable live broadcast
decoding with suitable antennas, repeated stationary observations, controlled
replay/anomaly tests, and measured false-positive/false-negative performance.
LTE broadcast changes can result from ordinary network maintenance or reception
conditions. New identities are not automatically malicious, and a simulator
can copy familiar identities. NR/GSM decoding, neighbor-list consistency,
protocol/security downgrade evidence and multi-sensor corroboration remain
future work; LoRa is transport rather than an extra cellular sensor.

Map screenshots of licence records are reference material, not a trusted cell
inventory. Frequency-only labels such as “Lower Cellular Spectrum” also group
non-cellular services: 946/950 MHz can be broadcast studio-transmitter links,
462 MHz entries are not cellular base stations, and a licensed receiver record
is not a transmitting tower. Do not whitelist those records as known cells.
See [FCC Part 74](https://www.govinfo.gov/content/pkg/CFR-2023-title47-vol4/pdf/CFR-2023-title47-vol4-part74.pdf).

Further primary references:
[3GPP TS 36.211 synchronization signals, section 6.11](https://www.etsi.org/deliver/etsi_ts/136200_136299/136211/16.07.00_60/ts_136211v160700p.pdf),
[HackRF One bandwidth and tuning specifications](https://greatscottgadgets.com/hackrf/one/),
and [SeaGlass research](https://techpolicylab.uw.edu/wp-content/uploads/2018/07/SeaGlass-Enabling-City-Wide-IMSI-Catcher-Detection.pdf).
