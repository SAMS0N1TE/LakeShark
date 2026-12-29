# Board benchmarks

Start with an unlocked board on HOME, the matching modules on its card and
the screen on. Use the same orientation, brightness, map pack and starting
zoom for repeated runs. Leave MAP follow off and FALLS on its radio view
with full speed, one row per average and HOLD off. Close any other receiver
and disconnect external SDRs for the on-board radio tests.

The script needs Python 3 and pyserial. Close the serial monitor first.
Replace PORT with the board's console port. For a cold MAP reading, restart
the board and let it reach HOME without opening MAP or a map preview.

```sh
python bench/tools/bench.py PORT --cold -o run.md
```

Omit `--cold` after using the board. The script leaves that result empty.
It opens the console at 115200 baud with DTR and RTS low, confirms mute,
runs the visible apps and returns to HOME with mute on. Leave it alone until
the table prints. The same table goes to run.md. The script changes the
active view and radio band. A run with a failed console exchange stops
without writing a table.

## Board results

A blank result means there is no reading for that setup. The script fills
in the board and firmware from the device. No board run has been entered here yet.

| Board | Firmware | Measurement | Method | Result |
| --- | --- | --- | --- | --- |
| | | MAP cold open | First app frame after a fresh boot, ms | |
| | | MAP pan | 32 pixels east and west, median of six first frames, ms | |
| | | MAP zoom | One level in and out, median of six first frames, ms | |
| | | FALLS mesh watch | Accepted rows/s and mean ms per sweep | |
| | | FALLS EU868 | Accepted rows/s and mean ms per sweep | |
| | | FALLS 433 ISM | Accepted rows/s and mean ms per sweep | |
| | | FALLS 433.920 MHz narrow | Accepted rows/s and mean ms per row | |
| | | On-chip FFT | Two 256-point transforms per frame, FFT/s, frames/s and pictures/s | |
| | | App open | HOME to DIAG, median of three first frames, ms | |
| | | Idle load | HOME, busy percent per core over three seconds | |
| | | Free memory | HOME, internal RAM and PSRAM in bytes | |
| | | Battery drain | HOME, mean discharge current in mA | |

## What the clocks count

`bench sample` prints one snapshot. The UI task starts the clock when it
takes an action and stops after presenting the first app frame. Launch
time includes the opening animation. MAP can still be fetching tiles.
Serial transfer time, touch latency and the panel's scanout fall outside
this interval. If the zoom limit prevents a full set of moves, the zoom
cell stays empty.

Use `--bands 0 1 2 3 4 5` to run the six common FALLS presets in order.
They are mesh watch, US915 ISM, EU868, 433 ISM, 315 remotes and full range.
The default is `--bands 0 2 3`. Each band gets up to six seconds to deliver
a row, then a five-second observation window. The table gives the elapsed
board time. Rows count updates accepted into the waterfall history.
Revisit time divides the time between completed sweeps by the number of
full passes in that interval. A single row can combine several passes.
A short burst between visits can be missed.

The narrow test uses the LR2021 at 433.920 MHz with a 250 kHz span.
Each returned frame sums two FFTs. A picture averages two adjacent
power sums of about 50 ms each. Consecutive pictures share one sum.
The UI can miss pictures if it draws more slowly than the radio publishes.
The FFT rate counts transforms in new frames only. A failed or unavailable
receiver leaves its measurement blank.

`wf cpu 3000` measures busy time from each core's idle task. Free memory
counts byte-addressable heaps. For battery drain, use a battery and a
console connection that leaves the board discharging. The script averages
three gauge samples at least 5.2 seconds apart. External power, charging,
a stale sample or a voltage-only gauge leaves the cell empty. This short
sample measures current under the HOME workload. Battery life depends on
the rest of the session.

## Replaying the narrow view

With a host build of lssim, run the following test with the path to the
executable. It uses an empty HOME screen and local STORE fixtures.

```sh
python bench/tests/test_first_start.py path/to/lssim
```

The replay supplies a synthetic frame every 5 ms and draws every 40 ms.
Over ten simulated seconds, the waterfall accepted 100 rows with separate
100 ms averages and 199 with overlapping averages. Both runs processed
2,001 frames and retained 256 bins. The test checks both signal peaks and
the bin between them. The radio's actual capture rate still needs a board
measurement.

Apps can use `lakeshark_fft_window.h` in the SDK. Start with a zeroed
`lap_fft_window_t` per receiver. Feed each frame to `lap_fft_feed` with
a code-to-power table and a hop in microseconds. When it returns true,
call `lap_fft_sum` once, even for a skipped picture (pass NULL). Use
`lap_fft_levels` on a private copy with the frame count, segment count
and instrument calibration. Clear the window after retuning.
