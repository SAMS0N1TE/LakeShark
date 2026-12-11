# Tests and builds

## Tab5 touch

Run the controller and UI tests before sending a Tab5 build to a device owner.
The ST7121 fixture keeps a pending press on the bus until the reader reaches
the last of ten slots. It also exercises a failed read, a finger in slot
nine, a quiet poll during a hold, and a diagnostic snapshot while a lift is
waiting. The ST7123 fixture exercises a five-slot controller.

```sh
cmake -S bench -B bench/build
cmake --build bench/build --target test_m5_tab5_touch test_touch_contacts test_tui_touch
ctest --test-dir bench/build -R "^test_(m5_tab5_touch|touch_contacts|tui_touch)$" --output-on-failure
```

For one hardware check, capture USB-C output from startup. Leave the glass
untouched for one heartbeat. With the screen awake, tap a visible app button,
lift, then tap Back. Record which screens appeared and keep the next heartbeat.
The boot line gives the controller firmware and slot count. The heartbeat's
`st_down` and `st_up` count single-point transitions, `rest` counts contacts
set aside, and `ui_taps` counts taps accepted by the UI. A press used to wake
the display can increase the driver counters without adding a UI tap.

If a tap misses, enter `tui touch` in the same USB-C session for the press,
release and grid position. For raw data enter `panel touchraw 50`, hold a
finger for a second and lift. This shows five seconds of sampler snapshots.
Unchanged sequence numbers refer to the same snapshot. Both commands work
on the running image.

Run from the repository root with PowerShell 7, Python 3, CMake and a C/C++ compiler available.

```powershell
pwsh -NoProfile -File bench/verify.ps1 -Level host
pwsh -NoProfile -File bench/verify.ps1 -Level smoke
pwsh -NoProfile -File bench/verify.ps1 -Level full
```

The host gate runs decoder and UI tests, C++ header checks and source guards. The smoke gate also builds T-Display-P4. The full gate builds every enabled configuration in `bench/configs.json`.

Use `-Filter pocsag` for harness case filtering, or `-TestRegex '^test_music_analysis$'`
to select registered CTest names (including required fixtures). The latter reports
selected/total counts, rejects invalid or empty selections, and retains the standard
source guards and requested firmware build. Omit both for the complete suite.
Use `-Sanitize` for address and undefined-behavior checks with a supported compiler.

Firmware builds require ESP-IDF 5.5.4 with the patches in `bench/patches/` (`bench/patch-idf.ps1 -IdfPath <esp-idf> -Apply`). Set `IDF_PATH` to the local installation.

```powershell
pwsh -NoProfile -File bench/build.ps1 t-display-p4
pwsh -NoProfile -File bench/build.ps1 p4-nano
pwsh -NoProfile -File bench/build.ps1 p4-touch-lcd-43
```

Host tests do not verify RF reception or physical hardware.

The host-side [observation catalog](../docs/OBSERVATION_CATALOG.md) combines
existing SD stores into a searchable offline view and JSONL export. Run
`python -B bench/tests/test_observation_catalog.py` for its parser, identity,
privacy, bounds and native LR2021-to-SigMF conversion checks.

Preview the HI8561 layout around the camera hole:

```powershell
bench/build/lssim.exe home --tft -o bench/build/tft-home.bmp
```

Use `-l` for clockwise landscape or `--ccw` for counter-clockwise landscape.
The BMP stays in native portrait coordinates. The hole is drawn black with a
grey rim. Omit `--tft` for AMOLED.

Run only the DETECTOR Phase 1 host tests (no firmware build or hardware access):

```powershell
cmake -G Ninja -S bench -B bench/build
cmake --build bench/build --target test_detector test_detector_runtime -j 4
ctest --test-dir bench/build -R '^test_detector(_json|_runtime)?$' --output-on-failure
```

