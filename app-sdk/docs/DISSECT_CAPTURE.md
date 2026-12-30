# Capture a selected signal

On SUB-GHZ BAND, tap a peak or selection and choose **CAPTURE**. In FALLS, tap the waterfall to set a marker, then choose **OPTIONS > CAPTURE**. On the tuned receiver pages, including FM, P25, RADIO and ADS-B, **RADIO > CAPTURE** uses the current receive frequency. DISSECT opens LISTEN and waits up to 15 seconds for one complete burst. It releases the radio after reading the samples and opens SIGNAL. If it can estimate the modulation or recover bits, it shows those results. It keeps strong unfamiliar signals available for inspection even when it cannot decode them.

Use CAPTURE with your own test signal or a public broadcast. The row can be on the next page of the RADIO picker.

| Page | How to reach CAPTURE | When it is absent |
| --- | --- | --- |
| MIX-RF | Open SUB-GHZ, hold a bin or enter a frequency, then open RADIO with `R` or from OPTIONS. | A sweep has no held tune. The 2.4 GHz packet and NFC pages have their own traffic and readers. |
| LoRa LABS | Open BEARING, set the tune and public sync, turn on DIRECT, then open **OPTIONS > RADIO**. | Mesh-owned, private/custom sync, packet and pager views are outside this route. Sending or recording also hides the row. |
| RF SURVEY | With the survey stopped, select a single cell in the built-in ISM 433 or ISM 915 plan and open RADIO. | EVERY CHANNEL, simulated data, saved surveys, and other plans have no eligible selection. The picker still offers LORA SWEEP, LR2021 IQ and SIMULATED. |
| REC and SUB-GHZ | Open RECORD RAW or its Recorder view, set the receive frequency and open RADIO while idle. | Replay, decoded remotes, scans, GPS and CSV/mesh views keep their existing actions. The BAND marker still has its own CAPTURE. |
| FIND / FOX HUNT | Select a physical receiver, confirm the tune for your test beacon, then open RADIO. | The startup tune, simulated fox, and Wi-Fi/Bluetooth or packet-channel sources have no eligible selection. SIMULATED FOX stays in the picker. |
| EXPERIMENTS | Open GRAW DFM BALLOONS, choose a manual frequency and open RADIO while stopped. | Auto search has no fixed selection. Other experiments use separate channel plans, traffic or transmit modes, or do not expose an eligible tune through this picker. |
| METERS | Use RADIO and OPTIONS for the existing ERT receiver controls. | ERT measurements carry utility telemetry. Scan also rotates across centers. |
| DIGI | Use the existing band and mode controls or open the receiver separately. | The band control selects a USB dial reference. FT8 and FT4 carry directed exchanges, and WSPR slots exceed the burst wait. |

Use **OPTIONS > KEEP CAPTURE (STAR)** or `*` after measurement. Wait for `capture kept on the card` before leaving. Desktop’s **SD Card** folder opens the numbered `.lsc` in `apps_data/dissect/files/caps/` directly in DISSECT. Keep the file in that folder for Desktop reopening. Copies can be read by tools using the format below. Existing pairs of `.txt` and `.iq` still appear in DISSECT’s capture list.

## SDK and file format

`lap_dissect.h` defines the broker identity, capture directory, fixed header size, and a `lap_dissect_activation` helper for validating and unpacking the existing `lap_launch_data_t` payload. A capture launch carries center frequency in Hz. An open launch carries the saved capture’s numeric ID. The normal app loader handles both and retains its existing permission checks. Native radio pages can use `ls_action_capture_signal(hz)` or call the `signal.capture` action with an integer Hz argument. It needs the existing UI and tune capabilities.

The first `LAP_DISSECT_HEADER_BYTES` bytes contain NUL-padded `DISSECT1` text. Read through the first NUL, then read signed 8-bit interleaved I and Q samples from offset 4096. The `capture` line contains center Hz, sample rate, stored and original pair counts, trigger pair, bandwidth Hz, floor and peak in tenths of dBFS, gain in tenths of dB, and capture flags. A `facts` line records modulation enum, milli-baud, frequency offset in Hz, message count, decoded bit count and analysis error. Zero modulation or an error can mean that only signal measurements were recoverable. Optional protocol and field records carry the analysis context. DISSECT remeasures the stored samples for the trace and message views. A partial file without the full header is unreadable.

For the SIM-only walk, build `lssim` and set `LS_PATH_SIM` to its absolute path, then run `python app-sdk/tests/test_signal_capture_path.py`. It injects a synthetic receive fixture and exercises the existing touch and Desktop file browser. The test uses a temporary card and deletes it on exit. Set `LS_PATH_EVIDENCE` to retain renders and transcripts.

Run `python app-sdk/tests/test_native_capture_routes.py` with the same simulator setting to check the native pickers, their previous rows and the selected-frequency handoff.
