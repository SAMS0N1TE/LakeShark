# WIFI ENERGY

Open WIFI ENERGY on a handheld with an LR2021 to sweep the 2.4 GHz centers of Wi-Fi channels 1-13. The receiver uses a 62.5 kHz filter and a requested 2 ms dwell at each center. The app reads RSSI and retains aggregate energy in memory. It opens no Wi-Fi or BLE capture service.

The native LakeShark waterfall gets one line per complete, ordered sweep. Each band represents the strongest register reading at one narrowband center. Colors show relative activity over time according to the board’s waterfall settings. A peak can come from any nearby emitter. Channels in one line were measured sequentially.

Use **PREV CH** and **NEXT CH**, the arrow keys, a tap in the channel strip, or the waterfall marker to inspect a center. The detail shows its frequency, peak in dBm, number of valid register reads and the width of the winning read on the P4 clock. The channel 1-13 span is the time between the first and last report timestamps in the displayed sweep. **HOLD** releases the receiver and keeps the view. **RESUME** starts another scan. **RETRY** reopens an unavailable receiver.

Timed peak scans require firmware with `LAP_SCAN_VERSION_TIMED_PEAKS`. Older firmware accepting version 2 shows the dwell peak with its read window marked unavailable. The app discards incomplete sweeps, counts reports lost from the scanner queue, and marks a gap at the next complete line. Simulated readings are labeled **SIM**.

While the app is open, send `tui key q` over serial for a single ASCII record of the selected channel from the last complete sweep. Requests leave the scan and selection in place. The record includes the sweep counter, cumulative queue drops, peak in tenths of a dBm (`db10`), register-read count, and the board timestamp in microseconds (`t_us`). With timed peaks this timestamp is the end of the winning read. Version 2 supplies a dwell-close timestamp. A zero `width_us` indicates an unavailable interval. A zero sweep counter means the first complete sweep is still unavailable. Repeated queries can report the same sweep.

Build the package from the LakeShark checkout with `python -B app-sdk/lap.py build app-sdk/apps/wifi_energy -o wifi_energy.lap`.