These targets cover the parser, atomic reload, shared RID/SWEEP observations,
policy limits, layered options callbacks, quiet-banner delivery, JSONL privacy
and rotation, and shared receiver ownership. Test rotation uses 4 KiB files;
production uses 4 MiB, retaining eight files. The JSON test reads the writer
fixtures produced by `test_detector`. Files remain under `bench/build`.
DETECTOR options are session settings; explicit rule reload replaces rule edits.
Only implemented sources, predicates and sinks are accepted, including in
disabled rules. Copy `data/detector/rules.json` to `/sdcard/detector/rules.json`;
future-phase examples require their operators to be implemented before loading.

### DETECTOR aircraft rules (phase 2)

The `adsb` source reads the aircraft table the ADS-B/UAT decoder already fills.
It claims no radio and starts nothing: with no ADS-B receiver running, the
screen shows "source off". An `adsb` rule lists `"sources":["adsb"]` alone and
at least one aircraft predicate, ANDed together (use separate rules for OR):

| key | meaning |
|---|---|
| `squawk_in` | up to 8 Mode A codes, `"7500"` style (digits 0-7); accepted after two agreeing reports |
| `emergency_status` | `true`: the aircraft-status emergency state (type code 28) is not "none" |
| `callsign_prefix_in` | up to 8 uppercase prefixes, 1-8 characters of A-Z0-9 |
| `icao_in`, `icao_ranges` | 6-digit hex addresses and `["lo","hi"]` ranges, 8 entries in all, ICAO-qualified addresses only |
| `adsb_category_in` | `light small large high_vortex heavy high_performance rotorcraft glider lighter_than_air parachutist ultralight uav space emergency_vehicle service_vehicle obstacle` |
| `distance_km_within` | 1-1000 km from a GPS fix newer than 3 s, with the aircraft position newer than 15 s |
| `altitude_baro_ft_below` | 0-60000, barometric altitude as the aircraft reports it (not above ground), newer than 15 s |

An empty list is accepted and matches nothing, so watch lists can ship empty.
Unknown fields never match; an aircraft not heard for 60 s never alerts, and a
squawk or emergency state last confirmed more than 60 s ago is ignored. A
changed squawk or emergency state is a new alert; the same one waits for the
rule's `cooldown_s`. Built in and in the sample file: emergency squawk and
emergency status on; range, altitude and category examples off; watch lists are in the sample file only (empty).
Aircraft events log the broadcast ICAO address, callsign, squawk, emergency
state, barometric altitude and category, never a position, range or RSSI.

```powershell
cmake --build bench/build --target test_adsb_status test_detector_air test_detector test_detector_runtime lssim -j 4
ctest --test-dir bench/build -R '^test_(adsb_status|detector.*)$' --output-on-failure
bench/build/lssim.exe detector --tft -k a -d   # LSSIM_DETECTOR=1 LSSIM_ADSB=1 seeds the table
```

### Nano DSI experimental release

Use ESP-IDF 5.5.4 with the Python 3.11 environment. These commands build only;
no hardware port is opened.

```powershell
$env:IDF_PATH = 'C:\esp\v5.5.4\esp-idf'
$env:IDF_PYTHON_ENV_PATH = 'C:\Espressif\python_env\idf5.5_py3.11_env'
$env:CCACHE_DIR = "$PWD\.ccache"
$env:CCACHE_TEMPDIR = "$PWD\.ccache-tmp"
pwsh -NoProfile -File bench/build.ps1 p4-nano-dsi-c6 -Clean
pwsh -NoProfile -File bench/build.ps1 p4-nano-v3-dsi-c6 -Clean
pwsh -NoProfile -File bench/build.ps1 p4-nano-dsi-c5 -Clean
pwsh -NoProfile -File bench/build.ps1 p4-nano-v3-dsi -Clean
pwsh -NoProfile -File bench/build.ps1 p4-nano -Clean
```

Each profile has its own build directory and sdkconfig. Always use `-Clean`
when changing silicon or companion profiles. The bundled esp_hosted checks
its compile-time companion against the detected chip and asserts on mismatch
(`host/drivers/transport/transport_drv.c:verify_host_config_for_slave`), so
C5 and C6 packages must remain separate. P4 rev<3 and rev3 also require
different bootloaders and applications.

