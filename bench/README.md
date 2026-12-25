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

A test whose recording, tool or simulator is not on the PC ends with exit code 77 and is counted apart:
the last line reads "x passed, y skipped", and the skipped ones are named with what they miss. A test whose program
is missing or no longer compiles is "not built" and fails the run, also when an old copy of it is there. A folder of
your own is named in `test-inputs.txt` beside the checkout (or the file `LS_TEST_INPUTS` points to), one
`NAME=path` a line, for example `LS_P25P2_CAPTURE=D:/recordings/p25p1andp2.bin`. Test files that no run
starts stand in `bench/tests/unlisted.txt` with the reason.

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

Use `lora lrchip timed 2426000000 128 1` to add a timing line before each frame. The P4 records `call_us` just before the chip command, `chip_us` for the duration of that call and `arrival_us` after reading the bins. These times include host work and cannot locate the first ADC sample. The chip sums segment powers. Divide the linear power by the segment count before comparing frames with different counts.

For a failed raw I/Q capture, `lora lrroute` withholds the spectrum. Compare `worst_drain_gap_us` between successful reads with `tail_since_drain_us` from the last read to the end of capture. If no read finished, the latter covers the whole loop. A `full_check` value of 1 identifies the initial FIFO query, 2 identifies the check after draining and 0 means neither reported full. Report the capture and recovery status separately.

`lora lrchip span 2426000000 32 4` runs the same acquisition and emits one line after recovery. It includes the center frequency, segment count, delivered frame count, and the first and last P4 callback times in microseconds since boot. A single delivered frame has equal timestamps. With zero callbacks both fields are zero. Check the requested frame count and both status fields before using a span.

`lora lrchip fault` shows the last started FFT acquisition that failed since boot. It includes the session, nominal frequency, delivered frames, broad operation, four recent SPI frames (newest first, opcode and returned status), and the recovery result. On an invalid response the driver reads the chip error register once before resetting the radio. A value of -1 means the register was unavailable. The returned segment count and capture pointer are populated when the FFT command returns a zero-segment reply. A later successful acquisition preserves the record, so match the session number before interpreting it. The command reads RAM and can also report `none`.

When the input path refuses setup and the chip reports only the calibration saturation bit (0x4000), the FFT driver clears that error and recalibrates once after a short wait. `lora lrchip stats calib` reports how often this occurred and how often the second input setup succeeded. Frame count and overall recovery remain available in the original command's receipt. The patch upload and readback integrity checks still apply to every session.

`date mono 0123abcd` returns a P4 uptime sample in microseconds tagged with the eight-digit hexadecimal request ID. The P4 reads the same monotonic timer used for LR peak metadata.
