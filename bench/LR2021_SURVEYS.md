# LR2021 link and reader surveys

`lora elrs [seconds]` defaults to 60 seconds. `lora rfid [seconds]` defaults to 10. Both accept 1 through 3600 whole seconds. The synchronous backends in `lr2021_survey.h` take caller-owned PSRAM storage. Survey time starts after MeshCore releases the radio. The console prints results after handback.

## Control links

The FCC915 table has 40 centers from 903.5 to 926.9 MHz at 600 kHz spacing. EU868 has 13 from 863.275 to 869.575 MHz at 525 kHz spacing. The survey visits both. Zero attempts on a channel means it was unsampled. Short runs can end before all profiles have had a turn. [ExpressLRS domain tables](https://github.com/ExpressLRS/ExpressLRS/blob/master/src/lib/FHSS/FHSS.cpp)

| 500 kHz LoRa profile | On-air packet rates |
| --- | --- |
| SF5 | 200, 250 Hz |
| SF6 | 100, 200 Hz |
| SF7 | 100 Hz |
| SF8 | 50 Hz |
| SF9 | 25 Hz |

ExpressLRS typically holds a frequency for two or four transmissions. Its repeated-send 50 Hz mode sends over the air at 200 Hz. The 1000 Hz sub-GHz mode uses GFSK. The binding phrase determines the UID. Radio settings vary by modem, including UID-selected IQ polarity and GFSK sync bytes. LakeShark alternates CAD polarity and needs no binding phrase, sync match or payload. [Air-rate source](https://github.com/ExpressLRS/ExpressLRS/blob/master/src/src/common.cpp) · [Receiver configuration](https://github.com/ExpressLRS/ExpressLRS/blob/master/src/src/rx_main.cpp) · [LR1121 driver](https://github.com/ExpressLRS/ExpressLRS/blob/master/src/lib/LR1121Driver/LR1121.cpp)

The bundled SCN2 background status reports total CAD attempts, false alarms, losses after preamble, received packets and passes. Its last-hit index can be overwritten between polls. Entry 1 with CAD-only exit returns the first positive channel and the number tried in that pass. The survey scans banks of up to eight, timestamps each reply and counts attempts only for channels actually visited. Repeated detections within one preamble count once. [Pinned scan program](https://github.com/beala/lr2021-re/blob/2a59dc6e0695a4a837aaf8a736265512a3dca5fe/firmware/pram/scan.c) · [Scanner measurements](https://github.com/beala/lr2021-re/blob/2a59dc6e0695a4a837aaf8a736265512a3dca5fe/docs/pram-scanner.md)

A hopping verdict requires at least four active channels, repeated channel changes and at least eight measured intervals. At least 72% of the intervals must fit the candidate packet period or a multiple within 14.5% of one period. The fit must include cross-channel intervals and resolve the fundamental. A periodic fixed node has a separate verdict.

TBS publishes 868/915 MHz operation and 50/150 Hz modes. A public measurement identified FSK at 150 Hz. The survey checks carrier-burst cadence at 50, 150 and 1000 Hz with instant RSSI. It requires a quiet sample after each retune, a rising edge and a falling edge. RSSI-only matches have a confidence ceiling of 75/100. Other protocols can share these rates. [TBS manual](https://www.team-blacksheep.com/media/files/tbs-crossfire-manual.pdf) · [150 Hz air-link measurement](https://www.g3gg0.de/fpv-analysis-of-tbs-crossfire/)

## UHF readers

Gen2 interrogators supply a carrier to power tags and modulate commands using ASK. A common US reader plan uses 50 centers from 902.75 to 927.25 MHz. FCC 15.247(a)(1)(i) limits average occupancy per frequency to 0.4 seconds in 20 seconds for hopping channels under 250 kHz wide, or in 10 seconds for wider hopping channels. LakeShark uses 400 ms as a dwell signature. Site-specific toll frequencies also exist. Kapsch lists 915.75 MHz for TDM transponders. [GS1 Gen2](https://ref.gs1.org/standards/gen2/3.0.1/) · [US reader example](https://www.sensthys.com/wp-content/uploads/2019/08/SensArrayGen2_User_-Guide-V1.0.pdf) · [47 CFR 15.247](https://www.govinfo.gov/content/pkg/CFR-2025-title47-vol1/xhtml/CFR-2025-title47-vol1-sec15-247.html) · [Kapsch transponder specifications](https://www.kapsch.net/_Resources/Persistent/ea8e2057395ccd8a06f66761b8d5dd7249303b74/KTC_915MHz_Transponder_Line.pdf)

The chip sweeps 902 through 928 MHz at 250 kHz steps. A peak must reach -78 dBm, stand 14 dB above the row mean and exceed the next bin by 7 dB. Consecutive sweeps establish dwell. A hop during a sweep can produce two peaks or none, so the classifier tolerates a single missing frame. Four distinct reader-grid channels must show completed dwells of 12 to 400 ms. A dominant fixed carrier observed for at least 0.8 seconds receives a 35/100 possible-reader score. The sweeps measure energy and cannot establish ASK, tag identity or a toll operator.

## Bench verification

Build the three targets below from `bench/CMakeLists.txt`. Only synthetic inputs and a fake monotonic clock are required.

- `test_lr_link_detect` exercises packet rates, missed packets, preamble duplicates, fixed nodes, slow periodic hoppers and aperiodic signals.
- `test_lr_reader_detect` exercises dwell, fixed carriers, off-grid hops, partial rows, weak and wide signals, and competing peaks.
- `test_lr2021_survey` runs the survey schedule with synthetic CAD and RSSI observations, including missing hardware, ownership conflicts, acquisition errors and MeshCore handback.

Confidence scores describe signature fit. Real transmitters are needed to measure CAD sensitivity on both polarities, timestamp jitter, rate ambiguity and interference false positives. A Gen2 reader and a fixed toll reference are needed to check observed dwell against sweep time and to calibrate RSSI thresholds on the LR antenna.