Hardware-free tests added for this release:

```powershell
python bench/tests/test_nano_panel.py
cmake -P bench/tests/test_build_identity.cmake
```

The panel tables in `components/lakeshark/board/ls_panel_ws_tables.h` are generated from
Waveshare's ESP32 components by a script kept outside this repository.
The 4-DSI-TOUCH-A ST7701 command excerpt and Apache license are in `tools/vendor/`.
The local vendor snapshot predates that panel, so the generator includes the
separate Waveshare platform-BSP excerpt.

## LR2021 parked spectrum capture

From the LR console, `lora lrchip frames 2426000000 128 1` records 128 consecutive on-chip FFT frames at 2426 MHz. The last two arguments select 1-128 frames and 1-4 requested segments per frame. The 62.5 kHz receiver filter and 256-bin output match the existing FFT benchmark. Each frame retains the P4 callback time in microseconds and one half-dB code per bin in native FFT order. Four numbered chunks carry each frame after radio recovery.

`lora lrchip span 2426000000 32 4` runs the same acquisition and emits one line after recovery. It includes the center frequency, segment count, delivered frame count, and the first and last P4 callback times in microseconds since boot. A single delivered frame has equal timestamps. With zero callbacks both fields are zero. Check the requested frame count and both status fields before using a span.

For a balanced three-center trial recorded by the bench driver, `python -B bench/tools/lr_rotation.py ROTATION.log --budget-ms 8000` verifies every visit and the owner journal. The JSON report gives host elapsed time, time to the third center, gaps between visits, and the fraction of the P4 pass envelope between each visit’s first and last callbacks. Owner reports use one-millisecond intervals on that same board clock. Reports crossing a boundary have their own count. Attribution to a transmitter would require separate evidence.

`lora lrchip fault` shows the last started FFT acquisition that failed since boot. It includes the session, nominal frequency, delivered frames, broad operation, four recent SPI frames (newest first, opcode and returned status), and the recovery result. On an invalid response the driver reads the chip error register once before resetting the radio. A value of -1 means the register was unavailable. The returned segment count and capture pointer are populated when the FFT command returns a zero-segment reply. A later successful acquisition preserves the record, so match the session number before interpreting it. The command reads RAM and can also report `none`.

`python -B bench/tools/lr_fft_health.py TUNING.jsonl` audits a six-center bench trial and reports failures, delivered frames and median whole-command time per center. Its `--format json` output retains the fault receipts alongside the console's failed setup step when available. It checks the balanced visit order, the radio's lifetime counters, and correspondence between fault records and their acquisitions.

When the input path refuses setup and the chip reports only the calibration saturation bit (0x4000), the FFT driver clears that error and recalibrates once after a short wait. `lora lrchip stats calib` reports how often this occurred and how often the second input setup succeeded. Frame count and overall recovery remain available in the original command's receipt. The patch upload and readback integrity checks still apply to every session.

For two receivers measured together, add `--paired-with SECOND.jsonl`. The tool verifies the shared run identifier and checks that both commands finished before the next visit began. It reports host command overlap, start skew and the boards reporting failures on each visit. Measuring RF overlap requires timestamps from the radios themselves.

### Split receiver schedules

`python -B bench/tools/lr_split_schedule.py RECORDING.jsonl` audits a six-block run in which the handheld visits advertising centers and the desktop takes a third center. The handheld's first-to-first revisit and last-to-next-first gap use its own P4 clock. The comparison uses the two centers assigned to the handheld in both schedules. Change `--format` to `json` for per-pass results or `replay --block 0` for a timed ASCII view of the first block. Redirecting replay output prints the completed timelines. Dots show the host command interval. An equals sign fills a whole time cell only when the callback span covers it for every placement allowed by the measurement.

For recordings with a handheld screen read, the replay shows a separate `+` row from transmission of `tui shot` through receipt of the last screen row. JSON includes `screen_ms`, the elapsed interval between the first radio command and last radio receipt (`radio_elapsed_ms`), and the complete pass including screen delivery (`host_elapsed_ms`). A mid-pass screen read falls inside both elapsed intervals. A trailing read can extend the complete pass after the radio commands finish.

