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

Use **OPTIONS > KEEP CAPTURE** or `*` after measurement. Wait for `capture kept on the card` before leaving. Desktop’s **SD Card** folder opens the numbered `.lsc` in `apps_data/dissect/files/caps/` directly in DISSECT. Keep the file in that folder for Desktop reopening. Copies can be read by tools using the format below. Existing pairs of `.txt` and `.iq` still appear in DISSECT’s capture list. A capture moved to another project leaves that folder, and the Desktop link no longer finds it.

## Projects and files

The **FILES** page (`5`, or `6` and **File > Project and files** in the sideways layout) lists what the open project holds: its groups, the captures in them, and its protocols. Captures that are only in memory are dim until KEEP writes them to the card. They belong to no project and stay in the list when another project is opened.

| Key | What it does |
| --- | --- |
| OPEN | Shows a capture on SIGNAL, folds or unfolds a group, goes to a capture of a protocol |
| NAME, NOTE, STAR | The number stays beside the name. With several selected, each gets the name and a number of its own. |
| MOVE, COPY | To a group or another project, or to a new one |
| EXPORT | Writes the samples to `exports/` for URH and other tools. An existing file is never overwritten. |
| DELETE | Asks first. Deleting a group keeps its captures. |
| SORT | Time, name, frequency or modulation |
| GROUP | Adds a group |
| SELECT | Marks several captures, by tapping them or with the space bar |
| IMPORT | Reads a `.sub` file or an LSR2 recording from the shared folders of the card and keeps its bursts in the project |
| PROJECTS | OPEN, NEW, SAVE AS, NAME, NOTES and DELETE for whole projects, the latest first |

On a small square screen OPEN and MORE are under the list, and MORE has the other keys.

A project keeps its captures and their order, groups, notes, protocols with their fields, and the radio, frequency, bandwidth, gain, trigger and burst timing. Opening it restores them. DISSECT starts with the project that was open last. Captures kept by earlier versions are the project **Unsorted**, in the folder they were already in. Up to 32 captures are in memory at once. The others are read from the card when they are opened. A project lists up to 120 kept captures and the PROJECTS page up to 24 projects.

In every list of short rows, a finger held on a row for a quarter of a second selects, and the selection follows it as it moves. The list scrolls when the finger is at its first or last row. Lifting the finger opens nothing. In a list that fits its window, any drag up or down selects.

### Project files

| Path below `apps_data/dissect/files/` | Holds |
| --- | --- |
| `caps/` | The project Unsorted |
| `projects/<folder>/` | Every other project. The folder takes the name the project was made with and keeps it when the project is renamed. |
| `exports/` | `<name>-<kHz>kHz-<rate>k.complex16s`, signed 8-bit I and Q |

A capture is `<number>.iq` with `<number>.txt`, or one `<number>.lsc`. `project.a` and `project.b` are two generations of the project file. A save writes the older one, so a power cut leaves the other whole. DISSECT reads the newest one whose last line matches.

The project file is UTF-8 text. The first line is `DSPROJ1 <generation>`. Lines start with `name`, `note`, `holds`, `listen`, `group`, `protocol`, `field` or `capture`, and the last is `end <length> <crc32>` over everything before it. Captures in the folder that the project file does not name are added to the project when it opens.

## SDK and file format

`lap_dissect.h` defines the broker identity, capture directory, fixed header size, and a `lap_dissect_activation` helper for validating and unpacking the existing `lap_launch_data_t` payload. A capture launch carries center frequency in Hz. An open launch carries the saved capture’s numeric ID. The normal app loader handles both and retains its existing permission checks. Native radio pages can use `ls_action_capture_signal(hz)` or call the `signal.capture` action with an integer Hz argument. It needs the existing UI and tune capabilities.

The first `LAP_DISSECT_HEADER_BYTES` bytes contain NUL-padded `DISSECT1` text. Read through the first NUL, then read signed 8-bit interleaved I and Q samples from offset 4096. The `capture` line contains center Hz, sample rate, stored and original pair counts, trigger pair, bandwidth Hz, floor and peak in tenths of dBFS, gain in tenths of dB, and capture flags. A `facts` line records modulation enum, milli-baud, frequency offset in Hz, message count, decoded bit count and analysis error. Zero modulation or an error can mean that only signal measurements were recoverable. Optional protocol and field records carry the analysis context. DISSECT remeasures the stored samples for the trace and message views. A partial file without the full header is unreadable.

For the SIM-only walk, build `lssim` and set `LS_PATH_SIM` to its absolute path, then run `python app-sdk/tests/test_signal_capture_path.py`. It injects a synthetic receive fixture and exercises the existing touch and Desktop file browser. The test uses a temporary card and deletes it on exit. Set `LS_PATH_EVIDENCE` to retain renders and transcripts.

Run `python app-sdk/tests/test_native_capture_routes.py` with the same simulator setting to check the native pickers, their previous rows and the selected-frequency handoff.