The `status` and `statusfit` recordings also time one `tui key q` after handheld visit three. In replay, `?` marks the query, and pending queue depth and owner journal size appear once its reply arrives. An unavailable reply still counts toward the query time. JSON gives deltas from the run's opening snapshot or the previous successful status query. These deltas can span other passes. An unsuccessful desktop burst contributes zero bounded overlap for its paired visits.

The two boards have independent clocks. The handheld reports its callback timestamps, and the stock desktop prints an FFT callback rate rounded to one decimal place. The audit bounds desktop duration using the upper edge of that rounding interval, allows for microsecond timer quantization, and uses a configurable maximum clock rate error relative to the host (`--ppm 1000` by default). A callback span of duration at least D inside host interval [S,E] must start by E−D and end at or after S+D. The audit uses these constraints to bound overlap and to count complete owner report milliseconds that must fit within both spans. These describe delivery of receiver measurements. Identifying an emitter or measuring its airtime requires other evidence.

For the offline Wi-Fi dwell fixture, `wifi_lr_dwell.py CAPTURE SIDECAR --wifi-time-error-us 1000 --format ascii` also counts frames whose timestamp interval falls within a single matching visit, could touch one, or misses every matching visit. The error argument is an assumption about the Wi-Fi timestamps relative to the synthetic schedule.

The same report gives the largest whole-microsecond symmetric timing error that preserves all nominal matches at a center, and the largest that preserves at least one. A zero means an exact match can become uncertain at ±1 µs. A blank result (`--`, or JSON `null`) means the center had no nominal matches. These budgets use the visit's inclusive starting timestamp and exclusive ending timestamp.

Use `--compare-rx handheld desktop` with the synthetic Wi-Fi fixture to list the closest two RSSI measurements inside each individual dwell. The report prints their separation in microseconds and the second receiver's level minus the first in dB. A visit with readings from only one receiver has no pair. Wi-Fi frame counts use the same dwell schedule; a nearby Wi-Fi packet is not required for an RSSI pair. Matching timestamps alone cannot identify the source of the measured energy.

Add `--pair-within-us 1000` to summarize distinct reading pairs separated by at most 1 ms on the synthetic sidecar clock. Within each dwell, chronological matching takes the earliest feasible reading from each receiver, uses each reading once, and skips readings that are too early for the other receiver. The output gives the number of pairs, unused readings on each side, the largest separation among those pairs, and their median second-minus-first level difference. The closest-pair table is still available as a separate diagnostic.

For the hardware one-point sweep experiment use `python bench/tools/lr_rssi_pair_bounds.py CAPTURE.jsonl --within-ms 100`. The host records when it sends each command and receives its numeric RSSI line. These timestamps bracket the reading, including receiver setup and transport delay. The report classifies a pair as within budget only when every placement in those two time intervals meets the requested separation. It lists uncertain, outside-budget and failed pairs separately and computes the median desktop-minus-handheld level difference using only definite pairs. `--json` includes the minimum and maximum separation for each visit. The sweep measures aggregate energy in a narrow band at the nominal Wi-Fi center frequency.

Save the console output and run `python -B bench/tools/lr_chip_frames.py CAPTURE.log --row-frames 10`. The report compares per-bin maxima with linear-power means over consecutive complete groups within each acquisition. Its 64 analyzed bins cover offsets ±1 through ±32, or about ±31.25 kHz around center. If the log also includes owner-filtered C6 observer lines, it counts reports whose whole millisecond falls between the first and last FFT callbacks. Individual transmitting sources remain unknown.

For paired captures from the stock FFT summary command, run `python -B bench/tools/lr_peak_alignment.py CAPTURE.jsonl` on the bench harness output. The report gives the strongest-bin distribution at each tuning, the inferred RF coordinates, and the time between the two receivers' command starts. The receiver offset uses the median of paired differences. A fixed difference can have several causes, including separate sources and receiver reference errors.

Add `--data-retries` to the offline Wi-Fi dwell report to compare retry-marked data frames with LR readings at or above the selected threshold. The report uses the first WLAN header decoded by TShark per captured packet and requires a readable sequence field and Retry flag on version-zero data frames. JSON also counts nominal data frames with an unreadable header. With `--wifi-time-error-us 1000`, each frame can shift up to 1 ms either way. The nominal column uses the recorded time, the definite column counts frames that stay inside the dwell, and the optional column counts frames that could cross a dwell boundary. One optional frame can appear in adjacent visits. Read the percentage bounds per visit, conditional on having at least one readable data frame. The default timing error for this mode is zero.

Use `--shared-clock --wifi-time-error-us 1000` to apply one signed integer offset to every Wi-Fi timestamp while keeping the LR schedule fixed. For each dwell the report gives the lowest and highest attainable retry share, the retry and data frame counts, and the earliest offset that produces each extreme. The empty-offset count tells how many of the 2,001 offsets leave a dwell without readable data. It is a count of scenarios and requires a separate model to interpret as a probability. Extrema for different visits may require different offsets. The calculation visits only offsets where a frame enters or leaves a dwell.

For a handheld three-mark Wi-Fi RSSI trial, run `python -B bench/tools/lr_handheld_clock.py CAPTURE.jsonl`. The trial visits 2412, 2437 and 2462 MHz in all six orders. The first and third marks of every visit align the P4 uptime clock to the host. The middle mark tests that alignment against its own request and reply. Output shows the interval width for a dwell-close timestamp and for the time of the peak register read somewhere between successive closes. Add `--rate-ppm 1000 --json` for host monotonic time intervals in nanoseconds. These intervals describe aggregate narrowband energy measurements.

For the receive-only Wi-Fi center comparison, `python -B bench/tools/lr_timed_peak.py CAPTURE.jsonl` audits a complete handheld A/B trial. On each of 18 visits the helper runs the dwell-close and timed-peak modes sequentially for 40 reports apiece. The order reverses between blocks. The handheld app times first-to-last delivery on its own clock and reports the change in queue drops across acquisition. The audit requires all blocks and zero drops. JSON gives the change in reports per second and mean register reads per dwell for each pair, plus the distribution of winning-read widths in microseconds including timestamp quantization. These widths bracket the backend register call on the handheld clock. Correlation with Wi-Fi packet timestamps also requires clock alignment and a bound on receiver filtering delay.

When each series includes host request and ready timestamps, the same audit uses only dwell-close series to align the clocks. It applies those constraints to the timed-peak series with the specified `--rate-ppm` allowance. The first report after draining the queue is omitted from this comparison because its read could already have been in progress at the request. Host interval widths in the report include both clock alignment and the winning register call.

`date mono 0123abcd` returns a P4 uptime sample in microseconds tagged with the eight-digit hexadecimal request ID. The P4 reads the same monotonic timer used for LR peak metadata. On an exclusively owned serial connection, `bench/tools/lr_console_clock.py` sends the command text and then times the carriage return that submits it. It records when the host first sees the start of the matching reply and when the complete reply arrives. The ID lets it reject stale replies.

The timed-peak audit also accepts four clock probes before and after each series. It reserves the fourth probe in every group to test consistency against the other probes. It reports the host intervals using the full command and reply, using the terminator and first received byte, and using only the three immediately preceding calibration probes. The last calculation projects forward without the series' ready receipt. The default clock-rate allowance is ±1000 ppm. Host times use the acquisition computer's monotonic clock. A packet capture with wall-clock timestamps needs its own clock mapping.

The optional `wait_for_echo=True` transport mode lets the board echo the command text before the host submits the carriage return. It records whether the echo was seen. Report `median_probe_ms` for both full-line and terminator timing when comparing it with immediate submission, since waiting for the echo adds elapsed time to a query. Use `--format ascii` on the timed-peak audit for a side-by-side timing table.
